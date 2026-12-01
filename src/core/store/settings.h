#pragma once

#include "json.hpp"

#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>

namespace rb::store {

// One instance per profile directory. All methods are thread safe.
class Settings {
 public:
  using Token = uint64_t;
  using Callback = std::function<void(std::string_view, const nlohmann::json&)>;

  // Loads settings.json. Missing or invalid fields use their declared defaults.
  // Malformed documents are quarantined and reported through err as a warning.
  bool Open(const std::filesystem::path& profile_dir, std::string* err = nullptr);

  // Unknown paths, incompatible types and read failures return T{}.
  template <typename T>
  T Get(std::string_view path) const {
    try {
      const auto value = GetValue(path);
      if (value.is_null()) return {};
      if constexpr (std::is_same_v<T, bool>) {
        if (!value.is_boolean()) return {};
      } else if constexpr (std::is_integral_v<T>) {
        if (!value.is_number_integer()) return {};
        const auto number = value.template get<int64_t>();
        if (!std::in_range<T>(number)) return {};
      }
      return value.template get<T>();
    } catch (...) {
      return T{};
    }
  }

  // Persists changes immediately. A failed save leaves effective values intact.
  bool Set(std::string_view path, const nlohmann::json& value, std::string* err = nullptr);

  // An empty prefix matches everything. Callbacks run outside the mutex on the
  // calling thread. Unsubscribe affects future notifications, not ones in flight.
  // Token 0 indicates failure.
  Token Subscribe(std::string_view prefix, Callback callback);
  void Unsubscribe(Token token);

  // Flat object keyed by dotted path, each entry with value and metadata.
  nlohmann::json Dump() const;

 private:
  nlohmann::json GetValue(std::string_view path) const;
  struct Subscription {
    std::string prefix;
    std::shared_ptr<const Callback> callback;
  };
  mutable std::mutex mutex_;
  std::filesystem::path file_;
  nlohmann::json overrides_;
  std::map<Token, Subscription> subscriptions_;
  Token next_token_ = 1;
};

}  // namespace rb::store
