#include "update/apply.h"
#include "update/crypto_detail.h"
#include "update/manifest_detail.h"
#include "common/util.h"
#include "json.hpp"

#include <array>

namespace rb::update {
namespace {
constexpr wchar_t kPendingFile[] = L"pending.json";

struct File {
  HANDLE value;
  ~File() { if (value != INVALID_HANDLE_VALUE) CloseHandle(value); }
};

bool VerifyContents(HANDLE file, const Manifest& manifest, std::string* error) {
  LARGE_INTEGER size{};
  if (!GetFileSizeEx(file, &size) || size.QuadPart < 0 ||
      static_cast<uint64_t>(size.QuadPart) != manifest.size)
    return detail::Error(error, "Update package size mismatch");
  detail::Hash hash;
  std::array<char, 1 << 16> buffer;
  for (;;) {
    DWORD read = 0;
    if (!::ReadFile(file, buffer.data(), static_cast<DWORD>(buffer.size()), &read, nullptr))
      return detail::Error(error, "Could not read update package");
    if (!read) break;
    if (!hash.Add({buffer.data(), read})) return detail::Error(error, "Could not hash update package");
  }
  detail::Digest digest{};
  if (!hash.Finish(digest)) return detail::Error(error, "Could not hash update package");
  if (!IEquals(ToHex(digest.data(), digest.size()), manifest.sha256))
    return detail::Error(error, "Update package SHA-256 mismatch");
  return true;
}

bool Publish(const std::filesystem::path& directory, std::string_view text, std::string* error) {
  std::error_code ec;
  std::filesystem::create_directories(directory, ec);
  if (ec) return detail::Error(error, "Could not create staging directory");
  uint8_t random[16];
  if (BCryptGenRandom(nullptr, random, sizeof random, BCRYPT_USE_SYSTEM_PREFERRED_RNG) != 0)
    return detail::Error(error, "Could not generate staging file name");
  const auto temporary = directory / ("pending-" + ToHex(random, sizeof random) + ".tmp");
  const auto pending = directory / kPendingFile;
  bool written = false;
  {
    const File file{CreateFileW(temporary.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW,
                               FILE_ATTRIBUTE_NORMAL, nullptr)};
    if (file.value == INVALID_HANDLE_VALUE)
      return detail::Error(error, "Could not create pending update record");
    DWORD bytes = 0;
    written = WriteFile(file.value, text.data(), static_cast<DWORD>(text.size()), &bytes, nullptr) &&
              bytes == text.size() && FlushFileBuffers(file.value);
  }
  if (written && MoveFileExW(temporary.c_str(), pending.c_str(),
                             MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) return true;
  DeleteFileW(temporary.c_str());
  return detail::Error(error, "Could not publish pending.json");
}
}

bool VerifyPackage(const std::filesystem::path& zip_path, const Manifest& manifest, std::string* error) {
  if (error) error->clear();
  if (!manifest.size || !detail::ValidSha256(manifest.sha256))
    return detail::Error(error, "Invalid package metadata");
  const File file{CreateFileW(zip_path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                             FILE_FLAG_SEQUENTIAL_SCAN, nullptr)};
  if (file.value == INVALID_HANDLE_VALUE) return detail::Error(error, "Could not open update package");
  return VerifyContents(file.value, manifest, error);
}

bool StagePackage(const std::filesystem::path& zip_path, const std::filesystem::path& staging_dir,
                  const Manifest& manifest, std::string* error) {
  if (error) error->clear();
  try {
    if (staging_dir.empty() || !detail::ValidVersion(manifest.version) ||
        !manifest.size || !detail::ValidSha256(manifest.sha256))
      return detail::Error(error, "Invalid staging directory or package metadata");
    std::error_code ec;
    auto absolute = std::filesystem::absolute(zip_path, ec);
    if (ec) return detail::Error(error, "Could not resolve update package path");
    const File file{CreateFileW(absolute.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                               FILE_FLAG_SEQUENTIAL_SCAN, nullptr)};
    if (file.value == INVALID_HANDLE_VALUE) return detail::Error(error, "Could not open update package");
    if (!VerifyContents(file.value, manifest, error)) return false;
    const auto record = nlohmann::json{{"version", manifest.version}, {"zip_path", WideToUtf8(absolute.native())},
                                       {"sha256", ToLower(manifest.sha256)}}.dump(2);
    return Publish(staging_dir, record, error);
  } catch (...) {
    return detail::Error(error, "Could not stage update package");
  }
}

std::optional<PendingUpdate> ReadPending(const std::filesystem::path& staging_dir, std::string* error) {
  if (error) error->clear();
  try {
    if (staging_dir.empty()) throw std::invalid_argument("Missing staging directory");
    const auto path = staging_dir / kPendingFile;
    std::error_code ec;
    if (!std::filesystem::exists(path, ec) && !ec) return {};
    const auto size = std::filesystem::file_size(path, ec);
    if (ec || size > 1024 * 1024) throw std::invalid_argument("Invalid pending file size");
    const auto text = rb::ReadFile(path);
    if (!text) throw std::invalid_argument("Cannot read pending file");
    const auto j = nlohmann::json::parse(*text);
    const auto raw_path = j.at("zip_path").get<std::string>();
    if (raw_path.find('\0') != raw_path.npos) throw std::invalid_argument("Invalid package path");
    PendingUpdate pending{j.at("version").get<std::string>(), std::filesystem::path(Utf8ToWide(raw_path)),
                          j.at("sha256").get<std::string>()};
    if (!pending.zip_path.is_absolute() || !detail::ValidVersion(pending.version) ||
        !detail::ValidSha256(pending.sha256)) throw std::invalid_argument("Invalid pending record");
    return pending;
  } catch (...) {
    detail::Error(error, "Invalid or unreadable pending.json");
    return {};
  }
}

bool ClearPending(const std::filesystem::path& staging_dir, std::string* error) {
  if (error) error->clear();
  try {
    if (staging_dir.empty()) return detail::Error(error, "Missing staging directory");
    if (DeleteFileW((staging_dir / kPendingFile).c_str())) return true;
    const auto status = GetLastError();
    if (status == ERROR_FILE_NOT_FOUND || status == ERROR_PATH_NOT_FOUND) return true;
  } catch (...) {
    return detail::Error(error, "Could not clear pending.json");
  }
  return detail::Error(error, "Could not clear pending.json");
}
}
