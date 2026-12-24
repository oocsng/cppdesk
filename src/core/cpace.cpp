#include "cpace.hpp"

#include <algorithm>
#include <cstring>

namespace cppdesk::cpace {

namespace {

// ---------------- The field of P-256 ----------------
// Four 64-bit limbs, least significant first, always below p and in Montgomery form (times 2^256). The map runs on a
// value made from the password, so nothing here branches on, or looks up by, a field element. The scalar
// multiplications are the platform's (CNG, OpenSSL).

__extension__ typedef unsigned __int128 u128;
struct Fe { uint64_t v[4]; };

constexpr Fe kP      = {{ 0xffffffffffffffff, 0x00000000ffffffff, 0x0000000000000000, 0xffffffff00000001 }};
constexpr Fe kOne    = {{ 0x0000000000000001, 0xffffffff00000000, 0xffffffffffffffff, 0x00000000fffffffe }};
constexpr Fe kR2     = {{ 0x0000000000000003, 0xfffffffbffffffff, 0xfffffffffffffffe, 0x00000004fffffffd }};   // 2^512
constexpr Fe kA      = {{ 0xfffffffffffffffc, 0x00000003ffffffff, 0x0000000000000000, 0xfffffffc00000004 }};   // -3
constexpr Fe kB      = {{ 0xd89cdf6229c4bddf, 0xacf005cd78843090, 0xe5a220abf7212ed6, 0xdc30061d04874834 }};
constexpr Fe kZ      = {{ 0xfffffffffffffff5, 0x0000000affffffff, 0x0000000000000000, 0xfffffff50000000b }};   // -10
constexpr Fe kSqrt10 = {{ 0xa1fd38ee98a195fd, 0x78400ad7423dcf70, 0x6913c88f9ea8dfee, 0x9051d26e12a8f304 }};   // sqrt(-Z)
// Exponents, public: plain numbers, not field elements
constexpr Fe kPMinus3Over4 = {{ 0xffffffffffffffff, 0x000000003fffffff, 0x4000000000000000, 0x3fffffffc0000000 }};
constexpr Fe kPPlus1Over4  = {{ 0x0000000000000000, 0x0000000040000000, 0x4000000000000000, 0x3fffffffc0000000 }};
constexpr Fe kPMinus2      = {{ 0xfffffffffffffffd, 0x00000000ffffffff, 0x0000000000000000, 0xffffffff00000001 }};

// mask is all ones or zero. The barrier keeps the compiler from turning the choice back into a branch.
Fe select(uint64_t mask, const Fe& a, const Fe& b) {
    __asm__("" : "+r"(mask));
    Fe r;
    for (int i = 0; i < 4; ++i) r.v[i] = (a.v[i] & mask) | (b.v[i] & ~mask);
    return r;
}

uint64_t subLimbs(Fe& r, const Fe& a, const Fe& b) {   // returns the borrow, 0 or 1
    uint64_t borrow = 0;
    for (int i = 0; i < 4; ++i) {
        const u128 d = static_cast<u128>(a.v[i]) - b.v[i] - borrow;
        r.v[i] = static_cast<uint64_t>(d);
        borrow = static_cast<uint64_t>(d >> 64) & 1;
    }
    return borrow;
}

uint64_t addLimbs(Fe& r, const Fe& a, const Fe& b) {   // returns the carry, 0 or 1
    uint64_t carry = 0;
    for (int i = 0; i < 4; ++i) {
        const u128 s = static_cast<u128>(a.v[i]) + b.v[i] + carry;
        r.v[i] = static_cast<uint64_t>(s);
        carry = static_cast<uint64_t>(s >> 64);
    }
    return carry;
}

// value + carry * 2^256, below 2p, brought below p
Fe reduceOnce(const Fe& value, uint64_t carry) {
    Fe less;
    const uint64_t borrow = subLimbs(less, value, kP);
    return select(0 - (carry | (borrow ^ 1)), less, value);
}

Fe add(const Fe& a, const Fe& b) {
    Fe s;
    const uint64_t carry = addLimbs(s, a, b);
    return reduceOnce(s, carry);
}

Fe sub(const Fe& a, const Fe& b) {
    Fe d, back;
    const uint64_t borrow = subLimbs(d, a, b);
    addLimbs(back, d, kP);
    return select(0 - borrow, back, d);
}

Fe neg(const Fe& a) { return sub(Fe{}, a); }

Fe mul(const Fe& a, const Fe& b) {   // a * b / 2^256; -1/p mod 2^64 is 1, so each step cancels t[0] with t[0] * p
    uint64_t t[6] = {};
    for (int i = 0; i < 4; ++i) {
        u128 c = 0;
        for (int j = 0; j < 4; ++j) {
            c += static_cast<u128>(a.v[j]) * b.v[i] + t[j];
            t[j] = static_cast<uint64_t>(c);
            c >>= 64;
        }
        c += t[4];
        t[4] = static_cast<uint64_t>(c);
        t[5] = static_cast<uint64_t>(c >> 64);
        const uint64_t m = t[0];
        c = (static_cast<u128>(m) * kP.v[0] + t[0]) >> 64;
        for (int j = 1; j < 4; ++j) {
            c += static_cast<u128>(m) * kP.v[j] + t[j];
            t[j - 1] = static_cast<uint64_t>(c);
            c >>= 64;
        }
        c += t[4];
        t[3] = static_cast<uint64_t>(c);
        t[4] = t[5] + static_cast<uint64_t>(c >> 64);
    }
    return reduceOnce({{ t[0], t[1], t[2], t[3] }}, t[4]);
}

Fe sqr(const Fe& a) { return mul(a, a); }

Fe pow(const Fe& a, const Fe& publicExponent) {
    Fe r = kOne;
    for (int i = 255; i >= 0; --i) {
        r = sqr(r);
        if ((publicExponent.v[i / 64] >> (i % 64)) & 1) r = mul(r, a);
    }
    return r;
}

uint64_t equalMask(const Fe& a, const Fe& b) {
    uint64_t diff = 0;
    for (int i = 0; i < 4; ++i) diff |= a.v[i] ^ b.v[i];
    return ((diff | (0 - diff)) >> 63) - 1;
}

Fe toMontgomery(const Fe& a) { return mul(a, kR2); }
Fe fromMontgomery(const Fe& a) { return mul(a, {{ 1, 0, 0, 0 }}); }
uint64_t oddMask(const Fe& a) { return 0 - (fromMontgomery(a).v[0] & 1); }

Fe loadBigEndian(const uint8_t* b) {   // a plain number, not reduced
    Fe r{};
    for (int i = 0; i < 32; ++i) r.v[3 - i / 8] = (r.v[3 - i / 8] << 8) | b[i];
    return r;
}

void storeBigEndian(const Fe& a, uint8_t* out) {
    const Fe n = fromMontgomery(a);
    for (int i = 0; i < 32; ++i) out[i] = static_cast<uint8_t>(n.v[3 - i / 8] >> (56 - 8 * (i % 8)));
}

Fe curveRhs(const Fe& x) { return add(mul(add(sqr(x), kA), x), kB); }   // x^3 - 3x + b

// RFC 9380 F.2, step by step, with sqrt_ratio for p = 3 mod 4 (F.2.1.2) in the middle
void mapToCurve(const Fe& u, Fe& outX, Fe& outY) {
    const Fe tv1 = mul(kZ, sqr(u));
    Fe tv2 = add(sqr(tv1), tv1);
    const Fe tv3 = mul(kB, add(tv2, kOne));
    const Fe tv4 = mul(kA, select(equalMask(tv2, Fe{}), kZ, neg(tv2)));
    Fe tv6 = sqr(tv4);
    tv2 = mul(add(sqr(tv3), mul(kA, tv6)), tv3);
    tv6 = mul(tv6, tv4);
    tv2 = add(tv2, mul(kB, tv6));   // g(x1) = tv2 / tv6

    const Fe uv = mul(tv2, tv6);
    const Fe y1 = mul(pow(mul(sqr(tv6), uv), kPMinus3Over4), uv);
    const uint64_t isSquare = equalMask(mul(sqr(y1), tv6), tv2);
    const Fe root = select(isSquare, y1, mul(y1, kSqrt10));

    const Fe x = select(isSquare, tv3, mul(tv1, tv3));
    const Fe y = select(isSquare, root, mul(mul(tv1, u), root));
    outY = select(~(oddMask(u) ^ oddMask(y)), y, neg(y));
    outX = mul(x, pow(tv4, kPMinus2));
}

// ---------------- Encodings ----------------

void append(Bytes& out, const void* data, size_t len) {
    const auto* p = static_cast<const uint8_t*>(data);
    out.insert(out.end(), p, p + len);
}

void appendLv(Bytes& out, const void* data, size_t len) {   // the length in LEB128, then the bytes
    for (size_t n = len;; n >>= 7) {
        out.push_back(static_cast<uint8_t>((n & 0x7f) | (n > 0x7f ? 0x80 : 0)));
        if (n <= 0x7f) break;
    }
    append(out, data, len);
}

void wipe(Bytes& b) { CryptoUtils::secureZero(b.data(), b.size()); }

const std::string kDsi = "CPaceP256_XMD:SHA-256_SSWU_NU_";

// The layout the platforms' ECDH takes: "ECK1", the key size, X, Y
bool rawSecret(const EcdhKeyExchange& scalar, const Point& p, Key& outX) {
    uint8_t blob[72] = { 'E', 'C', 'K', '1', 32, 0, 0, 0 };
    std::memcpy(blob + 8, p.data() + 1, 64);
    const bool ok = scalar.rawSecret(blob, sizeof(blob), outX);
    CryptoUtils::secureZero(blob, sizeof(blob));
    return ok;
}

} // namespace

bool isValidPoint(const Point& p) {
    if (p[0] != 0x04) return false;
    const Fe x = loadBigEndian(p.data() + 1), y = loadBigEndian(p.data() + 33);
    Fe unused;
    if (!subLimbs(unused, x, kP) || !subLimbs(unused, y, kP)) return false;   // not below p: a second encoding
    return equalMask(sqr(toMontgomery(y)), curveRhs(toMontgomery(x))) != 0;
}

Point encodeToCurve(const Bytes& msg, const std::string& dst) {
    // expand_message_xmd with SHA-256 to 48 bytes
    Bytes dstPrime(dst.begin(), dst.end());
    dstPrime.push_back(static_cast<uint8_t>(dst.size()));
    Bytes in(64, 0);
    append(in, msg.data(), msg.size());
    const uint8_t lenAndZero[3] = { 0, 48, 0 };
    append(in, lenAndZero, sizeof(lenAndZero));
    append(in, dstPrime.data(), dstPrime.size());
    Key b0 = CryptoUtils::sha256(in.data(), in.size());
    wipe(in);
    auto block = [&](const Key& first, uint8_t index) {
        Bytes b(first.begin(), first.end());
        b.push_back(index);
        append(b, dstPrime.data(), dstPrime.size());
        const Key d = CryptoUtils::sha256(b.data(), b.size());
        wipe(b);
        return d;
    };
    Key b1 = block(b0, 1), mixed;
    for (size_t i = 0; i < mixed.size(); ++i) mixed[i] = b0[i] ^ b1[i];
    Key b2 = block(mixed, 2);

    // Those 48 bytes, big-endian, mod p: high * 2^256 + low
    uint8_t high[32] = {}, low[32];
    std::memcpy(high + 16, b1.data(), 16);
    std::memcpy(low, b1.data() + 16, 16);
    std::memcpy(low + 16, b2.data(), 16);
    Fe u = add(toMontgomery(toMontgomery(loadBigEndian(high))), toMontgomery(loadBigEndian(low)));

    Fe x, y;
    mapToCurve(u, x, y);
    Point p{};
    p[0] = 0x04;
    storeBigEndian(x, p.data() + 1);
    storeBigEndian(y, p.data() + 33);
    for (Key* k : { &b0, &b1, &b2, &mixed }) CryptoUtils::secureZero(k->data(), k->size());
    CryptoUtils::secureZero(high, sizeof(high));
    CryptoUtils::secureZero(low, sizeof(low));
    for (Fe* f : { &u, &x, &y }) CryptoUtils::secureZero(f, sizeof(*f));
    return p;
}

Point generator(const Bytes& prs, const Bytes& ci, const Bytes& sid) {
    Bytes s;
    s.reserve(256 + prs.size() + ci.size() + sid.size());   // no reallocation: it would leave a copy of prs behind
    appendLv(s, kDsi.data(), kDsi.size());
    appendLv(s, prs.data(), prs.size());
    const Bytes pad(s.size() < 63 ? 63 - s.size() : 0, 0);   // the password fills the first hash block alone
    appendLv(s, pad.data(), pad.size());
    appendLv(s, ci.data(), ci.size());
    appendLv(s, sid.data(), sid.size());
    const Point g = encodeToCurve(s, kDsi + "_DST");
    wipe(s);
    return g;
}

bool publicShare(const EcdhKeyExchange& scalar, const Point& base, Point& out) {
    out.fill(0);
    Key xBytes{};
    if (!rawSecret(scalar, base, xBytes)) return false;
    // ECDH gives only x. The draft allows either y, since both lead to the same shared x.
    const Fe x = toMontgomery(loadBigEndian(xBytes.data()));
    out[0] = 0x04;
    std::memcpy(out.data() + 1, xBytes.data(), xBytes.size());
    storeBigEndian(pow(curveRhs(x), kPPlus1Over4), out.data() + 33);
    return isValidPoint(out);
}

bool sharedPoint(const EcdhKeyExchange& scalar, const Point& peer, Key& outX) {
    outX.fill(0);
    return isValidPoint(peer) && rawSecret(scalar, peer, outX);
}

Key intermediateKey(const Bytes& sid, const Key& k, const Point& ya, const Bytes& ada, const Point& yb, const Bytes& adb) {
    Bytes s;
    s.reserve(512 + sid.size() + ada.size() + adb.size());
    const std::string label = kDsi + "_ISK";
    appendLv(s, label.data(), label.size());
    appendLv(s, sid.data(), sid.size());
    appendLv(s, k.data(), k.size());
    appendLv(s, ya.data(), ya.size());
    appendLv(s, ada.data(), ada.size());
    appendLv(s, yb.data(), yb.size());
    appendLv(s, adb.data(), adb.size());
    const Key isk = CryptoUtils::sha256(s.data(), s.size());
    wipe(s);
    return isk;
}

Key confirmTag(const Key& isk, const Bytes& sid, const Point& share, const Bytes& ad) {
    Bytes m;
    m.reserve(64 + sid.size());
    append(m, "CPaceMac", 8);
    append(m, sid.data(), sid.size());
    append(m, isk.data(), isk.size());
    Key macKey = CryptoUtils::sha256(m.data(), m.size());
    wipe(m);
    Bytes sent;
    appendLv(sent, share.data(), share.size());
    appendLv(sent, ad.data(), ad.size());
    const Key tag = CryptoUtils::hmacSha256(macKey.data(), macKey.size(), sent.data(), sent.size());
    CryptoUtils::secureZero(macKey.data(), macKey.size());
    return tag;
}

// ---------------- The password login ----------------

Bytes loginSessionId(const Bytes& hello, const uint8_t* challenge, size_t challengeLen) {
    static const std::string kLabel = "CppDesk-login-v5";
    Bytes s;
    appendLv(s, kLabel.data(), kLabel.size());
    appendLv(s, hello.data(), hello.size());
    appendLv(s, challenge, challengeLen);
    const Key d = CryptoUtils::sha256(s.data(), s.size());
    return { d.begin(), d.end() };
}

Key loginSessionKey(const Key& ecdhKey, const Key& isk, const Bytes& sid) {
    std::array<uint8_t, 64> both;
    std::copy(ecdhKey.begin(), ecdhKey.end(), both.begin());
    std::copy(isk.begin(), isk.end(), both.begin() + 32);
    const Key k = CryptoUtils::hkdfSha256(both.data(), both.size(), sid.data(), sid.size(), "CppDesk-CPace-AES256GCM-v5");
    CryptoUtils::secureZero(both.data(), both.size());
    return k;
}

LoginSlot::~LoginSlot() { CryptoUtils::secureZero(isk_.data(), isk_.size()); }

bool LoginSlot::start(bool isHost, const Key& token, uint64_t hostId, uint64_t viewerId, uint8_t slot, const Bytes& sid) {
    isHost_ = isHost;
    finished_ = false;
    sid_ = sid;
    ByteWriter ci;   // who plays which role, so a login cannot be passed on to another desk or back to its sender
    ci.writeString("CppDesk-host");
    ci.writeU64(hostId);
    ci.writeString("CppDesk-viewer");
    ci.writeU64(viewerId);
    ci.writeU8(slot);
    Bytes prs(token.begin(), token.end());
    Point g = generator(prs, ci.buffer(), sid);
    wipe(prs);
    const bool ok = scalar_.initialize() && publicShare(scalar_, g, share_);
    CryptoUtils::secureZero(g.data(), g.size());
    return ok;
}

bool LoginSlot::finish(const Point& peerShare) {
    Key k{};
    finished_ = sharedPoint(scalar_, peerShare, k);
    if (finished_) {
        peerShare_ = peerShare;
        isk_ = isHost_ ? intermediateKey(sid_, k, share_, {}, peerShare_, {}) : intermediateKey(sid_, k, peerShare_, {}, share_, {});
    }
    CryptoUtils::secureZero(k.data(), k.size());
    scalar_.reset();   // one use only
    return finished_;
}

bool LoginSlot::verifyPeerTag(const Key& tag) const {
    if (!finished_) return false;
    const Key expected = confirmTag(isk_, sid_, peerShare_, {});
    uint8_t diff = 0;
    for (size_t i = 0; i < tag.size(); ++i) diff |= static_cast<uint8_t>(tag[i] ^ expected[i]);
    return diff == 0;
}

} // namespace cppdesk::cpace
