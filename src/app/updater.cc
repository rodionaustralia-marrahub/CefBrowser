#include "updater.h"

#include <windows.h>

#include <fstream>

#include "common/util.h"
#include "include/cef_urlrequest.h"
#include "ipc.h"
#include "net_controller.h"
#include "store/settings.h"
#include "update/apply.h"

namespace rbapp {

namespace {

std::filesystem::path UpdateDir(const std::filesystem::path& data_root) { return data_root / "update"; }

bool TestMode() { return CefCommandLine::GetGlobalCommandLine()->HasSwitch("rb-test-port"); }

json ManifestJson(const rb::update::Manifest& m) {
  return {{"version", m.version}, {"channel", m.channel}, {"url", m.url}, {"size", m.size}, {"sha256", m.sha256}, {"notes", m.notes},
          {"published", m.published}};
}

// Streams the package to disk; file writes happen on the store thread in arrival order.
class FileClient : public CefURLRequestClient {
 public:
  FileClient(std::filesystem::path path, uint64_t max, std::function<void(bool)> done)
      : file_(std::make_shared<std::ofstream>(path, std::ios::binary | std::ios::trunc)), max_(max), done_(std::move(done)) {}
  void OnDownloadData(CefRefPtr<CefURLRequest> r, const void* data, size_t len) override {
    total_ += len;
    if (total_ > max_) return r->Cancel();  // larger than the signed manifest says
    auto chunk = std::make_shared<std::string>(static_cast<const char*>(data), len);
    auto f = file_;
    Core::Get()->PostStore([f, chunk] { f->write(chunk->data(), chunk->size()); });
  }
  void OnRequestComplete(CefRefPtr<CefURLRequest> r) override {
    bool ok = r->GetRequestStatus() == UR_SUCCESS && r->GetResponse() && r->GetResponse()->GetStatus() == 200;
    auto f = file_;
    auto done = done_;
    Core::Get()->PostStore([f, ok, done] {
      f->close();
      PostUI([ok, done] { done(ok); });
    });
  }
  void OnUploadProgress(CefRefPtr<CefURLRequest>, int64_t, int64_t) override {}
  void OnDownloadProgress(CefRefPtr<CefURLRequest>, int64_t, int64_t) override {}
  bool GetAuthCredentials(bool, const CefString&, int, const CefString&, const CefString&, CefRefPtr<CefAuthCallback>) override { return false; }

