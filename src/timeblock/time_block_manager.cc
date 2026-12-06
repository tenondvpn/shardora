#include "timeblock/time_block_manager.h"

#include <cstdlib>

#include "block/account_manager.h"
#include "block/block_utils.h"
#include "common/global_info.h"
#include "common/split.h"
#include "common/string_utils.h"
#include "dht/dht_key.h"
#include "network/network_utils.h"
#include "network/route.h"
#include "protos//get_proto_hash.h"
#include "protos/prefix_db.h"
#include "protos/pools.pb.h"
#include "timeblock/time_block_utils.h"
#include "transport/tcp_transport.h"
#include "transport/transport_utils.h"
#include "vss/vss_manager.h"

namespace shardora {

namespace timeblock {

static const std::string kTimeBlockGidPrefix = common::Encode::HexDecode(
    "c575ff0d3eea61205e3433495431e312056d0d51a64c6badfd4ad8cc092b7daa");

void TimeBlockManager::Init(
        std::shared_ptr<vss::VssManager>& vss_mgr,
        std::shared_ptr<block::AccountManager>& account_mgr) {
    vss_mgr_ = vss_mgr;
    account_mgr_ = account_mgr;
}

TimeBlockManager::TimeBlockManager() {}

TimeBlockManager::~TimeBlockManager() {}

void TimeBlockManager::CreateTimeBlockTx() {
    if (create_tm_tx_cb_ == nullptr) {
        SHARDORA_WARN("create timeblock tx skipped: callback not set");
        return;
    }

    if (common::GlobalInfo::Instance()->network_id() != network::kRootCongressNetworkId &&
            common::GlobalInfo::Instance()->network_id() !=
            (network::kRootCongressNetworkId + network::kConsensusWaitingShardOffset)) {
        SHARDORA_WARN("create timeblock tx skipped: local network %u",
            common::GlobalInfo::Instance()->network_id());
        return;
    }

    auto msg_ptr = std::make_shared<transport::TransportMessage>();
    msg_ptr->address_info = account_mgr_->pools_address_info(
        pools::protobuf::kConsensusRootTimeBlock, 
        common::kGlobalPoolIndex);
    //assert(msg_ptr->address_info != nullptr);
    pools::protobuf::TxMessage& tx_info = *msg_ptr->header.mutable_tx_proto();
    tx_info.set_step(pools::protobuf::kConsensusRootTimeBlock);
    tx_info.set_pubkey("");
    tx_info.set_to(msg_ptr->address_info->addr());
    tx_info.set_gas_limit(0llu);
    tx_info.set_amount(0);
    tx_info.set_gas_price(common::kBuildinTransactionGasPrice);
    StoreTimeblockTx(create_tm_tx_cb_(msg_ptr));
    SHARDORA_DEBUG("success create timeblock tx key: %s",
        common::Encode::HexEncode(pools::GetTxKey(
            msg_ptr->address_info->addr(), 
            msg_ptr->address_info->nonce())).c_str());
}

bool TimeBlockManager::HasTimeblockTx(
        uint32_t pool_index, 
        pools::CheckAddrNonceValidFunction tx_valid_func) {
    if (pool_index != common::kImmutablePoolSize ||
            common::GlobalInfo::Instance()->network_id() != network::kRootCongressNetworkId) {
        return false;
    }
    
    auto tmblock_tx_ptr = LoadTimeblockTx();
    if (tmblock_tx_ptr == nullptr && latest_time_block_height_ != common::kInvalidUint64) {
        // The genesis time block is handled while the node is still starting, before the tx
        // factory is usable, so the tx may not exist yet; create it on first demand.
        CreateTimeBlockTx();
        tmblock_tx_ptr = LoadTimeblockTx();
    }

    if (tmblock_tx_ptr != nullptr) {
        auto now_tm_us = common::TimeUtils::TimestampUs();
        // if (tmblock_tx_ptr->prev_consensus_tm_us + 3000000lu > now_tm_us) {
        //     SHARDORA_DEBUG("tmblock_tx_ptr->prev_consensus_tm_us + 3000000lu > now_tm_us, is leader: %d", leader);
        //     return nullptr;
        // }

        if (!CanCallTimeBlockTx()) {
            return false;
        }

        uint64_t now_nonce = 0ll;
        if (tx_valid_func(*tmblock_tx_ptr->address_info, *tmblock_tx_ptr->tx_info, &now_nonce) != 0) {
            return false;
        }
        
        return true;
    }

    return false;
}

bool TimeBlockManager::CheckLeaderTimeblockTxValid(
        const pools::protobuf::TxMessage& tx_item, 
        pools::CheckAddrNonceValidFunction tx_valid_func) const {
    if (!CanCallTimeBlockTx()) {
        SHARDORA_DEBUG("CanCallTimeBlockTx leader: %s", ProtobufToJson(tx_item).c_str());
        return false;
    }
    
    timeblock::protobuf::TimeBlock timer_block;
    if (!timer_block.ParseFromString(tx_item.value())) {
        SHARDORA_WARN("Failed to parse TimeBlock from tx value");
        return false;
    }

    uint64_t now_tm_sec = common::TimeUtils::TimestampSeconds();
    uint64_t new_time_block_tm = latest_time_block_tm_ + common::kTimeBlockCreatePeriodSeconds;
    while (new_time_block_tm < now_tm_sec && now_tm_sec - new_time_block_tm >= 30lu) {
        new_time_block_tm += common::kTimeBlockCreatePeriodSeconds;
    }

    auto tm_hash = common::Hash::keccak256(std::to_string(new_time_block_tm));
    if (tx_item.key() != tm_hash) {
        SHARDORA_WARN("TimeBlock key mismatch, expected: %s, actual: %s",
            common::Encode::HexEncode(tm_hash).c_str(),
            common::Encode::HexEncode(tx_item.key()).c_str());
        return false;
    }

    if (timer_block.timestamp() != new_time_block_tm && latest_time_block_height_ != 0) {
        SHARDORA_WARN("TimeBlock timestamp mismatch, expected: %lu, actual: %lu",
            new_time_block_tm, timer_block.timestamp());
        return false;
    }

    if (vss_mgr_->GetConsensusFinalRandom() != timer_block.vss_random()) {
        SHARDORA_WARN("TimeBlock vss_random mismatch, expected: %lu, actual: %lu",
            vss_mgr_->GetConsensusFinalRandom(), timer_block.vss_random());
        return false;
    }

    auto account_info = account_mgr_->pools_address_info(
        pools::protobuf::kConsensusRootTimeBlock, 
        common::kGlobalPoolIndex);
    if (account_info->nonce() + 1 != timer_block.nonce()) {
        SHARDORA_WARN("TimeBlock nonce mismatch, expected: %lu, actual: %lu",
            account_info->nonce(), timer_block.nonce());
        return false;
    }

    uint64_t now_nonce = 0ll;
    if (tx_valid_func(*account_info, tx_item, &now_nonce) != 0) {
        SHARDORA_DEBUG("tx_valid_func failed, now_nonce: %lu, account_info nonce: %lu", 
            now_nonce, 
            account_info->nonce());
        return false;
    }

    return true;
}

pools::TxItemPtr TimeBlockManager::tmblock_tx_ptr(
        bool leader, 
        uint32_t pool_index, 
        pools::CheckAddrNonceValidFunction tx_valid_func) {
    auto tmblock_tx_ptr = LoadTimeblockTx();
    if (tmblock_tx_ptr != nullptr) {
        auto now_tm_us = common::TimeUtils::TimestampUs();
        if (leader && tmblock_tx_ptr->prev_consensus_tm_us + 3000000lu > now_tm_us) {
            SHARDORA_DEBUG("tmblock_tx_ptr->prev_consensus_tm_us + 3000000lu > now_tm_us, is leader: %d", leader);
            return nullptr;
        }

        if (!CanCallTimeBlockTx()) {
            SHARDORA_DEBUG("CanCallTimeBlockTx leader: %d", leader);
            return nullptr;
        }

        auto& tx_info = tmblock_tx_ptr->tx_info;
        uint64_t now_tm_sec = now_tm_us / 1000000lu;
        uint64_t new_time_block_tm = latest_time_block_tm_ + common::kTimeBlockCreatePeriodSeconds;
        while (new_time_block_tm < now_tm_sec && now_tm_sec - new_time_block_tm >= 30lu) {
            new_time_block_tm += common::kTimeBlockCreatePeriodSeconds;
        }

        timeblock::protobuf::TimeBlock timer_block;
        timer_block.set_timestamp(new_time_block_tm);
        timer_block.set_vss_random(vss_mgr_->GetConsensusFinalRandom());
        auto account_info = account_mgr_->pools_address_info(
            pools::protobuf::kConsensusRootTimeBlock, 
            common::kGlobalPoolIndex);
        timer_block.set_nonce(account_info->nonce() + 1);
        tx_info->set_value(SerializeDeterministic(timer_block));
        tx_info->set_to(account_info->addr());
        tx_info->set_key(common::Hash::keccak256(std::to_string(new_time_block_tm)));
        tx_info->set_nonce(account_info->nonce() + 1);
        uint64_t now_nonce = 0ll;
        if (tx_valid_func(*account_info, *tx_info, &now_nonce) != 0) {
            SHARDORA_DEBUG("tx_valid_func failed, now_nonce: %lu, account_info nonce: %lu", 
                now_nonce, 
                account_info->nonce());
            return nullptr;
        }

        tmblock_tx_ptr->prev_consensus_tm_us = now_tm_us;
        SHARDORA_DEBUG("success create timeblock tx tm: %lu, vss: %lu, leader: %d, unique hash: %s, to: %s",
            timer_block.timestamp(), timer_block.vss_random(), leader,
            common::Encode::HexEncode(tx_info->key()).c_str(),
            common::Encode::HexEncode(tx_info->to()).c_str());
    }

    return tmblock_tx_ptr;
}

void TimeBlockManager::OnTimeBlock(
        uint64_t latest_time_block_tm,
        uint64_t latest_time_block_height,
        uint64_t vss_random) {
    if (latest_time_block_height_ != common::kInvalidUint64 &&
            latest_time_block_height_ >= latest_time_block_height) {
        if (latest_time_block_height > prev_time_block_height_) {
            prev_time_block_height_ = latest_time_block_height;
        }
        
        return;
    }

    SHARDORA_DEBUG("LeaderNewTimeBlockValid height[%lu:%lu], tm[%lu:%lu], vss[%lu]",
        latest_time_block_height,
        static_cast<uint64_t>(latest_time_block_height_),
        latest_time_block_tm,
        static_cast<uint64_t>(latest_time_block_tm_),
        vss_random);
    //assert(vss_random != 0);
    prev_time_block_height_ = latest_time_block_height;
    latest_time_block_height_ = latest_time_block_height;
    latest_time_block_tm_ = latest_time_block_tm;
    latest_tm_block_local_sec_ = common::TimeUtils::TimestampSeconds();
    CreateTimeBlockTx();
}

}  // namespace timeblock

}  // namespace shardora
 
