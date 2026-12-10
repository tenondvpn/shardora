#include "falcon_labrador_c.h"

#include <math.h>
#include <stdalign.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "agg_dummy_key.h"
#include "comkey.h"
#include "falcon_poly.h"
#include "malloc.h"
#include "orthus_pack.h"

#define FL_NVEC   4
#define FL_LENVEC 4
#define FL_MAX(a, b) ((a) > (b) ? (a) : (b))

typedef struct {
  polxvec t;
  polx one;
  polx p;
  poly t_y[2];
  poly one_y;
} fl_tctx;

static void fl_tctx_init(fl_tctx* c, const uint8_t seed[FL_SEED_LEN]) {
  alignas(16) uint8_t sd[16];
  memcpy(sd, seed, 16);
  polxvec_init(c->t, 2, 1);
  polyvec_setzero(&c->one_y, 1, 1);
  c->one_y->c[0] = 1;
  polx_frompoly(c->one, c->one_y, 1.0 / N);
  polx_scale(c->p, c->one, falcon_prime->p);
  polyvec_uniform(c->t_y, 2, falcon_prime, sd, 0);
  polxvec_frompolyvec(c->t, c->t_y, 1, 2, pow(falcon_prime->p, 2) / 12.0);
}

static void fl_statement_init(ort_statement st, size_t slots, polx one, polx p, polxvec t) {
  memset(st, 0, sizeof(ort_statement));
  ort_statement_init(st, slots, FL_NVEC, FL_LENVEC);

  /* s1_0 | s1_1 | s2_0 | s2_1 */
  st->normsq[0] = FALCON_BETA;
  st->normty[0] = L2EXACT;
  st->preprocess[0] = 0;

  /* 1 | 0 | h_0 | x*h_1 */
  st->normsq[1] = (uint64_t)(1.2 * pow(falcon_prime->p / 2, 2) * 512 / 3);
  st->normty[1] = NONORM;
  st->preprocess[1] = 1;

  /* 0 | 1 | h_1 | h_0 */
  st->normsq[2] = (uint64_t)(1.2 * pow(falcon_prime->p / 2, 2) * 512 / 3);
  st->normty[2] = NONORM;
  st->preprocess[2] = 0;

  /* m_0 | m_1 | 0 | 0 */
  st->normsq[3] = 960535963;
  st->normty[3] = L2APPROX;
  st->preprocess[3] = 0;

  ort_cnstset_init(st->cs, 6);

  /* s1_0 + h_0*s2_0 + x*h_1*s2_1 + p*m_0 = t_0 */
  sparsecnst_init(st->cs->sparse[0], 1);
  quadfunc_init(st->cs->sparse[0]->quad, 1, 1);
  st->cs->sparse[0]->quad->rows[0] = 0;
  st->cs->sparse[0]->quad->cols[0] = 1;
  polx_copy(st->cs->sparse[0]->quad->coeffs[0], one);

  linfunc_init(st->cs->sparse[0]->lin, 1, 1, 1);
  st->cs->sparse[0]->lin->off[0] = FL_LENVEC * 3;
  polxvec_init_frompolx(st->cs->sparse[0]->lin->phi[0], p);

  polxvec_init_subvec(t, t, 0, 1, 1);
  polxvec_copy(st->cs->sparse[0]->b, t);

  /* s1_1 + h_1*s2_0 + h_0*s2_1 + p*m_1 = t_1 */
  sparsecnst_init(st->cs->sparse[1], 1);
  quadfunc_init(st->cs->sparse[1]->quad, 1, 1);
  st->cs->sparse[1]->quad->rows[0] = 0;
  st->cs->sparse[1]->quad->cols[0] = 2;
  polx_copy(st->cs->sparse[1]->quad->coeffs[0], one);

  linfunc_init(st->cs->sparse[1]->lin, 1, 1, 1);
  st->cs->sparse[1]->lin->off[0] = FL_LENVEC * 3 + 1;
  polxvec_init_frompolx(st->cs->sparse[1]->lin->phi[0], p);

  polxvec_init_subvec(t, t, 1, 1, 1);
  polxvec_copy(st->cs->sparse[1]->b, t);
  polxvec_init_subvec(t, t, 0, 1, 0);

  /* 3rd vector, first poly is 0 */
  sparsecnst_init(st->cs->sparse[2], 1);
  linfunc_init(st->cs->sparse[2]->lin, 1, 1, 1);
  st->cs->sparse[2]->lin->off[0] = FL_LENVEC * 2;
  polxvec_init_frompolx(st->cs->sparse[2]->lin->phi[0], one);

  /* 3rd vector, second poly is 1 */
  sparsecnst_init(st->cs->sparse[3], 1);
  linfunc_init(st->cs->sparse[3]->lin, 1, 1, 1);
  st->cs->sparse[3]->lin->off[0] = FL_LENVEC * 2 + 1;
  polxvec_init_frompolx(st->cs->sparse[3]->lin->phi[0], one);
  polxvec_monomial(st->cs->sparse[3]->b, 0, 0, 1);

  /* consistency of h_1 between 2nd and 3rd vectors */
  sparsecnst_init(st->cs->sparse[4], 1);
  linfunc_init(st->cs->sparse[4]->lin, 1, 2, 2);
  st->cs->sparse[4]->lin->off[0] = FL_LENVEC + 3;
  polxvec_init_frompolx(st->cs->sparse[4]->lin->phi[0], one);
  st->cs->sparse[4]->lin->off[1] = FL_LENVEC * 2 + 2;
  polxvec_init(st->cs->sparse[4]->lin->phi[1], 1, 1);
  polxvec_monomial(st->cs->sparse[4]->lin->phi[1], 0, 1, -1);

  /* consistency of h_0 between 2nd and 3rd vectors */
  sparsecnst_init(st->cs->sparse[5], 1);
  linfunc_init(st->cs->sparse[5]->lin, 1, 2, 2);
  st->cs->sparse[5]->lin->off[0] = FL_LENVEC + 2;
  polxvec_init_frompolx(st->cs->sparse[5]->lin->phi[0], one);
  st->cs->sparse[5]->lin->off[1] = FL_LENVEC * 2 + 3;
  polxvec_init(st->cs->sparse[5]->lin->phi[1], 1, 1);
  polxvec_monomial(st->cs->sparse[5]->lin->phi[1], 0, 0, -1);
}

