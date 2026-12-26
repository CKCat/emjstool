/*
 * tinflate  -  tiny inflate (bounds-checked)
 * Copyright (c) 2003 by Joergen Ibsen / Jibz
 * All Rights Reserved
 * http://www.ibsensoftware.com/
 */

#include "tinf.h"
#include <stddef.h>

typedef struct {
   unsigned short table[16];  /* table of code length counts */
   unsigned short trans[288]; /* code -> symbol translation table */
} TINF_TREE;

typedef struct {
   const unsigned char *source;
   const unsigned char *source_end;
   unsigned int tag;
   unsigned int bitcount;

   unsigned char *dest;
   unsigned char *dest_start;
   unsigned char *dest_end;

   int overflow;

   TINF_TREE ltree; /* dynamic length/symbol tree */
   TINF_TREE dtree; /* dynamic distance tree */
} TINF_DATA;

static TINF_TREE sltree; /* fixed length/symbol tree */
static TINF_TREE sdtree; /* fixed distance tree */

static unsigned char length_bits[30];
static unsigned short length_base[30];
static unsigned char dist_bits[30];
static unsigned short dist_base[30];

static const unsigned char clcidx[] = {
   16, 17, 18, 0, 8, 7, 9, 6,
   10, 5, 11, 4, 12, 3, 13, 2,
   14, 1, 15
};

static void tinf_build_bits_base(unsigned char *bits, unsigned short *base, int delta, int first)
{
   int i, sum;
   for (i = 0; i < delta; ++i) bits[i] = 0;
   for (i = 0; i < 30 - delta; ++i) bits[i + delta] = (unsigned char)(i / delta);
   for (sum = first, i = 0; i < 30; ++i) {
      base[i] = (unsigned short)sum;
      sum += 1 << bits[i];
   }
}

static void tinf_build_fixed_trees(TINF_TREE *lt, TINF_TREE *dt)
{
   int i;
   for (i = 0; i < 7; ++i) lt->table[i] = 0;
   lt->table[7] = 24; lt->table[8] = 152; lt->table[9] = 112;
   for (i = 0; i < 24; ++i) lt->trans[i] = (unsigned short)(256 + i);
   for (i = 0; i < 144; ++i) lt->trans[24 + i] = (unsigned short)i;
   for (i = 0; i < 8; ++i) lt->trans[24 + 144 + i] = (unsigned short)(280 + i);
   for (i = 0; i < 112; ++i) lt->trans[24 + 144 + 8 + i] = (unsigned short)(144 + i);
   for (i = 0; i < 5; ++i) dt->table[i] = 0;
   dt->table[5] = 32;
   for (i = 0; i < 32; ++i) dt->trans[i] = (unsigned short)i;
}

static int tinf_build_tree(TINF_TREE *t, const unsigned char *lengths, unsigned int num, unsigned int max_sym)
{
   unsigned short offs[16];
   unsigned int i, sum, left;
   if (num > max_sym || max_sym > 288) {
      return TINF_DATA_ERROR;
   }
   for (i = 0; i < 16; ++i) t->table[i] = 0;
   for (i = 0; i < num; ++i) {
      if (lengths[i] >= 16) return TINF_DATA_ERROR;
      t->table[lengths[i]]++;
   }
   t->table[0] = 0;

   /* Reject oversubscribed Huffman trees (incomplete trees are allowed per RFC 1951). */
   left = 1;
   for (i = 1; i < 16; ++i) {
      left <<= 1;
      if (t->table[i] > left) return TINF_DATA_ERROR;
      left -= t->table[i];
   }

   for (sum = 0, i = 0; i < 16; ++i) {
      offs[i] = (unsigned short)sum;
      sum += t->table[i];
   }
   if (sum > max_sym) return TINF_DATA_ERROR;

   for (i = 0; i < num; ++i) {
      if (lengths[i]) {
         t->trans[offs[lengths[i]]++] = (unsigned short)i;
      }
   }
   return TINF_OK;
}

