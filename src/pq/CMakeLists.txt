cmake_minimum_required(VERSION 3.22)

# Post-quantum slot table and ML-DSA-44 signature backend (same scheme as node/client accounts).
set(pq_src
    slot_table.cc
    pq_crypto.cc
    pq_manager.cc
    mldsa_backend.cc)

add_library(pq STATIC ${pq_src})
target_link_libraries(pq PRIVATE protos security oqs)
if (XENABLE_CODE_COVERAGE)
    target_link_libraries(pq PRIVATE gcov)
endif()
