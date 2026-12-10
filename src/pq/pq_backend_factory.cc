#include "pq/pq_backend.h"

#include "pq/mldsa_backend.h"
#ifdef SHARDORA_ENABLE_LABRADOR
#include "pq/falcon_labrador_backend.h"
#endif

namespace shardora {

namespace pq {

std::shared_ptr<PqBackend> CreatePqBackend(const std::string& name) {
    if (name.empty() || name == "mldsa" || name == "ml-dsa-44" || name == "ml-dsa-44-pack") {
        return MlDsaBackend::Create();
    }
    if (name == "falcon_labrador" || name == "falcon-512" || name == "falcon-512-labrador") {
#ifdef SHARDORA_ENABLE_LABRADOR
        return FalconLabradorBackend::Create();
#else
        return nullptr;
#endif
    }
    return nullptr;
}

}  // namespace pq

}  // namespace shardora
