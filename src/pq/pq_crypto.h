#pragma once

#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "pq/pq_backend.h"
#include "pq/slot_table.h"

namespace shardora {

namespace pq {

static const char kPqSuiteName[] = "pq-slot-v1";

// Everything the consensus layer needs from the post-quantum scheme, with no dependency on the
// BLS types. One instance serves one sharding network. It is only ever called when
// PqSwitch::UseForElectHeight(elect_height) is true.
class PqCrypto {
public:
    PqCrypto(std::shared_ptr<PqBackend> backend, uint32_t quorum_numerator = 2, uint32_t quorum_denominator = 3)
        : backend_(std::move(backend)), q_num_(quorum_numerator), q_den_(quorum_denominator) {}

    // Local identity: position index in the slot table and the secret key for it.
    void SetLocal(uint32_t position, const Bytes& secret_key) {
        std::lock_guard<std::mutex> g(mu_);
        local_position_ = position;
        local_secret_ = secret_key;
    }

    void ClearLocal() {
        std::lock_guard<std::mutex> g(mu_);
        local_position_ = kNoPosition;
    }

    bool HasLocal() const {
        std::lock_guard<std::mutex> g(mu_);
        return local_position_ != kNoPosition && !local_secret_.empty();
    }

    // Called when no table exists yet (genesis members are loaded from the DB, not announced by an
    // election block). The callback builds the table for `elect_height`.
    void SetEnsureCallback(std::function<bool(uint64_t)> cb) {
        std::lock_guard<std::mutex> g(mu_);
        ensure_cb_ = std::move(cb);
    }

    // Optional lookup for a remote shard member's slot public key by node address
    // (used when slot keys differ from account keys, e.g. Falcon-512 + LaBRADOR).
    void SetKeyLookupCallback(std::function<bool(const std::string&, Bytes*)> cb) {
        std::lock_guard<std::mutex> g(mu_);
        key_lookup_cb_ = std::move(cb);
    }

    bool LookupSlotPublicKey(const std::string& node_id, Bytes* out) const {
        std::function<bool(const std::string&, Bytes*)> cb;
        {
            std::lock_guard<std::mutex> g(mu_);
            cb = key_lookup_cb_;
        }
        return cb ? cb(node_id, out) : false;
    }

    bool EnsureTable(uint64_t elect_height) {
        std::function<bool(uint64_t)> cb;
        {
            std::lock_guard<std::mutex> g(mu_);
            if (table_.size() > 0) {
                return true;
            }

            cb = ensure_cb_;
        }

        return cb ? cb(elect_height) : false;
    }

    // Replaces the table in force. Rejects tables that go back in epoch.
    bool SetSlotTable(const SlotTable& table);
    bool GetSlotTable(SlotTable* out) const;

    // Minimum signers for a valid QC at the table's size: floor(2n/3)+1 by default,
    // which equals common::GetSignerCount(n) only for n % 3 != 1, so it is stated explicitly here.
    uint32_t QuorumSize(uint32_t n) const;

    // Vote: signs the QC hash with the local key.
    bool SignVote(const Bytes& msg_hash, Bytes* sig);

    // Leader side: collects verified votes per (hash) and returns true once a quorum exists.
    enum AddResult { kAdded = 0, kDuplicate = 1, kInvalid = 2, kQuorum = 3 };
    AddResult AddVote(
        uint64_t slot_epoch, uint64_t view, const Bytes& msg_hash,
        uint32_t position, const Bytes& sig, PqAggregate* agg_out);

    // Verifies a QC aggregate for `msg_hash` against the table of `slot_epoch`.
    // Returns false when `slot_epoch` is newer than the table in force (the caller should retry
    // after the election block that creates it), and when the QC is below quorum.
    bool VerifyQc(uint64_t slot_epoch, const Bytes& msg_hash, const PqAggregate& agg, uint32_t* signers);

    // Verifies against an explicit key list (QCs of another shard, whose slot table this node
    // does not hold). Same quorum rule as VerifyQc.
    bool VerifyQcWithKeys(const std::vector<Bytes>& pks, const Bytes& msg_hash, const PqAggregate& agg);

    // Drops vote collections older than `view`.
    void PruneBefore(uint64_t view);

    // Placeholder stored in QcItem.sign_x so existing "has a signature" checks keep working.
    // It is a decimal string (several parsers expect digits only), derived from the proof.
    static std::string MakeSignXPlaceholder(const Bytes& suite, const PqAggregate& agg);

private:
    std::function<bool(uint64_t)> ensure_cb_;
    std::function<bool(const std::string&, Bytes*)> key_lookup_cb_;
    static const uint32_t kNoPosition = 0xFFFFFFFFu;

    struct Collection {
        uint64_t view{ 0 };
        std::map<uint32_t, Bytes> sigs;  // position -> signature (verified), ordered
    };

    std::shared_ptr<PqBackend> backend_;
    uint32_t q_num_;
    uint32_t q_den_;
    mutable std::mutex mu_;
    SlotTable table_;
    uint32_t local_position_{ kNoPosition };
    Bytes local_secret_;
    std::map<Bytes, Collection> collections_;
};

}  // namespace pq

}  // namespace shardora
