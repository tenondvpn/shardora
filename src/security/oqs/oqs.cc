#include "security/oqs/oqs.h"

#include <cstring>
#include <stdexcept>

#include "common/encode.h"
#include "common/hash.h"
#include "common/log.h"
#include "security/ecdsa/crypto.h"

namespace shardora {

namespace security {

// Out-of-class definitions: tests bind these to const references (ODR-use).
const size_t Oqs::kPublicKeySize;
const size_t Oqs::kSecretKeySize;
const size_t Oqs::kSignatureSize;
const size_t Oqs::kPrikeyBlobSize;

Oqs::Oqs() {
    sig_ptr_ = OQS_SIG_new(OQS_SIG_alg_ml_dsa_44);
}

Oqs::~Oqs() {
    if (sig_ptr_ != nullptr) {
        OQS_SIG_free(sig_ptr_);
    }
}

int Oqs::GenerateKeyPair(std::string* blob) {
    if (sig_ptr_ == nullptr) {
        return kSecurityError;
    }

    std::string pk(kPublicKeySize, '\0');
    std::string sk(kSecretKeySize, '\0');
    if (OQS_SIG_keypair(
            sig_ptr_, reinterpret_cast<uint8_t*>(&pk[0]), reinterpret_cast<uint8_t*>(&sk[0])) !=
            OQS_SUCCESS) {
        SHARDORA_ERROR("ml-dsa keypair generation failed");
        return kSecurityError;
    }

    std::string all = sk + pk;
    if (blob != nullptr) {
        *blob = all;
    }

    return SetPrivateKey(all);
}

// Loads (secret key || public key). A blob of any other size is rejected; the old behaviour of
// ignoring the argument and drawing a random key made node identity change on every start.
int Oqs::SetPrivateKey(const std::string& prikey) {
    if (sig_ptr_ == nullptr || prikey.size() != kPrikeyBlobSize) {
        return kSecurityError;
    }

    str_prikey_ = prikey;
    str_pk_ = prikey.substr(kSecretKeySize);
    str_addr_ = common::Hash::keccak256(str_pk_).substr(0, 20);
    return kSecuritySuccess;
}

int Oqs::SetPrivateKey(const char* prikey, uint32_t length) {
    if (prikey == nullptr) {
        return kSecurityError;
    }

    return SetPrivateKey(std::string(prikey, length));
}

int Oqs::SetPrivateKey(const std::string& prikey, const std::string& pubkey) {
    if (sig_ptr_ == nullptr || prikey.size() != kSecretKeySize || pubkey.size() != kPublicKeySize) {
        return kSecurityError;
    }

    return SetPrivateKey(prikey + pubkey);
}

int Oqs::Sign(const std::string& hash, std::string* sign) {
    if (sig_ptr_ == nullptr || str_prikey_.size() != kPrikeyBlobSize) {
        return kSecurityError;
    }

    std::string out(kSignatureSize, '\0');
    size_t sig_len = out.size();
    if (OQS_SIG_sign(
            sig_ptr_,
            reinterpret_cast<uint8_t*>(&out[0]), &sig_len,
            reinterpret_cast<const uint8_t*>(hash.data()), hash.size(),
            reinterpret_cast<const uint8_t*>(str_prikey_.data())) != OQS_SUCCESS) {
        SHARDORA_ERROR("ml-dsa signing failed");
        return kSecurityError;
    }

    out.resize(sig_len);
    *sign = std::move(out);
    return kSecuritySuccess;
}

int Oqs::Verify(const std::string& hash, const std::string& str_pk, const std::string& sign) {
    if (sig_ptr_ == nullptr || str_pk.size() != kPublicKeySize ||
            sign.empty() || sign.size() > kSignatureSize) {
        return kSecurityError;
    }

    auto rc = OQS_SIG_verify(
        sig_ptr_,
        reinterpret_cast<const uint8_t*>(hash.data()), hash.size(),
        reinterpret_cast<const uint8_t*>(sign.data()), sign.size(),
        reinterpret_cast<const uint8_t*>(str_pk.data()));
    return rc == OQS_SUCCESS ? kSecuritySuccess : kSecurityError;
}

std::string Oqs::GetSign(const std::string& r, const std::string& s, uint8_t v) {
    throw std::logic_error("Oqs::GetSign not implemented");
}

std::string Oqs::Recover(const std::string& sign, const std::string& hash) {
    throw std::logic_error("Oqs::Recover not implemented");
}

const std::string& Oqs::GetAddress() const {
    return str_addr_;
}

std::string Oqs::GetAddress(const std::string& pubkey) {
    return common::Hash::keccak256(pubkey).substr(0, 20);
}

const std::string& Oqs::GetPublicKey() const {
    return str_pk_;
}

const std::string& Oqs::GetPublicKeyUnCompressed() const {
    return str_pk_;
}

// Symmetric encryption keyed with the caller's raw key (same AES scheme as Ecdsa). It is used to
// protect locally stored secrets with the node's own key, not to talk to peers.
int Oqs::Encrypt(const std::string& msg, RawPrivateKey key, std::string* out) {
    if (out == nullptr || key.first == nullptr || key.second == 0) {
        return kSecurityError;
    }

    // AES needs a 16/24/32 byte key; the node key is 3872 bytes, so derive a 32 byte key from it.
    const std::string aes_key = common::Hash::keccak256(std::string(key.first, key.second));
    return security::Crypto::Instance()->GetEncryptData(
        std::make_pair(aes_key.c_str(), aes_key.size()), msg, out);
}

int Oqs::Decrypt(const std::string& msg, RawPrivateKey key, std::string* out) {
    if (out == nullptr || key.first == nullptr || key.second == 0) {
        return kSecurityError;
    }

    // AES needs a 16/24/32 byte key; the node key is 3872 bytes, so derive a 32 byte key from it.
    const std::string aes_key = common::Hash::keccak256(std::string(key.first, key.second));
    return security::Crypto::Instance()->GetDecryptData(
        std::make_pair(aes_key.c_str(), aes_key.size()), msg, out);
}

bool Oqs::IsValidPublicKey(const std::string& pubkey) {
    return pubkey.size() == kPublicKeySize;
}

std::string Oqs::UnicastAddress(const std::string& src_address) {
    throw std::logic_error("Oqs::UnicastAddress not implemented");
}

}  // namespace security

}  // namespace shardora
