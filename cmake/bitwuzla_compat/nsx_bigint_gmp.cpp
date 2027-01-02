// SPDX-License-Identifier: Apache-2.0
// Clean-room C++17 arbitrary-precision integer, rational, and PRNG
// implementation satisfying Bitwuzla's <gmp.h> interface without libgmp.
#include "gmp.h"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <random>
#include <string>
#include <utility>
#include <vector>

namespace {

void mul64(uint64_t a, uint64_t b, uint64_t &lo, uint64_t &hi) {
  uint64_t a0 = a & 0xFFFFFFFFULL;
  uint64_t a1 = a >> 32U;
  uint64_t b0 = b & 0xFFFFFFFFULL;
  uint64_t b1 = b >> 32U;
  uint64_t p0 = a0 * b0;
  uint64_t p1 = a0 * b1;
  uint64_t p2 = a1 * b0;
  uint64_t p3 = a1 * b1;
  uint64_t mid = (p0 >> 32U) + (p1 & 0xFFFFFFFFULL) + (p2 & 0xFFFFFFFFULL);
  lo = (p0 & 0xFFFFFFFFULL) | (mid << 32U);
  hi = p3 + (p1 >> 32U) + (p2 >> 32U) + (mid >> 32U);
}

unsigned clz64(uint64_t v) {
  if (v == 0)
    return 64U;
  unsigned n = 0;
  for (uint64_t m = uint64_t{1} << 63U; (v & m) == 0; m >>= 1U)
    ++n;
  return n;
}

unsigned ctz64(uint64_t v) {
  if (v == 0)
    return 64U;
  unsigned n = 0;
  while ((v & uint64_t{1}) == 0) {
    v >>= 1U;
    ++n;
  }
  return n;
}

unsigned popcnt64(uint64_t v) {
  unsigned c = 0;
  while (v != 0) {
    v &= (v - 1U);
    ++c;
  }
  return c;
}

struct BigInt {
  int sign = 0; // -1, 0, +1
  std::vector<uint64_t> limbs;

  void normalize() {
    while (!limbs.empty() && limbs.back() == 0)
      limbs.pop_back();
    if (limbs.empty())
      sign = 0;
    else if (sign == 0)
      sign = 1;
  }

  static BigInt fromU64(uint64_t v) {
    BigInt r;
    if (v != 0) {
      r.sign = 1;
      r.limbs.push_back(v);
    }
    return r;
  }

