#include "https_client.hpp"

#include "../core/crypto_compat.hpp"

#if defined(_WIN32)
#include <winhttp.h>
#elif defined(__linux__)
#include <dlfcn.h>
#endif

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <mutex>
#include <system_error>
#include <thread>

namespace cppdesk::ai {

namespace {

#if defined(CPPDESK_TESTS)
std::atomic<uint16_t> g_testPort{0};
std::mutex g_optionsMutex;
std::map<long, std::string> g_options;
void clearOptions() {
    std::lock_guard<std::mutex> lk(g_optionsMutex);
    g_options.clear();
}
void noteOption(long option, const std::string& value) {
    std::lock_guard<std::mutex> lk(g_optionsMutex);
    g_options[option] = value;
}
#else
void clearOptions() {}
void noteOption(long, const std::string&) {}
#endif

// Visible ASCII, from the given first character on: nothing that ends a line
bool plain(std::string_view s, char first) {
    return std::all_of(s.begin(), s.end(), [&](char c) { return c >= first && c <= '~'; });
}

} // namespace

#if defined(CPPDESK_TESTS)
void setTestServer(uint16_t port) { g_testPort = port; }
std::map<long, std::string> lastOptions() {
    std::lock_guard<std::mutex> lk(g_optionsMutex);
    return g_options;
}
#endif

namespace detail {

Endpoint makerEndpoint(Host host) {
    switch (host) {
        case Host::OpenAiApi: return { "api.openai.com" };
        case Host::OpenAiEuropeApi: return { "eu.api.openai.com" };
        case Host::OpenAiAuth: return { "auth.openai.com" };
        case Host::AnthropicApi: return { "api.anthropic.com" };
    }
    return {};
}

Endpoint endpointFor([[maybe_unused]] Host host) {
#if defined(CPPDESK_TESTS)
    return { "127.0.0.1", g_testPort.load(), false };
#else
    return makerEndpoint(host);
#endif
}

bool wellFormed(const HttpRequest& r) {
    if (r.method.empty() || !std::all_of(r.method.begin(), r.method.end(), [](char c) { return c >= 'A' && c <= 'Z'; })) return false;
    if (r.path.empty() || r.path[0] != '/' || !plain(r.path, '!')) return false;   // without the slash it could change the host
    for (const auto& [name, value] : r.headers)
        if (name.empty() || !plain(name, '!') || name.find(':') != std::string::npos || !plain(value, ' ')) return false;
    return !r.bearer || (!r.bearer->empty() && plain(r.bearer->view(), '!'));
}

NetError passOn(std::string_view piece, int status, size_t& total, const std::function<void(std::string_view)>& onBody,
                const std::atomic<bool>& stop) {
    if (stop) return NetError::Stopped;
    if (status == 407) return NetError::Proxy;   // no maker says this
    if (status >= 300 && status < 400) return NetError::Redirect;
    if (piece.size() > kMaxAnswerBytes - total) return NetError::TooLarge;
    total += piece.size();
    if (!piece.empty()) onBody(piece);
    return NetError::None;
}

void addHeaderLine(std::string_view line, HttpResult& out) {
    const size_t colon = line.find(':');
    if (colon == std::string_view::npos) return;
    std::string name(line.substr(0, colon));
    std::transform(name.begin(), name.end(), name.begin(), [](char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c + 32) : c; });
    std::string_view value = line.substr(colon + 1);
    const size_t from = value.find_first_not_of(" \t\r\n"), to = value.find_last_not_of(" \t\r\n");
    out.headers.emplace_back(std::move(name), from == std::string_view::npos ? std::string() : std::string(value.substr(from, to - from + 1)));
}

void addWiped(std::string& to, std::string_view more) {
    if (to.capacity() - to.size() < more.size()) {
        std::string larger;
        larger.reserve(std::max(2 * to.capacity(), to.size() + more.size()));
        larger = to;   // fits, so it keeps its room
        wipeText(to);
        to.swap(larger);
    }
    to.append(more);
}

void wipeText(std::string& text) {
    crypto_secure_zero(text.data(), text.size());
    text.clear();
}

#if defined(_WIN32)
unsigned long requestFlags(const Endpoint& to) { return to.secure ? WINHTTP_FLAG_SECURE : 0; }
#endif

} // namespace detail

