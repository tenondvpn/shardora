cmake_minimum_required(VERSION 3.22)

# Post-quantum slot table and signature backends:
#   - ML-DSA-44 (liboqs, always available)
#   - Falcon-512 + LaBRADOR (optional, requires x86_64 AVX-512)
if (CMAKE_SYSTEM_PROCESSOR MATCHES "x86_64|AMD64")
    set(SHARDORA_LABRADOR_DEFAULT ON)
else()
    set(SHARDORA_LABRADOR_DEFAULT OFF)
endif()
option(SHARDORA_ENABLE_LABRADOR "Enable Falcon-512 + LaBRADOR aggregate signature backend" ${SHARDORA_LABRADOR_DEFAULT})

set(pq_src
    slot_table.cc
    pq_crypto.cc
    pq_manager.cc
    pq_backend_factory.cc
    mldsa_backend.cc)

if (SHARDORA_ENABLE_LABRADOR)
    set(LABRADOR_DIR "${CMAKE_CURRENT_SOURCE_DIR}/third_party/labrador")
    set(FALCON_DIR "${LABRADOR_DIR}/Falcon-impl-20211101")

    add_library(pq_falcon STATIC
        ${FALCON_DIR}/codec.c
        ${FALCON_DIR}/common.c
        ${FALCON_DIR}/falcon.c
        ${FALCON_DIR}/fft.c
        ${FALCON_DIR}/fpr.c
        ${FALCON_DIR}/keygen.c
        ${FALCON_DIR}/rng.c
        ${FALCON_DIR}/shake.c
        ${FALCON_DIR}/sign.c
        ${FALCON_DIR}/vrfy.c)
    target_include_directories(pq_falcon PUBLIC ${FALCON_DIR})
    target_compile_options(pq_falcon PRIVATE -O2 -w)

    add_library(pq_labrador STATIC
        falcon_labrador_c.c
        ${LABRADOR_DIR}/orthus.c
        ${LABRADOR_DIR}/orthus_pack.c
        ${LABRADOR_DIR}/pack.c
        ${LABRADOR_DIR}/labrador_core.c
        ${LABRADOR_DIR}/labradoodle.c
        ${LABRADOR_DIR}/labrador.c
        ${LABRADOR_DIR}/labrador_tail.c
        ${LABRADOR_DIR}/timing.c
        ${LABRADOR_DIR}/proofsystem.c
        ${LABRADOR_DIR}/constraints.c
        ${LABRADOR_DIR}/comkey.c
        ${LABRADOR_DIR}/falcon_poly.c
        ${LABRADOR_DIR}/jlproj.c
        ${LABRADOR_DIR}/gaussian.c
        ${LABRADOR_DIR}/data.c
        ${LABRADOR_DIR}/polx.c
        ${LABRADOR_DIR}/poly.c
        ${LABRADOR_DIR}/polz.c
        ${LABRADOR_DIR}/ntt.c
        ${LABRADOR_DIR}/aesctr.c
        ${LABRADOR_DIR}/fips202.c
        ${LABRADOR_DIR}/randombytes.c
        ${LABRADOR_DIR}/rejection.c
        ${LABRADOR_DIR}/lnp.c)
    target_include_directories(pq_labrador PRIVATE ${CMAKE_CURRENT_SOURCE_DIR} ${LABRADOR_DIR} ${FALCON_DIR})
    target_compile_options(pq_labrador PRIVATE -std=gnu2x -fwrapv -ffast-math -march=native -O2 -DNDEBUG -w)
    target_compile_definitions(pq_labrador PRIVATE randombytes=labrador_randombytes)
    target_link_libraries(pq_labrador PUBLIC pq_falcon m)

    list(APPEND pq_src falcon_labrador_backend.cc)
endif()

add_library(pq STATIC ${pq_src})
target_link_libraries(pq PRIVATE protos security oqs)
if (SHARDORA_ENABLE_LABRADOR)
    target_compile_definitions(pq PUBLIC SHARDORA_ENABLE_LABRADOR=1)
    target_link_libraries(pq PRIVATE pq_labrador)
endif()
if (XENABLE_CODE_COVERAGE)
    target_link_libraries(pq PRIVATE gcov)
endif()
