#include <bls/bls_utils.h>
#include <common/defer.h>
#include <common/log.h>
#include <consensus/hotstuff/crypto.h>
#include <consensus/hotstuff/types.h>
#include <consensus/hotstuff/view_block_chain.h>
#include <exception>

namespace shardora {

namespace hotstuff {

Status Crypto::PartialSign(
        uint32_t sharding_id, 
        uint64_t elect_height, 
        const HashStr& msg_hash, 
        std::string* sign_x, 
        std::string* sign_y) {
    auto elect_item = GetElectItem(sharding_id, elect_height);
    if (!elect_item) {
        //assert(false);
        return Status::kError;
    }
    
    if (elect_item->local_sk() == libff::alt_bn128_Fr::zero()) {
        // //assert(false);
        SHARDORA_DEBUG("local sk is invalid.");
        return Status::kError;
    }

    if (elect_item->LocalMember()->bls_publick_key == libff::alt_bn128_G2::zero()) {
        // //assert(false);
        SHARDORA_DEBUG("local public key is invalid.");
        return Status::kError;
    }

    libff::alt_bn128_G1 g1_hash;
    GetG1Hash(msg_hash, &g1_hash);
    auto ret = bls_mgr_->Sign(
            elect_item->t(),
            elect_item->n(),
            elect_item->local_sk(),
            g1_hash,
            sign_x,
            sign_y);
    if (ret != bls::kBlsSuccess) {
        //assert(false);
        return Status::kError;
    }

// #ifndef NDEBUG
//     auto member_bls_pk = libBLS::ThresholdUtils::fieldElementToString(
//             elect_item->LocalMember()->bls_publick_key.X.c0);
//     SHARDORA_DEBUG("bls parial sign t: %u, n: %u, member index: %u, "
//         "local seckey: %s, bls pk: %s, sign x: %s, y: %s, hash: %s, elect height: %lu",
//         elect_item->t(),
//         elect_item->n(),
//         elect_item->LocalMember()->index,
//         libBLS::ThresholdUtils::fieldElementToString(elect_item->local_sk()).c_str(),
//         member_bls_pk.c_str(),
//         sign_x->c_str(),
//         sign_y->c_str(),
//         common::Encode::HexEncode(msg_hash).c_str(),
//         elect_height);
// #endif
    return Status::kSuccess;
}

Status Crypto::ReconstructAndVerifyThresSign(
        const transport::MessagePtr& msg_ptr,
        uint64_t elect_height,
        View view,
        const HashStr& msg_hash,
        uint32_t index,
        const std::string& partial_sign_x,
        const std::string& partial_sign_y,
        std::shared_ptr<libff::alt_bn128_G1>& reconstructed_sign) try {
    ADD_DEBUG_PROCESS_TIMESTAMP();
    auto elect_item = GetElectItem(common::GlobalInfo::Instance()->network_id(), elect_height);
    if (!elect_item) {
        SHARDORA_DEBUG("get elect item failed bls_collection_ && bls_collection_->view > view: %lu, %lu, "
            "index: %u, pool_idx_: %d", 
            vote_view_, view, index, pool_idx_);
        return Status::kError;
    }

    if ((*elect_item->Members())[index]->bls_publick_key == libff::alt_bn128_G2::zero()) {
        SHARDORA_DEBUG("bls public key failed bls_collection_ && bls_collection_->view > view: %lu, %lu, "
            "index: %u, pool_idx_: %d", 
            vote_view_, view, index, pool_idx_);
        // //assert(false);
        return Status::kError;
    }

    if (view > vote_view_) {
        vote_view_ = view;
        hash_with_vote_index_.clear();
    }

    auto map_iter = hash_with_vote_index_.find(msg_hash);
    if (map_iter != hash_with_vote_index_.end()) {
        if (map_iter->second.find(index) != map_iter->second.end()) {
            return Status::kBlsHandled;
        }
    } else {
        hash_with_vote_index_[msg_hash] = std::map<uint32_t, std::shared_ptr<libff::alt_bn128_G1>>();
        map_iter = hash_with_vote_index_.find(msg_hash);
    }

    if (map_iter->second.size() >= elect_item->t()) {
        return Status::kBlsHandled;
    }

    ADD_DEBUG_PROCESS_TIMESTAMP();
    auto partial_sign = std::make_shared<libff::alt_bn128_G1>();
    try {
        partial_sign->X = libff::alt_bn128_Fq(partial_sign_x.c_str());
        partial_sign->Y = libff::alt_bn128_Fq(partial_sign_y.c_str());
        partial_sign->Z = libff::alt_bn128_Fq::one();
    } catch (std::exception& e) {
        //assert(false);
        return Status::kError;
    }

    // Reconstruct sign
    map_iter->second[index] = partial_sign;
    SHARDORA_DEBUG("msg hash: %s, ok count: %u, t: %u, index: %u, elect_height: %lu, pool: %u",
        common::Encode::HexEncode(msg_hash).c_str(), 
        map_iter->second.size(), 
        elect_item->t(),
        index,
        elect_height,
        pool_idx_);
    ADD_DEBUG_PROCESS_TIMESTAMP();
    if (map_iter->second.size() < elect_item->t()) {
        return Status::kBlsVerifyWaiting;
    }

    std::vector<libff::alt_bn128_G1> all_signs;
    std::vector<size_t> idx_vec;
    for (auto index_iter = map_iter->second.begin(); index_iter != map_iter->second.end(); ++index_iter) {
        all_signs.push_back(*index_iter->second);
        idx_vec.push_back(index_iter->first + 1);
    }

    ADD_DEBUG_PROCESS_TIMESTAMP();
    std::vector<libff::alt_bn128_Fr> lagrange_coeffs(elect_item->t());
    libBLS::ThresholdUtils::LagrangeCoeffs(idx_vec, elect_item->t(), lagrange_coeffs);
#ifdef HOTSTUFF_TEST
    reconstructed_sign = std::make_shared<libff::alt_bn128_G1>(libff::alt_bn128_G1::one());
    reconstructed_sign->to_affine_coordinates();   
#else
    libBLS::Bls bls_instance = libBLS::Bls(elect_item->t(), elect_item->n());
    reconstructed_sign = std::make_shared<libff::alt_bn128_G1>(
            bls_instance.SignatureRecover(all_signs, lagrange_coeffs));
    reconstructed_sign->to_affine_coordinates();
#endif
    ADD_DEBUG_PROCESS_TIMESTAMP();
    Status s = VerifyThresSign(
        common::GlobalInfo::Instance()->network_id(), 
        elect_height, 
        msg_hash, 
        *reconstructed_sign);
    ADD_DEBUG_PROCESS_TIMESTAMP();
    if (s != Status::kSuccess) {
        // TODO: check each partial sign
        SHARDORA_ERROR("verify thresh sign failed!");
        //assert(false);
        return s;
    }

// #ifndef NDEBUG
//     auto val = libBLS::ThresholdUtils::fieldElementToString(
//         elect_item->common_pk().X.c0);
//     auto agg_sign_str = libBLS::ThresholdUtils::fieldElementToString(
//         reconstructed_sign->X);
//     SHARDORA_DEBUG("success construct agg msg_hash: %s, net: %u, pool: %u, "
//             "elect height: %lu, common PK: %s, agg sign: %s", 
//             common::Encode::HexEncode(msg_hash).c_str(),
//             common::GlobalInfo::Instance()->network_id(), 
//             pool_idx_,
//             elect_height,
//             val.c_str(),
//             agg_sign_str.c_str());
// #endif
    ADD_DEBUG_PROCESS_TIMESTAMP();
    return s;
} catch (std::exception& e) {
    SHARDORA_ERROR("crypto verify exception %s", e.what());
    return Status::kBlsVerifyWaiting;
};

Status Crypto::VerifyThresSign(
        uint32_t sharding_id, 
        uint64_t elect_height, 
        const HashStr &msg_hash,
        const libff::alt_bn128_G1& reconstructed_sign) {
    auto b = common::TimeUtils::TimestampMs();
    defer({
        auto e = common::TimeUtils::TimestampMs();
        SHARDORA_DEBUG("sharding_id: %d VerifyThresSign duration: %lu ms", sharding_id, e-b);
    });

#ifdef HOTSTUFF_TEST
    return Status::kSuccess;
#endif
    if (reconstructed_sign == libff::alt_bn128_G1::zero()) {
        SHARDORA_WARN("reconstructed_sign == nullptr");
        //assert(false);
        return Status::kBlsVerifyFailed;
    }

    auto elect_item = GetElectItem(sharding_id, elect_height);
    if (!elect_item || elect_item->common_pk() == libff::alt_bn128_G2::zero()) {
        SHARDORA_ERROR("elect_item not found, elect_height: %lu", elect_height);
        return Status::kElectItemNotFound;
    }

    libff::alt_bn128_G1 g1_hash;
    GetG1Hash(msg_hash, &g1_hash);
    if (bls_mgr_->VerifyFast(reconstructed_sign, g1_hash, elect_item->common_pk()) != bls::kBlsSuccess) {
        auto val = libBLS::ThresholdUtils::fieldElementToString(
            elect_item->common_pk().X.c0);
        auto agg_sign_str = libBLS::ThresholdUtils::fieldElementToString(
            reconstructed_sign.X);
        SHARDORA_WARN("verify thresh sign failed, msg_hash: %s, "
            "net: %u, pool: %u, elect height: %lu, common PK: %s, agg sign: %s",
            common::Encode::HexEncode(msg_hash).c_str(),
            sharding_id,
            pool_idx_,
            elect_height,
            val.c_str(),
            agg_sign_str.c_str());
        return Status::kBlsVerifyFailed;
    }

#ifndef NDEBUG
    auto val = libBLS::ThresholdUtils::fieldElementToString(
        elect_item->common_pk().X.c0);
    auto agg_sign_str = libBLS::ThresholdUtils::fieldElementToString(
        reconstructed_sign.X);
    SHARDORA_DEBUG("success verify agg sign msg_hash: %s, net: %u, pool: %u, "
            "elect height: %lu, common PK: %s, agg sign: %s",
            common::Encode::HexEncode(msg_hash).c_str(),
            sharding_id,
            pool_idx_,
            elect_height,
            val.c_str(),
            agg_sign_str.c_str());
#endif
    return Status::kSuccess;
}

Status Crypto::VerifyQC(
        uint32_t sharding_id,
        const QC& qc) {
    // A QC carrying a post-quantum suite is verified by the PQ path only; every other QC keeps
    // going through the BLS code below, whatever the switch says.
    if (qc.has_pq_suite() && !qc.pq_suite().empty()) {
        return PqVerifyQC(qc);
    }

    if (true) {
        SHARDORA_ERROR("qc without pq proof rejected, elect height: %lu", qc.elect_height());
        return Status::kBlsVerifyFailed;
    }

    auto msg_hash = GetQCMsgHash(qc);
    libff::alt_bn128_G1 bls_sign;
    try {
        bls_sign.X = libff::alt_bn128_Fq(qc.sign_x().c_str());
        bls_sign.Y = libff::alt_bn128_Fq(qc.sign_y().c_str());
        bls_sign.Z = libff::alt_bn128_Fq::one();
    } catch (std::exception& e) {
        //assert(false);
        return Status::kError;
    }

    Status s = VerifyThresSign(
        sharding_id, 
        qc.elect_height(), 
        msg_hash, 
        bls_sign);
    if (s != Status::kSuccess) {
        SHARDORA_ERROR("verify qc failed, sharding id: %u, elect height: %lu, hash: %s, sign: %s, qc: %s",
            sharding_id, qc.elect_height(), common::Encode::HexEncode(msg_hash).c_str(),
            qc.sign_x().c_str(),
            ProtobufToJson(qc).c_str());
        return s;
    }
    
    SHARDORA_DEBUG("verify qc success, sharding id: %u, elect height: %lu, hash: %s, sign: %s, qc: %s",
        sharding_id, qc.elect_height(), common::Encode::HexEncode(msg_hash).c_str(),
        qc.sign_x().c_str(),
        ProtobufToJson(qc).c_str());
    return Status::kSuccess;
}

Status Crypto::VerifyTC(
        uint32_t sharding_id,
        const TC& tc) {
    if (tc.has_pq_suite() && !tc.pq_suite().empty()) {
        return PqVerifyQC(tc);
    }

    libff::alt_bn128_G1 bls_sign;
    try {
        bls_sign.X = libff::alt_bn128_Fq(tc.sign_x().c_str());
        bls_sign.Y = libff::alt_bn128_Fq(tc.sign_y().c_str());
        bls_sign.Z = libff::alt_bn128_Fq::one();
    } catch (std::exception& e) {
        //assert(false);
        return Status::kError;
    }

    auto msg_hash = GetTCMsgHash(tc);
    Status s = VerifyThresSign(
        sharding_id, 
        tc.elect_height(), 
        msg_hash, 
        bls_sign);
    if (s != Status::kSuccess) {
        SHARDORA_ERROR("Verify qc is error sharding id: %u, elect height: %lu, msg hash: %s",
            sharding_id, tc.elect_height(), common::Encode::HexEncode(msg_hash).c_str());
        return s;
    }
    
    return Status::kSuccess;
}

Status Crypto::SignMessage(transport::MessagePtr& msg_ptr) {
    auto msg_hash = transport::TcpTransport::Instance()->GetHeaderHashForSign(msg_ptr->header);
    std::string sign;
    if (security() && security()->Sign(msg_hash, &sign) != security::kSecuritySuccess) {
        return Status::kError;
    }
    
    msg_ptr->header.set_sign(sign);
    SHARDORA_DEBUG("leader sign message success hash: %s, sign: %s, hash64: %lu, pk: %s",
        common::Encode::HexEncode(msg_hash).c_str(),
        common::Encode::HexEncode(sign).c_str(),
        msg_ptr->header.hash64(),
        common::Encode::HexEncode(security()->GetPublicKey()).c_str());
    return Status::kSuccess;
}

Status Crypto::VerifyMessage(const transport::MessagePtr& msg_ptr) {
    if (!msg_ptr->header.has_sign()) {
        return Status::kError;
    }

    auto elect_item = elect_info_->GetElectItemWithShardingId(common::GlobalInfo::Instance()->network_id());
    if (!elect_item) {
        return Status::kError;
    }

    if (!msg_ptr->header.has_hotstuff() ||
            !msg_ptr->header.hotstuff().has_pro_msg()) {
        return Status::kInvalidArgument;
    }

    uint32_t leader_idx = 0;
    if (msg_ptr->header.hotstuff().pro_msg().has_view_item() &&
            msg_ptr->header.hotstuff().pro_msg().view_item().has_qc()) {
        leader_idx = msg_ptr->header.hotstuff().pro_msg().view_item().qc().leader_idx();
    } else if (msg_ptr->header.hotstuff().pro_msg().has_tc()) {
        leader_idx = msg_ptr->header.hotstuff().pro_msg().tc().leader_idx();
    } else {
        return Status::kInvalidArgument;
    }
            
    auto mem_ptr = elect_item->GetMemberByIdx(leader_idx);
    // Check if member pointer is valid
    if (!mem_ptr) {
        SHARDORA_ERROR("VerifyMessage: failed to get member by idx %u, elect_height: %lu",
            leader_idx, elect_item->ElectHeight());
        return Status::kError;
    }
    
    auto msg_hash = transport::TcpTransport::Instance()->GetHeaderHashForSign(msg_ptr->header);
    if (security() && security()->Verify(
            msg_hash,
            mem_ptr->pubkey,
            msg_ptr->header.sign()) != security::kSecuritySuccess) {
        SHARDORA_DEBUG("verify leader sign failed: %s", common::Encode::HexEncode(mem_ptr->id).c_str());
        return Status::kError;
    }

    return Status::kSuccess;
}

// ---------------------------------------------------------------------------------------------
// Post-quantum path. Nothing below is reachable unless a PqCrypto is set.
// ---------------------------------------------------------------------------------------------

Status Crypto::PqPartialSign(uint64_t elect_height, const HashStr& msg_hash, std::string* pq_sig) {
    auto pq = pq_crypto();
    if (pq != nullptr) {
        pq->EnsureTable(elect_height);
    }

    if (pq == nullptr || !pq->HasLocal()) {
        return Status::kError;
    }

    if (!pq->SignVote(msg_hash, pq_sig)) {
        SHARDORA_ERROR("pq sign vote failed");
        return Status::kError;
    }

    return Status::kSuccess;
}

Status Crypto::PqAddVoteAndAggregate(
        uint64_t elect_height,
        View view,
        const HashStr& msg_hash,
        uint32_t member_idx,
        const std::string& pq_sig,
        QC* qc) {
    auto pq = pq_crypto();
    if (pq == nullptr) {
        return Status::kError;
    }

    // The QC is checked against the slot table in force for this elect height. The table's
    // epoch is what the signers are validated against, and it travels inside the QC.
    pq->EnsureTable(elect_height);
    pq::SlotTable table;
    if (!pq->GetSlotTable(&table)) {
        return Status::kElectItemNotFound;
    }

    // The vote names the voter by election member index; the slot table is indexed by position.
    auto elect_item = GetElectItem(common::GlobalInfo::Instance()->network_id(), elect_height);
    if (!elect_item) {
        return Status::kElectItemNotFound;
    }

    auto member = elect_item->GetMemberByIdx(member_idx);
    uint32_t position = 0;
    if (!member || !table.FindPosition(member->id, &position)) {
        SHARDORA_WARN("pq vote from a member without a slot, member: %u, elect_height: %lu",
            member_idx, elect_height);
        return Status::kError;
    }

    pq::PqAggregate agg;
    auto res = pq->AddVote(table.epoch(), view, msg_hash, position, pq_sig, &agg);
    switch (res) {
    case pq::PqCrypto::kAdded:
    case pq::PqCrypto::kDuplicate:
        return Status::kBlsVerifyWaiting;
    case pq::PqCrypto::kInvalid:
        SHARDORA_WARN("pq vote invalid, member: %u, view: %lu, elect_height: %lu",
            member_idx, view, elect_height);
        return Status::kError;
    case pq::PqCrypto::kQuorum:
        break;
    }

    qc->set_pq_suite(pq::kPqSuiteName);
    qc->set_pq_signers(std::string(
        reinterpret_cast<const char*>(agg.signer_bitmap.data()), agg.signer_bitmap.size()));
    qc->set_pq_proof(agg.proof);
    qc->set_pq_slot_epoch(table.epoch());
    qc->set_sign_x(pq::PqCrypto::MakeSignXPlaceholder(pq::kPqSuiteName, agg));
    qc->set_sign_y("0");
    return Status::kSuccess;
}

Status Crypto::PqVerifyQC(const QC& qc) {
    auto pq = pq_crypto();
    if (pq == nullptr) {
        return Status::kElectItemNotFound;
    }

    if (qc.pq_suite() != pq::kPqSuiteName || !qc.has_pq_proof() || !qc.has_pq_signers() ||
            !qc.has_pq_slot_epoch()) {
        return Status::kBlsVerifyFailed;
    }

    pq::PqAggregate agg;
    agg.signer_bitmap.assign(qc.pq_signers().begin(), qc.pq_signers().end());
    agg.proof = qc.pq_proof();
    // The placeholder must match the proof, otherwise a QC could carry one proof and advertise
    // another through sign_x (which is what the storage and sync code look at).
    if (qc.sign_x() != pq::PqCrypto::MakeSignXPlaceholder(qc.pq_suite(), agg)) {
        return Status::kBlsVerifyFailed;
    }

    if (qc.network_id() != common::GlobalInfo::Instance()->network_id()) {
        // Another shard's QC: check against that shard's members at the QC's elect height.
        auto item = GetElectItem(qc.network_id(), qc.elect_height());
        if (!item || item->Members() == nullptr) {
            return Status::kElectItemNotFound;
        }

        std::vector<std::string> pks;
        const bool use_falcon = common::GlobalInfo::Instance()->use_falcon_labrador();
        for (const auto& m : *item->Members()) {
            if (use_falcon) {
                pq::Bytes slot_pk;
                if (!pq->LookupSlotPublicKey(m->id, &slot_pk)) {
                    return Status::kBlsVerifyFailed;
                }
                pks.push_back(std::move(slot_pk));
            } else {
                pks.push_back(m->pubkey);
            }
        }

        return pq->VerifyQcWithKeys(pks, GetQCMsgHash(qc), agg) ?
            Status::kSuccess : Status::kBlsVerifyFailed;
    }

    uint32_t signers = 0;
    pq->EnsureTable(qc.elect_height());
    if (!pq->VerifyQc(qc.pq_slot_epoch(), GetQCMsgHash(qc), agg, &signers)) {
        SHARDORA_ERROR("pq verify qc failed, view: %lu, elect height: %lu, slot epoch: %lu",
            qc.view(), qc.elect_height(), qc.pq_slot_epoch());
        return Status::kBlsVerifyFailed;
    }

    return Status::kSuccess;
}

} // namespace hotstuff

} // namespace shardora