namespace {

using Clock = std::chrono::steady_clock;

#if defined(_WIN32)

struct Handle {
    HINTERNET h = nullptr;
    explicit Handle(HINTERNET from) : h(from) {}
    ~Handle() { if (h) WinHttpCloseHandle(h); }
    Handle(const Handle&) = delete;
    Handle& operator=(const Handle&) = delete;
};

// What WinHTTP's own threads share with the caller. WinHTTP keeps it until it has let go of the request, so the caller can
// leave at once when it is stopped.
struct Shared {
    std::mutex mu;
    std::condition_variable cv;
    bool done = false;
    DWORD error = 0, count = 0;
    std::string body;
    char buffer[16 * 1024];
    ~Shared() {   // a sign-in has its codes in the one and the login in the other
        crypto_secure_zero(body.data(), body.size());
        crypto_secure_zero(buffer, sizeof(buffer));
    }
};

void CALLBACK onStatus(HINTERNET, DWORD_PTR context, DWORD status, LPVOID info, DWORD length) {
    auto* holder = reinterpret_cast<std::shared_ptr<Shared>*>(context);
    if (!holder) return;
    DWORD error = 0, count = 0;
    switch (status) {
        case WINHTTP_CALLBACK_STATUS_HANDLE_CLOSING: delete holder; return;   // the last call there is
        case WINHTTP_CALLBACK_STATUS_SENDREQUEST_COMPLETE:
        case WINHTTP_CALLBACK_STATUS_HEADERS_AVAILABLE: break;
        case WINHTTP_CALLBACK_STATUS_DATA_AVAILABLE: count = *static_cast<DWORD*>(info); break;
        case WINHTTP_CALLBACK_STATUS_READ_COMPLETE: count = length; break;
        case WINHTTP_CALLBACK_STATUS_REQUEST_ERROR: error = static_cast<WINHTTP_ASYNC_RESULT*>(info)->dwError; break;
        default: return;
    }
    std::lock_guard<std::mutex> lk((*holder)->mu);
    (*holder)->done = true;
    (*holder)->error = error;
    (*holder)->count = count;
    (*holder)->cv.notify_all();
}

NetError kindOf(DWORD error) {
    switch (error) {
        case 0: return NetError::None;
        case ERROR_WINHTTP_SECURE_FAILURE: return NetError::Certificate;
        case ERROR_WINHTTP_TIMEOUT: return NetError::TimedOut;
        default: return NetError::NoNetwork;
    }
}

bool setNumber(HINTERNET h, DWORD option, DWORD value) {
    noteOption(static_cast<long>(option), std::to_string(value));
    return WinHttpSetOption(h, option, &value, sizeof(value));
}

std::wstring widen(std::string_view ascii) { return std::wstring(ascii.begin(), ascii.end()); }

bool addHeader(HINTERNET request, std::string_view name, std::string_view before, std::string_view value) {
    std::wstring line;
    line.reserve(name.size() + 2 + before.size() + value.size());   // so that it never moves and leaves a copy behind
    line.append(name.begin(), name.end()).append(L": ").append(before.begin(), before.end()).append(value.begin(), value.end());
    const bool ok = WinHttpAddRequestHeaders(request, line.c_str(), static_cast<DWORD>(line.size()), WINHTTP_ADDREQ_FLAG_ADD | WINHTTP_ADDREQ_FLAG_REPLACE);
    crypto_secure_zero(line.data(), line.size() * sizeof(wchar_t));
    return ok;
}

class WinHttpClient : public HttpsClient {
public:
    HttpResult send(const HttpRequest& r, const std::function<void(std::string_view)>& onBody, const std::atomic<bool>& stop) override {
        HttpResult out;
        out.error = run(r, onBody, stop, out);
        return out;
    }

private:
    static NetError run(const HttpRequest& r, const std::function<void(std::string_view)>& onBody, const std::atomic<bool>& stop, HttpResult& out) {
        clearOptions();
        if (!detail::wellFormed(r)) return NetError::BadRequest;
        if (stop) return NetError::Stopped;
        const detail::Endpoint to = detail::endpointFor(r.host);
        if (to.port == 0) return NetError::NoNetwork;
        const auto deadline = Clock::now() + std::chrono::seconds(r.maxSeconds);

        Handle session(WinHttpOpen(L"CppDesk", to.secure ? WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY : WINHTTP_ACCESS_TYPE_NO_PROXY,
                                   WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, WINHTTP_FLAG_ASYNC));
        if (!session.h) return NetError::NoNetwork;
        const int ms = r.maxSeconds * 1000;
        WinHttpSetTimeouts(session.h, 15000, 15000, ms, ms);
        setNumber(session.h, WINHTTP_OPTION_RECEIVE_RESPONSE_TIMEOUT, static_cast<DWORD>(ms));
        Handle connection(WinHttpConnect(session.h, widen(to.host).c_str(), to.port, 0));
        if (!connection.h) return NetError::NoNetwork;
        Handle request(WinHttpOpenRequest(connection.h, widen(r.method).c_str(), widen(r.path).c_str(), nullptr, WINHTTP_NO_REFERER,
                                          WINHTTP_DEFAULT_ACCEPT_TYPES, detail::requestFlags(to)));
        if (!request.h) return NetError::NoNetwork;
        if (!setNumber(request.h, WINHTTP_OPTION_DISABLE_FEATURE, WINHTTP_DISABLE_COOKIES | WINHTTP_DISABLE_REDIRECTS | WINHTTP_DISABLE_AUTHENTICATION))
            return NetError::NoNetwork;
        for (const auto& [name, value] : r.headers) if (!addHeader(request.h, name, "", value)) return NetError::BadRequest;
        if (r.bearer && !addHeader(request.h, "Authorization", "Bearer ", r.bearer->view())) return NetError::BadRequest;

        auto shared = std::make_shared<Shared>();
        shared->body = r.body;
        auto holder = std::make_unique<std::shared_ptr<Shared>>(shared);
        DWORD_PTR context = reinterpret_cast<DWORD_PTR>(holder.get());
        if (!WinHttpSetOption(request.h, WINHTTP_OPTION_CONTEXT_VALUE, &context, sizeof(context)) ||
            WinHttpSetStatusCallback(request.h, onStatus, WINHTTP_CALLBACK_FLAG_ALL_COMPLETIONS | WINHTTP_CALLBACK_FLAG_HANDLES, 0) == WINHTTP_INVALID_STATUS_CALLBACK)
            return NetError::NoNetwork;
        holder.release();   // onStatus deletes it when the request is closed

        // Starts one step and waits for its end, for Stop or for the time to be up
        auto step = [&](auto start) {
            {
                std::lock_guard<std::mutex> lk(shared->mu);
                shared->done = false;
            }
            if (!start()) return kindOf(GetLastError());
            std::unique_lock<std::mutex> lk(shared->mu);
            while (!shared->done) {
                if (stop) return NetError::Stopped;
                if (Clock::now() >= deadline) return NetError::TimedOut;
                shared->cv.wait_for(lk, std::chrono::milliseconds(50));
            }
            return kindOf(shared->error);
        };

        const DWORD size = static_cast<DWORD>(shared->body.size());
        NetError error = step([&] { return WinHttpSendRequest(request.h, WINHTTP_NO_ADDITIONAL_HEADERS, 0, size ? shared->body.data() : nullptr, size, size, context); });
        if (error == NetError::None) error = step([&] { return WinHttpReceiveResponse(request.h, nullptr); });
        if (error != NetError::None) return error;
        readHead(request.h, out);

        size_t total = 0;
        for (;;) {
            error = detail::passOn({}, out.status, total, onBody, stop);
            if (error == NetError::None) error = step([&] { return WinHttpQueryDataAvailable(request.h, nullptr); });
            if (error != NetError::None) return error;
            if (shared->count == 0) return cutOff(out, total) ? NetError::NoNetwork : NetError::None;
            const DWORD want = std::min<DWORD>(shared->count, sizeof(shared->buffer));
            error = step([&] { return WinHttpReadData(request.h, shared->buffer, want, nullptr); });
            if (error == NetError::None) error = detail::passOn({ shared->buffer, shared->count }, out.status, total, onBody, stop);
            if (error != NetError::None) return error;
            if (Clock::now() >= deadline) return NetError::TimedOut;   // also when something always arrives in time
        }
    }

