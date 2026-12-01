// Minimal test harness: TEST(name) { CHECK(cond); CHECK_EQ(a, b); }
#pragma once
#include <filesystem>
#include <functional>
#include <iostream>
#include <string>
#include <vector>

namespace rbtest {
struct Case { const char* name; std::function<void()> fn; };
inline std::vector<Case>& Cases() { static std::vector<Case> c; return c; }
inline int& Failures() { static int f = 0; return f; }
struct Reg { Reg(const char* n, std::function<void()> f) { Cases().push_back({n, std::move(f)}); } };
// Fresh empty directory under tests/tmp for the current test.
std::filesystem::path TempDir(const std::string& name);
}  // namespace rbtest

#define TEST(name) \
  static void rbtest_##name(); \
  static rbtest::Reg rbtest_reg_##name(#name, rbtest_##name); \
  static void rbtest_##name()

#define CHECK(cond) \
  do { if (!(cond)) { ++rbtest::Failures(); std::cout << "    FAIL " << __FILE__ << ":" << __LINE__ << "  " #cond "\n"; } } while (0)

#define CHECK_EQ(a, b) \
  do { const auto rb_a = (a); const auto rb_b = (b); if (!(rb_a == rb_b)) { ++rbtest::Failures(); \
    std::cout << "    FAIL " << __FILE__ << ":" << __LINE__ << "  " #a " == " #b "\n      left:  " << rb_a << "\n      right: " << rb_b << "\n"; } } while (0)
