// M1 feasibility benchmark. Build and run:
//   c++ -std=c++17 -O3 -march=native -I src src/bls/lattice/bench/lwe_bench.cc -o /tmp/lwe_bench
//   /tmp/lwe_bench [1024|1536]

#include <cstdio>
#include <cstdlib>

#include "bls/lattice/lwe_core.h"

using namespace shardora::bls::lattice;

int main(int argc, char** argv) {
    int k = argc > 1 ? std::atoi(argv[1]) : 1024;
    Params p = k == 1536 ? ParamsK1536() : ParamsK1024();
    std::printf("k=%u m=%u n=%u t=%u kappa=%u c_bits=%u q=%llu (%u bits) gamma=%u\n",
        p.k, p.m, p.n, p.t, p.kappa, p.c_bits, (unsigned long long)p.q, p.q_bits, p.gamma);

    Rng rng(11);
    Seed32 seed{};
    seed[0] = 1;
    double t0 = NowMs();
    auto d = RunDkg(p, seed, &rng);
    std::printf("DKG (n=%u in one process, %.0f ms total): deal %.1f ms/dealer, "
        "verify %.1f ms/receiver (batched), qual=%zu\n",
        p.n, NowMs() - t0, d.deal_ms_per_dealer, d.verify_ms_per_receiver, d.qual.size());

    std::vector<uint32_t> S;
    for (uint32_t i = 0; i < p.t; ++i) {
        S.push_back(i);
    }

    t0 = NowMs();
    Slot slot = NewSlot(p, 1);
    for (uint32_t i : S) {
        PresignNode(d.gk, i, &slot, &rng);
    }

    std::printf("presign: %.1f ms/node\n", (NowMs() - t0) / S.size());

    Signature sig;
    SignTiming tm;
    int attempts = 0, ok = 0;
    uint64_t id = 2;
    while (!ok && attempts < 20) {
        Slot s = NewSlot(p, id++);
        for (uint32_t i : S) {
            PresignNode(d.gk, i, &s, &rng);
        }

        ok = TrySign(d.gk, d.nk, 1, "bench-msg", S, &s, &sig, &tm);
        ++attempts;
    }

    std::printf("sign ok=%d attempts=%d: respond %.1f ms/node (incl. %zu pair masks), "
        "aggregate+self-verify total %.1f ms\n",
        ok, attempts, tm.respond_ms_per_node, S.size() - 1, tm.total_ms);

    const int kRuns = 5;
    t0 = NowMs();
    bool v = true;
    for (int i = 0; i < kRuns; ++i) {
        v &= Verify(d.gk, 1, "bench-msg", sig);
    }

    double verify_ms = (NowMs() - t0) / kRuns;
    size_t sig_bytes = SigBytes(p);
    std::printf("verify: %.1f ms (valid=%d), signature %.1f KiB\n", verify_ms, (int)v, sig_bytes / 1024.0);
    std::printf("gate (verify <= 100 ms, sig <= 64 KiB): verify %s, size %s\n",
        verify_ms <= 100 ? "PASS" : "FAIL", sig_bytes <= 64 * 1024 ? "PASS" : "FAIL");
    std::printf("per-slot presign upload per node (w, kappa*m elems, %u bits): %.1f KiB\n",
        p.q_bits, (double)p.kappa * p.m * p.q_bits / 8 / 1024);
    return 0;
}