  static BigInt fromS64(int64_t v) {
    if (v == 0)
      return {};
    if (v > 0)
      return fromU64(static_cast<uint64_t>(v));
    uint64_t mag = uint64_t{0} - static_cast<uint64_t>(v);
    BigInt r = fromU64(mag);
    r.sign = -1;
    return r;
  }
};

BigInt &ref(nsx_mpz_struct *z) { return *static_cast<BigInt *>(z->ptr); }
const BigInt &cref(const nsx_mpz_struct *z) {
  return *static_cast<const BigInt *>(z->ptr);
}

int cmpAbs(const std::vector<uint64_t> &a, const std::vector<uint64_t> &b) {
  if (a.size() != b.size())
    return a.size() < b.size() ? -1 : 1;
  for (size_t i = a.size(); i-- > 0;) {
    if (a[i] != b[i])
      return a[i] < b[i] ? -1 : 1;
  }
  return 0;
}

std::vector<uint64_t> addAbs(const std::vector<uint64_t> &a,
                             const std::vector<uint64_t> &b) {
  size_t n = std::max(a.size(), b.size());
  std::vector<uint64_t> out(n, 0);
  uint64_t carry = 0;
  for (size_t i = 0; i < n; ++i) {
    uint64_t av = i < a.size() ? a[i] : 0;
    uint64_t bv = i < b.size() ? b[i] : 0;
    uint64_t s1 = av + bv;
    uint64_t c1 = s1 < av ? 1 : 0;
    uint64_t s2 = s1 + carry;
    uint64_t c2 = s2 < s1 ? 1 : 0;
    out[i] = s2;
    carry = c1 + c2;
  }
  if (carry != 0)
    out.push_back(carry);
  return out;
}

// Assumes |a| >= |b|
std::vector<uint64_t> subAbs(const std::vector<uint64_t> &a,
                             const std::vector<uint64_t> &b) {
  std::vector<uint64_t> out(a.size(), 0);
  uint64_t borrow = 0;
  for (size_t i = 0; i < a.size(); ++i) {
    uint64_t av = a[i];
    uint64_t bv = i < b.size() ? b[i] : 0;
    uint64_t d1 = av - bv;
    uint64_t b1 = av < bv ? 1 : 0;
    uint64_t d2 = d1 - borrow;
    uint64_t b2 = d1 < borrow ? 1 : 0;
    out[i] = d2;
    borrow = b1 + b2;
  }
  while (!out.empty() && out.back() == 0)
    out.pop_back();
  return out;
}

BigInt addSigned(const BigInt &a, const BigInt &b) {
  if (a.sign == 0)
    return b;
  if (b.sign == 0)
    return a;
  BigInt r;
  if (a.sign == b.sign) {
    r.sign = a.sign;
    r.limbs = addAbs(a.limbs, b.limbs);
    r.normalize();
    return r;
  }
  int c = cmpAbs(a.limbs, b.limbs);
  if (c == 0)
    return {};
  if (c > 0) {
    r.sign = a.sign;
    r.limbs = subAbs(a.limbs, b.limbs);
  } else {
    r.sign = b.sign;
    r.limbs = subAbs(b.limbs, a.limbs);
  }
  r.normalize();
  return r;
}

BigInt negSigned(BigInt a) {
  a.sign = -a.sign;
  return a;
}

BigInt subSigned(const BigInt &a, const BigInt &b) {
  return addSigned(a, negSigned(b));
}

BigInt mulSigned(const BigInt &a, const BigInt &b) {
  if (a.sign == 0 || b.sign == 0)
    return {};
  BigInt r;
  r.sign = (a.sign == b.sign) ? 1 : -1;
  r.limbs.assign(a.limbs.size() + b.limbs.size(), 0);
  for (size_t i = 0; i < a.limbs.size(); ++i) {
    uint64_t carry = 0;
    for (size_t j = 0; j < b.limbs.size(); ++j) {
      uint64_t lo = 0;
      uint64_t hi = 0;
      mul64(a.limbs[i], b.limbs[j], lo, hi);
      uint64_t s1 = r.limbs[i + j] + lo;
      uint64_t c1 = s1 < r.limbs[i + j] ? 1 : 0;
      uint64_t s2 = s1 + carry;
      uint64_t c2 = s2 < s1 ? 1 : 0;
      r.limbs[i + j] = s2;
      carry = hi + c1 + c2;
    }
    size_t k = i + b.limbs.size();
    while (carry != 0) {
      uint64_t prev = r.limbs[k];
      r.limbs[k] = prev + carry;
      carry = r.limbs[k] < prev ? 1 : 0;
      ++k;
    }
  }
  r.normalize();
  return r;
}

size_t bitLengthAbs(const BigInt &a) {
  if (a.limbs.empty())
    return 0;
  return (a.limbs.size() - 1U) * 64U + (64U - clz64(a.limbs.back()));
}

bool getBitAbs(const BigInt &a, size_t idx) {
  size_t w = idx / 64U;
  if (w >= a.limbs.size())
    return false;
  return ((a.limbs[w] >> (idx % 64U)) & uint64_t{1}) != 0;
}

void setBitAbs(BigInt &a, size_t idx) {
  size_t w = idx / 64U;
  if (w >= a.limbs.size())
    a.limbs.resize(w + 1U, 0);
  a.limbs[w] |= (uint64_t{1} << (idx % 64U));
  a.sign = 1;
}

BigInt shlSigned(const BigInt &a, size_t bits) {
  if (a.sign == 0 || bits == 0)
    return a;
  size_t wShift = bits / 64U;
  unsigned bShift = static_cast<unsigned>(bits % 64U);
  BigInt r;
  r.sign = a.sign;
  r.limbs.assign(a.limbs.size() + wShift + (bShift ? 1U : 0U), 0);
  uint64_t carry = 0;
  for (size_t i = 0; i < a.limbs.size(); ++i) {
    uint64_t cur = a.limbs[i];
    r.limbs[i + wShift] = (cur << bShift) | carry;
    carry = bShift ? (cur >> (64U - bShift)) : 0;
  }
  if (bShift)
    r.limbs.back() = carry;
  r.normalize();
  return r;
}

BigInt shrAbs(const BigInt &a, size_t bits) {
  size_t wShift = bits / 64U;
  if (a.sign == 0 || wShift >= a.limbs.size())
    return {};
  unsigned bShift = static_cast<unsigned>(bits % 64U);
  BigInt r;
  r.sign = 1;
  r.limbs.resize(a.limbs.size() - wShift, 0);
  for (size_t i = 0; i < r.limbs.size(); ++i) {
    uint64_t lo = a.limbs[i + wShift] >> bShift;
    uint64_t hi = 0;
    if (bShift != 0 && (i + wShift + 1U) < a.limbs.size())
      hi = a.limbs[i + wShift + 1U] << (64U - bShift);
    r.limbs[i] = lo | hi;
  }
  r.normalize();
  return r;
}

BigInt lowBitsAbs(const BigInt &a, size_t bits) {
  if (a.sign == 0 || bits == 0)
    return {};
  size_t fullWords = bits / 64U;
  unsigned remBits = static_cast<unsigned>(bits % 64U);
  BigInt r;
  r.sign = 1;
  size_t copyWords = std::min(a.limbs.size(), fullWords);
  r.limbs.assign(a.limbs.begin(),
                 a.limbs.begin() + static_cast<ptrdiff_t>(copyWords));
  if (remBits != 0 && fullWords < a.limbs.size()) {
    uint64_t mask = (uint64_t{1} << remBits) - 1U;
    r.limbs.push_back(a.limbs[fullWords] & mask);
  }
  r.normalize();
  return r;
}

void udivremAbs(const BigInt &n, const BigInt &d, BigInt &qOut, BigInt &rOut) {
  qOut = {};
  rOut = {};
  if (d.sign == 0 || n.sign == 0)
    return;
  BigInt absN = n;
  absN.sign = 1;
  BigInt absD = d;
  absD.sign = 1;
  int c = cmpAbs(absN.limbs, absD.limbs);
  if (c < 0) {
    rOut = absN;
    return;
  }
  if (c == 0) {
    qOut = BigInt::fromU64(1);
    return;
  }
  size_t nb = bitLengthAbs(absN);
  for (size_t step = nb; step > 0; --step) {
    size_t bitIdx = step - 1U;
    rOut = shlSigned(rOut, 1);
    if (getBitAbs(absN, bitIdx)) {
      if (rOut.limbs.empty()) {
        rOut.limbs.push_back(1);
        rOut.sign = 1;
      } else {
        rOut.limbs[0] |= uint64_t{1};
      }
    }
    if (cmpAbs(rOut.limbs, absD.limbs) >= 0) {
      rOut.limbs = subAbs(rOut.limbs, absD.limbs);
      rOut.normalize();
      setBitAbs(qOut, bitIdx);
    }
  }
  qOut.normalize();
  rOut.normalize();
}

void fdivQR(const BigInt &n, const BigInt &d, BigInt &qOut, BigInt &rOut) {
  if (d.sign == 0) {
    qOut = {};
    rOut = {};
    return;
  }
  BigInt uq;
  BigInt ur;
  udivremAbs(n, d, uq, ur);
  bool oppositeSigns = (n.sign != 0) && (n.sign != d.sign);
  if (!oppositeSigns) {
    qOut = uq;
    rOut = ur;
    if (rOut.sign != 0)
      rOut.sign = d.sign;
    return;
  }
  if (ur.sign == 0) {
    qOut = negSigned(uq);
    rOut = {};
    return;
  }
  // Floor toward -infinity: q = -(uq + 1), r = |d| - ur with sign of d
  qOut = negSigned(addSigned(uq, BigInt::fromU64(1)));
  BigInt absD = d;
  absD.sign = 1;
  rOut.limbs = subAbs(absD.limbs, ur.limbs);
  rOut.sign = d.sign;
  rOut.normalize();
}

std::vector<uint64_t> toTwosComplement(const BigInt &x, size_t numLimbs) {
  std::vector<uint64_t> out(numLimbs, 0);
  if (x.sign >= 0) {
    size_t k = std::min(numLimbs, x.limbs.size());
    for (size_t i = 0; i < k; ++i)
      out[i] = x.limbs[i];
    return out;
  }
  BigInt absMinus1;
  absMinus1.sign = 1;
  absMinus1.limbs = subAbs(x.limbs, {1});
  size_t k = std::min(numLimbs, absMinus1.limbs.size());
  for (size_t i = 0; i < k; ++i)
    out[i] = ~absMinus1.limbs[i];
  for (size_t i = k; i < numLimbs; ++i)
    out[i] = ~uint64_t{0};
  return out;
}

BigInt fromTwosComplement(std::vector<uint64_t> twos) {
  if (twos.empty())
    return {};
  bool neg = (twos.back() >> 63U) != 0;
  if (!neg) {
    BigInt r;
    r.sign = 1;
    r.limbs = std::move(twos);
    r.normalize();
    return r;
  }
  for (uint64_t &w : twos)
    w = ~w;
  while (!twos.empty() && twos.back() == 0)
    twos.pop_back();
  BigInt mag;
  mag.sign = twos.empty() ? 0 : 1;
  mag.limbs = std::move(twos);
  BigInt r = addSigned(mag, BigInt::fromU64(1));
  r.sign = -1;
  return r;
}

BigInt gcdAbs(BigInt a, BigInt b) {
  a.sign = a.limbs.empty() ? 0 : 1;
  b.sign = b.limbs.empty() ? 0 : 1;
  while (b.sign != 0) {
    BigInt q;
    BigInt r;
    udivremAbs(a, b, q, r);
    a = std::move(b);
    b = std::move(r);
  }
  return a;
}

int charToDigit(char c) {
  if (c >= '0' && c <= '9')
    return c - '0';
  if (c >= 'a' && c <= 'z')
    return 10 + (c - 'a');
  if (c >= 'A' && c <= 'Z')
    return 10 + (c - 'A');
  return -1;
}

bool parseBigIntStr(const char *str, int base, BigInt &out) {
  out = {};
  if (!str)
    return false;
  const char *p = str;
  while (*p && std::isspace(static_cast<unsigned char>(*p)) != 0)
    ++p;
  int sign = 1;
  if (*p == '-') {
    sign = -1;
    ++p;
  } else if (*p == '+') {
    ++p;
  }
  while (*p && std::isspace(static_cast<unsigned char>(*p)) != 0)
    ++p;
  if (base == 0) {
    if (p[0] == '0' && (p[1] == 'x' || p[1] == 'X')) {
      base = 16;
      p += 2;
    } else if (p[0] == '0' && (p[1] == 'b' || p[1] == 'B')) {
      base = 2;
      p += 2;
    } else if (p[0] == '0') {
      base = 8;
    } else {
      base = 10;
    }
  } else if (base == 16 && p[0] == '0' && (p[1] == 'x' || p[1] == 'X')) {
    p += 2;
  } else if (base == 2 && p[0] == '0' && (p[1] == 'b' || p[1] == 'B')) {
    p += 2;
  }
  if (base < 2 || base > 36)
    return false;

  BigInt acc;
  BigInt bVal = BigInt::fromU64(static_cast<uint64_t>(base));
  bool sawDigit = false;
  for (; *p; ++p) {
    if (std::isspace(static_cast<unsigned char>(*p)) != 0)
      continue;
    int d = charToDigit(*p);
    if (d < 0 || d >= base)
      return false;
    sawDigit = true;
    acc = addSigned(mulSigned(acc, bVal),
                    BigInt::fromU64(static_cast<uint64_t>(d)));
  }
  if (!sawDigit)
    return false;
  if (acc.sign != 0)
    acc.sign = sign;
  out = std::move(acc);
  return true;
}

std::string formatBigIntStr(const BigInt &val, int base) {
  bool upper = base < 0;
  int b = upper ? -base : base;
  if (b < 2 || b > 36)
    b = 10;
  if (val.sign == 0)
    return "0";
  const char *digits = upper ? "0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZ"
                             : "0123456789abcdefghijklmnopqrstuvwxyz";
  std::string rev;
  if (b == 2 || b == 16) {
    unsigned step = (b == 2) ? 1U : 4U;
    size_t nb = bitLengthAbs(val);
    for (size_t bit = 0; bit < nb; bit += step) {
      unsigned nib = 0;
      for (unsigned k = 0; k < step; ++k) {
        if (getBitAbs(val, bit + k))
          nib |= (1U << k);
      }
      rev.push_back(digits[nib]);
    }
    while (rev.size() > 1U && rev.back() == '0')
      rev.pop_back();
  } else {
    BigInt cur = val;
    cur.sign = 1;
    BigInt rad = BigInt::fromU64(static_cast<uint64_t>(b));
    while (cur.sign != 0) {
      BigInt q;
      BigInt r;
      udivremAbs(cur, rad, q, r);
      unsigned d = r.limbs.empty() ? 0U : static_cast<unsigned>(r.limbs[0]);
      rev.push_back(digits[d]);
      cur = std::move(q);
    }
  }
  if (val.sign < 0)
    rev.push_back('-');
  std::reverse(rev.begin(), rev.end());
  return rev;
}

} // namespace

