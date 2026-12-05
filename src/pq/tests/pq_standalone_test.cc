// Standalone checks for src/pq (no gtest, no project libs). Build on a machine with the LaZer
// bundled Falcon sources available:
//   see src/pq/tests/build_standalone.sh
#include <cstdio>
#include <cstdlib>
#include <set>

#include "pq/falcon_pack_backend.h"
#include "pq/pq_crypto.h"
#include "pq/pq_switch.h"
#include "pq/slot_table.h"

using namespace shardora::pq;

static int g_fail = 0;

#define CHECK(cond)                                                          \
    do {                                                                     \
        if (!(cond)) {                                                       \
            std::printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #cond);      \
            ++g_fail;                                                        \
        }                                                                    \
    } while (0)

static std::string Hash32(char c) {
    return std::string(32, c);
}

static void TestSwitch() {
    auto* sw = PqSwitch::Instance();
    CHECK(!sw->enabled());
    CHECK(!sw->UseForElectHeight(0));
    CHECK(!sw->UseForElectHeight(1000));
    sw->Configure(true, 50);
    CHECK(sw->enabled());
    CHECK(!sw->UseForElectHeight(49));
    CHECK(sw->UseForElectHeight(50));
    CHECK(sw->UseForElectHeight(51));
    sw->Configure(false, 0);
    CHECK(!sw->UseForElectHeight(51));
}

static SlotTable MakeTable(uint32_t n, uint64_t epoch) {
    std::vector<std::string> ids;
    std::vector<Bytes> pks;
    for (uint32_t i = 0; i < n; ++i) {
        ids.push_back("node" + std::to_string(i));
        pks.push_back("pk-genesis-" + std::to_string(i));
    }

    SlotTable t;
    CHECK(t.InitGenesis(epoch, ids, pks));
    return t;
}

