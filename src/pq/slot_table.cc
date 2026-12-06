#include "pq/slot_table.h"

#include <algorithm>
#include <cstring>

#include "bls/lattice/shake256.h"

namespace shardora {

namespace pq {

namespace {

using bls::lattice::Shake256;

void PutU32(std::string* out, uint32_t v) {
    out->append(reinterpret_cast<const char*>(&v), sizeof(v));
}

void PutU64(std::string* out, uint64_t v) {
    out->append(reinterpret_cast<const char*>(&v), sizeof(v));
}

void PutStr(std::string* out, const std::string& s) {
    PutU32(out, (uint32_t)s.size());
    out->append(s);
}

struct Reader {
    const std::string& d;
    size_t pos{ 0 };
    bool ok{ true };

    explicit Reader(const std::string& data) : d(data) {}

    uint32_t U32() {
        uint32_t v = 0;
        if (pos + sizeof(v) > d.size()) { ok = false; return 0; }
        memcpy(&v, d.data() + pos, sizeof(v));
        pos += sizeof(v);
        return v;
    }

    uint64_t U64() {
        uint64_t v = 0;
        if (pos + sizeof(v) > d.size()) { ok = false; return 0; }
        memcpy(&v, d.data() + pos, sizeof(v));
        pos += sizeof(v);
        return v;
    }

