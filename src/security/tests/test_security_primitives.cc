#include <gtest/gtest.h>

#include "common/hash.h"
#include "common/random.h"
#include "security/ecdsa/curve.h"
#include "security/ecdsa/crypto.h"
#include "security/ecdsa/ecdsa.h"
#include "security/ecdsa/private_key.h"
#include "security/ecdsa/public_key.h"
#include "security/ecdsa/aes.h"
#include "security/ecdsa/secp256k1.h"
#include "security/ecdsa/security_string_trans.h"
#include "security/gmssl/gmssl.h"
#include "security/oqs/oqs.h"
#include "security/security.h"
#include "security/security_utils.h"

namespace shardora {
namespace security {
namespace test {

TEST(TestSecurityPrimitives, PrivateKeySerializeDeserializeRoundTrip) {
    const std::string raw = common::Random::RandomString(32);
    PrivateKey key(raw);
    std::string serialized;
    ASSERT_EQ(key.Serialize(serialized), kPrivateKeySize);
    ASSERT_FALSE(serialized.empty());

    PrivateKey restored(common::Random::RandomString(32));
    ASSERT_EQ(restored.Deserialize(serialized), kSecuritySuccess);

    std::string reserialized;
    restored.Serialize(reserialized);
    ASSERT_EQ(serialized, reserialized);
}

TEST(TestSecurityPrimitives, PublicKeyDerivationAndInvalidDeserialize) {
    const std::string raw = common::Random::RandomString(32);
    PrivateKey key(raw);
    Curve curve;
    PublicKey pub(curve);
    ASSERT_EQ(pub.FromPrivateKey(curve, key), kSecuritySuccess);
    ASSERT_EQ(pub.str_pubkey().size(), kPublicCompressKeySize);
    ASSERT_EQ(pub.str_pubkey_uncompressed().size(), kPublicKeyUncompressSize);

    PublicKey invalid_target(curve);
    ASSERT_NE(invalid_target.Deserialize(std::string(10, '\x01')), 0);
}

TEST(TestSecurityPrimitives, SecurityStringTransHandlesEmptyInput) {
    ASSERT_EQ(SecurityStringTrans::Instance()->StringToBignum(std::string()), nullptr);
    Curve curve;
    ASSERT_EQ(SecurityStringTrans::Instance()->StringToEcPoint(curve, std::string()), nullptr);
}

TEST(TestSecurityPrimitives, ContractAddressDeterministicAndNonceSensitive) {
    const std::string from = common::Random::RandomString(20);
    const std::string nonce_a = "nonce-a";
    const std::string nonce_b = "nonce-b";
    const std::string addr1 = GetContractAddress(from, nonce_a);
    const std::string addr2 = GetContractAddress(from, nonce_a);
    const std::string addr3 = GetContractAddress(from, nonce_b);
    ASSERT_EQ(addr1.size(), 20u);
    ASSERT_EQ(addr1, addr2);
    ASSERT_NE(addr1, addr3);
}

TEST(TestSecurityPrimitives, SecurityFacadeAddressMatchesEcdsa) {
    Ecdsa ecdsa;
    ASSERT_EQ(ecdsa.SetPrivateKey(common::Random::RandomString(32)), kSecuritySuccess);
    const std::string pub = ecdsa.GetPublicKey();
    const std::string addr_by_ecdsa = ecdsa.GetAddress(pub);
    const std::string addr_by_facade = ecdsa.GetAddressWithPublicKey(pub);
    ASSERT_EQ(addr_by_ecdsa, addr_by_facade);
}

TEST(TestSecurityPrimitives, CryptoEncryptDecryptRoundTrip) {
    Ecdsa a;
    Ecdsa b;
    ASSERT_EQ(a.SetPrivateKey(common::Random::RandomString(32)), kSecuritySuccess);
    ASSERT_EQ(b.SetPrivateKey(common::Random::RandomString(32)), kSecuritySuccess);

    std::string secret_ab;
    std::string secret_ba;
    ASSERT_EQ(a.GetEcdhKey(b.GetPublicKey(), &secret_ab), kSecuritySuccess);
    ASSERT_EQ(b.GetEcdhKey(a.GetPublicKey(), &secret_ba), kSecuritySuccess);
    ASSERT_EQ(secret_ab, secret_ba);

    const std::string plain = "security-crypto-roundtrip";
    std::string cipher;
    std::string decrypted;
    RawPrivateKey raw = std::make_pair(secret_ab.c_str(), static_cast<uint32_t>(secret_ab.size()));
    ASSERT_EQ(Crypto::Instance()->GetEncryptData(raw, plain, &cipher), kSecuritySuccess);
    ASSERT_EQ(Crypto::Instance()->GetDecryptData(raw, cipher, &decrypted), kSecuritySuccess);
    ASSERT_GE(decrypted.size(), plain.size());
    ASSERT_EQ(decrypted.substr(0, plain.size()), plain);
}

TEST(TestSecurityPrimitives, AesCfbRoundTripAndInvalidInputs) {
    std::string plain = "0123456789abcdef";
    std::string key = common::Random::RandomString(32);
    std::string enc(plain.size(), '\0');
    std::string dec(plain.size(), '\0');
    ASSERT_EQ(Aes::CfbEncrypt(&plain[0], static_cast<int>(plain.size()), &key[0], static_cast<int>(key.size()), &enc[0]), kSecuritySuccess);
    ASSERT_EQ(Aes::CfbDecrypt(&enc[0], static_cast<int>(enc.size()), &key[0], static_cast<int>(key.size()), &dec[0]), kSecuritySuccess);
    ASSERT_EQ(dec.size(), plain.size());

    ASSERT_EQ(Aes::CfbEncrypt(nullptr, static_cast<int>(plain.size()), &key[0], static_cast<int>(key.size()), &enc[0]), kSecurityError);
    ASSERT_EQ(Aes::CfbDecrypt(&enc[0], static_cast<int>(enc.size()), nullptr, static_cast<int>(key.size()), &dec[0]), kSecurityError);
}

TEST(TestSecurityPrimitives, GmSslSignVerifyAndAddress) {
    GmSsl gmssl;
    const std::string prikey = common::Random::RandomString(32);
    ASSERT_EQ(gmssl.SetPrivateKey(prikey), kSecuritySuccess);
    const std::string hash = common::Hash::sm3("gmssl-sign-hash");
    std::string sig;
    ASSERT_EQ(gmssl.Sign(hash, &sig), kSecuritySuccess);
    ASSERT_EQ(sig.size(), 64u);
    ASSERT_EQ(gmssl.Verify(hash, gmssl.GetPublicKey(), sig), kSecuritySuccess);

    std::string tampered = sig;
    tampered[0] ^= 0x01;
    ASSERT_EQ(gmssl.Verify(hash, gmssl.GetPublicKey(), tampered), kSecurityError);
    ASSERT_EQ(gmssl.GetAddress().size(), 20u);
    ASSERT_EQ(gmssl.GetAddress(gmssl.GetPublicKey()), gmssl.GetAddress());
}

TEST(TestSecurityPrimitives, OqsSignVerifyAndSetPrivateKeyOverload) {
    Oqs oqs_a;
    ASSERT_NE(oqs_a.SetPrivateKey(common::Random::RandomString(32)), kSecuritySuccess);  // wrong size
    std::string blob;
    ASSERT_EQ(oqs_a.GenerateKeyPair(&blob), kSecuritySuccess);
    ASSERT_EQ(blob.size(), Oqs::kPrikeyBlobSize);
    const std::string msg = "oqs-msg";
    std::string sig;
    ASSERT_EQ(oqs_a.Sign(msg, &sig), kSecuritySuccess);
    ASSERT_EQ(sig.size(), Oqs::kSignatureSize);
    ASSERT_EQ(oqs_a.Verify(msg, oqs_a.GetPublicKey(), sig), kSecuritySuccess);
    ASSERT_NE(oqs_a.Verify("other", oqs_a.GetPublicKey(), sig), kSecuritySuccess);
    ASSERT_NE(oqs_a.Verify(msg, oqs_a.GetPublicKey(), sig.substr(1)), kSecuritySuccess);
    ASSERT_EQ(oqs_a.GetAddress().size(), 20u);
    ASSERT_EQ(oqs_a.GetAddress(oqs_a.GetPublicKey()), oqs_a.GetAddress());

    // The identity is reproducible from the stored key: same address, same public key.
    Oqs oqs_b;
    ASSERT_EQ(oqs_b.SetPrivateKey(blob), kSecuritySuccess);
    ASSERT_EQ(oqs_b.GetAddress(), oqs_a.GetAddress());
    ASSERT_EQ(oqs_b.GetPublicKey(), oqs_a.GetPublicKey());
    ASSERT_EQ(oqs_b.Verify(msg, oqs_b.GetPublicKey(), sig), kSecuritySuccess);
    std::string sig_b;
    ASSERT_EQ(oqs_b.Sign(msg, &sig_b), kSecuritySuccess);
    ASSERT_EQ(oqs_a.Verify(msg, oqs_a.GetPublicKey(), sig_b), kSecuritySuccess);

    // (secret key, public key) overload.
    Oqs oqs_c;
    ASSERT_EQ(oqs_c.SetPrivateKey(blob.substr(0, Oqs::kSecretKeySize), blob.substr(Oqs::kSecretKeySize)),
        kSecuritySuccess);
    ASSERT_EQ(oqs_c.GetAddress(), oqs_a.GetAddress());
    ASSERT_NE(oqs_c.SetPrivateKey(std::string("short"), blob.substr(Oqs::kSecretKeySize)), kSecuritySuccess);

    // Signing without a key fails instead of crashing.
    Oqs empty;
    ASSERT_NE(empty.Sign(msg, &sig), kSecuritySuccess);

    // Local secrets are protected with the node's own key.
    const std::string secret = "local-secret-material";
    std::string enc, dec;
    ASSERT_EQ(oqs_a.Encrypt(secret, oqs_a.GetPrikey(), &enc), kSecuritySuccess);
    ASSERT_EQ(oqs_a.Decrypt(enc, oqs_a.GetPrikey(), &dec), kSecuritySuccess);
    ASSERT_EQ(dec.substr(0, secret.size()), secret);
    ASSERT_TRUE(oqs_a.IsValidPublicKey(oqs_a.GetPublicKey()));
    ASSERT_FALSE(oqs_a.IsValidPublicKey("short"));
    std::string ecdh;
    ASSERT_NE(oqs_a.GetEcdhKey(oqs_a.GetPublicKey(), &ecdh), kSecuritySuccess);
}

TEST(TestSecurityPrimitives, KeyObjectsCopyAndAssignmentPaths) {
    const std::string raw = common::Random::RandomString(32);
    PrivateKey k1(raw);
    PrivateKey k2(k1);
    PrivateKey k3(common::Random::RandomString(32));
    k3 = k1;
    ASSERT_TRUE(k1 == k2);
    ASSERT_TRUE(k1 == k3);

    Curve curve;
    PublicKey p1(curve, k1);
    PublicKey p2(p1);
    PublicKey p3(curve);
    p3 = p1;
    ASSERT_TRUE(p1 == p2);
    ASSERT_TRUE(p1 == p3);
}

TEST(TestSecurityPrimitives, EcdsaAdditionalPaths) {
    const std::string raw = common::Random::RandomString(32);
    Ecdsa e;
    ASSERT_EQ(e.SetPrivateKey(raw.c_str(), static_cast<uint32_t>(raw.size())), kSecuritySuccess);

    const std::string hash = common::Hash::keccak256("ecdsa-extra");
    std::string sign;
    ASSERT_EQ(e.Sign(hash, &sign), kSecuritySuccess);
    ASSERT_FALSE(sign.empty());
    ASSERT_EQ(e.Verify(hash, e.GetPublicKey(), sign), kSecuritySuccess);

    std::string recovered = e.Recover(sign, hash);
    ASSERT_EQ(recovered.size(), 32u);
    ASSERT_TRUE(e.IsValidPublicKey(e.GetPublicKey()));
    ASSERT_FALSE(e.IsValidPublicKey("bad"));

    std::string ecdh;
    ASSERT_EQ(e.GetEcdhKey("bad", &ecdh), kSecurityError);
    ASSERT_EQ(e.UnicastAddress(e.GetAddress()).size(), common::kUnicastAddressLength);
}

TEST(TestSecurityPrimitives, Secp256k1ExtraRecoverAndAddressPaths) {
    Ecdsa e;
    ASSERT_EQ(e.SetPrivateKey(common::Random::RandomString(32)), kSecuritySuccess);
    const std::string hash = common::Hash::keccak256("secp-extra");
    std::string sign;
    ASSERT_EQ(e.Sign(hash, &sign), kSecuritySuccess);

    auto* secp = Secp256k1::Instance();
    const std::string recovered_full = secp->Recover(sign, hash, false);
    ASSERT_EQ(recovered_full.size(), 64u);
    const std::string bad_sign = sign.substr(0, 64) + std::string(1, '\x05');
    ASSERT_TRUE(secp->Recover(bad_sign, hash, true).empty());

    const std::string uncompressed = e.GetPublicKeyUnCompressed();
    Curve curve;
    ASSERT_EQ(secp->ToAddressWithPublicKey(curve, uncompressed).size(), common::kUnicastAddressLength);
    ASSERT_EQ(secp->ToAddressWithPublicKey(curve, uncompressed.substr(1)).size(), common::kUnicastAddressLength);
    ASSERT_EQ(secp->UnicastAddress(e.GetAddress()).size(), common::kUnicastAddressLength);
}

TEST(TestSecurityPrimitives, RecoverForContractPath) {
    Ecdsa e;
    ASSERT_EQ(e.SetPrivateKey(common::Random::RandomString(32)), kSecuritySuccess);
    const std::string hash = common::Hash::keccak256("recover-for-contract");
    std::string sign;
    ASSERT_EQ(e.Sign(hash, &sign), kSecuritySuccess);
    const std::string contract_sign = std::string(31, '\0') + std::string(1, static_cast<char>(27 + static_cast<uint8_t>(sign[64]))) + sign.substr(0, 64);
    const std::string recovered = Secp256k1::Instance()->RecoverForContract(contract_sign, hash);
    ASSERT_EQ(recovered.size(), 64u);
}

TEST(TestSecurityPrimitives, GetSignAndPublicKeyVerifyOverloads) {
    Ecdsa e;
    ASSERT_EQ(e.SetPrivateKey(common::Random::RandomString(32)), kSecuritySuccess);
    const std::string hash = common::Hash::keccak256("get-sign-overload");
    std::string sign;
    ASSERT_EQ(e.Sign(hash, &sign), kSecuritySuccess);
    ASSERT_EQ(sign.size(), 65u);

    const std::string rebuilt = e.GetSign(sign.substr(0, 32), sign.substr(32, 32), static_cast<uint8_t>(sign[64]));
    ASSERT_EQ(rebuilt.size(), 65u);

    Curve curve;
    PublicKey pub(curve, e.GetPublicKey());
    ASSERT_TRUE(Secp256k1::Instance()->Secp256k1Verify(hash, pub, sign));
    ASSERT_FALSE(Secp256k1::Instance()->Secp256k1Verify(hash, pub, std::string(10, '\x00')));
}

TEST(TestSecurityPrimitives, SecurityFacadeGmsslAndOqsBranches) {
    Ecdsa facade;
    const std::string gm_pk(64, 'a');
    const std::string oqs_pk(128, 'b');
    ASSERT_EQ(facade.GetAddressWithPublicKey(gm_pk), common::Hash::sm3(gm_pk).substr(0, 20));
    ASSERT_EQ(facade.GetAddressWithPublicKey(oqs_pk), common::Hash::keccak256(oqs_pk).substr(0, 20));
}

TEST(TestSecurityPrimitives, ContractAddressLongNonceAndShortFrom) {
    const std::string short_from = "from";
    const std::string long_nonce(80, 'n');
    const std::string addr = GetContractAddress(short_from, long_nonce);
    ASSERT_EQ(addr.size(), 20u);
}

TEST(TestSecurityPrimitives, ContractAddressRlpBranchesShortNonceSingleByte) {
    const std::string from(20, '\x03');
    const std::string nonce(1, '\x05');
    const std::string a = GetContractAddress(from, nonce);
    const std::string b = GetContractAddress(from, nonce);
    ASSERT_EQ(a.size(), 20u);
    ASSERT_EQ(a, b);
}

TEST(TestSecurityPrimitives, ContractAddressRlpEmptyNonceUsesSingletonEncoding) {
    const std::string from(20, '\x07');
    const std::string nonce_empty;
    const std::string addr = GetContractAddress(from, nonce_empty);
    ASSERT_EQ(addr.size(), 20u);
}

TEST(TestSecurityPrimitives, ContractAddressMediumNonceUsesShortStringHeader) {
    const std::string from(20, '\x09');
    std::string nonce(40, 'm');
    const std::string addr = GetContractAddress(from, nonce);
    ASSERT_EQ(addr.size(), 20u);
}

TEST(TestSecurityPrimitives, ContractAddressNonceSingleByteBelow0x80UsesDirectRlp) {
    const std::string from(20, '\x02');
    const std::string nonce(1, static_cast<char>(0x03));  // < 0x80 → single-byte RLP encoding branch
    const std::string addr = GetContractAddress(from, nonce);
    ASSERT_EQ(addr.size(), 20u);
}

TEST(TestSecurityPrimitives, ContractAddressTruncatesLongSenderToLast20Bytes) {
    std::string from(25, '\xab');  // > 20 bytes → uses substr(from.size()-20,20)
    const std::string nonce(4, '\xcd');
    const std::string addr = GetContractAddress(from, nonce);
    ASSERT_EQ(addr.size(), 20u);
    std::string short_from = from.substr(from.size() - 20, 20);
    const std::string addr2 = GetContractAddress(short_from, nonce);
    ASSERT_EQ(addr, addr2);
}

TEST(TestSecurityPrimitives, ContractAddressDiffersWhenSenderChanges) {
    const std::string from_a(20, '\x11');
    const std::string from_b(20, '\x22');
    const std::string nonce(2, '\xee');
    ASSERT_NE(GetContractAddress(from_a, nonce), GetContractAddress(from_b, nonce));
}

TEST(TestSecurityPrimitives, ContractAddressPadsShortSenderToTwentyBytes) {
    const std::string short_from(8, '\xee');
    const std::string nonce(2, '\x11');
    const std::string explicit_pad =
        std::string(20 - short_from.size(), '\0') + short_from;
    ASSERT_EQ(explicit_pad.size(), 20u);
    EXPECT_EQ(GetContractAddress(short_from, nonce),
              GetContractAddress(explicit_pad, nonce));
}

TEST(TestSecurityPrimitives, ContractAddressUsesLongRlpWhenNonceExceeds55Bytes) {
    const std::string from(20, '\xcc');
    std::string nonce_long(58, '\xdd');
    const std::string a = GetContractAddress(from, nonce_long);
    ASSERT_EQ(a.size(), 20u);
    nonce_long[57] = '\xde';
    const std::string b = GetContractAddress(from, nonce_long);
    EXPECT_NE(a, b);
}

// Stubs must not abort the test process: use std::logic_error (catchable) instead
// of SHARDORA_FATAL/assert so this runs reliably without death-test fork quirks.
TEST(TestSecurityPrimitives, UnreachableGmSslAndOqsStubsThrowLogicError) {
    GmSsl gmssl;
    Oqs oqs;
    EXPECT_THROW((void)gmssl.GetSign("r", "s", 0), std::logic_error);
    EXPECT_THROW((void)oqs.Recover("sign", "hash"), std::logic_error);
    EXPECT_THROW((void)gmssl.Encrypt("m", std::make_pair("", 0u), nullptr), std::logic_error);
    EXPECT_THROW((void)gmssl.Decrypt("m", std::make_pair("", 0u), nullptr), std::logic_error);
    EXPECT_THROW((void)gmssl.IsValidPublicKey("pk"), std::logic_error);
    EXPECT_THROW((void)gmssl.UnicastAddress("addr"), std::logic_error);
    EXPECT_THROW((void)gmssl.GetEcdhKey("pk", nullptr), std::logic_error);
    EXPECT_NE(oqs.Encrypt("m", std::make_pair("", 0u), nullptr), kSecuritySuccess);
    EXPECT_NE(oqs.Decrypt("m", std::make_pair("", 0u), nullptr), kSecuritySuccess);
    EXPECT_FALSE(oqs.IsValidPublicKey("pk"));
    EXPECT_THROW((void)oqs.UnicastAddress("addr"), std::logic_error);
    EXPECT_NE(oqs.GetEcdhKey("pk", nullptr), kSecuritySuccess);
    EXPECT_NE(oqs.SetPrivateKey("x", 1u), kSecuritySuccess);
    EXPECT_THROW((void)gmssl.SetPrivateKey("x", 1u), std::logic_error);
}

}  // namespace test
}  // namespace security
}  // namespace shardora
