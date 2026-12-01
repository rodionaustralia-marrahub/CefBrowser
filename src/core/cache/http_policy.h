#pragma once
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace rb::cache {

using Headers = std::vector<std::pair<std::string, std::string>>;
enum class Kind { Image, Video, Audio, Document, File };
Kind KindFromMime(std::string_view mime, std::string_view url);
const char* KindName(Kind kind) noexcept;
std::string ExtensionForMime(std::string_view mime);

struct Policy {
  bool storable = false;
  bool servable = false;
  int64_t expires_at = 0;
  std::string etag, last_modified, reason;
};

Policy EvaluatePolicy(std::string_view method, int status, const Headers& request_headers,
                      const Headers& response_headers, int64_t now_sec, bool private_mode);

struct ByteRange {
  int64_t start, end;  // Inclusive, with -1 for an open end.
};
struct ContentRange {
  int64_t start, end, total;  // total is -1 when unknown.
};
std::optional<ByteRange> ParseRangeHeader(std::string_view header);
std::optional<ContentRange> ParseContentRange(std::string_view header);

}  // namespace rb::cache