static void TestSlotTable() {
    SlotTable bad;
    CHECK(!bad.InitGenesis(1, {}, {}));
    CHECK(!bad.InitGenesis(1, {"a"}, {}));
    CHECK(!bad.InitGenesis(1, {"a"}, {""}));

    const uint32_t n = 1024;
    SlotTable t = MakeTable(n, 1);
    CHECK(t.size() == n);
    CHECK(t.epoch() == 1);

    // 10% of 1024 = 102 positions; all distinct, in range, and identical for the same seed.
    auto r1 = t.SelectRetired(2, "seed-A", 100, {});
    auto r2 = t.SelectRetired(2, "seed-A", 100, {});
    auto r3 = t.SelectRetired(2, "seed-B", 100, {});
    CHECK(r1.size() == 102);
    CHECK(r1 == r2);
    CHECK(r1 != r3);
    CHECK(std::set<uint32_t>(r1.begin(), r1.end()).size() == r1.size());
    for (auto i : r1) CHECK(i < n);

    // 5%.
    CHECK(t.SelectRetired(2, "seed-A", 50, {}).size() == 51);

    // Preferred (offline) positions are retired first.
    auto rp = t.SelectRetired(2, "seed-A", 100, {5, 7, 9, 1023});
    CHECK(std::set<uint32_t>(rp.begin(), rp.end()).count(5) == 1);
    CHECK(std::set<uint32_t>(rp.begin(), rp.end()).count(1023) == 1);
    CHECK(rp.size() == 102);

    // Selection is unbiased enough that positions are not clustered at the front.
    uint32_t hi = 0;
    for (auto i : r1) hi += (i >= n / 2);
    CHECK(hi > 30 && hi < 72);

    // Rotation.
    std::vector<std::string> ids;
    std::vector<Bytes> pks;
    for (size_t i = 0; i < r1.size(); ++i) {
        ids.push_back("new" + std::to_string(i));
        pks.push_back("pk-epoch2-" + std::to_string(i));
    }

    const std::string d1 = t.Digest();
    CHECK(!t.ApplyRotation(1, r1, ids, pks));                 // epoch must advance
    auto dup = pks; dup[1] = dup[0];
    CHECK(!t.ApplyRotation(2, r1, ids, dup));                  // duplicate new key
    auto clash = pks; clash[0] = "pk-genesis-3";
    CHECK(!t.ApplyRotation(2, r1, ids, clash));                // reuse of a live key
    auto badidx = r1; badidx[0] = n;
    CHECK(!t.ApplyRotation(2, badidx, ids, pks));              // out of range
    auto rep = r1; rep[1] = rep[0];
    CHECK(!t.ApplyRotation(2, rep, ids, pks));                 // repeated index
    CHECK(t.Digest() == d1 && t.epoch() == 1);                 // failed attempts leave no trace

    CHECK(t.ApplyRotation(2, r1, ids, pks));
    CHECK(t.epoch() == 2);
    CHECK(t.Digest() != d1);
    std::set<uint32_t> retired(r1.begin(), r1.end());
    uint32_t changed = 0;
    for (uint32_t i = 0; i < n; ++i) {
        const bool was_retired = retired.count(i) > 0;
        const bool is_new = t.at(i).since_epoch == 2;
        CHECK(was_retired == is_new);
        changed += is_new;
        CHECK(!was_retired || t.at(i).public_key.rfind("pk-epoch2-", 0) == 0);
    }

    CHECK(changed == 102);
    // Old key is no longer valid in the retired position, still valid elsewhere.
    CHECK(!t.IsKeyValidAt(r1[0], "pk-genesis-" + std::to_string(r1[0])));
    uint32_t keep = 0;
    while (retired.count(keep)) ++keep;
    CHECK(t.IsKeyValidAt(keep, "pk-genesis-" + std::to_string(keep)));

    // Epoch history lets earlier QCs verify against the table of their own epoch.
    auto* e1 = t.SlotsAtEpoch(1);
    auto* e2 = t.SlotsAtEpoch(2);
    CHECK(e1 != nullptr && e2 != nullptr);
    CHECK((*e1)[r1[0]].public_key == "pk-genesis-" + std::to_string(r1[0]));
    CHECK((*e2)[r1[0]].public_key == "pk-epoch2-0");
    CHECK(t.SlotsAtEpoch(0) == nullptr);
    CHECK(t.SlotsAtEpoch(99) == e2);

    // Position lookup follows the owner through a rotation.
    uint32_t pos = 0;
    CHECK(t.FindPosition("new0", &pos) && pos == r1[0]);
    CHECK(!t.FindPosition("node" + std::to_string(r1[0]), &pos));   // retired owner is gone
    CHECK(!t.FindPosition("nobody", &pos));
    CHECK(t.FindPosition("node" + std::to_string(keep), &pos) && pos == keep);

    // Persistence round trip.
    SlotTable u;
    CHECK(u.Deserialize(t.Serialize()));
    CHECK(u.epoch() == 2 && u.size() == n && u.Digest() == t.Digest());
    CHECK(!u.Deserialize("garbage"));
    std::string trunc = t.Serialize();
    trunc.resize(trunc.size() - 3);
    SlotTable v;
    CHECK(!v.Deserialize(trunc));
    // Several consecutive rotations.
    for (uint64_t e = 3; e <= 6; ++e) {
        auto rr = t.SelectRetired(e, "seed-" + std::to_string(e), 100, {});
        std::vector<std::string> nid;
        std::vector<Bytes> npk;
        for (size_t i = 0; i < rr.size(); ++i) {
            nid.push_back("n" + std::to_string(e) + "-" + std::to_string(i));
            npk.push_back("pk-e" + std::to_string(e) + "-" + std::to_string(i));
        }

        CHECK(t.ApplyRotation(e, rr, nid, npk));
    }

    CHECK(t.epoch() == 6 && t.history().size() == 6);
}