    // WinHTTP says nothing when an answer of a known length ends early
    static bool cutOff(const HttpResult& out, size_t total) {
        for (const auto& [name, value] : out.headers) if (name == "content-length") return total < std::strtoull(value.c_str(), nullptr, 10);
        return false;
    }

    static void readHead(HINTERNET request, HttpResult& out) {
        DWORD status = 0, bytes = sizeof(status);
        WinHttpQueryHeaders(request, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX, &status, &bytes, WINHTTP_NO_HEADER_INDEX);
        out.status = static_cast<int>(status);
        bytes = 0;
        WinHttpQueryHeaders(request, WINHTTP_QUERY_RAW_HEADERS_CRLF, WINHTTP_HEADER_NAME_BY_INDEX, nullptr, &bytes, WINHTTP_NO_HEADER_INDEX);
        std::wstring raw(bytes / sizeof(wchar_t), L'\0');
        if (raw.empty() || !WinHttpQueryHeaders(request, WINHTTP_QUERY_RAW_HEADERS_CRLF, WINHTTP_HEADER_NAME_BY_INDEX, raw.data(), &bytes, WINHTTP_NO_HEADER_INDEX)) return;
        std::string text;
        for (const wchar_t c : raw) text += c < 0x80 ? static_cast<char>(c) : '?';
        for (size_t at = text.find('\n'); at != std::string::npos && at + 1 < text.size();) {   // after the status line
            const size_t end = text.find('\n', at + 1);
            detail::addHeaderLine(std::string_view(text).substr(at + 1, end == std::string::npos ? end : end - at - 1), out);
            at = end;
        }
    }
};

#elif defined(__linux__)

// The few parts of libcurl used, looked up by name when they are first needed (nothing is linked, and no headers are needed
// to build). The numbers are part of libcurl.so.4's fixed interface.
namespace curl {
constexpr int kUrl = 10002, kPostFields = 10015, kPostFieldSize = 30120, kHttpHeader = 10023, kCustomRequest = 10036, kUserAgent = 10018,
              kWriteFunction = 20011, kWriteData = 10001, kHeaderFunction = 20079, kHeaderData = 10029, kNetrc = 51, kFollowLocation = 52,
              kSslVerifyPeer = 64, kSslVerifyHost = 81, kConnectTimeout = 78, kNoSignal = 99, kNoProxy = 10177, kProtocols = 181,
              kProtocolsText = 10318, kQuickExit = 322, kSuppressConnectHeaders = 265, kInfoConnectCode = 0x200000 + 22;
constexpr long kProtocolHttp = 1, kProtocolHttps = 2, kGlobalDefault = 3;
constexpr int kMessageDone = 1, kTimedOut = 28;

struct List { char* data; List* next; };
struct Message { int kind; void* easy; union { void* whatever; int result; } data; };

struct Api {
    int (*globalInit)(long) = nullptr;
    void* (*easyInit)() = nullptr;
    int (*set)(void*, int, ...) = nullptr;
    int (*getInfo)(void*, int, ...) = nullptr;
    void (*easyCleanup)(void*) = nullptr;
    List* (*append)(List*, const char*) = nullptr;
    void (*freeList)(List*) = nullptr;
    void* (*multiInit)() = nullptr;
    int (*add)(void*, void*) = nullptr;
    int (*removeHandle)(void*, void*) = nullptr;
    int (*perform)(void*, int*) = nullptr;
    int (*poll)(void*, void*, unsigned, int, int*) = nullptr;   // 7.66 and later
    Message* (*read)(void*, int*) = nullptr;
    int (*multiCleanup)(void*) = nullptr;
};

template <class F> bool find(void* lib, const char* name, F& out) {
    out = reinterpret_cast<F>(dlsym(lib, name));
    return out != nullptr;
}

// The library stays loaded until the process ends; when it is missing the next request looks again
const Api* load() {
    static std::mutex mu;
    static Api api;
    static bool ok = false;
    std::lock_guard<std::mutex> lk(mu);
    if (ok) return &api;
    void* lib = dlopen("libcurl.so.4", RTLD_NOW | RTLD_LOCAL);
    if (!lib) return nullptr;
    ok = find(lib, "curl_global_init", api.globalInit) && find(lib, "curl_easy_init", api.easyInit) && find(lib, "curl_easy_setopt", api.set) && find(lib, "curl_easy_getinfo", api.getInfo) &&
         find(lib, "curl_easy_cleanup", api.easyCleanup) && find(lib, "curl_slist_append", api.append) && find(lib, "curl_slist_free_all", api.freeList) &&
         find(lib, "curl_multi_init", api.multiInit) && find(lib, "curl_multi_add_handle", api.add) && find(lib, "curl_multi_remove_handle", api.removeHandle) &&
         find(lib, "curl_multi_perform", api.perform) && find(lib, "curl_multi_poll", api.poll) && find(lib, "curl_multi_info_read", api.read) &&
         find(lib, "curl_multi_cleanup", api.multiCleanup) && api.globalInit(kGlobalDefault) == 0;
    return ok ? &api : nullptr;
}
} // namespace curl

class CurlClient : public HttpsClient {
public:
    HttpResult send(const HttpRequest& r, const std::function<void(std::string_view)>& onBody, const std::atomic<bool>& stop) override {
        HttpResult out;
        clearOptions();
        if (!detail::wellFormed(r)) out.error = NetError::BadRequest;
        else if (stop) out.error = NetError::Stopped;
        else if (const curl::Api* api = curl::load()) {
            auto t = std::make_unique<Transfer>(*api);
            const NetError error = t->run(r, onBody, stop);
            out = t->out;
            out.error = error;
            // Before 7.87 the clean-up waits for a slow name lookup, and Stop or closing CppDesk must not. There is one only
            // while no answer has begun. The thread owns everything that libcurl still points to, and the library stays loaded.
            if (error != NetError::None && out.status == 0) {
                try { std::thread([t = std::move(t)]() mutable { t.reset(); }).detach(); }
                catch (const std::system_error&) {}   // then it is cleaned up here
            }
        } else out.error = NetError::NoLibrary;
        return out;
    }

private:
    struct Transfer {
        const curl::Api& api;
        HttpResult out{};
        std::string body{};
        void* easy = nullptr;
        void* multi = nullptr;
        bool added = false;
        curl::List* headers = nullptr;
        std::string fresh{};   // arrived, not handed on yet