void mpz_init(mpz_t rop) { rop[0].ptr = new BigInt(); }

void mpz_clear(mpz_t rop) {
  delete static_cast<BigInt *>(rop[0].ptr);
  rop[0].ptr = nullptr;
}

void mpz_init_set(mpz_t rop, const mpz_t op) {
  rop[0].ptr = new BigInt(cref(op));
}

void mpz_init_set_ui(mpz_t rop, unsigned long op) {
  rop[0].ptr = new BigInt(BigInt::fromU64(static_cast<uint64_t>(op)));
}

void mpz_init_set_si(mpz_t rop, signed long op) {
  rop[0].ptr = new BigInt(BigInt::fromS64(static_cast<int64_t>(op)));
}

int mpz_init_set_str(mpz_t rop, const char *str, int base) {
  auto *bi = new BigInt();
  rop[0].ptr = bi;
  return parseBigIntStr(str, base, *bi) ? 0 : -1;
}

void mpz_set(mpz_t rop, const mpz_t op) {
  if (rop != op)
    ref(rop) = cref(op);
}

void mpz_set_ui(mpz_t rop, unsigned long op) {
  ref(rop) = BigInt::fromU64(static_cast<uint64_t>(op));
}

void mpz_set_si(mpz_t rop, signed long op) {
  ref(rop) = BigInt::fromS64(static_cast<int64_t>(op));
}

