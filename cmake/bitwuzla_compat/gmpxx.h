// SPDX-License-Identifier: Apache-2.0
// Clean-room C++17 mpz_class / mpq_class wrappers over gmp.h for Bitwuzla.
#ifndef NSX_BITWUZLA_COMPAT_GMPXX_H
#define NSX_BITWUZLA_COMPAT_GMPXX_H

#include "gmp.h"

#include <algorithm>
#include <cassert>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <string>
#include <string.h>
#include <utility>

class mpz_class {
public:
  mpz_class() { mpz_init(val_); }
  mpz_class(int v) { mpz_init_set_si(val_, static_cast<signed long>(v)); }
  mpz_class(unsigned int v) {
    mpz_init_set_ui(val_, static_cast<unsigned long>(v));
  }
  mpz_class(signed long v) { mpz_init_set_si(val_, v); }
  mpz_class(unsigned long v) { mpz_init_set_ui(val_, v); }
  explicit mpz_class(const mpz_t z) { mpz_init_set(val_, z); }
  mpz_class(const mpz_class &other) { mpz_init_set(val_, other.val_); }
  mpz_class(mpz_class &&other) noexcept {
    mpz_init_set(val_, other.val_);
  }
  ~mpz_class() { mpz_clear(val_); }

  mpz_class &operator=(const mpz_class &other) {
    if (this != &other)
      mpz_set(val_, other.val_);
    return *this;
  }
  mpz_class &operator=(mpz_class &&other) noexcept {
    if (this != &other)
      mpz_set(val_, other.val_);
    return *this;
  }

  const mpz_t &get_mpz_t() const { return val_; }
  mpz_t &get_mpz_t() { return val_; }

  unsigned long get_ui() const { return mpz_get_ui(val_); }

  std::string get_str(int base = 10) const {
    char *raw = mpz_get_str(nullptr, base, val_);
    std::string out(raw ? raw : "0");
    std::free(raw);
    return out;
  }

  mpz_class operator-() const {
    mpz_class res;
    mpz_neg(res.val_, val_);
    return res;
  }

  mpz_class operator<<(mp_bitcnt_t shift) const {
    mpz_class res;
    mpz_mul_2exp(res.val_, val_, shift);
    return res;
  }

  mpz_class operator+(const mpz_class &rhs) const {
    mpz_class res;
    mpz_add(res.val_, val_, rhs.val_);
    return res;
  }
  mpz_class operator+(unsigned long rhs) const {
    mpz_class res;
    mpz_add_ui(res.val_, val_, rhs);
    return res;
  }
  mpz_class operator-(const mpz_class &rhs) const {
    mpz_class res;
    mpz_sub(res.val_, val_, rhs.val_);
    return res;
  }
  mpz_class operator*(const mpz_class &rhs) const {
    mpz_class res;
    mpz_mul(res.val_, val_, rhs.val_);
    return res;
  }

  mpz_class &operator+=(const mpz_class &rhs) {
    mpz_add(val_, val_, rhs.val_);
    return *this;
  }
  mpz_class &operator-=(const mpz_class &rhs) {
    mpz_sub(val_, val_, rhs.val_);
    return *this;
  }

  bool operator==(const mpz_class &rhs) const {
    return mpz_cmp(val_, rhs.val_) == 0;
  }
  bool operator!=(const mpz_class &rhs) const {
    return mpz_cmp(val_, rhs.val_) != 0;
  }
  bool operator<(const mpz_class &rhs) const {
    return mpz_cmp(val_, rhs.val_) < 0;
  }
  bool operator<=(const mpz_class &rhs) const {
    return mpz_cmp(val_, rhs.val_) <= 0;
  }
  bool operator>(const mpz_class &rhs) const {
    return mpz_cmp(val_, rhs.val_) > 0;
  }
  bool operator>=(const mpz_class &rhs) const {
    return mpz_cmp(val_, rhs.val_) >= 0;
  }
  bool operator>=(int rhs) const {
    return mpz_cmp(val_, mpz_class(rhs).val_) >= 0;
  }

private:
  mpz_t val_;
};

class mpq_class {
public:
  mpq_class() { mpq_init(val_); }
  mpq_class(const mpz_class &z) {
    mpq_init(val_);
    mpq_set_z(val_, z.get_mpz_t());
  }
  mpq_class(const mpz_class &num, const mpz_class &den) {
    mpq_init(val_);
    mpz_set(mpq_numref(val_), num.get_mpz_t());
    mpz_set(mpq_denref(val_), den.get_mpz_t());
  }
  mpq_class(const mpq_class &other) {
    mpq_init(val_);
    mpq_set(val_, other.val_);
  }
  ~mpq_class() { mpq_clear(val_); }

  mpq_class &operator=(const mpq_class &other) {
    if (this != &other)
      mpq_set(val_, other.val_);
    return *this;
  }
  mpq_class &operator=(const mpz_class &z) {
    mpq_set_z(val_, z.get_mpz_t());
    return *this;
  }

  void canonicalize() { mpq_canonicalize(val_); }

  std::string get_str(int base = 10) const {
    char *nRaw = mpz_get_str(nullptr, base, mpq_numref(val_));
    char *dRaw = mpz_get_str(nullptr, base, mpq_denref(val_));
    std::string nStr(nRaw ? nRaw : "0");
    std::string dStr(dRaw ? dRaw : "1");
    std::free(nRaw);
    std::free(dRaw);
    if (dStr == "1")
      return nStr;
    return nStr + "/" + dStr;
  }

private:
  mpq_t val_;
};

#endif // NSX_BITWUZLA_COMPAT_GMPXX_H
