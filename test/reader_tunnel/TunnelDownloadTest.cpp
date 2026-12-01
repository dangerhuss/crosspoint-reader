#include <ReaderEgress.h>
#include <ReaderTunnel.h>
#include <ResumableFetch.h>

#include <cassert>
#include <initializer_list>
#include <string>

// Script both transports at the WiFiClient boundary. TLS setup is observable,
// and the fake exchanges HTTP without opening a socket.
namespace {
bool insecure = false;
}  // namespace

namespace freeink {
void requireReaderEgressPolicy() {}
void reportRejectedOutboundUrl() {}
SecureClient::~SecureClient() = default;
void SecureClient::setCACert(const char*) {}
void SecureClient::setInsecure() { insecure = true; }
int SecureClient::connect(IPAddress, uint16_t) { return 0; }
int SecureClient::connect(const char* host, uint16_t port) { return _transport.connect(host, port); }
size_t SecureClient::write(uint8_t data) { return _transport.write(data); }
size_t SecureClient::write(const uint8_t* data, size_t size) { return _transport.write(data, size); }
int SecureClient::available() { return _transport.available(); }
int SecureClient::read() { return _transport.read(); }
int SecureClient::read(uint8_t* data, size_t size) { return _transport.read(data, size); }
int SecureClient::peek() { return _transport.peek(); }
void SecureClient::flush() { _transport.flush(); }
void SecureClient::stop() { _transport.stop(); }
uint8_t SecureClient::connected() { return _transport.connected(); }
bool SecureClient::tls13Available() { return false; }
bool hostResolves(const char*) { return false; }
}  // namespace freeink

