#include "pq/pq_crypto.h"

#include <algorithm>

#include "bls/lattice/shake256.h"

namespace shardora {

namespace pq {

bool PqCrypto::SetSlotTable(const SlotTable& table) {
    if (table.size() == 0) {
        return false;
    }

    std::lock_guard<std::mutex> g(mu_);
    if (table_.size() != 0 && table.epoch() < table_.epoch()) {
        return false;
    }

    table_ = table;
    return true;
}

bool PqCrypto::GetSlotTable(SlotTable* out) const {
    std::lock_guard<std::mutex> g(mu_);
    if (table_.size() == 0) {
        return false;
    }

    *out = table_;
    return true;
}

uint32_t PqCrypto::QuorumSize(uint32_t n) const {
    if (n == 0 || q_den_ == 0) {
        return 0;
    }

    // Smallest t such that two quorums of size t out of n always share an honest member when
    // up to floor((n-1)/3) members are faulty: t = n - floor((n-1)/3).
    // For the default 2/3 ratio this is the usual 2f+1 with f = floor((n-1)/3).
    if (q_num_ == 2 && q_den_ == 3) {
        return n - (n - 1) / 3;
    }

    return (uint32_t)(((uint64_t)n * q_num_ + q_den_ - 1) / q_den_);
}

bool PqCrypto::SignVote(const Bytes& msg_hash, Bytes* sig) {
    Bytes secret;
    {
        std::lock_guard<std::mutex> g(mu_);
        if (local_position_ == kNoPosition || local_secret_.empty() || backend_ == nullptr) {
            return false;
        }

        secret = local_secret_;
    }

    return backend_->Sign(secret, msg_hash, sig);
}

PqCrypto::AddResult PqCrypto::AddVote(
        uint64_t slot_epoch,
        uint64_t view,
        const Bytes& msg_hash,
        uint32_t position,
        const Bytes& sig,
        PqAggregate* agg_out) {
    if (backend_ == nullptr) {
        return kInvalid;
    }

    std::vector<Bytes> pks;
    uint32_t n = 0;
    {
        std::lock_guard<std::mutex> g(mu_);
        if (table_.size() == 0 || slot_epoch != table_.epoch() || position >= table_.size()) {
            return kInvalid;
        }

        auto it = collections_.find(msg_hash);
        if (it != collections_.end() && it->second.sigs.count(position) > 0) {
            return kDuplicate;
        }

        n = table_.size();
        pks = table_.PublicKeys();
    }

    // Verify outside the lock; it is the expensive part.
    if (!backend_->VerifyOne(pks[position], msg_hash, sig)) {
        return kInvalid;
    }

    std::vector<uint32_t> signers;
    std::vector<Bytes> sigs;
    {
        std::lock_guard<std::mutex> g(mu_);
        // The table may have changed while verifying.
        if (table_.size() == 0 || slot_epoch != table_.epoch()) {
            return kInvalid;
        }

        auto& c = collections_[msg_hash];
        c.view = view;
        if (!c.sigs.emplace(position, sig).second) {
            return kDuplicate;
        }

        if (c.sigs.size() < QuorumSize(n)) {
            return kAdded;
        }

        for (const auto& kv : c.sigs) {
            signers.push_back(kv.first);
            sigs.push_back(kv.second);
        }
    }

    PqAggregate agg;
    if (!backend_->Aggregate(pks, signers, sigs, msg_hash, &agg)) {
        return kInvalid;
    }

    if (agg_out != nullptr) {
        *agg_out = std::move(agg);
    }

    return kQuorum;
}

bool PqCrypto::VerifyQc(
        uint64_t slot_epoch, const Bytes& msg_hash, const PqAggregate& agg, uint32_t* signers) {
    if (backend_ == nullptr) {
        return false;
    }

    std::vector<Bytes> pks;
    {
        std::lock_guard<std::mutex> g(mu_);
        // A QC that names an epoch newer than anything this node has seen cannot be checked:
        // falling back to an older table would judge it against keys that may have been rotated.
        // The caller must wait for the election block that creates that epoch.
        if (table_.size() == 0 || slot_epoch > table_.epoch()) {
            return false;
        }

        const std::vector<Slot>* slots = table_.SlotsAtEpoch(slot_epoch);
        if (slots == nullptr || slots->empty()) {
            return false;
        }

        pks.reserve(slots->size());
        for (const auto& s : *slots) {
            pks.push_back(s.public_key);
        }
    }

    uint32_t count = 0;
    if (!backend_->VerifyAggregate(pks, msg_hash, agg, &count)) {
        return false;
    }

    if (count < QuorumSize((uint32_t)pks.size())) {
        return false;
    }

    if (signers != nullptr) {
        *signers = count;
    }

    return true;
}

bool PqCrypto::VerifyQcWithKeys(
        const std::vector<Bytes>& pks, const Bytes& msg_hash, const PqAggregate& agg) {
    uint32_t count = 0;
    if (backend_ == nullptr || pks.empty() || !backend_->VerifyAggregate(pks, msg_hash, agg, &count)) {
        return false;
    }

    return count >= QuorumSize((uint32_t)pks.size());
}

void PqCrypto::PruneBefore(uint64_t view) {
    std::lock_guard<std::mutex> g(mu_);
    for (auto it = collections_.begin(); it != collections_.end();) {
        if (it->second.view < view) {
            it = collections_.erase(it);
        } else {
            ++it;
        }
    }
}

std::string PqCrypto::MakeSignXPlaceholder(const Bytes& suite, const PqAggregate& agg) {
    bls::lattice::Shake256 h;
    h.Absorb("shardora-pq-signx", 17);
    h.AbsorbU64(suite.size());
    h.Absorb(suite.data(), suite.size());
    h.AbsorbU64(agg.signer_bitmap.size());
    h.Absorb(agg.signer_bitmap.data(), agg.signer_bitmap.size());
    h.AbsorbU64(agg.proof.size());
    h.Absorb(agg.proof.data(), agg.proof.size());
    h.Finalize();
    uint64_t a = h.SqueezeU64();
    uint64_t b = h.SqueezeU64();
    // Always non-empty and digits only; "1" prefix keeps it from being "0".
    return "1" + std::to_string(a) + std::to_string(b);
}

}  // namespace pq

}  // namespace shardora
