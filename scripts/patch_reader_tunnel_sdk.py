"""Apply the reader's outbound HTTPS policy to the pinned SecureNet transport."""

from hashlib import sha256
from pathlib import Path

Import("env")

project = Path(env.subst("$PROJECT_DIR"))
sdk = project / "freeink-sdk/libs/network/SecureNet"
policy = project / "lib/ReaderTunnel/ReaderEgress.h"
trust = project / "lib/ReaderTunnel/ReaderEgressTrust.h"
trusted_time = project / "lib/TrustedTime/TrustedTime.h"
source_path = (sdk / "src/SecureClient.cpp").resolve()
source_hash = "d2c264bc2d235287f67cfcd550a71e4d7b6bee170c118cb6a646158cd8c3439f"
client_header_hash = "55389390b984cdb46e96b0f49e9b31c36f66fae10f46072637ac11a7e14fa498"
http_header_hash = "02d1982c4567170ce50d40c8c11798665d886ec1c2033195fcf9ed9a407a07b5"
resumable_header_hash = "3e2c4f7d56dabf70aaef8b26d7eda9ecbef61c928d5a4d88e6ace0345f26ee60"
connect_method = "const char* host, uint16_t port, void* method, const char* label"
guarded_method = "const char* host, uint16_t port, IPAddress address, bool tls12Only"

http_edits = (
    (
        '#include "SecureClient.h"',
        '#include "SecureClient.h"\n' + f'#include "{policy.as_posix()}"',
    ),
    (
        "    return parseUrl(url, _scheme, _host, _path, _port);",
        """    if (parseUrl(url, _scheme, _host, _path, _port)) return true;
    closeConnection();
    _scheme.clear();
    _host.clear();
    _path.clear();
    _port = 0;
    reportRejectedOutboundUrl();
    return false;""",
    ),
    (
        """    // Sized once: chained operator+ grows the string by doubling, so a few-KB""",
        """    if (!readerEgress::isAllowedHeader(name, value)) return;
    // Sized once: chained operator+ grows the string by doubling, so a few-KB""",
    ),
    (
        """                       uint16_t& port) {
    const size_t schemeEnd = url.find("://");""",
        """                       uint16_t& port) {
    if (readerEgress::allowedUrlHost(url).empty()) return false;
    const size_t schemeEnd = url.find("://");""",
    ),
    (
        "    if (connectionMatches()) return true;",
        """    if (_scheme != "https" || _port != 443 || !readerEgress::isAllowedHost(_host)) return false;
    if (connectionMatches()) return true;""",
    ),
    (
        """                    const AbortCallback& shouldAbort) {
    // Reserved up front so a few-KB cookie isn't doubled by append growth.""",
        """                    const AbortCallback& shouldAbort) {
    if (!method || !readerEgress::isToken(method) || readerEgress::equalsIgnoreCase(method, "CONNECT") ||
        !readerEgress::isHeaderValue(_userAgent))
      return false;
    // Reserved up front so a few-KB cookie isn't doubled by append growth.""",
    ),
)

