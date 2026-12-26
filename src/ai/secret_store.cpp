#include "secret_store.hpp"

#include "../core/crypto_compat.hpp"

#if defined(_WIN32)
#include <dpapi.h>
#include <shlobj.h>
#elif defined(__linux__)
#include "../core/crypto_identity.hpp"
#include <gio/gio.h>
#include <openssl/bn.h>
#include <openssl/evp.h>
#endif

#include <algorithm>
#include <array>
#include <cstdlib>
#include <cstring>
#include <map>
#include <memory>
#include <mutex>
#include <new>
#include <vector>

namespace cppdesk::ai {

namespace {

// Whole pages for each secret: pinning and leaving out of crash reports work by the page, so two secrets must not share one.
size_t pagesFor(size_t bytes) { return (bytes + 4095) / 4096 * 4096; }

#if defined(_WIN32)
// Windows 10 1703 and later; looked up by name so that older ones still start
void leaveOutOfCrashReports(void* p, size_t bytes, bool out) {
    HMODULE kernel = GetModuleHandleW(L"kernel32.dll");
    if (out) {
        using Add = HRESULT(WINAPI*)(const void*, DWORD);
        if (auto add = reinterpret_cast<Add>(reinterpret_cast<void*>(GetProcAddress(kernel, "WerRegisterExcludedMemoryBlock")))) add(p, static_cast<DWORD>(bytes));
    } else {
        using Remove = HRESULT(WINAPI*)(const void*);
        if (auto remove = reinterpret_cast<Remove>(reinterpret_cast<void*>(GetProcAddress(kernel, "WerUnregisterExcludedMemoryBlock")))) remove(p);
    }
}
#endif

} // namespace

Secret::Secret(std::string_view text) {
    if (text.empty()) return;
    const size_t bytes = pagesFor(text.size());
#if defined(_WIN32)
    void* p = VirtualAlloc(nullptr, bytes, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    if (!p) throw std::bad_alloc();
    leaveOutOfCrashReports(p, bytes, true);
#else
    void* p = mmap(nullptr, bytes, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
    if (p == MAP_FAILED) throw std::bad_alloc();
#if defined(MADV_DONTDUMP)
    madvise(p, bytes, MADV_DONTDUMP);
#endif
#endif
    crypto_pin_memory(p, bytes);
    data_ = static_cast<char*>(p);
    size_ = text.size();
    std::memcpy(data_, text.data(), size_);
}

void Secret::wipe() noexcept {
    if (!data_) return;
    const size_t bytes = pagesFor(size_);
    crypto_secure_zero(data_, bytes);
    crypto_unpin_memory(data_, bytes);
#if defined(_WIN32)
    leaveOutOfCrashReports(data_, bytes, false);
    VirtualFree(data_, 0, MEM_RELEASE);
#else
    munmap(data_, bytes);
#endif
    data_ = nullptr;
    size_ = 0;
}

namespace {

// Secrets without a safe place, until CppDesk closes
std::mutex g_memoryMutex;
std::map<std::pair<std::filesystem::path, std::string>, Secret> g_memory;

#if defined(_WIN32)

constexpr DWORD kMaxFileBytes = 1024 * 1024;

std::filesystem::path fileOf(const std::filesystem::path& folder, const std::string& name) { return folder / (name + ".sealed"); }

DATA_BLOB blobOf(std::string_view s) {
    return { static_cast<DWORD>(s.size()), reinterpret_cast<BYTE*>(const_cast<char*>(s.data())) };
}

// The name is part of the seal: a file moved to another maker's name does not open, so no key goes to the wrong maker.
std::string sealName(const std::string& name) { return "CppDesk AI " + name; }

bool writeWhole(const std::filesystem::path& file, const BYTE* data, DWORD size) {
    HANDLE h = CreateFileW(file.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    DWORD written = 0;
    const bool ok = WriteFile(h, data, size, &written, nullptr) && written == size && FlushFileBuffers(h);
    CloseHandle(h);
    return ok;
}

bool sealToFile(const std::filesystem::path& folder, const std::string& name, const Secret& value) {
    if (folder.empty()) return false;
    std::error_code ec;
    std::filesystem::create_directories(folder, ec);
    const std::string seal = sealName(name);
    DATA_BLOB in = blobOf(value.view()), extra = blobOf(seal), sealed{};
    if (!CryptProtectData(&in, nullptr, &extra, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &sealed)) return false;
    // Written beside it and then moved over it, so the old one stays whole if this one is cut off
    const std::filesystem::path file = fileOf(folder, name), next = file.wstring() + L"." + std::to_wstring(GetCurrentProcessId()) + L".tmp";
    bool ok = writeWhole(next, sealed.pbData, sealed.cbData);
    LocalFree(sealed.pbData);
    if (ok) {
        ok = false;
        for (int i = 0; i < 5 && !ok; ++i) {   // a virus scanner may hold the old file for a moment
            if (i) Sleep(40);
            ok = MoveFileExW(next.c_str(), file.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH);
        }
    }
    if (!ok) DeleteFileW(next.c_str());
    return ok;
}

std::optional<Secret> openFile(const std::filesystem::path& folder, const std::string& name, bool& unknown) {
    HANDLE h = CreateFileW(fileOf(folder, name).c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                           OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        unknown = GetLastError() != ERROR_FILE_NOT_FOUND && GetLastError() != ERROR_PATH_NOT_FOUND;
        return std::nullopt;
    }
    LARGE_INTEGER size{};
    std::vector<char> bytes;
    DWORD got = 0;
    if (GetFileSizeEx(h, &size) && size.QuadPart > 0 && size.QuadPart <= kMaxFileBytes) {
        bytes.resize(static_cast<size_t>(size.QuadPart));
        if (!ReadFile(h, bytes.data(), static_cast<DWORD>(bytes.size()), &got, nullptr)) {
            unknown = true;
            got = 0;
        }
    }
    CloseHandle(h);
    if (got == 0 || got != bytes.size()) return std::nullopt;
    const std::string seal = sealName(name);
    DATA_BLOB in = blobOf({ bytes.data(), bytes.size() }), extra = blobOf(seal), plain{};
    if (!CryptUnprotectData(&in, nullptr, &extra, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &plain)) return std::nullopt;
    Secret out{ std::string_view(reinterpret_cast<const char*>(plain.pbData), plain.cbData) };
    crypto_secure_zero(plain.pbData, plain.cbData);
    LocalFree(plain.pbData);
    return out;
}

bool removeFiles(const std::filesystem::path& folder, const std::string& name) {
    std::error_code ec;
    std::vector<std::filesystem::path> ours;   // with what a crash in the middle of writing left behind
    for (std::filesystem::directory_iterator it(folder, ec), end; !ec && it != end; it.increment(ec))
        if (it->path().filename().wstring().rfind(fileOf({}, name).wstring(), 0) == 0) ours.push_back(it->path());
    bool gone = !ec || ec == std::errc::no_such_file_or_directory;   // no folder, no files; anything else is not known
    for (const auto& f : ours) {
        std::filesystem::remove(f, ec);
        gone = gone && !ec;
    }
    return gone;
}

#elif defined(__linux__)

struct Unref { void operator()(GVariant* v) const { g_variant_unref(v); } };
using Var = std::unique_ptr<GVariant, Unref>;

constexpr const char* kNoPrompt = "/";

// The desktop's keyring (GNOME Keyring, KWallet, KeePassXC) through org.freedesktop.secrets, for one operation.
// The secret is encrypted on its way over the bus when the keyring offers that. When it does not, GLib's copies of the
// messages hold it as text and cannot be wiped.
class Keyring {
public:
    explicit Keyring(GCancellable* cancel) : ctx_(g_main_context_new()), cancel_(cancel) { g_main_context_push_thread_default(ctx_); }
    ~Keyring() {
        if (bus_) {
            g_dbus_connection_close_sync(bus_, nullptr, nullptr);
            g_object_unref(bus_);
        }
        g_main_context_pop_thread_default(ctx_);
        g_main_context_unref(ctx_);
        crypto_secure_zero(key_.data(), key_.size());
    }
    Keyring(const Keyring&) = delete;
    Keyring& operator=(const Keyring&) = delete;

    bool open() {
        gchar* address = g_dbus_address_get_for_bus_sync(G_BUS_TYPE_SESSION, cancel_, nullptr);
        if (!address) return false;
        bus_ = g_dbus_connection_new_for_address_sync(address, static_cast<GDBusConnectionFlags>(
            G_DBUS_CONNECTION_FLAGS_AUTHENTICATION_CLIENT | G_DBUS_CONNECTION_FLAGS_MESSAGE_BUS_CONNECTION), nullptr, cancel_, nullptr);
        g_free(address);
        return bus_ && (openEncrypted() || openPlain());
    }

    bool save(const std::string& name, const Secret& value) {
        Var alias = call(kService, "org.freedesktop.Secret.Service", "ReadAlias", g_variant_new("(s)", "default"), "(o)");
        if (!alias) return false;
        const char* collection = nullptr;
        g_variant_get(alias.get(), "(&o)", &collection);
        if (std::strcmp(collection, "/") == 0 || !unlock(collection)) return false;

        std::string iv, bytes;
        if (!encrypt(value.view(), iv, bytes)) return false;
        GVariantBuilder props;
        g_variant_builder_init(&props, G_VARIANT_TYPE("a{sv}"));
        g_variant_builder_add(&props, "{sv}", "org.freedesktop.Secret.Item.Label", g_variant_new_string(("CppDesk " + name).c_str()));
        g_variant_builder_add(&props, "{sv}", "org.freedesktop.Secret.Item.Attributes", attributes(name));
        Var made = call(collection, "org.freedesktop.Secret.Collection", "CreateItem",
                        g_variant_new("(@a{sv}(o@ay@ays)b)", g_variant_builder_end(&props), session_.c_str(), byteArray(iv), byteArray(bytes), "text/plain", TRUE),
                        "(oo)");
        crypto_secure_zero(bytes.data(), bytes.size());
        if (!made) return false;
        const char *item = nullptr, *prompt = nullptr;
        g_variant_get(made.get(), "(&o&o)", &item, &prompt);
        return std::strcmp(prompt, kNoPrompt) == 0 ? std::strcmp(item, "/") != 0 : ask(prompt);
    }

    std::optional<Secret> load(const std::string& name, bool& unknown) {
        std::vector<std::string> items;
        unknown = !find(name, items);
        if (unknown || items.empty()) return std::nullopt;
        Var reply = call(items.front().c_str(), "org.freedesktop.Secret.Item", "GetSecret", g_variant_new("(o)", session_.c_str()), "((oayays))");
        unknown = !reply;
        if (!reply) return std::nullopt;
        GVariant *iv = nullptr, *bytes = nullptr;
        g_variant_get(reply.get(), "((&o@ay@ay&s))", nullptr, &iv, &bytes, nullptr);
        const Var ivOwner(iv), bytesOwner(bytes);
        return decrypt(viewOf(iv), viewOf(bytes));
    }

    bool remove(const std::string& name) {
        std::vector<std::string> items;
        return find(name, items) && removeItems(items);
    }

    // Without asking the person for anything (again)
    bool removeOpen(const std::string& name) {
        std::vector<std::string> items;
        return find(name, items, false) && removeItems(items);
    }

private:
    bool removeItems(const std::vector<std::string>& items) {
        for (const std::string& item : items) {
            Var reply = call(item.c_str(), "org.freedesktop.Secret.Item", "Delete", nullptr, "(o)");
            if (!reply) return false;
            const char* prompt = nullptr;
            g_variant_get(reply.get(), "(&o)", &prompt);
            if (std::strcmp(prompt, kNoPrompt) != 0 && !ask(prompt)) return false;
        }
        return true;
    }

    static constexpr const char* kName = "org.freedesktop.secrets";
    static constexpr const char* kService = "/org/freedesktop/secrets";
    static constexpr int kPrimeBytes = 128;

    static GVariant* byteArray(std::string_view s) { return g_variant_new_fixed_array(G_VARIANT_TYPE_BYTE, s.data(), s.size(), 1); }
    static std::string_view viewOf(GVariant* v) {
        gsize n = 0;
        const void* p = g_variant_get_fixed_array(v, &n, 1);
        return { static_cast<const char*>(p), n };
    }
    static GVariant* attributes(const std::string& name) {
        GVariantBuilder b;
        g_variant_builder_init(&b, G_VARIANT_TYPE("a{ss}"));
        g_variant_builder_add(&b, "{ss}", "application", "com.oocsng.cppdesk");
        g_variant_builder_add(&b, "{ss}", "name", name.c_str());
        return g_variant_builder_end(&b);
    }

    Var call(const char* path, const char* iface, const char* method, GVariant* args, const char* replyType) {
        return Var(g_dbus_connection_call_sync(bus_, kName, path, iface, method, args, G_VARIANT_TYPE(replyType), G_DBUS_CALL_FLAGS_NONE, 10000, cancel_, nullptr));
    }

    bool openPlain() {
        Var reply = call(kService, "org.freedesktop.Secret.Service", "OpenSession", g_variant_new("(sv)", "plain", g_variant_new_string("")), "(vo)");
        if (!reply) return false;
        const char* session = nullptr;
        g_variant_get(reply.get(), "(v&o)", nullptr, &session);
        session_ = session;
        return true;
    }

    // dh-ietf1024-sha256-aes128-cbc-pkcs7 of the Secret Service specification
    bool openEncrypted() {
        struct Numbers {
            BN_CTX* ctx = BN_CTX_new();
            BIGNUM *p = BN_get_rfc2409_prime_1024(nullptr), *g = BN_new(), *mine = BN_new(), *pub = BN_new(), *peer = BN_new(), *shared = BN_new(), *last = BN_new();
            ~Numbers() {
                for (BIGNUM* n : { p, g, mine, pub, peer, shared, last }) BN_clear_free(n);
                BN_CTX_free(ctx);
            }
        } n;
        std::string pub(kPrimeBytes, '\0');
        if (!n.ctx || !n.p || !n.g || !n.mine || !n.pub || !n.peer || !n.shared || !n.last) return false;
        BN_set_flags(n.mine, BN_FLG_CONSTTIME);
        if (!BN_set_word(n.g, 2) || !BN_priv_rand_range(n.mine, n.p) || !BN_mod_exp(n.pub, n.g, n.mine, n.p, n.ctx) ||
            BN_bn2binpad(n.pub, reinterpret_cast<uint8_t*>(pub.data()), kPrimeBytes) != kPrimeBytes) return false;

        Var reply = call(kService, "org.freedesktop.Secret.Service", "OpenSession", g_variant_new("(sv)", "dh-ietf1024-sha256-aes128-cbc-pkcs7", byteArray(pub)), "(vo)");
        if (!reply) return false;   // not offered
        GVariant* output = nullptr;
        const char* session = nullptr;
        g_variant_get(reply.get(), "(v&o)", &output, &session);
        const Var outputOwner(output);
        if (!g_variant_is_of_type(output, G_VARIANT_TYPE("ay"))) return false;
        const std::string_view theirs = viewOf(output);
        if (theirs.empty() || theirs.size() > static_cast<size_t>(kPrimeBytes)) return false;
        // 0, 1 and p-1 would make the shared number known to everybody
        if (!BN_bin2bn(reinterpret_cast<const uint8_t*>(theirs.data()), static_cast<int>(theirs.size()), n.peer) || !BN_sub(n.last, n.p, BN_value_one()) ||
            BN_cmp(n.peer, BN_value_one()) <= 0 || BN_cmp(n.peer, n.last) >= 0 || !BN_mod_exp(n.shared, n.peer, n.mine, n.p, n.ctx)) return false;
        std::array<uint8_t, kPrimeBytes> shared{};
        const bool ok = BN_bn2binpad(n.shared, shared.data(), kPrimeBytes) == kPrimeBytes;
        auto key = CryptoUtils::hkdfSha256(shared.data(), shared.size(), nullptr, 0, "");
        std::copy_n(key.begin(), key_.size(), key_.begin());
        crypto_secure_zero(shared.data(), shared.size());
        crypto_secure_zero(key.data(), key.size());
        encrypted_ = ok;
        session_ = session;
        return ok;
    }

    // The result has room for one more block and is cut to size; empty when it failed
    bool aes(std::string_view in, std::string_view iv, bool encrypting, std::vector<uint8_t>& out) const {
        out.assign(in.size() + 16, 0);
        int a = 0, b = 0;
        EVP_CIPHER_CTX* c = EVP_CIPHER_CTX_new();
        const bool ok = c && EVP_CipherInit_ex(c, EVP_aes_128_cbc(), nullptr, key_.data(), reinterpret_cast<const uint8_t*>(iv.data()), encrypting) == 1 &&
                        EVP_CipherUpdate(c, out.data(), &a, reinterpret_cast<const uint8_t*>(in.data()), static_cast<int>(in.size())) == 1 &&
                        EVP_CipherFinal_ex(c, out.data() + a, &b) == 1;
        EVP_CIPHER_CTX_free(c);
        if (!ok) crypto_secure_zero(out.data(), out.size());
        out.resize(ok ? static_cast<size_t>(a + b) : 0);
        return ok;
    }
    bool encrypt(std::string_view value, std::string& iv, std::string& bytes) const {
        if (!encrypted_) {
            bytes.assign(value);
            return true;
        }
        iv.assign(16, '\0');
        std::vector<uint8_t> out;
        if (!CryptoUtils::randomBytes(iv.data(), iv.size()) || !aes(value, iv, true, out)) return false;
        bytes.assign(out.begin(), out.end());
        return true;
    }
    std::optional<Secret> decrypt(std::string_view iv, std::string_view bytes) const {
        if (!encrypted_) return Secret{ bytes };
        std::vector<uint8_t> out;
        if (iv.size() != 16 || bytes.empty() || !aes(bytes, iv, false, out)) return std::nullopt;
        std::optional<Secret> value{ Secret{ std::string_view(reinterpret_cast<const char*>(out.data()), out.size()) } };
        crypto_secure_zero(out.data(), out.size());
        return value;
    }

    // False: could not look, or they are locked and the person said no or is not to be asked
    bool find(const std::string& name, std::vector<std::string>& items, bool mayAsk = true) {
        Var reply = call(kService, "org.freedesktop.Secret.Service", "SearchItems", g_variant_new("(@a{ss})", attributes(name)), "(aoao)");
        if (!reply) return false;
        for (const gsize list : { gsize(0), gsize(1) }) {   // the open ones, then the locked ones
            Var paths(g_variant_get_child_value(reply.get(), list));
            for (gsize i = 0; i < g_variant_n_children(paths.get()); ++i) {
                const char* path = nullptr;
                g_variant_get_child(paths.get(), i, "&o", &path);
                if (list == 1 && (!mayAsk || !unlock(path))) return false;
                items.push_back(path);
            }
        }
        return true;
    }

    bool unlock(const char* path) {
        const char* one[] = { path };
        Var reply = call(kService, "org.freedesktop.Secret.Service", "Unlock", g_variant_new("(@ao)", g_variant_new_objv(one, 1)), "(aoo)");
        if (!reply) return false;
        const char* prompt = nullptr;
        g_variant_get_child(reply.get(), 1, "&o", &prompt);
        if (std::strcmp(prompt, kNoPrompt) != 0) return ask(prompt);
        Var opened(g_variant_get_child_value(reply.get(), 0));
        return g_variant_n_children(opened.get()) == 1;
    }

    // The keyring's own window, for its password; true when the person agreed
    bool ask(const std::string& path) {
        struct Answer { bool done = false, dismissed = true, late = false; } answer;
        const guint sub = g_dbus_connection_signal_subscribe(bus_, kName, "org.freedesktop.Secret.Prompt", "Completed", path.c_str(), nullptr, G_DBUS_SIGNAL_FLAGS_NONE,
            [](GDBusConnection*, const gchar*, const gchar*, const gchar*, const gchar*, GVariant* args, gpointer data) {
                if (!g_variant_is_of_type(args, G_VARIANT_TYPE("(bv)"))) return;
                gboolean dismissed = TRUE;
                g_variant_get(args, "(bv)", &dismissed, nullptr);
                *static_cast<Answer*>(data) = { true, dismissed != FALSE, false };
            }, &answer, nullptr);
        GSource* timer = g_timeout_source_new_seconds(120);
        g_source_set_callback(timer, [](gpointer data) -> gboolean { static_cast<Answer*>(data)->late = true; return G_SOURCE_REMOVE; }, &answer, nullptr);
        g_source_attach(timer, ctx_);
        GSource* cancelled = g_cancellable_source_new(cancel_);
        g_source_set_callback(cancelled, G_SOURCE_FUNC(+[](GCancellable*, gpointer data) -> gboolean { static_cast<Answer*>(data)->late = true; return G_SOURCE_REMOVE; }), &answer, nullptr);
        g_source_attach(cancelled, ctx_);
        const Var shown = call(path.c_str(), "org.freedesktop.Secret.Prompt", "Prompt", g_variant_new("(s)", ""), "()");
        while (shown && !answer.done && !answer.late) g_main_context_iteration(ctx_, TRUE);
        for (GSource* s : { timer, cancelled }) {
            g_source_destroy(s);
            g_source_unref(s);
        }
        g_dbus_connection_signal_unsubscribe(bus_, sub);
        if (shown && !answer.done) {   // without waiting for a reply: CppDesk may be closing
            g_dbus_connection_call(bus_, kName, path.c_str(), "org.freedesktop.Secret.Prompt", "Dismiss", nullptr, nullptr, G_DBUS_CALL_FLAGS_NONE, -1, nullptr, nullptr, nullptr);
            g_dbus_connection_flush_sync(bus_, nullptr, nullptr);
        }
        return answer.done && !answer.dismissed;
    }

    GMainContext* ctx_;
    GCancellable* cancel_;
    GDBusConnection* bus_ = nullptr;
    std::string session_;
    std::array<uint8_t, 16> key_{};
    bool encrypted_ = false;
};

#endif

} // namespace

std::filesystem::path aiFolder() {
#if defined(_WIN32)
    wchar_t local[MAX_PATH] = {};
    if (FAILED(SHGetFolderPathW(nullptr, CSIDL_LOCAL_APPDATA, nullptr, 0, local))) return {};
    return std::filesystem::path(local) / L"CppDesk" / L"ai";
#else
    const char* home = std::getenv("HOME");
    return home && *home ? std::filesystem::path(home) / ".cppdesk" / "ai" : std::filesystem::path();
#endif
}

SecretStore::SecretStore(std::filesystem::path folder) : folder_(std::move(folder)), system_(folder_.empty()) {
#if defined(_WIN32)
    if (system_) folder_ = aiFolder();
#elif defined(__linux__)
    cancel_ = { g_cancellable_new(), g_object_unref };
#endif
}

Kept SecretStore::save(const std::string& name, const Secret& value) {
    Kept kept = Kept::UntilClose;
    // What cannot take the old one's place must not leave it to come back after a restart
#if defined(_WIN32)
    if (sealToFile(folder_, name, value)) kept = Kept::Sealed;
    else if (!removeFiles(folder_, name)) kept = Kept::OldKeyLeft;
#elif defined(__linux__)
    if (system_) {
        Keyring ring(G_CANCELLABLE(cancel_.get()));
        if (ring.open()) kept = ring.save(name, value) ? Kept::Keyring : ring.removeOpen(name) ? Kept::UntilClose : Kept::OldKeyLeft;
    }
#endif
    std::lock_guard<std::mutex> lk(g_memoryMutex);
    if (kept == Kept::UntilClose || kept == Kept::OldKeyLeft) g_memory.insert_or_assign({ folder_, name }, Secret{ value.view() });
    else g_memory.erase({ folder_, name });
    return kept;
}

std::optional<Secret> SecretStore::load(const std::string& name, bool* unknown) {
    bool unused = false;
    [[maybe_unused]] bool& unsure = unknown ? *unknown : unused;
    unsure = false;
    {   // first: it is newer than a file or an entry that could not be replaced
        std::lock_guard<std::mutex> lk(g_memoryMutex);
        if (const auto it = g_memory.find({ folder_, name }); it != g_memory.end()) return Secret{ it->second.view() };
    }
#if defined(_WIN32)
    return openFile(folder_, name, unsure);
#elif defined(__linux__)
    if (system_) {
        Keyring ring(G_CANCELLABLE(cancel_.get()));
        if (ring.open()) return ring.load(name, unsure);
        unsure = true;
    }
    return std::nullopt;
#else
    return std::nullopt;
#endif
}

void SecretStore::forget(const std::string& name) {
    std::lock_guard<std::mutex> lk(g_memoryMutex);
    g_memory.erase({ folder_, name });
}

bool SecretStore::remove(const std::string& name, [[maybe_unused]] bool* unknown) {
    forget(name);
#if defined(_WIN32)
    return removeFiles(folder_, name);
#elif defined(__linux__)
    if (!system_) return true;
    Keyring ring(G_CANCELLABLE(cancel_.get()));
    if (ring.open()) return ring.remove(name);
    if (unknown) *unknown = true;
    return false;
#else
    return true;
#endif
}

void SecretStore::cancel() {
#if defined(__linux__)
    g_cancellable_cancel(G_CANCELLABLE(cancel_.get()));
#endif
}

} // namespace cppdesk::ai