    std::string Str() {
        uint32_t n = U32();
        if (!ok || pos + n > d.size()) { ok = false; return std::string(); }
        std::string s = d.substr(pos, n);
        pos += n;
        return s;
    }
};

}  // namespace

bool SlotTable::InitGenesis(
        uint64_t epoch,
        const std::vector<std::string>& node_ids,
        const std::vector<Bytes>& public_keys) {
    if (node_ids.empty() || node_ids.size() != public_keys.size()) {
        return false;
    }

    slots_.clear();
    history_.clear();
    for (size_t i = 0; i < node_ids.size(); ++i) {
        if (public_keys[i].empty()) {
            slots_.clear();
            return false;
        }

        Slot s;
        s.node_id = node_ids[i];
        s.public_key = public_keys[i];
        s.since_epoch = epoch;
        slots_.push_back(std::move(s));
    }

    epoch_ = epoch;
    history_[epoch_] = slots_;
    return true;
}

std::vector<Bytes> SlotTable::PublicKeys() const {
    std::vector<Bytes> pks;
    pks.reserve(slots_.size());
    for (const auto& s : slots_) {
        pks.push_back(s.public_key);
    }

    return pks;
}

std::vector<uint32_t> SlotTable::SelectRetired(
        uint64_t next_epoch,
        const std::string& seed,
        uint32_t ratio_permille,
        const std::vector<uint32_t>& prefer) const {
    const uint32_t n = size();
    if (n == 0 || ratio_permille == 0) {
        return {};
    }

    uint32_t want = (uint32_t)((uint64_t)n * ratio_permille / 1000);
    if (want == 0) {
        want = 1;
    }

    if (want > n) {
        want = n;
    }

    std::vector<bool> taken(n, false);
    std::vector<uint32_t> result;
    // Offline positions are retired first, in index order, so every node derives the same set.
    std::vector<uint32_t> pref(prefer);
    std::sort(pref.begin(), pref.end());
    pref.erase(std::unique(pref.begin(), pref.end()), pref.end());
    for (uint32_t idx : pref) {
        if (result.size() >= want) {
            break;
        }

        if (idx < n && !taken[idx]) {
            taken[idx] = true;
            result.push_back(idx);
        }
    }

    // Remaining picks: seeded Fisher-Yates over the untaken positions.
    std::vector<uint32_t> rest;
    rest.reserve(n);
    for (uint32_t i = 0; i < n; ++i) {
        if (!taken[i]) {
            rest.push_back(i);
        }
    }

    Shake256 rng;
    rng.Absorb("shardora-pq-rotate", 18);
    rng.AbsorbU64(next_epoch);
    rng.AbsorbU64(seed.size());
    rng.Absorb(seed.data(), seed.size());
    rng.Finalize();
    for (size_t i = rest.size(); i > 1 && result.size() < want; --i) {
        // Unbiased index in [0, i): rejection sampling on 64-bit draws.
        const uint64_t lim = UINT64_MAX - UINT64_MAX % i;
        uint64_t v;
        do {
            v = rng.SqueezeU64();
        } while (v >= lim);
        std::swap(rest[i - 1], rest[v % i]);
        result.push_back(rest[i - 1]);
    }

    if (result.size() < want && !rest.empty() && result.size() < want) {
        // Only reachable when one candidate is left.
        result.push_back(rest[0]);
    }

    std::sort(result.begin(), result.end());
    result.erase(std::unique(result.begin(), result.end()), result.end());
    return result;
}

bool SlotTable::ApplyRotation(
        uint64_t next_epoch,
        const std::vector<uint32_t>& retired,
        const std::vector<std::string>& new_node_ids,
        const std::vector<Bytes>& new_public_keys) {
    if (slots_.empty() || next_epoch <= epoch_) {
        return false;
    }

    if (retired.size() != new_node_ids.size() || retired.size() != new_public_keys.size()) {
        return false;
    }

    std::vector<bool> seen(slots_.size(), false);
    for (size_t i = 0; i < retired.size(); ++i) {
        if (retired[i] >= slots_.size() || seen[retired[i]] || new_public_keys[i].empty()) {
            return false;
        }

        seen[retired[i]] = true;
        // A replacement must bring a key that is not already in use anywhere in the table.
        for (const auto& s : slots_) {
            if (s.public_key == new_public_keys[i]) {
                return false;
            }
        }
    }

    // New keys must also be distinct from each other.
    for (size_t i = 0; i < new_public_keys.size(); ++i) {
        for (size_t j = i + 1; j < new_public_keys.size(); ++j) {
            if (new_public_keys[i] == new_public_keys[j]) {
                return false;
            }
        }
    }

    for (size_t i = 0; i < retired.size(); ++i) {
        Slot& s = slots_[retired[i]];
        s.node_id = new_node_ids[i];
        s.public_key = new_public_keys[i];
        s.since_epoch = next_epoch;
    }

    epoch_ = next_epoch;
    history_[epoch_] = slots_;
    return true;
}

const std::vector<Slot>* SlotTable::SlotsAtEpoch(uint64_t epoch) const {
    // The table in force at `epoch` is the latest snapshot taken at or before it.
    auto it = history_.upper_bound(epoch);
    if (it == history_.begin()) {
        // Only the genesis QCs predate the first snapshot; they are signed by the genesis members.
        return history_.empty() ? nullptr : &history_.begin()->second;
    }

    --it;
    return &it->second;
}

std::string SlotTable::Digest() const {
    Shake256 h;
    h.Absorb("shardora-pq-slots", 17);
    h.AbsorbU64(epoch_);
    h.AbsorbU64(slots_.size());
    for (const auto& s : slots_) {
        h.AbsorbU64(s.node_id.size());
        h.Absorb(s.node_id.data(), s.node_id.size());
        h.AbsorbU64(s.public_key.size());
        h.Absorb(s.public_key.data(), s.public_key.size());
        h.AbsorbU64(s.since_epoch);
    }

    h.Finalize();
    char out[32];
    h.Squeeze(out, sizeof(out));
    return std::string(out, sizeof(out));
}

std::string SlotTable::Serialize() const {
    std::string out;
    PutU32(&out, 1);  // format version
    PutU64(&out, epoch_);
    PutU32(&out, (uint32_t)history_.size());
    for (const auto& kv : history_) {
        PutU64(&out, kv.first);
        PutU32(&out, (uint32_t)kv.second.size());
        for (const auto& s : kv.second) {
            PutStr(&out, s.node_id);
            PutStr(&out, s.public_key);
            PutU64(&out, s.since_epoch);
        }
    }

    return out;
}

bool SlotTable::Deserialize(const std::string& data) {
    Reader r(data);
    if (r.U32() != 1) {
        return false;
    }

    uint64_t epoch = r.U64();
    uint32_t hist_n = r.U32();
    if (!r.ok || hist_n == 0 || hist_n > (1u << 20)) {
        return false;
    }

    std::map<uint64_t, std::vector<Slot>> history;
    for (uint32_t h = 0; h < hist_n; ++h) {
        uint64_t e = r.U64();
        uint32_t cnt = r.U32();
        if (!r.ok || cnt == 0 || cnt > (1u << 20)) {
            return false;
        }

        std::vector<Slot> v;
        v.reserve(cnt);
        for (uint32_t i = 0; i < cnt; ++i) {
            Slot s;
            s.node_id = r.Str();
            s.public_key = r.Str();
            s.since_epoch = r.U64();
            if (!r.ok) {
                return false;
            }

            v.push_back(std::move(s));
        }

        history[e] = std::move(v);
    }

    auto cur = history.find(epoch);
    if (!r.ok || r.pos != data.size() || cur == history.end()) {
        return false;
    }

    epoch_ = epoch;
    slots_ = cur->second;
    history_ = std::move(history);
    return true;
}

}  // namespace pq

}  // namespace shardora