int mpz_set_str(mpz_t rop, const char *str, int base) {
  BigInt parsed;
  if (!parseBigIntStr(str, base, parsed))
    return -1;
  ref(rop) = std::move(parsed);
  return 0;
}

int mpz_sgn(const mpz_t op) { return cref(op).sign; }

int mpz_cmp(const mpz_t op1, const mpz_t op2) {
  const BigInt &a = cref(op1);
  const BigInt &b = cref(op2);
  if (a.sign != b.sign)
    return a.sign < b.sign ? -1 : 1;
  if (a.sign == 0)
    return 0;
  int c = cmpAbs(a.limbs, b.limbs);
  return a.sign > 0 ? c : -c;
}

int mpz_cmp_ui(const mpz_t op1, unsigned long op2) {
  BigInt b = BigInt::fromU64(static_cast<uint64_t>(op2));
  nsx_mpz_struct tmp{&b};
  return mpz_cmp(op1, &tmp);
}

int mpz_odd_p(const mpz_t op) {
  const BigInt &a = cref(op);
  return (!a.limbs.empty() && ((a.limbs[0] & uint64_t{1}) != 0)) ? 1 : 0;
}

size_t mpz_size(const mpz_t op) { return cref(op).limbs.size(); }

mp_limb_t mpz_getlimbn(const mpz_t op, ptrdiff_t n) {
  const BigInt &a = cref(op);
  if (n < 0 || static_cast<size_t>(n) >= a.limbs.size())
    return 0;
  return a.limbs[static_cast<size_t>(n)];
}

unsigned long mpz_get_ui(const mpz_t op) {
  const BigInt &a = cref(op);
  if (a.limbs.empty())
    return 0;
  return static_cast<unsigned long>(a.limbs[0]);
}

size_t mpz_sizeinbase(const mpz_t op, int base) {
  const BigInt &a = cref(op);
  if (a.sign == 0)
    return 1;
  if (base == 2)
    return std::max<size_t>(1U, bitLengthAbs(a));
  BigInt mag = a;
  mag.sign = 1;
  return std::max<size_t>(1U, formatBigIntStr(mag, base).size());
}

