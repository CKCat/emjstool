#include "hash_utils.h"
#include <climits>
#include <mutex>
#include <unordered_map>
#include <vector>

namespace HashTools {

namespace {

static constexpr char HEX_LOWER[] = "0123456789abcdef";

struct CachedAlg {
  BCRYPT_ALG_HANDLE hAlg = NULL;
  DWORD cbHashObject = 0;
  DWORD cbHash = 0;
};

const CachedAlg *GetCachedAlg(LPCWSTR algo) {
  static std::mutex mtx;
  static std::unordered_map<std::wstring, CachedAlg> cache;

  if (!algo)
    return nullptr;

  std::lock_guard<std::mutex> lock(mtx);
  auto it = cache.find(algo);
  if (it != cache.end())
    return &it->second;

  CachedAlg entry;
  DWORD cbData = 0;
  if (!BCRYPT_SUCCESS(BCryptOpenAlgorithmProvider(&entry.hAlg, algo, NULL, 0))) {
    return nullptr;
  }
  if (!BCRYPT_SUCCESS(BCryptGetProperty(entry.hAlg, BCRYPT_OBJECT_LENGTH,
                                        reinterpret_cast<PBYTE>(&entry.cbHashObject),
                                        sizeof(DWORD), &cbData, 0)) ||
      !BCRYPT_SUCCESS(BCryptGetProperty(entry.hAlg, BCRYPT_HASH_LENGTH,
                                        reinterpret_cast<PBYTE>(&entry.cbHash),
                                        sizeof(DWORD), &cbData, 0))) {
    BCryptCloseAlgorithmProvider(entry.hAlg, 0);
    return nullptr;
  }

  auto inserted = cache.emplace(algo, entry);
  return &inserted.first->second;
}

} // namespace

std::string ComputeHash(LPCWSTR algo, const std::string &input) {
  const CachedAlg *alg = GetCachedAlg(algo);
  if (!alg)
    return {};

  std::vector<BYTE> hashObject(alg->cbHashObject);
  std::vector<BYTE> hash(alg->cbHash);
  BCRYPT_HASH_HANDLE hHash = NULL;
  std::string result;

  if (BCRYPT_SUCCESS(BCryptCreateHash(alg->hAlg, &hHash, hashObject.data(),
                                      alg->cbHashObject, NULL, 0, 0))) {
    bool ok = true;
    size_t offset = 0;
    const size_t total = input.size();
    while (offset < total) {
      const size_t remaining = total - offset;
      const ULONG chunk = (remaining > static_cast<size_t>(ULONG_MAX))
                              ? ULONG_MAX
                              : static_cast<ULONG>(remaining);
      if (!BCRYPT_SUCCESS(BCryptHashData(
              hHash,
              reinterpret_cast<PBYTE>(const_cast<char *>(input.data() + offset)),
              chunk, 0))) {
        ok = false;
        break;
      }
      offset += chunk;
    }

    if (ok && BCRYPT_SUCCESS(BCryptFinishHash(hHash, hash.data(), alg->cbHash, 0))) {
      result.resize(static_cast<size_t>(alg->cbHash) * 2);
      for (DWORD i = 0; i < alg->cbHash; ++i) {
        result[static_cast<size_t>(i) * 2] = HEX_LOWER[hash[i] >> 4];
        result[static_cast<size_t>(i) * 2 + 1] = HEX_LOWER[hash[i] & 0x0F];
      }
    }
    BCryptDestroyHash(hHash);
  }

  return result;
}

std::string md5(const std::string &input) {
  return ComputeHash(BCRYPT_MD5_ALGORITHM, input);
}

std::string sha1(const std::string &input) {
  return ComputeHash(BCRYPT_SHA1_ALGORITHM, input);
}

std::string sha256(const std::string &input) {
  return ComputeHash(BCRYPT_SHA256_ALGORITHM, input);
}

std::string sha512(const std::string &input) {
  return ComputeHash(BCRYPT_SHA512_ALGORITHM, input);
}

} // namespace HashTools
