#pragma once

#include <cmath>
#include <cstdint>
#include <stdexcept>

#include "bls/lattice/zq_math.h"

namespace shardora {
namespace bls {
namespace lattice {

static const char kSuiteId[] = "STD_LWE_SIS_V1";

struct Params {
    uint32_t k = 0;
    uint32_t m = 0;
    uint32_t n = 0;
    uint32_t t = 0;
    uint32_t f = 0;
    uint32_t kappa = 0;
    uint32_t c_bits = 0;
    uint32_t gamma = 0;
    uint32_t eta = 20;
    uint32_t q_bits = 0;
    uint32_t sig_bits = 0;
    uint64_t q = 0;
    uint64_t mask = 0;
    uint64_t beta_z_inf = 0;
    double sigma_y = 0;
    double beta_z_l2 = 0;
};

inline bool IsPrime(uint64_t n) {
    if (n < 2) {
        return false;
    }

    for (uint64_t p : {2ULL, 3ULL, 5ULL, 7ULL, 11ULL, 13ULL, 17ULL, 19ULL, 23ULL, 29ULL, 31ULL, 37ULL}) {
        if (n % p == 0) {
            return n == p;
        }
    }

    uint64_t d = n - 1;
    int s = 0;
    while ((d & 1) == 0) {
        d >>= 1;
        ++s;
    }

    auto mul = [n](uint64_t a, uint64_t b) { return (uint64_t)((u128)a * b % n); };
    for (uint64_t a : {2ULL, 3ULL, 5ULL, 7ULL, 11ULL, 13ULL, 17ULL, 19ULL, 23ULL, 29ULL, 31ULL, 37ULL}) {
        uint64_t x = 1, base = a % n, e = d;
        while (e > 0) {
            if (e & 1) {
                x = mul(x, base);
            }

            base = mul(base, base);
            e >>= 1;
        }

        if (x == 1 || x == n - 1) {
            continue;
        }

        bool composite = true;
        for (int i = 0; i < s - 1; ++i) {
            x = mul(x, x);
            if (x == n - 1) {
                composite = false;
                break;
            }
        }

        if (composite) {
            return false;
        }
    }

    return true;
}

// Mirrors tools/estimate_params.py:derive(). Does not evaluate LWE/SIS hardness.
inline Params DeriveParams(
        uint32_t k, uint32_t m, uint32_t n, uint32_t t, uint32_t f,
        uint32_t kappa, uint32_t c_bits, uint64_t qmax) {
    if (c_bits == 0 || c_bits > 8 || t <= f || t > n) {
        throw std::invalid_argument("bad threshold or c_bits");
    }

    Params p;
    p.k = k; p.m = m; p.n = n; p.t = t; p.f = f; p.kappa = kappa; p.c_bits = c_bits;
    const double sigma_e = std::sqrt(p.eta / 2.0);
    const double renyi = 64.0, fail = 0.1;
    const double h = (double)n - f;
    const double s2 = std::sqrt((double)k * (h * 2.0 / 3.0 * 1.2 + (double)f * f)) * 1.1;
    const double c_max = (double)((1u << c_bits) - 1);
    const double v = c_max * s2;
    const double sigma_tot = v * std::sqrt(renyi * (double)qmax * kappa / 2.0);
    p.sigma_y = sigma_tot / std::sqrt((double)(t - f));
    const double sigma_z = p.sigma_y * std::sqrt((double)n);
    const double bz = 7.0 * sigma_z + c_max * n;
    const double e_ce = (c_max / 2.0) * 0.7979 * std::sqrt((double)n) * sigma_e;
    p.gamma = (uint32_t)std::ceil(std::log2(m * kappa * e_ce / fail));
    p.q_bits = std::max((uint32_t)std::ceil(std::log2(4 * bz)) + 4, p.gamma + 4);
    if (p.q_bits > 47) {
        throw std::invalid_argument("q needs more than 47 bits; MulMod unsupported");
    }

    p.mask = (1ULL << p.q_bits) - 1;
    p.q = p.mask;
    while (!IsPrime(p.q)) {
        p.q -= 2;
    }

    p.beta_z_inf = (uint64_t)std::ceil(bz);
    p.beta_z_l2 = sigma_z * (std::sqrt((double)k) + 7.0) + c_max * s2;
    p.sig_bits = (uint32_t)std::ceil(std::log2(2.0 * bz + 1));
    return p;
}

inline Params ParamsK1024() { return DeriveParams(1024, 1024, 64, 43, 12, 16, 8, 1u << 20); }
inline Params ParamsK1536() { return DeriveParams(1536, 1536, 64, 43, 12, 16, 8, 1u << 20); }
inline Params ParamsTiny() { return DeriveParams(64, 64, 8, 6, 1, 16, 8, 1u << 10); }

inline Mat DeriveMatrix(
        const std::array<uint8_t, 32>& seed, const char* domain,
        uint32_t rows, uint32_t cols, uint64_t q, uint64_t mask) {
    Shake256 s;
    s.Absorb(seed.data(), seed.size());
    s.Absorb(domain, std::strlen(domain));
    s.AbsorbU32(rows);
    s.AbsorbU32(cols);
    s.Finalize();
    Mat a;
    a.rows = rows;
    a.cols = cols;
    a.d.resize((size_t)rows * cols);
    for (auto& x : a.d) {
        x = SampleModQ(&s, q, mask);
    }

    return a;
}

}  // namespace lattice
}  // namespace bls
}  // namespace shardora