char *mpz_get_str(char *str, int base, const mpz_t op) {
  std::string s = formatBigIntStr(cref(op), base);
  if (str) {
    std::memcpy(str, s.c_str(), s.size() + 1U);
    return str;
  }
  auto *buf = static_cast<char *>(std::malloc(s.size() + 1U));
  if (buf)
    std::memcpy(buf, s.c_str(), s.size() + 1U);
  return buf;
}

void mpz_abs(mpz_t rop, const mpz_t op) {
  BigInt r = cref(op);
  if (r.sign < 0)
    r.sign = 1;
  ref(rop) = std::move(r);
}

void mpz_neg(mpz_t rop, const mpz_t op) {
  ref(rop) = negSigned(cref(op));
}

void mpz_add(mpz_t rop, const mpz_t op1, const mpz_t op2) {
  ref(rop) = addSigned(cref(op1), cref(op2));
}

void mpz_add_ui(mpz_t rop, const mpz_t op1, unsigned long op2) {
  ref(rop) =
      addSigned(cref(op1), BigInt::fromU64(static_cast<uint64_t>(op2)));
}

void mpz_sub(mpz_t rop, const mpz_t op1, const mpz_t op2) {
  ref(rop) = subSigned(cref(op1), cref(op2));
}

void mpz_sub_ui(mpz_t rop, const mpz_t op1, unsigned long op2) {
  ref(rop) =
      subSigned(cref(op1), BigInt::fromU64(static_cast<uint64_t>(op2)));
}

void mpz_mul(mpz_t rop, const mpz_t op1, const mpz_t op2) {
  ref(rop) = mulSigned(cref(op1), cref(op2));
}

void mpz_mul_ui(mpz_t rop, const mpz_t op1, unsigned long op2) {
  ref(rop) =
      mulSigned(cref(op1), BigInt::fromU64(static_cast<uint64_t>(op2)));
}

void mpz_mul_2exp(mpz_t rop, const mpz_t op1, mp_bitcnt_t op2) {
  ref(rop) = shlSigned(cref(op1), static_cast<size_t>(op2));
}

void mpz_pow_ui(mpz_t rop, const mpz_t base, unsigned long exp) {
  BigInt b = cref(base);
  BigInt res = BigInt::fromU64(1);
  unsigned long e = exp;
  while (e != 0) {
    if ((e & 1UL) != 0)
      res = mulSigned(res, b);
    e >>= 1U;
    if (e != 0)
      b = mulSigned(b, b);
  }
  ref(rop) = std::move(res);
}

void mpz_powm(mpz_t rop, const mpz_t base, const mpz_t exp, const mpz_t mod) {
  BigInt m = cref(mod);
  m.sign = m.limbs.empty() ? 0 : 1;
  if (m.sign == 0 || (m.limbs.size() == 1U && m.limbs[0] == 1U)) {
    ref(rop) = {};
    return;
  }
  BigInt qTmp;
  BigInt b;
  fdivQR(cref(base), m, qTmp, b);
  BigInt e = cref(exp);
  if (e.sign < 0) {
    nsx_mpz_struct invTmp{new BigInt()};
    nsx_mpz_struct bWrap{&b};
    nsx_mpz_struct mWrap{&m};
    int ok = mpz_invert(&invTmp, &bWrap, &mWrap);
    b = ok ? ref(&invTmp) : BigInt{};
    delete static_cast<BigInt *>(invTmp.ptr);
    e.sign = 1;
  }
  BigInt res = BigInt::fromU64(1);
  size_t nb = bitLengthAbs(e);
  for (size_t i = 0; i < nb; ++i) {
    if (getBitAbs(e, i)) {
      BigInt prod = mulSigned(res, b);
      udivremAbs(prod, m, qTmp, res);
    }
    if (i + 1U < nb) {
      BigInt sq = mulSigned(b, b);
      udivremAbs(sq, m, qTmp, b);
    }
  }
  ref(rop) = std::move(res);
}

int mpz_invert(mpz_t rop, const mpz_t op1, const mpz_t op2) {
  BigInt m = cref(op2);
  m.sign = m.limbs.empty() ? 0 : 1;
  if (m.sign == 0 || (m.limbs.size() == 1U && m.limbs[0] == 1U))
    return 0;

  BigInt q;
  BigInt r0 = m;
  BigInt r1;
  fdivQR(cref(op1), m, q, r1);

  BigInt t0 = {};
  BigInt t1 = BigInt::fromU64(1);
  while (r1.sign != 0) {
    BigInt quot;
    BigInt rem;
    udivremAbs(r0, r1, quot, rem);
    BigInt nextT = subSigned(t0, mulSigned(quot, t1));
    r0 = std::move(r1);
    r1 = std::move(rem);
    t0 = std::move(t1);
    t1 = std::move(nextT);
  }
  if (r0.limbs.size() != 1U || r0.limbs[0] != 1U)
    return 0;
  BigInt norm;
  fdivQR(t0, m, q, norm);
  ref(rop) = std::move(norm);
  return 1;
}