/* ---------- Endian-neutral wire helpers & range checks ---------- */

static void fl_enc_le(uint8_t* d, const void* src, size_t nbytes, int w) {
  const uint8_t* p = (const uint8_t*)src;
  size_t i;
  int b;
  for (i = 0; i < nbytes; i += (size_t)w) {
    uint32_t v = 0;
    if (w == 2) {
      uint16_t t;
      memcpy(&t, p + i, 2);
      v = t;
    } else {
      uint32_t t;
      memcpy(&t, p + i, 4);
      v = t;
    }
    for (b = 0; b < w; b++) {
      d[i + (size_t)b] = (uint8_t)(v >> (8 * b));
    }
  }
}

static void fl_dec_le(void* dst, const uint8_t* in, size_t nbytes, int w) {
  uint8_t* p = (uint8_t*)dst;
  size_t i;
  int b;
  for (i = 0; i < nbytes; i += (size_t)w) {
    uint32_t v = 0;
    for (b = 0; b < w; b++) {
      v |= (uint32_t)in[i + (size_t)b] << (8 * b);
    }
    if (w == 2) {
      uint16_t t = (uint16_t)v;
      memcpy(p + i, &t, 2);
    } else {
      uint32_t t = v;
      memcpy(p + i, &t, 4);
    }
  }
}

static int fl_limb_range_ok(int16_t v, int is_top) {
  int bits = is_top ? (LOGQ - 14 * (L - 1)) : 14;
  int16_t lo_s = (int16_t)(-(1 << (bits - 1)));
  int16_t hi_s = (int16_t)((1 << (bits - 1)) - 1);
  int16_t lo_u = 0;
  int16_t hi_u = (int16_t)((1 << bits) - 1);
  if (v >= lo_s && v <= hi_s) return 1;
  if (v >= lo_u && v <= hi_u) return 1;
  return 0;
}

static int fl_polz_range_ok(const polz a) {
  size_t i, j;
  for (i = 0; i < L; i++) {
    for (j = 0; j < N; j++) {
      if (!fl_limb_range_ok(a->limbs[i]->c[j], i == L - 1 ? 1 : 0)) {
        return 0;
      }
    }
  }
  return 1;
}

static int fl_polzvec_range_ok(const polz* a, size_t len) {
  size_t i;
  for (i = 0; i < len; i++) {
    if (!fl_polz_range_ok(a[i])) return 0;
  }
  return 1;
}

