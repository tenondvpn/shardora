#include "pq/falcon_pack_backend.h"

#include <cstring>
#include <set>

#ifdef SHARDORA_PQ_FALCON
extern "C" {
#include "falcon.h"
}
#endif

namespace shardora {

namespace pq {

#ifdef SHARDORA_PQ_FALCON

namespace {

const unsigned kLogN = 9;  // Falcon-512
const size_t kPrivSize = FALCON_PRIVKEY_SIZE(kLogN);
const size_t kPubSize = FALCON_PUBKEY_SIZE(kLogN);
const size_t kSigMax = FALCON_SIG_COMPRESSED_MAXSIZE(kLogN);
static_assert(FALCON_PUBKEY_SIZE(kLogN) == kFalcon512PublicKeySize,
    "kFalcon512PublicKeySize does not match the Falcon library");

// Rejects any length that is not a well-formed bitmap/length prefix before allocating.
bool GetU32(const Bytes& b, size_t* pos, uint32_t* v) {
    if (*pos + sizeof(uint32_t) > b.size()) {
        return false;
    }

    memcpy(v, b.data() + *pos, sizeof(uint32_t));
    *pos += sizeof(uint32_t);
    return true;
}

}  // namespace

std::shared_ptr<PqBackend> FalconPackBackend::Create() {
    return std::make_shared<FalconPackBackend>();
}

bool FalconPackBackend::GenerateKeyPair(PqKeyPair* kp) {
    shake256_context rng;
    if (shake256_init_prng_from_system(&rng) != 0) {
        return false;
    }

    std::string priv(kPrivSize, '\0');
    std::string pub(kPubSize, '\0');
    std::string tmp(FALCON_TMPSIZE_KEYGEN(kLogN), '\0');
    if (falcon_keygen_make(
            &rng, kLogN, &priv[0], priv.size(), &pub[0], pub.size(), &tmp[0], tmp.size()) != 0) {
        return false;
    }

    kp->secret_key = std::move(priv);
    kp->public_key = std::move(pub);
    return true;
}

bool FalconPackBackend::MakePublic(const Bytes& secret_key, Bytes* public_key) {
    if (secret_key.size() != kPrivSize) {
        return false;
    }

    std::string pub(kPubSize, '\0');
    std::string tmp(FALCON_TMPSIZE_MAKEPUB(kLogN), '\0');
    if (falcon_make_public(
            &pub[0], pub.size(), secret_key.data(), secret_key.size(), &tmp[0], tmp.size()) != 0) {
        return false;
    }

    *public_key = std::move(pub);
    return true;
}

bool FalconPackBackend::Sign(const Bytes& secret_key, const Bytes& msg_hash, Bytes* sig) {
    if (secret_key.size() != kPrivSize) {
        return false;
    }

    shake256_context rng;
    if (shake256_init_prng_from_system(&rng) != 0) {
        return false;
    }

    std::string out(kSigMax, '\0');
    size_t out_len = out.size();
    std::string tmp(FALCON_TMPSIZE_SIGNDYN(kLogN), '\0');
    if (falcon_sign_dyn(
            &rng, &out[0], &out_len, FALCON_SIG_COMPRESSED,
            secret_key.data(), secret_key.size(),
            msg_hash.data(), msg_hash.size(), &tmp[0], tmp.size()) != 0) {
        return false;
    }

    out.resize(out_len);
    *sig = std::move(out);
    return true;
}

bool FalconPackBackend::VerifyOne(const Bytes& public_key, const Bytes& msg_hash, const Bytes& sig) {
    if (public_key.size() != kPubSize || sig.empty() || sig.size() > kSigMax) {
        return false;
    }

    std::string tmp(FALCON_TMPSIZE_VERIFY(kLogN), '\0');
    return falcon_verify(
        sig.data(), sig.size(), FALCON_SIG_COMPRESSED,
        public_key.data(), public_key.size(),
        msg_hash.data(), msg_hash.size(), &tmp[0], tmp.size()) == 0;
}

bool FalconPackBackend::Aggregate(
        const std::vector<Bytes>& pks,
        const std::vector<uint32_t>& signers,
        const std::vector<Bytes>& sigs,
        const Bytes& msg_hash,
        PqAggregate* out) {
    if (signers.empty() || signers.size() != sigs.size() || pks.empty()) {
        return false;
    }

    // Signers must be strictly increasing so every node serializes the same bytes.
    for (size_t i = 0; i < signers.size(); ++i) {
        if (signers[i] >= pks.size() || (i > 0 && signers[i] <= signers[i - 1])) {
            return false;
        }

        if (!VerifyOne(pks[signers[i]], msg_hash, sigs[i])) {
            return false;
        }
    }

    out->signer_bitmap.assign((pks.size() + 7) / 8, 0);
    out->proof.clear();
    for (size_t i = 0; i < signers.size(); ++i) {
        out->signer_bitmap[signers[i] / 8] |= (uint8_t)(1u << (signers[i] % 8));
        uint32_t len = (uint32_t)sigs[i].size();
        out->proof.append(reinterpret_cast<const char*>(&len), sizeof(len));
        out->proof.append(sigs[i]);
    }

    return true;
}

bool FalconPackBackend::VerifyAggregate(
        const std::vector<Bytes>& pks,
        const Bytes& msg_hash,
        const PqAggregate& agg,
        uint32_t* signer_count) {
    if (pks.empty() || agg.signer_bitmap.size() != (pks.size() + 7) / 8) {
        return false;
    }

    // Bits past the last position must be zero, otherwise one QC has several encodings.
    const size_t tail = pks.size() % 8;
    if (tail != 0 && (agg.signer_bitmap.back() >> tail) != 0) {
        return false;
    }

    size_t pos = 0;
    uint32_t count = 0;
    for (size_t i = 0; i < pks.size(); ++i) {
        if (!(agg.signer_bitmap[i / 8] & (1u << (i % 8)))) {
            continue;
        }

        uint32_t len = 0;
        if (!GetU32(agg.proof, &pos, &len) || len == 0 || len > kSigMax ||
                pos + len > agg.proof.size()) {
            return false;
        }

        if (!VerifyOne(pks[i], msg_hash, agg.proof.substr(pos, len))) {
            return false;
        }

        pos += len;
        ++count;
    }

    if (pos != agg.proof.size() || count == 0) {
        return false;
    }

    if (signer_count != nullptr) {
        *signer_count = count;
    }

    return true;
}

#else  // !SHARDORA_PQ_FALCON

std::shared_ptr<PqBackend> FalconPackBackend::Create() {
    return nullptr;
}

bool FalconPackBackend::GenerateKeyPair(PqKeyPair*) { return false; }
bool FalconPackBackend::MakePublic(const Bytes&, Bytes*) { return false; }
bool FalconPackBackend::Sign(const Bytes&, const Bytes&, Bytes*) { return false; }
bool FalconPackBackend::VerifyOne(const Bytes&, const Bytes&, const Bytes&) { return false; }
bool FalconPackBackend::Aggregate(
        const std::vector<Bytes>&, const std::vector<uint32_t>&, const std::vector<Bytes>&,
        const Bytes&, PqAggregate*) {
    return false;
}

bool FalconPackBackend::VerifyAggregate(
        const std::vector<Bytes>&, const Bytes&, const PqAggregate&, uint32_t*) {
    return false;
}

#endif  // SHARDORA_PQ_FALCON

}  // namespace pq

}  // namespace shardora
