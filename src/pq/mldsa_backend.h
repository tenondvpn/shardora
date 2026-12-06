#pragma once

#include "pq/pq_backend.h"

namespace shardora {

namespace pq {

// ML-DSA-44 (liboqs) individual signatures, "aggregated" by concatenation. This is the same
// signature scheme as the node and client accounts (security/oqs), so a member's account public key
// is its slot key. No compression: the QC carries every signature and the verifier checks each one.
class MlDsaBackend : public PqBackend {
public:
    static const size_t kPublicKeySize = 1312;
    static const size_t kSecretKeySize = 2560;
    static const size_t kSignatureSize = 2420;

    static std::shared_ptr<PqBackend> Create();

    const char* Name() const override { return "ml-dsa-44-pack"; }
    bool GenerateKeyPair(PqKeyPair* kp) override;
    bool MakePublic(const Bytes& secret_key, Bytes* public_key) override;
    bool Sign(const Bytes& secret_key, const Bytes& msg_hash, Bytes* sig) override;
    bool VerifyOne(const Bytes& public_key, const Bytes& msg_hash, const Bytes& sig) override;
    bool Aggregate(
        const std::vector<Bytes>& pks,
        const std::vector<uint32_t>& signers,
        const std::vector<Bytes>& sigs,
        const Bytes& msg_hash,
        PqAggregate* out) override;
    bool VerifyAggregate(
        const std::vector<Bytes>& pks,
        const Bytes& msg_hash,
        const PqAggregate& agg,
        uint32_t* signer_count) override;
};

}  // namespace pq

}  // namespace shardora