static void fl_lab_counts(const lab_params pp, size_t c[4]) {
  if (pp->compressed) {
    c[0] = c[1] = c[2] = c[3] = pp->kappa[2];
  } else if (!pp->tail) {
    c[0] = pp->kappa[1];
    c[1] = 0;
    c[2] = LIFTS;
    c[3] = pp->kappa[1];
  } else {
    c[0] = pp->len[LAB_INCOM] + pp->len[LAB_QUADG];
    c[1] = 0;
    c[2] = pp->len[LAB_LIFT];
    c[3] = pp->len[LAB_LING];
  }
}

static size_t fl_owt_polys(const witness w) {
  size_t i, n = 0;
  for (i = 0; i < w->r; i++) n += w->n[i];
  return n;
}

static size_t fl_rser_size(const ort_pack_params pp, size_t owtn) {
  size_t i, j, c[4], n = 7 * pp->pp_ort->kappa_outer, pb = 0;
  for (i = 0; i < pp->pp_pack->np; i++) {
    fl_lab_counts(pp->pp_pack->p[i], c);
    for (j = 0; j < 4; j++) n += c[j];
    if (!pp->pp_pack->p[i]->compressed) pb += 1024;
  }
  return n * sizeof(struct polz_str) + pb + owtn * sizeof(poly);
}

static size_t fl_rser_enc(uint8_t* o, const ort_pack_params pp, const ort_pack_proof pi) {
  size_t i, j, k, c[4], pos = 0;
  for (i = 0; i < 7; i++) {
    size_t sz = pp->pp_ort->kappa_outer * sizeof(struct polz_str);
    fl_enc_le(o + pos, pi->pi_ort->m[i], sz, 2);
    pos += sz;
  }
  for (i = 0; i < pp->pp_pack->np; i++) {
    fl_lab_counts(pp->pp_pack->p[i], c);
    for (j = 0; j < 4; j++) {
      if (c[j]) {
        size_t sz = c[j] * sizeof(struct polz_str);
        fl_enc_le(o + pos, pi->pi_pack->p[i]->m[j], sz, 2);
        pos += sz;
      }
    }
    if (!pp->pp_pack->p[i]->compressed) {
      fl_enc_le(o + pos, pi->pi_pack->p[i]->p, 1024, 4);
      pos += 1024;
    }
  }
  k = fl_owt_polys(pi->pi_pack->owt);
  fl_enc_le(o + pos, pi->pi_pack->owt->s[0], k * sizeof(poly), 2);
  pos += k * sizeof(poly);
  return pos;
}

static int fl_rser_dec_raw(ort_pack_proof pi, const ort_pack_params pp, const uint8_t* in, size_t len) {
  size_t i, j, k, c[4], pos = 0;
  ort_proof_init(pi->pi_ort, pp->pp_ort);
  pack_proof_init(pi->pi_pack, pp->pp_pack);
  for (i = 0; i < pp->pp_pack->np; i++) {
    lab_proof_init(pi->pi_pack->p[i], pp->pp_pack->p[i]);
  }
  lab_witness_init(pi->pi_pack->owt, pp->pp_pack->p[pp->pp_pack->np - 1]);
  if (len != fl_rser_size(pp, fl_owt_polys(pi->pi_pack->owt))) {
    return 1;
  }

  for (i = 0; i < 7; i++) {
    size_t sz = pp->pp_ort->kappa_outer * sizeof(struct polz_str);
    fl_dec_le(pi->pi_ort->m[i], in + pos, sz, 2);
    if (!fl_polzvec_range_ok(pi->pi_ort->m[i], pp->pp_ort->kappa_outer)) return 2;
    pos += sz;
  }
  for (i = 0; i < pp->pp_pack->np; i++) {
    fl_lab_counts(pp->pp_pack->p[i], c);
    for (j = 0; j < 4; j++) {
      if (c[j]) {
        size_t sz = c[j] * sizeof(struct polz_str);
        fl_dec_le(pi->pi_pack->p[i]->m[j], in + pos, sz, 2);
        if (!fl_polzvec_range_ok(pi->pi_pack->p[i]->m[j], c[j])) return 2;
        pos += sz;
      }
    }
    if (!pp->pp_pack->p[i]->compressed) {
      fl_dec_le(pi->pi_pack->p[i]->p, in + pos, 1024, 4);
      pos += 1024;
    } else {
      memset(pi->pi_pack->p[i]->p, 0, 1024);
    }
  }
  k = fl_owt_polys(pi->pi_pack->owt);
  fl_dec_le(pi->pi_pack->owt->s[0], in + pos, k * sizeof(poly), 2);
  return 0;
}

