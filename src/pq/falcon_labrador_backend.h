#pragma once

#include <cstddef>
#include <deque>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>

#include "pq/pq_backend.h"

namespace shardora {

namespace pq {

// Falcon-512 + LaBRADOR aggregate signature backend.
// Produces constant-size (~173 KB) aggregate proofs regardless of the number of signers
// (up to 1024 active signers, padded to a multiple of 16 with a fixed public dummy key).
//
// Thread-safety:
// - GenerateKeyPair / MakePublic / Sign / VerifyOne are lock-free and thread-safe.
// - Aggregate / VerifyAggregate serialize access to the underlying LaBRADOR global comkey
//   with an internal mutex and cache per-slot-count parameters and active-key commitments.
class FalconLabradorBackend : public PqBackend {
public:
    static const size_t kPublicKeySize = 897;
    static const size_t kSecretKeySize = 1281;
    static const size_t kSignatureSize = 2048;
    static const size_t kMaxSigners = 1024;

    static std::shared_ptr<PqBackend> Create(size_t max_slots = 64);

    explicit FalconLabradorBackend(size_t max_slots = 64) : max_slots_(max_slots) {}
    ~FalconLabradorBackend() override;

    const char* Name() const override { return "falcon-512-labrador"; }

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

private:
    static constexpr size_t kCommitCacheCap = 8;

    void* GetOrCreateParamsLocked(size_t slots);
    bool GetOrComputeCommitLocked(
        void* pp, size_t slots, const std::string& active_pks, size_t nreal, uint8_t* commit_out);

    size_t max_slots_{ 64 };
    std::mutex labrador_mu_;
    std::map<size_t, void*> params_cache_;
    std::unordered_map<std::string, std::string> commit_cache_;
    std::deque<std::string> commit_fifo_;
};

}  // namespace pq

}  // namespace shardora
