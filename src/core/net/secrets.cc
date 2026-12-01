#include "net/secrets.h"
#include "common/util.h"

#include <windows.h>
#include <wincrypt.h>

#include <limits>
#include <memory>

namespace rb::net::secrets {
namespace {
constexpr std::string_view kPrefix = "dpapi:v1:";
constexpr std::string_view kEntropy = "CefBrowser proxy profile v1";

DATA_BLOB Blob(std::string_view value) {
  return {static_cast<DWORD>(value.size()), reinterpret_cast<BYTE*>(const_cast<char*>(value.data()))};
}
}

bool IsProtected(std::string_view value) { return StartsWith(value, kPrefix); }

std::optional<std::string> Protect(std::string_view plain) {
  if (plain.size() > (std::numeric_limits<DWORD>::max)()) return {};
  auto input = Blob(plain.empty() ? std::string_view("") : plain);
  auto entropy = Blob(kEntropy);
  DATA_BLOB output{};
  if (!CryptProtectData(&input, nullptr, &entropy, nullptr, nullptr,
                        CRYPTPROTECT_UI_FORBIDDEN, &output)) return {};
  const std::unique_ptr<void, decltype(&LocalFree)> release(output.pbData, LocalFree);
  auto encoded = Base64Encode({reinterpret_cast<char*>(output.pbData), output.cbData});
  if (encoded.empty()) return {};
  return std::string(kPrefix) + encoded;
}

std::optional<std::string> Unprotect(std::string_view blob) {
  if (!IsProtected(blob)) return {};
  blob.remove_prefix(kPrefix.size());
  if (blob.empty() || blob.size() > (std::numeric_limits<DWORD>::max)()) return {};
  auto decoded = Base64Decode(blob);
  if (!decoded || decoded->empty() || Base64Encode(*decoded) != blob) return {};
  auto input = Blob(*decoded);
  auto entropy = Blob(kEntropy);
  DATA_BLOB output{};
  if (!CryptUnprotectData(&input, nullptr, &entropy, nullptr, nullptr,
                          CRYPTPROTECT_UI_FORBIDDEN, &output)) return {};
  const std::unique_ptr<void, decltype(&LocalFree)> release(output.pbData, LocalFree);
  std::string plain;
  if (output.cbData) {
    plain.assign(reinterpret_cast<char*>(output.pbData), output.cbData);
    SecureZeroMemory(output.pbData, output.cbData);
  }
  return plain;
}
}
