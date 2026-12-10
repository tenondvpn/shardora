// Standalone test for FalconLabradorBackend + PqCrypto (no gtest, no full project link).
// Run on an x86_64 AVX-512 host via src/pq/tests/build_falcon_labrador_test.sh.
#include <cstdio>
#include <cstdlib>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include "pq/falcon_labrador_backend.h"
#include "pq/pq_crypto.h"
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

static Bytes Hash32(uint8_t tag) {
    Bytes b(32, '\0');
    for (size_t i = 0; i < 32; ++i) {
        b[i] = static_cast<char>((tag * 31u + i * 7u + 1u) & 0xFFu);
    }
    return b;
}

static void RunCommitteeFlow(
        const std::shared_ptr<PqBackend>& be, uint32_t n_nodes, uint64_t epoch, uint8_t tag) {
    std::vector<PqKeyPair> kps(n_nodes);
    std::vector<std::string> ids;
    std::vector<Bytes> pks;
    for (uint32_t i = 0; i < n_nodes; ++i) {
        CHECK(be->GenerateKeyPair(&kps[i]));
        CHECK(kps[i].public_key.size() == FalconLabradorBackend::kPublicKeySize);
        Bytes derived;
        CHECK(be->MakePublic(kps[i].secret_key, &derived));
        CHECK(derived == kps[i].public_key);
        ids.push_back("node-" + std::to_string(i));
        pks.push_back(kps[i].public_key);
    }

    SlotTable table;
    CHECK(table.InitGenesis(epoch, ids, pks));

    PqCrypto crypto(be);
    CHECK(crypto.SetSlotTable(table));

    const uint32_t quorum = crypto.QuorumSize(n_nodes);
    const Bytes msg = Hash32(tag);
    const Bytes msg2 = Hash32(static_cast<uint8_t>(tag + 1));

    // Single-sig sanity checks on member 0
    Bytes sig0;
    CHECK(be->Sign(kps[0].secret_key, msg, &sig0));
    CHECK(be->VerifyOne(kps[0].public_key, msg, sig0));
    CHECK(!be->VerifyOne(kps[1].public_key, msg, sig0));
    CHECK(!be->VerifyOne(kps[0].public_key, msg2, sig0));
    Bytes bad_sig = sig0;
    bad_sig[17] ^= 0x01;
    CHECK(!be->VerifyOne(kps[0].public_key, msg, bad_sig));

    // Collect votes through PqCrypto::AddVote until quorum is reached.
    PqAggregate agg;
    for (uint32_t i = 0; i < quorum; ++i) {
        Bytes sig;
        CHECK(be->Sign(kps[i].secret_key, msg, &sig));
        auto res = crypto.AddVote(epoch, 1, msg, i, sig, &agg);
        if (i + 1 < quorum) {
            CHECK(res == PqCrypto::kAdded);
        } else {
            CHECK(res == PqCrypto::kQuorum);
        }
    }

    std::printf("[committee n=%u quorum=%u] proof_bytes=%zu\n", n_nodes, quorum, agg.proof.size());
    CHECK(agg.proof.size() > 100000 && agg.proof.size() < 262144);

    // Valid QC verification (twice to exercise commit cache)
    uint32_t verified_signers = 0;
    CHECK(crypto.VerifyQc(epoch, msg, agg, &verified_signers));
    CHECK(verified_signers == quorum);
    verified_signers = 0;
    CHECK(crypto.VerifyQc(epoch, msg, agg, &verified_signers));
    CHECK(verified_signers == quorum);
    CHECK(crypto.VerifyQcWithKeys(pks, msg, agg));

    // Wrong message rejected
    CHECK(!crypto.VerifyQc(epoch, msg2, agg, nullptr));

    // Tampered proof rejected
    PqAggregate bad_proof = agg;
    bad_proof.proof[bad_proof.proof.size() / 2] ^= 0x01;
    CHECK(!crypto.VerifyQc(epoch, msg, bad_proof, nullptr));

    // Truncated proof rejected
    PqAggregate trunc_proof = agg;
    trunc_proof.proof.pop_back();
    CHECK(!crypto.VerifyQc(epoch, msg, trunc_proof, nullptr));

    // Altered bitmap (different signer set) rejected
    PqAggregate bad_bm = agg;
    bad_bm.signer_bitmap[0] ^= 0x01;  // drop signer 0
    CHECK(!crypto.VerifyQc(epoch, msg, bad_bm, nullptr));

    // Non-zero trailing bit in bitmap rejected (when n_nodes % 8 != 0)
    if (n_nodes % 8 != 0) {
        PqAggregate tail_bm = agg;
        tail_bm.signer_bitmap.back() |= 0x80;
        CHECK(!crypto.VerifyQc(epoch, msg, tail_bm, nullptr));
    }
}

