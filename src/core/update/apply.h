#pragma once
#include "update/manifest.h"

#include <filesystem>
#include <optional>

namespace rb::update {
bool VerifyPackage(const std::filesystem::path& zip_path, const Manifest& manifest,
                   std::string* error = nullptr);

struct PendingUpdate {
  std::string version;
  std::filesystem::path zip_path;
  std::string sha256;
};

// Verifies the existing ZIP against the supplied verified manifest, then atomically
// publishes pending.json. The launcher must reverify the ZIP before applying it.
bool StagePackage(const std::filesystem::path& zip_path, const std::filesystem::path& staging_dir,
                  const Manifest& manifest, std::string* error = nullptr);
std::optional<PendingUpdate> ReadPending(const std::filesystem::path& staging_dir,
                                         std::string* error = nullptr);
bool ClearPending(const std::filesystem::path& staging_dir, std::string* error = nullptr);
}
