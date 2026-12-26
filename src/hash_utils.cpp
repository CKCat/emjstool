#include "hash_utils.h"
#include <climits>
#include <mutex>
#include <unordered_map>
#include <vector>

namespace HashTools {

namespace {

static constexpr char kHexLower[] = "0123456789abcdef";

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
  ScopedAlgHandle(ScopedAlgHandle &&other) noexcept : handle(other.handle) {
    other.handle = nullptr;
  }
  ScopedAlgHandle &operator=(ScopedAlgHandle &&other) noexcept {
    if (this != &other) {
      if (handle != nullptr) {
        BCryptCloseAlgorithmProvider(handle, 0);
      }
      handle = other.handle;
      other.handle = nullptr;
    }
    return *this;
  }
};

struct ScopedHashHandle {
  BCRYPT_HASH_HANDLE handle = nullptr;
  ~ScopedHashHandle() {
    if (handle != nullptr) {
      BCryptDestroyHash(handle);
    }
  }
  ScopedHashHandle() = default;
  ScopedHashHandle(const ScopedHashHandle &) = delete;
  ScopedHashHandle &operator=(const ScopedHashHandle &) = delete;
};

struct CachedAlg {
  ScopedAlgHandle alg;
  DWORD cbHashObject = 0;
  DWORD cbHash = 0;
};

const CachedAlg *GetCachedAlg(LPCWSTR algo) {
  static std::mutex mtx;
  static std::unordered_map<std::wstring, CachedAlg> cache;

  if (algo == nullptr)
    return nullptr;

  std::lock_guard<std::mutex> lock(mtx);
  auto it = cache.find(algo);
  if (it != cache.end())
    return &it->second;

  BCRYPT_ALG_HANDLE rawHandle = nullptr;
  if (!BCRYPT_SUCCESS(BCryptOpenAlgorithmProvider(&rawHandle, algo, nullptr, 0))) {
    return nullptr;
  }

  CachedAlg entry;
  entry.alg = ScopedAlgHandle(rawHandle);
  DWORD cbData = 0;
  if (!BCRYPT_SUCCESS(BCryptGetProperty(
          entry.alg.handle, BCRYPT_OBJECT_LENGTH,
          reinterpret_cast<PBYTE>(&entry.cbHashObject), sizeof(DWORD), &cbData,
          0)) ||
      !BCRYPT_SUCCESS(BCryptGetProperty(
          entry.alg.handle, BCRYPT_HASH_LENGTH,
          reinterpret_cast<PBYTE>(&entry.cbHash), sizeof(DWORD), &cbData, 0))) {
    return nullptr;
  }

  auto inserted = cache.emplace(algo, std::move(entry));
  return &inserted.first->second;
}

} // namespace

std::string ComputeHashBytes(LPCWSTR algo, const std::string &input) {
  const CachedAlg *alg = GetCachedAlg(algo);
  if (alg == nullptr)
    return {};

  std::vector<BYTE> hashObject(alg->cbHashObject);
  std::vector<BYTE> hash(alg->cbHash);
  ScopedHashHandle hashHandle;

  if (!BCRYPT_SUCCESS(BCryptCreateHash(alg->alg.handle, &hashHandle.handle,
                                       hashObject.data(), alg->cbHashObject,
                                       nullptr, 0, 0))) {
    return {};
  }

  size_t offset = 0;
  const size_t total = input.size();
  while (offset < total) {
    const size_t remaining = total - offset;
    const ULONG chunk = (remaining > static_cast<size_t>(ULONG_MAX))
                            ? ULONG_MAX
                            : static_cast<ULONG>(remaining);
    if (!BCRYPT_SUCCESS(BCryptHashData(
            hashHandle.handle,
            reinterpret_cast<PBYTE>(const_cast<char *>(input.data() + offset)),
            chunk, 0))) {
      return {};
    }
    offset += chunk;
  }

  if (!BCRYPT_SUCCESS(
          BCryptFinishHash(hashHandle.handle, hash.data(), alg->cbHash, 0))) {
    return {};
  }

  return std::string(reinterpret_cast<const char *>(hash.data()), alg->cbHash);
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
