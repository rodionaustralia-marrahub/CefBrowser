#include "test.h"
#include "common/util.h"
#include "update/apply.h"
#include "update/manifest.h"
#include "update/sig.h"
#include "json.hpp"

using namespace rb::update;
using nlohmann::json;

namespace {
struct Pair { std::string private_key, public_key; };
Pair MakeKeys() {
  Pair keys;
  CHECK(GenerateKeyPair(&keys.private_key, &keys.public_key));
  return keys;
}

std::string Envelope(const Pair& keys, const std::string& manifest) {
  const auto signature = Sign(keys.private_key, manifest);
  CHECK(!signature.empty());
  return json{{"manifest", manifest}, {"sig", signature}}.dump();
}

json SampleManifest() {
  return {{"product", "CefBrowser"}, {"version", "0.2.1"}, {"channel", "stable"},
          {"url", "https://updates.example/package.zip"}, {"size", 3},
          {"sha256", "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad"},
          {"notes", "fixture"}, {"published", 1700000000}};
}
}

TEST(update_signature_roundtrip_and_tampering) {
  const auto pair = MakeKeys();
  const auto other = MakeKeys();
  CHECK(pair.public_key != other.public_key);
  const std::string data("fixture\0binary", 14);
  const auto signature = Sign(pair.private_key, data);
  CHECK(!signature.empty());
  CHECK(Verify(pair.public_key, data, signature));
  CHECK(Verify(pair.public_key, "", Sign(pair.private_key, "")));
  CHECK(!Verify(other.public_key, data, signature));
  CHECK(!Verify(pair.public_key, data + "x", signature));
  CHECK(!Verify(pair.private_key, data, signature));
  CHECK(Sign(pair.public_key, data).empty());
  CHECK(!Verify("bad", data, signature));
  CHECK(!Verify(pair.public_key, data, signature + "="));
  auto raw = rb::Base64Decode(signature);
  CHECK(raw && raw->size() == 64);
  if (raw && raw->size() == 64) {
    (*raw)[31] ^= 1;
    CHECK(!Verify(pair.public_key, data, rb::Base64Encode(*raw)));
  }
  CHECK(!GenerateKeyPair(nullptr, nullptr));
}

TEST(update_manifest_exact_bytes_and_versions) {
  const auto pair = MakeKeys();
  const auto source = SampleManifest().dump(2) + "\r\n";
  const auto envelope = Envelope(pair, source);
  std::string error;
  Manifest manifest;
  // Explicit current version: the fixture must not depend on the application's own version number.
  CHECK(ParseAndVerify(envelope, pair.public_key, &manifest, &error, {"0.2.0", false}));
  CHECK(error.empty());
  CHECK_EQ(manifest.version, "0.2.1");
  CHECK_EQ(manifest.notes, "fixture");
  CHECK_EQ(manifest.size, 3u);
  CHECK(IsNewer(manifest, "0.2.0"));
  CHECK(!IsNewer(manifest, "0.2.1.0"));
  CHECK(!IsNewer(manifest, "abc"));
  CHECK_EQ(CompareVersions("1.2.0", "01.002"), 0);
  CHECK_EQ(CompareVersions("1.10", "1.2"), 1);
  CHECK_EQ(CompareVersions("2", "2.00000000000000000000000001"), -1);
  CHECK_EQ(CompareVersions("1..2", "1.2"), -1);
  CHECK_EQ(CompareVersions("18446744073709551616", "18446744073709551615"), 1);
  auto tampered = json::parse(envelope);
  tampered["manifest"] = SampleManifest().dump();
  CHECK(!ParseAndVerify(tampered.dump(), pair.public_key, &manifest, &error));
  CHECK_EQ(error, "Invalid manifest signature");
  CHECK_EQ(manifest.version, "0.2.1");
  CHECK(!ParseAndVerify(envelope, pair.public_key, &manifest, &error, {"0.3.0", false}));
  CHECK_EQ(error, "Update is a downgrade");
}

