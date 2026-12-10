#include "pq/pq_manager.h"

#include <map>
#include <set>

#include "common/log.h"
#include "protos/prefix_db.h"
#include "security/security.h"

namespace shardora {

namespace pq {

bool PqManager::Load() {
    if (prefix_db_ == nullptr) {
        return false;
    }

    // Reload persisted local slot key (e.g. Falcon-512 key created by genesis or EnsureLocalKey)
    // before binding to the slot table.
    if (security_ != nullptr) {
        std::lock_guard<std::mutex> g(mu_);
        if (local_secret_.empty()) {
            uint64_t saved_epoch = 0;
            Bytes saved_secret;
            if (prefix_db_->GetPqSecretKey(security_, sharding_id_, &saved_epoch, &saved_secret) &&
                    !saved_secret.empty()) {
                local_epoch_ = saved_epoch;
                local_secret_ = std::move(saved_secret);
                local_public_.clear();
                if (backend_ != nullptr) {
                    backend_->MakePublic(local_secret_, &local_public_);
                }
            }
        }
    }

    std::string data;
    if (!prefix_db_->GetPqSlotTable(sharding_id_, &data)) {
        return false;
    }

    SlotTable table;
    if (!table.Deserialize(data) || !crypto_->SetSlotTable(table)) {
        return false;
    }

    BindLocalPosition(table);
    return true;
}

bool PqManager::Persist(const SlotTable& table) {
    if (prefix_db_ == nullptr) {
        return true;
    }

    prefix_db_->SavePqSlotTable(sharding_id_, table.Serialize());
    return true;
}

void PqManager::BindLocalPosition(const SlotTable& table) {
    if (security_ == nullptr) {
        return;
    }

    const std::string me = security_->GetAddress();
    Bytes secret;
    Bytes pub;
    {
        std::lock_guard<std::mutex> g(mu_);
        secret = local_secret_;
        pub = local_public_;
    }

    if (pub.empty() && !secret.empty() && backend_ != nullptr) {
        backend_->MakePublic(secret, &pub);
    }

    for (uint32_t i = 0; i < table.size(); ++i) {
        // The position only counts as ours when the key registered there is the one we hold;
        // otherwise signing would produce votes the table rejects.
        if (table.at(i).node_id == me && !secret.empty() && table.at(i).public_key == pub) {
            crypto_->SetLocal(i, secret);
            return;
        }
    }

    // This node holds no position in this table (not yet admitted, or rotated out).
    crypto_->ClearLocal();
}

// The slot key of this node is its account key (secret key || public key of the ML-DSA account).
void PqManager::UseAccountKey() {
    if (security_ == nullptr) {
        return;
    }

    auto raw = security_->GetPrikey();
    std::lock_guard<std::mutex> g(mu_);
    local_secret_.assign(raw.first, raw.second);
    local_public_ = security_->GetPublicKey();
}

bool PqManager::EnsureLocalKey(uint64_t slot_epoch, Bytes* public_key) {
    if (backend_ == nullptr) {
        return false;
    }

    std::lock_guard<std::mutex> g(mu_);
    // A key generated for an earlier slot epoch stays valid as long as the position it holds was
    // not rotated; a new key is only generated when this node has none, or when it is joining.
    if (!local_secret_.empty() && local_public_.empty()) {
        // Key reloaded from disk: only the secret key is stored.
        if (!backend_->MakePublic(local_secret_, &local_public_)) {
            return false;
        }
    }

    if (local_secret_.empty()) {
        PqKeyPair kp;
        if (!backend_->GenerateKeyPair(&kp)) {
            return false;
        }

        local_secret_ = kp.secret_key;
        local_public_ = kp.public_key;
        local_epoch_ = slot_epoch;
        if (prefix_db_ != nullptr && security_ != nullptr) {
            prefix_db_->SavePqSecretKey(security_, sharding_id_, slot_epoch, local_secret_);
        }
    }

    if (public_key != nullptr) {
        *public_key = local_public_;
    }

    return !local_public_.empty();
}

bool PqManager::OnElection(
        uint64_t elect_height,
        const std::vector<std::string>& member_ids,
        const std::vector<std::pair<std::string, Bytes>>& announced_keys,
        const std::string& seed,
        uint32_t ratio_permille) {
    if (member_ids.empty()) {
        return false;
    }

    std::map<std::string, Bytes> keys;
    for (const auto& kv : announced_keys) {
        if (!kv.second.empty()) {
            keys[kv.first] = kv.second;
        }
    }

    SlotTable table;
    const bool have_table = crypto_->GetSlotTable(&table);
    if (!have_table) {
        // Genesis: every position needs a key. A member that has not announced one cannot
        // take part, so genesis is only created when all keys are present.
        std::vector<Bytes> pks;
        for (const auto& id : member_ids) {
            auto it = keys.find(id);
            if (it == keys.end()) {
                return false;
            }

            pks.push_back(it->second);
        }

        if (!table.InitGenesis(elect_height, member_ids, pks) || !crypto_->SetSlotTable(table)) {
            return false;
        }

        Persist(table);
        BindLocalPosition(table);
        return true;
    }

    if (elect_height <= table.epoch()) {
        return false;  // already handled this election
    }

    // Rotation: positions whose current owner is no longer a member, or whose owner has left,
    // are retired first; the remaining quota is chosen from the seed.
    std::set<std::string> now_members(member_ids.begin(), member_ids.end());
    std::vector<uint32_t> prefer;
    for (uint32_t i = 0; i < table.size(); ++i) {
        if (now_members.count(table.at(i).node_id) == 0) {
            prefer.push_back(i);
        }
    }

    std::set<std::string> owners;
    for (uint32_t i = 0; i < table.size(); ++i) {
        owners.insert(table.at(i).node_id);
    }

    // Candidates to take over positions: members that own no position yet and announced a key.
    std::vector<std::pair<std::string, Bytes>> candidates;
    for (const auto& id : member_ids) {
        if (owners.count(id) == 0) {
            auto it = keys.find(id);
            if (it != keys.end()) {
                candidates.push_back(*it);
            }
        }
    }

    auto retired = table.SelectRetired(elect_height, seed, ratio_permille, prefer);
    SHARDORA_DEBUG("pq rotation: elect height %lu, positions %u, owners %u, candidates %u, "
        "retire quota %u, offline preferred %u",
        elect_height, (unsigned)table.size(), (unsigned)owners.size(),
        (unsigned)candidates.size(), (unsigned)retired.size(), (unsigned)prefer.size());
    if (retired.size() > candidates.size()) {
        retired.resize(candidates.size());
    }

    if (retired.empty()) {
        return false;
    }

    std::vector<std::string> new_ids;
    std::vector<Bytes> new_keys;
    for (size_t i = 0; i < retired.size(); ++i) {
        new_ids.push_back(candidates[i].first);
        new_keys.push_back(candidates[i].second);
    }

    SlotTable next = table;
    if (!next.ApplyRotation(elect_height, retired, new_ids, new_keys) ||
            !crypto_->SetSlotTable(next)) {
        return false;
    }

    Persist(next);
    BindLocalPosition(next);
    return true;
}

}  // namespace pq

}  // namespace shardora
