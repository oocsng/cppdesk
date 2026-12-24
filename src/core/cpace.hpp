#pragma once

#include "crypto_identity.hpp"

#include <array>
#include <cstdint>
#include <string>
#include <vector>

// CPace, a balanced PAKE (draft-irtf-cfrg-cpace-21, suite CPACE-P256_XMD:SHA-256_SSWU_NU_-SHA256), and how the password
// login uses it: a wrong password costs its sender one try, and nothing on the wire can be tested offline.
namespace cppdesk::cpace {

using Key   = std::array<uint8_t, 32>;
using Point = std::array<uint8_t, 65>;   // uncompressed SEC1: 04 | X | Y, big-endian
using Bytes = std::vector<uint8_t>;

bool isValidPoint(const Point& p);                                                     // on the curve, not the identity
Point encodeToCurve(const Bytes& msg, const std::string& dst);                         // RFC 9380 P256_XMD:SHA-256_SSWU_NU_
Point generator(const Bytes& prs, const Bytes& ci, const Bytes& sid);                  // the secret base point
bool publicShare(const EcdhKeyExchange& scalar, const Point& base, Point& out);        // scalar * base, up to its sign
bool sharedPoint(const EcdhKeyExchange& scalar, const Point& peer, Key& outX);         // checks peer first
Key intermediateKey(const Bytes& sid, const Key& k, const Point& ya, const Bytes& ada, const Point& yb, const Bytes& adb);
Key confirmTag(const Key& isk, const Bytes& sid, const Point& share, const Bytes& ad); // proves knowledge of isk to the peer

// The host may hold two secrets, the code and the unattended password. Each gets its own CPace run, a slot.
constexpr size_t kMaxLoginSlots = 2;

// Binds a login to every byte both sides exchanged before it, which includes both ECDH keys and both desk IDs.
Bytes loginSessionId(const Bytes& hello, const uint8_t* challenge, size_t challengeLen);
// The session key once the password is proved: ECDH and CPace both have to be broken to read the session.
Key loginSessionKey(const Key& ecdhKey, const Key& isk, const Bytes& sid);

class LoginSlot {
public:
    ~LoginSlot();
    // token is the PBKDF2 output of the password; the host is CPace's initiator, as its share travels first
    bool start(bool isHost, const Key& token, uint64_t hostId, uint64_t viewerId, uint8_t slot, const Bytes& sid);
    bool finish(const Point& peerShare);   // false for a point that must not be used
    const Point& share() const { return share_; }
    const Key& isk() const { return isk_; }
    Key ownTag() const { return confirmTag(isk_, sid_, share_, {}); }
    bool verifyPeerTag(const Key& tag) const;

private:
    bool            isHost_ = false;
    bool            finished_ = false;
    EcdhKeyExchange scalar_;
    Bytes           sid_;
    Point           share_{}, peerShare_{};
    Key             isk_{};
};

} // namespace cppdesk::cpace
