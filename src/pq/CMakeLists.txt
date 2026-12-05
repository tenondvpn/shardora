cmake_minimum_required(VERSION 3.22)

# Post-quantum slot table, signature backend interface and switch.
# The Falcon-512 backend is only compiled in when SHARDORA_PQ_FALCON_DIR points at the Falcon
# sources bundled with LaZer (third_party/Falcon-impl-20211101); otherwise the backend reports
# "unavailable" and the PQ switch must stay off.
set(pq_src
    slot_table.cc
    pq_crypto.cc
    pq_manager.cc
    falcon_pack_backend.cc)

set(SHARDORA_PQ_FALCON_DIR "" CACHE PATH "Directory with the Falcon C sources (codec.c, falcon.c, ...)")
if(SHARDORA_PQ_FALCON_DIR)
    foreach(f codec common falcon fft fpr keygen rng shake sign vrfy)
        list(APPEND pq_src "${SHARDORA_PQ_FALCON_DIR}/${f}.c")
    endforeach()
endif()

add_library(pq STATIC ${pq_src})
target_link_libraries(pq PRIVATE protos security)
if(SHARDORA_PQ_FALCON_DIR)
    target_compile_definitions(pq PRIVATE SHARDORA_PQ_FALCON FALCON_FPNATIVE)
    target_include_directories(pq PRIVATE "${SHARDORA_PQ_FALCON_DIR}")
endif()
if (XENABLE_CODE_COVERAGE)
    target_link_libraries(pq PRIVATE gcov)
endif()
