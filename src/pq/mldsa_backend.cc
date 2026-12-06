#include "pq/mldsa_backend.h"

#include <cstring>

#include <oqs/oqs.h>

namespace shardora {

namespace pq {

namespace {

// OQS_SIG objects are immutable descriptors; sign/verify take a const pointer and keep no state,
// so one shared instance can be used from any thread.
struct SigHolder {
    SigHolder() : sig(OQS_SIG_new(OQS_SIG_alg_ml_dsa_44)) {}
    ~SigHolder() {
        if (sig != nullptr) {
            OQS_SIG_free(sig);
        }
    }

    OQS_SIG* sig;
};

const OQS_SIG* Sig() {
    static SigHolder holder;
    return holder.sig;
}

bool GetU32(const Bytes& b, size_t* pos, uint32_t* v) {
    if (*pos + sizeof(uint32_t) > b.size()) {
        return false;
    }

    memcpy(v, b.data() + *pos, sizeof(uint32_t));
    *pos += sizeof(uint32_t);
    return true;
}

}  // namespace

std::shared_ptr<PqBackend> MlDsaBackend::Create() {
    const OQS_SIG* sig = Sig();
    if (sig == nullptr ||
            sig->length_public_key != kPublicKeySize ||
            sig->length_secret_key != kSecretKeySize ||
            sig->length_signature != kSignatureSize) {
        return nullptr;
    }

    return std::make_shared<MlDsaBackend>();
}

// secret_key layout: sk (2560 bytes) || pk (1312 bytes). liboqs cannot derive the public key from
// the secret key, so the pair is kept together.
bool MlDsaBackend::GenerateKeyPair(PqKeyPair* kp) {
    const OQS_SIG* sig = Sig();
    if (sig == nullptr) {
        return false;
    }

    std::string pk(kPublicKeySize, '\0');
    std::string sk(kSecretKeySize, '\0');
    if (OQS_SIG_keypair(
            sig, reinterpret_cast<uint8_t*>(&pk[0]), reinterpret_cast<uint8_t*>(&sk[0])) != OQS_SUCCESS) {
        return false;
    }

    kp->public_key = pk;
    kp->secret_key = sk + pk;
    return true;
}

bool MlDsaBackend::MakePublic(const Bytes& secret_key, Bytes* public_key) {
    if (secret_key.size() != kSecretKeySize + kPublicKeySize) {
        return false;
    }

    *public_key = secret_key.substr(kSecretKeySize);
    return true;
}

bool MlDsaBackend::Sign(const Bytes& secret_key, const Bytes& msg_hash, Bytes* sig_out) {
    const OQS_SIG* sig = Sig();
    if (sig == nullptr || secret_key.size() != kSecretKeySize + kPublicKeySize) {
        return false;
    }

    std::string out(kSignatureSize, '\0');
    size_t out_len = out.size();
    if (OQS_SIG_sign(
            sig, reinterpret_cast<uint8_t*>(&out[0]), &out_len,
            reinterpret_cast<const uint8_t*>(msg_hash.data()), msg_hash.size(),
            reinterpret_cast<const uint8_t*>(secret_key.data())) != OQS_SUCCESS) {
        return false;
    }

    out.resize(out_len);
    *sig_out = std::move(out);
    return true;
}

bool MlDsaBackend::VerifyOne(const Bytes& public_key, const Bytes& msg_hash, const Bytes& sig_in) {
    const OQS_SIG* sig = Sig();
    if (sig == nullptr || public_key.size() != kPublicKeySize ||
            sig_in.empty() || sig_in.size() > kSignatureSize) {
        return false;
    }

    return OQS_SIG_verify(
        sig,
        reinterpret_cast<const uint8_t*>(msg_hash.data()), msg_hash.size(),
        reinterpret_cast<const uint8_t*>(sig_in.data()), sig_in.size(),
        reinterpret_cast<const uint8_t*>(public_key.data())) == OQS_SUCCESS;
}

bool MlDsaBackend::Aggregate(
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

bool MlDsaBackend::VerifyAggregate(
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
        if (!GetU32(agg.proof, &pos, &len) || len == 0 || len > kSignatureSize ||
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

}  // namespace pq

}  // namespace shardora
