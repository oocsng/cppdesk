#pragma once

#include "secret.hpp"

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>
#if defined(CPPDESK_TESTS)
#include <map>
#endif

namespace cppdesk::ai {

// The only addresses there are
enum class Host : uint8_t { OpenAiApi, OpenAiEuropeApi, OpenAiAuth, AnthropicApi };

struct HttpRequest {
    Host host = Host::OpenAiApi;
    std::string method, path;
    std::vector<std::pair<std::string, std::string>> headers;
    const Secret* bearer = nullptr;   // sent as "Authorization: Bearer ..."; never put a key into headers
    std::string body;
    int maxSeconds = 180;             // for the whole request, a silent maker included
};

// BadRequest: a header, path or key with a line break or another character that has no place there; nothing was sent
enum class NetError : uint8_t { None, NoNetwork, Certificate, Redirect, TooLarge, TimedOut, Stopped, NoLibrary, BadRequest };

struct HttpResult {
    int status = 0;   // also set when the answer broke off
    NetError error = NetError::None;
    std::vector<std::pair<std::string, std::string>> headers;   // names in lower case
};

class HttpsClient {
public:
    virtual ~HttpsClient() = default;
    // Blocks. The body arrives in pieces through onBody, on the calling thread, whatever the status is; at most
    // kMaxAnswerBytes. After stop is set nothing more arrives and the call ends within a second.
    virtual HttpResult send(const HttpRequest&, const std::function<void(std::string_view)>& onBody, const std::atomic<bool>& stop) = 0;
};

std::unique_ptr<HttpsClient> systemHttpsClient();

constexpr size_t kMaxAnswerBytes = 4 * 1024 * 1024;

namespace detail {   // shared by the three systems

struct Endpoint {
    std::string host;
    uint16_t port = 443;
    bool secure = true;
};
Endpoint makerEndpoint(Host host);   // the fixed list
Endpoint endpointFor(Host host);     // the same, but the test server in test builds

bool wellFormed(const HttpRequest& r);

// Takes one piece of the body to onBody, unless that must not happen (any more)
NetError passOn(std::string_view piece, int status, size_t& total, const std::function<void(std::string_view)>& onBody,
                const std::atomic<bool>& stop);
void addHeaderLine(std::string_view line, HttpResult& out);   // "Name: value"

} // namespace detail

#if defined(CPPDESK_TESTS)
// A test build never reaches a maker: every host is http://127.0.0.1:<port>, and nobody while the port is 0.
void setTestServer(uint16_t port);
// The options the last send() set on WinHTTP or libcurl, by number; a text option counts as 1
std::map<long, long> lastOptions();
#endif

} // namespace cppdesk::ai
