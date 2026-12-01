#include "common/util.h"
#include "update/manifest.h"
#include "update/sig.h"
#include "json.hpp"

#include <windows.h>
#include <iostream>

namespace {
struct PrivateKey {
  std::string text;
  ~PrivateKey() { if (!text.empty()) SecureZeroMemory(text.data(), text.size()); }
};

int Fail(const char* message) {
  std::cerr << message << '\n';
  return 1;
}

// Never replace an existing file, including a key from an earlier run.
bool WriteNew(const std::filesystem::path& path, std::string_view bytes) {
  if (bytes.size() > MAXDWORD) return false;
  const auto file = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW,
                                FILE_ATTRIBUTE_NORMAL, nullptr);
  if (file == INVALID_HANDLE_VALUE) return false;
  DWORD written = 0;
  const bool ok = WriteFile(file, bytes.data(), static_cast<DWORD>(bytes.size()), &written, nullptr) &&
                  written == bytes.size() && FlushFileBuffers(file);
  CloseHandle(file);
  if (!ok) DeleteFileW(path.c_str());
  return ok;
}

std::optional<std::string> ReadInput(const std::filesystem::path& path, uintmax_t max_size) {
  std::error_code error;
  if (std::filesystem::file_size(path, error) > max_size || error) return {};
  auto data = rb::ReadFile(path);
  if (!data || data->size() > max_size) return {};
  return data;
}

int Run(int argc, wchar_t** argv) {
  constexpr uintmax_t kMaxKey = 1024;
  constexpr uintmax_t kMaxManifest = 1024 * 1024;
  const std::wstring_view command = argc > 1 ? argv[1] : L"";
  if (command == L"genkey" && argc == 4) {
    PrivateKey private_key;
    std::string public_key;
    if (!rb::update::GenerateKeyPair(&private_key.text, &public_key)) return Fail("Key generation failed");
    if (!WriteNew(argv[2], private_key.text)) return Fail("Could not create private key file");
    if (!WriteNew(argv[3], public_key)) {
      if (!DeleteFileW(argv[2])) return Fail("Could not create public key file or remove the new private key file");
      return Fail("Could not create public key file");
    }
    return 0;
  }
  if (command == L"sign" && argc == 5) {
    auto key = ReadInput(argv[2], kMaxKey);
    if (!key) return Fail("Could not read private key file");
    PrivateKey private_key{std::move(*key)};
    const auto manifest = ReadInput(argv[3], kMaxManifest);
    if (!manifest) return Fail("Could not read manifest file");
    if (!nlohmann::json::accept(*manifest)) return Fail("Malformed manifest JSON");
    const auto signature = rb::update::Sign(private_key.text, *manifest);
    if (signature.empty()) return Fail("Manifest signing failed");
    const auto envelope = nlohmann::json{{"manifest", *manifest}, {"sig", signature}}.dump(2);
    return WriteNew(argv[4], envelope) ? 0 : Fail("Could not create signed envelope file");
  }
  if (command == L"verify" && argc == 4) {
    const auto key = ReadInput(argv[2], kMaxKey);
    const auto envelope = ReadInput(argv[3], kMaxManifest * 8);
    if (!key || !envelope) return Fail("Could not read public key or envelope file");
    rb::update::Manifest manifest;
    std::string error;
    if (!rb::update::ParseAndVerify(*envelope, *key, &manifest, &error)) return Fail(error.c_str());
    std::cout << manifest.product << ' ' << manifest.version << " verified\n";
    return 0;
  }
  return Fail("Usage:\n"
              "  rb_sign genkey <priv-file> <pub-file>\n"
              "  rb_sign sign <priv-file> <manifest.json> <envelope-out.json>\n"
              "  rb_sign verify <pub-file> <envelope.json>");
}
}

int wmain(int argc, wchar_t** argv) {
  try {
    return Run(argc, argv);
  } catch (const std::exception&) {
    return Fail("Could not process signing command");
  }
}
