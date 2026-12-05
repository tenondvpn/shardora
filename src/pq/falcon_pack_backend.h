#pragma once

#include "pq/pq_backend.h"

namespace shardora {

namespace pq {

// Falcon-512 individual signatures, "aggregated" by concatenation. No compression: the QC carries
// every signature and the verifier checks each one. It is correct and deterministic, but the QC
// grows linearly with the signer count. Real aggregation (Falcon+LaBRADOR, Lemur) plugs in behind
// the same PqBackend interface.
//
// Built only when SHARDORA_PQ_FALCON is defined; otherwise Create() returns nullptr.
class FalconPackBackend : public PqBackend {
public:
    static std::shared_ptr<PqBackend> Create();

    const char* Name() const override { return "falcon512-pack"; }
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
