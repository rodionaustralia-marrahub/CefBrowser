#include "common/util.h"

#include <windows.h>
#include <bcrypt.h>
#include <wincrypt.h>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <fstream>
#include <mutex>

namespace rb {

std::wstring Utf8ToWide(std::string_view s) {
  if (s.empty()) return {};
  int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), nullptr, 0);
  std::wstring w(n, L'\0');
  MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), w.data(), n);
  return w;
}

std::string WideToUtf8(std::wstring_view s) {
  if (s.empty()) return {};
  int n = WideCharToMultiByte(CP_UTF8, 0, s.data(), (int)s.size(), nullptr, 0, nullptr, nullptr);
  std::string out(n, '\0');
  WideCharToMultiByte(CP_UTF8, 0, s.data(), (int)s.size(), out.data(), n, nullptr, nullptr);
  return out;
}

int64_t NowMs() {
  using namespace std::chrono;
  return duration_cast<milliseconds>(system_clock::now().time_since_epoch()).count();
}
int64_t NowSec() { return NowMs() / 1000; }

std::string ToHex(const uint8_t* data, size_t len) {
  static const char* d = "0123456789abcdef";
  std::string s(len * 2, '0');
  for (size_t i = 0; i < len; ++i) {
    s[2 * i] = d[data[i] >> 4];
    s[2 * i + 1] = d[data[i] & 15];
  }
  return s;
}

std::string ToLower(std::string s) {
  for (auto& c : s) if (c >= 'A' && c <= 'Z') c = char(c - 'A' + 'a');
  return s;
}

std::string Trim(std::string_view s) {
  const char* ws = " \t\r\n";
  auto b = s.find_first_not_of(ws);
  if (b == std::string_view::npos) return {};
  auto e = s.find_last_not_of(ws);
  return std::string(s.substr(b, e - b + 1));
}

std::vector<std::string> Split(std::string_view s, char sep, bool keep_empty) {
  std::vector<std::string> out;
  size_t pos = 0;
  while (pos <= s.size()) {
    size_t n = s.find(sep, pos);
    if (n == std::string_view::npos) n = s.size();
    if (n > pos || keep_empty) out.emplace_back(s.substr(pos, n - pos));
    pos = n + 1;
  }
  return out;
}

bool StartsWith(std::string_view s, std::string_view p) { return s.size() >= p.size() && s.substr(0, p.size()) == p; }
bool EndsWith(std::string_view s, std::string_view x) { return s.size() >= x.size() && s.substr(s.size() - x.size()) == x; }
bool IEquals(std::string_view a, std::string_view b) {
  return a.size() == b.size() && ToLower(std::string(a)) == ToLower(std::string(b));
}

std::string UrlDecode(std::string_view s) {
  auto hex = [](char c) -> int {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
  };
  std::string out;
  for (size_t i = 0; i < s.size(); ++i) {
    if (s[i] == '%' && i + 2 < s.size() && hex(s[i + 1]) >= 0 && hex(s[i + 2]) >= 0) {
      out += char(hex(s[i + 1]) * 16 + hex(s[i + 2]));
      i += 2;
    } else {
      out += s[i];
    }
  }
  return out;
}

