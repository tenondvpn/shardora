#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>

namespace shardora {
namespace bls {
namespace lattice {

static_assert(__BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__, "little-endian only");

// Self-contained SHAKE256 (FIPS 202) so the prototype has no OpenSSL dependency.
class Shake256 {
public:
    Shake256() { memset(st_, 0, sizeof(st_)); }

    void Absorb(const void* data, size_t n) {
        auto* d = static_cast<const uint8_t*>(data);
        auto* b = reinterpret_cast<uint8_t*>(st_);
        while (n > 0) {
            size_t take = kRate - pos_ < n ? kRate - pos_ : n;
            for (size_t i = 0; i < take; ++i) {
                b[pos_ + i] ^= d[i];
            }

            pos_ += take;
            d += take;
            n -= take;
            if (pos_ == kRate) {
                Permute();
                pos_ = 0;
            }
        }
    }

    void AbsorbU32(uint32_t v) { Absorb(&v, sizeof(v)); }
    void AbsorbU64(uint64_t v) { Absorb(&v, sizeof(v)); }

    void Finalize() {
        auto* b = reinterpret_cast<uint8_t*>(st_);
        b[pos_] ^= 0x1F;
        b[kRate - 1] ^= 0x80;
        Permute();
        pos_ = 0;
    }

    void Squeeze(void* out, size_t n) {
        auto* o = static_cast<uint8_t*>(out);
        auto* b = reinterpret_cast<uint8_t*>(st_);
        while (n > 0) {
            if (pos_ == kRate) {
                Permute();
                pos_ = 0;
            }

            size_t take = kRate - pos_ < n ? kRate - pos_ : n;
            memcpy(o, b + pos_, take);
            pos_ += take;
            o += take;
            n -= take;
        }
    }

    uint64_t SqueezeU64() {
        uint64_t v;
        Squeeze(&v, sizeof(v));
        return v;
    }

private:
    static constexpr size_t kRate = 136;

    static uint64_t Rotl(uint64_t x, int s) { return (x << s) | (x >> (64 - s)); }

    void Permute() {
        static const uint64_t kRc[24] = {
            0x0000000000000001ULL, 0x0000000000008082ULL, 0x800000000000808aULL,
            0x8000000080008000ULL, 0x000000000000808bULL, 0x0000000080000001ULL,
            0x8000000080008081ULL, 0x8000000000008009ULL, 0x000000000000008aULL,
            0x0000000000000088ULL, 0x0000000080008009ULL, 0x000000008000000aULL,
            0x000000008000808bULL, 0x800000000000008bULL, 0x8000000000008089ULL,
            0x8000000000008003ULL, 0x8000000000008002ULL, 0x8000000000000080ULL,
            0x000000000000800aULL, 0x800000008000000aULL, 0x8000000080008081ULL,
            0x8000000000008080ULL, 0x0000000080000001ULL, 0x8000000080008008ULL};
        static const int kRot[24] = {1,  3,  6,  10, 15, 21, 28, 36, 45, 55, 2,  14,
                                     27, 41, 56, 8,  25, 43, 62, 18, 39, 61, 20, 44};
        static const int kPi[24] = {10, 7,  11, 17, 18, 3, 5,  16, 8,  21, 24, 4,
                                    15, 23, 19, 13, 12, 2, 20, 14, 22, 9,  6,  1};
        uint64_t bc[5];
        for (int round = 0; round < 24; ++round) {
            for (int i = 0; i < 5; ++i) {
                bc[i] = st_[i] ^ st_[i + 5] ^ st_[i + 10] ^ st_[i + 15] ^ st_[i + 20];
            }

            for (int i = 0; i < 5; ++i) {
                uint64_t t = bc[(i + 4) % 5] ^ Rotl(bc[(i + 1) % 5], 1);
                for (int j = 0; j < 25; j += 5) {
                    st_[j + i] ^= t;
                }
            }

            uint64_t t = st_[1];
            for (int i = 0; i < 24; ++i) {
                int j = kPi[i];
                bc[0] = st_[j];
                st_[j] = Rotl(t, kRot[i]);
                t = bc[0];
            }

            for (int j = 0; j < 25; j += 5) {
                for (int i = 0; i < 5; ++i) {
                    bc[i] = st_[j + i];
                }

                for (int i = 0; i < 5; ++i) {
                    st_[j + i] ^= (~bc[(i + 1) % 5]) & bc[(i + 2) % 5];
                }
            }

            st_[0] ^= kRc[round];
        }
    }

    uint64_t st_[25];
    size_t pos_ = 0;
};

}  // namespace lattice
}  // namespace bls
}  // namespace shardora