 private:
  std::shared_ptr<std::ofstream> file_;
  uint64_t max_, total_ = 0;
  std::function<void(bool)> done_;
  IMPLEMENT_REFCOUNTING(FileClient);
};

}  // namespace

Updater::Updater() {
  Ipc* ipc = Core::Get()->ipc();
  ipc->On("update.state", [this](const Call& c) {
    auto pending = rb::update::ReadPending(UpdateDir(GetPaths().data_root));
    c.Ok({{"status", status_}, {"current", RB_VERSION}, {"manifest", have_manifest_ ? ManifestJson(manifest_) : json()},
          {"pending", pending ? json(pending->version) : json()},
          {"manifestUrl", Core::Get()->settings().Get<std::string>("update.manifest_url")},
          {"keyNote", "Сборка подписана тестовым ключом. Для выпуска нужен ключ владельца."}});
  });
  ipc->On("update.check", [this](const Call& c) { Check([c](json r) { r.contains("error") ? c.Fail(r["error"].get<std::string>()) : c.Ok(r); }); });
  ipc->On("update.download", [this](const Call& c) {
    Download([c](json r) { r.contains("error") ? c.Fail(r["error"].get<std::string>()) : c.Ok(r); });
  });
}

void Updater::Check(std::function<void(json)> done) {
  std::string url = Core::Get()->settings().Get<std::string>("update.manifest_url");
  auto finish = [done](json r) { if (done) done(std::move(r)); };
  if (url.empty()) return finish({{"error", "адрес манифеста обновлений не задан (update.manifest_url); без него браузер никуда не обращается"}});
  status_ = "checking";
  FetchText(url, [this, finish](bool ok, std::string body) {
    if (!ok) {
      status_ = "error";
      return finish({{"error", "не удалось получить манифест"}});
    }
    rb::update::ManifestOptions opt;
    opt.current_version = RB_VERSION;
    opt.allow_loopback_http = TestMode();
    rb::update::Manifest m;
    std::string err;
    if (!rb::update::ParseAndVerify(body, kUpdatePublicKey, &m, &err, opt)) {
      status_ = "rejected";
      rb::Log("update", "manifest rejected: " + err);
      return finish({{"error", "манифест отклонён: " + err}});
    }
    envelope_ = body;
    manifest_ = m;
    have_manifest_ = true;
    bool newer = rb::update::IsNewer(m, RB_VERSION);
    status_ = newer ? "available" : "current";
    finish({{"available", newer}, {"manifest", ManifestJson(m)}, {"current", RB_VERSION}});
  });
}

void Updater::Download(std::function<void(json)> done) {
  if (!have_manifest_ || !rb::update::IsNewer(manifest_, RB_VERSION)) return done({{"error", "сначала проверьте наличие обновления"}});
  auto dir = UpdateDir(GetPaths().data_root);
  std::error_code ec;
  std::filesystem::create_directories(dir, ec);
  auto zip = dir / ("CefBrowser-" + rb::SanitizeFileName(manifest_.version) + ".zip");
  status_ = "downloading";
  CefRefPtr<CefRequest> req = CefRequest::Create();
  req->SetURL(manifest_.url);
  req->SetMethod("GET");
  req->SetFlags(UR_FLAG_DISABLE_CACHE);
  rb::update::Manifest m = manifest_;
  std::string envelope = envelope_;
  CefURLRequest::Create(req, new FileClient(zip, m.size, [this, zip, dir, m, envelope, done](bool ok) {
    if (!ok) {
      status_ = "error";
      return done({{"error", "загрузка пакета не удалась"}});
    }
    Core::Get()->PostStore([this, zip, dir, m, envelope, done] {
      std::string err;
      // size + SHA-256 from the signed manifest; a mismatch deletes nothing but stages nothing either
      bool ok2 = rb::update::VerifyPackage(zip, m, &err) && rb::update::StagePackage(zip, dir, m, &err) &&
                 rb::WriteFileAtomic(dir / "envelope.json", envelope);
      PostUI([this, ok2, err, m, done] {
        status_ = ok2 ? "staged" : "rejected";
        rb::Log("update", ok2 ? "staged " + m.version : "package rejected: " + err);
        done(ok2 ? json{{"staged", m.version}, {"note", "Обновление применится при следующем запуске."}} : json{{"error", "пакет отклонён: " + err}});
      });
    });
  }), Core::Get()->context(false));
}

bool ApplyPendingUpdate(const std::filesystem::path& exe_dir, const std::filesystem::path& data_root) {
  auto dir = UpdateDir(data_root);
  std::error_code ec;
  // leftovers of a previous swap
  for (auto& e : std::filesystem::recursive_directory_iterator(exe_dir, ec))
    if (e.is_regular_file(ec) && e.path().extension() == L".rbold") std::filesystem::remove(e.path(), ec);
  std::string err;
  auto pending = rb::update::ReadPending(dir, &err);
  if (!pending) return false;
  auto fail = [&](const std::string& why) {
    rb::Log("update", "pending update discarded: " + why);
    rb::update::ClearPending(dir);
    return false;
  };
  // Trust nothing that sat on disk: check the signature and the hash again.
  auto envelope = rb::ReadFile(dir / "envelope.json");
  if (!envelope) return fail("no envelope");
  rb::update::ManifestOptions opt;
  opt.current_version = RB_VERSION;
  opt.allow_loopback_http = true;  // the URL is not used any more at this point
  rb::update::Manifest m;
  if (!rb::update::ParseAndVerify(*envelope, kUpdatePublicKey, &m, &err, opt)) return fail("signature: " + err);
  if (m.version != pending->version || !rb::update::IsNewer(m, RB_VERSION)) return fail("version mismatch or not newer");
  if (!rb::update::VerifyPackage(pending->zip_path, m, &err)) return fail("package: " + err);

  auto unpack = dir / "unpacked";
  std::filesystem::remove_all(unpack, ec);
  std::filesystem::create_directories(unpack, ec);
  // bsdtar ships with Windows 10+ and reads zip archives.
  wchar_t sys[MAX_PATH];
  GetSystemDirectoryW(sys, MAX_PATH);
  std::wstring cmd = L"\"" + std::wstring(sys) + L"\\tar.exe\" -xf \"" + pending->zip_path.wstring() + L"\" -C \"" + unpack.wstring() + L"\"";
  STARTUPINFOW si{sizeof si};
  PROCESS_INFORMATION pi{};
  if (!CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi)) return fail("cannot run tar");
  WaitForSingleObject(pi.hProcess, 120000);
  DWORD code = 1;
  GetExitCodeProcess(pi.hProcess, &code);
  CloseHandle(pi.hThread);
  CloseHandle(pi.hProcess);
  if (code != 0) return fail("unpack failed");

  // Swap file by file: a running exe/dll can be renamed, so the old one is parked as *.rbold.
  int replaced = 0;
  for (auto& e : std::filesystem::recursive_directory_iterator(unpack, ec)) {
    if (!e.is_regular_file(ec)) continue;
    auto rel = std::filesystem::relative(e.path(), unpack, ec);
    if (rel.empty() || rel.native().find(L"..") != std::wstring::npos) continue;
    if (*rel.begin() == L"data") continue;  // never touch user data
    auto target = exe_dir / rel;
    std::filesystem::create_directories(target.parent_path(), ec);
    if (std::filesystem::exists(target, ec)) {
      auto old = target;
      old += L".rbold";
      std::filesystem::remove(old, ec);
      if (!MoveFileExW(target.c_str(), old.c_str(), MOVEFILE_REPLACE_EXISTING)) return fail("cannot replace " + rb::WideToUtf8(rel.wstring()));
    }
    if (!MoveFileExW(e.path().c_str(), target.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_COPY_ALLOWED)) return fail("cannot install " + rb::WideToUtf8(rel.wstring()));
    ++replaced;
  }
  rb::update::ClearPending(dir);
  std::filesystem::remove_all(unpack, ec);
  std::filesystem::remove(pending->zip_path, ec);
  std::filesystem::remove(dir / "envelope.json", ec);
  rb::Log("update", "applied " + m.version + ", files replaced: " + std::to_string(replaced));
  return replaced > 0;
}

}  // namespace rbapp
