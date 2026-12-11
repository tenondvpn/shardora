#include <algorithm>
#include <iostream>

#include "common/encode.h"
#include "common/global_info.h"
#include "common/log.h"
#include "consensus/hotstuff/block_acceptor.h"
#include "consensus/hotstuff/view_block_chain.h"
#include "consensus/hotstuff/types.h"
#include "protos/pools.pb.h"
#include "security/ecdsa/ecdsa.h"
#include "security/ecdsa/secp256k1.h"

namespace shardora {

namespace hotstuff {

namespace {

int CompareTxNonceResult(
        uint64_t tx_nonce,
        uint64_t account_nonce,
        uint64_t* now_nonce,
        const std::string& addr,
        const std::string& parent_hash) {
    *now_nonce = account_nonce;
    if (account_nonce + 1 != tx_nonce) {
        if (account_nonce >= tx_nonce) {
            SHARDORA_DEBUG("discard failed check tx nonce not exists in db: %s, %lu, db nonce: %lu, phash: %s",
                common::Encode::HexEncode(addr).c_str(),
                tx_nonce,
                account_nonce,
                common::Encode::HexEncode(parent_hash).c_str());
            return 3;
        }

        SHARDORA_INFO("failed check tx nonce not exists in db: %s, %lu, db nonce: %lu, phash: %s",
            common::Encode::HexEncode(addr).c_str(),
            tx_nonce,
            account_nonce,
            common::Encode::HexEncode(parent_hash).c_str());
        return account_nonce + 1 > tx_nonce ? 1 : -1;
    }

#ifndef NDEBUG
    SHARDORA_DEBUG("success check tx nonce not exists in db: %s, %lu, db nonce: %lu, phash: %s",
        common::Encode::HexEncode(addr).c_str(),
        tx_nonce,
        account_nonce,
        common::Encode::HexEncode(parent_hash).c_str());
#endif
    return 0;
}

}  // namespace

ViewBlockChain::ViewBlockChain() {}

void ViewBlockChain::Init(
        ChainType chain_type,
        uint32_t pool_index, 
        std::shared_ptr<db::Db> db, 
        std::shared_ptr<block::BlockManager> block_mgr,
        std::shared_ptr<block::AccountManager> account_mgr, 
        std::shared_ptr<sync::KeyValueSync> kv_sync,
        std::shared_ptr<IBlockAcceptor> block_acceptor,
        std::shared_ptr<pools::TxPoolManager> pools_mgr,
        consensus::BlockCacheCallback new_block_cache_callback) {
    chain_type_ = chain_type;
    db_ = db;
    pool_index_ = pool_index;
    block_mgr_ = block_mgr;
    account_mgr_ = account_mgr;
    kv_sync_ = kv_sync;
    block_acceptor_ = block_acceptor;
    pools_mgr_ = pools_mgr;
    new_block_cache_callback_ = new_block_cache_callback;
    prefix_db_ = std::make_shared<protos::PrefixDb>(db_);
    // Recover high_view_block_ from DB if it was persisted before restart
    RecoverHighViewBlock();
}

ViewBlockChain::~ViewBlockChain(){}

Status ViewBlockChain::Store(
        const std::shared_ptr<ViewBlock>& view_block, 
        bool directly_store, 
        BalanceAndNonceMapPtr balane_map_ptr,
        std::shared_ptr<shardoravm::ShardorahainHost> shardora_host_ptr,
        bool init) {
    // CheckThreadIdValid();
    if (chain_type_ == kLocalChain && !network::IsSameToLocalShard(view_block->qc().network_id())) {
        return Status::kSuccess;
    }

    if (!init && BlockHeightCommited(
            prefix_db_, 
            view_block->qc().network_id(), 
            view_block->qc().pool_index(), 
            view_block->block_info().height())) {
        return Status::kSuccess;
    }

#ifndef NDEBUG
    transport::protobuf::ConsensusDebug cons_debug;
    cons_debug.ParseFromString(view_block->debug());
#endif

    if (Has(view_block->qc().view_block_hash())) {
#ifndef NDEBUG
        SHARDORA_DEBUG("view block already stored, hash: %s, view: %lu, propose_debug: %s",
            common::Encode::HexEncode(view_block->qc().view_block_hash()).c_str(), 
            view_block->qc().view(),
            ProtobufToJson(cons_debug).c_str());        
#endif
        return Status::kSuccess;
    }

    if (shardora_host_ptr == nullptr) {
        shardora_host_ptr = std::make_shared<shardoravm::ShardorahainHost>();
    }

    if (chain_type_ == kLocalChain && balane_map_ptr == nullptr) {
        balane_map_ptr = std::make_shared<BalanceAndNonceMap>();
        for (int32_t i = 0; i < view_block->block_info().address_array_size(); ++i) {
            auto new_addr_info = std::make_shared<address::protobuf::AddressInfo>(
                view_block->block_info().address_array(i));
            SHARDORA_DEBUG("%u_%u_%lu_%lu, success addr info: %s, balance: %lu, nonce: %lu, destrcuted: %d", 
                view_block->qc().network_id(),
                view_block->qc().pool_index(),
                view_block->block_info().height(),
                view_block->qc().view(),
                common::Encode::HexEncode(new_addr_info->addr()).c_str(), 
                new_addr_info->balance(),
                new_addr_info->nonce(),
                new_addr_info->destructed());
            prefix_db_->AddAddressInfo(new_addr_info->addr(), *new_addr_info, shardora_host_ptr->db_batch_);
            (*balane_map_ptr)[new_addr_info->addr()] = new_addr_info;
            SHARDORA_DEBUG("step: %d, success add addr: %s, value: %s", 
                0,
                common::Encode::HexEncode(new_addr_info->addr()).c_str(), 
                ProtobufToJson(*new_addr_info).c_str());
        }

        for (int32_t i = 0; i < view_block->block_info().key_value_array_size(); ++i) {
            auto key = view_block->block_info().key_value_array(i).addr() + 
                view_block->block_info().key_value_array(i).key();
            prefix_db_->SaveTemporaryKv(
                key, 
                view_block->block_info().key_value_array(i).SerializeAsString(), 
                shardora_host_ptr->db_batch_);
            shardora_host_ptr->SaveKeyValue(
                view_block->block_info().key_value_array(i).addr(),
                view_block->block_info().key_value_array(i).key(), 
                view_block->block_info().key_value_array(i).value());
            SHARDORA_DEBUG("addr: %s, success add key: %s, value: %s", 
                common::Encode::HexEncode(view_block->block_info().key_value_array(i).addr()).c_str(), 
                common::Encode::HexEncode(view_block->block_info().key_value_array(i).key()).c_str(), 
                common::Encode::HexEncode(view_block->block_info().key_value_array(i).value()).c_str());
        }

        for (int32_t i = 0; i < view_block->block_info().joins_size(); i++) {
            auto& join_info = view_block->block_info().joins(i);
            security::Ecdsa ecdsa;
            auto addr = ecdsa.GetAddress(join_info.public_key());
            prefix_db_->SaveNodeVerificationVector(
                addr,
                join_info,
                shardora_host_ptr->db_batch_);
#ifndef NDEBUG
            auto n = common::GlobalInfo::Instance()->each_shard_max_members();
            auto t = common::GetSignerCount(n);
            //assert(join_info.g2_req().verify_vec_size() >= t);
#endif
            prefix_db_->AddBlsVerifyG2(addr, join_info.g2_req(), shardora_host_ptr->db_batch_);
        }
    }

#ifndef NDEBUG
    SHARDORA_DEBUG("merge prev all balance store size: %u, propose_debug: %s, "
        "%u_%u_%lu, %lu, hash: %s, prehash: %s",
        balane_map_ptr ? balane_map_ptr->size() : 0, ProtobufToJson(cons_debug).c_str(),
        view_block->qc().network_id(), view_block->qc().pool_index(), 
        view_block->qc().view(), view_block->block_info().height(),
        common::Encode::HexEncode(view_block->qc().view_block_hash()).c_str(),
        common::Encode::HexEncode(view_block->parent_hash()).c_str());
#endif
    auto block_info_ptr = GetViewBlockInfo(view_block, balane_map_ptr, shardora_host_ptr);
    if (!start_block_) {
        start_block_ = view_block;
        SetViewBlockToMap(block_info_ptr);
        return Status::kSuccess;
    }

    // When view_block is the parent block of start_block_, it is allowed to be added
    if (start_block_->parent_hash() == view_block->qc().view_block_hash()) {
        SetViewBlockToMap(block_info_ptr);
        // update start_block_
        start_block_ = view_block;
        return Status::kSuccess;
    }
    
    if (!directly_store) {
        // The parent block must exist
        auto it = view_blocks_info_.find(view_block->parent_hash());
        if (it == view_blocks_info_.end() || it->second->view_block == nullptr) {
            auto tmp_latest_committed_block = LatestCommittedBlock();
            if (tmp_latest_committed_block == nullptr ||
                    tmp_latest_committed_block->qc().view_block_hash() != view_block->parent_hash()) {
                SHARDORA_ERROR("lack of parent view block, hash: %s, parent hash: %s, cur view: %lu, pool: %u",
                    common::Encode::HexEncode(view_block->qc().view_block_hash()).c_str(),
                    common::Encode::HexEncode(view_block->parent_hash()).c_str(),
                    view_block->qc().view(), pool_index_);
                //assert(false);
                return Status::kLackOfParentBlock;
            }
        }
    }

    // If there is a qc, the block pointed to by qc must exist
    // if (view_block->has_qc() && !view_block->qc().view_block_hash().empty() && !QCRef(*view_block)) {
    //     SHARDORA_ERROR("view block qc error, hash: %s, view: %lu",
    //         common::Encode::HexEncode(view_block->qc().view_block_hash()).c_str(), view_block->qc().view());        
    //     return Status::kError;
    // }
    SetViewBlockToMap(block_info_ptr);
#ifndef NDEBUG
    SHARDORA_DEBUG("success add block info hash: %s, parent hash: %s, %u_%u_%lu, propose_debug: %s", 
        common::Encode::HexEncode(view_block->qc().view_block_hash()).c_str(), 
        common::Encode::HexEncode(view_block->parent_hash()).c_str(), 
        view_block->qc().network_id(), view_block->qc().pool_index(), 
        view_block->qc().view(), ProtobufToJson(cons_debug).c_str());
#endif
    return Status::kSuccess;
}

std::shared_ptr<ViewBlock> ViewBlockChain::GetViewBlockWithHeight(
        uint32_t network_id, 
        uint64_t height) {
    if (height == 0) {
        return nullptr;
    }

    std::shared_ptr<ViewBlockInfo> view_block_ptr;
    if (latest_commited_height_lru_map_.Get(
            BlockHeightKey(network_id, pool_index_, height), 
            view_block_ptr)) {
        return view_block_ptr->view_block;
    }

    auto latest_view_block = high_view_block_;
    if (latest_view_block && latest_view_block->block_info().height() == height &&
            latest_view_block->qc().network_id() == network_id) {
        return latest_view_block;
    }

    view_block_ptr = std::make_shared<ViewBlockInfo>();
    view_block_ptr->view_block = std::make_shared<ViewBlock>();
    auto& view_block = *view_block_ptr->view_block;
    if (prefix_db_->GetBlockWithHeight(network_id, pool_index_, height, &view_block)) {
        SHARDORA_DEBUG("success add view block remove add %u_%u_%lu_%lu", 
            view_block.qc().network_id(), 
            view_block.qc().pool_index(), 
            view_block.block_info().height(),
            view_block.qc().view());
        latest_commited_hash_lru_map_.Put(
            view_block_ptr->view_block->qc().view_block_hash(), 
            view_block_ptr);
        latest_commited_height_lru_map_.Put(
            BlockHeightKey(
                view_block_ptr->view_block->qc().network_id(), 
                view_block_ptr->view_block->qc().pool_index(), 
                view_block.block_info().height()), 
            view_block_ptr);
        return view_block_ptr->view_block;
    }

    return nullptr;
}

// Fork-aware lookup.  GetViewBlockWithHeight answers "what is at height H?",
// which is ambiguous when two views produced a block at H and the DB
// height->hash index only kept whichever was written last.  This variant
// matches on the (height, view) pair so the caller gets the branch it asked
// for, or nullptr if this chain never held that branch.
std::shared_ptr<ViewBlock> ViewBlockChain::GetViewBlockWithHeightAndView(
        uint32_t network_id,
        uint64_t height,
        uint64_t view) {
    if (height == 0 || view == 0) {
        return nullptr;
    }

    // Committed view index: only valid blocks are recorded here, so a hit is
    // the branch that actually made it into the chain.
    std::shared_ptr<ViewBlockInfo> view_block_ptr;
    if (latest_commited_view_lru_map_.Get(
            BlockViewKey(network_id, pool_index_, view),
            view_block_ptr)) {
        if (view_block_ptr->view_block &&
                view_block_ptr->view_block->block_info().height() == height) {
            return view_block_ptr->view_block;
        }
    }

    // Cached, not-yet-committed candidates for this view: a fork sibling that
    // never commits still lives here until the cache evicts it.
    auto view_iter = cached_view_with_blocks_.find(view);
    if (view_iter != cached_view_with_blocks_.end()) {
        for (auto& info : view_iter->second) {
            if (!info || !info->view_block) {
                continue;
            }

            if (info->view_block->block_info().height() == height &&
                    info->view_block->qc().network_id() == network_id &&
                    !info->view_block->qc().sign_x().empty()) {
                return info->view_block;
            }
        }
    }

    auto latest_view_block = high_view_block_;
    if (latest_view_block && latest_view_block->block_info().height() == height &&
            latest_view_block->qc().network_id() == network_id &&
            latest_view_block->qc().view() == view) {
        return latest_view_block;
    }

    // DB fallback: the height index resolves to one hash, so accept it only if
    // it is the branch that was asked for.
    auto view_block = std::make_shared<ViewBlock>();
    if (prefix_db_->GetBlockWithHeight(network_id, pool_index_, height, view_block.get()) &&
            view_block->qc().view() == view) {
        SHARDORA_DEBUG("success get view block by height+view %u_%u_%lu_%lu",
            view_block->qc().network_id(),
            view_block->qc().pool_index(),
            height,
            view);
        return view_block;
    }

    return nullptr;
}

std::shared_ptr<ViewBlock> ViewBlockChain::GetWithHeight(
        uint32_t network_id,
        uint64_t height) {
    if (height == 0) {
        return nullptr;
    }

    // 2. Check high_view_block_
    auto latest_view_block = high_view_block_;
    if (latest_view_block && latest_view_block->block_info().height() == height) {
        return latest_view_block;
    }

    // 3. Fallback to DB
    auto view_block = std::make_shared<ViewBlock>();
    if (prefix_db_->GetBlockWithHeight(network_id, pool_index_, height, view_block.get())) {
        return view_block;
    }

    return nullptr;
}

std::shared_ptr<ViewBlock> ViewBlockChain::GetViewBlockWithView(
        uint32_t network_id, 
        uint64_t view) {
    // // CheckThreadIdValid();
    if (view == 0) {
        return nullptr;
    }
    
    std::shared_ptr<ViewBlockInfo> view_block_ptr;
    if (latest_commited_view_lru_map_.Get(
            BlockViewKey(network_id, pool_index_, view), 
            view_block_ptr)) {
        return view_block_ptr->view_block;
    }

    auto iter = cached_view_with_blocks_.find(view);
    if (iter != cached_view_with_blocks_.end()) {
        for (auto it = iter->second.begin(); it != iter->second.end(); ) {
            if ((*it)->view_block->qc().sign_x().empty()) {
                ++it;
                continue;
            }

            view_block_ptr = (*it);
            if ((*it)->valid) {
                break;
            }

            auto p_block = GetViewBlockWithHash((*it)->view_block->parent_hash(), false);
            if (!p_block) {
                ++it;
                continue;
            }

            auto gp_block = GetViewBlockWithHash(p_block->view_block->parent_hash(), false);
            if (!gp_block) {
                ++it;
                continue;
            }

            if (gp_block->valid) {
                break;
            }
                
            ++it;
        }

        if (iter->second.empty()) {
            cached_view_with_blocks_.erase(iter);
        }

        if (view_block_ptr) {
            if (view_block_ptr->valid) {
                latest_commited_hash_lru_map_.Put(
                    view_block_ptr->view_block->qc().view_block_hash(), 
                    view_block_ptr);
                latest_commited_view_lru_map_.Put(
                    BlockViewKey(
                        view_block_ptr->view_block->qc().network_id(), 
                        view_block_ptr->view_block->qc().pool_index(), 
                        view_block_ptr->view_block->qc().view()), 
                    view_block_ptr);
                return view_block_ptr->view_block;
            }

            auto latest_commited_block = LatestCommittedBlock();
            // A freshly joined node has no committed block yet; anything it holds is newer.
            if (latest_commited_block == nullptr ||
                    view_block_ptr->view_block->qc().view() > latest_commited_block->qc().view()) {
                return view_block_ptr->view_block;
            }
        }
    }

    return nullptr;   
}

void ViewBlockChain::DrainCachedBlockQueue() {
    GetViewBlockWithHash("", true);
}

void ViewBlockChain::EraseCachedViewBlock(uint64_t view, const std::string& block_hash) {
    if (block_hash.empty()) {
        return;
    }

    auto cached_iter = cached_view_with_blocks_.find(view);
    if (cached_iter == cached_view_with_blocks_.end()) {
        return;
    }

    auto& blocks = cached_iter->second;
    for (auto bit = blocks.begin(); bit != blocks.end();) {
        if (*bit != nullptr && (*bit)->view_block != nullptr &&
                (*bit)->view_block->qc().view_block_hash() == block_hash) {
            bit = blocks.erase(bit);
        } else {
            ++bit;
        }
    }

    if (blocks.empty()) {
        cached_view_with_blocks_.erase(cached_iter);
    }
}

void ViewBlockChain::QueueEraseCachedViewBlock(uint64_t view, const std::string& block_hash) {
    if (block_hash.empty()) {
        return;
    }

    auto thread_idx = common::GlobalInfo::Instance()->get_thread_index();
    PendingViewBlockErase item;
    item.view = view;
    item.block_hash = block_hash;
    pending_erase_cached_view_queues_[thread_idx].push(item);
    SHARDORA_DEBUG("pool: %d, queue erase cached view block %lu, hash: %s, thread_idx: %u, size: %u",
        pool_index_,
        view,
        common::Encode::HexEncode(block_hash).c_str(),
        thread_idx,
        pending_erase_cached_view_queues_[thread_idx].size());
}

void ViewBlockChain::DrainPendingEraseCachedViewBlocks() {
    uint32_t erased = 0;
    for (uint8_t thread_idx = 0; thread_idx < common::kMaxThreadCount; ++thread_idx) {
        while (true) {
            PendingViewBlockErase item;
            if (!pending_erase_cached_view_queues_[thread_idx].pop(&item)) {
                break;
            }

            EraseCachedViewBlock(item.view, item.block_hash);
            ++erased;
        }
    }

    if (erased > 0) {
        SHARDORA_DEBUG("pool: %d, drained pending erase cached view blocks: %u", pool_index_, erased);
    }
}

uint32_t ViewBlockChain::GetViewBlocksFrom(
        uint32_t network_id,
        uint64_t start_view,
        uint32_t max_count,
        std::vector<std::shared_ptr<ViewBlock>>* out) {
    if (out == nullptr || max_count == 0 || start_view == 0) {
        return 0;
    }

    // Collect candidate views without touching the LRU caches: GetViewBlockWithView
    // mutates latest_commited_view_lru_map_, so it must not be called while
    // iterating a container it could reorder.
    std::vector<uint64_t> views;
    views.reserve(max_count);
    auto iter = cached_view_with_blocks_.lower_bound(start_view);
    while (iter != cached_view_with_blocks_.end() && views.size() < max_count) {
        views.push_back(iter->first);
        ++iter;
    }

    uint32_t added = 0;
    uint64_t max_added_view = 0;
    for (uint64_t view : views) {
        if (added >= max_count) {
            break;
        }

        auto view_block = GetViewBlockWithView(network_id, view);
        if (view_block == nullptr) {
            // A view with no usable block.  Later views continue the same branch
            // by parent hash, so their own validity does not depend on this one
            // being present; skip it rather than stopping the walk.
            continue;
        }

        out->push_back(view_block);
        if (view_block->qc().view() > max_added_view) {
            max_added_view = view_block->qc().view();
        }

        ++added;
    }

    // The cache holds only a bounded window of the newest views, and the local
    // tip is never placed in it at all (UpdateHighViewBlock only queues it, and
    // the cache evicts from the bottom).  So the walk above can return blocks
    // that all sit *below* what the caller asked for, or nothing at all.  The
    // tip is then the one block that can still satisfy the request, and it is
    // appended regardless of whether the walk found something -- returning early
    // on `added > 0` would hand the caller a packet of stale views and leave the
    // view it actually needs unanswered forever.
    //
    // Only a QC-bearing tip is sent: the requester discards a block without one.
    auto tip = high_view_block_;
    if (added < max_count &&
            tip != nullptr &&
            IsQcTcValid(tip->qc()) &&
            tip->qc().network_id() == network_id &&
            tip->qc().view() >= start_view &&
            tip->qc().view() > max_added_view) {
        out->push_back(tip);
        ++added;
    }

    return added;
}

uint64_t ViewBlockChain::MinUncommittedViewWithoutQc(uint64_t* out_height) const {
    // Committed blocks always carry an aggregated QC, so anything at or below
    // the committed view is already settled and must not be re-requested.
    uint64_t committed_view = 0;
    auto committed_block = LatestCommittedBlock();
    if (committed_block != nullptr && committed_block->has_block_info()) {
        committed_view = committed_block->qc().view();
    }

    uint64_t min_view = 0;
    uint64_t min_height = 0;
    for (auto it = view_blocks_info_.begin(); it != view_blocks_info_.end(); ++it) {
        auto& view_block = it->second->view_block;
        if (view_block == nullptr) {
            continue;
        }

        auto view = view_block->qc().view();
        if (view <= 0 || view <= committed_view) {
            continue;
        }

        if (IsQcTcValid(view_block->qc())) {
            continue;
        }

        if (min_view == 0 || view < min_view) {
            min_view = view;
            min_height = view_block->block_info().height();
        }
    }

    if (out_height != nullptr) {
        *out_height = min_height;
    }

    return min_view;
}

std::shared_ptr<ViewBlockInfo> ViewBlockChain::GetViewBlockWithHash(const HashStr& hash, bool remove) {
    // // CheckThreadIdValid();
    std::shared_ptr<ViewBlockInfo> view_block_info_ptr;
    while (remove && cached_block_queue_.pop(&view_block_info_ptr)) {
        if (!view_block_info_ptr || !view_block_info_ptr->view_block) {
            continue;
        }
        cached_block_map_[view_block_info_ptr->view_block->qc().view_block_hash()] = view_block_info_ptr;
        cached_pri_queue_.push(view_block_info_ptr);
        cached_view_with_blocks_[view_block_info_ptr->view_block->qc().view()].push_back(view_block_info_ptr);
        if (view_block_info_ptr->valid) {
            latest_commited_hash_lru_map_.Put(
                view_block_info_ptr->view_block->qc().view_block_hash(), 
                view_block_info_ptr);
            latest_commited_height_lru_map_.Put(
                BlockHeightKey(view_block_info_ptr->view_block->qc().network_id(), 
                    view_block_info_ptr->view_block->qc().pool_index(),
                    view_block_info_ptr->view_block->block_info().height()), 
                view_block_info_ptr);
            latest_commited_view_lru_map_.Put(
                BlockViewKey(
                    view_block_info_ptr->view_block->qc().network_id(), 
                    view_block_info_ptr->view_block->qc().pool_index(), 
                    view_block_info_ptr->view_block->qc().view()), 
                view_block_info_ptr);
        }
    }

    while (remove && cached_pri_queue_.size() >= kCachedViewBlockCount) {
        auto temp_ptr = cached_pri_queue_.top();
        auto temp_iter = cached_block_map_.find(temp_ptr->view_block->qc().view_block_hash());
        if (temp_iter != cached_block_map_.end()) {
            cached_block_map_.erase(temp_iter);
        }

        auto iter= cached_view_with_blocks_.begin();
        while (iter != cached_view_with_blocks_.end()) {
            if (iter->first <= temp_ptr->view_block->qc().view()) {
                iter = cached_view_with_blocks_.erase(iter);
            } else {
                ++iter;
            }
        }

        cached_pri_queue_.pop();
    }

    if (hash.empty()) {
        return nullptr;
    }

    std::shared_ptr<ViewBlockInfo> view_block_ptr;
    if (latest_commited_hash_lru_map_.Get(hash, view_block_ptr)) {
        return view_block_ptr;
    }

    auto iter = cached_block_map_.find(hash);
    if (iter != cached_block_map_.end()) {
        view_block_ptr = iter->second;
    }

    if (view_block_ptr) {
        return view_block_ptr;
    }

    SHARDORA_DEBUG("now get block with hash from db.");
    view_block_ptr = std::make_shared<ViewBlockInfo>();
    view_block_ptr->view_block = std::make_shared<ViewBlock>();
    auto& view_block = *view_block_ptr->view_block;
    if (prefix_db_->GetBlock(hash, &view_block)) {
        SHARDORA_DEBUG("1 success add view block remove add %u_%u_%lu", 
            view_block.qc().network_id(), 
            view_block.qc().pool_index(), 
            view_block.qc().view());
        view_block_ptr->valid = true;
        latest_commited_hash_lru_map_.Put(
            view_block_ptr->view_block->qc().view_block_hash(), 
            view_block_ptr);
        latest_commited_view_lru_map_.Put(
            BlockViewKey(
                view_block_ptr->view_block->qc().network_id(), 
                view_block_ptr->view_block->qc().pool_index(), 
                view_block_ptr->view_block->qc().view()), 
            view_block_ptr);
        return view_block_ptr;
    }

    return nullptr;    
}

std::shared_ptr<ViewBlockInfo> ViewBlockChain::Get(const HashStr &hash) const {
    // CheckThreadIdValid();
    auto it = view_blocks_info_.find(hash);
    if (it != view_blocks_info_.end()) {
        auto view_block_info_ptr = it->second;
        if (view_block_info_ptr->view_block) {
            auto& view_block = *view_block_info_ptr->view_block;
            // SHARDORA_DEBUG("get block hash: %s, view block hash: %s, %u_%u_%lu, sign x: %s, parent hash: %s",
            //     common::Encode::HexEncode(hash).c_str(), 
            //     common::Encode::HexEncode(view_block.qc().view_block_hash()).c_str(),
            //     view_block.qc().network_id(),
            //     view_block.qc().pool_index(),
            //     view_block.qc().view(),
            //     common::Encode::HexEncode(view_block.qc().sign_x()).c_str(),
            //     common::Encode::HexEncode(view_block.parent_hash()).c_str());
            if (view_block.qc().view_block_hash() != hash) {
                SHARDORA_DEBUG("bug 2 get block hash: %s, view block hash: %s, %u_%u_%lu, sign x: %s, parent hash: %s",
                    common::Encode::HexEncode(hash).c_str(), 
                    common::Encode::HexEncode(view_block.qc().view_block_hash()).c_str(),
                    view_block.qc().network_id(),
                    view_block.qc().pool_index(),
                    view_block.qc().view(),
                    common::Encode::HexEncode(view_block.qc().sign_x()).c_str(),
                    common::Encode::HexEncode(view_block.parent_hash()).c_str());
                //assert(false);
            }
            
            return view_block_info_ptr;
        }
    }

    return nullptr;
}

bool ViewBlockChain::ReplaceWithSyncedBlock(std::shared_ptr<ViewBlock>& view_block) {
    // CheckThreadIdValid();
    auto it = view_blocks_info_.find(view_block->qc().view_block_hash());
    if (it != view_blocks_info_.end() && 
            it->second->view_block != nullptr && 
            !it->second->view_block->qc().sign_x().empty()) {
        SHARDORA_DEBUG("block hash exists %u_%u_%lu, height: %lu",
            view_block->qc().network_id(), 
            view_block->qc().pool_index(), 
            view_block->qc().view(), 
            view_block->block_info().height());
        return false;
    }

    // FIX: Store first, then erase old entries only on success.
    // Previously we erased before storing, so if Store() failed (e.g. missing parent),
    // the block was lost from both memory maps with no way to recover.
    auto old_it = view_blocks_info_.end();
    if (it != view_blocks_info_.end()) {
        old_it = it;
    }
    auto old_view_iter = view_with_blocks_.find(view_block->qc().view());

    auto st = Store(view_block, true, nullptr, nullptr, false);
    if (st != Status::kSuccess) {
        SHARDORA_ERROR("ReplaceWithSyncedBlock Store failed, hash: %s, %u_%u_%lu, height: %lu, status: %d",
            common::Encode::HexEncode(view_block->qc().view_block_hash()).c_str(),
            view_block->qc().network_id(), 
            view_block->qc().pool_index(), 
            view_block->qc().view(), 
            view_block->block_info().height(),
            (int32_t)st);
        // Do NOT erase old entries — keep whatever we had before.
        return false;
    }

    // Store succeeded. Now safe to clean up old entries if they still point to stale data.
    // Note: Store() via SetViewBlockToMap() already inserted the new entry, so the old
    // iterator may be invalidated. Only erase view_with_blocks_ for the old view if needed.
    if (old_view_iter != view_with_blocks_.end()) {
        // Only erase if the view_with_blocks_ entry still points to the old block
        // (Store may have already replaced it)
        auto current_view_iter = view_with_blocks_.find(view_block->qc().view());
        if (current_view_iter != view_with_blocks_.end() && 
                current_view_iter->second->view_block &&
                current_view_iter->second->view_block->qc().view_block_hash() != view_block->qc().view_block_hash()) {
            view_with_blocks_.erase(current_view_iter);
        }
    }

    SHARDORA_DEBUG("add new block hash: %s, %u_%u_%lu, height: %lu",
        common::Encode::HexEncode(view_block->qc().view_block_hash()).c_str(),
        view_block->qc().network_id(), 
        view_block->qc().pool_index(), 
        view_block->qc().view(), 
        view_block->block_info().height());
    return true;
}

bool ViewBlockChain::Has(const HashStr& hash) {
    // CheckThreadIdValid();
    auto it = view_blocks_info_.find(hash);
    if (it != view_blocks_info_.end() && it->second->view_block != nullptr) {
        return true;
    }

    // if (prefix_db_->BlockExists(hash)) {
    //     return true;
    // }

    return false;
}

bool ViewBlockChain::Extends(const ViewBlock& block, const ViewBlock& target) {
    if (!target.qc().has_view_block_hash()) {
        //assert(false);
        return true;
    }

    auto* tmp_block = &block;
    Status s = Status::kSuccess;
    std::shared_ptr<ViewBlock> parent_block = nullptr;
    while (tmp_block->qc().view() > target.qc().view()) {
        auto parent_block_info = Get(tmp_block->parent_hash());
        if (parent_block_info == nullptr) {
            break;
        }

        tmp_block = &(*parent_block_info->view_block);
    }

    return s == Status::kSuccess && tmp_block->qc().view_block_hash() == target.qc().view_block_hash();
}

bool ViewBlockChain::ExtendsCommittedTip(const ViewBlock& view_block) const {
    auto tip = LatestCommittedBlock();
    if (tip == nullptr || tip->qc().view_block_hash().empty() ||
            !tip->has_block_info() || tip->block_info().height() == 0) {
        // Nothing committed yet: every block extends the (empty) chain.
        return true;
    }

    const std::string& tip_hash = tip->qc().view_block_hash();
    const uint64_t tip_height = tip->block_info().height();

    // Start from the block itself rather than from a map lookup: callers hand in
    // blocks that may have been read straight from the db and never inserted
    // into view_blocks_info_, and looking them up again would report them as
    // unknown.  Only parents are resolved through the map.
    if (!view_block.has_block_info()) {
        return false;
    }

    // `current` points at the caller's block on the first iteration and at
    // `holder` afterwards; `holder` owns whatever the previous lookup returned so
    // it stays alive for the next one.
    const ViewBlock* current = &view_block;
    std::shared_ptr<ViewBlock> holder;

    // Heights strictly decrease along the walk and the loop stops as soon as the
    // tip's height is reached, so the number of steps is bounded by the distance
    // from the block to the tip.  The counter is a guard against a malformed
    // chain that never decreases.
    uint64_t steps = view_block.block_info().height() + 1;
    while (steps-- > 0) {
        if (current->qc().view_block_hash() == tip_hash ||
                current->parent_hash() == tip_hash) {
            return true;
        }

        if (!current->has_block_info() || current->block_info().height() <= tip_height) {
            // Reached the tip's height (or below) on a different hash: this is a
            // fork branch, and nothing on it can ever extend the committed chain.
            return false;
        }

        // Only uncommitted blocks are walked here (anything at or below the tip's
        // height has already returned above), and those live solely in
        // view_blocks_info_ -- committed blocks are the ones written to db.  A
        // parent that cannot be resolved therefore means the branch cannot be
        // shown to extend the tip, and it is refused rather than trusted.
        auto parent_info = Get(current->parent_hash());
        if (parent_info == nullptr || parent_info->view_block == nullptr) {
            return false;
        }

        holder = parent_info->view_block;
        current = holder.get();
    }

    return false;
}

bool ViewBlockChain::ParentHeightCommittedOnOtherBranch(const ViewBlock& view_block) const {
    if (!view_block.has_block_info() || view_block.block_info().height() <= 1) {
        return false;
    }

    const uint64_t parent_height = view_block.block_info().height() - 1;
    auto tip = LatestCommittedBlock();
    if (tip == nullptr || !tip->has_block_info() ||
            tip->qc().view_block_hash().empty() || tip->block_info().height() == 0) {
        return false;
    }

    const uint64_t committed_height = tip->block_info().height();
    if (parent_height > committed_height) {
        // Nothing at the parent height has committed: the fork there is still
        // live and the ordinary chain rules decide it.
        return false;
    }

    if (parent_height == committed_height) {
        // The committed tip is authoritative for this height, so the comparison
        // needs no db read.
        return view_block.parent_hash() != tip->qc().view_block_hash();
    }

    // The parent height is below the committed tip: the block is lagging behind
    // the commit frontier, so the committed hash at that height has to come from
    // the height index.
    const uint32_t network_id = view_block.qc().network_id();
    const uint32_t block_pool_index = view_block.qc().pool_index();
    if (!BlockHeightCommited(prefix_db_, network_id, block_pool_index, parent_height)) {
        return false;
    }

    std::string committed_hash;
    if (!prefix_db_->GetBlockHashWithBlockHeight(
            network_id, block_pool_index, parent_height, &committed_hash)) {
        // Marked committed with no readable hash: an unresolvable entry cannot
        // bless the block, so it is refused rather than trusted.
        return true;
    }

    return committed_hash != view_block.parent_hash();
}

void ViewBlockChain::CollectMissingHeights(
        uint32_t network_id,
        uint32_t max_count,
        std::vector<uint64_t>* out_heights) {
    if (out_heights == nullptr || max_count == 0) {
        return;
    }

    out_heights->clear();

    auto high_block = high_view_block_;
    if (high_block == nullptr || !high_block->has_block_info() ||
            high_block->qc().network_id() != network_id) {
        return;
    }

    auto tip = LatestCommittedBlock();
    uint64_t committed_height = 0;
    if (tip != nullptr && tip->has_block_info()) {
        committed_height = tip->block_info().height();
    }

    const uint64_t high_height = high_block->block_info().height();
    if (high_height <= committed_height) {
        return;
    }

    // Walk down from the high block along parent_hash, which is the only link
    // that follows the branch rather than the height.  A height whose stored
    // block is a fork sibling still resolves through GetViewBlockWithHeight,
    // so presence there proves nothing; the parent pointer is what does.
    const ViewBlock* current = high_block.get();
    std::shared_ptr<ViewBlock> holder;
    std::vector<uint64_t> descending;
    uint64_t steps = high_height - committed_height;
    while (steps-- > 0 && descending.size() < max_count) {
        if (!current->has_block_info()) {
            break;
        }

        const uint64_t height = current->block_info().height();
        if (height <= committed_height) {
            break;
        }

        // The gap sits at height - 1 whenever the parent cannot be resolved, or
        // resolves to something that is not one below.
        bool parent_missing = true;
        auto parent_info = Get(current->parent_hash());
        if (parent_info != nullptr && parent_info->view_block != nullptr &&
                parent_info->view_block->has_block_info() &&
                parent_info->view_block->block_info().height() + 1 == height) {
            parent_missing = false;
        }

        if (parent_missing) {
            descending.push_back(height - 1);
        }

        if (!current->has_parent_hash()) {
            break;
        }

        if (parent_info != nullptr && parent_info->view_block != nullptr) {
            holder = parent_info->view_block;
            current = holder.get();
        } else {
            // The branch is broken here and cannot be followed by hash any
            // further.  Fall back to the height index for the rest of the
            // window so a chain with more than one hole still reports all of
            // them.  height - 1 was just recorded above, so the scan starts
            // one below it to avoid reporting the same hole twice.
            if (height >= 2) {
                for (uint64_t h = height - 1; h > committed_height; --h) {
                    if (descending.size() >= max_count) {
                        break;
                    }

                    if (GetViewBlockWithHeight(network_id, h) == nullptr) {
                        descending.push_back(h);
                    }
                }
            }

            break;
        }
    }

    // Reported ascending so the caller requests the oldest gap first: the
    // chain cannot commit past the lowest hole, so it is the one that matters.
    out_heights->assign(descending.rbegin(), descending.rend());
}

Status ViewBlockChain::GetAll(std::vector<std::shared_ptr<ViewBlock>>& view_blocks) {
    // CheckThreadIdValid();
    for (auto it = view_blocks_info_.begin(); it != view_blocks_info_.end(); it++) {
        if (it->second->view_block) {
            view_blocks.push_back(it->second->view_block);
        }
    }
    return Status::kSuccess;
}

Status ViewBlockChain::GetAllVerified(std::vector<std::shared_ptr<ViewBlock>>& view_blocks) {
    // CheckThreadIdValid();
    for (auto it = view_blocks_info_.begin(); it != view_blocks_info_.end(); it++) {
        if (it->second->view_block) {
            view_blocks.push_back(it->second->view_block);
        }
    }
    return Status::kSuccess;    
}

Status ViewBlockChain::GetOrderedAll(std::vector<std::shared_ptr<ViewBlock>>& view_blocks) {
    GetAll(view_blocks);
    std::sort(view_blocks.begin(), view_blocks.end(), [](
            const std::shared_ptr<ViewBlock>& a, 
            const std::shared_ptr<ViewBlock>& b) {
        return a->qc().view() < b->qc().view();
    });
    return Status::kSuccess;
}

void ViewBlockChain::CommitSynced(std::shared_ptr<view_block::protobuf::ViewBlockItem>& view_block) {
    // not this sharding
    auto shardora_host_ptr = std::make_shared<shardoravm::ShardorahainHost>();
    new_block_cache_callback_(view_block, shardora_host_ptr->db_batch_);
    auto block_info_ptr = GetViewBlockInfo(view_block, nullptr, shardora_host_ptr);
    AddNewBlock(view_block, shardora_host_ptr->db_batch_);
    if (!db_->Put(shardora_host_ptr->db_batch_).ok()) {
        SHARDORA_FATAL("write to db failed!");
    }

    block_mgr_->ConsensusAddBlock(block_info_ptr);
}

std::shared_ptr<ViewBlockInfo> ViewBlockChain::FindChildBlock(
        const std::shared_ptr<ViewBlock>& parent) const {
    if (parent == nullptr || parent->qc().view_block_hash().empty()) {
        return nullptr;
    }

    // view_with_blocks_ is ordered by view, so a child — whose view is strictly
    // greater than the parent's — is found by scanning forward from the parent's
    // view onwards instead of walking the whole map.
    for (auto iter = view_with_blocks_.upper_bound(parent->qc().view());
            iter != view_with_blocks_.end(); ++iter) {
        auto& info = iter->second;
        if (info == nullptr || info->view_block == nullptr) {
            continue;
        }

        if (info->view_block->parent_hash() != parent->qc().view_block_hash()) {
            continue;
        }

        // Two forks can descend from the same parent; the height must be
        // contiguous with the parent, otherwise this is a sibling branch and not
        // the child this chain extends.
        if (info->view_block->block_info().height() !=
                parent->block_info().height() + 1llu) {
            continue;
        }

        return info;
    }

    return nullptr;
}

void ViewBlockChain::Commit(const std::shared_ptr<ViewBlockInfo>& v_block_info) {
    // CheckThreadIdValid();
    if (v_block_info == nullptr || v_block_info->view_block == nullptr) {
        return;
    }

    // The block handed in is already the next contiguous height (CheckCommit
    // guarantees it) and carries a QC, so it is committed unconditionally and
    // becomes the anchor the child scan walks forward from.  Every later block
    // is committed only once the two-chain rule is satisfied for it: it must
    // carry a QC itself and so must its child.
    auto tmp_block_info = v_block_info;
    do {
        CommitOneBlock(tmp_block_info);

        auto child_info = FindChildBlock(tmp_block_info->view_block);
        if (child_info == nullptr) {
            // The child has not arrived.  Ask for the view right after this
            // block so the chain can keep extending instead of stalling here.
            if (tmp_block_info->view_block->qc().view() > 0) {
                kv_sync_->AddSyncView(
                    tmp_block_info->view_block->qc().network_id(),
                    tmp_block_info->view_block->qc().pool_index(),
                    tmp_block_info->view_block->qc().view() + 1llu,
                    0);
            }
            break;
        }

        auto child_block = child_info->view_block;
        if (child_block->qc().sign_x().empty()) {
            // The child is here but has no aggregated QC, so it cannot be the
            // second link of the two-chain rule yet.  Request its hash and stop
            // rather than skipping over it.
            if (!BlockHeightCommited(
                    prefix_db_,
                    child_block->qc().network_id(),
                    child_block->qc().pool_index(),
                    child_block->block_info().height())) {
                kv_sync_->AddSyncViewHash(
                    child_block->qc().network_id(),
                    child_block->qc().pool_index(),
                    child_block->qc().view_block_hash(),
                    0);
            }
            break;
        }

        // The child is QC-verified; the rule needs one more link on top of it
        // before the child itself can be committed.
        auto grandchild_info = FindChildBlock(child_block);
        if (grandchild_info == nullptr || grandchild_info->view_block == nullptr ||
                grandchild_info->view_block->qc().sign_x().empty()) {
            SHARDORA_DEBUG("pool: %d, child block %u_%u_%lu_%lu has no qc-verified "
                "grandchild yet, stop forward commit, hash: %s",
                pool_index_,
                child_block->qc().network_id(),
                child_block->qc().pool_index(),
                child_block->block_info().height(),
                child_block->qc().view(),
                common::Encode::HexEncode(child_block->qc().view_block_hash()).c_str());
            break;
        }

        tmp_block_info = child_info;
    } while (true);
}

void ViewBlockChain::CommitOneBlock(const std::shared_ptr<ViewBlockInfo>& info) {
    auto tmp_block = info->view_block;
    SHARDORA_DEBUG("now commit view block %u_%u_%lu_%lu, hash: %s, "
        "parent hash: %s, step: %d, statistic_height: %lu, tx size: %u", 
        tmp_block->qc().network_id(), 
        tmp_block->qc().pool_index(), 
        tmp_block->block_info().height(),
        tmp_block->qc().view(),
        common::Encode::HexEncode(tmp_block->qc().view_block_hash()).c_str(),
        common::Encode::HexEncode(tmp_block->parent_hash()).c_str(),
        tmp_block->block_info().tx_list_size() > 0 ? tmp_block->block_info().tx_list(0).step(): -1,
        0,
        tmp_block->block_info().tx_list_size());
    //assert(info->shardora_host_ptr);
    auto& db_batch = info->shardora_host_ptr->db_batch_;
    new_block_cache_callback_(tmp_block, db_batch);
    if (tmp_block->qc().view() > commited_max_view_) {
        commited_max_view_ = tmp_block->qc().view();
    }

    if (kv_sync_ != nullptr) {
        kv_sync_->EraseSyncView(
            tmp_block->qc().network_id(),
            tmp_block->qc().pool_index(),
            tmp_block->qc().view());
    }

    AddNewBlock(tmp_block, db_batch);
    info->valid = true;
    // Always update the LRU from address_array in the committed block.
    // address_array contains post-execution balances/nonces written by DoTransactions.
    // acc_balance_map_ptr holds pre-execution copies from addTxsToPool and must NOT
    // be used here — it would overwrite correct post-execution state with stale data.
    for (int32_t ai = 0; ai < tmp_block->block_info().address_array_size(); ++ai) {
        auto new_addr_info = std::make_shared<address::protobuf::AddressInfo>(
            tmp_block->block_info().address_array(ai));
        auto acc_ptr = account_lru_map_.get(new_addr_info->addr());
        if (!acc_ptr ||
                acc_ptr->latest_height() < new_addr_info->latest_height() ||
                (acc_ptr->latest_height() == new_addr_info->latest_height() &&
                 acc_ptr->tx_index() < new_addr_info->tx_index())) {
            account_lru_map_.insert(new_addr_info);
            SHARDORA_DEBUG("success update address: %s,balance: %lu, "
                "nonce: %lu, new balance: %lu, new nonce: %lu, "
                "latest height: %lu, tx index: %u, new latest height: %lu, new tx index: %u",
                common::Encode::HexEncode(new_addr_info->addr()).c_str(),
                acc_ptr != nullptr ? acc_ptr->balance() : 0,
                acc_ptr != nullptr ? acc_ptr->nonce() : 0,
                new_addr_info->balance(),
                new_addr_info->nonce(),
                acc_ptr != nullptr ? acc_ptr->latest_height() : 0,
                acc_ptr != nullptr ? acc_ptr->tx_index() : 0,
                new_addr_info->latest_height(),
                new_addr_info->tx_index());
        }
    }

    for (int32_t i = 0; i < tmp_block->block_info().unique_hashs_size(); ++i) {
        prefix_db_->SaveOverUniqueHash(tmp_block->block_info().unique_hashs(i), db_batch);
        // The unique hash is now settled on chain, so the pending-statistic
        // record for it must go.  Same batch as SaveOverUniqueHash: once the
        // commit is durable, neither the marker nor the record can be seen
        // without the other, so a restart can never re-admit a committed
        // statistic.
        prefix_db_->RemovePendingStatisticTx(
            tmp_block->block_info().unique_hashs(i), db_batch);
    }

    // Clean up view_with_blocks_ for the parent view before erasing from view_blocks_info_
    // FIX: Only erase parent block from view_blocks_info_ if the parent's height is also
    // committed. Previously we unconditionally erased the parent, which could remove blocks
    // still needed by pending sync operations or MergeAllPrevBalanceMap() chain walks.
    auto b_tm = common::TimeUtils::TimestampMs();
    {
        auto parent_info = Get(tmp_block->parent_hash());
        if (parent_info && parent_info->view_block) {
            auto parent_height = parent_info->view_block->block_info().height();
            if (BlockHeightCommited(
                    prefix_db_,
                    parent_info->view_block->qc().network_id(),
                    parent_info->view_block->qc().pool_index(),
                    parent_height)) {
                view_with_blocks_.erase(parent_info->view_block->qc().view());
                view_blocks_info_.erase(tmp_block->parent_hash());
            }
        }
    }
    if (BlockHeightCommited(
            prefix_db_,
            tmp_block->qc().network_id(), 
            tmp_block->qc().pool_index(),
            tmp_block->block_info().height() + 1)) {
        view_with_blocks_.erase(tmp_block->qc().view());
        view_blocks_info_.erase(tmp_block->qc().view_block_hash());
    }

    if (block_acceptor_) {
        block_acceptor_->CalculateTps(tmp_block->block_info().tx_list_size());
    }

    commited_view_.insert(tmp_block->qc().view());
    if (commited_view_.size() >= 102400u) {
        commited_view_.erase(commited_view_.begin());
    }

    // Fix: Persist pool_latest_info on every block commit so that on restart,
    // the pacemaker initializes with the correct view instead of a stale one.
    // Previously, SaveLatestPoolInfo was only called during genesis/initial sync,
    // so after restart pool_latest_info.view() was 0 or very old, causing
    // "propose view not match leader view" errors on all pools.
    SHARDORA_DEBUG("persist pool_latest_info for %u_%u_%lu, use time: %lu ms", 
        tmp_block->qc().network_id(),
        tmp_block->qc().pool_index(),
        tmp_block->qc().view(),
        common::TimeUtils::TimestampMs() - b_tm);
    {
        pools::protobuf::PoolLatestInfo pool_info;
        pool_info.set_height(tmp_block->block_info().height());
        pool_info.set_hash(tmp_block->qc().view_block_hash());
        pool_info.set_timestamp(tmp_block->block_info().timestamp());
        pool_info.set_view(tmp_block->qc().view());
        db::DbWriteBatch pool_info_batch;
        prefix_db_->SaveLatestPoolInfo(
            tmp_block->qc().network_id(),
            tmp_block->qc().pool_index(),
            pool_info,
            pool_info_batch);
        if (!db_->Put(pool_info_batch).ok()) {
            SHARDORA_ERROR("failed to persist pool_latest_info for %u_%u_%lu",
                tmp_block->qc().network_id(),
                tmp_block->qc().pool_index(),
                tmp_block->qc().view());
        }
    }

    SHARDORA_DEBUG("success SaveLatestPoolInfo %u_%u_%lu_%lu, use time: %lu ms",
        tmp_block->qc().network_id(), 
        tmp_block->qc().pool_index(), 
        tmp_block->qc().view(), 
        tmp_block->block_info().height(),
        (common::TimeUtils::TimestampMs() - b_tm));
// #ifndef NDEBUG
//         for (auto iter = db_batch.data_map_.begin(); iter != db_batch.data_map_.end(); ++iter) {
//             if (memcmp(iter->first.c_str(), protos::kAddressPrefix.c_str(), protos::kAddressPrefix.size()) == 0) {
//                 address::protobuf::AddressInfo addr_info;
//                 if (!addr_info.ParseFromString(iter->second)) {
//                     //assert(false);
//                 }

//                 SHARDORA_DEBUG("new addr commit %u_%u_%lu, success update addr: %s, balance: %lu, nonce: %lu",
//                     tmp_block->qc().network_id(), 
//                     tmp_block->qc().pool_index(), 
//                     tmp_block->qc().view(),
//                     common::Encode::HexEncode(addr_info.addr()).c_str(),
//                     addr_info.balance(),
//                     addr_info.nonce());
//             }
//         }
// #endif
    const auto db_batch_bytes = db_batch.ApproximateSize();
    const auto db_put_begin_ms = common::TimeUtils::TimestampMs();
    if (!db_->Put(db_batch).ok()) {
        SHARDORA_FATAL("write to db failed!");
    }

    SHARDORA_DEBUG("commit block to db success %u_%u_%lu_%lu, batch_bytes: %lu, "
        "db_put_ms: %lu, use time: %lu ms",
        tmp_block->qc().network_id(),
        tmp_block->qc().pool_index(),
        tmp_block->qc().view(),
        tmp_block->block_info().height(),
        db_batch_bytes,
        common::TimeUtils::TimestampMs() - db_put_begin_ms,
        common::TimeUtils::TimestampMs() - b_tm);
    if (pools_mgr_) {
        const auto txover_begin_ms = common::TimeUtils::TimestampMs();
        pools_mgr_->TxOver(pool_index_, *tmp_block);
        const auto txover_ms = common::TimeUtils::TimestampMs() - txover_begin_ms;
        if (txover_ms >= 100lu ||
                tmp_block->block_info().tx_list_size() >= 128) {
            SHARDORA_DEBUG("commit TxOver %u_%u_%lu, txs: %d, txover_ms: %lu",
                tmp_block->qc().network_id(),
                tmp_block->qc().pool_index(),
                tmp_block->block_info().height(),
                tmp_block->block_info().tx_list_size(),
                txover_ms);
        }
    }

    SHARDORA_DEBUG("add block to block manager %u_%u_%lu_%lu, use time: %lu ms", 
        tmp_block->qc().network_id(), 
        tmp_block->qc().pool_index(), 
        tmp_block->qc().view(), 
        tmp_block->block_info().height(),
        (common::TimeUtils::TimestampMs() - b_tm));
    block_mgr_->ConsensusAddBlock(info);
    SHARDORA_DEBUG("success commit view block %u_%u_%lu_%lu, use time: %lu ms",
        tmp_block->qc().network_id(),
        tmp_block->qc().pool_index(),
        tmp_block->qc().view(),
        tmp_block->block_info().height(),
        common::TimeUtils::TimestampMs() - b_tm);
    stored_to_db_view_ = tmp_block->qc().view();

    // This block is now the settled branch at its height, so any sibling it
    // has at its parent's height is an illegal fork and must go.
    EraseIllegalForkSiblings(tmp_block);
    // A committed block whose parent is neither committed nor in memory
    // leaves a gap this chain cannot close on its own; track it so sync
    // keeps asking for the parent every round until it lands.
    TrackParentIfMissing(tmp_block);

    // Advance the committed pointer per block so a block that has to be
    // committed before the walk can restart still leaves the chain pointing
    // at the highest settled height.
    SetLatestCommittedBlock(info);
}

// A committed block settles which branch is real at its parent's height.  Every
// in-memory block at that height whose hash is not the committed block's parent
// belongs to a losing fork: it can never be committed on this chain, and while
// it stays in the maps it keeps answering "height H-1 is already here", so the
// valid branch is never re-synced.  Erase it, then ask sync for the valid hash.
void ViewBlockChain::EraseIllegalForkSiblings(
        const std::shared_ptr<ViewBlock>& committed_block) {
    if (committed_block == nullptr || committed_block->parent_hash().empty()) {
        return;
    }

    const auto network_id = committed_block->qc().network_id();
    const auto pool_idx = committed_block->qc().pool_index();
    const auto committed_height = committed_block->block_info().height();
    if (committed_height <= 1) {
        return;
    }

    const auto parent_height = committed_height - 1;
    const auto& keep_hash = committed_block->parent_hash();
    uint32_t erased = 0;
    for (auto iter = view_blocks_info_.begin(); iter != view_blocks_info_.end();) {
        auto& info = iter->second;
        if (info == nullptr || info->view_block == nullptr) {
            ++iter;
            continue;
        }

        auto& vblock = info->view_block;
        if (vblock->qc().network_id() != network_id ||
                vblock->qc().pool_index() != pool_idx ||
                vblock->block_info().height() != parent_height ||
                iter->first == keep_hash) {
            ++iter;
            continue;
        }

        SHARDORA_DEBUG("erase illegal fork sibling %u_%u_%lu, height: %lu, "
            "hash: %s, keep parent hash: %s",
            vblock->qc().network_id(),
            vblock->qc().pool_index(),
            vblock->qc().view(),
            vblock->block_info().height(),
            common::Encode::HexEncode(iter->first).c_str(),
            common::Encode::HexEncode(keep_hash).c_str());

        // Drop the view-keyed entries first: both cache structures key on view,
        // and the block must be gone from all three maps before its shared_ptr
        // is released.
        auto view = vblock->qc().view();
        auto view_iter = view_with_blocks_.find(view);
        if (view_iter != view_with_blocks_.end() && view_iter->second == info) {
            view_with_blocks_.erase(view_iter);
        }

        iter = view_blocks_info_.erase(iter);
        ++erased;
    }

    if (erased > 0) {
        SHARDORA_DEBUG("erased %u illegal fork siblings at %u_%u height: %lu, "
            "keep parent hash: %s, committed: %s",
            erased,
            network_id,
            pool_idx,
            parent_height,
            common::Encode::HexEncode(keep_hash).c_str(),
            common::Encode::HexEncode(committed_block->qc().view_block_hash()).c_str());
        if (kv_sync_) {
            kv_sync_->AddSyncViewHash(network_id, pool_idx, keep_hash, 0);
        }
    }
}

void ViewBlockChain::TrackParentIfMissing(
        const std::shared_ptr<ViewBlock>& committed_block) {
    if (committed_block == nullptr || committed_block->parent_hash().empty()) {
        return;
    }

    const auto network_id = committed_block->qc().network_id();
    const auto pool_idx = committed_block->qc().pool_index();
    const auto committed_height = committed_block->block_info().height();
    if (committed_height <= 1) {
        return;
    }

    const auto parent_height = committed_height - 1;
    const auto& parent_hash = committed_block->parent_hash();
    // Parent is already committed: the gap this entry would track is closed.
    if (BlockHeightCommited(prefix_db_, network_id, pool_idx, parent_height)) {
        auto tracked_iter = tracked_parents_.find(parent_hash);
        if (tracked_iter != tracked_parents_.end()) {
            SHARDORA_DEBUG("tracked parent %u_%u_%lu now commited, drop track, hash: %s",
                network_id, pool_idx, parent_height,
                common::Encode::HexEncode(parent_hash).c_str());
            tracked_parents_.erase(tracked_iter);
        }

        return;
    }

    // Parent is in memory: the chain can still close the gap by itself.
    if (view_blocks_info_.find(parent_hash) != view_blocks_info_.end()) {
        return;
    }

    TrackedParent tracked;
    tracked.network_id = network_id;
    tracked.pool_index = pool_idx;
    tracked.height = parent_height;
    auto inserted = tracked_parents_.insert({ parent_hash, tracked }).second;
    SHARDORA_DEBUG("%s tracked missing parent %u_%u_%lu, hash: %s, "
        "committed block: %s",
        inserted ? "add" : "already",
        network_id, pool_idx, parent_height,
        common::Encode::HexEncode(parent_hash).c_str(),
        common::Encode::HexEncode(
            committed_block->qc().view_block_hash()).c_str());
}

void ViewBlockChain::RetryTrackedParents() {
    if (tracked_parents_.empty()) {
        return;
    }

    for (auto iter = tracked_parents_.begin(); iter != tracked_parents_.end();) {
        const auto& parent_hash = iter->first;
        auto& tracked = iter->second;
        // The gap closed: the parent's height is committed, or the block
        // arrived in memory and the normal commit path will carry it forward.
        if (BlockHeightCommited(
                prefix_db_, tracked.network_id, tracked.pool_index, tracked.height) ||
                view_blocks_info_.find(parent_hash) != view_blocks_info_.end()) {
            SHARDORA_DEBUG("tracked parent %u_%u_%lu resolved, stop retry, hash: %s",
                tracked.network_id, tracked.pool_index, tracked.height,
                common::Encode::HexEncode(parent_hash).c_str());
            iter = tracked_parents_.erase(iter);
            continue;
        }

        if (kv_sync_) {
            kv_sync_->AddSyncViewHash(
                tracked.network_id, tracked.pool_index, parent_hash, 0);
            SHARDORA_DEBUG("retry tracked parent %u_%u_%lu, hash: %s",
                tracked.network_id, tracked.pool_index, tracked.height,
                common::Encode::HexEncode(parent_hash).c_str());
        }

        ++iter;
    }
}

void ViewBlockChain::HandleTimerMessage() {
    // CheckThreadIdValid();
    auto now_tm_ms = common::TimeUtils::TimestampMs();
    if (prev_check_timeout_blocks_ms_ + 3000u > now_tm_ms) {
        return;
    }

    prev_check_timeout_blocks_ms_ = now_tm_ms;

    // Keep asking for parents that a committed block depends on but that never
    // arrived.  Must run before the early return below: the gap can exist while
    // view_with_blocks_ is nearly empty.
    RetryTrackedParents();

    if (view_with_blocks_.size() <= 1) {
        return;
    }

    SHARDORA_DEBUG("network: %d, pool: %d, now check view_with_blocks_ size: %d, "
        "view_blocks_info_ size: %lu", 
        view_with_blocks_.begin()->second->view_block->qc().network_id(),
        pool_index_, view_with_blocks_.size(), view_blocks_info_.size());
    for (auto iter = view_blocks_info_.begin(); iter != view_blocks_info_.end(); ) {
        auto view_block = iter->second->view_block;
        if (view_block) {
            if (BlockHeightCommited(
                    prefix_db_,
                    view_block->qc().network_id(), 
                    view_block->qc().pool_index(),
                    view_block->block_info().height())) {
                if (BlockHeightCommited(
                        prefix_db_,
                        view_block->qc().network_id(), 
                        view_block->qc().pool_index(),
                        view_block->block_info().height() + 1)) {
                    iter = view_blocks_info_.erase(iter);
                    continue;
                }
            }
        }

        ++iter;
    }

    for (auto iter = view_with_blocks_.rbegin(); iter != view_with_blocks_.rend();) {
        bool commited = false;
        auto cur_view = iter->first;
        auto view_block = iter->second->view_block;
        if (view_block) {
            bool height_commited = BlockHeightCommited(
                prefix_db_,
                view_block->qc().network_id(),
                view_block->qc().pool_index(),
                view_block->block_info().height());
            SHARDORA_DEBUG("network: %d, pool: %d, height: %lu, height_commited: %d, "
                "now check view_with_blocks_ size: %d",
                view_with_blocks_.begin()->second->view_block->qc().network_id(),
                pool_index_,
                view_block->block_info().height(),
                height_commited,
                view_with_blocks_.size());
            if (height_commited) {
                view_with_blocks_.erase(cur_view);
                // Erasing invalidates `iter`; resume the reverse walk at the
                // largest remaining view below the one just removed.
                iter = std::make_reverse_iterator(view_with_blocks_.lower_bound(cur_view));
                continue;
            }

            auto view_block_ptr = CheckCommit(view_block->qc());
            if (view_block_ptr) {
                Commit(view_block_ptr);
                // Commit walks forward and, for every block it commits, erases
                // that block's parent from view_with_blocks_ — which can be the
                // very node `iter` points at (the committed block's parent is
                // always already committed, so that erase always fires).  Erase
                // by key rather than through the now-dangling iterator.
                view_with_blocks_.erase(cur_view);
                commited = true;
                break;
            }
        }

        ++iter;
    }

    // Fallback cleanup: remove view_with_blocks_ entries whose view <= commited_max_view_
    // These are definitely committed and should not linger in memory.
    if (view_with_blocks_.size() > 16) {
        auto committed_view = commited_max_view_.load();
        for (auto it = view_with_blocks_.begin(); it != view_with_blocks_.end(); ) {
            if (it->first <= committed_view) {
                it = view_with_blocks_.erase(it);
            } else {
                break;  // map is ordered by view, no need to continue
            }
        }
    }
}

std::shared_ptr<ViewBlockInfo> ViewBlockChain::CheckCommit(const QC& qc) {
    // fast hotstuff 2 phase commit
    // CheckThreadIdValid();
    if (qc.sign_x().empty()) {
        return nullptr;
    }

    // Blocks must be committed in strictly increasing, contiguous height order.
    // The only block this function may hand back is the one at exactly
    // latest committed height + 1; anything else (a block above a gap, or one
    // whose height is already committed) returns nullptr.  Without this gate a
    // block can be committed while its predecessor is still missing, and when
    // that predecessor lands later its older state overwrites the newer state
    // already written by AddAddressInfo, SaveTemporaryKv,
    // SaveNodeVerificationVector and AddBlsVerifyG2.
    const uint64_t next_height = GetMaxHeight() + 1llu;

    // Height alone does not identify the parent: two different blocks can sit at
    // the same height when the leader changes mid-view (a fork).  Matching only
    // on `next_height` therefore lets a block whose parent hash never equals the
    // committed tip be committed, and its descendants commit on top of it,
    // leaving a parent-hash break in the stored chain.  Anchor every candidate
    // to the tip's hash so only the branch that actually extends the committed
    // chain can be committed.
    auto extends_committed_tip = [&](const std::shared_ptr<ViewBlock>& candidate) {
        if (candidate == nullptr) {
            return false;
        }

        // Nothing committed yet (genesis): there is no tip hash to match.
        auto tip = LatestCommittedBlock();
        if (tip == nullptr || !tip->has_block_info() ||
                tip->block_info().height() == 0) {
            return true;
        }

        if (candidate->parent_hash() == tip->qc().view_block_hash()) {
            return true;
        }

        SHARDORA_DEBUG("pool: %d, fork rejected: block %u_%u_%lu, height: %lu, "
            "parent hash: %s does not extend committed tip: %s, tip height: %lu",
            pool_index_,
            candidate->qc().network_id(), candidate->qc().pool_index(),
            candidate->qc().view(),
            candidate->block_info().height(),
            common::Encode::HexEncode(candidate->parent_hash()).c_str(),
            common::Encode::HexEncode(tip->qc().view_block_hash()).c_str(),
            tip->block_info().height());

        // The candidate's parent sits at the committed tip's height but is a
        // different block, so the whole branch below the candidate is a losing
        // fork.  Nothing on it can ever commit; leaving it in the maps makes it
        // keep answering "this height is already here" and blocks re-sync of the
        // real branch.  Erase the parent and let its descendants be dropped with
        // it -- keyed on the parent's own hash, never on the tip's.
        auto parent_info = Get(candidate->parent_hash());
        if (parent_info != nullptr && parent_info->view_block != nullptr) {
            auto parent_view = parent_info->view_block->qc().view();
            auto view_iter = view_with_blocks_.find(parent_view);
            if (view_iter != view_with_blocks_.end() && view_iter->second == parent_info) {
                view_with_blocks_.erase(view_iter);
            }

            // cached_view_with_blocks_ belongs to the key-value sync timer
            // thread, so the removal is queued rather than done here on a
            // hotstuff thread.
            QueueEraseCachedViewBlock(parent_view, candidate->parent_hash());

            if (kv_sync_) {
                // Queued, not called inline: DropSyncedCandidate touches maps
                // that only the key-value sync timer thread owns.
                kv_sync_->AddDropSyncedCandidate(
                    parent_info->view_block->qc().network_id(),
                    parent_info->view_block->qc().pool_index(),
                    parent_info->view_block->block_info().height(),
                    candidate->parent_hash());
            }

            view_blocks_info_.erase(candidate->parent_hash());
        }

        return false;
    };

    //assert(!qc.view_block_hash().empty());
    auto v_block1_info = Get(qc.view_block_hash());
    if (!v_block1_info || v_block1_info->view_block->qc().view() <= 0llu){
        SHARDORA_DEBUG("pool: %d, Failed get v block 1: %s, %u_%u_%lu",
            pool_index_,
            common::Encode::HexEncode(qc.view_block_hash()).c_str(),
            qc.network_id(), qc.pool_index(), qc.view());
        kv_sync_->AddSyncViewHash(qc.network_id(), qc.pool_index(), qc.view_block_hash(), 0);
        // //assert(false);
        return nullptr;
    }

    if (ViewBlockIsCheckedParentHash(prefix_db_, qc.view_block_hash())) {
        if (v_block1_info->view_block->block_info().height() != next_height) {
            SHARDORA_DEBUG("pool: %d, v block 1 is not the next height to commit: %s, "
                "%u_%u_%lu, height: %lu, next height: %lu",
                pool_index_,
                common::Encode::HexEncode(qc.view_block_hash()).c_str(),
                qc.network_id(), qc.pool_index(), qc.view(),
                v_block1_info->view_block->block_info().height(), next_height);
            return nullptr;
        }

        if (!extends_committed_tip(v_block1_info->view_block)) {
            // A different block already committed at this height; this block
            // belongs to a losing branch and must never be committed.  Leave the
            // maps alone here: the committed tip sits at the same height as this
            // block's parent, so any sibling cleanup keyed on that height would
            // erase the tip itself.
            return nullptr;
        }

        return v_block1_info;
    }

    auto v_block1 = v_block1_info->view_block;
#ifndef NDEBUG
    transport::protobuf::ConsensusDebug cons_debug;
    cons_debug.ParseFromString(v_block1->debug());
    SHARDORA_DEBUG("pool: %d, success get v block 1: %s, %u_%u_%lu, propose_debug: %s",
        pool_index_,
        common::Encode::HexEncode(qc.view_block_hash()).c_str(),
        qc.network_id(), qc.pool_index(), qc.view(), ProtobufToJson(cons_debug).c_str());
#endif
    //assert(v_block1->parent_hash() != qc.view_block_hash());
    //
    // The lookup below answers "commit the parent of the QC'd block", so it can
    // only ever commit a block one height below the QC.  That leaves the QC'd
    // block itself permanently uncommittable through this path: once its parent
    // is committed, next_height moves up to its own height and the parent check
    // (height == next_height - 1) can never pass again, so the chain stalls with
    // a QC'd block sitting exactly at next_height.
    //
    // The two-chain rule does not actually require the parent to be the block we
    // commit here.  It requires the block being committed to be QC-verified and
    // to have a QC-verified child on top of it — that is what fast HotStuff's
    // two-chain (B1 <- B2 <- B3, commit B1) means, and the child is the link that
    // proves B1 is not a fork that will be superseded.  So when the QC'd block is
    // itself next_height, hand it back directly if its child carries a valid QC.
    if (v_block1->block_info().height() == next_height) {
        auto child_info = FindChildBlock(v_block1);
        if (child_info != nullptr && child_info->view_block != nullptr &&
                !child_info->view_block->qc().sign_x().empty() &&
                extends_committed_tip(v_block1)) {
            SHARDORA_DEBUG("pool: %d, commit qc block itself, height: %lu, view: %lu, "
                "child height: %lu, hash: %s",
                pool_index_,
                v_block1->block_info().height(),
                v_block1->qc().view(),
                child_info->view_block->block_info().height(),
                common::Encode::HexEncode(qc.view_block_hash()).c_str());
            return v_block1_info;
        }

        // No QC-verified child yet, so the two-chain rule is not satisfied and
        // B1 may still lose to a sibling.  Ask for the child's view and stop
        // rather than committing on one link.
        SHARDORA_DEBUG("pool: %d, qc block is next height but has no qc child yet, "
            "height: %lu, view: %lu, hash: %s",
            pool_index_,
            v_block1->block_info().height(),
            v_block1->qc().view(),
            common::Encode::HexEncode(qc.view_block_hash()).c_str());
        return nullptr;
    }

    auto v_block2_info = Get(v_block1->parent_hash());
    if (!v_block2_info) {
        SHARDORA_DEBUG("pool: %d, Failed get v block 2 block hash: %s, %u_%u_%lu, now chain: %s", 
            pool_index_,
            common::Encode::HexEncode(v_block1->parent_hash()).c_str(), 
            qc.network_id(), 
            qc.pool_index(), 
            v_block1->qc().view() - 1,
            String().c_str());
        if (v_block1->qc().view() > 0 && !BlockHeightCommited(
                prefix_db_,
                v_block1->qc().network_id(),
                v_block1->qc().pool_index(),
                v_block1->block_info().height() - 1)) {
            kv_sync_->AddSyncViewHash(qc.network_id(), qc.pool_index(), v_block1->parent_hash(), 0);
        }
        return nullptr;
    }

    auto v_block2 = v_block2_info->view_block;
    if (v_block2->block_info().height() + 1 != v_block1->block_info().height()) {
        SHARDORA_DEBUG("pool: %d, Failed get v block 2 ref: %s, "
            "v_block2->block_info().height() + 1 != v_block1->block_info().height(): %lu, %lu",
            pool_index_,
            common::Encode::HexEncode(v_block1->parent_hash()).c_str(),
            v_block2->block_info().height(),
            v_block1->block_info().height());
        return nullptr;
    }

    if (v_block2->block_info().height() != next_height) {
        SHARDORA_DEBUG("pool: %d, v block 2 is not the next height to commit: %s, "
            "%u_%u_%lu, height: %lu, next height: %lu",
            pool_index_,
            common::Encode::HexEncode(v_block1->parent_hash()).c_str(),
            qc.network_id(), qc.pool_index(), qc.view(),
            v_block2->block_info().height(), next_height);
        return nullptr;
    }

    if (!extends_committed_tip(v_block2)) {
        return nullptr;
    }

    return v_block2_info;
}

void ViewBlockChain::AddNewBlock(
        const std::shared_ptr<view_block::protobuf::ViewBlockItem>& view_block_item,
        db::DbWriteBatch& db_batch) {
    //assert(!view_block_item->qc().sign_x().empty());
    auto* block_item = &view_block_item->block_info();
    auto btime = common::TimeUtils::TimestampMs();
    SHARDORA_DEBUG("new block coming sharding id: %u_%d_%lu, view: %u_%u_%lu,"
        "tx size: %u, hash: %s, prehash: %s, elect height: %lu, tm height: %lu, step: %d, status: %d",
        view_block_item->qc().network_id(),
        view_block_item->qc().pool_index(),
        block_item->height(),
        view_block_item->qc().network_id(),
        view_block_item->qc().pool_index(),
        view_block_item->qc().view(),
        block_item->tx_list_size(),
        common::Encode::HexEncode(view_block_item->qc().view_block_hash()).c_str(),
        common::Encode::HexEncode(view_block_item->parent_hash()).c_str(),
        view_block_item->qc().elect_height(),
        block_item->timeblock_height(),
        (view_block_item->block_info().tx_list_size() > 0 ? view_block_item->block_info().tx_list(0).step() : -1),
        (view_block_item->block_info().tx_list_size() > 0 ? view_block_item->block_info().tx_list(0).status() : -1));
    //assert(view_block_item->qc().elect_height() >= 1);
    prefix_db_->SaveBlock(*view_block_item, db_batch);
    prefix_db_->SaveBlockUserTxs(*view_block_item, db_batch);
    prefix_db_->SaveValidViewBlockParentHash(
        view_block_item->parent_hash(), 
        view_block_item->qc().network_id(),
        view_block_item->qc().pool_index(),
        view_block_item->qc().view(),
        db_batch);

    if (block_item->has_elect_block()) {
        prefix_db_->SaveLatestElectBlock(block_item->elect_block(), db_batch);
    }

    if (block_item->has_prev_elect_block()) {
        prefix_db_->SaveElectHeightWithBlock(
            block_item->prev_elect_block().shard_network_id(), 
            block_item->prev_elect_block().elect_height(), 
            view_block_item->qc().view_block_hash(), 
            db_batch);
    }
}

bool ViewBlockChain::IsValid() {
    // CheckThreadIdValid();
    if (Size() == 0) {
        return false;
    }

    uint32_t num = 0;
    for (auto it = view_blocks_info_.begin(); it != view_blocks_info_.end(); it++) {
        auto& vb = it->second->view_block;
        if (!vb) {
            continue;
        }

        auto parent_info = Get(vb->parent_hash());
        if (parent_info == nullptr) {
            num++;
        }
    }    

    return num == 1;
}

std::string ViewBlockChain::String() const {
#ifdef NDEBUG
    return "";
#endif
    std::vector<std::shared_ptr<ViewBlock>> view_blocks;
    for (auto it = view_blocks_info_.begin(); it != view_blocks_info_.end(); it++) {
        if (it->second->view_block) {
            view_blocks.push_back(it->second->view_block);
            SHARDORA_DEBUG("view block view: %lu, height: %lu, hash: %s, phash: %s, has sign: %d", 
                it->second->view_block->qc().view(),
                it->second->view_block->block_info().height(),
                common::Encode::HexEncode(it->second->view_block->qc().view_block_hash()).c_str(),
                common::Encode::HexEncode(it->second->view_block->parent_hash()).c_str(),
                !it->second->view_block->qc().sign_x().empty());
        }
    }

    if (view_blocks.empty()) {
        return "";
    }

    std::sort(
            view_blocks.begin(), 
            view_blocks.end(), 
            [](const std::shared_ptr<ViewBlock>& a, const std::shared_ptr<ViewBlock>& b) {
        return a->qc().view() < b->qc().view();
    });

    std::string ret;
    std::string block_height_str;
    std::set<uint64_t> height_set;
    std::set<uint64_t> view_set;
    for (const auto& vb : view_blocks) {
        ret += "," + std::to_string(vb->qc().view());
        block_height_str += "," + std::to_string(vb->block_info().height());
        height_set.insert(vb->block_info().height());
        view_set.insert(vb->qc().view());
    }

    SHARDORA_DEBUG("network: %u, get chain pool: %u, views: %s, all size: %u, block_height_str: %s",
        view_blocks[0]->qc().network_id(),
        pool_index_, ret.c_str(), view_blocks_info_.size(), block_height_str.c_str());
    //assert(height_set.size() < 256);
    return ret;
}

// Get the information of the latest block in db and its QC
Status GetLatestViewBlockFromDb(
        uint32_t sharding_id,
        const std::shared_ptr<db::Db>& db,
        const uint32_t& pool_index,
        std::shared_ptr<ViewBlock>& view_block) {
    auto prefix_db = std::make_shared<protos::PrefixDb>(db);
    pools::protobuf::PoolLatestInfo pool_info;
    if (!prefix_db->GetLatestPoolInfo(
            sharding_id,
            pool_index,
            &pool_info)) {
        SHARDORA_DEBUG("failed get genesis block net: %u, pool: %u", sharding_id, pool_index);
        return Status::kError;
    }

    // Get the qc information packaged by the view_block corresponding to the block. If not, it is the genesis block.
    View view = pool_info.view();
    uint32_t leader_idx = 0;
    HashStr parent_hash = "";
    auto& pb_view_block = *view_block;
    auto r = prefix_db->GetBlockWithHeight(
        sharding_id, 
        pool_index, 
        pool_info.height(), 
        &pb_view_block);
    if (!r) {
        SHARDORA_DEBUG("failed get genesis block net: %u, pool: %u, height: %lu",
            sharding_id, pool_index, pool_info.height());
        //assert(false);
        return Status::kError;
    }

    SHARDORA_DEBUG("%u_%u_%lu, pool: %d, latest vb from db2, hash: %s, view: %lu, "
        "leader: %d, parent_hash: %s, sign x: %s, sign y: %s",
        sharding_id, pool_index, pb_view_block.qc().view(),
        pool_index,
        common::Encode::HexEncode(view_block->qc().view_block_hash()).c_str(),
        pb_view_block.qc().view(), pb_view_block.qc().leader_idx(),
        common::Encode::HexEncode(pb_view_block.parent_hash()).c_str(),
        common::Encode::HexEncode(view_block->qc().sign_x()).c_str(),
        common::Encode::HexEncode(view_block->qc().sign_y()).c_str());    
    return Status::kSuccess;
}

bool ViewBlockChain::GetPrevStorageKeyValue(
        const std::string& parent_hash, 
        const std::string& id, 
        const std::string& key, 
        std::string* val) {
    std::string phash = parent_hash;
    uint32_t depth = 0;
    const uint32_t kMaxTraversalDepth = 16;
    while (true) {
        if (phash.empty() || depth >= kMaxTraversalDepth) {
            break;
        }

        auto it = view_blocks_info_.find(phash);
        if (it == view_blocks_info_.end()) {
            break;
        }

        if (it->second->view_block->qc().view() <= stored_to_db_view_) {
            break;
        }

        if (it->second->shardora_host_ptr) {
            auto res = it->second->shardora_host_ptr->GetCachedKeyValue(id, key, val);
            if (res == shardoravm::kShardoravmSuccess) {
                return true;
            }
        }

        if (!it->second->view_block) {
            break;
        }
        
        phash = it->second->view_block->parent_hash();
        ++depth;
    }

    return false;
}

evmc::bytes32 ViewBlockChain::GetPrevStorageBytes32KeyValue(
        const std::string& parent_hash,
        const evmc::address& addr,
        const evmc::bytes32& key) {
    // Traverse view chain — no caching: cached values become stale when blocks
    // commit and update the view chain, causing subsequent blocks to read wrong
    // base values for EVM storage slots (e.g. totalSupply decremented incorrectly).
    std::string phash = parent_hash;
    while (true) {
        if (phash.empty()) {
            break;
        }

        auto it = view_blocks_info_.find(phash);
        if (it == view_blocks_info_.end()) {
            break;
        }

        if (it->second->view_block->qc().view() <= stored_to_db_view_) {
            break;
        }

        if (it->second->shardora_host_ptr) {
            auto res = it->second->shardora_host_ptr->GetCachedStorage(addr, key);
            if (res) {
                return res;
            }
        }

        if (!it->second->view_block) {
            break;
        }

        phash = it->second->view_block->parent_hash();
    }

    evmc::bytes32 tmp_val;
    return tmp_val;
}

void ViewBlockChain::MergeAllPrevBalanceMap(
        const std::string& parent_hash, 
        BalanceAndNonceMap& acc_balance_map) {
    // CheckThreadIdValid();
    std::string phash = parent_hash;
    uint32_t count = 0;
    while (true) {
        if (phash.empty()) {
            break;
        }

        auto it = view_blocks_info_.find(phash);
        if (it == view_blocks_info_.end()) {
            break;
        }

        if (it->second->view_block->qc().view() <= stored_to_db_view_) {
            break;
        }

        if (it->second->acc_balance_map_ptr) {
            auto& prev_acc_balance_map = *it->second->acc_balance_map_ptr;
            for (auto iter = prev_acc_balance_map.begin(); iter != prev_acc_balance_map.end(); ++iter) {
                auto fiter = acc_balance_map.find(iter->first);
                if (fiter == acc_balance_map.end()) {
                    acc_balance_map[iter->first] = std::make_shared<address::protobuf::AddressInfo>(*iter->second);
                    SHARDORA_DEBUG("merge prev all balance merge prev account balance %s, "
                        "balance: %lu, nonce: %lu, %u_%u_%lu, block height: %lu",
                        common::Encode::HexEncode(iter->first).c_str(), 
                        iter->second->balance(), 
                        iter->second->nonce(), 
                        it->second->view_block->qc().network_id(), 
                        it->second->view_block->qc().pool_index(),
                        it->second->view_block->qc().view(),
                        it->second->view_block->block_info().height());
                }
            }
        }

        if (!it->second->view_block) {
            break;
        }
        
        phash = it->second->view_block->parent_hash();
    }
}

int ViewBlockChain::CheckTxNonceValid(
        const std::string& addr, 
        uint64_t nonce, 
        const std::string& parent_hash,
        uint64_t* now_nonce,
        const BalanceAndNonceMap* merged_balance_map) {
    if (merged_balance_map != nullptr) {
        auto iter = merged_balance_map->find(addr);
        if (iter != merged_balance_map->end()) {
            return CompareTxNonceResult(
                nonce, iter->second->nonce(), now_nonce, addr, parent_hash);
        }

        auto addr_info = ChainGetAccountInfo(addr);
        if (addr_info == nullptr) {
            SHARDORA_DEBUG("failed check tx nonce not exists in db: %s, %lu, phash: %s",
                common::Encode::HexEncode(addr).c_str(),
                nonce,
                common::Encode::HexEncode(parent_hash).c_str());
            return -1;
        }

        return CompareTxNonceResult(
            nonce, addr_info->nonce(), now_nonce, addr, parent_hash);
    }

    // CheckThreadIdValid();
    std::string phash = parent_hash;
    while (true) {
        if (phash.empty()) {
            break;
        }

        auto it = view_blocks_info_.find(phash);
        if (it == view_blocks_info_.end()) {
            break;
        }

        if (it->second->view_block->qc().view() <= stored_to_db_view_) {
            break;
        }

        if (it->second->acc_balance_map_ptr) {
            auto& tmp_map = *it->second->acc_balance_map_ptr;
            auto iter = tmp_map.find(addr);
            if (iter != tmp_map.end()) {
                return CompareTxNonceResult(
                    nonce, iter->second->nonce(), now_nonce, addr, parent_hash);
            }
        }

        if (!it->second->view_block) {
            return -1;
        }
        
        phash = it->second->view_block->parent_hash();
    }

    auto addr_info = ChainGetAccountInfo(addr);
    if (addr_info == nullptr) {
        SHARDORA_DEBUG("failed check tx nonce not exists in db: %s, %lu, phash: %s", 
            common::Encode::HexEncode(addr).c_str(), 
            nonce,
            common::Encode::HexEncode(parent_hash).c_str());
        return -1;
    }

    return CompareTxNonceResult(
        nonce, addr_info->nonce(), now_nonce, addr, parent_hash);
}

void ViewBlockChain::RecoverHighViewBlock() {
    if (!db_ || !prefix_db_) {
        SHARDORA_DEBUG("db_ or prefix_db_ is null for %u", pool_index_);
        
        return;
    }

    auto net_id = common::GlobalInfo::Instance()->network_id();
    if (net_id == common::kInvalidUint32) {
        SHARDORA_DEBUG("invalid network id for %u", pool_index_);
        return;
    }

    auto view_block_ptr = std::make_shared<ViewBlock>();
    if (!prefix_db_->GetHighViewBlock(net_id, pool_index_, view_block_ptr.get())) {
        SHARDORA_DEBUG("no persisted high view block for %u_%u", net_id, pool_index_);
        return;
    }

    if (high_view_block_ == nullptr ||
            high_view_block_->qc().view() < view_block_ptr->qc().view()) {
        high_view_block_ = view_block_ptr;
        high_view_block_view_.store(high_view_block_->qc().view());
        SHARDORA_DEBUG("recovered high view block from db: %u_%u_%lu, height: %lu, hash: %s",
            high_view_block_->qc().network_id(),
            pool_index_,
            high_view_block_->qc().view(),
            high_view_block_->block_info().height(),
            common::Encode::HexEncode(high_view_block_->qc().view_block_hash()).c_str());
    } else {
        SHARDORA_DEBUG("high_view_block_ already newer: %lu vs %lu",
            high_view_block_->qc().view(), view_block_ptr->qc().view());
    }
}

void ViewBlockChain::UpdateHighViewBlock(const view_block::protobuf::QcItem& qc_item) {
    if (qc_item.view_block_hash().empty()) {
        SHARDORA_DEBUG("qc_item view_block_hash is empty for %u_%u_%lu",
            qc_item.network_id(), qc_item.pool_index(), qc_item.view());
        return;
    }

    auto view_block_ptr_info = Get(qc_item.view_block_hash());
    if (!view_block_ptr_info) {
        view_block_ptr_info = std::make_shared<ViewBlockInfo>();
        view_block_ptr_info->view_block = std::make_shared<ViewBlock>();
        auto& view_block = *view_block_ptr_info->view_block;
        if (!prefix_db_->GetBlock(qc_item.view_block_hash(), &view_block)) {
            SHARDORA_DEBUG("failed get view block %u_%u_%lu, hash: %s",
                qc_item.network_id(), 
                qc_item.pool_index(), 
                qc_item.view(), 
                common::Encode::HexEncode(qc_item.view_block_hash()).c_str());
            kv_sync_->AddSyncViewHash(
                qc_item.network_id(), 
                qc_item.pool_index(), 
                qc_item.view_block_hash(), 
                0);
            // Block not in DB yet (sync pending). Create a placeholder view block
            // from the QC so that BOTH high_view_block_ pointer AND high_view_block_view_
            // advance together. This keeps GetLeader()'s out_view consistent with the
            // network's current view, allowing the backup node to accept proposals
            // and participate in consensus while sync catches up.
            // if (high_view_block_ == nullptr || 
            //         high_view_block_->qc().view() < qc_item.view()) {
            //     auto placeholder = std::make_shared<ViewBlock>();
            //     *placeholder->mutable_qc() = qc_item;
            //     high_view_block_ = placeholder;
            //     high_view_block_view_.store(qc_item.view());
            //     SHARDORA_DEBUG("advanced high_view_block via QC placeholder: %u_%u_%lu, hash: %s",
            //         qc_item.network_id(), qc_item.pool_index(), qc_item.view(),
            //         common::Encode::HexEncode(qc_item.view_block_hash()).c_str());
            // }
            return;
        }

        SetViewBlockToMap(view_block_ptr_info);
    }

    auto view_block_ptr = view_block_ptr_info->view_block;
    if (chain_type_ == kLocalChain && !IsQcTcValid(view_block_ptr->qc())) {
        view_block_ptr->mutable_qc()->set_sign_x(qc_item.sign_x());
        view_block_ptr->mutable_qc()->set_sign_y(qc_item.sign_y());
        if (qc_item.has_pq_suite()) {
            auto* q = view_block_ptr->mutable_qc();
            q->set_pq_suite(qc_item.pq_suite());
            q->set_pq_signers(qc_item.pq_signers());
            q->set_pq_proof(qc_item.pq_proof());
            q->set_pq_slot_epoch(qc_item.pq_slot_epoch());
        }
    }

    if (chain_type_ == kLocalChain) {
        cached_block_queue_.push(view_block_ptr_info);
        SHARDORA_DEBUG("success add view block info cached_block_queue_: %u, %u_%u_%lu_%lu",
            cached_block_queue_.size(), 
            view_block_ptr->qc().network_id(), 
            view_block_ptr->qc().pool_index(), 
            view_block_ptr->qc().view(), 
            view_block_ptr->block_info().height());
    }

    // A QC at the same height as the committed block can belong to a fork
    // sibling.  Advancing high_view_block_ to it would make the leader propose
    // on that fork and backups vote on it, so the branch must first be shown to
    // extend the committed tip.  A block that does not is still stored above
    // (it may be needed to answer sync), but it never becomes the high block.
    //
    // The parent-height check catches the case one level further out: when the
    // parent's height is already committed, the QC proves a quorum voted for a
    // block whose branch lost at that height, which the tip walk alone may not
    // see if the parent is still in memory with a stale status.
    if (!ExtendsCommittedTip(*view_block_ptr) ||
            ParentHeightCommittedOnOtherBranch(*view_block_ptr)) {
        auto committed_tip = LatestCommittedBlock();
        SHARDORA_DEBUG("pool: %d, reject high view block on fork branch: %u_%u_%lu, "
            "height: %lu, parent hash: %s, committed tip: %s, tip height: %lu",
            pool_index_,
            view_block_ptr->qc().network_id(),
            view_block_ptr->qc().pool_index(),
            view_block_ptr->qc().view(),
            view_block_ptr->block_info().height(),
            common::Encode::HexEncode(view_block_ptr->parent_hash()).c_str(),
            committed_tip ? common::Encode::HexEncode(
                committed_tip->qc().view_block_hash()).c_str() : "",
            committed_tip && committed_tip->has_block_info() ?
                committed_tip->block_info().height() : 0);
        return;
    }

    // The candidate is on the committed branch.  It replaces the current high
    // block when it is taller, or equally tall with a higher view -- and also
    // when the current high block is stale or sits on a fork branch, because a
    // fork branch usually carries the *higher* view, so view order alone would
    // never let the valid branch take the pointer back.
    bool high_block_on_fork = high_view_block_ != nullptr &&
        (!ExtendsCommittedTip(*high_view_block_) ||
            ParentHeightCommittedOnOtherBranch(*high_view_block_));

    // Self-heal: the high block may have been promoted onto a branch whose parent
    // height has since committed to a different block.  Left alone it would keep
    // pulling the leader onto a dead branch, and no later candidate can displace
    // it (the dead branch carries the higher view), so it is repointed at the
    // committed tip, which is the only parent that can still extend the chain.
    if (high_block_on_fork) {
        auto committed_tip = LatestCommittedBlock();
        if (committed_tip != nullptr && committed_tip->has_block_info() &&
                committed_tip->qc().view_block_hash() !=
                    high_view_block_->qc().view_block_hash()) {
            SHARDORA_WARN("pool: %d, high view block %s is on a dead branch "
                "(view: %lu, height: %lu, parent: %s), repoint to committed tip "
                "(view: %lu, height: %lu, hash: %s)",
                pool_index_,
                common::Encode::HexEncode(
                    high_view_block_->qc().view_block_hash()).c_str(),
                high_view_block_->qc().view(),
                high_view_block_->block_info().height(),
                common::Encode::HexEncode(high_view_block_->parent_hash()).c_str(),
                committed_tip->qc().view(),
                committed_tip->block_info().height(),
                common::Encode::HexEncode(
                    committed_tip->qc().view_block_hash()).c_str());
            high_view_block_ = committed_tip;
            high_view_block_view_.store(committed_tip->qc().view());
            high_block_on_fork = false;
        }
    }
    if (high_view_block_ == nullptr || high_view_block_->qc().sign_x().empty() ||
            !high_view_block_->block_info().has_height() || high_block_on_fork ||
            high_view_block_->block_info().height() < view_block_ptr->block_info().height() ||
            high_view_block_->qc().view() < view_block_ptr->qc().view()) {
#ifndef NDEBUG
        if (high_view_block_ != nullptr) {
            SHARDORA_DEBUG("success add update old high view: %lu, high hash: %s, "
                "new view: %lu, block: %s, %u_%u_%lu, parent hash: %s, tx size: %u ",
                high_view_block_->qc().view(),
                common::Encode::HexEncode(high_view_block_->qc().view_block_hash()).c_str(),
                view_block_ptr->qc().view(),
                common::Encode::HexEncode(view_block_ptr->qc().view_block_hash()).c_str(),
                view_block_ptr->qc().network_id(),
                view_block_ptr->qc().pool_index(),
                view_block_ptr->block_info().height(),
                common::Encode::HexEncode(view_block_ptr->parent_hash()).c_str(),
                view_block_ptr->block_info().tx_list_size());
        }
#endif
        
        high_view_block_ = view_block_ptr;
        SHARDORA_DEBUG("final success add update high hash: %s, "
            "new view: %lu, block: %s, %u_%u_%lu, block tm: %lu, parent hash: %s, tx size: %u ",
            common::Encode::HexEncode(high_view_block_->qc().view_block_hash()).c_str(),
            high_view_block_->qc().view(),
            common::Encode::HexEncode(view_block_ptr->qc().view_block_hash()).c_str(),
            high_view_block_->qc().network_id(),
            high_view_block_->qc().pool_index(),
            high_view_block_->block_info().height(),
            high_view_block_->block_info().timestamp(),
            common::Encode::HexEncode(high_view_block_->parent_hash()).c_str(),
            high_view_block_->block_info().tx_list_size());
        high_view_block_view_.store(high_view_block_->qc().view());
    }
}

protos::AddressInfoPtr ViewBlockChain::ChainGetAccountInfo(const std::string& addr) {
    protos::AddressInfoPtr addr_info = account_lru_map_.get(addr);
    if (addr_info != nullptr) {
        return addr_info;
    }

    auto thread_idx = 0;  // common::GlobalInfo::Instance()->get_thread_index();
    addr_info = account_mgr_->GetAcountInfoFromDb(addr);
    if (!addr_info) {
        BLOCK_DEBUG(
            "get account failed[%s] in thread_idx:%d", 
            common::Encode::HexEncode(addr).c_str(), thread_idx);
    } else {
        // Use atomic get_or_insert to avoid TOCTOU race: another thread
        // may have inserted the same key between our get() above and now.
        addr_info = account_lru_map_.get_or_insert(addr, addr_info);
        SHARDORA_DEBUG("success update address: %s, balance: %lu, nonce: %lu",
            common::Encode::HexEncode(addr_info->addr()).c_str(),
            addr_info->balance(),
            addr_info->nonce());
    }

    return addr_info;
}

void ViewBlockChain::AddPoolStatisticTag(uint64_t height, uint64_t timeblock_addr_nonce) {
    auto msg_ptr = std::make_shared<transport::TransportMessage>();
    auto tx = msg_ptr->header.mutable_tx_proto();
    auto unique_hash = common::Hash::keccak256("pool_statistic_tag_" + 
        std::to_string(network::GetLocalConsensusNetworkId()) + "_" + 
        std::to_string(pool_index_) + "_" + 
        std::to_string(height));
    tx->set_key(unique_hash);
    char data[8] = {0};
    uint64_t* udata = (uint64_t*)data;
    udata[0] = height;
    tx->set_value(std::string(data, sizeof(data)));
    tx->set_pubkey("");
    tx->set_step(pools::protobuf::kPoolStatisticTag);
    tx->set_gas_limit(0);
    tx->set_amount(0);
    tx->set_gas_price(common::kBuildinTransactionGasPrice);
    tx->set_nonce(timeblock_addr_nonce);
    msg_ptr->address_info = account_mgr_->pools_address_info(
        pools::protobuf::kPoolStatisticTag, pool_index_);
    SHARDORA_DEBUG("check create kPoolStatisticTag nonce: %lu, pool idx: %u, "
        "pool addr: %s, addr get pool: %u, height: %lu, unique_hash: %s",
        tx->nonce(), 
        pool_index_,
        common::Encode::HexEncode(account_mgr_->pool_base_addrs(pools::protobuf::kPoolStatisticTag, pool_index_)).c_str(),
        pool_index_,
        height,
        common::Encode::HexEncode(unique_hash).c_str());
    //assert(msg_ptr->address_info != nullptr);
    tx->set_to(msg_ptr->address_info->addr());
    pools_mgr_->AddPoolMessage(msg_ptr);
    SHARDORA_DEBUG("success create kPoolStatisticTag nonce: %lu, pool idx: %u, "
        "pool addr: %s, addr get pool: %u, height: %lu, unique_hash: %s",
        tx->nonce(), 
        pool_index_,
        common::Encode::HexEncode(msg_ptr->address_info->addr()).c_str(),
        common::GetAddressPoolIndex(msg_ptr->address_info->addr()),
        height,
        common::Encode::HexEncode(unique_hash).c_str());
}

void ViewBlockChain::OnTimeBlock(
        uint64_t lastest_time_block_tm,
        uint64_t latest_time_block_height,
        uint64_t vss_random,
        uint64_t timeblock_addr_nonce) {
    SHARDORA_DEBUG("new timeblock coming: %lu, %lu, lastest_time_block_tm: %lu",
        static_cast<uint64_t>(latest_timeblock_height_), latest_time_block_height, lastest_time_block_tm);
    if (latest_timeblock_height_ < latest_time_block_height) {
        latest_timeblock_height_ = latest_time_block_height;
    }

    if (latest_time_block_height > 1) {
        if (!common::GlobalInfo::Instance()->test_force_rotate() ||
                pool_index_ == common::kImmutablePoolSize) {
            AddPoolStatisticTag(latest_time_block_height, timeblock_addr_nonce);
        }
    }
}

} // namespace hotstuff

} // namespace shardora