void mpz_fdiv_q(mpz_t q, const mpz_t n, const mpz_t d) {
  BigInt qo;
  BigInt ro;
  fdivQR(cref(n), cref(d), qo, ro);
  ref(q) = std::move(qo);
}

void mpz_fdiv_r(mpz_t r, const mpz_t n, const mpz_t d) {
  BigInt qo;
  BigInt ro;
  fdivQR(cref(n), cref(d), qo, ro);
  ref(r) = std::move(ro);
}

void mpz_fdiv_qr(mpz_t q, mpz_t r, const mpz_t n, const mpz_t d) {
  BigInt qo;
  BigInt ro;
  fdivQR(cref(n), cref(d), qo, ro);
  ref(q) = std::move(qo);
  ref(r) = std::move(ro);
}

void mpz_fdiv_q_2exp(mpz_t q, const mpz_t n, mp_bitcnt_t b) {
  const BigInt &nv = cref(n);
  size_t bits = static_cast<size_t>(b);
  if (nv.sign == 0) {
    ref(q) = {};
    return;
  }
  if (nv.sign > 0) {
    ref(q) = shrAbs(nv, bits);
    return;
  }
  BigInt shifted = shrAbs(nv, bits);
  BigInt rem = lowBitsAbs(nv, bits);
  if (rem.sign != 0)
    shifted = addSigned(shifted, BigInt::fromU64(1));
  if (shifted.sign != 0)
    shifted.sign = -1;
  ref(q) = std::move(shifted);
}

void mpz_fdiv_r_2exp(mpz_t r, const mpz_t n, mp_bitcnt_t b) {
  const BigInt &nv = cref(n);
  size_t bits = static_cast<size_t>(b);
  if (nv.sign == 0 || bits == 0) {
    ref(r) = {};
    return;
  }
  BigInt rem = lowBitsAbs(nv, bits);
  if (nv.sign > 0 || rem.sign == 0) {
    ref(r) = std::move(rem);
    return;
  }
  BigInt twoPow = shlSigned(BigInt::fromU64(1), bits);
  ref(r) = subSigned(twoPow, rem);
}

void mpz_com(mpz_t rop, const mpz_t op) {
  // ~x == -(x + 1)
  ref(rop) = negSigned(addSigned(cref(op), BigInt::fromU64(1)));
}

void mpz_and(mpz_t rop, const mpz_t op1, const mpz_t op2) {
  const BigInt &a = cref(op1);
  const BigInt &b = cref(op2);
  size_t n = std::max(a.limbs.size(), b.limbs.size()) + 2U;
  auto ta = toTwosComplement(a, n);
  auto tb = toTwosComplement(b, n);
  for (size_t i = 0; i < n; ++i)
    ta[i] &= tb[i];
  ref(rop) = fromTwosComplement(std::move(ta));
}

void mpz_ior(mpz_t rop, const mpz_t op1, const mpz_t op2) {
  const BigInt &a = cref(op1);
  const BigInt &b = cref(op2);
  size_t n = std::max(a.limbs.size(), b.limbs.size()) + 2U;
  auto ta = toTwosComplement(a, n);
  auto tb = toTwosComplement(b, n);
  for (size_t i = 0; i < n; ++i)
    ta[i] |= tb[i];
  ref(rop) = fromTwosComplement(std::move(ta));
}

void mpz_xor(mpz_t rop, const mpz_t op1, const mpz_t op2) {
  const BigInt &a = cref(op1);
  const BigInt &b = cref(op2);
  size_t n = std::max(a.limbs.size(), b.limbs.size()) + 2U;
  auto ta = toTwosComplement(a, n);
  auto tb = toTwosComplement(b, n);
  for (size_t i = 0; i < n; ++i)
    ta[i] ^= tb[i];
  ref(rop) = fromTwosComplement(std::move(ta));
}

int mpz_tstbit(const mpz_t op, mp_bitcnt_t bit_index) {
  const BigInt &a = cref(op);
  size_t idx = static_cast<size_t>(bit_index);
  if (a.sign >= 0)
    return getBitAbs(a, idx) ? 1 : 0;
  size_t n = std::max(a.limbs.size(), idx / 64U + 1U) + 1U;
  auto ta = toTwosComplement(a, n);
  return ((ta[idx / 64U] >> (idx % 64U)) & uint64_t{1}) != 0 ? 1 : 0;
}

void mpz_setbit(mpz_t rop, mp_bitcnt_t bit_index) {
  BigInt &a = ref(rop);
  size_t idx = static_cast<size_t>(bit_index);
  if (a.sign >= 0) {
    setBitAbs(a, idx);
    a.normalize();
    return;
  }
  size_t n = std::max(a.limbs.size(), idx / 64U + 1U) + 2U;
  auto ta = toTwosComplement(a, n);
  ta[idx / 64U] |= (uint64_t{1} << (idx % 64U));
  a = fromTwosComplement(std::move(ta));
}

void mpz_clrbit(mpz_t rop, mp_bitcnt_t bit_index) {
  BigInt &a = ref(rop);
  size_t idx = static_cast<size_t>(bit_index);
  if (a.sign >= 0) {
    size_t w = idx / 64U;
    if (w < a.limbs.size()) {
      a.limbs[w] &= ~(uint64_t{1} << (idx % 64U));
      a.normalize();
    }
    return;
  }
  size_t n = std::max(a.limbs.size(), idx / 64U + 1U) + 2U;
  auto ta = toTwosComplement(a, n);
  ta[idx / 64U] &= ~(uint64_t{1} << (idx % 64U));
  a = fromTwosComplement(std::move(ta));
}

