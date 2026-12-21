#pragma once

#include <string>

namespace offsets::http {

// Blocking HTTP(S) GET. Returns true on HTTP 200 and fills `body`.
// On failure returns false and writes a short human-readable reason to `error`.
bool get(const std::string& url, std::string& body, std::string& error, int timeout_ms = 15000);

} // namespace offsets::http
