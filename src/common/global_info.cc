#include "common/global_info.h"

#include "common/random.h"
#include "common/hash.h"
#include "common/country_code.h"
#include "common/log.h"
#include "common/encode.h"
#include "common/time_utils.h"
#include "transport/transport_utils.h"

#include <cstdlib>

namespace shardora {

namespace common {

static const std::string kAccountAddress("");

namespace {

std::string NormalizePath(std::string path) {
    while (path.size() > 1 && (path.back() == '/' || path.back() == '\\')) {
        path.pop_back();
    }
    return path.empty() ? "." : path;
}

}  // namespace

GlobalInfo* GlobalInfo::Instance() {
    static GlobalInfo ins;
    return &ins;
}

GlobalInfo::GlobalInfo() {
}

GlobalInfo::~GlobalInfo() {
}

void GlobalInfo::Timer() {
    for (uint32_t i = 0; i < 64; ++i) {
        auto count = shared_obj_count_[i].fetch_add(0);
        if (count <= 64) {
            continue;
        }

        if (count > shared_obj_max_count_[i]) {
            shared_obj_max_count_[i] = count;
        }

        SHARDORA_DEBUG("index %d get all shared object count now: %d, max: %d", 
            i, count, shared_obj_max_count_[i]);
    }

    tick_ptr_->CutOff(20000000lu, std::bind(&GlobalInfo::Timer, this));
}

int GlobalInfo::Init(const common::Config& config) {
#ifndef NDEBUG
    tick_ptr_ = std::make_shared<common::Tick>();
    tick_ptr_->CutOff(2000000lu, std::bind(&GlobalInfo::Timer, this));
#endif
    begin_run_timestamp_ms_ = common::TimeUtils::TimestampMs() + 60000lu;
    config.Get("shardora", "consensus_thread_count", hotstuff_thread_count_);
    message_handler_thread_count_ = hotstuff_thread_count_ + 2;

    if (!config.Get("shardora", "local_ip", config_local_ip_)) {
        SHARDORA_ERROR("get shardora local_ip from config failed.");
    }

    config.Get("shardora", "local_port", config_local_port_);
    if (!config.Get("shardora", "http_port", http_port_)) {
        http_port_ = 0;
    }
       
    config.Get("shardora", "sharding_min_nodes_count", sharding_min_nodes_count_);
    config.Get("shardora", "for_ck", for_ck_server_);
    config.Get("shardora", "for_explorer", for_explorer_);
    config.Get("shardora", "each_shard_max_members", each_shard_max_members_);
    config.Get("shardora", "test_replace_count", test_replace_count_);
    uint32_t force_rotate_cfg = 0u;
    config.Get("shardora", "test_force_rotate", force_rotate_cfg);
    test_force_rotate_ = (force_rotate_cfg != 0u);
    pqc_only_tx_ = use_falcon_labrador();
    uint32_t pqc_only_tx_cfg = pqc_only_tx_ ? 1u : 0u;
    if (config.Get("shardora", "pqc_only_tx", pqc_only_tx_cfg)) {
        pqc_only_tx_ = (pqc_only_tx_cfg != 0u);
    }
    config.Get("shardora", "pq_backend", pq_backend_);
    config.Get("shardora", "join_root", join_root_);
    std::string str_contry;
    if (!config.Get("shardora", "country", str_contry) || str_contry.empty()) {
        SHARDORA_ERROR("get shardora country from config failed.");
    }

    if (!config.Get("shardora", "first_node", config_first_node_)) {
        SHARDORA_ERROR("get shardora first_node from config failed.");
    }

    config.Get("shardora", "public_ip", config_public_ip_);
    config.Get("shardora", "public_port", config_public_port_);
    config.Get("shardora", "node_tag", node_tag_);
    ip_db_path_ = "./conf/GeoLite2-City.mmdb";
    config.Get("shardora", "ip_db_path", ip_db_path_);
    const char* env_root_path = std::getenv("SHARDORA_ROOT");
    if (env_root_path != nullptr && env_root_path[0] != '\0') {
        root_path_ = env_root_path;
    }
    config.Get("shardora", "root_path", root_path_);
    root_path_ = NormalizePath(root_path_);
    server_cert_path_ = RootPathFile("server-cert.pem");
    server_key_path_ = RootPathFile("server-key.pem");
    config.Get("shardora", "server_cert_path", server_cert_path_);
    config.Get("shardora", "server_key_path", server_key_path_);
    config.Get("shardora", "missing_node", missing_node_);
    config.Get("shardora", "ck_port", ck_port_);
    config.Get("shardora", "ck_host", ck_host_);
    config.Get("shardora", "ck_user", ck_user_);
    config.Get("shardora", "ck_pass", ck_pass_);
    config.Get("shardora", "tx_user_qps_limit_window_sconds", tx_user_qps_limit_window_sconds_);
    config.Get("shardora", "tx_user_qps_limit_window", tx_user_qps_limit_window_);
    config.Get("shardora", "each_tx_pool_max_txs", each_tx_pool_max_txs_);
    config.Get("shardora", "test_pool_index", test_pool_index_);
    config.Get("shardora", "test_tx_tps", test_tx_tps_);
    config.Get("shardora", "leader_change_init_tm", leader_change_init_tm_);
    leader_change_init_tm_ = 120;
    if (each_tx_pool_max_txs_ < 10240) {
        each_tx_pool_max_txs_ = 10240;
    }
  
    return kCommonSuccess;
}

std::string GlobalInfo::RootPathFile(const std::string& file_name) const {
    if (file_name.empty()) {
        return root_path_;
    }
    if (file_name.front() == '/' || file_name.front() == '\\') {
        return file_name;
    }
    return root_path_ + "/" + file_name;
}

uint8_t GlobalInfo::get_thread_index() {
    auto now_thread_id_tmp = std::this_thread::get_id();
    uint32_t now_thread_id = *(uint32_t*)&now_thread_id_tmp;
    uint8_t thread_idx = 0;
    if (should_check_thread_all_valid_) {
        std::lock_guard<std::mutex> g(now_valid_thread_index_mutex_);
        auto iter = thread_with_index_.find(now_thread_id);
        if (iter == thread_with_index_.end()) {
            thread_idx = NextThreadIndexLocked(now_thread_id);
        } else {
            thread_idx = iter->second;
        }

        auto now_tm_ms = common::TimeUtils::TimestampMs();
        if (main_inited_success_ && begin_run_timestamp_ms_ <= now_tm_ms) {
            should_check_thread_all_valid_ = false;
        }
    } else {
        std::lock_guard<std::mutex> g(now_valid_thread_index_mutex_);
        auto iter = thread_with_index_.find(now_thread_id);
        if (iter == thread_with_index_.end()) {
            // Thread started after the registration window; still assign a unique index
            // so it doesn't collide with index-0 and corrupt the SPSC send queue.
            thread_idx = NextThreadIndexLocked(now_thread_id);
            SHARDORA_WARN("late thread registered: tid=%u -> idx=%u", now_thread_id, (uint32_t)thread_idx);
        } else {
            thread_idx = iter->second;
        }
    }

    return thread_idx;
}

// Every caller indexes a fixed kMaxThreadCount-sized array with the result
// (item_queues_, output_queues_, block_queues_, ...), so the value must stay
// below that bound.  Registration is unbounded -- a process with more than
// kMaxThreadCount threads keeps handing out fresh indexes -- which would index
// past the end of those arrays.  Past the bound the threads share the last
// slot: different threads on one SPSC queue is undesirable, but a mutex on the
// producer side would cost far more than the rare overflow, and out-of-bounds
// writes are not an option.
uint8_t GlobalInfo::NextThreadIndexLocked(uint32_t thread_id) {
    uint8_t thread_idx = now_valid_thread_index_;
    if (thread_idx < common::kMaxThreadCount) {
        ++now_valid_thread_index_;
    } else {
        thread_idx = common::kMaxThreadCount - 1;
        if (!thread_index_overflow_warned_) {
            thread_index_overflow_warned_ = true;
            SHARDORA_WARN("thread index exceeded kMaxThreadCount[%u], sharing slot: tid=%u",
                (uint32_t)common::kMaxThreadCount, thread_id);
        }
    }

    thread_with_index_[thread_id] = thread_idx;
    return thread_idx;
}

}  // namespace common

}  // namespace shardora
