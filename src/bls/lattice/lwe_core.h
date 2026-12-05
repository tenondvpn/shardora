#pragma once

// M1 prototype: in-process simulation of the VSS-DKG and t-of-n threshold signature
// from docs/LWE_SIS_PQ_THRESHOLD_DESIGN.md. Not wired into the node; uses a
// non-cryptographic RNG and no network. Build:
//   c++ -std=c++17 -O3 -march=native -I src src/bls/lattice/bench/lwe_bench.cc

#include <algorithm>
#include <array>
#include <chrono>
#include <string>
#include <vector>

#include "bls/lattice/lwe_params.h"

namespace shardora {
namespace bls {
namespace lattice {

using Seed32 = std::array<uint8_t, 32>;

inline double NowMs() {
    return std::chrono::duration<double, std::milli>(
        std::chrono::steady_clock::now().time_since_epoch()).count();
}

struct GroupKey {
    Params p;
    Mat A;
    Vec pk;
    std::vector<Vec> B;
};

struct NodeKeys {
    std::vector<Vec> sk;
    std::vector<std::vector<Seed32>> pair_seed;
};

struct DkgResult {
    GroupKey gk;
    NodeKeys nk;
    std::vector<uint32_t> qual;
    std::vector<uint32_t> excluded;
    double deal_ms_per_dealer = 0;
    double verify_ms_per_receiver = 0;
};

struct Dealt {
    std::vector<Vec> C;
    std::vector<Vec> v;
    std::vector<Vec> u;
};

inline Vec EvalPoly(const std::vector<Vec>& coef, uint64_t alpha, uint64_t q) {
    Vec r = coef.back();
    for (int l = (int)coef.size() - 2; l >= 0; --l) {
        for (size_t i = 0; i < r.size(); ++i) {
            r[i] = AddMod(MulMod(r[i], alpha, q), coef[l][i], q);
        }
    }

    return r;
}

inline Vec SumC(const std::vector<Vec>& C, uint64_t alpha, uint64_t q) {
    Vec out(C[0].size(), 0);
    uint64_t pw = 1;
    for (size_t l = 0; l < C.size(); ++l) {
        VecMulAddInPlace(&out, C[l], pw, q);
        pw = MulMod(pw, alpha, q);
    }

    return out;
}

// Only the constant terms are short; higher-degree coefficients are uniform so that
// t-1 shares reveal nothing about the constant term.
inline Dealt Deal(const Params& p, const Mat& A, Rng* rng) {
    std::vector<Vec> a(p.t, Vec(p.k)), b(p.t, Vec(p.m));
    for (auto& x : a[0]) {
        x = FromSigned(rng->Ternary(), p.q);
    }

    for (auto& x : b[0]) {
        x = FromSigned(rng->Cbd(p.eta), p.q);
    }

    for (uint32_t l = 1; l < p.t; ++l) {
        for (auto& x : a[l]) {
            x = rng->Uniform(p.q);
        }

        for (auto& x : b[l]) {
            x = rng->Uniform(p.q);
        }
    }

    Dealt d;
    d.C.resize(p.t);
    for (uint32_t l = 0; l < p.t; ++l) {
        MatVec(A, a[l], p.q, &d.C[l]);
        VecAddInPlace(&d.C[l], b[l], p.q);
    }

    d.v.resize(p.n);
    d.u.resize(p.n);
    for (uint32_t j = 0; j < p.n; ++j) {
        d.v[j] = EvalPoly(a, j + 1, p.q);
        d.u[j] = EvalPoly(b, j + 1, p.q);
    }

    return d;
}

// A*v + u == sum_l alpha^l C_l (mod q), exact over Z_q.
inline bool CheckShare(const Params& p, const Mat& A, const Dealt& d, uint32_t j) {
    Vec lhs;
    MatVec(A, d.v[j], p.q, &lhs);
    VecAddInPlace(&lhs, d.u[j], p.q);
    return lhs == SumC(d.C, j + 1, p.q);
}

inline bool BatchCheck(
        const Params& p, const Mat& A, const std::vector<Dealt>& dealt, uint32_t j, Rng* rng) {
    Vec vsum(p.k, 0), usum(p.m, 0), rhs(p.m, 0);
    for (const auto& d : dealt) {
        uint64_t r = 1 + rng->Uniform(p.q - 1);
        VecMulAddInPlace(&vsum, d.v[j], r, p.q);
        VecMulAddInPlace(&usum, d.u[j], r, p.q);
        VecMulAddInPlace(&rhs, SumC(d.C, j + 1, p.q), r, p.q);
    }

    Vec lhs;
    MatVec(A, vsum, p.q, &lhs);
    VecAddInPlace(&lhs, usum, p.q);
    return lhs == rhs;
}

// corrupt_dealer/corrupt_receiver >= 0 flips one coordinate of that dealer's share after
// it committed, to exercise the complaint path.
inline DkgResult RunDkg(
        const Params& p, const Seed32& seed_a, Rng* rng,
        int corrupt_dealer = -1, int corrupt_receiver = -1) {
    DkgResult res;
    res.gk.p = p;
    res.gk.A = DeriveMatrix(seed_a, "LWE", p.m, p.k, p.q, p.mask);
    const Mat& A = res.gk.A;

    std::vector<Dealt> dealt;
    dealt.reserve(p.n);
    double t0 = NowMs();
    for (uint32_t i = 0; i < p.n; ++i) {
        dealt.push_back(Deal(p, A, rng));
    }

    res.deal_ms_per_dealer = (NowMs() - t0) / p.n;
    if (corrupt_dealer >= 0) {
        auto& x = dealt[corrupt_dealer].v[corrupt_receiver][0];
        x = AddMod(x, 1, p.q);
    }

    std::vector<bool> bad(p.n, false);
    t0 = NowMs();
    for (uint32_t j = 0; j < p.n; ++j) {
        if (BatchCheck(p, A, dealt, j, rng)) {
            continue;
        }

        for (uint32_t i = 0; i < p.n; ++i) {
            if (!CheckShare(p, A, dealt[i], j)) {
                bad[i] = true;
            }
        }
    }

    res.verify_ms_per_receiver = (NowMs() - t0) / p.n;
    for (uint32_t i = 0; i < p.n; ++i) {
        (bad[i] ? res.excluded : res.qual).push_back(i);
    }

    res.gk.pk.assign(p.m, 0);
    res.nk.sk.assign(p.n, Vec(p.k, 0));
    res.gk.B.assign(p.n, Vec(p.m, 0));
    for (uint32_t i : res.qual) {
        VecAddInPlace(&res.gk.pk, dealt[i].C[0], p.q);
        for (uint32_t j = 0; j < p.n; ++j) {
            VecAddInPlace(&res.nk.sk[j], dealt[i].v[j], p.q);
            VecAddInPlace(&res.gk.B[j], SumC(dealt[i].C, j + 1, p.q), p.q);
        }
    }

    res.nk.pair_seed.assign(p.n, std::vector<Seed32>(p.n));
    for (uint32_t i = 0; i < p.n; ++i) {
        for (uint32_t j = i + 1; j < p.n; ++j) {
            for (auto& byte : res.nk.pair_seed[i][j]) {
                byte = (uint8_t)rng->U64();
            }
        }
    }

    return res;
}

struct Slot {
    uint64_t id = 0;
    bool used = false;
    std::vector<std::vector<Vec>> y;
    std::vector<std::vector<Vec>> w;
};

inline Slot NewSlot(const Params& p, uint64_t id) {
    Slot s;
    s.id = id;
    s.y.resize(p.n);
    s.w.resize(p.n);
    return s;
}

inline void PresignNode(const GroupKey& gk, uint32_t node, Slot* slot, Rng* rng) {
    const Params& p = gk.p;
    const int64_t bound = (int64_t)std::ceil(std::sqrt(3.0) * p.sigma_y);
    auto& ys = slot->y[node];
    auto& ws = slot->w[node];
    ys.assign(p.kappa, Vec(p.k));
    ws.assign(p.kappa, Vec());
    for (uint32_t r = 0; r < p.kappa; ++r) {
        for (auto& x : ys[r]) {
            x = FromSigned((int64_t)rng->Uniform(2 * (uint64_t)bound + 1) - bound, p.q);
        }

        MatVec(gk.A, ys[r], p.q, &ws[r]);
    }
}

struct Signature {
    Seed32 ctilde{};
    std::vector<Vec> Z;
};

inline uint32_t HighBits(uint64_t w, uint32_t gamma) {
    return (uint32_t)((w + (1ULL << (gamma - 1))) >> gamma);
}

inline Seed32 ChallengeHash(
        const Params& p, uint64_t epoch, const std::vector<Vec>& W, const Vec& pk,
        const std::string& msg) {
    Shake256 s;
    s.Absorb(kSuiteId, sizeof(kSuiteId) - 1);
    s.AbsorbU64(epoch);
    for (const auto& w : W) {
        for (uint64_t x : w) {
            s.AbsorbU32(HighBits(x, p.gamma));
        }
    }

    for (uint64_t x : pk) {
        s.AbsorbU64(x);
    }

    s.AbsorbU64(msg.size());
    s.Absorb(msg.data(), msg.size());
    s.Finalize();
    Seed32 out;
    s.Squeeze(out.data(), out.size());
    return out;
}

inline std::vector<uint64_t> ExpandChallenge(const Params& p, const Seed32& ctilde) {
    Shake256 s;
    s.Absorb(ctilde.data(), ctilde.size());
    s.Finalize();
    std::vector<uint64_t> c(p.kappa);
    for (auto& x : c) {
        uint8_t b;
        s.Squeeze(&b, 1);
        x = b & ((1u << p.c_bits) - 1);
    }

    return c;
}

inline bool Verify(
        const GroupKey& gk, uint64_t epoch, const std::string& msg, const Signature& sig) {
    const Params& p = gk.p;
    if (sig.Z.size() != p.kappa) {
        return false;
    }

    for (const auto& z : sig.Z) {
        if (z.size() != p.k) {
            return false;
        }

        double l2 = 0;
        for (uint64_t x : z) {
            if (x >= p.q) {
                return false;
            }

            int64_t c = CenterMod(x, p.q);
            if ((uint64_t)std::llabs(c) > p.beta_z_inf) {
                return false;
            }

            l2 += (double)c * (double)c;
        }

        if (std::sqrt(l2) > p.beta_z_l2) {
            return false;
        }
    }

    auto c = ExpandChallenge(p, sig.ctilde);
    std::vector<Vec> Wp(p.kappa);
    for (uint32_t r = 0; r < p.kappa; ++r) {
        MatVec(gk.A, sig.Z[r], p.q, &Wp[r]);
        const uint64_t cr = c[r];
        for (uint32_t i = 0; i < p.m; ++i) {
            Wp[r][i] = SubMod(Wp[r][i], MulMod(cr, gk.pk[i], p.q), p.q);
        }
    }

    return ChallengeHash(p, epoch, Wp, gk.pk, msg) == sig.ctilde;
}

inline Vec PairMask(const Params& p, const Seed32& seed, uint64_t slot, uint32_t r) {
    Shake256 s;
    s.Absorb(seed.data(), seed.size());
    s.AbsorbU64(slot);
    s.AbsorbU32(r);
    s.Finalize();
    Vec v(p.k);
    for (auto& x : v) {
        x = SampleModQ(&s, p.q, p.mask);
    }

    return v;
}

// z_{i,r} = y_{i,r} + lambda_i*c_r*sk_i + sum_{j>i} PRF_ij - sum_{j<i} PRF_ji   (mod q)
inline std::vector<Vec> NodeResponse(
        const Params& p, const NodeKeys& nk, const std::vector<uint32_t>& S, uint32_t i,
        uint64_t lambda_i, const std::vector<uint64_t>& c, const std::vector<Vec>& y,
        uint64_t slot_id) {
    std::vector<Vec> z(p.kappa);
    for (uint32_t r = 0; r < p.kappa; ++r) {
        z[r] = y[r];
        VecMulAddInPlace(&z[r], nk.sk[i], MulMod(lambda_i, c[r], p.q), p.q);
    }

    for (uint32_t j : S) {
        if (j == i) {
            continue;
        }

        const Seed32& seed = i < j ? nk.pair_seed[i][j] : nk.pair_seed[j][i];
        for (uint32_t r = 0; r < p.kappa; ++r) {
            Vec m = PairMask(p, seed, slot_id, r);
            for (uint32_t x = 0; x < p.k; ++x) {
                z[r][x] = i < j ? AddMod(z[r][x], m[x], p.q) : SubMod(z[r][x], m[x], p.q);
            }
        }
    }

    return z;
}

struct SignTiming {
    double respond_ms_per_node = 0;
    double total_ms = 0;
};

// Returns false for a reused slot, missing presign data, or when the self-check fails
// (HighBits boundary miss, too few signers). The slot is consumed in all cases.
inline bool TrySign(
        const GroupKey& gk, const NodeKeys& nk, uint64_t epoch, const std::string& msg,
        const std::vector<uint32_t>& S, Slot* slot, Signature* sig, SignTiming* timing = nullptr) {
    const Params& p = gk.p;
    if (slot->used || S.empty()) {
        return false;
    }

    slot->used = true;
    double t0 = NowMs();
    std::vector<Vec> W(p.kappa, Vec(p.m, 0));
    for (uint32_t i : S) {
        if (slot->w[i].size() != p.kappa) {
            return false;
        }

        for (uint32_t r = 0; r < p.kappa; ++r) {
            VecAddInPlace(&W[r], slot->w[i][r], p.q);
        }
    }

    sig->ctilde = ChallengeHash(p, epoch, W, gk.pk, msg);
    auto c = ExpandChallenge(p, sig->ctilde);
    auto lambda = LagrangeAtZero(S, p.q);
    sig->Z.assign(p.kappa, Vec(p.k, 0));
    double resp_ms = 0;
    for (size_t idx = 0; idx < S.size(); ++idx) {
        double t1 = NowMs();
        auto z = NodeResponse(p, nk, S, S[idx], lambda[idx], c, slot->y[S[idx]], slot->id);
        resp_ms += NowMs() - t1;
        for (uint32_t r = 0; r < p.kappa; ++r) {
            VecAddInPlace(&sig->Z[r], z[r], p.q);
        }
    }

    if (timing != nullptr) {
        timing->respond_ms_per_node = resp_ms / S.size();
        timing->total_ms = NowMs() - t0;
    }

    return Verify(gk, epoch, msg, *sig);
}

inline size_t SigBytes(const Params& p) {
    return sizeof(Seed32) + ((size_t)p.kappa * p.k * p.sig_bits + 7) / 8;
}

}  // namespace lattice
}  // namespace bls
}  // namespace shardora