TEST(update_manifest_schema_and_url_rejection) {
  const auto pair = MakeKeys();
  std::string error;
  Manifest output;
  const std::pair<const char*, json> bad[] = {
      {"product", "SomeApp"}, {"version", "1."}, {"sha256", std::string(64, 'z')},
      {"sha256", "bad"}, {"published", -1}, {"size", -1}, {"size", 1.5}, {"size", 0},
      {"url", "http://updates.example/package.zip"}, {"url", "http://127.0.0.1.evil.example/p.zip"},
      {"url", "http://localhost@attacker.example/p.zip"}, {"url", "https:///p.zip"},
      {"url", "https://updates.example:1x/p.zip"}, {"url", "https://updates.example:65536/p.zip"},
      {"url", "https://updates.example:/p.zip"}, {"url", "https://user:password@updates.example/p.zip"},
      {"url", "https://[invalid]/p.zip"}, {"url", "https://updates..example/p.zip"},
      {"url", "https://updates.example\\@attacker.example/p.zip"}, {"url", "https://updates.example/p.zip#x"}};
  for (const auto& [field, value] : bad) {
    auto input = SampleManifest();
    input[field] = value;
    CHECK(!ParseAndVerify(Envelope(pair, input.dump()), pair.public_key, &output, &error, {"0.1", true}));
    CHECK(!error.empty());
  }
  for (const auto url : {"http://127.0.0.1:8080/p.zip", "http://LOCALHOST/p.zip"}) {
    auto input = SampleManifest();
    input["url"] = url;
    const auto envelope = Envelope(pair, input.dump());
    CHECK(!ParseAndVerify(envelope, pair.public_key, &output, &error));
    CHECK(ParseAndVerify(envelope, pair.public_key, &output, &error, {"0.1", true}));
  }
  CHECK(!ParseAndVerify(R"({"manifest":123,"sig":false})", pair.public_key, &output, &error));
}

TEST(update_package_verification_staging_and_clearing) {
  const auto pair = MakeKeys();
  const auto dir = rbtest::TempDir("update-staging");
  const auto zip = dir / L"файл.zip";
  const auto staging = dir / "staging";
  const std::string empty_zip = std::string("PK\x05\x06", 4) + std::string(18, '\0');
  auto input = SampleManifest();
  input["size"] = empty_zip.size();
  input["sha256"] = rb::Sha256Hex(empty_zip);
  Manifest manifest;
  std::string error;
  CHECK(ParseAndVerify(Envelope(pair, input.dump()), pair.public_key, &manifest, &error, {"0.2.0", false}));
  CHECK(!ReadPending(staging, &error) && error.empty());
  CHECK(ClearPending(staging, &error));
  CHECK(!VerifyPackage(zip, manifest, &error));
  CHECK(rb::WriteFileAtomic(zip, empty_zip));
  CHECK(VerifyPackage(zip, manifest, &error));
  CHECK(error.empty());
  CHECK(StagePackage(zip, staging, manifest, &error));
  CHECK(error.empty());
  const auto pending = ReadPending(staging, &error);
  CHECK(pending && error.empty());
  if (pending) {
    CHECK_EQ(pending->version, manifest.version);
    CHECK(pending->zip_path == std::filesystem::absolute(zip));
    CHECK_EQ(pending->sha256, manifest.sha256);
  }
  CHECK(rb::WriteFileAtomic(zip, empty_zip.substr(1)));
  CHECK(!VerifyPackage(zip, manifest, &error) && error.find("size") != error.npos);
  CHECK(rb::WriteFileAtomic(zip, "X" + empty_zip.substr(1)));
  CHECK(!VerifyPackage(zip, manifest, &error) && error.find("SHA-256") != error.npos);
  auto next = manifest;
  next.version = "3.0";
  CHECK(!StagePackage(zip, staging, next, &error) && !error.empty());
  const auto kept = ReadPending(staging);
  CHECK(kept && kept->version == manifest.version);
  CHECK(rb::WriteFileAtomic(zip, empty_zip));
  CHECK(StagePackage(zip, staging, next, &error));
  const auto newer = ReadPending(staging);
  CHECK(newer && newer->version == next.version);
  CHECK(ClearPending(staging, &error));
  CHECK(ClearPending(staging, &error));
  CHECK(!ReadPending(staging, &error) && error.empty());
  CHECK(rb::WriteFileAtomic(staging / "pending.json", R"({"version":"3.0","zip_path":"relative.zip"})"));
  CHECK(!ReadPending(staging, &error) && !error.empty());
}