namespace {

std::string body;
int rewinds = 0;
constexpr char ASSET_URL[] = "https://crusty.dangerhuss.com/opds/book.epub";
constexpr char PARTIAL[] = "HTTP/1.1 200 OK\r\nContent-Length: 6\r\n\r\nabc";

void reset(std::initializer_list<const char*> replies) {
  FakeNet::replies().assign(replies.begin(), replies.end());
  FakeNet::requests().clear();
  FakeNet::hosts().clear();
  insecure = false;
  body.clear();
  rewinds = 0;
}

freeink::FetchSink sink() {
  freeink::FetchSink result;
  result.write = [](const uint8_t* data, size_t len) {
    body.append(reinterpret_cast<const char*>(data), len);
    return true;
  };
  result.rewind = [] {
    ++rewinds;
    body.clear();
    return true;
  };
  return result;
}

freeink::FetchResult download(const std::function<bool()>& cancel = nullptr) {
  return readerTunnel::fetchFull(
      ASSET_URL, sink(),
      [](freeink::SecureHttpClient& http) {
        http.addHeader("CF-Access-Client-Id", "fixture-id");
        http.addHeader("CF-Access-Client-Secret", "fixture-secret");
      },
      cancel);
}

bool sent(size_t request, const char* header) { return FakeNet::requests()[request].find(header) != std::string::npos; }

void testRestartAndSameOriginRedirect() {
  reset({"HTTP/1.1 302 Found\r\nLocation: /opds/other.epub\r\nContent-Length: 0\r\n\r\n", PARTIAL,
         "HTTP/1.1 200 OK\r\nContent-Length: 6\r\n\r\nUVWXYZ"});
  const auto result = download();
  assert(result.complete && result.bytes == 6 && body == "UVWXYZ" && rewinds == 1);
  assert(!insecure && FakeNet::requests().size() == 3);
  assert(sent(1, "GET /opds/other.epub ") && sent(2, "GET /opds/other.epub "));
  for (size_t request : {0, 1, 2}) {
    assert(sent(request, "CF-Access-Client-Id: fixture-id") &&
           sent(request, "CF-Access-Client-Secret: fixture-secret"));
    assert(!sent(request, "Range: ") && !sent(request, "If-Range: "));
  }
}

void testIncompleteAndCanceledDownloads() {
  reset({PARTIAL, PARTIAL});
  assert(!download().complete);
  assert(body == "abc" && rewinds == 1 && FakeNet::requests().size() == 2);

  reset({PARTIAL, PARTIAL});
  const auto canceled = download([] { return !body.empty(); });
  assert(canceled.aborted && !canceled.complete);
  assert(rewinds == 0 && FakeNet::requests().size() == 1);

  reset({"HTTP/1.1 206 Partial Content\r\nContent-Range: bytes 0-2/6\r\nContent-Length: 3\r\n\r\nabc"});
  assert(!download().complete);
  assert(body.empty() && FakeNet::requests().size() == 1);
}

void testRequiresVerifiableResponseFraming() {
  reset({"HTTP/1.1 200 OK\r\nConnection: close\r\n\r\nabc"});
  const auto unframed = download();
  assert(!unframed.complete && unframed.bytes == 0 && body.empty());
  assert(FakeNet::requests().size() == 1 && rewinds == 0);

  reset({"HTTP/1.1 200 OK\r\nContent-Length: 3garbage\r\n\r\nabc"});
  assert(!download().complete && body.empty());

  reset({"HTTP/1.1 200 OK\r\nContent-Length: 3 \t\r\n\r\nabc"});
  assert(download().complete && body == "abc");

  reset({"HTTP/1.1 200 OK\r\nTransfer-Encoding: Chunked \r\n\r\n3\r\nabc\r\n0\r\n\r\n"});
  const auto chunked = download();
  assert(chunked.complete && chunked.bytes == 3 && body == "abc");

  constexpr char INCOMPLETE_CHUNKED[] = "HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n3\r\nabc\r\n";
  reset({INCOMPLETE_CHUNKED, INCOMPLETE_CHUNKED});
  assert(!download().complete);
  assert(rewinds == 1 && FakeNet::requests().size() == 2);
}

void testRejectsRedirectsOutsideVerifiedOrigin() {
  for (const char* location : {"https://other.example/opds/book.epub", "https://another.dangerhuss.com/opds/book.epub",
                               "http://crusty.dangerhuss.com/opds/book.epub"}) {
    const std::string redirect =
        std::string("HTTP/1.1 302 Found\r\nLocation: ") + location + "\r\nContent-Length: 0\r\n\r\n";
    reset({redirect.c_str(), "HTTP/1.1 200 OK\r\nContent-Length: 3\r\n\r\nabc"});
    assert(!download().complete);
    assert(body.empty() && FakeNet::hosts().size() == 1 && FakeNet::requests().size() == 1);
  }
}

void testExactOriginPolicy() {
  reset({});
  using readerTunnel::classifyUrl;
  using readerTunnel::Transport;
  assert(classifyUrl("HTTPS://CRUSTY.DANGERHUSS.COM:443/opds") == Transport::READER_TUNNEL);
  assert(classifyUrl("http://crusty.dangerhuss.com/opds") == Transport::REJECTED);
  assert(classifyUrl("https://crusty.dangerhuss.com:0443/opds") == Transport::REJECTED);
  assert(classifyUrl("https://crusty.dangerhuss.com./opds") == Transport::REJECTED);
  assert(classifyUrl("https://login:secret@crusty.dangerhuss.com/opds") == Transport::REJECTED);
  assert(classifyUrl("https://crusty.dangerhuss.com@elsewhere.example/opds") == Transport::REJECTED);
  assert(classifyUrl("https://crusty.dangerhuss.com.elsewhere.example/opds") == Transport::REJECTED);
  assert(classifyUrl("http://library.local:8080/opds") == Transport::REJECTED);
  assert(classifyUrl("https://sync.east.dangerhuss.com/?q=a%20b") == Transport::OWNED_HTTPS);
}

void testSharedHttpPolicy() {
  constexpr char owned[] = "https://sync.dangerhuss.com/api";
  constexpr char ok[] = "HTTP/1.1 200 OK\r\nContent-Length: 0\r\n\r\n";
  for (const auto* denied :
       {"https://dangerhuss.com/", "https://-bad.dangerhuss.com/", "https://a-.dangerhuss.com/",
        "https://a..dangerhuss.com/", "https://a.dangerhuss.com./", "https://a_b.dangerhuss.com/",
        "https://a.dangerhuss.com:0443/", "https://a.dangerhuss.com:8443/", "https://a.dangerhuss.com.evil/",
        "https://example@a.dangerhuss.com/", "https://a.dangerhuss.com\\@evil/",
        "https://a.dangerhuss.com/line\r\nbreak", "https://a.dangerhuss.com/ raw-space", "https://127.0.0.1/",
        "https://[::1]/", "http://a.dangerhuss.com/", "https://a%2eb.dangerhuss.com/",
        "https://a.dangerhuss.com:\t443/"}) {
    reset({ok});
    freeink::SecureHttpClient http;
    assert(http.begin(owned));
    assert(http.GET() == 200);
    assert(!http.begin(denied));
    assert(http.GET() == -1);
    assert(FakeNet::requests().size() == 1 && FakeNet::hosts().size() == 1);
  }

  reset({ok});
  freeink::SecureHttpClient http;
  assert(http.begin(owned));
  http.addHeader("hOsT", "elsewhere.example");
  http.addHeader("Invalid Name", "ignored");
  http.addHeader("X-Injected", "one\r\nHost: elsewhere.example");
  http.addHeader("Transfer-Encoding", "chunked");
  http.addHeader("Content-Length", "41");
  http.addHeader("X-Allowed", "fine");
  assert(http.GET() == 200);
  assert(sent(0, "Host: sync.dangerhuss.com\r\n"));
  assert(sent(0, "X-Allowed: fine\r\n"));
  assert(!sent(0, "elsewhere.example") && !sent(0, "Invalid Name") && !sent(0, "Transfer-Encoding") &&
         !sent(0, "Content-Length"));

  http.end();
  reset({"HTTP/1.1 302 Found\r\nLocation: https://foreign.example/\r\nContent-Length: 0\r\n\r\n", ok});
  assert(http.begin(owned));
  http.setFollowRedirects(2);
  assert(http.GET() == 302);
  assert(FakeNet::requests().size() == 1);

  http.end();
  reset({"HTTP/1.1 302 Found\r\nLocation: https://other.dangerhuss.com/\r\nContent-Length: 0\r\n\r\n", ok});
  assert(http.begin(owned));
  http.addHeader("CF-Access-Client-Secret", "fixture-secret");
  assert(http.GET() == 200);
  assert(FakeNet::requests().size() == 2 && FakeNet::hosts().size() == 2);
  assert(sent(0, "fixture-secret") && !sent(1, "fixture-secret"));
}

constexpr uint32_t ipv4(uint32_t a, uint32_t b, uint32_t c, uint32_t d) { return (a << 24) | (b << 16) | (c << 8) | d; }

void testPublicIpv4Policy() {
  using readerEgress::isOnLocalSubnet;
  using readerEgress::isPublicIpv4;
  static_assert(isPublicIpv4(ipv4(104, 16, 42, 1)));
  static_assert(isPublicIpv4(ipv4(172, 64, 42, 1)));
  static_assert(!isPublicIpv4(ipv4(0, 0, 0, 0)));
  static_assert(!isPublicIpv4(ipv4(10, 100, 1, 1)));
  static_assert(!isPublicIpv4(ipv4(100, 127, 255, 255)));
  static_assert(isPublicIpv4(ipv4(100, 128, 0, 0)));
  static_assert(!isPublicIpv4(ipv4(127, 100, 1, 1)));
  static_assert(!isPublicIpv4(ipv4(169, 254, 100, 1)));
  static_assert(!isPublicIpv4(ipv4(172, 31, 255, 255)));
  static_assert(isPublicIpv4(ipv4(172, 32, 0, 0)));
  static_assert(!isPublicIpv4(ipv4(192, 0, 2, 1)));
  static_assert(!isPublicIpv4(ipv4(192, 168, 1, 1)));
  static_assert(!isPublicIpv4(ipv4(198, 19, 255, 255)));
  static_assert(!isPublicIpv4(ipv4(198, 51, 100, 1)));
  static_assert(!isPublicIpv4(ipv4(203, 0, 113, 1)));
  static_assert(!isPublicIpv4(ipv4(224, 0, 0, 1)));
  static_assert(!isPublicIpv4(ipv4(255, 255, 255, 255)));
  static_assert(isOnLocalSubnet(ipv4(104, 16, 1, 2), ipv4(104, 16, 1, 1), ipv4(255, 255, 255, 0)));
  static_assert(!isOnLocalSubnet(ipv4(104, 16, 42, 1), ipv4(104, 16, 1, 1), ipv4(255, 255, 255, 0)));
}

}  // namespace

int main() {
  testExactOriginPolicy();
  testSharedHttpPolicy();
  testPublicIpv4Policy();
  testRestartAndSameOriginRedirect();
  testIncompleteAndCanceledDownloads();
  testRequiresVerifiableResponseFraming();
  testRejectsRedirectsOutsideVerifiedOrigin();
}
