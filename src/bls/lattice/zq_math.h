#pragma once

#include <array>
#include <cmath>
#include <cstdint>
#include <random>
#include <vector>

#include "bls/lattice/shake256.h"

namespace shardora {
namespace bls {
namespace lattice {

using Vec = std::vector<uint64_t>;
using u128 = unsigned __int128;

struct Mat {
    uint32_t rows = 0;
    uint32_t cols = 0;
    std::vector<uint64_t> d;

    const uint64_t* Row(uint32_t i) const { return d.data() + (size_t)i * cols; }
    uint64_t* Row(uint32_t i) { return d.data() + (size_t)i * cols; }
};

inline uint64_t AddMod(uint64_t a, uint64_t b, uint64_t q) {
    uint64_t s = a + b;
    return s >= q ? s - q : s;
}

inline uint64_t SubMod(uint64_t a, uint64_t b, uint64_t q) { return a >= b ? a - b : a + q - b; }

// Requires a, b < q < 2^48: the double quotient estimate is off by at most 1,
// and the wrapped 64-bit remainder is then fixed with one conditional step.
inline uint64_t MulMod(uint64_t a, uint64_t b, uint64_t q) {
    uint64_t qq = (uint64_t)((double)a * (double)b / (double)q);
    int64_t r = (int64_t)(a * b - qq * q);
    if (r < 0) {
        r += (int64_t)q;
    } else if (r >= (int64_t)q) {
        r -= (int64_t)q;
    }

    return (uint64_t)r;
}

inline uint64_t PowMod(uint64_t a, uint64_t e, uint64_t q) {
    uint64_t r = 1;
    a %= q;
    while (e > 0) {
        if (e & 1) {
            r = MulMod(r, a, q);
        }

        a = MulMod(a, a, q);
        e >>= 1;
    }

    return r;
}

// q must be prime.
inline uint64_t InvMod(uint64_t a, uint64_t q) { return PowMod(a, q - 2, q); }

// Representative in [-(q-1)/2, (q-1)/2] for odd q.
inline int64_t CenterMod(uint64_t x, uint64_t q) {
    return x > (q - 1) / 2 ? (int64_t)x - (int64_t)q : (int64_t)x;
}

inline uint64_t FromSigned(int64_t v, uint64_t q) {
    return v < 0 ? q - ((uint64_t)(-v) % q) : (uint64_t)v % q;
}

inline void VecAddInPlace(Vec* a, const Vec& b, uint64_t q) {
    for (size_t i = 0; i < a->size(); ++i) {
        (*a)[i] = AddMod((*a)[i], b[i], q);
    }
}

inline void VecMulAddInPlace(Vec* acc, const Vec& x, uint64_t scalar, uint64_t q) {
    for (size_t i = 0; i < acc->size(); ++i) {
        (*acc)[i] = AddMod((*acc)[i], MulMod(x[i], scalar, q), q);
    }
}

// out = A * x mod q. Products are < 2^(2*bits(q)); with q < 2^50 and cols < 2^20
// the 128-bit accumulator cannot overflow, so one reduction per row suffices.
inline void MatVec(const Mat& a, const Vec& x, uint64_t q, Vec* out) {
    out->assign(a.rows, 0);
    for (uint32_t i = 0; i < a.rows; ++i) {
        const uint64_t* row = a.Row(i);
        u128 acc = 0;
        for (uint32_t j = 0; j < a.cols; ++j) {
            acc += (u128)row[j] * x[j];
        }

        (*out)[i] = (uint64_t)(acc % q);
    }
}

// Lagrange coefficients at 0 for evaluation points alpha = index + 1.
inline Vec LagrangeAtZero(const std::vector<uint32_t>& set, uint64_t q) {
    Vec lambda(set.size());
    for (size_t i = 0; i < set.size(); ++i) {
        uint64_t num = 1;
        uint64_t den = 1;
        uint64_t ai = set[i] + 1;
        for (size_t j = 0; j < set.size(); ++j) {
            if (i == j) {
                continue;
            }

            uint64_t aj = set[j] + 1;
            num = MulMod(num, aj, q);
            den = MulMod(den, SubMod(aj, ai, q), q);
        }

        lambda[i] = MulMod(num, InvMod(den, q), q);
    }

    return lambda;
}

inline uint64_t SampleModQ(Shake256* s, uint64_t q, uint64_t mask) {
    while (true) {
        uint64_t v = s->SqueezeU64() & mask;
        if (v < q) {
            return v;
        }
    }
}

// Prototype randomness only. Production must draw from the OS CSPRNG.
class Rng {
public:
    explicit Rng(uint64_t seed) : g_(seed) {}

    uint64_t U64() { return g_(); }

    uint64_t Uniform(uint64_t bound) {
        uint64_t lim = UINT64_MAX - UINT64_MAX % bound;
        uint64_t v;
        do {
            v = g_();
        } while (v >= lim);
        return v % bound;
    }

    // Centered binomial with variance eta/2 (eta <= 32).
    int64_t Cbd(uint32_t eta) {
        uint64_t r = g_();
        uint64_t mask = (1ULL << eta) - 1;
        return (int64_t)__builtin_popcountll(r & mask) -
               (int64_t)__builtin_popcountll((r >> 32) & mask);
    }

    int64_t Ternary() { return (int64_t)Uniform(3) - 1; }

    int64_t Gauss(double sigma) {
        std::normal_distribution<double> d(0.0, sigma);
        return (int64_t)std::llround(d(g_));
    }

private:
    std::mt19937_64 g_;
};

}  // namespace lattice
}  // namespace bls
}  // namespace shardora
