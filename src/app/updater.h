// Signed update mechanism: manifest signed with ECDSA P-256, package pinned by SHA-256.
// Nothing is contacted unless the user set update.manifest_url. The staged package is applied by
// the launcher on the next start (ApplyPendingUpdate), after verifying signature and hash again.
#pragma once
#include "core.h"
#include "update/manifest.h"

namespace rbapp {

#ifdef RB_UPDATE_PUBLIC_KEY
// Production key of a release build (keys/update_release.pub, passed by tools\build.ps1 -Release).
inline constexpr char kUpdatePublicKey[] = RB_UPDATE_PUBLIC_KEY;
#else
// TEST KEY ONLY. Generated locally (keys/update_test.pub); the private half is not in Git.
inline constexpr char kUpdatePublicKey[] = "RUNTMSAAAACaNFZtLMZemwqkyZCqPxN93S+xMNJ2nyXi2KqA/z0Ar0FLvn1+XAZNq7xGZuTPfYc7gsiIo9sCx3JE6xVvNRTH";
#endif

class Updater {
 public:
  Updater();
  void Check(std::function<void(json)> done);

 private:
  void Download(std::function<void(json)> done);
  std::string envelope_;
  rb::update::Manifest manifest_;
  bool have_manifest_ = false;
  std::string status_ = "idle";
};

// Called by the launcher before CEF starts. Returns true when files were replaced and the process
// must be restarted.
bool ApplyPendingUpdate(const std::filesystem::path& exe_dir, const std::filesystem::path& data_root);

}  // namespace rbapp