source_edits = (
    (
        '#include <Network.h>',
        f'''#include <Network.h>
#include <WiFi.h>
#include <lwip/netdb.h>

#include <algorithm>

#include "{policy.as_posix()}"
#include "{trust.as_posix()}"
#include "{trusted_time.as_posix()}"''',
    ),
    (
        "namespace freeink {\n",
        """namespace freeink {

void requireReaderEgressPolicy() {}

void reportRejectedOutboundUrl() { log_e("Outbound HTTP requires HTTPS to a subdomain of dangerhuss.com"); }

#if defined(FREEINK_NET_WOLFSSL)
namespace {

bool isOnWifiSubnet(const IPAddress& address) {
  const uint32_t ip = ntohl(static_cast<uint32_t>(address));
  const uint32_t local = ntohl(static_cast<uint32_t>(WiFi.localIP()));
  const uint32_t mask = ntohl(static_cast<uint32_t>(WiFi.subnetMask()));
  const uint32_t ap = ntohl(static_cast<uint32_t>(WiFi.softAPIP()));
  const uint32_t apMask = ntohl(static_cast<uint32_t>(WiFi.softAPSubnetMask()));
  return address == WiFi.gatewayIP() || readerEgress::isOnLocalSubnet(ip, local, mask) ||
         readerEgress::isOnLocalSubnet(ip, ap, apMask);
}

bool resolvePublicAddress(const char* host, IPAddress& address) {
  addrinfo hints{};
  hints.ai_family = AF_INET;
  hints.ai_socktype = SOCK_STREAM;
  addrinfo* answer = nullptr;
  if (lwip_getaddrinfo(host, nullptr, &hints, &answer) != 0) return false;

  bool allowed = false;
  if (answer && answer->ai_family == AF_INET && answer->ai_addr && answer->ai_addrlen >= sizeof(sockaddr_in)) {
    const auto ipv4 = reinterpret_cast<const sockaddr_in*>(answer->ai_addr)->sin_addr.s_addr;
    address = IPAddress(ipv4);
    allowed = readerEgress::isPublicIpv4(ntohl(ipv4)) && !isOnWifiSubnet(address);
  }
  if (answer) lwip_freeaddrinfo(answer);
  return allowed;
}

}  // namespace
#endif
""",
    ),
    (
        f"int SecureClient::connectWithMethod({connect_method}) {{",
        f"""int SecureClient::connectWithMethod({guarded_method}) {{
  const char* label = tls12Only ? "tls1.2" : "auto";""",
    ),
    (
        "  if (!_transport.connect(host, port)) {",
        "  if (isOnWifiSubnet(address) || !_transport.connect(address, port)) {",
    ),
    (
        "  auto* ctx = wolfSSL_CTX_new(static_cast<WOLFSSL_METHOD*>(method));",
        """  auto* method = tls12Only ? wolfTLSv1_2_client_method() : wolfSSLv23_client_method();
  auto* ctx = wolfSSL_CTX_new(method);""",
    ),
    (
        """  if (_insecure) {
    wolfSSL_CTX_set_verify(ctx, WOLFSSL_VERIFY_NONE, nullptr);
  } else if (_rootCA) {
    wolfSSL_CTX_load_verify_buffer(ctx, reinterpret_cast<const unsigned char*>(_rootCA),
                                   strlen(_rootCA), WOLFSSL_FILETYPE_PEM);
  }""",
        """  wolfSSL_CTX_set_verify(ctx, WOLFSSL_VERIFY_PEER, nullptr);
  constexpr auto& root = readerEgress::GTS_ROOT_R4;
  if (wolfSSL_CTX_load_verify_buffer(ctx, reinterpret_cast<const unsigned char*>(root),
                                    sizeof(root) - 1, WOLFSSL_FILETYPE_PEM) != WOLFSSL_SUCCESS) {
    log_e("Could not load the outbound HTTPS trust anchor");
    stop();
    return 0;
  }""",
    ),
    (
        """  wolfSSL_UseSNI(ssl, WOLFSSL_SNI_HOST_NAME, host, strlen(host));
  // Chain verification alone accepts any certificate under the pinned root.
  if (!_insecure) wolfSSL_check_domain_name(ssl, host);""",
        """  if (wolfSSL_UseSNI(ssl, WOLFSSL_SNI_HOST_NAME, host, strlen(host)) != WOLFSSL_SUCCESS ||
      wolfSSL_check_domain_name(ssl, host) != WOLFSSL_SUCCESS) {
    log_e("Could not set the outbound HTTPS server name");
    stop();
    return 0;
  }""",
    ),
    (
        "  if (abortRequested() || !hostResolves(host)) return 0;",
        """  if (abortRequested()) return 0;
  if (!host || port != 443 || !readerEgress::isAllowedHost(host)) {
    log_e("Outbound HTTPS destination is outside dangerhuss.com");
    return 0;
  }
  IPAddress address;
  if (!resolvePublicAddress(host, address)) {
    log_e("Outbound HTTPS requires a public IPv4 destination");
    return 0;
  }

  if (!trustedtime::hasUsableWallClock()) {
    // A cold boot may reach HTTPS before the first SNTP response.
    constexpr uint32_t MAX_CLOCK_WAIT_MS = 6000;
    constexpr uint32_t CLOCK_POLL_MS = 50;
    const uint32_t waitMs = std::min<uint32_t>(getTimeout(), MAX_CLOCK_WAIT_MS);
    if (abortRequested()) return 0;
    trustedtime::startSync();
    const uint32_t started = millis();
    while (!trustedtime::hasUsableWallClock()) {
      if (abortRequested()) return 0;
      const uint32_t elapsed = millis() - started;
      if (elapsed >= waitMs) {
        log_e("Outbound HTTPS needs a valid system clock");
        return 0;
      }
      delay(std::min(CLOCK_POLL_MS, waitMs - elapsed));
    }
  }""",
    ),
    (
        'wolfSSLv23_client_method(), "auto")',
        'address, false)',
    ),
    (
        'wolfTLSv1_2_client_method(), "tls1.2")',
        'address, true)',
    ),
    (
        """bool hostResolves(const char* host) {
  IPAddress ip;
  if (Network.hostByName(host, ip) == 1) return true;
  if (Serial) Serial.printf("[SecureNet] DNS lookup failed: %s\\n", host);
  return false;
}""",
        """bool hostResolves(const char*) {
  // The SDK's plaintext HTTP connect checks this before touching the socket.
  log_e("Plain HTTP is disabled");
  return false;
}""",
    ),
)


