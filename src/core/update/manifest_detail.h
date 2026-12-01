#pragma once
#include <string_view>

namespace rb::update::detail {
bool ValidVersion(std::string_view version);
bool ValidSha256(std::string_view value);
}
