#pragma once

#include <atomic>
#include <cstdint>

namespace shardora {

namespace pq {

// Post-quantum threshold-signature switch. Default is off: every code path
// keeps using the existing BLS implementation unless this is turned on.
class PqSwitch {
public:
    static PqSwitch* Instance() {
        static PqSwitch ins;
        return &ins;
    }

    bool enabled() const {
        return enabled_.load(std::memory_order_acquire);
    }

    // Elect height from which post-quantum QCs are produced and required.
    // Elect heights below it keep using BLS, so nodes can be switched over at an epoch boundary.
    uint64_t activation_elect_height() const {
        return activation_elect_height_.load(std::memory_order_acquire);
    }

    bool UseForElectHeight(uint64_t elect_height) const {
        return enabled() && elect_height >= activation_elect_height();
    }

    void Configure(bool enabled, uint64_t activation_elect_height) {
        activation_elect_height_.store(activation_elect_height, std::memory_order_release);
        enabled_.store(enabled, std::memory_order_release);
    }

private:
    PqSwitch() = default;

    std::atomic<bool> enabled_{ false };
    std::atomic<uint64_t> activation_elect_height_{ 0 };
};

}  // namespace pq

}  // namespace shardora
