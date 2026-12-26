#include "hash_utils.h"

#include <climits>
#include <cwchar>
#include <vector>

namespace HashTools {

namespace {

constexpr char kHexLower[] = "0123456789abcdef";
constexpr size_t kStandardAlgCount = 4;
constexpr size_t kStackHashObjBytes = 512;
constexpr size_t kStackHashDigestBytes = 64;

const LPCWSTR kStandardAlgNames[kStandardAlgCount] = {
    BCRYPT_MD5_ALGORITHM,
    BCRYPT_SHA1_ALGORITHM,
    BCRYPT_SHA256_ALGORITHM,
    BCRYPT_SHA512_ALGORITHM,
};

struct AlgSlot {
  BCRYPT_ALG_HANDLE handle;
  DWORD cbHashObject;
  DWORD cbHash;
};

// Trivially destructible cache: no destructor runs under Loader Lock during DLL_PROCESS_DETACH.
SRWLOCK s_alg_lock = SRWLOCK_INIT;
AlgSlot s_alg_slots[kStandardAlgCount] = {};

struct ScopedAlgHandle {
  BCRYPT_ALG_HANDLE handle = nullptr;
  ScopedAlgHandle() = default;
  explicit ScopedAlgHandle(BCRYPT_ALG_HANDLE h) noexcept : handle(h) {}
  ~ScopedAlgHandle() {
    if (handle != nullptr) {
      BCryptCloseAlgorithmProvider(handle, 0);
    }
  }
  ScopedAlgHandle(const ScopedAlgHandle &) = delete;
  ScopedAlgHandle &operator=(const ScopedAlgHandle &) = delete;
};

struct ScopedHashHandle {
  BCRYPT_HASH_HANDLE handle = nullptr;
  ScopedHashHandle() = default;
  ~ScopedHashHandle() {
    if (handle != nullptr) {
      BCryptDestroyHash(handle);
    }
  }
  ScopedHashHandle(const ScopedHashHandle &) = delete;
  ScopedHashHandle &operator=(const ScopedHashHandle &) = delete;
};

struct SharedSrwLock {
  PSRWLOCK lock = nullptr;
  explicit SharedSrwLock(PSRWLOCK l) noexcept : lock(l) {
    AcquireSRWLockShared(lock);
  }
  ~SharedSrwLock() {
    if (lock != nullptr)
      ReleaseSRWLockShared(lock);
  }
};

struct ExclusiveSrwLock {
  PSRWLOCK lock = nullptr;
  explicit ExclusiveSrwLock(PSRWLOCK l) noexcept : lock(l) {
    AcquireSRWLockExclusive(lock);
  }
  ~ExclusiveSrwLock() {
    if (lock != nullptr)
      ReleaseSRWLockExclusive(lock);
  }
};

int FindStandardSlot(LPCWSTR algo) noexcept {
  for (size_t i = 0; i < kStandardAlgCount; ++i) {
    if (algo == kStandardAlgNames[i] ||
        std::wcscmp(algo, kStandardAlgNames[i]) == 0) {
      return static_cast<int>(i);
    }
  }
  return -1;
}

bool OpenAlgProperties(LPCWSTR algo, AlgSlot &out_slot) noexcept {
  BCRYPT_ALG_HANDLE raw_handle = nullptr;
  if (!BCRYPT_SUCCESS(
          BCryptOpenAlgorithmProvider(&raw_handle, algo, nullptr, 0))) {
    return false;
  }
  DWORD cb_obj = 0;
  DWORD cb_hash = 0;
  DWORD cb_data = 0;
  const bool ok =
      BCRYPT_SUCCESS(BCryptGetProperty(raw_handle, BCRYPT_OBJECT_LENGTH,
                                       reinterpret_cast<PBYTE>(&cb_obj),
                                       sizeof(DWORD), &cb_data, 0)) &&
      BCRYPT_SUCCESS(BCryptGetProperty(raw_handle, BCRYPT_HASH_LENGTH,
                                       reinterpret_cast<PBYTE>(&cb_hash),
                                       sizeof(DWORD), &cb_data, 0));
  if (!ok) {
    BCryptCloseAlgorithmProvider(raw_handle, 0);
    return false;
  }
  out_slot = {raw_handle, cb_obj, cb_hash};
  return true;
}

bool HashDataAndFinish(BCRYPT_HASH_HANDLE hash_handle, const std::string &input,
                       PBYTE hash_buf, DWORD cb_hash) {
  size_t offset = 0;
  const size_t total = input.size();
  while (offset < total) {
    const size_t remaining = total - offset;
    const ULONG chunk = (remaining > static_cast<size_t>(ULONG_MAX))
                            ? ULONG_MAX
                            : static_cast<ULONG>(remaining);
    if (!BCRYPT_SUCCESS(BCryptHashData(
            hash_handle,
            reinterpret_cast<PBYTE>(const_cast<char *>(input.data() + offset)),
            chunk, 0))) {
      return false;
    }
    offset += chunk;
  }
  return BCRYPT_SUCCESS(BCryptFinishHash(hash_handle, hash_buf, cb_hash, 0));
}

} // namespace

void Shutdown() noexcept {
  ExclusiveSrwLock lock(&s_alg_lock);
  for (size_t i = 0; i < kStandardAlgCount; ++i) {
    if (s_alg_slots[i].handle != nullptr) {
      BCryptCloseAlgorithmProvider(s_alg_slots[i].handle, 0);
      s_alg_slots[i] = {};
    }
  }
}

std::string ComputeHashBytes(LPCWSTR algo, const std::string &input) {
  if (algo == nullptr)
    return {};

  BYTE stack_obj[kStackHashObjBytes];
  BYTE stack_hash[kStackHashDigestBytes];
  std::vector<BYTE> heap_obj;
  std::vector<BYTE> heap_hash;
  ScopedHashHandle hash_handle;
  DWORD cb_hash = 0;

  auto prepare_buffers = [&](DWORD req_obj, DWORD req_hash, PBYTE &out_obj,
                             PBYTE &out_hash) {
    if (req_obj <= sizeof(stack_obj)) {
      out_obj = stack_obj;
    } else {
      heap_obj.resize(req_obj);
      out_obj = heap_obj.data();
    }
    if (req_hash <= sizeof(stack_hash)) {
      out_hash = stack_hash;
    } else {
      heap_hash.resize(req_hash);
      out_hash = heap_hash.data();
    }
  };

  PBYTE obj_buf = nullptr;
  PBYTE hash_buf = nullptr;

  const int slot_idx = FindStandardSlot(algo);
  if (slot_idx >= 0) {
    bool created = false;
    {
      SharedSrwLock shared(&s_alg_lock);
      const AlgSlot &slot = s_alg_slots[slot_idx];
      if (slot.handle != nullptr) {
        cb_hash = slot.cbHash;
        prepare_buffers(slot.cbHashObject, slot.cbHash, obj_buf, hash_buf);
        created = BCRYPT_SUCCESS(BCryptCreateHash(slot.handle,
                                                  &hash_handle.handle, obj_buf,
                                                  slot.cbHashObject, nullptr, 0,
                                                  0));
        if (!created)
          return {};
      }
    }
    if (!created) {
      ExclusiveSrwLock excl(&s_alg_lock);
      AlgSlot &slot = s_alg_slots[slot_idx];
      if (slot.handle == nullptr && !OpenAlgProperties(algo, slot)) {
        return {};
      }
      cb_hash = slot.cbHash;
      prepare_buffers(slot.cbHashObject, slot.cbHash, obj_buf, hash_buf);
      if (!BCRYPT_SUCCESS(BCryptCreateHash(slot.handle, &hash_handle.handle,
                                           obj_buf, slot.cbHashObject, nullptr,
                                           0, 0))) {
        return {};
      }
    }
  } else {
    AlgSlot temp_slot{};
    if (!OpenAlgProperties(algo, temp_slot))
      return {};
    ScopedAlgHandle temp_alg(temp_slot.handle);
    cb_hash = temp_slot.cbHash;
    prepare_buffers(temp_slot.cbHashObject, temp_slot.cbHash, obj_buf,
                    hash_buf);
    if (!BCRYPT_SUCCESS(BCryptCreateHash(temp_alg.handle, &hash_handle.handle,
                                         obj_buf, temp_slot.cbHashObject,
                                         nullptr, 0, 0))) {
      return {};
    }
  }

  if (!HashDataAndFinish(hash_handle.handle, input, hash_buf, cb_hash))
    return {};

  return std::string(reinterpret_cast<const char *>(hash_buf), cb_hash);
}

std::string ComputeHash(LPCWSTR algo, const std::string &input) {
  const std::string raw = ComputeHashBytes(algo, input);
  if (raw.empty())
    return {};
  std::string result(raw.size() * 2, '\0');
  for (size_t i = 0; i < raw.size(); ++i) {
    const unsigned char b = static_cast<unsigned char>(raw[i]);
    result[i * 2] = kHexLower[b >> 4];
    result[i * 2 + 1] = kHexLower[b & 0x0F];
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
