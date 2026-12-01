#include <winsock2.h>
#include <ws2tcpip.h>
#include <iphlpapi.h>
#include <icmpapi.h>

#include "net/probe.h"
#include "net/http_detail.h"

#include <algorithm>
#include <chrono>

namespace rb::net {
namespace {
using Clock = std::chrono::steady_clock;
double Elapsed(Clock::time_point start) {
  return std::chrono::duration<double, std::milli>(Clock::now() - start).count();
}

double ConnectMs(HINTERNET request) {
  WINHTTP_REQUEST_TIMES times{};
  times.cTimes = WinHttpRequestTimeLast;
  DWORD size = sizeof times;
  if (!WinHttpQueryOption(request, WINHTTP_OPTION_REQUEST_TIMES, &times, &size) ||
      times.cTimes <= WinHttpConnectionEstablishmentEnd) return 0;
  const auto start = times.rgullTimes[WinHttpConnectionEstablishmentStart];
  const auto end = times.rgullTimes[WinHttpConnectionEstablishmentEnd];
  LARGE_INTEGER frequency{};
  if (!start || end < start || !QueryPerformanceFrequency(&frequency) || !frequency.QuadPart) return 0;
  return static_cast<double>(end - start) * 1000 / static_cast<double>(frequency.QuadPart);
}

HttpProbeResult RunHttpProbe(std::string_view url, std::string_view proxy, int timeout_ms,
                             size_t max_bytes, Clock::time_point start) {
  HttpProbeResult result;
  const auto endpoint = detail::ParseHttpUrl(url);
  if (!endpoint) {
    result.error = "Invalid HTTP(S) URL";
    return result;
  }
  detail::HttpHandles http;
  if (!http.Open(*endpoint, proxy, timeout_ms, L"GET", &result.error)) return result;
  if (!WinHttpSendRequest(http.request, WINHTTP_NO_ADDITIONAL_HEADERS, 0,
                          WINHTTP_NO_REQUEST_DATA, 0, 0, 0) ||
      !WinHttpReceiveResponse(http.request, nullptr)) {
    detail::WinHttpError(&result.error, "HTTP request");
    return result;
  }
  result.ttfb_ms = Elapsed(start);
  result.connect_ms = ConnectMs(http.request);
  if (!http.Status(result.status, &result.error)) return result;
  if (result.status < 200 || result.status >= 300) {
    result.error = "HTTP server returned a non-2xx status";
    return result;
  }
  char buffer[8192];
  const auto body_start = Clock::now();
  while (result.bytes < max_bytes) {
    const auto remaining = (std::min)(sizeof buffer, max_bytes - result.bytes);
    DWORD read = 0;
    if (!WinHttpReadData(http.request, buffer, static_cast<DWORD>(remaining), &read)) {
      detail::WinHttpError(&result.error, "HTTP response read");
      return result;
    }
    if (!read) break;
    result.bytes += read;
  }
  const auto elapsed = Elapsed(body_start);
  if (elapsed > 0) result.kbps = 8.0 * static_cast<double>(result.bytes) / elapsed;
  result.ok = true;
  return result;
}

struct Winsock {
  WSADATA data{};
  int status = WSAStartup(MAKEWORD(2, 2), &data);
  ~Winsock() { if (!status) WSACleanup(); }
};

struct Addresses {
  ADDRINFOW* value = nullptr;
  ~Addresses() { if (value) FreeAddrInfoW(value); }
};

struct IcmpHandle {
  HANDLE value;
  ~IcmpHandle() { if (value != INVALID_HANDLE_VALUE) IcmpCloseHandle(value); }
};
}

HttpProbeResult HttpProbe(std::string_view url, std::string_view proxy, int timeout_ms, size_t max_bytes) {
  const auto start = Clock::now();
  auto result = RunHttpProbe(url, proxy, timeout_ms, max_bytes, start);
  result.total_ms = Elapsed(start);
  return result;
}

PingResult Ping(std::string_view host_or_ip, int count, int timeout_ms) {
  PingResult result;
  if (count <= 0 || timeout_ms <= 0) return result;
  if (StartsWith(host_or_ip, "[") && EndsWith(host_or_ip, "]"))
    host_or_ip = host_or_ip.substr(1, host_or_ip.size() - 2);
  if (!detail::Hostname(host_or_ip) && !detail::IpLiteral(host_or_ip, true)) return result;
  const Winsock winsock;
  if (winsock.status) return result;
  const auto host = Utf8ToWide(host_or_ip);
  ADDRINFOW hints{};
  hints.ai_family = AF_UNSPEC;
  Addresses addresses;
  if (GetAddrInfoW(host.c_str(), nullptr, &hints, &addresses.value) || !addresses.value)
    return result;
  const auto* address = addresses.value;
  const bool ipv6 = address->ai_family == AF_INET6;
  const IcmpHandle icmp{ipv6 ? Icmp6CreateFile() : IcmpCreateFile()};
  if (icmp.value == INVALID_HANDLE_VALUE) return result;
  double total_ms = 0;
  char payload[] = "CefBrowser ping";
  for (int i = 0; i < count; ++i) {
    ++result.sent;
    if (ipv6) {
      SOCKADDR_IN6 source{}, destination = *reinterpret_cast<SOCKADDR_IN6*>(address->ai_addr);
      source.sin6_family = AF_INET6;
      alignas(ICMPV6_ECHO_REPLY) char reply[sizeof(ICMPV6_ECHO_REPLY) + sizeof payload + 8]{};
      if (Icmp6SendEcho2(icmp.value, nullptr, nullptr, nullptr, &source, &destination, payload,
                        sizeof payload, nullptr, reply, sizeof reply, timeout_ms)) {
        const auto& echo = *reinterpret_cast<const ICMPV6_ECHO_REPLY*>(reply);
        if (echo.Status == IP_SUCCESS) {
          ++result.received;
          total_ms += echo.RoundTripTime;
        }
      }
    } else {
      auto ip = reinterpret_cast<SOCKADDR_IN*>(address->ai_addr)->sin_addr.S_un.S_addr;
      alignas(ICMP_ECHO_REPLY) char reply[sizeof(ICMP_ECHO_REPLY) + sizeof payload + 8]{};
      if (IcmpSendEcho(icmp.value, ip, payload, sizeof payload, nullptr, reply, sizeof reply, timeout_ms)) {
        const auto& echo = *reinterpret_cast<const ICMP_ECHO_REPLY*>(reply);
        if (echo.Status == IP_SUCCESS) {
          ++result.received;
          total_ms += echo.RoundTripTime;
        }
      }
    }
  }
  result.loss_pct = 100.0 * (result.sent - result.received) / result.sent;
  if (result.received) result.avg_ms = total_ms / result.received;
  return result;
}
}
