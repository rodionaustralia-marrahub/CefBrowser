#include "cache/http_policy.h"
#include "common/util.h"

#include <windows.h>
#include <winhttp.h>

#include <algorithm>
#include <charconv>
#include <limits>
#include <map>

namespace rb::cache {
namespace {

struct Format { std::string_view mime, extension; Kind kind; };
constexpr Format formats[] = {
    {"image/jpeg", ".jpg", Kind::Image}, {"image/png", ".png", Kind::Image},
    {"image/gif", ".gif", Kind::Image}, {"image/webp", ".webp", Kind::Image},
    {"image/avif", ".avif", Kind::Image}, {"image/svg+xml", ".svg", Kind::Image},
    {"image/bmp", ".bmp", Kind::Image}, {"image/tiff", ".tiff", Kind::Image},
    {"image/x-icon", ".ico", Kind::Image}, {"image/vnd.microsoft.icon", ".ico", Kind::Image},
    {"image/heic", ".heic", Kind::Image}, {"image/heif", ".heif", Kind::Image},
    {"video/mp4", ".mp4", Kind::Video}, {"video/webm", ".webm", Kind::Video},
    {"video/quicktime", ".mov", Kind::Video}, {"video/mpeg", ".mpeg", Kind::Video},
    {"video/ogg", ".ogv", Kind::Video}, {"video/x-matroska", ".mkv", Kind::Video},
    {"video/mp2t", ".ts", Kind::Video}, {"video/x-msvideo", ".avi", Kind::Video},
    {"video/x-ms-wmv", ".wmv", Kind::Video}, {"video/3gpp", ".3gp", Kind::Video},
    {"audio/mpeg", ".mp3", Kind::Audio}, {"audio/mp4", ".m4a", Kind::Audio},
    {"audio/x-m4a", ".m4a", Kind::Audio}, {"audio/aac", ".aac", Kind::Audio},
    {"audio/ogg", ".ogg", Kind::Audio}, {"audio/opus", ".opus", Kind::Audio},
    {"audio/wav", ".wav", Kind::Audio}, {"audio/x-wav", ".wav", Kind::Audio},
    {"audio/flac", ".flac", Kind::Audio}, {"audio/webm", ".webm", Kind::Audio},
    {"application/pdf", ".pdf", Kind::Document},
    {"application/msword", ".doc", Kind::Document},
    {"application/vnd.openxmlformats-officedocument.wordprocessingml.document", ".docx", Kind::Document},
    {"application/vnd.ms-excel", ".xls", Kind::Document},
    {"application/vnd.openxmlformats-officedocument.spreadsheetml.sheet", ".xlsx", Kind::Document},
    {"application/vnd.ms-powerpoint", ".ppt", Kind::Document},
    {"application/vnd.openxmlformats-officedocument.presentationml.presentation", ".pptx", Kind::Document},
    {"application/vnd.oasis.opendocument.text", ".odt", Kind::Document},
    {"application/vnd.oasis.opendocument.spreadsheet", ".ods", Kind::Document},
    {"application/vnd.oasis.opendocument.presentation", ".odp", Kind::Document},
    {"application/vnd.ms-word.document.macroenabled.12", ".docm", Kind::Document},
    {"application/vnd.ms-excel.sheet.macroenabled.12", ".xlsm", Kind::Document},
    {"application/vnd.ms-excel.sheet.binary.macroenabled.12", ".xlsb", Kind::Document},
    {"application/vnd.ms-powerpoint.presentation.macroenabled.12", ".pptm", Kind::Document},
    {"application/epub+zip", ".epub", Kind::Document}, {"application/rtf", ".rtf", Kind::Document},
    {"text/rtf", ".rtf", Kind::Document}, {"text/plain", ".txt", Kind::Document},
    {"text/csv", ".csv", Kind::Document}, {"text/html", ".html", Kind::Document},
    {"text/markdown", ".md", Kind::Document},
    {"application/zip", ".zip", Kind::File}, {"application/gzip", ".gz", Kind::File},
    {"application/x-7z-compressed", ".7z", Kind::File}, {"application/json", ".json", Kind::File},
    {"text/css", ".css", Kind::File}, {"text/javascript", ".js", Kind::File},
    {"application/javascript", ".js", Kind::File}, {"application/wasm", ".wasm", Kind::File},
};

std::string MimeType(std::string_view mime) {
  return ToLower(Trim(mime.substr(0, mime.find(';'))));
}

std::optional<int64_t> Number(std::string_view value) {
  if (value.empty() || value.front() < '0' || value.front() > '9') return {};
  int64_t result = 0;
  const auto [end, error] = std::from_chars(value.data(), value.data() + value.size(), result);
  if (error != std::errc() || end != value.data() + value.size()) return {};
  return result;
}

std::optional<int64_t> HttpDate(std::string_view value) {
  // WinHTTP accepts some empty or truncated inputs and supplies missing fields.
  if (value.size() < 24) return {};
  SYSTEMTIME time{};
  FILETIME file_time{};
  const auto wide = Utf8ToWide(value);
  if (!WinHttpTimeToSystemTime(wide.c_str(), &time) || !SystemTimeToFileTime(&time, &file_time)) return {};
  ULARGE_INTEGER ticks{};
  ticks.LowPart = file_time.dwLowDateTime;
  ticks.HighPart = file_time.dwHighDateTime;
  return static_cast<int64_t>(ticks.QuadPart / 10000000) - 11644473600LL;
}

using Directives = std::multimap<std::string, std::string>;
Directives CacheControl(const Headers& headers) {
  Directives result;
  for (const auto& [name, value] : headers) {
    if (!IEquals(name, "Cache-Control")) continue;
    size_t start = 0;
    bool quoted = false;
    for (size_t i = 0; i <= value.size(); ++i) {
      if (i < value.size()) {
        if (quoted && value[i] == '\\' && i + 1 < value.size()) { ++i; continue; }
        if (value[i] == '"') quoted = !quoted;
        if (value[i] != ',' || quoted) continue;
      }
      const std::string_view part(value.data() + start, i - start);
      const auto eq = part.find('=');
      auto argument = eq == part.npos ? std::string() : Trim(part.substr(eq + 1));
      if (argument.size() >= 2 && argument.front() == '"' && argument.back() == '"')
        argument = argument.substr(1, argument.size() - 2);
      result.emplace(ToLower(Trim(part.substr(0, eq))), std::move(argument));
      start = i + 1;
    }
  }
  return result;
}

std::optional<std::string> Header(const Headers& headers, std::string_view key) {
  for (const auto& [name, value] : headers)
    if (IEquals(name, key)) return Trim(value);
  return {};
}

int64_t AddLifetime(int64_t now, int64_t lifetime) {
  constexpr auto max = (std::numeric_limits<int64_t>::max)();
  return now > max - lifetime ? max : now + lifetime;
}

std::optional<ByteRange> ParseEndpoints(std::string_view text, bool open_allowed) {
  const auto dash = text.find('-');
  if (dash == text.npos) return {};
  const auto start = Number(text.substr(0, dash));
  if (!start) return {};
  const auto end = text.substr(dash + 1);
  if (open_allowed && end.empty()) return ByteRange{*start, -1};
  const auto last = Number(end);
  if (!last || *last < *start) return {};
  return ByteRange{*start, *last};
}

}  // namespace

Kind KindFromMime(std::string_view mime, std::string_view url) try {
  const auto type = MimeType(mime);
  for (const auto& format : formats)
    if (type == format.mime) return format.kind;
  if (StartsWith(type, "image/")) return Kind::Image;
  if (StartsWith(type, "video/")) return Kind::Video;
  if (StartsWith(type, "audio/")) return Kind::Audio;
  // Generic or unrecognized types can still be identified by the URL.
  url = url.substr(0, url.find_first_of("?#"));
  const auto scheme = url.find("://");
  if (scheme != url.npos && url.find('/', scheme + 3) == url.npos) return Kind::File;
  const auto slash = url.rfind('/');
  const auto name = UrlDecode(url.substr(slash == url.npos ? 0 : slash + 1));
  const auto dot = name.rfind('.');
  if (dot == name.npos) return Kind::File;
  const auto extension = ToLower(name.substr(dot));
  for (const auto& format : formats)
    if (extension == format.extension) return format.kind;
  if (extension == ".jpeg" || extension == ".tif") return Kind::Image;
  if (extension == ".m4v" || extension == ".mpg") return Kind::Video;
  if (extension == ".htm") return Kind::Document;
  return Kind::File;
} catch (...) { return Kind::File; }

const char* KindName(Kind kind) noexcept {
  switch (kind) {
    case Kind::Image: return "Image";
    case Kind::Video: return "Video";
    case Kind::Audio: return "Audio";
    case Kind::Document: return "Document";
    case Kind::File: return "File";
  }
  return "File";
}

std::string ExtensionForMime(std::string_view mime) try {
  const auto type = MimeType(mime);
  for (const auto& format : formats)
    if (type == format.mime) return std::string(format.extension);
  return {};
} catch (...) { return {}; }

Policy EvaluatePolicy(std::string_view method, int status, const Headers& request,
                      const Headers& response, int64_t now, bool private_mode) try {
  auto reject = [now](std::string reason) {
    return Policy{false, false, now, {}, {}, std::move(reason)};
  };
  if (private_mode) return reject("private mode");
  if (method != "GET") return reject("method is not GET");
  if (status != 200 && status != 206) return reject("status is not 200 or 206");
  const auto request_cc = CacheControl(request);
  const auto response_cc = CacheControl(response);
  if (request_cc.contains("no-store")) return reject("request no-store");
  if (response_cc.contains("no-store")) return reject("response no-store");
  if (Header(response, "Set-Cookie")) return reject("Set-Cookie");
  if (Header(request, "Authorization") && !response_cc.contains("public")) return reject("Authorization");
  for (const auto& [name, value] : response) {
    if (!IEquals(name, "Vary")) continue;
    for (const auto& part : Split(value, ',')) {
      const auto field = ToLower(Trim(part));
      if (field == "*") return reject("Vary: *");
      if (!field.empty() && field != "accept-encoding" && field != "origin" && field != "range")
        return reject("unsupported Vary: " + field);
    }
  }

  auto etag = Header(response, "ETag").value_or("");
  auto modified = Header(response, "Last-Modified").value_or("");
  int64_t age = 0;
  for (const auto& [name, value] : response)
    if (IEquals(name, "Age")) age = (std::max)(age, Number(Trim(value)).value_or(0));
  int64_t lifetime = 0;
  const auto [first, last] = response_cc.equal_range("max-age");
  if (first != last) {
    lifetime = first == std::prev(last) ? Number(first->second).value_or(0) : 0;
  } else {
    const auto date = HttpDate(Header(response, "Date").value_or(""));
    const auto expires = HttpDate(Header(response, "Expires").value_or(""));
    const auto last_modified = HttpDate(modified);
    if (expires) {
      const auto origin = date.value_or(now);
      constexpr auto max = (std::numeric_limits<int64_t>::max)();
      if (*expires > origin)
        lifetime = origin < 0 && *expires > max + origin ? max : *expires - origin;
    } else if (date && last_modified)
      lifetime = std::clamp((*date - *last_modified) / 10, int64_t{0}, int64_t{86400});
  }
  const bool revalidate = request_cc.contains("no-cache") || response_cc.contains("no-cache") ||
                          (response_cc.contains("must-revalidate") && first != last && lifetime == 0);
  lifetime = (std::max)(int64_t{0}, lifetime - age);
  if (response_cc.contains("immutable")) lifetime = (std::max)(lifetime, int64_t{31536000});
  if (revalidate) lifetime = 0;
  return {true, true, AddLifetime(now, lifetime), std::move(etag), std::move(modified),
          lifetime == 0 ? "revalidate" : "fresh"};
} catch (...) { return {}; }

std::optional<ByteRange> ParseRangeHeader(std::string_view header) try {
  const auto text = Trim(header);
  if (!IEquals(std::string_view(text).substr(0, 6), "bytes=")) return {};
  return ParseEndpoints(std::string_view(text).substr(6), true);
} catch (...) { return {}; }

std::optional<ContentRange> ParseContentRange(std::string_view header) try {
  const auto text = Trim(header);
  if (!IEquals(std::string_view(text).substr(0, 6), "bytes ")) return {};
  const auto slash = text.find('/');
  if (slash == text.npos) return {};
  const auto range = ParseEndpoints(std::string_view(text).substr(6, slash - 6), false);
  const auto size = std::string_view(text).substr(slash + 1);
  const auto total = size == "*" ? std::optional<int64_t>(-1) : Number(size);
  if (!range || !total || (size != "*" && *total <= range->end)) return {};
  return ContentRange{range->start, range->end, *total};
} catch (...) { return {}; }

}  // namespace rb::cache