static void TestFalcon() {
    auto be = FalconPackBackend::Create();
    if (be == nullptr) {
        std::printf("falcon backend not compiled in, skipping\n");
        return;
    }

    const uint32_t n = 20;
    std::vector<PqKeyPair> kps(n);
    std::vector<Bytes> pks;
    for (uint32_t i = 0; i < n; ++i) {
        CHECK(be->GenerateKeyPair(&kps[i]));
        pks.push_back(kps[i].public_key);
    }

    const Bytes msg = Hash32('m');
    std::vector<Bytes> sigs(n);
    for (uint32_t i = 0; i < n; ++i) {
        CHECK(be->Sign(kps[i].secret_key, msg, &sigs[i]));
        CHECK(be->VerifyOne(pks[i], msg, sigs[i]));
        CHECK(!be->VerifyOne(pks[i], Hash32('x'), sigs[i]));
        CHECK(!be->VerifyOne(pks[(i + 1) % n], msg, sigs[i]));
    }

    std::vector<uint32_t> S = {0, 2, 3, 5, 8, 9, 13, 19};
    std::vector<Bytes> ss;
    for (auto i : S) ss.push_back(sigs[i]);
    PqAggregate agg;
    CHECK(be->Aggregate(pks, S, ss, msg, &agg));
    uint32_t cnt = 0;
    CHECK(be->VerifyAggregate(pks, msg, agg, &cnt));
    CHECK(cnt == S.size());
    CHECK(!be->VerifyAggregate(pks, Hash32('x'), agg, &cnt));

    // Bad inputs.
    PqAggregate o;
    auto unsorted = S; std::swap(unsorted[0], unsorted[1]);
    CHECK(!be->Aggregate(pks, unsorted, ss, msg, &o));
    auto oor = S; oor.back() = n;
    CHECK(!be->Aggregate(pks, oor, ss, msg, &o));
    auto wrong = ss; wrong[1] = sigs[4];
    CHECK(!be->Aggregate(pks, S, wrong, msg, &o));
    CHECK(!be->Aggregate(pks, {}, {}, msg, &o));

    // Tampering with a received aggregate.
    PqAggregate t = agg;
    t.signer_bitmap[0] ^= 0x02;            // claim position 1 signed
    CHECK(!be->VerifyAggregate(pks, msg, t, &cnt));
    t = agg;
    t.proof[10] ^= 1;
    CHECK(!be->VerifyAggregate(pks, msg, t, &cnt));
    t = agg;
    t.proof.pop_back();
    CHECK(!be->VerifyAggregate(pks, msg, t, &cnt));
    t = agg;
    t.proof.push_back('x');
    CHECK(!be->VerifyAggregate(pks, msg, t, &cnt));
    t = agg;
    t.signer_bitmap.push_back(0);
    CHECK(!be->VerifyAggregate(pks, msg, t, &cnt));
    t = agg;
    t.signer_bitmap.back() |= 0x80;        // bit past the last position (n=20 -> 3 bytes, 4 valid bits)
    CHECK(!be->VerifyAggregate(pks, msg, t, &cnt));
    PqAggregate empty;
    CHECK(!be->VerifyAggregate(pks, msg, empty, &cnt));

    // A rotated-out key must no longer verify at its position.
    std::vector<Bytes> pks2 = pks;
    PqKeyPair fresh;
    CHECK(be->GenerateKeyPair(&fresh));
    pks2[S[3]] = fresh.public_key;
    CHECK(!be->VerifyAggregate(pks2, msg, agg, &cnt));
    // ...while an aggregate that does not involve the rotated position still verifies.
    std::vector<uint32_t> S2 = {0, 2, 3, 8};
    std::vector<Bytes> ss2 = {sigs[0], sigs[2], sigs[3], sigs[8]};
    PqAggregate agg2;
    CHECK(be->Aggregate(pks2, S2, ss2, msg, &agg2));
    CHECK(be->VerifyAggregate(pks2, msg, agg2, &cnt) && cnt == 4);

    std::printf("falcon sig size ~%zu bytes, aggregate(8 signers) %zu bytes\n",
        sigs[0].size(), agg.proof.size() + agg.signer_bitmap.size());
}


