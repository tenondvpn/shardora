#ifndef SHARDORA_PQ_FALCON_LABRADOR_C_H
#define SHARDORA_PQ_FALCON_LABRADOR_C_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define FL_PK_LEN     897     /* Falcon-512 encoded public key */
#define FL_SK_LEN     1281    /* Falcon-512 encoded secret key */
#define FL_SIG_LEN    2048    /* (s1, s2) as 1024 little-endian int16 */
#define FL_SEED_LEN   16      /* signing target seed (first 16 bytes of msg_hash) */
#define FL_COMMIT_LEN        1536    /* commitment to the (padded) active public key list */
#define FL_MAX_SLOTS         1024    /* hard upper bound on padded slots */
#define FL_DEFAULT_MAX_SLOTS 64      /* default comkey sizing cap to keep per-node RSS low */
#define FL_PROOF_MAX         262144  /* upper bound for serialized proof buffer */

/* One-time deterministic comkey initialization up to `max_slots` (multiple of 16).
   Must be called once with a fixed protocol constant (e.g. FL_MAX_SLOTS) so all nodes
   derive the exact same comkey regardless of which slot counts they process first.
   NOT thread-safe: caller must serialize access with a mutex. */
int fl_ensure_comkey(size_t max_slots);

/* Create/destroy cached ort_pack_params for a given `slots` (multiple of 16, <= FL_MAX_SLOTS).
   NOT thread-safe. */
int fl_params_create(void** pp_out, size_t slots);
void fl_params_destroy(void* pp);

/* Falcon-512 keygen and preimage signing/checking. */
int fl_keygen(uint8_t sk[FL_SK_LEN], uint8_t pk[FL_PK_LEN]);
int fl_sign(uint8_t sig[FL_SIG_LEN], const uint8_t sk[FL_SK_LEN], const uint8_t seed[FL_SEED_LEN]);
/* Returns 1 if valid, 0 if invalid. */
int fl_verify_one(const uint8_t pk[FL_PK_LEN], const uint8_t sig[FL_SIG_LEN], const uint8_t seed[FL_SEED_LEN]);

/* Compute commitment to `nreal` active public keys padded to `slots` with the fixed dummy key.
   Returns 0 on success. NOT thread-safe. */
int fl_commit_pks(void* pp, size_t slots, uint8_t commit[FL_COMMIT_LEN],
                  const uint8_t* pks, size_t nreal);

/* Prove that `nreal` active signers (padded to `slots`) signed `seed`.
   Returns 0 on success, <0 on error. NOT thread-safe. */
int fl_prove(void* pp, size_t slots, uint8_t* proof, size_t* proof_len, size_t proof_cap,
             const uint8_t seed[FL_SEED_LEN], const uint8_t* pks, const uint8_t* sigs,
             size_t nreal);

/* Verify a proof against `seed` and `commit`.
   Returns 1 if valid, 0 if invalid, <0 if malformed. NOT thread-safe. */
int fl_verify(void* pp, size_t slots, const uint8_t seed[FL_SEED_LEN],
              const uint8_t commit[FL_COMMIT_LEN], const uint8_t* proof, size_t proof_len);

#ifdef __cplusplus
}
#endif

#endif  /* SHARDORA_PQ_FALCON_LABRADOR_C_H */
