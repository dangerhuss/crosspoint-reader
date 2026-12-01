#include "ReaderTunnel.h"

#include <ResumableFetch.h>

#include "ReaderEgress.h"

namespace freeink {
// Only the patched SDK transport defines this symbol.
void requireReaderEgressPolicy();
}  // namespace freeink

namespace readerTunnel {
namespace {

constexpr std::string_view TUNNEL_HOST = "crusty.dangerhuss.com";

bool hasVerifiableFraming(const freeink::SecureHttpClient& http) {
  const bool hasLength = http.hasContentLength();
  const std::string* header = http.getUniqueHeader(hasLength ? "content-length" : "transfer-encoding");
  if (!header) return false;
  const size_t first = header->find_first_not_of(" \t");
  if (first == std::string::npos) return false;
  const std::string_view value = std::string_view(*header).substr(first, header->find_last_not_of(" \t") - first + 1);
  if (hasLength) return value.find_first_not_of("0123456789") == std::string_view::npos;
  return readerEgress::equalsIgnoreCase(value, "chunked");
}

}  // namespace

Transport classifyUrl(std::string_view url) {
  freeink::requireReaderEgressPolicy();
  const auto host = readerEgress::allowedUrlHost(url);
  if (host.empty()) return Transport::REJECTED;
  return readerEgress::equalsIgnoreCase(host, TUNNEL_HOST) ? Transport::READER_TUNNEL : Transport::OWNED_HTTPS;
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
    if (classifyUrl(current) != Transport::READER_TUNNEL || !http.begin(current)) {
      result.status = -1;
      return result;
    }
    if (setup) setup(http);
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
