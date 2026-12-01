#pragma once

#include <functional>
#include <string>
#include <string_view>

namespace freeink {
class SecureHttpClient;
struct FetchResult;
struct FetchSink;
}  // namespace freeink

namespace readerTunnel {

enum class Transport { OTHER, VERIFIED, REJECTED };

// Only the configured tunnel host uses the dedicated trust policy.
Transport classifyUrl(std::string_view url);

// Configure a fresh client for this target. Returns false for an invalid tunnel URL.
bool configureClient(freeink::SecureHttpClient& http, Transport transport);

// GET a verified tunnel resource, restarting once after an incomplete body.
freeink::FetchResult fetchFull(const std::string& url, const freeink::FetchSink& sink,
                               const std::function<void(freeink::SecureHttpClient&)>& setup,
                               const std::function<bool()>& shouldAbort);

}  // namespace readerTunnel