def adapt(path, expected_hash, edits=()):
    original = path.read_bytes()
    if sha256(original).hexdigest() != expected_hash:
        raise RuntimeError(f"Review the outbound HTTPS policy for this SDK revision: {path.name}")
    patched = original.decode("utf-8")
    for before, after in edits:
        if patched.count(before) != 1:
            raise RuntimeError(f"Outbound HTTPS adaptation did not match {path.name}: {before[:80]}")
        patched = patched.replace(before, after, 1)
    return patched


def write_if_changed(target, patched):
    if not target.is_file() or target.read_text(encoding="utf-8") != patched:
        target.parent.mkdir(parents=True, exist_ok=True)
        target.write_text(patched, encoding="utf-8")


include_dir = Path(env.subst("$BUILD_DIR")) / "patched/reader-tunnel/include"
for name, expected_hash, edits in (
    (
        "SecureClient.h",
        client_header_hash,
        (
            (connect_method, guarded_method),
            ("namespace freeink {", "namespace freeink {\n\nvoid reportRejectedOutboundUrl();"),
        ),
    ),
    ("SecureHttpClient.h", http_header_hash, http_edits),
    # The inline fetcher uses a quoted include and needs its patched sibling.
    ("ResumableFetch.h", resumable_header_hash, ()),
):
    write_if_changed(include_dir / name, adapt(sdk / "include" / name, expected_hash, edits))

# PlatformIO prepends SDK library paths to CPPPATH. An explicit -I keeps the
# generated headers first for any library that also sees the original paths.
env.Prepend(CPPPATH=[str(include_dir)], CPPFLAGS=["-I", str(include_dir)])


def patch_source(build_env, node):
    if Path(node.srcnode().get_abspath()).resolve() != source_path:
        return node
    target = Path(build_env.subst("$BUILD_DIR")) / "patched/reader-tunnel/SecureClient.cpp"
    write_if_changed(target, adapt(source_path, source_hash, source_edits))
    return build_env.File(str(target))


env.AddBuildMiddleware(patch_source, "*SecureClient.cpp")