static int fl_rser_dec(ort_pack_proof pi, const ort_pack_params pp, const uint8_t* in, size_t len) {
  int r = fl_rser_dec_raw(pi, pp, in, len);
  if (r) {
    ort_pack_proof_free(pi);
  }
  return r;
}

/* ---------- Falcon signature packing ---------- */

static void fl_sig_pack(uint8_t* out, poly s1[2], poly s2[2]) {
  int16_t v[1024];
  size_t i, j;
  for (i = 0; i < 2; i++) {
    for (j = 0; j < N; j++) {
      v[j * 2 + i] = s1[i]->c[j];
      v[512 + j * 2 + i] = s2[i]->c[j];
    }
  }
  fl_enc_le(out, v, sizeof(v), 2);
}

static void fl_sig_unpack(poly s1[2], poly s2[2], const uint8_t* in) {
  int16_t v[1024];
  size_t i, j;
  fl_dec_le(v, in, sizeof(v), 2);
  for (i = 0; i < 2; i++) {
    for (j = 0; j < N; j++) {
      s1[i]->c[j] = v[j * 2 + i];
      s2[i]->c[j] = v[512 + j * 2 + i];
    }
  }
}

/* ---------- Comkey sizing (deterministic across all slot counts) ---------- */

static size_t fl_required_cklen(const ort_pack_params pp) {
  size_t i, cklen = 0;

  cklen = FL_MAX(cklen, pp->pp_ort->r * pp->pp_ort->nvt);
  if (pp->pp_ort->nvpre > 0) {
    cklen = FL_MAX(cklen, pp->pp_ort->m * pp->pp_ort->n);
  }
  cklen = FL_MAX(cklen, pp->pp_ort->len_incom);
  cklen = FL_MAX(cklen, pp->pp_ort->len_incom_pre);
  cklen = FL_MAX(cklen, pp->pp_ort->len_quadg);
  cklen = FL_MAX(cklen, pp->pp_ort->len_liftings);
  cklen = FL_MAX(cklen, pp->pp_ort->len_ling);
  cklen = FL_MAX(cklen, pp->pp_ort->len_nttg);
  cklen = FL_MAX(cklen, pp->pp_ort->len_zrow_minus + pp->pp_ort->len_zrow_plus);
  cklen = FL_MAX(cklen, pp->pp_ort->len_middlecom[0]);
  for (i = 1; i < 7; i++) {
    cklen = FL_MAX(cklen, pp->pp_ort->len_middlecom[i] + pp->pp_ort->randlen);
  }
  cklen = FL_MAX(cklen, pp->pp_ort->len_proj_total);

  for (i = 0; i < pp->pp_pack->np; i++) {
    cklen = FL_MAX(cklen, pp->pp_pack->p[i]->nmax);
    if (!pp->pp_pack->p[i]->tail) {
      cklen = FL_MAX(cklen, pp->pp_pack->p[i]->len[LAB_INCOM] + pp->pp_pack->p[i]->len[LAB_QUADG]);
      cklen = FL_MAX(cklen, pp->pp_pack->p[i]->len[LAB_LING]);
    }
    if (pp->pp_pack->p[i]->compressed) {
      cklen = FL_MAX(cklen, pp->pp_pack->p[i]->len[LAB_U1] + pp->pp_pack->p[i]->len[LAB_RAND1]);
      cklen = FL_MAX(cklen, pp->pp_pack->p[i]->len[LAB_PROJ] + pp->pp_pack->p[i]->len[LAB_RAND2]);
      cklen = FL_MAX(cklen, pp->pp_pack->p[i]->len[LAB_LIFT] + pp->pp_pack->p[i]->len[LAB_RAND3]);
      cklen = FL_MAX(cklen, pp->pp_pack->p[i]->len[LAB_U2] + pp->pp_pack->p[i]->len[LAB_RAND4]);
    }
  }
  return cklen;
}

static int g_comkey_ready = 0;