static void TestPqCrypto() {
    auto be = FalconPackBackend::Create();
    if (be == nullptr) {
        std::printf("falcon backend not compiled in, skipping PqCrypto\n");
        return;
    }

    const uint32_t n = 10;  // quorum = n - floor((n-1)/3) = 7
    std::vector<PqKeyPair> kps(n);
    std::vector<std::string> ids;
    std::vector<Bytes> pks;
    for (uint32_t i = 0; i < n; ++i) {
        CHECK(be->GenerateKeyPair(&kps[i]));
        ids.push_back("node" + std::to_string(i));
        pks.push_back(kps[i].public_key);
    }

    SlotTable t;
    CHECK(t.InitGenesis(1, ids, pks));
    PqCrypto leader(be);
    CHECK(leader.SetSlotTable(t));
    CHECK(leader.QuorumSize(10) == 7);
    CHECK(leader.QuorumSize(4) == 3);
    CHECK(leader.QuorumSize(1024) == 683);
    CHECK(leader.QuorumSize(100) == 67);

    const Bytes h = Hash32('q');
    std::vector<Bytes> sigs(n);
    for (uint32_t i = 0; i < n; ++i) CHECK(be->Sign(kps[i].secret_key, h, &sigs[i]));

    PqAggregate agg;
    for (uint32_t i = 0; i < 6; ++i) {
        CHECK(leader.AddVote(1, 5, h, i, sigs[i], &agg) == PqCrypto::kAdded);
    }

    CHECK(leader.AddVote(1, 5, h, 2, sigs[2], &agg) == PqCrypto::kDuplicate);
    CHECK(leader.AddVote(1, 5, h, 9, sigs[8], &agg) == PqCrypto::kInvalid);   // signature of another member
    CHECK(leader.AddVote(1, 5, h, 10, sigs[0], &agg) == PqCrypto::kInvalid);  // position out of range
    CHECK(leader.AddVote(2, 5, h, 6, sigs[6], &agg) == PqCrypto::kInvalid);   // wrong slot epoch
    CHECK(leader.AddVote(1, 5, Hash32('z'), 6, sigs[6], &agg) == PqCrypto::kInvalid);  // wrong message
    CHECK(leader.AddVote(1, 5, h, 6, sigs[6], &agg) == PqCrypto::kQuorum);
    uint32_t cnt = 0;
    CHECK(leader.VerifyQc(1, h, agg, &cnt) && cnt == 7);
    CHECK(!leader.VerifyQc(1, Hash32('z'), agg, &cnt));
    CHECK(!leader.VerifyQc(7, h, agg, &cnt));                 // epoch with no table

    // A QC below quorum must not verify, even though every signature in it is valid.
    PqAggregate small;
    std::vector<uint32_t> six = {0, 1, 2, 3, 4, 5};
    std::vector<Bytes> six_sigs;
    for (auto i : six) six_sigs.push_back(sigs[i]);
    CHECK(be->Aggregate(pks, six, six_sigs, h, &small));
    CHECK(!leader.VerifyQc(1, h, small, &cnt));

    // sign_x placeholder: digits only, never empty, depends on the proof.
    std::string ph = PqCrypto::MakeSignXPlaceholder(kPqSuiteName, agg);
    CHECK(!ph.empty());
    for (char c : ph) CHECK(c >= '0' && c <= '9');
    PqAggregate other = agg;
    other.proof[3] ^= 1;
    CHECK(PqCrypto::MakeSignXPlaceholder(kPqSuiteName, other) != ph);

    // Rotation: position 3 gets a new key; the old QC (epoch 1) still verifies against its own
    // table, a new QC at epoch 2 verifies, and the old key cannot sign for position 3 any more.
    PqKeyPair fresh;
    CHECK(be->GenerateKeyPair(&fresh));
    SlotTable t2 = t;
    CHECK(t2.ApplyRotation(2, {3}, {"newnode"}, {fresh.public_key}));
    CHECK(leader.SetSlotTable(t2));
    CHECK(leader.VerifyQc(1, h, agg, &cnt) && cnt == 7);
    CHECK(!leader.SetSlotTable(t));                            // epoch cannot go back
    const Bytes h2 = Hash32('r');
    std::vector<Bytes> s2(n);
    for (uint32_t i = 0; i < n; ++i) CHECK(be->Sign(kps[i].secret_key, h2, &s2[i]));
    CHECK(leader.AddVote(2, 6, h2, 3, s2[3], &agg) == PqCrypto::kInvalid);  // retired key at position 3
    Bytes fresh_sig;
    CHECK(be->Sign(fresh.secret_key, h2, &fresh_sig));
    for (uint32_t i = 0; i < 6; ++i) {
        uint32_t pos = i < 3 ? i : i + 1;  // skip position 3 for the old key, use it below
        CHECK(leader.AddVote(2, 6, h2, pos, s2[pos], &agg) == PqCrypto::kAdded);
    }

    CHECK(leader.AddVote(2, 6, h2, 3, fresh_sig, &agg) == PqCrypto::kQuorum);
    CHECK(leader.VerifyQc(2, h2, agg, &cnt) && cnt == 7);
    leader.PruneBefore(100);
    CHECK(leader.AddVote(2, 6, h2, 0, s2[0], &agg) == PqCrypto::kAdded);  // collection was dropped

    // Local signing.
    PqCrypto voter(be);
    CHECK(voter.SetSlotTable(t));
    Bytes sig;
    CHECK(!voter.SignVote(h, &sig));                           // no local key yet
    voter.SetLocal(4, kps[4].secret_key);
    CHECK(voter.HasLocal() && voter.SignVote(h, &sig));
    CHECK(be->VerifyOne(pks[4], h, sig));
}

int main() {
    TestSwitch();
    TestSlotTable();
    TestFalcon();
    TestPqCrypto();
    std::printf(g_fail == 0 ? "ALL PASSED\n" : "%d FAILED\n", g_fail);
    return g_fail == 0 ? 0 : 1;
}
