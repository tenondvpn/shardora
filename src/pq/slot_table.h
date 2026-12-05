#pragma once

#include <cstdint>
#include <map>
#include <string>
#include <vector>

#include "pq/pq_backend.h"

namespace shardora {

namespace pq {

// One verification key per consensus position, versioned by epoch.
// Position i keeps the same index across epochs until it is rotated out, so a QC bitmap
// stays meaningful.
struct Slot {
    std::string node_id;          // member address that owns this position
    Bytes public_key;
    uint64_t since_epoch{ 0 };    // epoch in which this key became valid
};

class SlotTable {
public:
    SlotTable() = default;

    // Genesis: one initial key per position. Returns false on size mismatch.
    bool InitGenesis(uint64_t epoch, const std::vector<std::string>& node_ids, const std::vector<Bytes>& public_keys);

    uint64_t epoch() const { return epoch_; }
    uint32_t size() const { return (uint32_t)slots_.size(); }
    const Slot& at(uint32_t idx) const { return slots_[idx]; }
    std::vector<Bytes> PublicKeys() const;

    // Position held by `node_id`, if any. A vote carries the voter's election member index; the
    // QC bitmap is over table positions, and the two differ once positions have been rotated.
    bool FindPosition(const std::string& node_id, uint32_t* position) const {
        for (uint32_t i = 0; i < slots_.size(); ++i) {
            if (slots_[i].node_id == node_id) {
                *position = i;
                return true;
            }
        }

        return false;
    }

    // Deterministic choice of positions to retire in `next_epoch`, from a shared seed (for example
    // the time-block vss random). ratio_permille is 100 for 10%. `live` marks positions that must
    // not be chosen (for example positions already known to be offline are preferred victims, so
    // the caller can pass them in `prefer`).
    std::vector<uint32_t> SelectRetired(
        uint64_t next_epoch,
        const std::string& seed,
        uint32_t ratio_permille,
        const std::vector<uint32_t>& prefer) const;

    // Apply a rotation: each retired position is taken over by a new member with a new key.
    // All retired indexes must be distinct and < size(); new_* have the same length.
    // On success the table moves to next_epoch and the old keys are no longer valid.
    bool ApplyRotation(
        uint64_t next_epoch,
        const std::vector<uint32_t>& retired,
        const std::vector<std::string>& new_node_ids,
        const std::vector<Bytes>& new_public_keys);

    // Digest of the whole table; QCs and rotation records bind to it.
    std::string Digest() const;

    // A key is current at `epoch` only if its position was not rewritten after it.
    bool IsKeyValidAt(uint32_t idx, const Bytes& public_key) const {
        return idx < slots_.size() && slots_[idx].public_key == public_key;
    }

    // Epoch history is kept so signatures of earlier epochs can still be checked.
    const std::map<uint64_t, std::vector<Slot>>& history() const { return history_; }
    const std::vector<Slot>* SlotsAtEpoch(uint64_t epoch) const;

    std::string Serialize() const;
    bool Deserialize(const std::string& data);

private:
    uint64_t epoch_{ 0 };
    std::vector<Slot> slots_;
    std::map<uint64_t, std::vector<Slot>> history_;
};

}  // namespace pq

}  // namespace shardora