// Multi-round election & elimination test: 4 genesis nodes + 2 candidate nodes across 4 epochs.
// Verifies deterministic slot retirement, candidate replacement, SlotTable alignment across
// active + waiting nodes, Falcon-512 + LaBRADOR QC production by newly elected members,
// rejection of evicted members, and historical epoch QC verification.
static void RunMultiRoundElectionRotationFlow(const std::shared_ptr<PqBackend>& be) {
    constexpr uint32_t kTotalNodes = 6;   // 4 genesis (0..3) + 2 candidates (4..5)
    constexpr uint32_t kCommitteeSize = 4;

    std::vector<std::string> all_ids = {"s2_1", "s2_2", "s2_3", "s2_4", "s2_5", "s2_6"};
    std::vector<PqKeyPair> all_kps(kTotalNodes);
    std::map<std::string, uint32_t> id_to_idx;
    for (uint32_t i = 0; i < kTotalNodes; ++i) {
        CHECK(be->GenerateKeyPair(&all_kps[i]));
        CHECK(all_kps[i].public_key.size() == FalconLabradorBackend::kPublicKeySize);
        id_to_idx[all_ids[i]] = i;
    }

    // Each of the 6 nodes (active + waiting shard) maintains its own SlotTable and PqCrypto.
    std::vector<SlotTable> tables(kTotalNodes);
    std::vector<std::unique_ptr<PqCrypto>> cryptos;
    cryptos.reserve(kTotalNodes);
    std::vector<std::string> gen_ids(all_ids.begin(), all_ids.begin() + kCommitteeSize);
    std::vector<Bytes> gen_pks;
    for (uint32_t i = 0; i < kCommitteeSize; ++i) {
        gen_pks.push_back(all_kps[i].public_key);
    }
    for (uint32_t i = 0; i < kTotalNodes; ++i) {
        CHECK(tables[i].InitGenesis(1, gen_ids, gen_pks));
        cryptos.emplace_back(new PqCrypto(be));
        CHECK(cryptos[i]->SetSlotTable(tables[i]));
    }

    auto verify_all_tables_aligned = [&](uint64_t expected_epoch) {
        const std::string ref_digest = tables[0].Digest();
        CHECK(tables[0].epoch() == expected_epoch);
        CHECK(tables[0].size() == kCommitteeSize);
        for (uint32_t i = 1; i < kTotalNodes; ++i) {
            CHECK(tables[i].epoch() == expected_epoch);
            CHECK(tables[i].Digest() == ref_digest);
        }
    };

    auto produce_and_verify_block = [&](uint64_t epoch, uint64_t view, uint8_t tag,
                                        const std::string& must_include_id,
                                        PqAggregate* out_agg, Bytes* out_msg) {
        const Bytes msg = Hash32(tag);
        const uint32_t quorum = cryptos[0]->QuorumSize(kCommitteeSize);  // 3 of 4
        CHECK(quorum == 3);

        // Pick quorum active slots, ensuring `must_include_id` participates.
        std::vector<uint32_t> chosen_slots;
        uint32_t must_slot = 0;
        CHECK(tables[0].FindPosition(must_include_id, &must_slot));
        chosen_slots.push_back(must_slot);
        for (uint32_t s = 0; s < kCommitteeSize && chosen_slots.size() < quorum; ++s) {
            if (s != must_slot) {
                chosen_slots.push_back(s);
            }
        }
        CHECK(chosen_slots.size() == quorum);

        PqAggregate agg;
        for (size_t k = 0; k < chosen_slots.size(); ++k) {
            uint32_t slot = chosen_slots[k];
            uint32_t node_idx = id_to_idx.at(tables[0].at(slot).node_id);
            Bytes sig;
            CHECK(be->Sign(all_kps[node_idx].secret_key, msg, &sig));
            auto res = cryptos[0]->AddVote(epoch, view, msg, slot, sig, &agg);
            CHECK(res == (k + 1 < quorum ? PqCrypto::kAdded : PqCrypto::kQuorum));
        }

        // Every node (active committee AND waiting shard) verifies the aggregate QC.
        for (uint32_t i = 0; i < kTotalNodes; ++i) {
            uint32_t signers = 0;
            CHECK(cryptos[i]->VerifyQc(epoch, msg, agg, &signers));
            CHECK(signers == quorum);
        }
        std::printf("[multi-round epoch=%lu] active={%s,%s,%s,%s} signer=%s proof=%zuB OK\n",
                    (unsigned long)epoch,
                    tables[0].at(0).node_id.c_str(),
                    tables[0].at(1).node_id.c_str(),
                    tables[0].at(2).node_id.c_str(),
                    tables[0].at(3).node_id.c_str(),
                    must_include_id.c_str(),
                    agg.proof.size());
        *out_agg = agg;
        *out_msg = msg;
    };

    // Epoch 1: Genesis committee produces block #1
    verify_all_tables_aligned(1);
    PqAggregate qc_e1;
    Bytes msg_e1;
    produce_and_verify_block(1, 1, 10, "s2_1", &qc_e1, &msg_e1);

    // Helper to run one election rotation round (retire 1 slot, promote `incoming_id`).
    auto run_rotation_round = [&](uint64_t next_epoch, const std::string& seed,
                                  const std::string& incoming_id, uint8_t block_tag,
                                  std::string* out_evicted_id, PqAggregate* out_qc, Bytes* out_msg) {
        auto retired = tables[0].SelectRetired(next_epoch, seed, 250, {});
        CHECK(retired.size() == 1);
        uint32_t rslot = retired[0];
        std::string evicted_id = tables[0].at(rslot).node_id;
        CHECK(evicted_id != incoming_id);

        uint32_t in_idx = id_to_idx.at(incoming_id);
        uint32_t ev_idx = id_to_idx.at(evicted_id);
        for (uint32_t i = 0; i < kTotalNodes; ++i) {
            auto r_i = tables[i].SelectRetired(next_epoch, seed, 250, {});
            CHECK(r_i == retired);
            CHECK(tables[i].ApplyRotation(next_epoch, r_i, {incoming_id}, {all_kps[in_idx].public_key}));
            CHECK(cryptos[i]->SetSlotTable(tables[i]));
        }
        verify_all_tables_aligned(next_epoch);

        // Verify slot ownership transition
        uint32_t pos = 999;
        CHECK(tables[0].FindPosition(incoming_id, &pos) && pos == rslot);
        CHECK(!tables[0].FindPosition(evicted_id, &pos));
        CHECK(tables[0].IsKeyValidAt(rslot, all_kps[in_idx].public_key));
        CHECK(!tables[0].IsKeyValidAt(rslot, all_kps[ev_idx].public_key));

        // Evicted member attempting to sign for its old slot in the new epoch MUST be rejected
        const Bytes bad_msg = Hash32(static_cast<uint8_t>(block_tag + 50));
        Bytes evicted_sig;
        CHECK(be->Sign(all_kps[ev_idx].secret_key, bad_msg, &evicted_sig));
        PqAggregate dummy;
        CHECK(cryptos[0]->AddVote(next_epoch, 99, bad_msg, rslot, evicted_sig, &dummy) == PqCrypto::kInvalid);

        // Newly promoted member actively signs & produces a valid Falcon-LaBRADOR QC
        produce_and_verify_block(next_epoch, 1, block_tag, incoming_id, out_qc, out_msg);
        *out_evicted_id = evicted_id;
    };

    // Round 1 (Epoch 2): Candidate s2_5 replaces a genesis node
    std::string evicted_e2;
    PqAggregate qc_e2;
    Bytes msg_e2;
    run_rotation_round(2, "vss-epoch-2", "s2_5", 20, &evicted_e2, &qc_e2, &msg_e2);

    // Round 2 (Epoch 3): Candidate s2_6 replaces another active node
    std::string evicted_e3;
    PqAggregate qc_e3;
    Bytes msg_e3;
    run_rotation_round(3, "vss-epoch-3", "s2_6", 30, &evicted_e3, &qc_e3, &msg_e3);

    // Round 3 (Epoch 4): Previously evicted node rotates back in
    std::string evicted_e4;
    PqAggregate qc_e4;
    Bytes msg_e4;
    run_rotation_round(4, "vss-epoch-4", evicted_e2, 40, &evicted_e4, &qc_e4, &msg_e4);

    // Verify SlotTable serialization/deserialization + historical QC verification across all 4 epochs
    std::string serialized = tables[0].Serialize();
    SlotTable restored;
    CHECK(restored.Deserialize(serialized));
    CHECK(restored.Digest() == tables[0].Digest());
    CHECK(restored.epoch() == 4);

    PqCrypto verifier(be);
    CHECK(verifier.SetSlotTable(restored));
    CHECK(verifier.VerifyQc(1, msg_e1, qc_e1, nullptr));
    CHECK(verifier.VerifyQc(2, msg_e2, qc_e2, nullptr));
    CHECK(verifier.VerifyQc(3, msg_e3, qc_e3, nullptr));
    CHECK(verifier.VerifyQc(4, msg_e4, qc_e4, nullptr));
    std::printf("[multi-round] all 4 epochs historical QCs & SlotTable persistence verified OK\n");
}

int main() {
    auto be = FalconLabradorBackend::Create();
    CHECK(be != nullptr);
    if (be == nullptr) {
        std::printf("FAILED: Create() returned nullptr\n");
        return 1;
    }
    CHECK(std::string(be->Name()) == "falcon-512-labrador");

    // Test across two different padded slot sizes:
    //   n=7  -> quorum=5  -> padded to 16 slots
    //   n=25 -> quorum=17 -> padded to 32 slots
    RunCommitteeFlow(be, 7, 1, 1);
    RunCommitteeFlow(be, 25, 2, 2);

    // Multi-round 4+2 election rotation, elimination & Falcon-LaBRADOR QC test
    RunMultiRoundElectionRotationFlow(be);

    std::printf(g_fail == 0 ? "ALL FALCON-LABRADOR TESTS PASSED\n" : "FAILED (%d)\n", g_fail);
    return g_fail == 0 ? 0 : 1;
}
