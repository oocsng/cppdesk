// Ask AI: where keys are kept, and the way to the makers. No test here reaches a maker or the user's own keyring.
#include "../src/ai/https_client.hpp"
#include "../src/ai/secret_store.hpp"

#include <type_traits>
#if defined(_WIN32)
#include <psapi.h>
#include <winhttp.h>
#endif
#if defined(__linux__)
#include "../src/core/crypto_compat.hpp"
#include <openssl/bn.h>
#include <openssl/evp.h>
#endif

namespace {

namespace ai = cppdesk::ai;

const std::string kAiKey = "sk-ant-api03-TEST-9fK2mQ7xLw4Zt8Rb1Vn6";
const std::string kAiOtherKey = "sk-proj-TEST-Hd3Js5Gy0Pc7Ue2Xa9Ti";

bool aiWait(const std::function<bool()>& ready, int ms = 8000) {
    const auto end = std::chrono::steady_clock::now() + std::chrono::milliseconds(ms);
    while (!ready()) {
        if (std::chrono::steady_clock::now() > end) return false;
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    return true;
}

struct AiFolder {
    std::filesystem::path path = std::filesystem::temp_directory_path() / ("cppdesk_ai_" + CryptoUtils::sha256Hex(std::to_string(
        std::chrono::steady_clock::now().time_since_epoch().count())).substr(0, 12));
    ~AiFolder() { std::error_code ec; std::filesystem::remove_all(path, ec); }
    std::vector<std::filesystem::path> files() const {
        std::vector<std::filesystem::path> out;
        std::error_code ec;
        for (const auto& e : std::filesystem::recursive_directory_iterator(path, ec)) if (e.is_regular_file()) out.push_back(e.path());
        return out;
    }
};

[[maybe_unused]] std::string aiFileText(const std::filesystem::path& p) {
    std::ifstream in(p, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(in), {});
}

std::string aiBase64(const std::string& s) {
    const char* abc = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    for (size_t i = 0; i + 2 < s.size(); i += 3) {   // whole groups only: the last ones depend on what follows
        const uint32_t v = (uint32_t(uint8_t(s[i])) << 16) | (uint32_t(uint8_t(s[i + 1])) << 8) | uint8_t(s[i + 2]);
        for (int k = 18; k >= 0; k -= 6) out += abc[(v >> k) & 63];
    }
    return out;
}

// The key as text, UTF-16, hex or base64 (at each of its three positions)
bool aiHoldsKey(const std::string& bytes, const std::string& key) {
    std::string wide;
    for (char c : key) { wide += c; wide += '\0'; }
    std::vector<std::string> forms{ key, wide, CryptoUtils::toHex(reinterpret_cast<const uint8_t*>(key.data()), key.size()) };
    for (size_t skip = 0; skip < 3; ++skip) forms.push_back(aiBase64(key.substr(skip)));
    return std::any_of(forms.begin(), forms.end(), [&](const std::string& f) { return bytes.find(f) != std::string::npos; });
}

bool aiLoads(const std::filesystem::path& folder, const char* name, const std::string& want) {
    const auto got = ai::SecretStore(folder).load(name);   // another instance each time
    return want.empty() ? !got : got && got->view() == want;
}

template <class T> concept AiPrintable = requires(std::ostream& o, const T& t) { o << t; };

void testAiSecret() {
    static_assert(!std::is_copy_constructible_v<ai::Secret> && !std::is_copy_assignable_v<ai::Secret>);
    static_assert(!std::is_convertible_v<ai::Secret, std::string> && !std::is_constructible_v<std::string, const ai::Secret&>);
    static_assert(!std::is_convertible_v<ai::Secret, std::string_view> && !std::is_convertible_v<std::string, ai::Secret>);
    static_assert(!AiPrintable<ai::Secret>);
    ai::Secret a{ kAiKey };
    TEST_ASSERT(a.view() == kAiKey && !a.empty());
#if defined(_WIN32)
    PSAPI_WORKING_SET_EX_INFORMATION page{};
    page.VirtualAddress = const_cast<char*>(a.view().data());
    TEST_ASSERT(QueryWorkingSetEx(GetCurrentProcess(), &page, sizeof(page)) && page.VirtualAttributes.Valid && page.VirtualAttributes.Locked);
#endif
    ai::Secret b = std::move(a);
    TEST_ASSERT(b.view() == kAiKey && a.empty() && a.view().empty());
    ai::Secret c{ kAiOtherKey };
    c = std::move(b);
    TEST_ASSERT(c.view() == kAiKey && b.empty());
    c.wipe();
    TEST_ASSERT(c.empty() && ai::Secret{}.empty() && ai::Secret{ "" }.empty());
    const std::string login(20000, 'x');   // more than a page
    TEST_ASSERT(ai::Secret{ login }.view() == login);
}

void testAiStore() {
    AiFolder dir;
    TEST_ASSERT(aiLoads(dir.path, "claude-key", ""));
#if defined(_WIN32)
    ai::SecretStore store(dir.path);
    TEST_ASSERT(store.save("claude-key", ai::Secret{ kAiKey }) == ai::Kept::Sealed);
    TEST_ASSERT(store.save("openai-key", ai::Secret{ kAiOtherKey }) == ai::Kept::Sealed);
    TEST_ASSERT(dir.files().size() == 2);
    for (const auto& f : dir.files()) {
        const std::string bytes = aiFileText(f);
        TEST_ASSERT(!bytes.empty() && !aiHoldsKey(bytes, kAiKey) && !aiHoldsKey(bytes, kAiOtherKey));
    }
    TEST_ASSERT(aiLoads(dir.path, "claude-key", kAiKey) && aiLoads(dir.path, "openai-key", kAiOtherKey));
    TEST_ASSERT(store.save("claude-key", ai::Secret{ kAiKey + "2" }) == ai::Kept::Sealed);   // a new key takes the place of the old one
    TEST_ASSERT(aiLoads(dir.path, "claude-key", kAiKey + "2") && dir.files().size() == 2);

    // One maker's file under the other's name would send a key to the wrong maker
    std::filesystem::path claude, openai;
    for (const auto& f : dir.files()) (f.filename().string().rfind("claude-key", 0) == 0 ? claude : openai) = f;
    std::filesystem::copy_file(openai, claude, std::filesystem::copy_options::overwrite_existing);
    TEST_ASSERT(aiLoads(dir.path, "claude-key", ""));

    std::string damaged = aiFileText(openai);
    damaged[damaged.size() / 2] ^= 1;
    for (const std::string& bytes : { damaged, damaged.substr(0, 20), std::string(), kAiKey, std::string(3000000, 'z') }) {
        std::ofstream(openai, std::ios::binary | std::ios::trunc) << bytes;
        TEST_ASSERT(aiLoads(dir.path, "openai-key", ""));
        TEST_ASSERT(aiFileText(openai) == bytes);   // left for a version or an account that can read it
    }
    TEST_ASSERT(store.save("openai-key", ai::Secret{ kAiOtherKey }) == ai::Kept::Sealed && aiLoads(dir.path, "openai-key", kAiOtherKey));

    std::ofstream(openai.string() + ".77.tmp") << "left behind by a crash";
    TEST_ASSERT(store.remove("openai-key") && aiLoads(dir.path, "openai-key", ""));
    TEST_ASSERT(dir.files() == std::vector<std::filesystem::path>{ claude });   // and the other one stays
    TEST_ASSERT(store.remove("claude-key") && dir.files().empty() && store.remove("claude-key"));

    // No place for the file: kept in memory, for every store in the program
    const auto blocked = dir.path / "file" / "ai";
    std::ofstream(dir.path / "file") << "x";
    TEST_ASSERT(ai::SecretStore(blocked).save("claude-key", ai::Secret{ kAiKey }) == ai::Kept::UntilClose);
    TEST_ASSERT(aiLoads(blocked, "claude-key", kAiKey) && aiLoads(dir.path, "claude-key", "") && dir.files().size() == 1);
    TEST_ASSERT(ai::SecretStore(blocked).remove("claude-key") && aiLoads(blocked, "claude-key", ""));
    TEST_ASSERT(!ai::SecretStore(dir.path / "file").remove("claude-key"));   // a place that cannot be looked through

    // The new key cannot be sealed: the old one must not come back after a restart, or the person hears of it
    const std::filesystem::path sealed = dir.path / "claude-key.sealed", next = sealed.string() + "." + std::to_string(GetCurrentProcessId()) + ".tmp";
    for (const bool stuck : { false, true }) {
        TEST_ASSERT(store.save("claude-key", ai::Secret{ kAiKey }) == ai::Kept::Sealed && std::filesystem::exists(sealed));
        std::filesystem::create_directory(next);
        if (stuck) SetFileAttributesW(sealed.c_str(), FILE_ATTRIBUTE_READONLY);
        TEST_ASSERT(store.save("claude-key", ai::Secret{ kAiOtherKey }) == (stuck ? ai::Kept::OldKeyLeft : ai::Kept::UntilClose));
        TEST_ASSERT(aiLoads(dir.path, "claude-key", kAiOtherKey) && std::filesystem::exists(sealed) == stuck);
        SetFileAttributesW(sealed.c_str(), FILE_ATTRIBUTE_NORMAL);
        std::filesystem::remove(next);
        TEST_ASSERT(store.remove("claude-key") && aiLoads(dir.path, "claude-key", ""));
    }
#else
    ai::SecretStore store(dir.path);
    TEST_ASSERT(store.save("claude-key", ai::Secret{ kAiKey }) == ai::Kept::UntilClose);
    TEST_ASSERT(aiLoads(dir.path, "claude-key", kAiKey) && aiLoads(dir.path, "openai-key", "") && aiLoads(dir.path / "other", "claude-key", ""));
    TEST_ASSERT(store.save("claude-key", ai::Secret{ kAiOtherKey }) == ai::Kept::UntilClose && aiLoads(dir.path, "claude-key", kAiOtherKey));
    TEST_ASSERT(dir.files().empty());
    TEST_ASSERT(store.remove("claude-key") && aiLoads(dir.path, "claude-key", ""));
#endif
}

#if defined(__linux__)
// A stand-in for the desktop's keyring (org.freedesktop.secrets) on a private bus
struct FakeKeyring {
    bool offersEncryption = true, locked = false, refuses = false, full = false;
    std::atomic<bool> silent{ false }, asked{ false };   // its window is never answered; it is open
    std::mutex mu;
    std::string seen;                           // every argument that came over the bus
    std::map<std::string, std::string> items;   // name -> secret, as the keyring understood it
    std::string aesKey;
    std::atomic<bool> quit{ false }, up{ false };
    std::string address;
    std::thread thread;

    explicit FakeKeyring(std::string busAddress) : address(std::move(busAddress)) {}
    void start() {
        thread = std::thread([this] { run(); });
        aiWait([this] { return up.load(); });
    }
    ~FakeKeyring() {
        quit = true;
        if (thread.joinable()) thread.join();
    }

    static GVariant* bytes(const std::string& s) { return g_variant_new_fixed_array(G_VARIANT_TYPE_BYTE, s.data(), s.size(), 1); }
    static std::string text(GVariant* v) {
        gsize n = 0;
        const void* p = g_variant_get_fixed_array(v, &n, 1);
        return std::string(static_cast<const char*>(p), n);
    }
    std::string aes(const std::string& in, const std::string& iv, int encrypt) const {
        std::string out(in.size() + 32, '\0');
        int a = 0, b = 0;
        EVP_CIPHER_CTX* c = EVP_CIPHER_CTX_new();
        EVP_CipherInit_ex(c, EVP_aes_128_cbc(), nullptr, reinterpret_cast<const uint8_t*>(aesKey.data()), reinterpret_cast<const uint8_t*>(iv.data()), encrypt);
        EVP_CipherUpdate(c, reinterpret_cast<uint8_t*>(out.data()), &a, reinterpret_cast<const uint8_t*>(in.data()), static_cast<int>(in.size()));
        const bool ok = EVP_CipherFinal_ex(c, reinterpret_cast<uint8_t*>(out.data()) + a, &b) == 1;
        EVP_CIPHER_CTX_free(c);
        out.resize(ok ? static_cast<size_t>(a + b) : 0);
        return out;
    }
    // Its half of the key exchange; gives back its public number
    std::string agree(const std::string& theirs) {
        BN_CTX* ctx = BN_CTX_new();
        BIGNUM *p = BN_get_rfc2409_prime_1024(nullptr), *g = BN_new(), *mine = BN_new(), *pub = BN_new(), *shared = BN_new();
        BIGNUM* peer = BN_bin2bn(reinterpret_cast<const uint8_t*>(theirs.data()), static_cast<int>(theirs.size()), nullptr);
        BN_set_word(g, 2);
        BN_rand(mine, 1000, BN_RAND_TOP_ANY, BN_RAND_BOTTOM_ANY);
        BN_mod_exp(pub, g, mine, p, ctx);
        BN_mod_exp(shared, peer, mine, p, ctx);
        std::string secret(128, '\0'), out(128, '\0');
        BN_bn2binpad(shared, reinterpret_cast<uint8_t*>(secret.data()), 128);
        BN_bn2binpad(pub, reinterpret_cast<uint8_t*>(out.data()), 128);
        const auto key = CryptoUtils::hkdfSha256(secret.data(), secret.size(), nullptr, 0, "");
        aesKey.assign(reinterpret_cast<const char*>(key.data()), 16);
        for (BIGNUM* n : { p, g, mine, pub, shared, peer }) BN_free(n);
        BN_CTX_free(ctx);
        return out;
    }

    static void onMethod(GDBusConnection* bus, const gchar* sender, const gchar* path, const gchar*, const gchar* method,
                         GVariant* args, GDBusMethodInvocation* inv, gpointer data) {
        auto& me = *static_cast<FakeKeyring*>(data);
        std::lock_guard<std::mutex> lk(me.mu);
        const std::string m = method, at = path;
        me.seen.append(static_cast<const char*>(g_variant_get_data(args)), g_variant_get_size(args));
        auto reply = [&](GVariant* v) { g_dbus_method_invocation_return_value(inv, v); };
        auto name = [](GVariant* attributes) {
            const char* n = "";
            g_variant_lookup(attributes, "name", "&s", &n);
            return std::string(n);
        };
        if (m == "OpenSession") {
            const char* algorithm = nullptr;
            GVariant* input = nullptr;
            g_variant_get(args, "(&sv)", &algorithm, &input);
            me.aesKey.clear();
            if (std::string(algorithm) == "plain") reply(g_variant_new("(vo)", g_variant_new_string(""), "/session"));
            else if (me.offersEncryption) reply(g_variant_new("(vo)", bytes(me.agree(text(input))), "/session"));
            else g_dbus_method_invocation_return_dbus_error(inv, "org.freedesktop.DBus.Error.NotSupported", "no");
            g_variant_unref(input);
        } else if (m == "ReadAlias") {
            reply(g_variant_new("(o)", "/collection"));
        } else if (m == "Unlock") {
            reply(g_variant_new("(@aoo)", me.locked ? g_variant_new_objv(nullptr, 0) : g_variant_get_child_value(args, 0), me.locked ? "/prompt" : "/"));
        } else if (m == "Prompt") {
            reply(nullptr);
            me.asked = true;
            if (me.silent) return;
            if (!me.refuses) me.locked = false;
            g_dbus_connection_emit_signal(bus, sender, "/prompt", "org.freedesktop.Secret.Prompt", "Completed",
                                          g_variant_new("(bv)", me.refuses, g_variant_new_string("")), nullptr);
        } else if (m == "CreateItem" && me.full) {
            g_dbus_method_invocation_return_dbus_error(inv, "org.freedesktop.DBus.Error.Failed", "no");
        } else if (m == "CreateItem") {
            GVariant *props = nullptr, *iv = nullptr, *value = nullptr, *attributes = nullptr;
            g_variant_get(args, "(@a{sv}(&o@ay@ay&s)b)", &props, nullptr, &iv, &value, nullptr, nullptr);
            attributes = g_variant_lookup_value(props, "org.freedesktop.Secret.Item.Attributes", G_VARIANT_TYPE("a{ss}"));
            const std::string n = name(attributes);
            me.items[n] = me.aesKey.empty() ? text(value) : me.aes(text(value), text(iv), 0);
            for (GVariant* v : { props, iv, value, attributes }) g_variant_unref(v);
            reply(g_variant_new("(oo)", n == "claude-key" ? "/item/claude" : "/item/openai", "/"));
        } else if (m == "SearchItems") {
            GVariant* attributes = g_variant_get_child_value(args, 0);
            const std::string n = name(attributes);
            g_variant_unref(attributes);
            const char* found[] = { n == "claude-key" ? "/item/claude" : "/item/openai" };
            GVariant *hit = g_variant_new_objv(found, me.items.count(n) ? 1 : 0), *none = g_variant_new_objv(nullptr, 0);
            reply(g_variant_new("(@ao@ao)", me.locked ? none : hit, me.locked ? hit : none));
        } else if (m == "GetSecret") {
            const std::string value = me.items[at == "/item/claude" ? "claude-key" : "openai-key"], iv = me.aesKey.empty() ? "" : "0123456789abcdef";
            reply(g_variant_new("((o@ay@ays))", "/session", bytes(iv), bytes(me.aesKey.empty() ? value : me.aes(value, iv, 1)), "text/plain"));
        } else if (m == "Delete") {
            me.items.erase(at == "/item/claude" ? "claude-key" : "openai-key");
            reply(g_variant_new("(o)", "/"));
        }
    }

    void run() {
        const char* xml =
            "<node>"
            "<interface name='org.freedesktop.Secret.Service'>"
            "<method name='OpenSession'><arg type='s' direction='in'/><arg type='v' direction='in'/><arg type='v' direction='out'/><arg type='o' direction='out'/></method>"
            "<method name='ReadAlias'><arg type='s' direction='in'/><arg type='o' direction='out'/></method>"
            "<method name='Unlock'><arg type='ao' direction='in'/><arg type='ao' direction='out'/><arg type='o' direction='out'/></method>"
            "<method name='SearchItems'><arg type='a{ss}' direction='in'/><arg type='ao' direction='out'/><arg type='ao' direction='out'/></method>"
            "</interface>"
            "<interface name='org.freedesktop.Secret.Collection'>"
            "<method name='CreateItem'><arg type='a{sv}' direction='in'/><arg type='(oayays)' direction='in'/><arg type='b' direction='in'/><arg type='o' direction='out'/><arg type='o' direction='out'/></method>"
            "</interface>"
            "<interface name='org.freedesktop.Secret.Item'>"
            "<method name='GetSecret'><arg type='o' direction='in'/><arg type='(oayays)' direction='out'/></method>"
            "<method name='Delete'><arg type='o' direction='out'/></method>"
            "</interface>"
            "<interface name='org.freedesktop.Secret.Prompt'><method name='Prompt'><arg type='s' direction='in'/></method></interface>"
            "</node>";
        GMainContext* ctx = g_main_context_new();
        g_main_context_push_thread_default(ctx);
        GDBusNodeInfo* info = g_dbus_node_info_new_for_xml(xml, nullptr);
        GDBusConnection* bus = g_dbus_connection_new_for_address_sync(address.c_str(),
            static_cast<GDBusConnectionFlags>(G_DBUS_CONNECTION_FLAGS_AUTHENTICATION_CLIENT | G_DBUS_CONNECTION_FLAGS_MESSAGE_BUS_CONNECTION),
            nullptr, nullptr, nullptr);
        const GDBusInterfaceVTable table{ &FakeKeyring::onMethod, nullptr, nullptr, {} };
        const std::pair<const char*, int> places[] = { { "/org/freedesktop/secrets", 0 }, { "/collection", 1 }, { "/item/claude", 2 }, { "/item/openai", 2 }, { "/prompt", 3 } };
        for (const auto& [path, i] : places) g_dbus_connection_register_object(bus, path, info->interfaces[i], &table, this, nullptr, nullptr);
        GVariant* r = g_dbus_connection_call_sync(bus, "org.freedesktop.DBus", "/org/freedesktop/DBus", "org.freedesktop.DBus", "RequestName",
            g_variant_new("(su)", "org.freedesktop.secrets", 4u), nullptr, G_DBUS_CALL_FLAGS_NONE, 5000, nullptr, nullptr);
        if (r) g_variant_unref(r);
        up = true;
        while (!quit) {
            while (g_main_context_iteration(ctx, FALSE)) {}
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
        g_dbus_connection_close_sync(bus, nullptr, nullptr);
        g_object_unref(bus);
        g_dbus_node_info_unref(info);
        g_main_context_pop_thread_default(ctx);
        g_main_context_unref(ctx);
    }
};

void testAiKeyring() {
    std::cout << "[TEST] Ask AI: the Linux keyring, and none at all..." << std::endl;
    {   // Nobody offers a keyring: memory only, and nothing is written anywhere in the user's folders
        PrivateBus bus;
        AiFolder home;
        std::filesystem::create_directories(home.path);
        std::map<std::string, std::string> saved;
        for (const char* n : { "HOME", "XDG_DATA_HOME", "XDG_CONFIG_HOME", "XDG_CACHE_HOME", "XDG_STATE_HOME" }) {
            if (const char* v = std::getenv(n)) saved[n] = v;
            setenv(n, home.path.c_str(), 1);
        }
        TEST_ASSERT(ai::SecretStore().save("claude-key", ai::Secret{ kAiKey }) == ai::Kept::UntilClose);
        TEST_ASSERT(aiLoads({}, "claude-key", kAiKey) && home.files().empty());
        TEST_ASSERT(!ai::SecretStore().remove("claude-key") && aiLoads({}, "claude-key", ""));   // gone here; what a keyring has is not known
        for (const char* n : { "HOME", "XDG_DATA_HOME", "XDG_CONFIG_HOME", "XDG_CACHE_HOME", "XDG_STATE_HOME" }) {
            if (saved.count(n)) setenv(n, saved[n].c_str(), 1);
            else unsetenv(n);
        }
    }
    for (const bool encrypted : { true, false }) {
        PrivateBus bus;
        FakeKeyring ring(bus.address());
        ring.offersEncryption = encrypted;
        ring.start();
        TEST_ASSERT(aiLoads({}, "claude-key", ""));
        TEST_ASSERT(ai::SecretStore().save("claude-key", ai::Secret{ kAiKey }) == ai::Kept::Keyring);
        TEST_ASSERT(ai::SecretStore().save("openai-key", ai::Secret{ kAiOtherKey }) == ai::Kept::Keyring);
        TEST_ASSERT(ring.items["claude-key"] == kAiKey && ring.items["openai-key"] == kAiOtherKey);
        TEST_ASSERT(aiHoldsKey(ring.seen, kAiKey) == !encrypted);   // not even the bus sees it when the keyring can do better
        TEST_ASSERT(aiLoads({}, "claude-key", kAiKey) && aiLoads({}, "openai-key", kAiOtherKey));
        ring.locked = true;                                         // unlocked by the person when it is needed
        TEST_ASSERT(aiLoads({}, "claude-key", kAiKey) && !ring.locked);
        TEST_ASSERT(ai::SecretStore().remove("claude-key") && aiLoads({}, "claude-key", "") && ring.items.size() == 1);
        ring.locked = ring.refuses = true;                          // or not
        TEST_ASSERT(aiLoads({}, "openai-key", "") && !ai::SecretStore().remove("openai-key") && ring.items.size() == 1);
        TEST_ASSERT(ai::SecretStore().save("claude-key", ai::Secret{ kAiKey }) == ai::Kept::UntilClose);
        TEST_ASSERT(aiLoads({}, "claude-key", kAiKey) && ring.items.size() == 1);
        TEST_ASSERT(ai::SecretStore().save("openai-key", ai::Secret{ kAiKey }) == ai::Kept::OldKeyLeft);   // there is an older one in it
        ring.locked = false;
        ring.full = true;                                           // open, but takes nothing new: the old one goes
        TEST_ASSERT(ai::SecretStore().save("openai-key", ai::Secret{ kAiKey }) == ai::Kept::UntilClose && ring.items.empty());
        ring.refuses = ring.full = false;
        TEST_ASSERT(ai::SecretStore().remove("claude-key") && ai::SecretStore().remove("openai-key") && aiLoads({}, "claude-key", ""));

        // Its window stays open and nobody answers: closing CppDesk does not wait for that
        TEST_ASSERT(ai::SecretStore().save("claude-key", ai::Secret{ kAiKey }) == ai::Kept::Keyring);
        ring.locked = ring.silent = true;
        ai::SecretStore store;
        std::thread waiting([&] { TEST_ASSERT(!store.load("claude-key")); });
        TEST_ASSERT(aiWait([&] { return ring.asked.load(); }));
        const auto t0 = std::chrono::steady_clock::now();
        store.cancel();
        waiting.join();
        TEST_ASSERT(!store.load("claude-key") && std::chrono::steady_clock::now() - t0 < std::chrono::seconds(2));
        ring.locked = ring.silent = false;
        TEST_ASSERT(ai::SecretStore().remove("claude-key"));
    }
}
#endif

void aiSay(socket_t s, const std::string& text) {
    for (size_t at = 0; at < text.size();) {
        const auto n = ::send(s, text.data() + at, static_cast<int>(std::min<size_t>(text.size() - at, 65536)), 0);
        if (n <= 0) return;
        at += static_cast<size_t>(n);
    }
}

// A maker of our own on 127.0.0.1: takes a request, then "answer" writes what it likes
struct AiServer {
    FixHListener at;
    std::function<void(socket_t)> answer;
    std::mutex mu;
    std::vector<std::string> requests;
    std::atomic<bool> quit{ false };
    std::thread thread;

    explicit AiServer(std::function<void(socket_t)> f) : answer(std::move(f)) {
        thread = std::thread([this] {
            while (!quit) {
                uintptr_t c = at.accept(20);
                if (c == ~uintptr_t(0)) continue;
                const std::string request = read(c);
                if (!request.empty()) {
                    { std::lock_guard<std::mutex> lk(mu); requests.push_back(request); }
                    answer(toSocket(c));
                }
                closeSocketHandle(c);
            }
        });
    }
    ~AiServer() {
        quit = true;
        thread.join();
    }
    std::string read(uintptr_t c) const {
        FixHWire probe;
        probe.sock = c;
        std::string got;
        size_t need = std::string::npos;
        while (got.size() < need && probe.readable(3000)) {
            char buf[4096];
            const auto n = ::recv(toSocket(c), buf, sizeof(buf), 0);
            if (n <= 0) break;
            got.append(buf, static_cast<size_t>(n));
            const size_t end = got.find("\r\n\r\n");
            if (need != std::string::npos || end == std::string::npos) continue;
            std::string head = got.substr(0, end);
            std::transform(head.begin(), head.end(), head.begin(), [](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });
            const size_t len = head.find("content-length:");
            need = end + 4 + (len == std::string::npos ? 0 : std::stoul(head.substr(len + 15)));
        }
        probe.sock = ~uintptr_t(0);
        return got;
    }
    std::vector<std::string> seen() {
        std::lock_guard<std::mutex> lk(mu);
        return requests;
    }
    void waitQuiet(int ms) const {   // says nothing for a while
        const auto end = std::chrono::steady_clock::now() + std::chrono::milliseconds(ms);
        while (!quit && std::chrono::steady_clock::now() < end) std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
};

struct AiCall {
    ai::HttpRequest request;
    std::atomic<bool> stop{ false };
    std::string body;
    std::vector<std::string> pieces;
    std::function<void()> onPiece;
    double seconds = 0;

    AiCall() {
        request.method = "POST";
        request.path = "/v1/messages";
        request.headers = { { "Content-Type", "application/json" } };
        request.body = "{\"q\":1}";
    }
    ai::HttpResult go(uint16_t port) {
        ai::setTestServer(port);
        const auto t0 = std::chrono::steady_clock::now();
        auto r = ai::systemHttpsClient()->send(request, [&](std::string_view p) {
            body += p;
            pieces.emplace_back(p);
            if (onPiece) onPiece();
        }, stop);
        seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
        ai::setTestServer(0);
        return r;
    }
};

std::string aiChunk(const std::string& s) {
    std::ostringstream o;
    o << std::hex << s.size() << "\r\n" << s << "\r\n";
    return o.str();
}

const std::string kAiStream = "HTTP/1.1 200 OK\r\nContent-Type: text/event-stream\r\nTransfer-Encoding: chunked\r\nX-Request-Id:  r1 \r\nSet-Cookie: a=b\r\n\r\n";

void testAiAddresses() {
    const std::pair<ai::Host, const char*> hosts[] = { { ai::Host::OpenAiApi, "api.openai.com" }, { ai::Host::OpenAiEuropeApi, "eu.api.openai.com" },
        { ai::Host::OpenAiAuth, "auth.openai.com" }, { ai::Host::AnthropicApi, "api.anthropic.com" } };
    for (const auto& [host, name] : hosts) {
        const auto e = ai::detail::makerEndpoint(host);
        TEST_ASSERT(e.host == name && e.port == 443 && e.secure);
#if defined(_WIN32)
        TEST_ASSERT(ai::detail::requestFlags(e) == WINHTTP_FLAG_SECURE);   // tests themselves only ever use http
#endif
        ai::setTestServer(0);   // and a test cannot reach any of them
        AiCall c;
        c.request.host = host;
        TEST_ASSERT(c.go(0).error == ai::NetError::NoNetwork && c.pieces.empty());
    }
}

void testAiStreaming() {
    std::atomic<int> got{ 0 };
    AiServer maker([&](socket_t s) {
        aiSay(s, kAiStream + aiChunk("one"));
        aiWait([&] { return got.load() >= 1; });   // the second part only comes when the first has been handed on
        aiSay(s, aiChunk("two") + "0\r\n\r\n");
    });
    const ai::Secret key{ kAiKey };
    AiCall c;
    c.request.bearer = &key;
    c.onPiece = [&] { ++got; };
    const auto r = c.go(maker.at.port);
    TEST_ASSERT(r.status == 200 && r.error == ai::NetError::None && c.body == "onetwo" && c.pieces.size() == 2 && c.seconds < 3.0);
    auto header = [&](const char* name) {
        for (const auto& [n, v] : r.headers) if (n == name) return v;
        return std::string("none");
    };
    TEST_ASSERT(header("x-request-id") == "r1" && header("content-type") == "text/event-stream");

#if defined(_WIN32)
    const auto set = ai::lastOptions();
    TEST_ASSERT(set.count(WINHTTP_OPTION_DISABLE_FEATURE) &&
                set.at(WINHTTP_OPTION_DISABLE_FEATURE) == std::to_string(WINHTTP_DISABLE_COOKIES | WINHTTP_DISABLE_REDIRECTS | WINHTTP_DISABLE_AUTHENTICATION));
    TEST_ASSERT(!set.count(WINHTTP_OPTION_SECURITY_FLAGS));   // nothing about certificates is let off
#elif defined(__linux__)
    const auto set = ai::lastOptions();
    auto is = [&](long option, const char* value) { return set.count(option) && set.at(option) == value; };
    TEST_ASSERT(is(64, "1") && is(81, "2"));    // SSL_VERIFYPEER, SSL_VERIFYHOST
    TEST_ASSERT(is(265, "1"));                  // SUPPRESS_CONNECT_HEADERS: a proxy's answer is not the maker's
    TEST_ASSERT(is(52, "0") && is(51, "0"));    // FOLLOWLOCATION, NETRC
    TEST_ASSERT(is(10318, "http") || is(181, "1"));   // PROTOCOLS: the scheme of the address and no other
    TEST_ASSERT(!set.count(41));                // VERBOSE
#endif
    ++got;
    AiCall again;   // the cookie from before is not sent back
    again.request.method = "GET";
    again.request.path = "/v1/models?limit=5";
    again.request.body.clear();
    TEST_ASSERT(again.go(maker.at.port).status == 200);
    const auto seen = maker.seen();
    TEST_ASSERT(seen.size() == 2);
    if (seen.size() == 2) {
        TEST_ASSERT(seen[0].rfind("POST /v1/messages HTTP/1.1\r\n", 0) == 0 && seen[0].ends_with("\r\n\r\n{\"q\":1}"));
        TEST_ASSERT(seen[0].find("\r\nAuthorization: Bearer " + kAiKey + "\r\n") != std::string::npos && seen[0].find("Content-Type: application/json\r\n") != std::string::npos);
        TEST_ASSERT(seen[1].rfind("GET /v1/models?limit=5 HTTP/1.1\r\n", 0) == 0);
        TEST_ASSERT(seen[1].find("Cookie") == std::string::npos && seen[1].find("Authorization") == std::string::npos);
    }
}

void testAiStop() {
    for (const bool begun : { true, false }) {   // in the middle of an answer, and before any of it
        AiServer* self = nullptr;
        std::atomic<bool> asked{ false };
        AiServer maker([&](socket_t s) {
            if (begun) aiSay(s, kAiStream + aiChunk("one"));
            asked = true;
            self->waitQuiet(8000);
        });
        self = &maker;
        AiCall c;
        std::chrono::steady_clock::time_point pressed;
        std::thread person([&] {
            aiWait([&] { return asked.load(); });
            std::this_thread::sleep_for(std::chrono::milliseconds(300));
            pressed = std::chrono::steady_clock::now();
            c.stop = true;
        });
        const auto r = c.go(maker.at.port);
        const auto back = std::chrono::steady_clock::now();
        person.join();
        TEST_ASSERT(r.error == ai::NetError::Stopped && c.body == (begun ? "one" : "") && r.status == (begun ? 200 : 0));
        TEST_ASSERT(back - pressed < std::chrono::seconds(1));
    }
    AiServer maker([](socket_t s) { aiSay(s, kAiStream + aiChunk("one") + aiChunk("two") + "0\r\n\r\n"); });
    AiCall before;
    before.stop = true;
    TEST_ASSERT(before.go(maker.at.port).error == ai::NetError::Stopped && before.pieces.empty() && maker.seen().empty());
}

void testAiRedirect() {
    AiServer stranger([](socket_t s) { aiSay(s, "HTTP/1.1 200 OK\r\nContent-Length: 2\r\nConnection: close\r\n\r\nhi"); });
    const ai::Secret key{ kAiKey };
    for (const char* status : { "301 Moved", "302 Found", "307 Temporary", "308 Permanent" }) {
        AiServer maker([&](socket_t s) {
            aiSay(s, std::string("HTTP/1.1 ") + status + "\r\nLocation: http://127.0.0.1:" + std::to_string(stranger.at.port) + "/x\r\nContent-Length: 2\r\n\r\nno");
        });
        AiCall c;
        c.request.bearer = &key;
        const auto r = c.go(maker.at.port);
        TEST_ASSERT(r.error == ai::NetError::Redirect && r.status == std::atoi(status) && c.pieces.empty() && maker.seen().size() == 1);
    }
    TEST_ASSERT(stranger.seen().empty());

    // Nor does it sign in by itself with the user's Windows name
    AiServer asks([](socket_t s) {
        aiSay(s, "HTTP/1.1 401 Unauthorized\r\nWWW-Authenticate: Negotiate\r\nWWW-Authenticate: NTLM\r\nWWW-Authenticate: Basic realm=\"x\"\r\nContent-Length: 3\r\n\r\nbad");
    });
    AiCall c;
    const auto r = c.go(asks.at.port);
    TEST_ASSERT(r.status == 401 && r.error == ai::NetError::None && c.body == "bad");
#if defined(__APPLE__)   // it asks once more over a new connection, without a name as well
    for (const std::string& q : asks.seen()) TEST_ASSERT(q.find("uthorization:") == std::string::npos);
    TEST_ASSERT(asks.seen().size() <= 2);
#else
    TEST_ASSERT(asks.seen().size() == 1);
#endif
}

void testAiProxy() {
    AiServer proxy([](socket_t s) { aiSay(s, "HTTP/1.1 407 Proxy Authentication Required\r\nProxy-Authenticate: NTLM\r\nContent-Length: 4\r\n\r\npage"); });
    AiCall c;
    const auto r = c.go(proxy.at.port);
    TEST_ASSERT(r.error == ai::NetError::Proxy && c.pieces.empty() && proxy.seen().size() == 1);

    std::string text = "a";
    for (int i = 0; i < 3000; ++i) ai::detail::addWiped(text, "0123456789");
    TEST_ASSERT(text.size() == 30001 && text.starts_with("a0123") && text.ends_with("6789"));
    ai::detail::wipeText(text);
    TEST_ASSERT(text.empty());
}

void testAiLimits() {
    const std::string mb(1024 * 1024, 'm');
    for (const int size : { 4, 5 }) {
        AiServer maker([&](socket_t s) {
            aiSay(s, "HTTP/1.1 200 OK\r\nConnection: close\r\nContent-Length: " + std::to_string(size * mb.size()) + "\r\n\r\n");
            for (int i = 0; i < size; ++i) aiSay(s, mb);
        });
        AiCall c;
        const auto r = c.go(maker.at.port);
        TEST_ASSERT(r.error == (size == 4 ? ai::NetError::None : ai::NetError::TooLarge));
        TEST_ASSERT(size == 4 ? c.body.size() == ai::kMaxAnswerBytes : c.body.size() <= ai::kMaxAnswerBytes);
    }
    for (const bool drips : { false, true }) {   // silent, or always a little more
        AiServer* self = nullptr;
        AiServer maker([&](socket_t s) {
            if (drips) aiSay(s, kAiStream);
            for (int i = 0; i < 40 && !self->quit; ++i) {
                if (drips) aiSay(s, aiChunk("."));
                self->waitQuiet(100);
            }
        });
        self = &maker;
        AiCall c;
        c.request.maxSeconds = 1;
        const auto r = c.go(maker.at.port);
        TEST_ASSERT(r.error == ai::NetError::TimedOut && c.seconds > 0.9 && c.seconds < 2.0 && c.body.empty() == !drips);
    }
}

void testAiBroken() {
    for (const std::string& part : { std::string("HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nContent-Length: 100\r\n\r\nhalf"), kAiStream + aiChunk("half") }) {
        AiServer maker([&](socket_t s) { aiSay(s, part); });
        AiCall c;
        const auto r = c.go(maker.at.port);
#if defined(__APPLE__)   // it may take a stream without its last chunk for a whole one (the readers of the answers miss the maker's end then), or keep what it had to itself
        const bool all = r.status == 200 && c.body == "half", nothing = r.status == 0 && c.body.empty();
        if (!all && !nothing) std::cerr << "  got: " << r.status << ", \"" << c.body << "\"\n";
        TEST_ASSERT(r.error == ai::NetError::NoNetwork ? all || nothing || (r.status == 200 && c.body.empty()) : r.error == ai::NetError::None && all && part.starts_with(kAiStream));
#else
        TEST_ASSERT(r.error == ai::NetError::NoNetwork && r.status == 200 && c.body == "half");
#endif
    }
    uint16_t closed = 0;
    { FixHListener l; closed = l.port; }
    TEST_ASSERT(AiCall().go(closed).error == ai::NetError::NoNetwork);

    // What could split a header or move the request to another address is never sent
    AiServer maker([](socket_t s) { aiSay(s, "HTTP/1.1 200 OK\r\nContent-Length: 0\r\n\r\n"); });
    auto refused = [&](const std::function<void(ai::HttpRequest&)>& change) {
        AiCall c;
        change(c.request);
        return c.go(maker.at.port).error == ai::NetError::BadRequest;
    };
    for (const std::string& bad : { kAiKey + "\r\nX: y", kAiKey + "\n", " " + kAiKey, kAiKey + "\xC3\xA9", std::string() }) {
        const ai::Secret key{ bad };
        TEST_ASSERT(refused([&](ai::HttpRequest& r) { r.bearer = &key; }));
    }
    for (const char* bad : { "", "v1", "@example.com/", ".example.com/", "/a b", "/a\r\nX: y" }) TEST_ASSERT(refused([&](ai::HttpRequest& r) { r.path = bad; }));
    TEST_ASSERT(refused([](ai::HttpRequest& r) { r.headers.push_back({ "X", "a\r\nY: b" }); }));
    TEST_ASSERT(refused([](ai::HttpRequest& r) { r.headers.push_back({ "X: a\r\nY", "b" }); }));
    TEST_ASSERT(refused([](ai::HttpRequest& r) { r.method = "GET /x"; }));
    TEST_ASSERT(maker.seen().empty() && AiCall().go(maker.at.port).status == 200);
}

void testAskAiNet() {
    std::cout << "[TEST] Ask AI: secrets, and the way to the makers..." << std::endl;
    testAiSecret();
    testAiStore();
#if defined(__linux__)
    testAiKeyring();
#endif
    testAiAddresses();
    testAiStreaming();
    testAiStop();
    testAiRedirect();
    testAiProxy();
    testAiLimits();
    testAiBroken();
}

} // namespace
