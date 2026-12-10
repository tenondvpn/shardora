#include "pq/falcon_labrador_backend.h"

#include <cstring>
#include <vector>

#include "pq/falcon_labrador_c.h"

namespace shardora {

namespace pq {

static_assert(kFalcon512PublicKeySize == FL_PK_LEN, "Falcon-512 public key size mismatch");
static_assert(FalconLabradorBackend::kPublicKeySize == FL_PK_LEN, "pk size mismatch");
static_assert(FalconLabradorBackend::kSecretKeySize == FL_SK_LEN, "sk size mismatch");
static_assert(FalconLabradorBackend::kSignatureSize == FL_SIG_LEN, "sig size mismatch");
static_assert(FalconLabradorBackend::kMaxSigners == FL_MAX_SLOTS, "max signers mismatch");

namespace {

bool ExtractSeed(const Bytes& msg_hash, uint8_t seed[FL_SEED_LEN]) {
    if (msg_hash.empty()) {
        return false;
    }
    std::memset(seed, 0, FL_SEED_LEN);
    const size_t n = msg_hash.size() < FL_SEED_LEN ? msg_hash.size() : FL_SEED_LEN;
    std::memcpy(seed, msg_hash.data(), n);
    return true;
}

size_t PaddedSlots(size_t nreal) {
    if (nreal == 0) {
        return 0;
    }
    return ((nreal + 15) / 16) * 16;
}

}  // namespace

std::shared_ptr<PqBackend> FalconLabradorBackend::Create(size_t max_slots) {
    if (max_slots == 0 || (max_slots % 16) != 0 || max_slots > FL_MAX_SLOTS) {
        return nullptr;
    }
    auto be = std::make_shared<FalconLabradorBackend>(max_slots);
    {
        std::lock_guard<std::mutex> g(be->labrador_mu_);
        if (fl_ensure_comkey(max_slots) != 0) {
            return nullptr;
        }
    }
    return be;
}

FalconLabradorBackend::~FalconLabradorBackend() {
    std::lock_guard<std::mutex> g(labrador_mu_);
    for (auto& kv : params_cache_) {
        fl_params_destroy(kv.second);
    }
    params_cache_.clear();
}

void* FalconLabradorBackend::GetOrCreateParamsLocked(size_t slots) {
    auto it = params_cache_.find(slots);
    if (it != params_cache_.end()) {
        return it->second;
    }
    void* pp = nullptr;
    if (fl_params_create(&pp, slots) != 0) {
        return nullptr;
    }
    params_cache_[slots] = pp;
    return pp;
}

bool FalconLabradorBackend::GetOrComputeCommitLocked(
        void* pp, size_t slots, const std::string& active_pks, size_t nreal, uint8_t* commit_out) {
    auto it = commit_cache_.find(active_pks);
    if (it != commit_cache_.end()) {
        std::memcpy(commit_out, it->second.data(), FL_COMMIT_LEN);
        return true;
    }

    std::string commit(FL_COMMIT_LEN, '\0');
    if (fl_commit_pks(
            pp, slots,
            reinterpret_cast<uint8_t*>(&commit[0]),
            reinterpret_cast<const uint8_t*>(active_pks.data()),
            nreal) != 0) {
        return false;
    }

    if (commit_fifo_.size() >= kCommitCacheCap) {
        commit_cache_.erase(commit_fifo_.front());
        commit_fifo_.pop_front();
    }
    commit_fifo_.push_back(active_pks);
    commit_cache_.emplace(active_pks, commit);
    std::memcpy(commit_out, commit.data(), FL_COMMIT_LEN);
    return true;
}

// secret_key layout: sk (1281 bytes) || pk (897 bytes), matching MlDsaBackend so MakePublic is O(1).
bool FalconLabradorBackend::GenerateKeyPair(PqKeyPair* kp) {
    if (kp == nullptr) {
        return false;
    }
    std::string sk(kSecretKeySize, '\0');
    std::string pk(kPublicKeySize, '\0');
    if (fl_keygen(
            reinterpret_cast<uint8_t*>(&sk[0]),
            reinterpret_cast<uint8_t*>(&pk[0])) != 0) {
        return false;
    }
    kp->public_key = pk;
    kp->secret_key = sk + pk;
    return true;
}

bool FalconLabradorBackend::MakePublic(const Bytes& secret_key, Bytes* public_key) {
    if (public_key == nullptr || secret_key.size() != kSecretKeySize + kPublicKeySize) {
        return false;
    }
    *public_key = secret_key.substr(kSecretKeySize);
    return true;
}

bool FalconLabradorBackend::Sign(const Bytes& secret_key, const Bytes& msg_hash, Bytes* sig_out) {
    if (sig_out == nullptr || secret_key.size() != kSecretKeySize + kPublicKeySize) {
        return false;
    }
    uint8_t seed[FL_SEED_LEN];
    if (!ExtractSeed(msg_hash, seed)) {
        return false;
    }
    std::string out(kSignatureSize, '\0');
    if (fl_sign(
            reinterpret_cast<uint8_t*>(&out[0]),
            reinterpret_cast<const uint8_t*>(secret_key.data()),
            seed) != 0) {
        return false;
    }
    *sig_out = std::move(out);
    return true;
}

bool FalconLabradorBackend::VerifyOne(
        const Bytes& public_key, const Bytes& msg_hash, const Bytes& sig_in) {
    if (public_key.size() != kPublicKeySize || sig_in.size() != kSignatureSize) {
        return false;
    }
    uint8_t seed[FL_SEED_LEN];
    if (!ExtractSeed(msg_hash, seed)) {
        return false;
    }
    return fl_verify_one(
        reinterpret_cast<const uint8_t*>(public_key.data()),
        reinterpret_cast<const uint8_t*>(sig_in.data()),
        seed) == 1;
}

bool FalconLabradorBackend::Aggregate(
        const std::vector<Bytes>& pks,
        const std::vector<uint32_t>& signers,
        const std::vector<Bytes>& sigs,
        const Bytes& msg_hash,
        PqAggregate* out) {
    if (out == nullptr || pks.empty() || signers.empty() ||
            signers.size() != sigs.size() || signers.size() > max_slots_) {
        return false;
    }

    uint8_t seed[FL_SEED_LEN];
    if (!ExtractSeed(msg_hash, seed)) {
        return false;
    }

    const size_t nreal = signers.size();
    std::string active_pks;
    std::string active_sigs;
    active_pks.reserve(nreal * kPublicKeySize);
    active_sigs.reserve(nreal * kSignatureSize);

    for (size_t i = 0; i < nreal; ++i) {
        if (signers[i] >= pks.size() || (i > 0 && signers[i] <= signers[i - 1])) {
            return false;
        }
        if (pks[signers[i]].size() != kPublicKeySize || sigs[i].size() != kSignatureSize) {
            return false;
        }
        active_pks.append(pks[signers[i]]);
        active_sigs.append(sigs[i]);
    }

    const size_t slots = PaddedSlots(nreal);
    std::string proof(FL_PROOF_MAX, '\0');
    size_t proof_len = 0;

    {
        std::lock_guard<std::mutex> g(labrador_mu_);
        if (fl_ensure_comkey(max_slots_) != 0) {
            return false;
        }
        void* pp = GetOrCreateParamsLocked(slots);
        if (pp == nullptr) {
            return false;
        }
        if (fl_prove(
                pp, slots,
                reinterpret_cast<uint8_t*>(&proof[0]), &proof_len, proof.size(),
                seed,
                reinterpret_cast<const uint8_t*>(active_pks.data()),
                reinterpret_cast<const uint8_t*>(active_sigs.data()),
                nreal) != 0) {
            return false;
        }
    }

    proof.resize(proof_len);
    out->signer_bitmap.assign((pks.size() + 7) / 8, 0);
    for (uint32_t idx : signers) {
        out->signer_bitmap[idx / 8] |= static_cast<uint8_t>(1u << (idx % 8));
    }
    out->proof = std::move(proof);
    return true;
}

bool FalconLabradorBackend::VerifyAggregate(
        const std::vector<Bytes>& pks,
        const Bytes& msg_hash,
        const PqAggregate& agg,
        uint32_t* signer_count) {
    if (pks.empty() || agg.signer_bitmap.size() != (pks.size() + 7) / 8 || agg.proof.empty()) {
        return false;
    }

    // Trailing unused bits in the bitmap must be zero so encodings are unique.
    const size_t tail = pks.size() % 8;
    if (tail != 0 && (agg.signer_bitmap.back() >> tail) != 0) {
        return false;
    }

    uint8_t seed[FL_SEED_LEN];
    if (!ExtractSeed(msg_hash, seed)) {
        return false;
    }

    std::string active_pks;
    uint32_t count = 0;
    for (size_t i = 0; i < pks.size(); ++i) {
        if (!(agg.signer_bitmap[i / 8] & (1u << (i % 8)))) {
            continue;
        }
        if (pks[i].size() != kPublicKeySize) {
            return false;
        }
        active_pks.append(pks[i]);
        ++count;
    }

    if (count == 0 || count > max_slots_) {
        return false;
    }

    const size_t slots = PaddedSlots(count);
    int vfy = 0;
    {
        std::lock_guard<std::mutex> g(labrador_mu_);
        if (fl_ensure_comkey(max_slots_) != 0) {
            return false;
        }
        void* pp = GetOrCreateParamsLocked(slots);
        if (pp == nullptr) {
            return false;
        }
        uint8_t commit[FL_COMMIT_LEN];
        if (!GetOrComputeCommitLocked(pp, slots, active_pks, count, commit)) {
            return false;
        }
        vfy = fl_verify(
            pp, slots, seed, commit,
            reinterpret_cast<const uint8_t*>(agg.proof.data()), agg.proof.size());
    }

    if (vfy != 1) {
        return false;
    }

    if (signer_count != nullptr) {
        *signer_count = count;
    }
    return true;
}

}  // namespace pq

}  // namespace shardora
