#include "vss/vss_manager.h"

#include <cstring>
#include "common/hash.h"
#include "common/time_utils.h"
#include "dht/dht_key.h"
#include "network/dht_manager.h"
#include "network/network_utils.h"
#include "network/route.h"
#include "protos/get_proto_hash.h"
#include "transport/processor.h"

namespace shardora {

namespace vss {

VssManager::VssManager() {}

void VssManager::OnTimeBlock(const std::shared_ptr<view_block::protobuf::ViewBlockItem>& block) {
    // A post-quantum QC is not unique for a block, so its bytes cannot seed a value every node
    // must agree on; the time block's own vss_random and block hash are used instead.
    const bool pq_qc = block->qc().has_pq_suite() && !block->qc().pq_suite().empty();
    std::string seed = pq_qc
        ? (block->qc().view_block_hash() +
            std::to_string(block->block_info().timer_block().vss_random()))
        : (block->qc().sign_x() + block->qc().sign_y());
    auto sha = common::Hash::Sha256(seed);
    uint64_t val = 0;
    memcpy(&val, sha.data(), sizeof(uint64_t));
    epoch_random_ = val;
}

}  // namespace vss

}  // namespace shardora