static unsigned int tinf_getbit(TINF_DATA *d)
{
   unsigned int bit;
   if (!d->bitcount--) {
      if (d->source >= d->source_end) {
         d->overflow = 1;
         d->bitcount = 0;
         return 0;
      }
      d->tag = *d->source++;
      d->bitcount = 7;
   }
   bit = d->tag & 0x01;
   d->tag >>= 1;
   return bit;
}

static unsigned int tinf_read_bits(TINF_DATA *d, int num, int base)
{
   unsigned int val = 0;
   if (num) {
      unsigned int limit = 1u << num;
      unsigned int mask;
      for (mask = 1u; mask < limit; mask <<= 1) {
         if (tinf_getbit(d)) val += mask;
         if (d->overflow) return 0;
      }
   }
   return val + (unsigned int)base;
}

static int tinf_decode_symbol(TINF_DATA *d, const TINF_TREE *t, unsigned int max_sym)
{
   int sum = 0, cur = 0, len = 0;
   do {
      unsigned int bit = tinf_getbit(d);
      if (d->overflow) return -1;
      cur = 2 * cur + (int)bit;
      ++len;
      if (len >= 16) {
         d->overflow = 1;
         return -1;
      }
      sum += t->table[len];
      cur -= t->table[len];
   } while (cur >= 0);

   {
      int idx = sum + cur;
      if (idx < 0 || (unsigned int)idx >= max_sym) {
         d->overflow = 1;
         return -1;
      }
      return t->trans[idx];
   }
}

static int tinf_decode_trees(TINF_DATA *d, TINF_TREE *lt, TINF_TREE *dt)
{
   TINF_TREE code_tree;
   unsigned char lengths[288 + 32];
   unsigned int hlit, hdist, hclen;
   unsigned int i, num, length;

   hlit = tinf_read_bits(d, 5, 257);
   if (d->overflow || hlit > 286) return TINF_DATA_ERROR;
   hdist = tinf_read_bits(d, 5, 1);
   if (d->overflow || hdist > 30) return TINF_DATA_ERROR;
   hclen = tinf_read_bits(d, 4, 4);
   if (d->overflow || hclen > 19) return TINF_DATA_ERROR;

   for (i = 0; i < 19; ++i) lengths[i] = 0;
   for (i = 0; i < hclen; ++i) {
      unsigned int clen = tinf_read_bits(d, 3, 0);
      if (d->overflow) return TINF_DATA_ERROR;
      lengths[clcidx[i]] = (unsigned char)clen;
   }
   if (tinf_build_tree(&code_tree, lengths, 19, 19) != TINF_OK) {
      return TINF_DATA_ERROR;
   }

   for (num = 0; num < hlit + hdist; ) {
      int sym = tinf_decode_symbol(d, &code_tree, 19);
      if (sym < 0 || d->overflow) return TINF_DATA_ERROR;
      switch (sym) {
      case 16: {
            unsigned char prev;
            if (num == 0) return TINF_DATA_ERROR;
            prev = lengths[num - 1];
            length = tinf_read_bits(d, 2, 3);
            if (d->overflow || length > hlit + hdist - num) return TINF_DATA_ERROR;
            while (length--) lengths[num++] = prev;
         }
         break;
      case 17:
         length = tinf_read_bits(d, 3, 3);
         if (d->overflow || length > hlit + hdist - num) return TINF_DATA_ERROR;
         while (length--) lengths[num++] = 0;
         break;
      case 18:
         length = tinf_read_bits(d, 7, 11);
         if (d->overflow || length > hlit + hdist - num) return TINF_DATA_ERROR;
         while (length--) lengths[num++] = 0;
         break;
      default:
         if (sym > 15) return TINF_DATA_ERROR;
         lengths[num++] = (unsigned char)sym;
         break;
      }
   }

   if (tinf_build_tree(lt, lengths, hlit, 288) != TINF_OK) return TINF_DATA_ERROR;
   if (tinf_build_tree(dt, lengths + hlit, hdist, 32) != TINF_OK) return TINF_DATA_ERROR;
   return TINF_OK;
}

