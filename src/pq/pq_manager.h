#pragma once

#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "pq/pq_backend.h"
#include "pq/pq_crypto.h"
#include "pq/pq_switch.h"
#include "pq/slot_table.h"

namespace shardora {

namespace protos {
class PrefixDb;
}  // namespace protos

namespace security {
class Security;
}  // namespace security

namespace pq {

// Owns the post-quantum slot table lifecycle for one node: genesis, per-epoch rotation, and the
// persistence of the table and the local secret key. Does nothing when the switch is off.
//
// Genesis and rotation are driven by data every node derives identically:
//   - the member list of an election block (positions are the member indexes), and
//   - a shared seed (the time block's vss_random).
// New public keys are announced by the new members themselves (see AnnounceKey/OnKeyAnnounced);
// until a position's new key has been announced, the position keeps its previous key.
class PqManager {
public:
    PqManager(
        std::shared_ptr<PqBackend> backend,
        std::shared_ptr<PqCrypto> crypto,
        std::shared_ptr<protos::PrefixDb> prefix_db,
        std::shared_ptr<security::Security> security,
        uint32_t sharding_id)
        : backend_(std::move(backend)), crypto_(std::move(crypto)),
          prefix_db_(std::move(prefix_db)), security_(std::move(security)),
          sharding_id_(sharding_id) {}

    // Loads a persisted table and local key. Safe to call before the first election block.
    bool Load();

    // Called when a new election block fixes the member list of `elect_height`.
    //  - First call (no table): genesis, one position per member, keys from `announced_keys`.
    //  - Later calls: rotate `ratio_permille`/1000 of the positions, chosen from `seed`, and take
    //    the replacement members' keys from `announced_keys`.
    // `member_ids[i]` is the address at position i for this election; `announced_keys` maps a
    // member address to the PQ public key it announced. Members without an announced key keep the
    // old key at their position and are retired first in the next rotation.
    // Returns true when the table changed.
    bool OnElection(
        uint64_t elect_height,
        const std::vector<std::string>& member_ids,
        const std::vector<std::pair<std::string, Bytes>>& announced_keys,
        const std::string& seed,
        uint32_t ratio_permille);

    // This node's own key: generated once per slot epoch it takes part in.
    bool EnsureLocalKey(uint64_t slot_epoch, Bytes* public_key);

    std::shared_ptr<PqCrypto> crypto() const { return crypto_; }

private:
    bool Persist(const SlotTable& table);
    void BindLocalPosition(const SlotTable& table);

    std::shared_ptr<PqBackend> backend_;
    std::shared_ptr<PqCrypto> crypto_;
    std::shared_ptr<protos::PrefixDb> prefix_db_;
    std::shared_ptr<security::Security> security_;
    uint32_t sharding_id_;
    std::mutex mu_;
    Bytes local_secret_;
    Bytes local_public_;
    uint64_t local_epoch_{ 0 };
};

}  // namespace pq

}  // namespace shardora