        explicit Transfer(const curl::Api& a) : api(a) {}
        Transfer(const Transfer&) = delete;
        Transfer& operator=(const Transfer&) = delete;
        ~Transfer() {
            detail::wipeText(fresh);
            if (added) api.removeHandle(multi, easy);
            if (easy) api.easyCleanup(easy);
            detail::wipeText(body);   // a sign-in has its codes in there
            if (multi) api.multiCleanup(multi);
            for (curl::List* l = headers; l; l = l->next) crypto_secure_zero(l->data, std::char_traits<char>::length(l->data));   // the key is in one of them
            api.freeList(headers);
        }

        bool set(int option, long value) {
            noteOption(option, std::to_string(value));
            return api.set(easy, option, value) == 0;
        }
        bool set(int option, const char* value) {
            noteOption(option, value);
            return api.set(easy, option, value) == 0;
        }
        bool addHeader(std::string_view name, std::string_view before, std::string_view value) {
            std::string line;
            line.reserve(name.size() + 2 + before.size() + value.size());   // so that it never moves and leaves a copy behind
            line.append(name).append(value.empty() ? ";" : ": ").append(before).append(value);   // "Name;" sends an empty one
            curl::List* longer = api.append(headers, line.c_str());
            crypto_secure_zero(line.data(), line.size());
            if (longer) headers = longer;
            return longer != nullptr;
        }