std::string UrlEncode(std::string_view s) {
  std::string out;
  char buf[4];
  for (unsigned char c : s) {
    if (isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~') out += char(c);
    else { snprintf(buf, sizeof buf, "%%%02X", c); out += buf; }
  }
  return out;
}

std::optional<std::string> Base64Decode(std::string_view in) {
  std::string s;
  for (char c : in) {
    if (c == '-') c = '+';
    else if (c == '_') c = '/';
    if (c == '\r' || c == '\n' || c == ' ' || c == '=') continue;
    s += c;
  }
  while (s.size() % 4) s += '=';
  DWORD n = 0;
  if (!CryptStringToBinaryA(s.data(), (DWORD)s.size(), CRYPT_STRING_BASE64, nullptr, &n, nullptr, nullptr)) return std::nullopt;
  std::string out(n, '\0');
  if (!CryptStringToBinaryA(s.data(), (DWORD)s.size(), CRYPT_STRING_BASE64, (BYTE*)out.data(), &n, nullptr, nullptr)) return std::nullopt;
  out.resize(n);
  return out;
}

std::string Base64Encode(std::string_view s) {
  DWORD n = 0;
  CryptBinaryToStringA((const BYTE*)s.data(), (DWORD)s.size(), CRYPT_STRING_BASE64 | CRYPT_STRING_NOCRLF, nullptr, &n);
  std::string out(n, '\0');
  CryptBinaryToStringA((const BYTE*)s.data(), (DWORD)s.size(), CRYPT_STRING_BASE64 | CRYPT_STRING_NOCRLF, out.data(), &n);
  out.resize(n);
  return out;
}

Sha256::Sha256() {
  BCryptOpenAlgorithmProvider((BCRYPT_ALG_HANDLE*)&alg_, BCRYPT_SHA256_ALGORITHM, nullptr, 0);
  BCryptCreateHash((BCRYPT_ALG_HANDLE)alg_, (BCRYPT_HASH_HANDLE*)&hash_, nullptr, 0, nullptr, 0, 0);
}
Sha256::~Sha256() {
  if (hash_) BCryptDestroyHash((BCRYPT_HASH_HANDLE)hash_);
  if (alg_) BCryptCloseAlgorithmProvider((BCRYPT_ALG_HANDLE)alg_, 0);
}
void Sha256::Update(const void* data, size_t len) {
  BCryptHashData((BCRYPT_HASH_HANDLE)hash_, (PUCHAR)data, (ULONG)len, 0);
}
std::vector<uint8_t> Sha256::Final() {
  std::vector<uint8_t> d(32);
  BCryptFinishHash((BCRYPT_HASH_HANDLE)hash_, d.data(), 32, 0);
  return d;
}
std::string Sha256::FinalHex() {
  auto d = Final();
  return ToHex(d.data(), d.size());
}

std::string Sha256Hex(std::string_view data) {
  Sha256 h;
  h.Update(data.data(), data.size());
  return h.FinalHex();
}

std::optional<std::string> Sha256File(const std::filesystem::path& p) {
  std::ifstream f(p, std::ios::binary);
  if (!f) return std::nullopt;
  Sha256 h;
  std::vector<char> buf(1 << 20);
  while (f) {
    f.read(buf.data(), buf.size());
    if (f.gcount() > 0) h.Update(buf.data(), (size_t)f.gcount());
  }
  if (f.bad()) return std::nullopt;
  return h.FinalHex();
}

std::optional<std::string> ReadFile(const std::filesystem::path& p) {
  std::ifstream f(p, std::ios::binary);
  if (!f) return std::nullopt;
  std::string s((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
  return s;
}

bool WriteFileAtomic(const std::filesystem::path& p, std::string_view data) {
  std::error_code ec;
  std::filesystem::create_directories(p.parent_path(), ec);
  auto tmp = p;
  tmp += L".tmp";
  {
    std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
    if (!f) return false;
    f.write(data.data(), data.size());
    if (!f) return false;
  }
  return MoveFileExW(tmp.c_str(), p.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) != 0;
}

std::string UrlHost(std::string_view url) {
  auto p = url.find("://");
  if (p == std::string_view::npos) return {};
  auto rest = url.substr(p + 3);
  rest = rest.substr(0, rest.find_first_of("/?#"));
  if (auto at = rest.rfind('@'); at != std::string_view::npos) rest = rest.substr(at + 1);
  if (!rest.empty() && rest[0] == '[') {
    auto e = rest.find(']');
    return ToLower(std::string(rest.substr(0, e == std::string_view::npos ? rest.size() : e + 1)));
  }
  return ToLower(std::string(rest.substr(0, rest.find(':'))));
}

std::string SanitizeFileName(std::string_view name) {
  std::wstring w = Utf8ToWide(name);
  std::wstring out;
  for (wchar_t c : w) {
    if (c < 32 || wcschr(L"<>:\"/\\|?*", c)) out += L'_';
    else out += c;
  }
  while (!out.empty() && (out.back() == L'.' || out.back() == L' ')) out.pop_back();
  while (!out.empty() && out.front() == L' ') out.erase(out.begin());
  if (out.size() > 150) {
    auto dot = out.rfind(L'.');
    std::wstring ext = (dot != std::wstring::npos && out.size() - dot <= 10) ? out.substr(dot) : L"";
    out = out.substr(0, 150 - ext.size()) + ext;
  }
  std::wstring stem = out.substr(0, out.find(L'.'));
  for (auto& c : stem) c = towupper(c);
  static const wchar_t* reserved[] = {L"CON", L"PRN", L"AUX", L"NUL", L"COM1", L"COM2", L"COM3", L"COM4", L"COM5", L"COM6", L"COM7", L"COM8", L"COM9",
                                      L"LPT1", L"LPT2", L"LPT3", L"LPT4", L"LPT5", L"LPT6", L"LPT7", L"LPT8", L"LPT9"};
  for (auto* r : reserved) if (stem == r) { out = L"_" + out; break; }
  if (out.empty()) out = L"file";
  return WideToUtf8(out);
}

namespace {
std::mutex g_log_mu;
std::filesystem::path g_log_file;
}  // namespace

void LogInit(const std::filesystem::path& file) {
  std::lock_guard lk(g_log_mu);
  g_log_file = file;
  std::error_code ec;
  std::filesystem::create_directories(file.parent_path(), ec);
  // Keep the log bounded: rotate once it passes 4 MB.
  if (std::filesystem::exists(file, ec) && std::filesystem::file_size(file, ec) > (4u << 20)) {
    auto old = file;
    old += L".1";
    std::filesystem::rename(file, old, ec);
  }
}

void Log(const char* module, const std::string& msg) {
  std::lock_guard lk(g_log_mu);
  if (g_log_file.empty()) return;
  SYSTEMTIME st;
  GetLocalTime(&st);
  char head[64];
  snprintf(head, sizeof head, "%04d-%02d-%02d %02d:%02d:%02d.%03d ", st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond, st.wMilliseconds);
  std::ofstream f(g_log_file, std::ios::app | std::ios::binary);
  f << head << '[' << module << "] " << msg << '\n';
}

}  // namespace rb
