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

enum class Transport { OWNED_HTTPS, READER_TUNNEL, REJECTED };

// The reader tunnel uses its own download framing and retry behavior.
Transport classifyUrl(std::string_view url);

// GET a verified tunnel resource, restarting once after an incomplete body.
freeink::FetchResult fetchFull(const std::string& url, const freeink::FetchSink& sink,
                               const std::function<void(freeink::SecureHttpClient&)>& setup,
                               const std::function<bool()>& shouldAbort);

}  // namespace readerTunnel
