#pragma once
#include <optional>
#include <string>
#include <string_view>

namespace rb::net::secrets {
// Current Windows user scope. The string may contain arbitrary binary data.
std::optional<std::string> Protect(std::string_view plain);
std::optional<std::string> Unprotect(std::string_view blob);
bool IsProtected(std::string_view value);
}