int fl_ensure_comkey(size_t max_slots) {
  void* pp = NULL;
  size_t cklen = 0, s;
  if (g_comkey_ready) return 0;
  if (max_slots == 0 || (max_slots % 16) != 0 || max_slots > FL_MAX_SLOTS) {
    return -1;
  }
  /* Take the maximum cklen across 16 and max_slots so no smaller slot count can ever
     trigger a second comkey_init() expansion (which would bump comkey_nonce). */
  for (s = 16; s <= max_slots; s = (s == max_slots) ? (max_slots + 1) : max_slots) {
    if (fl_params_create(&pp, s) != 0) {
      return -2;
    }
    size_t req = fl_required_cklen(*(ort_pack_params*)pp);
    if (req > cklen) cklen = req;
    fl_params_destroy(pp);
    pp = NULL;
  }
  comkey_init(cklen + 256);
  g_comkey_ready = 1;
  return 0;
}

int fl_params_create(void** pp_out, size_t slots) {
  alignas(16) uint8_t seed[16] = {0};
  size_t pibits = 0;
  fl_tctx c;
  ort_statement st;
  ort_pack_params* pp;

  if (!pp_out || slots == 0 || (slots % 16) != 0 || slots > FL_MAX_SLOTS) {
    return -1;
  }
  pp = (ort_pack_params*)calloc(1, sizeof(ort_pack_params));
  if (!pp) return -2;

  fl_tctx_init(&c, seed);
  fl_statement_init(st, slots, c.one, c.p, c.t);
  if (ort_pack_params_gen(*pp, &pibits, st, 0)) {
    ort_statement_free(st);
    polxvec_free(c.t);
    free(pp);
    return -3;
  }
  if (sqrt((double)st->normsq[0])
      + (falcon_prime->p / 2.0) * sqrt(512.0) * sqrt((double)st->normsq[0])
      + falcon_prime->p * sqrt((double)st->normsq[3]) * JL_INF_SLACK * sqrt((double)(*pp)->pp_ort->m)
      + falcon_prime->p / 2.0 > PS_Q) {
    ort_pack_params_free(*pp);
    ort_statement_free(st);
    polxvec_free(c.t);
    free(pp);
    return -4;
  }
  ort_statement_free(st);
  polxvec_free(c.t);
  *pp_out = pp;
  return 0;
}

void fl_params_destroy(void* pp) {
  if (!pp) return;
  ort_pack_params_free(*(ort_pack_params*)pp);
  free(pp);
}

int fl_keygen(uint8_t sk[FL_SK_LEN], uint8_t pk[FL_PK_LEN]) {
  falcon_keygen(sk, pk);
  return 0;
}

int fl_sign(uint8_t sig[FL_SIG_LEN], const uint8_t sk[FL_SK_LEN], const uint8_t seed[FL_SEED_LEN]) {
  fl_tctx c;
  poly s1[2], s2[2];
  int64_t nsq;
  fl_tctx_init(&c, seed);
  do {
    falcon_preimage_sample(s1, s2, c.t_y, sk);
    nsq = polyvec_sprodz(s1, s1, 1, 1, 2) + polyvec_sprodz(s2, s2, 1, 1, 2);
  } while (nsq > FALCON_BETA);
  fl_sig_pack(sig, s1, s2);
  polxvec_free(c.t);
  return 0;
}

int fl_verify_one(const uint8_t pk[FL_PK_LEN], const uint8_t sig[FL_SIG_LEN], const uint8_t seed[FL_SEED_LEN]) {
  fl_tctx c;
  poly s1[2], s2[2], h[2];
  int64_t ws1[512], ws2[512], wh[512], wt[512], acc[512];
  int64_t nsq = 0;
  int64_t prm = falcon_prime->p;
  int i, j, a, b, ok = 1;

  fl_tctx_init(&c, seed);
  fl_sig_unpack(s1, s2, sig);
  falcon_decode_pubkey(h, pk);
  for (i = 0; i < 2; i++) {
    for (j = 0; j < N; j++) {
      int k = j * 2 + i;
      ws1[k] = s1[i]->c[j];
      ws2[k] = s2[i]->c[j];
      wh[k] = h[i]->c[j];
      wt[k] = c.t_y[i]->c[j];
      nsq += ws1[k] * ws1[k] + ws2[k] * ws2[k];
    }
  }
  if (nsq > FALCON_BETA) ok = 0;

  if (ok) {
    memset(acc, 0, sizeof(acc));
    for (a = 0; a < 512; a++) {
      for (b = 0; b < 512; b++) {
        int k = a + b;
        int64_t v = wh[a] * ws2[b];
        if (k >= 512) {
          k -= 512;
          v = -v;
        }
        acc[k] += v;
      }
    }
    for (i = 0; i < 512; i++) {
      if ((ws1[i] + acc[i] - wt[i]) % prm != 0) {
        ok = 0;
        break;
      }
    }
  }
  polxvec_free(c.t);
  return ok;
}

