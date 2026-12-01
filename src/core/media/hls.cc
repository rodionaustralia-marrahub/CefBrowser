#include "media/hls.h"
#include "common/util.h"

#include <charconv>
#include <cmath>
#include <limits>
#include <map>

namespace rb::media {
namespace {

template <typename T>
std::optional<T> Number(std::string_view value) {
  if (value.empty()) return {};
  T result{};
  const auto [end, error] = std::from_chars(value.data(), value.data() + value.size(), result);
  if (error != std::errc() || end != value.data() + value.size() ||
      result < 0 || !std::isfinite(static_cast<double>(result))) return {};
  return result;
}

std::string Resolve(std::string_view base, std::string_view uri) {
  const auto colon = uri.find(':');
  if (colon < uri.find_first_of("/?#")) return std::string(uri);
  const auto scheme = base.find("://");
  if (scheme == base.npos) return {};
  if (StartsWith(uri, "//")) return std::string(base.substr(0, scheme + 1)) + std::string(uri);
  const auto origin_end = base.find_first_of("/?#", scheme + 3);
  const auto origin = base.substr(0, origin_end);
  const auto base_path_end = base.find_first_of("?#", scheme + 3);
  const auto base_path = origin_end < base_path_end ? base.substr(origin_end, base_path_end - origin_end) : "/";
  if (StartsWith(uri, "#")) return std::string(base.substr(0, base.find('#'))) + std::string(uri);
  if (StartsWith(uri, "?")) return std::string(origin) + std::string(base_path) + std::string(uri);
  const auto suffix = uri.find_first_of("?#");
  std::string path(uri.substr(0, suffix));
  if (!StartsWith(path, "/")) path.insert(0, base_path.substr(0, base_path.rfind('/') + 1));
  auto parts = Split(std::string_view(path).substr(1), '/', true);
  std::vector<std::string> normalized;
  for (size_t i = 0; i < parts.size(); ++i) {
    auto& part = parts[i];
    if (part == ".." && !normalized.empty()) normalized.pop_back();
    if (part != "." && part != "..") normalized.push_back(std::move(part));
    else if (i + 1 == parts.size()) normalized.emplace_back();
  }
  std::string resolved(origin);
  for (const auto& part : normalized) resolved += "/" + part;
  if (suffix != uri.npos) resolved += uri.substr(suffix);
  return resolved;
}

std::map<std::string, std::string> Attributes(std::string_view text) {
  std::map<std::string, std::string> result;
  while (!text.empty()) {
    const auto eq = text.find('=');
    if (eq == text.npos) break;
    auto name = Trim(text.substr(0, eq));
    text.remove_prefix(eq + 1);
    size_t next = text.find(',');
    std::string value;
    if (StartsWith(text, "\"")) {
      const auto close = text.find('"', 1);
      if (close == text.npos) break;
      value = text.substr(1, close - 1);
      next = text.find(',', close + 1);
    } else {
      value = Trim(text.substr(0, next));
    }
    result.emplace(std::move(name), std::move(value));
    if (next == text.npos) break;
    text.remove_prefix(next + 1);
  }
  return result;
}

struct RangeSpec { int64_t length; std::optional<int64_t> offset; };
std::optional<RangeSpec> ParseRange(std::string_view value) {
  const auto at = value.find('@');
  const auto length = Number<int64_t>(value.substr(0, at));
  if (!length || *length == 0) return {};
  if (at == value.npos) return RangeSpec{*length, {}};
  const auto offset = Number<int64_t>(value.substr(at + 1));
  if (!offset) return {};
  return RangeSpec{*length, offset};
}

}  // namespace

Playlist ParseM3u8(std::string_view text, std::string_view base_url) try {
  constexpr auto max = (std::numeric_limits<int64_t>::max)();
  if (StartsWith(text, "\xef\xbb\xbf")) text.remove_prefix(3);
  const auto lines = Split(text, '\n', true);
  if (lines.empty() || Trim(lines.front()) != "#EXTM3U") return {};
  Playlist playlist;
  std::optional<Variant> variant;
  std::optional<double> duration;
  std::optional<RangeSpec> range;
  int64_t sequence = 0;
  bool sequence_exhausted = false;
  for (size_t i = 1; i < lines.size(); ++i) {
    const auto line = Trim(lines[i]);
    if (line.empty()) continue;
    const auto colon = line.find(':');
    const auto tag = std::string_view(line).substr(0, colon);
    const auto value = colon == line.npos ? std::string_view() : std::string_view(line).substr(colon + 1);
    if (tag == "#EXT-X-STREAM-INF") {
      if (variant || duration || !playlist.segments.empty()) return {};
      auto attrs = Attributes(value);
      const auto bandwidth = Number<int64_t>(attrs["BANDWIDTH"]);
      if (!bandwidth || *bandwidth == 0) return {};
      variant = Variant{};
      variant->bandwidth = *bandwidth;
      variant->codecs = attrs["CODECS"];
      const auto& resolution = attrs["RESOLUTION"];
      const auto x = resolution.find('x');
      if (x != resolution.npos) {
        const std::string_view size(resolution);
        variant->width = Number<int>(size.substr(0, x)).value_or(0);
        variant->height = Number<int>(size.substr(x + 1)).value_or(0);
      }
      playlist.is_master = true;
    } else if (tag == "#EXTINF") {
      if (playlist.is_master || duration) return {};
      duration = Number<double>(value.substr(0, value.find(',')));
      if (!duration) return {};
    } else if (tag == "#EXT-X-BYTERANGE") {
      if (range) return {};
      range = ParseRange(value);
      if (!range) return {};
    } else if (tag == "#EXT-X-TARGETDURATION") {
      const auto target = Number<double>(value);
      if (!target) return {};
      playlist.target_duration = *target;
    } else if (tag == "#EXT-X-MEDIA-SEQUENCE") {
      const auto start = Number<int64_t>(value);
      if (!start || !playlist.segments.empty()) return {};
      sequence = *start;
    } else if (tag == "#EXT-X-MAP") {
      const auto uri = Attributes(value)["URI"];
      if (uri.empty()) return {};
      playlist.init_segment_url = Resolve(base_url, uri);
      if (playlist.init_segment_url.empty()) return {};
    } else if (tag == "#EXT-X-KEY" || tag == "#EXT-X-SESSION-KEY") {
      const auto method = Attributes(value)["METHOD"];
      if (method.empty()) return {};
      if (playlist.key_method == "NONE" ||
          (playlist.key_method == "AES-128" && method != "NONE")) playlist.key_method = method;
    } else if (tag == "#EXT-X-ENDLIST") {
      playlist.endlist = true;
    } else if (line.front() != '#') {
      auto url = Resolve(base_url, line);
      if (url.empty()) return {};
      if (variant) {
        if (range) return {};
        variant->url = std::move(url);
        playlist.variants.push_back(std::move(*variant));
        variant.reset();
      } else {
        if (!duration || sequence_exhausted) return {};
        Segment segment{std::move(url), *duration, {}, sequence};
        if (sequence == max) sequence_exhausted = true;
        else ++sequence;
        if (range) {
          auto offset = range->offset;
          if (!offset) {
            if (playlist.segments.empty()) return {};
            const auto& previous = playlist.segments.back();
            if (previous.url != segment.url || !previous.byte_range || previous.byte_range->end == max) return {};
            offset = previous.byte_range->end + 1;
          }
          if (*offset > max - (range->length - 1)) return {};
          segment.byte_range = cache::ByteRange{*offset, *offset + (range->length - 1)};
        }
        playlist.total_duration += *duration;
        if (!std::isfinite(playlist.total_duration)) return {};
        playlist.segments.push_back(std::move(segment));
        duration.reset();
        range.reset();
      }
    }
  }
  playlist.valid = !variant && !duration && !range;
  return playlist;
} catch (...) { return {}; }

}  // namespace rb::media

