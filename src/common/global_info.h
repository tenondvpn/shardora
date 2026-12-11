#pragma once

#include <atomic>
#include <cassert>
#include <mutex>
#include <thread>
#include <string>
#include <unordered_map>
#include <vector>

#include "common/config.h"
#include "common/encode.h"
#include "common/hash.h"
#include "common/spin_mutex.h"
#include "common/time_utils.h"
#include "common/tick.h"
#include "common/utils.h"

namespace shardora {

namespace transport {
    struct TransportMessage;
}

namespace common {

class GlobalInfo {
public:
    static GlobalInfo* Instance();
    int Init(const common::Config& config);

    std::string config_local_ip() {
        return config_local_ip_;
    }

    uint16_t config_local_port() {
        return config_local_port_;
    }

    std::string config_public_ip() const {
        return config_public_ip_;
    }

    void set_config_local_ip(const std::string& ip) {
        config_local_ip_ = ip;
    }

    void set_config_local_port(uint16_t port) {
        config_local_port_ = port;
    }

    uint16_t http_port() {
        return http_port_;
    }

    bool config_first_node() {
        return config_first_node_;
    }

    const std::string& GetVersionInfo() {
        return version_info_;
    }

    void set_network_id(uint32_t netid) {
        network_id_ = netid;
    }

    uint32_t network_id() const {
        return network_id_;
    }

    void set_genesis_start() {
        genesis_start_ = true;
    }

    bool genesis_start() {
        return genesis_start_;
    }

    std::vector<uint32_t>& networks() {
        return networks_;
    }

    void set_config_public_ip(const std::string& ip) {
        config_public_ip_ = ip;
    }

    void set_config_public_port(uint16_t public_port) {
        config_public_port_ = public_port;
    }

    uint16_t config_public_port() {
        return config_public_port_;
    }

    uint32_t version() {
        return 1;
    }

    std::string node_tag() {
        return node_tag_;
    }

    uint64_t now_gas_price() {
        return now_gas_price_;
    }

    uint64_t gas_price() {
        return gas_price_;
    }

    bool missing_node() const {
        return missing_node_;
    }

    int32_t tcp_server_thread_count() const {
        return tcp_server_thread_count_;
    }

    std::string ip_db_path() {
        return ip_db_path_;
    }

    const std::string& root_path() const {
        return root_path_;
    }

    std::string RootPathFile(const std::string& file_name) const;

    const std::string& server_cert_path() const {
        return server_cert_path_;
    }

    const std::string& server_key_path() const {
        return server_key_path_;
    }

    uint8_t message_handler_thread_count() const {
        return message_handler_thread_count_;
    }

    uint32_t tick_thread_pool_count() {
        return kTickThreadPoolCount;
    }

    bool for_ck_server() const {
        return for_ck_server_;
    }

    bool for_explorer() const {
        return for_explorer_;
    }

    // Test switch: when > 0 every election replaces exactly this many old members with new
    // candidates (membership size unchanged). 0 keeps the normal weed-out / join rates.
    uint32_t test_replace_count() const {
        return test_replace_count_;
    }

    bool test_force_rotate() const {
        return test_force_rotate_;
    }

    bool pqc_only_tx() const {
        return pqc_only_tx_;
    }

    const std::string& pq_backend() const {
        return pq_backend_;
    }

    bool use_falcon_labrador() const {
        return pq_backend_ == "falcon_labrador" ||
               pq_backend_ == "falcon-512" ||
               pq_backend_ == "falcon-512-labrador";
    }

    uint32_t each_shard_max_members() {
        return each_shard_max_members_;
    }

    uint32_t sharding_min_nodes_count() {
        return sharding_min_nodes_count_;
    }

    int32_t join_root() const {
        return join_root_;
    }

    std::string ck_host() const {
        return ck_host_;
    }

    uint16_t ck_port() const {
        return ck_port_;
    }

    std::string ck_user() const {
        return ck_user_;
    }

    std::string ck_pass() const {
        return ck_pass_;
    }

    void set_main_inited_success() {
        main_inited_success_ = true;
    }

    bool main_inited_success() const {
        return main_inited_success_;
    }

    // After running for a period of time, ensure that all threads have been created successfully and cancel the lock.
    uint8_t get_thread_index();

    void set_global_stoped() {
        SHARDORA_ERROR("global stop");
        global_stoped_ = true;
    }

    bool global_stoped() const {
        return global_stoped_;
    }

    uint32_t each_tx_pool_max_txs() const {
        return each_tx_pool_max_txs_;
    }

    void AddSharedObj(int32_t index) {
#ifndef NDEBUG
        shared_obj_count_[index].fetch_add(1);
#endif
    }