static int fl_fill_witness(ort_witness wt, size_t slots, fl_tctx* c,
                           const uint8_t* pks, const uint8_t* sigs, size_t nreal) {
  size_t i;
  int ok = 1;
  polxvec s1, s2, h, m;
  poly *s1_y, *s2_y, *h_y, *m_y;
  poly* one_y = &c->one_y;

  polxvec_init(s1, 2, 1);
  polxvec_init(s2, 2, 1);
  polxvec_init(h, 2, 1);
  polxvec_init(m, 2, 1);
  s1_y = s1->proj[K - 1];
  s2_y = s2->proj[K - 1];
  h_y = h->proj[K - 1];
  m_y = m->proj[K - 1];

  ort_witness_init(wt, slots, FL_NVEC, FL_LENVEC);
  for (i = 0; i < slots; i++) {
    const uint8_t* pk = i < nreal ? pks + i * FL_PK_LEN : AGG_DUMMY_PK;
    int64_t nsq;
    falcon_decode_pubkey(h_y, pk);
    polyvec_center(h_y, 1, 2, falcon_prime);
    polyvec_copy(&wt->block[i]->s[1][0], one_y, 1, 1, 1);
    polyvec_setzero(&wt->block[i]->s[1][1], 1, 1);
    polyvec_copy(&wt->block[i]->s[1][2], &h_y[0], 1, 1, 1);
    poly_rotate(wt->block[i]->s[1][3], h_y[1], 1);
    if (!sigs) continue;

    if (i < nreal) {
      fl_sig_unpack(s1_y, s2_y, sigs + i * FL_SIG_LEN);
    } else {
      do {
        falcon_preimage_sample(s1_y, s2_y, c->t_y, AGG_DUMMY_SK);
        nsq = polyvec_sprodz(s1_y, s1_y, 1, 1, 2) + polyvec_sprodz(s2_y, s2_y, 1, 1, 2);
      } while (nsq > FALCON_BETA);
    }
    nsq = polyvec_sprodz(s1_y, s1_y, 1, 1, 2) + polyvec_sprodz(s2_y, s2_y, 1, 1, 2);
    if (nsq > FALCON_BETA) {
      ok = 0;
      break;
    }

    polyvec_copy(&wt->block[i]->s[0][0], s1_y, 1, 1, 2);
    polyvec_copy(&wt->block[i]->s[0][2], s2_y, 1, 1, 2);
    polyvec_setzero(&wt->block[i]->s[2][0], 1, 1);
    polyvec_copy(&wt->block[i]->s[2][1], one_y, 1, 1, 1);
    polyvec_copy(&wt->block[i]->s[2][2], &h_y[1], 1, 1, 1);
    polyvec_copy(&wt->block[i]->s[2][3], &h_y[0], 1, 1, 1);

    polxvec_frompolyvec(s1, s1_y, 1, s1->len, pow(165.74, 2));
    polxvec_frompolyvec(s2, s2_y, 1, s2->len, pow(165.74, 2));
    polxvec_frompolyvec(h, h_y, 1, h->len, pow(falcon_prime->p, 2) / 12.0);

    polxvec_sprod_extension(m, h, s2);
    polxvec_add(m, m, s1);
    polxvec_sub(m, m, c->t);
#if LOGQ == 32
    polxvec_scale(m, m, -1630053463);
#elif LOGQ == 36
    polxvec_scale(m, m, -1727912624);
#elif LOGQ == 38
    polxvec_scale(m, m, -65560024814);
#else
#error "Unsupported LOGQ"
#endif
    polxvec_decompose(m_y, m, 2, 1, 12);
    polyvec_neg(&wt->block[i]->s[3][0], m_y, 1, 1, 2);
    polyvec_setzero(&wt->block[i]->s[3][2], 1, 2);
  }
  polxvec_free(s1);
  polxvec_free(s2);
  polxvec_free(h);
  polxvec_free(m);
  return ok;
}

