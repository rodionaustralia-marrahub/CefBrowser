#pragma once
#include "net/proxy_profile.h"

namespace rb::net::detail {
bool Uuid(std::string_view value);
bool ValidateEndpoint(const ProxyProfile& profile, std::string* error);
std::string_view ProtocolName(Protocol protocol);
}
