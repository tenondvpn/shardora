#pragma once

#include <stdexcept>

#include "common/unique_map.h"

#include <oqs/oqs.h>

#include "security/security.h"

namespace shardora {

namespace security {

// ML-DSA-44 account / node identity. The secret key used by callers is the 2560-byte ML-DSA
// secret key followed by the 1312-byte public key (liboqs cannot derive the public key from the
// secret key), 3872 bytes in total. The address is keccak256(public key)[0:20], same as the client
// post-quantum accounts.
class Oqs : public Security {
public:
    static const size_t kPublicKeySize = OQS_SIG_ml_dsa_44_length_public_key;
    static const size_t kSecretKeySize = OQS_SIG_ml_dsa_44_length_secret_key;
    static const size_t kSignatureSize = OQS_SIG_ml_dsa_44_length_signature;
    static const size_t kPrikeyBlobSize = kSecretKeySize + kPublicKeySize;

    Oqs();
    virtual ~Oqs();

    // Generates a fresh key pair. Returns the blob (secret key || public key) in *blob if non-null.
    int GenerateKeyPair(std::string* blob);

    // Loads an identity from the blob produced by GenerateKeyPair.
    virtual int SetPrivateKey(const std::string& prikey);
    virtual int SetPrivateKey(const char* prikey, uint32_t length);
    int SetPrivateKey(const std::string& prikey, const std::string& pubkey);

    virtual int Sign(const std::string& hash, std::string* sign);
    virtual int Verify(const std::string& hash, const std::string& pubkey, const std::string& sign);
    virtual std::string Recover(const std::string& sign, const std::string& hash);

    virtual RawPrivateKey GetPrikey() const {
        return std::make_pair(str_prikey_.c_str(), str_prikey_.size());
    }

    virtual const std::string& GetAddress() const;
    virtual std::string GetAddress(const std::string& pubkey);
    virtual const std::string& GetPublicKey() const;
    virtual const std::string& GetPublicKeyUnCompressed() const;
    virtual int Encrypt(const std::string& msg, RawPrivateKey key, std::string* out);
    virtual int Decrypt(const std::string& msg, RawPrivateKey key, std::string* out);

    // ML-DSA has no key agreement. Post-quantum mode authenticates votes with signatures, so no
    // caller needs a shared secret; reaching this is a bug, and it fails instead of throwing.
    virtual int GetEcdhKey(const std::string& peer_pubkey, std::string* ecdh_key) {
        return kSecurityError;
    }

    virtual bool IsValidPublicKey(const std::string& pubkey);
    virtual std::string UnicastAddress(const std::string& src_address);
    virtual std::string GetSign(const std::string& r, const std::string& s, uint8_t v);

private:
    OQS_SIG* sig_ptr_ = nullptr;
    std::string str_prikey_;  // secret key || public key
    std::string str_addr_;
    std::string str_pk_;

    DISALLOW_COPY_AND_ASSIGN(Oqs);
};

}  // namespace security

}  // namespace shardora