int fl_commit_pks(void* pp_v, size_t slots, uint8_t commit[FL_COMMIT_LEN],
                  const uint8_t* pks, size_t nreal) {
  alignas(16) uint8_t seed[16] = {0};
  fl_tctx c;
  ort_statement st;
  ort_witness wt;
  polz* oc;
  poly *mid, *in;
  ort_pack_params* pp = (ort_pack_params*)pp_v;

  if (!pp || !g_comkey_ready || slots == 0 || (slots % 16) != 0 || nreal > slots) {
    return -1;
  }
  if ((*pp)->pp_ort->kappa_outer * sizeof(struct polz_str) != FL_COMMIT_LEN) {
    return -2;
  }

  fl_tctx_init(&c, seed);
  fl_statement_init(st, slots, c.one, c.p, c.t);
  fl_fill_witness(wt, slots, &c, pks, NULL, nreal);
  ort_pack_preprocess(&oc, &mid, &in, st, wt->block, *pp);
  fl_enc_le(commit, oc, FL_COMMIT_LEN, 2);
  free(oc);
  free(mid);
  free(in);
  ort_witness_free(wt);
  ort_statement_free(st);
  polxvec_free(c.t);
  return 0;
}

int fl_prove(void* pp_v, size_t slots, uint8_t* proof, size_t* proof_len, size_t proof_cap,
             const uint8_t seed[FL_SEED_LEN], const uint8_t* pks, const uint8_t* sigs,
             size_t nreal) {
  fl_tctx c;
  ort_statement st;
  ort_witness wt;
  polz* oc;
  poly *mid, *in;
  ort_pack_proof pi;
  ort_pack_params* pp = (ort_pack_params*)pp_v;
  size_t need;
  int rc = 0;

  if (!pp || !g_comkey_ready || !proof || !proof_len ||
      slots == 0 || (slots % 16) != 0 || nreal > slots) {
    return -1;
  }

  fl_tctx_init(&c, seed);
  fl_statement_init(st, slots, c.one, c.p, c.t);
  if (!fl_fill_witness(wt, slots, &c, pks, sigs, nreal)) {
    rc = -2;
    goto out;
  }
  if (!ort_verify(st, wt)) {
    rc = -3;
    goto out;
  }
  ort_pack_preprocess(&oc, &mid, &in, st, wt->block, *pp);
  ort_pack_prove(pi, oc, mid, in, st, wt, *pp);
  need = fl_rser_size(*pp, fl_owt_polys(pi->pi_pack->owt));
  if (need > proof_cap) {
    rc = -5;
  } else {
    *proof_len = fl_rser_enc(proof, *pp, pi);
  }
  ort_pack_proof_free(pi);
  free(oc);
  free(mid);
  free(in);
out:
  ort_witness_free(wt);
  ort_statement_free(st);
  polxvec_free(c.t);
  return rc;
}

int fl_verify(void* pp_v, size_t slots, const uint8_t seed[FL_SEED_LEN],
              const uint8_t commit[FL_COMMIT_LEN], const uint8_t* proof, size_t proof_len) {
  fl_tctx c;
  ort_statement st;
  ort_pack_proof q;
  polz* oc;
  ort_pack_params* pp = (ort_pack_params*)pp_v;
  int dd, vv;

  if (!pp || !g_comkey_ready || !proof || slots == 0 || (slots % 16) != 0) {
    return -1;
  }
  if ((*pp)->pp_ort->kappa_outer * sizeof(struct polz_str) != FL_COMMIT_LEN) {
    return -2;
  }

  oc = (polz*)_aligned_alloc(64, (*pp)->pp_ort->kappa_outer * sizeof(polz));
  if (!oc) return -2;
  fl_dec_le(oc, commit, FL_COMMIT_LEN, 2);
  if (!fl_polzvec_range_ok(oc, (*pp)->pp_ort->kappa_outer)) {
    free(oc);
    return -3;
  }

  fl_tctx_init(&c, seed);
  fl_statement_init(st, slots, c.one, c.p, c.t);
  dd = fl_rser_dec(q, *pp, proof, proof_len);
  vv = dd ? -4 : ort_pack_verify(oc, st, *pp, q);
  if (!dd) {
    ort_pack_proof_free(q);
  }
  ort_statement_free(st);
  polxvec_free(c.t);
  free(oc);
  return vv;
}
