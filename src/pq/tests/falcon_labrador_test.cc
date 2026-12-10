// Standalone test for FalconLabradorBackend + PqCrypto (no gtest, no full project link).
// Run on an x86_64 AVX-512 host via src/pq/tests/build_falcon_labrador_test.sh.
#include <cstdio>
#include <cstdlib>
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

    std::printf(g_fail == 0 ? "ALL FALCON-LABRADOR TESTS PASSED\n" : "FAILED (%d)\n", g_fail);
    return g_fail == 0 ? 0 : 1;
}
