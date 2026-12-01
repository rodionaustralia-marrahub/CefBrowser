#pragma once
#include "cache/http_policy.h"

namespace rb::media {

struct Variant {
  std::string url;
  int64_t bandwidth = 0;
  int width = 0, height = 0;
  std::string codecs;
};
struct Segment {
  std::string url;
  double duration = 0;
  std::optional<cache::ByteRange> byte_range;
  int64_t sequence = 0;
};
struct Playlist {
  bool valid = false, is_master = false, endlist = false;
  double target_duration = 0;
  std::vector<Variant> variants;
  std::vector<Segment> segments;
  std::string init_segment_url;
  // Strongest method encountered. A later NONE cannot mask unsupported encryption.
  std::string key_method = "NONE";
  double total_duration = 0;
};

Playlist ParseM3u8(std::string_view text, std::string_view base_url);

}  // namespace rb::media