void mpz_combit(mpz_t rop, mp_bitcnt_t bit_index) {
  if (mpz_tstbit(rop, bit_index) != 0)
    mpz_clrbit(rop, bit_index);
  else
    mpz_setbit(rop, bit_index);
}

mp_bitcnt_t mpz_popcount(const mpz_t op) {
  const BigInt &a = cref(op);
  if (a.sign < 0)
    return ~mp_bitcnt_t{0};
  mp_bitcnt_t total = 0;
  for (uint64_t w : a.limbs)
    total += popcnt64(w);
  return total;
}

mp_bitcnt_t mpz_scan1(const mpz_t op, mp_bitcnt_t starting_bit) {
  const BigInt &a = cref(op);
  if (a.sign == 0)
    return ~mp_bitcnt_t{0};
  size_t start = static_cast<size_t>(starting_bit);
  size_t n = std::max(a.limbs.size(), start / 64U + 1U) + 2U;
  auto ta = (a.sign > 0) ? a.limbs : toTwosComplement(a, n);
  for (size_t w = start / 64U; w < ta.size(); ++w) {
    uint64_t limb = ta[w];
    if (w == start / 64U)
      limb &= (~uint64_t{0} << (start % 64U));
    if (limb != 0)
      return static_cast<mp_bitcnt_t>(w * 64U + ctz64(limb));
  }
  return a.sign < 0 ? starting_bit : ~mp_bitcnt_t{0};
}

mp_bitcnt_t mpz_scan0(const mpz_t op, mp_bitcnt_t starting_bit) {
  const BigInt &a = cref(op);
  size_t start = static_cast<size_t>(starting_bit);
  if (a.sign == 0)
    return starting_bit;
  if (a.sign > 0) {
    size_t startW = start / 64U;
    if (startW >= a.limbs.size())
      return starting_bit;
    for (size_t w = startW; w < a.limbs.size(); ++w) {
      uint64_t inv = ~a.limbs[w];
      if (w == startW)
        inv &= (~uint64_t{0} << (start % 64U));
      if (inv != 0)
        return static_cast<mp_bitcnt_t>(w * 64U + ctz64(inv));
    }
    return static_cast<mp_bitcnt_t>(a.limbs.size() * 64U);
  }
  size_t n = std::max(a.limbs.size(), start / 64U + 1U) + 2U;
  auto ta = toTwosComplement(a, n);
  for (size_t w = start / 64U; w < ta.size(); ++w) {
    uint64_t inv = ~ta[w];
    if (w == start / 64U)
      inv &= (~uint64_t{0} << (start % 64U));
    if (inv != 0)
      return static_cast<mp_bitcnt_t>(w * 64U + ctz64(inv));
  }
  return ~mp_bitcnt_t{0};
}

void gmp_randinit_mt(gmp_randstate_t state) {
  state[0].ptr = new std::mt19937_64(5489ULL);
}

void gmp_randinit_set(gmp_randstate_t rop, const gmp_randstate_t op) {
  rop[0].ptr = new std::mt19937_64(
      *static_cast<const std::mt19937_64 *>(op[0].ptr));
}

void gmp_randseed_ui(gmp_randstate_t state, unsigned long seed) {
  static_cast<std::mt19937_64 *>(state[0].ptr)
      ->seed(static_cast<uint64_t>(seed));
}

void gmp_randclear(gmp_randstate_t state) {
  delete static_cast<std::mt19937_64 *>(state[0].ptr);
  state[0].ptr = nullptr;
}

void mpz_urandomb(mpz_t rop, gmp_randstate_t state, mp_bitcnt_t n) {
  auto &rng = *static_cast<std::mt19937_64 *>(state[0].ptr);
  size_t bits = static_cast<size_t>(n);
  if (bits == 0) {
    ref(rop) = {};
    return;
  }
  size_t words = (bits + 63U) / 64U;
  BigInt r;
  r.sign = 1;
  r.limbs.resize(words);
  for (size_t i = 0; i < words; ++i)
    r.limbs[i] = rng();
  unsigned rem = static_cast<unsigned>(bits % 64U);
  if (rem != 0)
    r.limbs.back() &= ((uint64_t{1} << rem) - 1U);
  r.normalize();
  ref(rop) = std::move(r);
}

void mpz_urandomm(mpz_t rop, gmp_randstate_t state, const mpz_t n) {
  const BigInt &bound = cref(n);
  if (bound.sign <= 0 || (bound.limbs.size() == 1U && bound.limbs[0] == 1U)) {
    ref(rop) = {};
    return;
  }
  size_t bits = bitLengthAbs(bound);
  for (unsigned attempt = 0; attempt < 128U; ++attempt) {
    mpz_urandomb(rop, state, static_cast<mp_bitcnt_t>(bits));
    if (cmpAbs(ref(rop).limbs, bound.limbs) < 0)
      return;
  }
  BigInt q;
  BigInt rem;
  udivremAbs(ref(rop), bound, q, rem);
  ref(rop) = std::move(rem);
}

