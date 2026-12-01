#pragma once

#include <cstddef>
#include <cstdint>
#include <string_view>

namespace readerEgress {

constexpr char lowerAscii(const char c) {
  return c >= 'A' && c <= 'Z' ? static_cast<char>(c + ('a' - 'A')) : c;
}

constexpr bool equalsIgnoreCase(const std::string_view left, const std::string_view right) {
  if (left.size() != right.size()) return false;
  for (size_t i = 0; i < left.size(); ++i) {
    if (lowerAscii(left[i]) != lowerAscii(right[i])) return false;
  }
  return true;
}

constexpr bool isAllowedHost(const std::string_view host) {
  constexpr std::string_view suffix = ".dangerhuss.com";
  if (host.size() <= suffix.size() || host.size() > 253 ||
      !equalsIgnoreCase(host.substr(host.size() - suffix.size()), suffix))
    return false;

  size_t labelLength = 0;
  char previous = '\0';
  for (const char c : host) {
    if (c == '.') {
      if (labelLength == 0 || previous == '-') return false;
      labelLength = 0;
    } else {
      const char lower = lowerAscii(c);
      const bool alphaNumeric = (lower >= 'a' && lower <= 'z') || (lower >= '0' && lower <= '9');
      if (!alphaNumeric && (c != '-' || labelLength == 0)) return false;
      if (++labelLength > 63) return false;
    }
    previous = c;
  }
  return true;  // The required suffix ends with a complete label.
}

constexpr std::string_view allowedUrlHost(const std::string_view url) {
  constexpr std::string_view scheme = "https://";
  if (!equalsIgnoreCase(url.substr(0, scheme.size()), scheme)) return {};
  for (const unsigned char c : url) {
    if (c <= ' ' || c == 127 || c == '\\') return {};
  }

  std::string_view host = url.substr(scheme.size());
  host = host.substr(0, host.find_first_of("/?#"));
  const size_t portSeparator = host.find(':');
  if (portSeparator != std::string_view::npos) {
    if (host.substr(portSeparator + 1) != "443") return {};
    host = host.substr(0, portSeparator);
  }
  return isAllowedHost(host) ? host : std::string_view{};
}

constexpr bool isToken(const std::string_view token) {
  if (token.empty()) return false;
  for (const char c : token) {
    const char lower = lowerAscii(c);
    const bool alphaNumeric = (lower >= 'a' && lower <= 'z') || (lower >= '0' && lower <= '9');
    if (!alphaNumeric && std::string_view("!#$%&'*+-.^`_|~").find(c) == std::string_view::npos) return false;
  }
  return true;
}

constexpr bool isHeaderValue(const std::string_view value) {
  for (const unsigned char c : value) {
    if ((c < ' ' && c != '\t') || c == 127) return false;
  }
  return true;
}

constexpr bool isAllowedHeader(const std::string_view name, const std::string_view value) {
  return isToken(name) && !equalsIgnoreCase(name, "Host") && !equalsIgnoreCase(name, "Content-Length") &&
         !equalsIgnoreCase(name, "Transfer-Encoding") && isHeaderValue(value);
}

constexpr bool isPublicIpv4(const uint32_t address) {
  // Host byte order, with the first octet in the most significant byte.
  const uint32_t first = address >> 24;
  const uint32_t firstTwo = address >> 16;
  const uint32_t firstThree = address >> 8;
  if (first == 0 || first == 10 || first == 127 || first >= 224) return false;
  if ((address >> 22) == 0x191 || (address >> 20) == 0xAC1) return false;  // 100.64/10, 172.16/12
  if (firstTwo == 0xA9FE || firstTwo == 0xC0A8 || (address >> 17) == 0x6309) return false;  // 169.254, 192.168, 198.18/15
  return firstThree != 0xC00000 && firstThree != 0xC00002 && firstThree != 0xC05863 &&
         firstThree != 0xC63364 && firstThree != 0xCB0071;  // Protocol, relay and documentation ranges.
}

constexpr bool isOnLocalSubnet(const uint32_t address, const uint32_t local, const uint32_t mask) {
  return local != 0 && (address == local || (mask != 0 && (address & mask) == (local & mask)));
}

}  // namespace readerEgress