    void DecSharedObj(int32_t index) {
#ifndef NDEBUG
        shared_obj_count_[index].fetch_sub(1);
#endif
    }

    int32_t GetSharedObj(int32_t index) const {
#ifndef NDEBUG
        return shared_obj_count_[index].load();
#else
        return -1;
#endif
    }

    uint32_t tx_user_qps_limit_window_sconds() const {
        return tx_user_qps_limit_window_sconds_;
    }

    uint32_t tx_user_qps_limit_window() const {
        return tx_user_qps_limit_window_;
    }

    int32_t test_pool_index() const {
        return test_pool_index_;
    }

    uint32_t test_tx_tps() const {
        return test_tx_tps_;
    }

    uint64_t global_latency() const {
        return global_latency_;
    }

    void set_global_latency(uint64_t latency) {
        global_latency_ = latency;
    }

    uint8_t hotstuff_thread_count() const {
        return hotstuff_thread_count_;
    }

    uint64_t leader_change_init_tm() const {
        return leader_change_init_tm_;
    }

    uint32_t now_valid_end_shard() const {
        return now_valid_end_shard_; 
    }

    void set_now_valid_end_shard(uint32_t shard_id) {
        if (now_valid_end_shard_ < shard_id) {
            now_valid_end_shard_ = shard_id;
        }
    }

private:
    GlobalInfo();
    ~GlobalInfo();
    void Timer();

    static const uint32_t kDefaultTestNetworkShardId = 4u;
    static const uint32_t kTickThreadPoolCount = 1U;

    std::string config_local_ip_;
    uint32_t config_local_port_{ 0 };
    bool config_first_node_{ false };
    std::string version_info_;
    std::atomic<uint64_t> gid_idx_{ 0 };
    uint32_t http_port_{ 0 };
    bool genesis_start_{ false };
    std::vector<uint32_t> networks_;
    std::string config_public_ip_;
    uint32_t config_public_port_{ 0 };
    std::string node_tag_;
    std::atomic<uint32_t> network_id_{ common::kInvalidUint32 };
    std::atomic<uint64_t> now_gas_price_{ 100llu };
    std::atomic<uint64_t> gas_price_{ 1 };
    bool missing_node_{ false };
    int32_t tcp_server_thread_count_ = 4;
    std::string ip_db_path_;
    std::string root_path_ = ".";
    std::string server_cert_path_;
    std::string server_key_path_;
    std::unordered_map<uint64_t, uint16_t> thread_with_index_;
    uint8_t message_handler_thread_count_ = 8;
    bool for_ck_server_ = false;
    bool for_explorer_  = true;
    std::string ck_host_ = "127.0.0.1";
    uint16_t ck_port_ = 9000;
    std::string ck_user_ = "default";
    std::string ck_pass_ = "";
    uint32_t each_shard_max_members_ = 1024u;
    uint32_t test_replace_count_ = 0u;
    bool test_force_rotate_ = false;
    bool pqc_only_tx_ = false;
    std::string pq_backend_ = "mldsa";
    uint32_t sharding_min_nodes_count_ = 2u;
    int32_t join_root_ = common::kJoinRoot;
    uint8_t now_valid_thread_index_ = 0;
    std::mutex now_valid_thread_index_mutex_;
    uint64_t begin_run_timestamp_ms_ = 0;
    std::atomic<bool> should_check_thread_all_valid_ = true;
    std::unordered_map<int, uint8_t> valid_thread_index_;
    // Assigns (and records) the index for a thread not seen before.  Caller
    // must hold now_valid_thread_index_mutex_.
    uint8_t NextThreadIndexLocked(uint32_t thread_id);
    bool thread_index_overflow_warned_ = false;
    std::atomic<bool> global_stoped_ = false;
    std::atomic<bool> main_inited_success_ = false;
    uint32_t each_tx_pool_max_txs_ = common::kMaxTxCount * 4u;
    uint32_t tx_user_qps_limit_window_sconds_ = 1u;
    uint32_t tx_user_qps_limit_window_ = 10240u * 10u;

    std::atomic<int32_t> shared_obj_count_[64] = {0};
    int32_t shared_obj_max_count_[64] = {0};
    std::shared_ptr<common::Tick> tick_ptr_;
    int32_t test_pool_index_ = -1;
    uint32_t test_tx_tps_ = 1000;
    std::atomic<uint64_t> global_latency_ = 0;
    uint8_t hotstuff_thread_count_ = 16;
    uint64_t leader_change_init_tm_ = 0;
    std::atomic<uint32_t> now_valid_end_shard_ = 0;

    DISALLOW_COPY_AND_ASSIGN(GlobalInfo);
};

}  // namespace common

}  // namespace shardora
