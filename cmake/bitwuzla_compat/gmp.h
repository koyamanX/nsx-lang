// SPDX-License-Identifier: Apache-2.0
// Clean-room C++17 arbitrary-precision integer/rational/PRNG compatibility
// layer implementing the subset of <gmp.h> used by Bitwuzla 0.8.2 without
// any LGPL libgmp dependency.
#ifndef NSX_BITWUZLA_COMPAT_GMP_H
#define NSX_BITWUZLA_COMPAT_GMP_H

#include <cstddef>
#include <cstdint>

using mp_limb_t = uint64_t;
using mp_bitcnt_t = unsigned long;
inline constexpr int mp_bits_per_limb = 64;

struct nsx_mpz_struct {
  void *ptr;
};
using mpz_t = nsx_mpz_struct[1];

struct nsx_mpq_struct {
  nsx_mpz_struct num;
  nsx_mpz_struct den;
};
using mpq_t = nsx_mpq_struct[1];

inline nsx_mpz_struct *mpq_numref(nsx_mpq_struct *q) { return &q->num; }
inline const nsx_mpz_struct *mpq_numref(const nsx_mpq_struct *q) {
  return &q->num;
}
inline nsx_mpz_struct *mpq_denref(nsx_mpq_struct *q) { return &q->den; }
inline const nsx_mpz_struct *mpq_denref(const nsx_mpq_struct *q) {
  return &q->den;
}

struct nsx_gmp_randstate_struct {
  void *ptr;
};
using gmp_randstate_t = nsx_gmp_randstate_struct[1];

void mpz_init(mpz_t rop);
void mpz_clear(mpz_t rop);
void mpz_init_set(mpz_t rop, const mpz_t op);
void mpz_init_set_ui(mpz_t rop, unsigned long op);
void mpz_init_set_si(mpz_t rop, signed long op);
int mpz_init_set_str(mpz_t rop, const char *str, int base);

void mpz_set(mpz_t rop, const mpz_t op);
void mpz_set_ui(mpz_t rop, unsigned long op);
void mpz_set_si(mpz_t rop, signed long op);
int mpz_set_str(mpz_t rop, const char *str, int base);

int mpz_sgn(const mpz_t op);
int mpz_cmp(const mpz_t op1, const mpz_t op2);
int mpz_cmp_ui(const mpz_t op1, unsigned long op2);
int mpz_odd_p(const mpz_t op);

size_t mpz_size(const mpz_t op);
mp_limb_t mpz_getlimbn(const mpz_t op, ptrdiff_t n);
unsigned long mpz_get_ui(const mpz_t op);
size_t mpz_sizeinbase(const mpz_t op, int base);
char *mpz_get_str(char *str, int base, const mpz_t op);

void mpz_abs(mpz_t rop, const mpz_t op);
void mpz_neg(mpz_t rop, const mpz_t op);
void mpz_add(mpz_t rop, const mpz_t op1, const mpz_t op2);
void mpz_add_ui(mpz_t rop, const mpz_t op1, unsigned long op2);
void mpz_sub(mpz_t rop, const mpz_t op1, const mpz_t op2);
void mpz_sub_ui(mpz_t rop, const mpz_t op1, unsigned long op2);
void mpz_mul(mpz_t rop, const mpz_t op1, const mpz_t op2);
void mpz_mul_ui(mpz_t rop, const mpz_t op1, unsigned long op2);
void mpz_mul_2exp(mpz_t rop, const mpz_t op1, mp_bitcnt_t op2);
void mpz_pow_ui(mpz_t rop, const mpz_t base, unsigned long exp);
void mpz_powm(mpz_t rop, const mpz_t base, const mpz_t exp, const mpz_t mod);
int mpz_invert(mpz_t rop, const mpz_t op1, const mpz_t op2);

void mpz_fdiv_q(mpz_t q, const mpz_t n, const mpz_t d);
void mpz_fdiv_r(mpz_t r, const mpz_t n, const mpz_t d);
void mpz_fdiv_qr(mpz_t q, mpz_t r, const mpz_t n, const mpz_t d);
void mpz_fdiv_q_2exp(mpz_t q, const mpz_t n, mp_bitcnt_t b);
void mpz_fdiv_r_2exp(mpz_t r, const mpz_t n, mp_bitcnt_t b);

void mpz_com(mpz_t rop, const mpz_t op);
void mpz_and(mpz_t rop, const mpz_t op1, const mpz_t op2);
void mpz_ior(mpz_t rop, const mpz_t op1, const mpz_t op2);
void mpz_xor(mpz_t rop, const mpz_t op1, const mpz_t op2);

int mpz_tstbit(const mpz_t op, mp_bitcnt_t bit_index);
void mpz_setbit(mpz_t rop, mp_bitcnt_t bit_index);
void mpz_clrbit(mpz_t rop, mp_bitcnt_t bit_index);
void mpz_combit(mpz_t rop, mp_bitcnt_t bit_index);
mp_bitcnt_t mpz_popcount(const mpz_t op);
mp_bitcnt_t mpz_scan0(const mpz_t op, mp_bitcnt_t starting_bit);
mp_bitcnt_t mpz_scan1(const mpz_t op, mp_bitcnt_t starting_bit);

void gmp_randinit_mt(gmp_randstate_t state);
void gmp_randinit_set(gmp_randstate_t rop, const gmp_randstate_t op);
void gmp_randseed_ui(gmp_randstate_t state, unsigned long seed);
void gmp_randclear(gmp_randstate_t state);
void mpz_urandomb(mpz_t rop, gmp_randstate_t state, mp_bitcnt_t n);
void mpz_urandomm(mpz_t rop, gmp_randstate_t state, const mpz_t n);

void mpq_init(mpq_t x);
void mpq_clear(mpq_t x);
void mpq_canonicalize(mpq_t op);
void mpq_set(mpq_t rop, const mpq_t op);
void mpq_set_ui(mpq_t rop, unsigned long op1, unsigned long op2);
void mpq_set_z(mpq_t rop, const mpz_t op);
int mpq_set_str(mpq_t rop, const char *str, int base);
int mpq_sgn(const mpq_t op);
int mpq_cmp(const mpq_t op1, const mpq_t op2);
void mpq_neg(mpq_t rop, const mpq_t op);
void mpq_add(mpq_t rop, const mpq_t op1, const mpq_t op2);
void mpq_sub(mpq_t rop, const mpq_t op1, const mpq_t op2);
void mpq_div(mpq_t rop, const mpq_t op1, const mpq_t op2);
void mpq_mul_2exp(mpq_t rop, const mpq_t op1, mp_bitcnt_t op2);
void mpq_div_2exp(mpq_t rop, const mpq_t op1, mp_bitcnt_t op2);

#endif // NSX_BITWUZLA_COMPAT_GMP_H