void mpq_init(mpq_t x) {
  mpz_init(&x[0].num);
  mpz_init_set_ui(&x[0].den, 1UL);
}

void mpq_clear(mpq_t x) {
  mpz_clear(&x[0].num);
  mpz_clear(&x[0].den);
}

void mpq_canonicalize(mpq_t op) {
  BigInt &num = ref(&op[0].num);
  BigInt &den = ref(&op[0].den);
  if (den.sign < 0) {
    num.sign = -num.sign;
    den.sign = 1;
  }
  if (num.sign == 0) {
    den = BigInt::fromU64(1);
    return;
  }
  BigInt g = gcdAbs(num, den);
  if (g.limbs.size() > 1U || (!g.limbs.empty() && g.limbs[0] > 1U)) {
    int ns = num.sign;
    BigInt qn;
    BigInt qd;
    BigInt rem;
    udivremAbs(num, g, qn, rem);
    udivremAbs(den, g, qd, rem);
    qn.sign = ns;
    num = std::move(qn);
    den = std::move(qd);
  }
}

void mpq_set(mpq_t rop, const mpq_t op) {
  if (rop != op) {
    ref(&rop[0].num) = cref(&op[0].num);
    ref(&rop[0].den) = cref(&op[0].den);
  }
}

void mpq_set_ui(mpq_t rop, unsigned long op1, unsigned long op2) {
  mpz_set_ui(&rop[0].num, op1);
  mpz_set_ui(&rop[0].den, op2);
}

void mpq_set_z(mpq_t rop, const mpz_t op) {
  mpz_set(&rop[0].num, op);
  mpz_set_ui(&rop[0].den, 1UL);
}

int mpq_set_str(mpq_t rop, const char *str, int base) {
  if (!str)
    return -1;
  const char *slash = std::strchr(str, '/');
  if (!slash) {
    if (mpz_set_str(&rop[0].num, str, base) != 0)
      return -1;
    mpz_set_ui(&rop[0].den, 1UL);
    return 0;
  }
  std::string nPart(str, static_cast<size_t>(slash - str));
  if (mpz_set_str(&rop[0].num, nPart.c_str(), base) != 0)
    return -1;
  if (mpz_set_str(&rop[0].den, slash + 1, base) != 0)
    return -1;
  return cref(&rop[0].den).sign == 0 ? -1 : 0;
}

int mpq_sgn(const mpq_t op) { return cref(&op[0].num).sign; }

int mpq_cmp(const mpq_t op1, const mpq_t op2) {
  BigInt lhs = mulSigned(cref(&op1[0].num), cref(&op2[0].den));
  BigInt rhs = mulSigned(cref(&op2[0].num), cref(&op1[0].den));
  nsx_mpz_struct lw{&lhs};
  nsx_mpz_struct rw{&rhs};
  return mpz_cmp(&lw, &rw);
}

void mpq_neg(mpq_t rop, const mpq_t op) {
  BigInt n = negSigned(cref(&op[0].num));
  BigInt d = cref(&op[0].den);
  ref(&rop[0].num) = std::move(n);
  ref(&rop[0].den) = std::move(d);
}

void mpq_add(mpq_t rop, const mpq_t op1, const mpq_t op2) {
  BigInt n = addSigned(mulSigned(cref(&op1[0].num), cref(&op2[0].den)),
                       mulSigned(cref(&op2[0].num), cref(&op1[0].den)));
  BigInt d = mulSigned(cref(&op1[0].den), cref(&op2[0].den));
  ref(&rop[0].num) = std::move(n);
  ref(&rop[0].den) = std::move(d);
  mpq_canonicalize(rop);
}

void mpq_sub(mpq_t rop, const mpq_t op1, const mpq_t op2) {
  BigInt n = subSigned(mulSigned(cref(&op1[0].num), cref(&op2[0].den)),
                       mulSigned(cref(&op2[0].num), cref(&op1[0].den)));
  BigInt d = mulSigned(cref(&op1[0].den), cref(&op2[0].den));
  ref(&rop[0].num) = std::move(n);
  ref(&rop[0].den) = std::move(d);
  mpq_canonicalize(rop);
}

void mpq_div(mpq_t rop, const mpq_t op1, const mpq_t op2) {
  BigInt n = mulSigned(cref(&op1[0].num), cref(&op2[0].den));
  BigInt d = mulSigned(cref(&op1[0].den), cref(&op2[0].num));
  ref(&rop[0].num) = std::move(n);
  ref(&rop[0].den) = std::move(d);
  mpq_canonicalize(rop);
}

void mpq_mul_2exp(mpq_t rop, const mpq_t op1, mp_bitcnt_t op2) {
  BigInt n = shlSigned(cref(&op1[0].num), static_cast<size_t>(op2));
  BigInt d = cref(&op1[0].den);
  ref(&rop[0].num) = std::move(n);
  ref(&rop[0].den) = std::move(d);
  mpq_canonicalize(rop);
}

void mpq_div_2exp(mpq_t rop, const mpq_t op1, mp_bitcnt_t op2) {
  BigInt n = cref(&op1[0].num);
  BigInt d = shlSigned(cref(&op1[0].den), static_cast<size_t>(op2));
  ref(&rop[0].num) = std::move(n);
  ref(&rop[0].den) = std::move(d);
  mpq_canonicalize(rop);
}