        static size_t onData(char* data, size_t one, size_t n, void* self) {
            auto& t = *static_cast<Transfer*>(self);
            detail::addWiped(t.fresh, { data, one * n });
            return t.fresh.size() > 2 * kMaxAnswerBytes ? 0 : one * n;
        }
        static size_t onHeader(char* data, size_t one, size_t n, void* self) {
            auto& t = *static_cast<Transfer*>(self);
            const std::string_view line(data, one * n);
            if (line.rfind("HTTP/", 0) == 0) {   // a new answer: the one before it was a proxy's or a "100 Continue"
                t.out.headers.clear();
                t.out.status = 0;
                const size_t space = line.find(' ');
                for (size_t i = space; space != std::string_view::npos && i < space + 3 && i + 1 < line.size(); ++i)
                    if (line[i + 1] >= '0' && line[i + 1] <= '9') t.out.status = t.out.status * 10 + (line[i + 1] - '0');
            } else {
                detail::addHeaderLine(line, t.out);
            }
            return one * n;
        }

        bool prepare(const HttpRequest& r, const detail::Endpoint& to) {
            body = r.body;
            easy = api.easyInit();
            multi = api.multiInit();
            if (!easy || !multi) return false;
            const std::string scheme = to.secure ? "https" : "http";
            // Every one of these must hold, or nothing is sent
            if (!set(curl::kFollowLocation, 0L) || !set(curl::kNetrc, 0L) || !set(curl::kSslVerifyPeer, 1L) || !set(curl::kSslVerifyHost, 2L) || !set(curl::kNoSignal, 1L) || !set(curl::kSuppressConnectHeaders, 1L)) return false;
            if (!set(curl::kProtocolsText, scheme.c_str()) && !set(curl::kProtocols, to.secure ? curl::kProtocolHttps : curl::kProtocolHttp)) return false;   // the text form is 7.85 and later
            if (!set(curl::kUrl, (scheme + "://" + to.host + ":" + std::to_string(to.port) + r.path).c_str()) || !set(curl::kUserAgent, "CppDesk") || !set(curl::kConnectTimeout, 15L)) return false;
            set(curl::kQuickExit, 1L);   // 7.87 and later: Stop does not wait for a slow name lookup
            if (!to.secure && !set(curl::kNoProxy, "*")) return false;
            if (r.method != "GET") {
                if (api.set(easy, curl::kPostFieldSize, static_cast<int64_t>(body.size())) != 0 || api.set(easy, curl::kPostFields, body.c_str()) != 0 ||
                    !set(curl::kCustomRequest, r.method.c_str())) return false;
            }
            for (const auto& [name, value] : r.headers) if (!addHeader(name, "", value)) return false;
            if (r.bearer && !addHeader("Authorization", "Bearer ", r.bearer->view())) return false;
            curl::List* longer = api.append(headers, "Expect:");   // no pause before a large body
            if (!longer) return false;
            headers = longer;
            if (api.set(easy, curl::kHttpHeader, headers) != 0 || api.set(easy, curl::kWriteFunction, &Transfer::onData) != 0 || api.set(easy, curl::kWriteData, this) != 0 ||
                api.set(easy, curl::kHeaderFunction, &Transfer::onHeader) != 0 || api.set(easy, curl::kHeaderData, this) != 0) return false;
            added = api.add(multi, easy) == 0;
            return added;
        }

