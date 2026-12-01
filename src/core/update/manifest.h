#pragma once
#include <cstdint>
#include <string>
#include <string_view>

namespace rb::update {
struct Manifest {
  std::string product, version, channel, url;
  uint64_t size = 0;
  std::string sha256, notes;
  int64_t published = 0;
};

struct ManifestOptions {
  // Empty uses the version compiled into rb_core.
  std::string_view current_version;
  bool allow_loopback_http = false;
};

// Verify the exact manifest string from the envelope. Output changes only on success.
bool ParseAndVerify(std::string_view envelope_text, std::string_view pub_b64,
                    Manifest* manifest, std::string* error = nullptr,
                    const ManifestOptions& options = {});
// Returns -1, 0 or 1. Trailing zero components are equivalent, invalid versions sort first.
int CompareVersions(std::string_view a, std::string_view b);
bool IsNewer(const Manifest& manifest, std::string_view current_version);
}
