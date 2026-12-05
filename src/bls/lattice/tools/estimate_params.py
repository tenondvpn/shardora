#!/usr/bin/env python3
"""Rough parameter sizing for the LWE/SIS threshold scheme (docs/LWE_SIS_PQ_THRESHOLD_DESIGN.md).

Core-SVP heuristics only. Final parameters must be re-checked with lattice-estimator.
"""
import argparse
import math


def delta_bkz(beta):
    return ((math.pi * beta) ** (1.0 / beta) * beta / (2 * math.pi * math.e)) ** (1.0 / (2 * (beta - 1)))


def core_svp_bits(beta):
    return 0.292 * beta, 0.265 * beta


def lwe_primal(n, m, q, sigma_s, sigma_e):
    best = None
    for mm in range(max(n // 4, 64), m + 1, max(1, n // 64)):
        d = n + mm + 1
        sigma = math.sqrt((n * sigma_s ** 2 + mm * sigma_e ** 2) / (n + mm))
        for beta in range(60, d, 5):
            lhs = sigma * math.sqrt(beta)
            rhs = delta_bkz(beta) ** (2 * beta - d - 1) * q ** (mm / d)
            if lhs <= rhs:
                if best is None or beta < best[0]:
                    best = (beta, mm)
                break
    return best


def sis_beta(rows, cols, q, norm):
    best = None
    for d in range(max(rows // 4, 64), cols + 1, max(1, rows // 64)):
        for beta in range(60, d, 5):
            achieved = min(q, delta_bkz(beta) ** d * q ** (rows / d))
            if achieved <= norm:
                if best is None or beta < best:
                    best = beta
                break
    return best


def derive(a):
    s_var = a.n * 2.0 / 3.0
    h = a.n - a.f
    s2 = math.sqrt(a.k * (h * 2.0 / 3.0 * 1.2 + a.f ** 2)) * 1.1
    c_max = 2 ** a.c_bits - 1
    v = c_max * s2
    nq = a.qmax * a.kappa
    sigma_tot = v * math.sqrt(a.renyi * nq / 2.0)
    sigma_y = sigma_tot / math.sqrt(a.t - a.f)
    sigma_z = sigma_y * math.sqrt(a.n)
    bz_inf = 7.0 * sigma_z + c_max * a.n
    sigma_e_tot = math.sqrt(a.n) * a.sigma_e
    e_ce = (c_max / 2.0) * 0.7979 * sigma_e_tot
    gamma = math.ceil(math.log2(a.m * a.kappa * e_ce / a.fail))
    q_bits = max(math.ceil(math.log2(4 * bz_inf)) + a.q_slack, gamma + 4)
    return dict(s2=s2, sigma_y=sigma_y, sigma_z=sigma_z, bz_inf=bz_inf, gamma=gamma, q_bits=q_bits,
                sigma_s=math.sqrt(s_var), sigma_e_tot=sigma_e_tot)


def main():
    p = argparse.ArgumentParser()
    p.add_argument('--k', type=int, default=1024)
    p.add_argument('--m', type=int, default=1024)
    p.add_argument('--n', type=int, default=64)
    p.add_argument('--t', type=int, default=43)
    p.add_argument('--f', type=int, default=12)
    p.add_argument('--kappa', type=int, default=16)
    p.add_argument('--c-bits', dest='c_bits', type=int, default=8)
    p.add_argument('--sigma-e', dest='sigma_e', type=float, default=3.2)
    p.add_argument('--qmax', type=int, default=2 ** 20)
    p.add_argument('--renyi', type=float, default=64.0)
    p.add_argument('--fail', type=float, default=0.1)
    p.add_argument('--q-slack', dest='q_slack', type=int, default=4)
    a = p.parse_args()
    d = derive(a)
    q = 2.0 ** d['q_bits']
    l2_x1 = math.sqrt(2) * d['sigma_z'] * (math.sqrt(a.k) + 7)
    l2_x3 = (2 ** d['gamma']) * math.sqrt(a.m / 6.0)
    l2 = math.sqrt(l2_x1 ** 2 + (2 ** a.c_bits) ** 2 + l2_x3 ** 2)
    lwe = lwe_primal(a.k, a.m, q, d['sigma_s'], d['sigma_e_tot'])
    sis = sis_beta(a.m, a.k + 1 + a.m, q, l2)
    sig_bits = math.ceil(math.log2(2 * d['bz_inf'] + 1))
    sig_kb = a.kappa * a.k * sig_bits / 8.0 / 1024.0
    print(f"k={a.k} m={a.m} n={a.n} t={a.t} f={a.f} kappa={a.kappa} c_bits={a.c_bits}")
    print(f"sigma_y=2^{math.log2(d['sigma_y']):.1f} beta_Z_inf=2^{math.log2(d['bz_inf']):.1f} "
          f"gamma={d['gamma']} q=2^{d['q_bits']}")
    print(f"SIS norm L2=2^{math.log2(l2):.1f}  (q=2^{d['q_bits']})")
    for name, res in (('LWE primal', lwe), ('SIS', sis)):
        if res is None:
            print(f"{name}: no attack found below block size limit (trivially hard in this model)")
            continue
        beta = res[0] if isinstance(res, tuple) else res
        c, qm = core_svp_bits(beta)
        print(f"{name}: beta={beta} core-SVP classical 2^{c:.0f} quantum 2^{qm:.0f}")
    print(f"signature Z: {a.kappa}x{a.k} elements x {sig_bits} bits = {sig_kb:.1f} KiB")


if __name__ == '__main__':
    main()