        NetError run(const HttpRequest& r, const std::function<void(std::string_view)>& onBody, const std::atomic<bool>& stop) {
            const detail::Endpoint to = detail::endpointFor(r.host);
            if (to.port == 0) return NetError::NoNetwork;
            const auto deadline = Clock::now() + std::chrono::seconds(r.maxSeconds);
            if (!prepare(r, to)) return NetError::NoLibrary;
            size_t total = 0;
            for (;;) {
                int running = 0;
                if (api.perform(multi, &running) != 0) return NetError::NoNetwork;
                const NetError error = detail::passOn(fresh, out.status, total, onBody, stop);
                if (error != NetError::None) return error;
                detail::wipeText(fresh);
                if (running == 0) return finished();
                if (Clock::now() >= deadline) return NetError::TimedOut;
                api.poll(multi, nullptr, 0, 100, nullptr);
            }
        }

        NetError finished() const {
            int left = 0;
            const curl::Message* m = api.read(multi, &left);
            if (!m || m->kind != curl::kMessageDone) return NetError::NoNetwork;
            long proxy = 0;
            if (m->data.result != 0 && api.getInfo(easy, curl::kInfoConnectCode, &proxy) == 0 && proxy == 407) return NetError::Proxy;
            switch (m->data.result) {
                case 0: return NetError::None;
                case curl::kTimedOut: return NetError::TimedOut;
                case 51: case 60: case 77: case 83: case 91: return NetError::Certificate;   // the peer's, or the system's list of authorities
                default: return NetError::NoNetwork;
            }
        }
    };
};

#endif

} // namespace

#if defined(_WIN32)
std::unique_ptr<HttpsClient> systemHttpsClient() { return std::make_unique<WinHttpClient>(); }
#elif defined(__linux__)
std::unique_ptr<HttpsClient> systemHttpsClient() { return std::make_unique<CurlClient>(); }
#endif

} // namespace cppdesk::ai
