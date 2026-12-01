#pragma once
#include <windows.h>
#include <bcrypt.h>

#include <array>
#include <cstdint>
#include <string_view>

namespace rb::update::detail {
struct Algorithm {
  BCRYPT_ALG_HANDLE value = nullptr;
  explicit Algorithm(const wchar_t* name);
  ~Algorithm();
  Algorithm(const Algorithm&) = delete;
  Algorithm& operator=(const Algorithm&) = delete;
};

using Digest = std::array<uint8_t, 32>;
class Hash {
 public:
  Hash();
  ~Hash();
  Hash(const Hash&) = delete;
  Hash& operator=(const Hash&) = delete;
  bool Add(std::string_view bytes);
  bool Finish(Digest& digest);

 private:
  Algorithm algorithm_{BCRYPT_SHA256_ALGORITHM};
  BCRYPT_HASH_HANDLE hash_ = nullptr;
  bool valid_ = false;
};

bool Error(std::string* error, std::string_view message);
}
