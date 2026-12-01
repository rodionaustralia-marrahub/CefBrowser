// rb_tests [filter-substring]  -> exit code = number of failed test cases.
#include "test.h"

#include <cstring>

#include "common/util.h"

namespace rbtest {
std::filesystem::path TempDir(const std::string& name) {
  auto base = std::filesystem::current_path() / "tests" / "tmp" / name;
  std::error_code ec;
  std::filesystem::remove_all(base, ec);
  std::filesystem::create_directories(base, ec);
  return base;
}
}  // namespace rbtest

TEST(util_basics) {
  CHECK_EQ(rb::Sha256Hex("abc"), std::string("ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad"));
  CHECK_EQ(rb::UrlHost("https://User@Example.COM:8443/a?b"), std::string("example.com"));
  CHECK_EQ(rb::UrlDecode("a%20b%2Fc%"), std::string("a b/c%"));
  CHECK_EQ(*rb::Base64Decode("aGVsbG8"), std::string("hello"));
  CHECK_EQ(rb::Base64Encode("hello"), std::string("aGVsbG8="));
  CHECK_EQ(rb::SanitizeFileName("a<b>:c?.mp4 "), std::string("a_b__c_.mp4"));
  CHECK_EQ(rb::SanitizeFileName("con.txt"), std::string("_con.txt"));
  CHECK_EQ(rb::SanitizeFileName(""), std::string("file"));
  auto dir = rbtest::TempDir("util");
  CHECK(rb::WriteFileAtomic(dir / "x.bin", "abc"));
  CHECK_EQ(*rb::Sha256File(dir / "x.bin"), rb::Sha256Hex("abc"));
}

int main(int argc, char** argv) {
  const char* filter = argc > 1 ? argv[1] : "";
  int ran = 0, failed = 0;
  for (auto& c : rbtest::Cases()) {
    if (*filter && !strstr(c.name, filter)) continue;
    int before = rbtest::Failures();
    std::cout << "[ RUN  ] " << c.name << "\n";
    try {
      c.fn();
    } catch (const std::exception& e) {
      ++rbtest::Failures();
      std::cout << "    EXCEPTION " << e.what() << "\n";
    }
    bool ok = rbtest::Failures() == before;
    std::cout << (ok ? "[  OK  ] " : "[FAILED] ") << c.name << "\n";
    ++ran;
    if (!ok) ++failed;
  }
  std::cout << "\n" << ran << " tests, " << failed << " failed\n";
  return failed;
}
