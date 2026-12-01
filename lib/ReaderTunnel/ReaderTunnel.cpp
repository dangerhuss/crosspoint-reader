#include "ReaderTunnel.h"

#include <ResumableFetch.h>
#include <TrustedTime.h>
#include <strings.h>

namespace freeink {
// Defined only in the generated SecureClient source with fail-closed TLS setup.
void requireVerifiedReaderTunnelTls();
}  // namespace freeink

namespace readerTunnel {
namespace {

constexpr std::string_view TUNNEL_HOST = "crusty.dangerhuss.com";

// Self-signed GTS Root R4 from https://pki.goog/repo/certs/gtsr4.pem.
constexpr char GTS_ROOT_R4[] = R"PEM(-----BEGIN CERTIFICATE-----
MIICCTCCAY6gAwIBAgINAgPlwGjvYxqccpBQUjAKBggqhkjOPQQDAzBHMQswCQYD
VQQGEwJVUzEiMCAGA1UEChMZR29vZ2xlIFRydXN0IFNlcnZpY2VzIExMQzEUMBIG
A1UEAxMLR1RTIFJvb3QgUjQwHhcNMTYwNjIyMDAwMDAwWhcNMzYwNjIyMDAwMDAw
WjBHMQswCQYDVQQGEwJVUzEiMCAGA1UEChMZR29vZ2xlIFRydXN0IFNlcnZpY2Vz
IExMQzEUMBIGA1UEAxMLR1RTIFJvb3QgUjQwdjAQBgcqhkjOPQIBBgUrgQQAIgNi
AATzdHOnaItgrkO4NcWBMHtLSZ37wWHO5t5GvWvVYRg1rkDdc/eJkTBa6zzuhXyi
QHY7qca4R9gq55KRanPpsXI5nymfopjTX15YhmUPoYRlBtHci8nHc8iMai/lxKvR
HYqjQjBAMA4GA1UdDwEB/wQEAwIBhjAPBgNVHRMBAf8EBTADAQH/MB0GA1UdDgQW
BBSATNbrdP9JNqPV2Py1PsVq8JQdjDAKBggqhkjOPQQDAwNpADBmAjEA6ED/g94D
9J+uHXqnLrmvT/aDHQ4thQEd0dlq7A/Cr8deVl5c1RxYIigL9zC2L7F8AjEA8GE8
p/SgguMh1YQdc4acLa/KNJvxn7kjNuK8YAOdgLOaVsjh4rsUecrNIdSUtUlD
-----END CERTIFICATE-----
)PEM";

bool equalsIgnoreCase(std::string_view value, std::string_view expected) {
  return value.size() == expected.size() && strncasecmp(value.data(), expected.data(), value.size()) == 0;
}

bool hasVerifiableFraming(const freeink::SecureHttpClient& http) {
  const bool hasLength = http.hasContentLength();
  const std::string* header = http.getUniqueHeader(hasLength ? "content-length" : "transfer-encoding");
  if (!header) return false;
  const size_t first = header->find_first_not_of(" \t");
  if (first == std::string::npos) return false;
  const std::string_view value = std::string_view(*header).substr(first, header->find_last_not_of(" \t") - first + 1);
  if (hasLength) return value.find_first_not_of("0123456789") == std::string_view::npos;
  return equalsIgnoreCase(value, "chunked");
}

}  // namespace

Transport classifyUrl(std::string_view url) {
  // Reject embedded NUL before comparing hostnames used by C-string DNS APIs.
  if (url.find('\0') != std::string_view::npos || url.find_first_of("\r\n") != std::string_view::npos)
    return Transport::REJECTED;

  const size_t schemeEnd = url.find("://");
  if (schemeEnd == std::string_view::npos) return Transport::OTHER;
  const std::string_view scheme = url.substr(0, schemeEnd);
  std::string_view authority = url.substr(schemeEnd + 3);
  authority = authority.substr(0, authority.find_first_of("/?#"));
  const size_t userInfo = authority.rfind('@');
  if (userInfo != std::string_view::npos) authority.remove_prefix(userInfo + 1);
  const size_t portSeparator = authority.rfind(':');
  const std::string_view host = authority.substr(0, portSeparator);
  const bool trailingDot = !host.empty() && host.back() == '.';
  if (!equalsIgnoreCase(trailingDot ? host.substr(0, host.size() - 1) : host, TUNNEL_HOST)) return Transport::OTHER;

  const bool defaultPort = portSeparator == std::string_view::npos || authority.substr(portSeparator + 1) == "443";
  if (userInfo != std::string_view::npos || trailingDot || !equalsIgnoreCase(scheme, "https") || !defaultPort)
    return Transport::REJECTED;
  return Transport::VERIFIED;
}

bool configureClient(freeink::SecureHttpClient& http, const Transport transport) {
  switch (transport) {
    case Transport::VERIFIED:
      freeink::requireVerifiedReaderTunnelTls();
      // Wi-Fi normally starts this earlier. Preserve certificate date checks
      // while SNTP supplies time on devices without an RTC.
      trustedtime::startSync();
      http.setCACert(GTS_ROOT_R4);
      return true;
    case Transport::OTHER:
      http.setInsecure();
      return true;
    case Transport::REJECTED:
      return false;
  }
  return false;
}

freeink::FetchResult fetchFull(const std::string& url, const freeink::FetchSink& sink,
                               const std::function<void(freeink::SecureHttpClient&)>& setup,
                               const std::function<bool()>& shouldAbort) {
  constexpr int MAX_REDIRECTS = 5;
  freeink::FetchResult result;
  std::string current = url;
  int redirects = 0;
  bool restarted = false;
  for (;;) {
    freeink::SecureHttpClient http;
    if (classifyUrl(current) != Transport::VERIFIED || !http.begin(current)) {
      result.status = -1;
      return result;
    }
    if (setup) setup(http);
    configureClient(http, Transport::VERIFIED);
    http.setReserveFullRecord(true);
    result.status = http.GET(
        [&](const uint8_t* data, const size_t len) {
          if (http.getStatus() != 200 || (result.bytes == 0 && !hasVerifiableFraming(http))) return false;
          if (!sink.write(data, len)) {
            result.stopped = true;
            return false;
          }
          result.bytes += len;
          if (sink.progress) sink.progress(result.bytes, http.getContentLength());
          return true;
        },
        shouldAbort);
    result.aborted = http.aborted();
    if (result.aborted || result.stopped) return result;

    switch (result.status) {
      case 301:
      case 302:
      case 303:
      case 307:
      case 308: {
        const std::string location = http.getHeader("location");
        if (redirects++ >= MAX_REDIRECTS || location.empty() ||
            !freeink::SecureHttpClient::resolveUrl(current, location, current))
          return result;
        continue;
      }
      case 200:
        break;
      default:
        return result;
    }

    // A disconnect also ends an unframed body, so EOF alone cannot verify an asset.
    if (!hasVerifiableFraming(http)) return result;
    result.total = http.getContentLength();
    result.complete = http.responseComplete() && (!http.hasContentLength() || result.bytes == result.total);
    if (result.complete || restarted) return result;

    http.end();
    if (result.bytes != 0 && (!sink.rewind || !sink.rewind())) {
      result.stopped = true;
      return result;
    }
    result.bytes = 0;
    result.total = 0;
    restarted = true;
  }
}

}  // namespace readerTunnel
