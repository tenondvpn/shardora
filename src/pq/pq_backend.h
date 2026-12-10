#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace shardora {

namespace pq {

typedef std::string Bytes;

// Encoded Falcon-512 public key size: FALCON_PUBKEY_SIZE(9) = (7 << 7) + 1 = 897 bytes.
// Consensus code checks join transactions against it without linking the Falcon sources; the
// Falcon backend static_asserts it against the library's own macro.
static const size_t kFalcon512PublicKeySize = 897;

struct PqKeyPair {
    Bytes public_key;
    Bytes secret_key;
};

// A QC proof: who signed (bitmap over the slot table) and the aggregated bytes.
struct PqAggregate {
    std::vector<uint8_t> signer_bitmap;
    Bytes proof;
};

// Signature backend. The consensus code only talks to this interface, so the
// concrete scheme (per-signature Falcon packing, Falcon+LaBRADOR, Lemur) can be
// swapped without touching the slot table, rotation or the Crypto integration.
class PqBackend {
public:
    virtual ~PqBackend() {}

    virtual const char* Name() const = 0;

    virtual bool GenerateKeyPair(PqKeyPair* kp) = 0;

    // Recomputes the public key from a secret key (used after the key was reloaded from disk).
    virtual bool MakePublic(const Bytes& secret_key, Bytes* public_key) = 0;

    // Signature by one member over a 32-byte message hash.
    virtual bool Sign(const Bytes& secret_key, const Bytes& msg_hash, Bytes* sig) = 0;
    virtual bool VerifyOne(const Bytes& public_key, const Bytes& msg_hash, const Bytes& sig) = 0;

    // Combine individual signatures of the members in `signers` (indexes into the slot table,
    // same order as `sigs`) into one aggregate. `pks` is the full slot table's public keys.
    virtual bool Aggregate(
        const std::vector<Bytes>& pks,
        const std::vector<uint32_t>& signers,
        const std::vector<Bytes>& sigs,
        const Bytes& msg_hash,
        PqAggregate* out) = 0;

    // Verify an aggregate against the slot table's public keys. `min_signers` is enforced by
    // the caller; the backend only checks that the bitmap's signers really signed `msg_hash`.
    virtual bool VerifyAggregate(
        const std::vector<Bytes>& pks,
        const Bytes& msg_hash,
        const PqAggregate& agg,
        uint32_t* signer_count) = 0;
};

// Factory for selecting a concrete PqBackend by config name:
//   "" or "mldsa" / "ml-dsa-44"      -> MlDsaBackend (always available)
//   "falcon_labrador" / "falcon-512" -> FalconLabradorBackend (requires SHARDORA_ENABLE_LABRADOR)
std::shared_ptr<PqBackend> CreatePqBackend(const std::string& name);

}  // namespace pq

}  // namespace shardora
