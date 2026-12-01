#pragma once
#include <string>
#include <string_view>

namespace rb::update {
// ECDSA P-256 key blobs encoded in Base64. Keep the private blob offline.
bool GenerateKeyPair(std::string* priv_b64, std::string* pub_b64);
// The Base64 signature contains 64 bytes, raw r || s. Empty means signing failed.
std::string Sign(std::string_view priv_b64, std::string_view data);
bool Verify(std::string_view pub_b64, std::string_view data, std::string_view sig_b64);
}