static int tinf_inflate_block_data(TINF_DATA *d, const TINF_TREE *lt, const TINF_TREE *dt)
{
   for (;;) {
      int sym = tinf_decode_symbol(d, lt, 288);
      if (sym < 0 || d->overflow) {
         return TINF_DATA_ERROR;
      }
      if (sym == 256) {
         return TINF_OK;
      }
      if (sym < 256) {
         if (d->dest >= d->dest_end) {
            return TINF_BUF_ERROR;
         }
         *d->dest++ = (unsigned char)sym;
      } else {
         unsigned int length, offs, i;
         int dist;
         if (sym > 285) return TINF_DATA_ERROR;
         sym -= 257;
         length = tinf_read_bits(d, length_bits[sym], length_base[sym]);
         if (d->overflow) return TINF_DATA_ERROR;
         dist = tinf_decode_symbol(d, dt, 32);
         if (dist < 0 || dist >= 30 || d->overflow) return TINF_DATA_ERROR;
         offs = tinf_read_bits(d, dist_bits[dist], dist_base[dist]);
         if (d->overflow) return TINF_DATA_ERROR;
         if (offs == 0 || (size_t)offs > (size_t)(d->dest - d->dest_start)) {
            return TINF_DATA_ERROR;
         }
         if ((size_t)length > (size_t)(d->dest_end - d->dest)) {
            return TINF_BUF_ERROR;
         }
         for (i = 0; i < length; ++i) {
            d->dest[i] = d->dest[(ptrdiff_t)i - (ptrdiff_t)offs];
         }
         d->dest += length;
      }
   }
}

static int tinf_inflate_uncompressed_block(TINF_DATA *d)
{
   unsigned int length, invlength;
   unsigned int i;
   d->bitcount = 0;
   if ((size_t)(d->source_end - d->source) < 4) return TINF_DATA_ERROR;
   length = d->source[1]; length = 256 * length + d->source[0];
   invlength = d->source[3]; invlength = 256 * invlength + d->source[2];
   if (length != (~invlength & 0x0000ffffu)) return TINF_DATA_ERROR;
   d->source += 4;
   if ((size_t)(d->source_end - d->source) < length) return TINF_DATA_ERROR;
   if ((size_t)(d->dest_end - d->dest) < length) return TINF_BUF_ERROR;
   for (i = 0; i < length; ++i) *d->dest++ = *d->source++;
   return TINF_OK;
}

static int tinf_inflate_fixed_block(TINF_DATA *d)
{
   return tinf_inflate_block_data(d, &sltree, &sdtree);
}

static int tinf_inflate_dynamic_block(TINF_DATA *d)
{
   int res = tinf_decode_trees(d, &d->ltree, &d->dtree);
   if (res != TINF_OK) return res;
   return tinf_inflate_block_data(d, &d->ltree, &d->dtree);
}

void tinf_init(void)
{
   tinf_build_fixed_trees(&sltree, &sdtree);
   tinf_build_bits_base(length_bits, length_base, 4, 3);
   tinf_build_bits_base(dist_bits, dist_base, 2, 1);
   length_bits[28] = 0; length_base[28] = 258;
}

int tinf_uncompress(void *dest, unsigned int *destLen, const void *source, unsigned int sourceLen)
{
   TINF_DATA d;
   unsigned int bfinal;

   if (!dest || !destLen || !source) {
      return TINF_DATA_ERROR;
   }

   d.source = (const unsigned char *)source;
   d.source_end = d.source + sourceLen;
   d.tag = 0;
   d.bitcount = 0;
   d.dest = (unsigned char *)dest;
   d.dest_start = d.dest;
   d.dest_end = d.dest + *destLen;
   d.overflow = 0;

   do {
      unsigned int btype;
      int res;
      bfinal = tinf_getbit(&d);
      if (d.overflow) return TINF_DATA_ERROR;
      btype = tinf_read_bits(&d, 2, 0);
      if (d.overflow) return TINF_DATA_ERROR;
      switch (btype) {
      case 0: res = tinf_inflate_uncompressed_block(&d); break;
      case 1: res = tinf_inflate_fixed_block(&d); break;
      case 2: res = tinf_inflate_dynamic_block(&d); break;
      default: return TINF_DATA_ERROR;
      }
      if (res != TINF_OK) return res;
   } while (!bfinal);

   *destLen = (unsigned int)(d.dest - d.dest_start);
   return TINF_OK;
}
