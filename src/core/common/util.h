// Small shared helpers for rb_core. No CEF dependency.
#pragma once
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace rb {

std::wstring Utf8ToWide(std::string_view s);
std::string WideToUtf8(std::wstring_view s);

// Unix time, seconds / milliseconds.
int64_t NowSec();
int64_t NowMs();

std::string ToHex(const uint8_t* data, size_t len);
std::string ToLower(std::string s);
std::string Trim(std::string_view s);
std::vector<std::string> Split(std::string_view s, char sep, bool keep_empty = false);
bool StartsWith(std::string_view s, std::string_view prefix);
bool EndsWith(std::string_view s, std::string_view suffix);
bool IEquals(std::string_view a, std::string_view b);

// Percent-decoding / base64 (standard and url-safe alphabets, padding optional).
std::string UrlDecode(std::string_view s);
std::string UrlEncode(std::string_view s);
std::optional<std::string> Base64Decode(std::string_view s);
std::string Base64Encode(std::string_view s);

// Incremental SHA-256 (Windows CNG).
class Sha256 {
 public:
  Sha256();
  ~Sha256();
  Sha256(const Sha256&) = delete;
  Sha256& operator=(const Sha256&) = delete;
  void Update(const void* data, size_t len);
  std::string FinalHex();  // call once
  std::vector<uint8_t> Final();

 private:
  void* alg_ = nullptr;
  void* hash_ = nullptr;
};
std::string Sha256Hex(std::string_view data);
// Empty optional on I/O error.
std::optional<std::string> Sha256File(const std::filesystem::path& p);

// Whole-file helpers (binary). Write is atomic (temp file + rename).
std::optional<std::string> ReadFile(const std::filesystem::path& p);
bool WriteFileAtomic(const std::filesystem::path& p, std::string_view data);

// Host of an http(s) URL, lower-case, without port; empty if not parseable.
std::string UrlHost(std::string_view url);

// Replaces characters that are invalid in Windows file names, trims dots/spaces,
// avoids reserved device names, limits length. Never returns an empty string.
std::string SanitizeFileName(std::string_view name);

// Append-only diagnostics log shared by all modules (thread safe).
void LogInit(const std::filesystem::path& file);
void Log(const char* module, const std::string& msg);

}  // namespace rb
