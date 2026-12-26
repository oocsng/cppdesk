#include "chatgpt_login.hpp"

#include "maker_api.hpp"
#include "../core/crypto_compat.hpp"
#include "../core/crypto_identity.hpp"
#include "../net/socket_compat.hpp"

#if !defined(_WIN32)
#include <openssl/bn.h>
#include <openssl/core_names.h>
#include <openssl/evp.h>
#include <openssl/param_build.h>
#include <openssl/rsa.h>
#include <sys/file.h>
#include <sys/stat.h>
#endif

#include <algorithm>
#include <array>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <thread>
#include <utility>
#include <vector>

namespace cppdesk::ai::detail {

namespace {

constexpr const char* kIssuer = "https://auth.openai.com";
constexpr const char* kResource = "https://api.openai.com/v1";
constexpr const char* kCallbackPath = "/auth/callback";   // for good: OpenAI lets only the port change
constexpr const char* kNewClient = "dynamic_agent_client";   // the way in for a first sign-in, never kept
constexpr const char* kPlanRight = "chatgpt.tokens.use.direct";
constexpr size_t kMaxRequest = 16 * 1024;
constexpr int64_t kClockSlack = 300;   // seconds

bool isWord(std::string_view s, size_t most, std::string_view more) {
    return !s.empty() && s.size() <= most && std::all_of(s.begin(), s.end(), [&](char c) {
        return (c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || more.find(c) != std::string_view::npos;
    });
}
bool isClient(std::string_view s) { return isWord(s, 200, "_-.") && s != kNewClient; }
bool isHost(std::string_view s) { return s.starts_with("urn:uuid:") && isWord(s.substr(9), 36, "-"); }
bool isToken(std::string_view s) { return !s.empty() && s.size() <= 64 * 1024 && std::all_of(s.begin(), s.end(), [](char c) { return c > ' ' && c <= '~'; }); }

std::string base64Url(const std::vector<uint8_t>& bytes) {
    std::string s = base64(bytes);
    for (char& c : s) c = c == '+' ? '-' : c == '/' ? '_' : c;
    s.resize(std::min(s.find('='), s.size()));
    return s;
}

std::optional<std::vector<uint8_t>> fromBase64Url(std::string_view s) {
    std::vector<uint8_t> out;
    uint32_t bits = 0;
    int have = 0;
    for (const char c : s) {
        const int v = c >= 'A' && c <= 'Z' ? c - 'A' : c >= 'a' && c <= 'z' ? c - 'a' + 26 : c >= '0' && c <= '9' ? c - '0' + 52 : c == '-' ? 62 : c == '_' ? 63 : -1;
        if (v < 0) return std::nullopt;
        bits = (bits << 6) | static_cast<uint32_t>(v);
        if ((have += 6) >= 8) out.push_back(static_cast<uint8_t>(bits >> (have -= 8)));
    }
    if (s.size() % 4 == 1) return std::nullopt;
    return out;
}

std::optional<std::string> randomText() {
    std::vector<uint8_t> bytes(32);
    if (!CryptoUtils::randomBytes(bytes.data(), bytes.size())) return std::nullopt;
    std::string out = base64Url(bytes);
    crypto_secure_zero(bytes.data(), bytes.size());
    return out;
}

void addEscaped(std::string& out, std::string_view text) {
    for (const char c : text) {
        if (isWord({ &c, 1 }, 1, "-._~")) {
            out += c;
        } else {
            static const char* hex = "0123456789ABCDEF";
            out += '%';
            out += hex[static_cast<unsigned char>(c) >> 4];
            out += hex[c & 15];
        }
    }
}

std::string form(std::initializer_list<std::pair<std::string_view, std::string_view>> fields) {
    size_t room = 0;
    for (const auto& [name, value] : fields) room += name.size() + 3 * value.size() + 2;
    std::string out;
    out.reserve(room);   // so that it never moves and leaves a secret behind
    for (const auto& [name, value] : fields) {
        if (!out.empty()) out += '&';
        out += name;
        out += '=';
        addEscaped(out, value);
    }
    return out;
}

// Nothing when an escape is broken
std::optional<std::string> unescape(std::string_view s) {
    std::string out;
    out.reserve(s.size());
    for (size_t i = 0; i < s.size(); ++i) {
        if (s[i] != '%') { out += s[i] == '+' ? ' ' : s[i]; continue; }
        const auto digit = [&](size_t at) { return at >= s.size() ? -1 : s[at] >= '0' && s[at] <= '9' ? s[at] - '0' : (s[at] | 32) >= 'a' && (s[at] | 32) <= 'f' ? (s[at] | 32) - 'a' + 10 : -1; };
        const int high = digit(i + 1), low = digit(i + 2);
        if (high < 0 || low < 0) return std::nullopt;
        out += static_cast<char>(high * 16 + low);
        i += 2;
    }
    return out;
}

HttpRequest authRequest(const char* method, std::string path) {
    HttpRequest r;
    r.host = Host::OpenAiAuth;
    r.method = method;
    r.path = std::move(path);
    r.maxSeconds = 20;
    if (r.method == "POST") r.headers = { { "Content-Type", "application/x-www-form-urlencoded" } };
    r.headers.push_back({ "Accept", "application/json" });
    return r;
}

std::string page(const char* status, const std::string& headers, const std::string& body) {
    return std::string("HTTP/1.1 ") + status + "\r\nConnection: close\r\nCache-Control: no-store\r\nReferrer-Policy: no-referrer\r\nX-Content-Type-Options: nosniff\r\n" +
           headers + "Content-Length: " + std::to_string(body.size()) + "\r\n\r\n" + body;
}
std::string refusal(const char* status) { return page(status, "Content-Type: text/plain\r\n", "CppDesk did not take this.\n"); }

bool rsaSha256(const std::vector<uint8_t>& n, const std::vector<uint8_t>& e, std::string_view text, const std::vector<uint8_t>& signature) {
    if (n.size() < 256 || n.size() > 1024 || e.empty() || e.size() > 8 || signature.size() != n.size()) return false;
    auto hash = CryptoUtils::sha256(text.data(), text.size());
#if defined(_WIN32)
    BCRYPT_RSAKEY_BLOB head{ BCRYPT_RSAPUBLIC_MAGIC, static_cast<ULONG>(n.size() * 8), static_cast<ULONG>(e.size()), static_cast<ULONG>(n.size()), 0, 0 };
    std::vector<uint8_t> blob(sizeof(head));
    std::memcpy(blob.data(), &head, sizeof(head));
    blob.insert(blob.end(), e.begin(), e.end());
    blob.insert(blob.end(), n.begin(), n.end());
    BCRYPT_ALG_HANDLE alg = nullptr;
    BCRYPT_KEY_HANDLE key = nullptr;
    BCRYPT_PKCS1_PADDING_INFO pad{ BCRYPT_SHA256_ALGORITHM };
    const bool ok = BCryptOpenAlgorithmProvider(&alg, BCRYPT_RSA_ALGORITHM, nullptr, 0) >= 0 &&
                    BCryptImportKeyPair(alg, nullptr, BCRYPT_RSAPUBLIC_BLOB, &key, blob.data(), static_cast<ULONG>(blob.size()), 0) >= 0 &&
                    BCryptVerifySignature(key, &pad, hash.data(), static_cast<ULONG>(hash.size()), const_cast<PUCHAR>(signature.data()),
                                          static_cast<ULONG>(signature.size()), BCRYPT_PAD_PKCS1) == 0;
    if (key) BCryptDestroyKey(key);
    if (alg) BCryptCloseAlgorithmProvider(alg, 0);
    return ok;
#else
    BIGNUM *bn = BN_bin2bn(n.data(), static_cast<int>(n.size()), nullptr), *be = BN_bin2bn(e.data(), static_cast<int>(e.size()), nullptr);
    OSSL_PARAM_BLD* build = OSSL_PARAM_BLD_new();
    OSSL_PARAM* params = nullptr;
    EVP_PKEY* key = nullptr;
    EVP_PKEY_CTX *make = EVP_PKEY_CTX_new_from_name(nullptr, "RSA", nullptr), *check = nullptr;
    const EVP_MD* sha = EVP_sha256();
    const bool ok = bn && be && build && make && OSSL_PARAM_BLD_push_BN(build, OSSL_PKEY_PARAM_RSA_N, bn) == 1 && OSSL_PARAM_BLD_push_BN(build, OSSL_PKEY_PARAM_RSA_E, be) == 1 &&
                    (params = OSSL_PARAM_BLD_to_param(build)) && EVP_PKEY_fromdata_init(make) == 1 && EVP_PKEY_fromdata(make, &key, EVP_PKEY_PUBLIC_KEY, params) == 1 &&
                    (check = EVP_PKEY_CTX_new(key, nullptr)) && EVP_PKEY_verify_init(check) == 1 && EVP_PKEY_CTX_set_rsa_padding(check, RSA_PKCS1_PADDING) == 1 &&
                    EVP_PKEY_CTX_set_signature_md(check, sha) == 1 && EVP_PKEY_verify(check, signature.data(), signature.size(), hash.data(), hash.size()) == 1;
    EVP_PKEY_CTX_free(check);
    EVP_PKEY_CTX_free(make);
    EVP_PKEY_free(key);
    OSSL_PARAM_free(params);
    OSSL_PARAM_BLD_free(build);
    BN_free(bn);
    BN_free(be);
    return ok;
#endif
}

std::filesystem::path idsFile(const std::filesystem::path& folder) { return folder / "chatgpt-app.json"; }

} // namespace

AppIds loadAppIds(const std::filesystem::path& folder) {
    AppIds ids;
    {
        std::ifstream in(idsFile(folder), std::ios::binary);
        std::string text(4096, '\0');
        in.read(text.data(), static_cast<std::streamsize>(text.size()));
        text.resize(static_cast<size_t>(in.gcount()));
        const auto json = readJson(text);
        if (json) ids = { json->at("host").text, json->at("client").text, json->at("user").text };
    }
    if (!isClient(ids.client)) ids.client = ids.user = "";
    if (isHost(ids.host)) return ids;
    std::array<uint8_t, 16> b{};
    if (!CryptoUtils::randomBytes(b.data(), b.size())) return {};
    b[6] = static_cast<uint8_t>((b[6] & 0x0F) | 0x40);   // a random UUID, version 4
    b[8] = static_cast<uint8_t>((b[8] & 0x3F) | 0x80);
    const std::string hex = CryptoUtils::toHex(b.data(), b.size());
    ids.host = "urn:uuid:" + hex.substr(0, 8) + "-" + hex.substr(8, 4) + "-" + hex.substr(12, 4) + "-" + hex.substr(16, 4) + "-" + hex.substr(20);
    saveAppIds(folder, ids);
    return ids;
}

bool saveAppIds(const std::filesystem::path& folder, const AppIds& ids) {
    std::error_code ec;
    std::filesystem::create_directories(folder, ec);
    const auto file = idsFile(folder);
    auto next = file;
    next += ".tmp";
    {
        std::ofstream out(next, std::ios::binary | std::ios::trunc);
        out << "{\"host\":" << jsonText(ids.host) << ",\"client\":" << jsonText(ids.client) << ",\"user\":" << jsonText(ids.user) << "}";
        if (!out.flush()) return false;
    }
    std::filesystem::rename(next, file, ec);   // the old one stays whole when this is cut off
    return !ec;
}

std::optional<SignInTry> newSignInTry(const AppIds& ids, uint16_t port, bool another, bool askConsent) {
    auto state = randomText(), nonce = randomText(), verifier = randomText();
    if (!state || !nonce || !verifier || ids.host.empty()) return std::nullopt;
    SignInTry t;
    t.host = ids.host;
    if (!another) {
        t.client = ids.client;
        t.user = ids.user;
    }
    t.state = std::move(*state);
    t.nonce = std::move(*nonce);
    t.redirect = "http://127.0.0.1:" + std::to_string(port) + kCallbackPath;
    t.verifier = Secret{ *verifier };
    wipeText(*verifier);
    t.askConsent = askConsent;
    return t;
}

std::string signInAddress(const SignInTry& t) {
    const auto hash = CryptoUtils::sha256(t.verifier.view().data(), t.verifier.view().size());
    std::string address = std::string(kIssuer) + "/api/accounts/authorize?" +
        form({ { "client_id", t.client.empty() ? std::string_view(kNewClient) : std::string_view(t.client) }, { "ext_agent_host_id", t.host }, { "response_type", "code" }, { "redirect_uri", t.redirect },
               { "scope", "openid profile email offline_access resource.invoke chatgpt.tokens.use.direct" }, { "resource", kResource },
               { "state", t.state }, { "nonce", t.nonce }, { "code_challenge_method", "S256" }, { "code_challenge", base64Url({ hash.begin(), hash.end() }) } });
    if (t.client.empty()) address += "&agent_name_hint=CppDesk";
    if (t.askConsent) address += "&prompt=consent";
    return address;
}

std::string clientFor(const SignInTry& t, const Callback& answer) {
    if (t.client.empty()) return isClient(answer.client) ? answer.client : "";
    return answer.client.empty() || answer.client == t.client ? t.client : "";
}

SignInListener::~SignInListener() { close(); }

void SignInListener::close() {
    socket_close(static_cast<socket_t>(socket_));
    socket_ = static_cast<uintptr_t>(INVALID_SOCKET_VAL);
}

bool SignInListener::open() {
    const auto start = randomText();
    if (!start || !socket_init_network()) return false;
    startPath_ = "/start/" + *start;
    const socket_t s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (s == INVALID_SOCKET_VAL) return false;
    socket_ = static_cast<uintptr_t>(s);
#if defined(_WIN32)
    const int on = 1;   // without it another program could take the port over
    if (setsockopt(s, SOL_SOCKET, SO_EXCLUSIVEADDRUSE, reinterpret_cast<const char*>(&on), sizeof(on)) != 0) return false;
#else
    fcntl(s, F_SETFD, FD_CLOEXEC);   // the browser that is started must not hold it
#endif
    sockaddr_in at{};
    at.sin_family = AF_INET;
    at.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    socklen_t size = sizeof(at);
    if (bind(s, reinterpret_cast<sockaddr*>(&at), sizeof(at)) != 0 || listen(s, 16) != 0 || !socket_set_nonblocking(s, true) ||
        getsockname(s, reinterpret_cast<sockaddr*>(&at), &size) != 0) return false;
    port_ = ntohs(at.sin_port);
    return port_ != 0;
}

std::string SignInListener::startAddress() const { return "http://127.0.0.1:" + std::to_string(port_) + startPath_; }

// What to say to one request; out is set by the answer that ends the sign-in
std::string SignInListener::reply(std::string_view request, const SignInTry& t, std::optional<Callback>& out) {
    const size_t lineEnd = request.find("\r\n");
    const std::string_view line = request.substr(0, lineEnd);
    if (!line.starts_with("GET ") || !line.ends_with(" HTTP/1.1")) return refusal("405 Method Not Allowed");
    const std::string_view target = line.substr(4, line.size() - 4 - 9);

    // Only a browser that was sent to this very address: a page elsewhere whose name leads here says another name
    int hosts = 0;
    bool ours = true;
    for (size_t at = lineEnd + 2; at < request.size();) {
        const size_t end = request.find("\r\n", at);
        HttpResult one;
        addHeaderLine(request.substr(at, end - at), one);
        if (!one.headers.empty() && one.headers[0].first == "host") {
            ++hosts;
            ours = ours && one.headers[0].second == "127.0.0.1:" + std::to_string(port_);
        }
        if (end == std::string_view::npos) break;
        at = end + 2;
    }
    if (hosts != 1 || !ours) return refusal("403 Forbidden");

    if (target == startPath_ && !std::exchange(started_, true)) return page("302 Found", "Location: " + signInAddress(t) + "\r\n", "");
    const size_t mark = target.find('?');
    if (mark == std::string_view::npos || target.substr(0, mark) != kCallbackPath) return refusal("404 Not Found");

    std::vector<std::pair<std::string, std::string>> fields;
    const auto wipeFields = [&] { for (auto& f : fields) wipeText(f.second); };
    for (size_t at = mark + 1; at <= target.size();) {
        const size_t end = std::min(target.find('&', at), target.size());
        const std::string_view pair = target.substr(at, end - at);
        const size_t is = std::min(pair.find('='), pair.size());
        auto name = unescape(pair.substr(0, is)), value = unescape(pair.substr(std::min(is + 1, pair.size())));
        if (!name || !value) { wipeFields(); return refusal("400 Bad Request"); }
        fields.emplace_back(std::move(*name), std::move(*value));
        at = end + 1;
    }
    bool twice = false;
    const auto field = [&](std::string_view name) {
        const std::string* found = nullptr;
        for (const auto& f : fields) {
            if (f.first != name) continue;
            twice = twice || found;
            found = &f.second;
        }
        return found;
    };
    const std::string *state = field("state"), *issuer = field("iss"), *error = field("error"), *code = field("code"), *client = field("client_id");
    // OpenAI's pages show no "iss", so a missing one is taken; a wrong one is not
    const bool good = !twice && state && *state == t.state && (!issuer || *issuer == kIssuer) && (error ? !code : code && isToken(*code));
    if (!good) { wipeFields(); return refusal("400 Bad Request"); }
    out.emplace();
    out->kind = !error ? Callback::Kind::Code : *error == "access_denied" ? Callback::Kind::Denied : Callback::Kind::Failed;
    if (code) out->code = Secret{ *code };
    if (client) out->client = *client;
    wipeFields();
    const std::string once = randomText().value_or("x");
    return page("200 OK", "Content-Type: text/html; charset=utf-8\r\nContent-Security-Policy: default-src 'none'; script-src 'nonce-" + once + "'; base-uri 'none'; form-action 'none'; frame-ancestors 'none'\r\n",
                "<!doctype html><html lang=\"en\"><meta charset=\"utf-8\"><title>CppDesk</title><script nonce=\"" + once + "\">history.replaceState(null,\"\",\"" + kCallbackPath + "\")</script>"
                "<h1>Go back to CppDesk</h1><p>CppDesk has the answer. You can close this page.</p><p>Never send the address of this page to anyone.</p></html>");
}

Callback SignInListener::wait(const SignInTry& t, std::chrono::milliseconds limit, const std::atomic<bool>& stop) {
    using Clock = std::chrono::steady_clock;
    struct Guest {   // browsers open connections that they may never use, so one must not wait for another
        socket_t s;
        std::string request;
        Clock::time_point until;
    };
    std::vector<Guest> guests;
    std::optional<Callback> out;
    const auto end = Clock::now() + limit;
    while (!out && !stop && Clock::now() < end) {
        fd_set set;
        FD_ZERO(&set);
        socket_t highest = static_cast<socket_t>(socket_);
        FD_SET(highest, &set);
        for (const Guest& g : guests) {
            FD_SET(g.s, &set);
            highest = std::max(highest, g.s);
        }
        timeval tick{ 0, 50 * 1000 };
        if (select(socket_select_nfds(highest), &set, nullptr, nullptr, &tick) < 0) FD_ZERO(&set);
        for (size_t i = 0; i < guests.size() && !out;) {
            Guest& g = guests[i];
            bool leaves = Clock::now() >= g.until;
            if (FD_ISSET(g.s, &set)) {
                char buf[4096];
                const auto n = ::recv(g.s, buf, sizeof(buf), 0);
                if (n > 0) addWiped(g.request, { buf, static_cast<size_t>(n) });
                crypto_secure_zero(buf, sizeof(buf));
                const size_t head = g.request.find("\r\n\r\n");
                leaves = leaves || n <= 0 || head != std::string::npos || g.request.size() > kMaxRequest;
                if (head != std::string::npos) {
                    const std::string answer = reply(std::string_view(g.request).substr(0, head), t, out);
                    socket_set_nonblocking(g.s, false);   // a small answer: it fits into the system's buffer
                    ::send(g.s, answer.data(), static_cast<int>(answer.size()), 0);
                }
            }
            if (!leaves) { ++i; continue; }
            wipeText(g.request);
            socket_close(g.s);
            guests.erase(guests.begin() + static_cast<std::ptrdiff_t>(i));
        }
        if (out || !FD_ISSET(static_cast<socket_t>(socket_), &set)) continue;
        const socket_t s = accept(static_cast<socket_t>(socket_), nullptr, nullptr);
        if (s == INVALID_SOCKET_VAL) continue;
#if !defined(_WIN32)
        fcntl(s, F_SETFD, FD_CLOEXEC);
        if (s >= FD_SETSIZE) { socket_close(s); continue; }
#endif
        socket_set_nosigpipe(s);
        socket_set_nonblocking(s, true);
        if (guests.size() >= 16) {   // the oldest goes
            wipeText(guests.front().request);
            socket_close(guests.front().s);
            guests.erase(guests.begin());
        }
        guests.push_back({ s, {}, Clock::now() + std::chrono::seconds(10) });
    }
    close();
    for (Guest& g : guests) {
        wipeText(g.request);
        socket_close(g.s);
    }
    if (stop) return {};
    if (out) return std::move(*out);
    Callback late;
    late.kind = Callback::Kind::TimeUp;
    return late;
}

Secret packLogin(const Login& l) {
    const std::string first = "{\"client\":" + jsonText(l.client) + ",\"user\":" + jsonText(l.user) + ",\"email\":" + jsonText(l.email) + ",\"expires\":" + std::to_string(l.expires);
    std::string text;
    text.reserve(first.size() + l.access.view().size() + l.refresh.view().size() + 40);
    text.append(first).append(",\"access\":\"").append(l.access.view()).append("\",\"refresh\":\"").append(l.refresh.view()).append("\"}");
    Secret out{ text };
    wipeText(text);
    return out;
}

std::optional<Login> unpackLogin(const Secret& packed) {
    auto json = readJson(packed.view());
    if (!json) return std::nullopt;
    Login l;
    l.client = json->at("client").text;
    l.user = json->at("user").text;
    l.email = json->at("email").text;
    l.expires = static_cast<int64_t>(json->at("expires").number);
    const bool whole = isClient(l.client) && !l.user.empty() && isToken(json->at("access").text) && isToken(json->at("refresh").text);
    if (whole) {
        l.access = Secret{ json->at("access").text };
        l.refresh = Secret{ json->at("refresh").text };
    }
    wipeJson(*json);
    if (!whole) return std::nullopt;
    return l;
}

HttpRequest codeRequest(const SignInTry& t, const std::string& client, const Secret& code) {
    HttpRequest r = authRequest("POST", "/api/accounts/oauth/token");
    r.body = form({ { "grant_type", "authorization_code" }, { "client_id", client }, { "code", code.view() }, { "code_verifier", t.verifier.view() },
                    { "redirect_uri", t.redirect }, { "resource", kResource } });
    return r;
}
HttpRequest renewRequest(const Login& l) {
    HttpRequest r = authRequest("POST", "/api/accounts/oauth/token");
    r.body = form({ { "grant_type", "refresh_token" }, { "client_id", l.client }, { "refresh_token", l.refresh.view() }, { "resource", kResource } });
    return r;
}
HttpRequest keysRequest() { return authRequest("GET", "/.well-known/jwks.json"); }
HttpRequest discoveryRequest() { return authRequest("GET", "/.well-known/openid-configuration"); }

std::string revokePath(const Json& discovery) {
    const std::string &address = discovery.at("revocation_endpoint").text, host = kIssuer;
    return address.starts_with(host + "/") ? address.substr(host.size()) : "";
}
HttpRequest revokeRequest(const std::string& path, const Login& l) {
    HttpRequest r = authRequest("POST", path);
    r.maxSeconds = 10;
    r.body = form({ { "token", l.refresh.view() }, { "token_type_hint", "refresh_token" }, { "client_id", l.client } });
    return r;
}

bool takeTokens(const Json& answer, int64_t now, Login& l) {
    const std::string &access = answer.at("access_token").text, &refresh = answer.at("refresh_token").text;
    const uint32_t seconds = answer.at("expires_in").count();
    if (!isToken(access) || !isToken(refresh) || seconds == 0) return false;
    l.access = Secret{ access };
    l.refresh = Secret{ refresh };
    l.expires = now + seconds;
    return true;
}

bool mayUsePlan(const Json& answer) { return (" " + answer.at("scope").text + " ").find(std::string(" ") + kPlanRight + " ") != std::string::npos; }

std::string tokenError(const Json& answer) {
    const Json& e = answer.at("error");
    return e.kind == Json::Kind::Text ? e.text : e.at("code").text;
}

bool endsLogin(std::string_view e) {
    static constexpr std::string_view kEnds[] = { "invalid_grant", "invalid_refresh_token", "token_expired", "refresh_token_expired", "refresh_token_invalidated", "refresh_token_reused", "invalid_client" };
    return std::find(std::begin(kEnds), std::end(kEnds), e) != std::end(kEnds);
}

TokenCheck checkIdToken(std::string_view token, const Json& keys, const std::string& client, const std::string& nonce, int64_t now, std::string& user, std::string& email) {
    const size_t one = token.find('.'), two = one == std::string_view::npos ? one : token.find('.', one + 1);
    if (two == std::string_view::npos || token.size() > 64 * 1024) return TokenCheck::Bad;
    const auto head = fromBase64Url(token.substr(0, one)), body = fromBase64Url(token.substr(one + 1, two - one - 1)), signature = fromBase64Url(token.substr(two + 1));
    if (!head || !body || !signature) return TokenCheck::Bad;
    const auto text = [](const std::vector<uint8_t>& v) { return std::string_view(reinterpret_cast<const char*>(v.data()), v.size()); };
    const auto h = readJson(text(*head));
    if (!h || h->at("alg").text != "RS256" || h->at("kid").text.empty()) return TokenCheck::Bad;

    bool isSigned = false;
    for (const Json& k : keys.at("keys").items) {
        if (k.at("kid").text != h->at("kid").text || k.at("kty").text != "RSA") continue;
        if ((k.at("use").kind != Json::Kind::Null && k.at("use").text != "sig") || (k.at("alg").kind != Json::Kind::Null && k.at("alg").text != "RS256")) continue;
        const auto n = fromBase64Url(k.at("n").text), e = fromBase64Url(k.at("e").text);
        isSigned = isSigned || (n && e && rsaSha256(*n, *e, token.substr(0, two), *signature));
    }
    if (!isSigned) return TokenCheck::Bad;

    const auto c = readJson(text(*body));
    if (!c) return TokenCheck::Bad;
    const Json& to = c->at("aud");
    const bool forUs = to.kind == Json::Kind::List ? std::any_of(to.items.begin(), to.items.end(), [&](const Json& a) { return a.text == client; }) && (to.items.size() == 1 || c->at("azp").text == client)
                                                   : to.text == client;
    if (client.empty() || !forUs || c->at("iss").text != kIssuer || nonce.empty() || c->at("nonce").text != nonce || c->at("sub").text.empty()) return TokenCheck::Bad;
    const Json &from = c->at("iat"), &until = c->at("exp");
    if (from.kind != Json::Kind::Number || until.kind != Json::Kind::Number) return TokenCheck::Bad;
    const double at = static_cast<double>(now);
    if (until.number <= at - kClockSlack || from.number > at + kClockSlack) return TokenCheck::Clock;
    user = c->at("sub").text;
    email = cleanText(c->at("email").text, 200);
    return TokenCheck::Good;
}

LoginLock::LoginLock(const std::filesystem::path& folder, const std::atomic<bool>& stop, std::chrono::milliseconds limit) {
    std::error_code ec;
    std::filesystem::create_directories(folder, ec);
    const auto file = folder / "chatgpt.lock";
    const auto end = std::chrono::steady_clock::now() + limit;
#if !defined(_WIN32)
    file_ = open(file.c_str(), O_CREAT | O_RDWR | O_NOFOLLOW | O_CLOEXEC, 0600);
    if (file_ < 0) return;
#endif
    while (!stop) {
#if defined(_WIN32)
        const HANDLE h = CreateFileW(file.c_str(), GENERIC_WRITE, 0, nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);   // shared with nobody
        held_ = h != INVALID_HANDLE_VALUE;
        file_ = reinterpret_cast<intptr_t>(h);
#else
        held_ = flock(static_cast<int>(file_), LOCK_EX | LOCK_NB) == 0;
#endif
        if (held_ || std::chrono::steady_clock::now() >= end) return;
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
}

LoginLock::~LoginLock() {
#if defined(_WIN32)
    if (held_) CloseHandle(reinterpret_cast<HANDLE>(file_));
#else
    if (file_ >= 0) ::close(static_cast<int>(file_));
#endif
}

} // namespace cppdesk::ai::detail
