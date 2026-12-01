#include "update/sig.h"
#include "update/crypto_detail.h"
#include "common/util.h"

#include <algorithm>
#include <cstring>
#include <limits>

namespace rb::update {
namespace detail {
Algorithm::Algorithm(const wchar_t* name) { BCryptOpenAlgorithmProvider(&value, name, nullptr, 0); }
Algorithm::~Algorithm() { if (value) BCryptCloseAlgorithmProvider(value, 0); }

Hash::Hash() {
  valid_ = algorithm_.value && BCryptCreateHash(algorithm_.value, &hash_, nullptr, 0, nullptr, 0, 0) == 0;
}
Hash::~Hash() { if (hash_) BCryptDestroyHash(hash_); }
bool Hash::Add(std::string_view bytes) {
  if (!valid_) return false;
  while (!bytes.empty()) {
    const auto count = (std::min)(bytes.size(), static_cast<size_t>((std::numeric_limits<ULONG>::max)()));
    if (BCryptHashData(hash_, reinterpret_cast<PUCHAR>(const_cast<char*>(bytes.data())),
                       static_cast<ULONG>(count), 0) != 0) {
      valid_ = false;
      return false;
    }
    bytes.remove_prefix(count);
  }
  return true;
}
bool Hash::Finish(Digest& digest) {
  if (!valid_) return false;
  valid_ = false;
  return BCryptFinishHash(hash_, digest.data(), static_cast<ULONG>(digest.size()), 0) == 0;
}

bool Error(std::string* error, std::string_view message) {
  if (error) *error = message;
  return false;
}
}

namespace {
constexpr size_t kCoordinateSize = 32;
constexpr size_t kSignatureSize = 2 * kCoordinateSize;

struct Key {
  BCRYPT_KEY_HANDLE value = nullptr;
  ~Key() { if (value) BCryptDestroyKey(value); }
};

struct SensitiveBlob {
  std::string bytes;
  ~SensitiveBlob() { if (!bytes.empty()) SecureZeroMemory(bytes.data(), bytes.size()); }
};

bool ImportKey(BCRYPT_ALG_HANDLE algorithm, std::string_view base64, bool is_private, Key& key) {
  const size_t size = sizeof(BCRYPT_ECCKEY_BLOB) + (is_private ? 3 : 2) * kCoordinateSize;
  if (!algorithm || base64.size() > 512) return false;
  auto decoded = Base64Decode(base64);
  if (!decoded) return false;
  SensitiveBlob blob{std::move(*decoded)};
  if (blob.bytes.size() != size) return false;
  BCRYPT_ECCKEY_BLOB header{};
  std::memcpy(&header, blob.bytes.data(), sizeof header);
  if (header.cbKey != kCoordinateSize || header.dwMagic !=
      (is_private ? BCRYPT_ECDSA_PRIVATE_P256_MAGIC : BCRYPT_ECDSA_PUBLIC_P256_MAGIC)) return false;
  return BCryptImportKeyPair(algorithm, nullptr,
                             is_private ? BCRYPT_ECCPRIVATE_BLOB : BCRYPT_ECCPUBLIC_BLOB,
                             &key.value, reinterpret_cast<PUCHAR>(blob.bytes.data()),
                             static_cast<ULONG>(size), 0) == 0;
}

std::string ExportKey(const Key& key, bool is_private) {
  const auto* type = is_private ? BCRYPT_ECCPRIVATE_BLOB : BCRYPT_ECCPUBLIC_BLOB;
  ULONG size = 0;
  if (BCryptExportKey(key.value, nullptr, type, nullptr, 0, &size, 0) != 0 || !size) return {};
  SensitiveBlob blob{std::string(size, '\0')};
  if (BCryptExportKey(key.value, nullptr, type, reinterpret_cast<PUCHAR>(blob.bytes.data()),
                      size, &size, 0) != 0) return {};
  return Base64Encode(std::string_view(blob.bytes).substr(0, size));
}

bool HashData(std::string_view data, detail::Digest& digest) {
  detail::Hash hash;
  return hash.Add(data) && hash.Finish(digest);
}
}

bool GenerateKeyPair(std::string* priv_b64, std::string* pub_b64) {
  if (!priv_b64 || !pub_b64 || priv_b64 == pub_b64) return false;
  detail::Algorithm algorithm(BCRYPT_ECDSA_P256_ALGORITHM);
  Key key;
  if (!algorithm.value || BCryptGenerateKeyPair(algorithm.value, &key.value, 256, 0) != 0 ||
      BCryptFinalizeKeyPair(key.value, 0) != 0) return false;
  SensitiveBlob private_key{ExportKey(key, true)};
  auto public_key = ExportKey(key, false);
  if (private_key.bytes.empty() || public_key.empty()) return false;
  *priv_b64 = std::move(private_key.bytes);
  *pub_b64 = std::move(public_key);
  return true;
}

std::string Sign(std::string_view priv_b64, std::string_view data) {
  detail::Algorithm algorithm(BCRYPT_ECDSA_P256_ALGORITHM);
  Key key;
  detail::Digest digest{};
  std::string signature(kSignatureSize, '\0');
  ULONG size = 0;
  if (!ImportKey(algorithm.value, priv_b64, true, key) || !HashData(data, digest) ||
      BCryptSignHash(key.value, nullptr, digest.data(), static_cast<ULONG>(digest.size()),
                     reinterpret_cast<PUCHAR>(signature.data()), static_cast<ULONG>(signature.size()),
                     &size, 0) != 0 || size != kSignatureSize) return {};
  return Base64Encode(signature);
}

bool Verify(std::string_view pub_b64, std::string_view data, std::string_view sig_b64) {
  if (sig_b64.size() > 128) return false;
  auto signature = Base64Decode(sig_b64);
  if (!signature || signature->size() != kSignatureSize || Base64Encode(*signature) != sig_b64)
    return false;
  detail::Algorithm algorithm(BCRYPT_ECDSA_P256_ALGORITHM);
  Key key;
  detail::Digest digest{};
  return ImportKey(algorithm.value, pub_b64, false, key) && HashData(data, digest) &&
      BCryptVerifySignature(key.value, nullptr, digest.data(), static_cast<ULONG>(digest.size()),
                            reinterpret_cast<PUCHAR>(signature->data()),
                            static_cast<ULONG>(signature->size()), 0) == 0;
}
}
