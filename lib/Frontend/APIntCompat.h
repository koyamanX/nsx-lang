// SPDX-License-Identifier: Apache-2.0
#ifndef NSX_FRONTEND_APINTCOMPAT_H
#define NSX_FRONTEND_APINTCOMPAT_H

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <string>
#include <string_view>
#include <vector>

namespace nsx::fe::compat {

inline unsigned countLeadingZeros64(uint64_t val) {
  if (val == 0)
    return 64U;
#if defined(__clang__) || defined(__GNUC__)
  return static_cast<unsigned>(__builtin_clzll(val));
#else
  unsigned n = 0;
  for (uint64_t mask = uint64_t{1} << 63U; (val & mask) == 0; mask >>= 1U)
    ++n;
  return n;
#endif
}

inline unsigned countLeadingZeros32(uint32_t val) {
  if (val == 0)
    return 32U;
#if defined(__clang__) || defined(__GNUC__)
  return static_cast<unsigned>(__builtin_clz(val));
#else
  unsigned n = 0;
  for (uint32_t mask = uint32_t{1} << 31U; (val & mask) == 0; mask >>= 1U)
    ++n;
  return n;
#endif
}

inline unsigned BitWidth(uint64_t value) {
  return 64U - countLeadingZeros64(value);
}

inline unsigned Log2_64(uint64_t value) {
  return 63U - countLeadingZeros64(value);
}

inline unsigned Log2_32_Ceil(uint32_t value) {
  return 32U - countLeadingZeros32(value - 1U);
}

inline unsigned Log2_64_Ceil(uint64_t value) {
  return 64U - countLeadingZeros64(value - 1ULL);
}

inline uint64_t doubleToBits(double value) {
  uint64_t bits = 0;
  std::memcpy(&bits, &value, sizeof(bits));
  return bits;
}

inline double bitsToDouble(uint64_t bits) {
  double value = 0.0;
  std::memcpy(&value, &bits, sizeof(value));
  return value;
}

inline uint32_t floatToBits(float value) {
  uint32_t bits = 0;
  std::memcpy(&bits, &value, sizeof(bits));
  return bits;
}

inline float bitsToFloat(uint32_t bits) {
  float value = 0.0F;
  std::memcpy(&value, &bits, sizeof(value));
  return value;
}

namespace detail {

inline unsigned decodeRadixChar(char ch) {
  if (ch >= '0' && ch <= '9')
    return static_cast<unsigned>(ch - '0');
  if (ch >= 'a' && ch <= 'z')
    return static_cast<unsigned>(ch - 'a') + 10U;
  if (ch >= 'A' && ch <= 'Z')
    return static_cast<unsigned>(ch - 'A') + 10U;
  return 255U;
}

inline char encodeRadixDigit(unsigned digit, bool upperCase) {
  if (digit < 10U)
    return static_cast<char>('0' + digit);
  char base = upperCase ? 'A' : 'a';
  return static_cast<char>(base + (digit - 10U));
}

inline const char *cLiteralPrefix(unsigned radix) {

  if (radix == 16U)
    return "0x";
  if (radix == 2U)
    return "0b";
  return "0";
}

inline void mul64To128(uint64_t a, uint64_t b, uint64_t &loOut,
                       uint64_t &hiOut) {
  uint64_t aLo = a & 0xFFFFFFFFULL;
  uint64_t aHi = a >> 32U;
  uint64_t bLo = b & 0xFFFFFFFFULL;
  uint64_t bHi = b >> 32U;

  uint64_t p0 = aLo * bLo;
  uint64_t p1 = aLo * bHi;
  uint64_t p2 = aHi * bLo;
  uint64_t p3 = aHi * bHi;

  uint64_t mid = (p0 >> 32U) + (p1 & 0xFFFFFFFFULL) + (p2 & 0xFFFFFFFFULL);
  loOut = (p0 & 0xFFFFFFFFULL) | (mid << 32U);
  hiOut = p3 + (p1 >> 32U) + (p2 >> 32U) + (mid >> 32U);
}

} // namespace detail

/// Pure C++17 arbitrary-precision two's-complement bit-vector integer matching
/// llvm::APInt semantics across all bit widths (including 0-bit and >64-bit).
class APInt {
public:
  static constexpr unsigned kBitsPerWord = 64U;
  static constexpr unsigned kInlineWords = 4U;

  APInt() = default;

  APInt(unsigned numBits, uint64_t val, bool isSigned = false)
      : bitWidth_(numBits) {
    uint64_t fill =
        (isSigned && static_cast<int64_t>(val) < 0) ? ~uint64_t{0} : uint64_t{0};
    initStorage(fill);
    if (bitWidth_ > 0)
      rawWords()[0] = val;
    clearUnusedBits();
  }

  APInt(unsigned numBits, std::string_view str, uint8_t radix)
      : bitWidth_(numBits) {
    initStorage(0);
    parseFromString(str, radix);
  }

  static APInt getZero(unsigned numBits) { return APInt(numBits, 0); }

  static APInt getAllOnes(unsigned numBits) {
    APInt res(numBits, 0);
    res.setAllBits();
    return res;
  }

  static APInt doubleToBits(double value) {
    return APInt(64U, compat::doubleToBits(value));
  }

  static APInt floatToBits(float value) {
    return APInt(32U, compat::floatToBits(value));
  }

  unsigned getBitWidth() const { return bitWidth_; }

  bool operator[](unsigned bitPosition) const {
    if (bitPosition >= bitWidth_)
      return false;
    return ((rawWords()[bitPosition / kBitsPerWord] >>
             (bitPosition % kBitsPerWord)) &
            uint64_t{1}) != 0;
  }

  void setBit(unsigned bitPosition) {
    if (bitPosition < bitWidth_) {
      rawWords()[bitPosition / kBitsPerWord] |=
          (uint64_t{1} << (bitPosition % kBitsPerWord));
    }
  }

  void clearBit(unsigned bitPosition) {
    if (bitPosition < bitWidth_) {
      rawWords()[bitPosition / kBitsPerWord] &=
          ~(uint64_t{1} << (bitPosition % kBitsPerWord));
    }
  }

  void setAllBits() {
    uint64_t *w = rawWords();
    unsigned nw = getNumWords();
    for (unsigned i = 0; i < nw; ++i)
      w[i] = ~uint64_t{0};
    clearUnusedBits();
  }

  void flipAllBits() {
    uint64_t *w = rawWords();
    unsigned nw = getNumWords();
    for (unsigned i = 0; i < nw; ++i)
      w[i] = ~w[i];
    clearUnusedBits();
  }

  bool isZero() const {
    if (bitWidth_ == 0)
      return true;
    const uint64_t *w = rawWords();
    unsigned nw = getNumWords();
    for (unsigned i = 0; i < nw; ++i) {
      if (w[i] != 0)
        return false;
    }
    return true;
  }

  bool isNegative() const { return bitWidth_ > 0 && (*this)[bitWidth_ - 1U]; }

  bool isNonNegative() const { return !isNegative(); }

  bool isStrictlyPositive() const { return isNonNegative() && !isZero(); }

  bool isAllOnes() const {
    if (bitWidth_ == 0)
      return true;
    const uint64_t *w = rawWords();
    unsigned nw = getNumWords();
    for (unsigned i = 0; i + 1U < nw; ++i) {
      if (w[i] != ~uint64_t{0})
        return false;
    }
    return w[nw - 1U] == topWordMask();
  }

  unsigned countLeadingZeros() const {
    if (bitWidth_ == 0)
      return 0;
    const uint64_t *w = rawWords();
    unsigned nw = getNumWords();
    unsigned unusedTop = (nw * kBitsPerWord) - bitWidth_;
    uint64_t top = w[nw - 1U];
    if (top != 0)
      return countLeadingZeros64(top) - unusedTop;
    unsigned count = kBitsPerWord - unusedTop;
    for (unsigned idx = nw - 1U; idx > 0; --idx) {
      uint64_t cur = w[idx - 1U];
      if (cur != 0)
        return count + countLeadingZeros64(cur);
      count += kBitsPerWord;
    }
    return count;
  }

  unsigned countLeadingOnes() const {
    if (bitWidth_ == 0)
      return 0;
    return (~(*this)).countLeadingZeros();
  }

  unsigned getNumSignBits() const {
    if (bitWidth_ == 0)
      return 0;
    return isNegative() ? countLeadingOnes() : countLeadingZeros();
  }

  unsigned getActiveBits() const { return bitWidth_ - countLeadingZeros(); }

  unsigned getSignificantBits() const {
    return bitWidth_ - getNumSignBits() + 1U;
  }

  uint64_t getZExtValue() const {
    return bitWidth_ == 0 ? uint64_t{0} : rawWords()[0];
  }

  int64_t getSExtValue() const {
    if (bitWidth_ == 0)
      return 0;
    uint64_t v = rawWords()[0];
    if (bitWidth_ < kBitsPerWord) {
      uint64_t signBit = uint64_t{1} << (bitWidth_ - 1U);
      v = (v ^ signBit) - signBit;
    }
    int64_t out = 0;
    std::memcpy(&out, &v, sizeof(out));
    return out;
  }

  double bitsToDouble() const { return compat::bitsToDouble(getZExtValue()); }

  float bitsToFloat() const {
    return compat::bitsToFloat(static_cast<uint32_t>(getZExtValue()));
  }

  double roundToDouble(bool isSigned) const {
    if (isZero())
      return 0.0;
    bool neg = isSigned && isNegative();
    APInt mag = neg ? -(*this) : *this;
    unsigned ab = mag.getActiveBits();
    if (ab <= kBitsPerWord) {
      auto d = static_cast<double>(mag.getZExtValue());
      return neg ? -d : d;
    }
    if (ab > 1024U) {
      double inf = std::numeric_limits<double>::infinity();
      return neg ? -inf : inf;
    }
    uint64_t sig = mag.extractBits(53U, ab - 53U).getZExtValue();
    bool guard = mag[ab - 54U];
    bool sticky = !mag.trunc(ab - 54U).isZero();
    if (guard && (sticky || ((sig & uint64_t{1}) != 0)))
      ++sig;
    double res = std::ldexp(static_cast<double>(sig), static_cast<int>(ab - 53U));
    return neg ? -res : res;
  }

  double roundToDouble() const { return roundToDouble(false); }

  double signedRoundToDouble() const { return roundToDouble(true); }

  APInt trunc(unsigned width) const {
    APInt res(width, 0);
    if (width == 0 || bitWidth_ == 0)
      return res;
    unsigned copyWords = std::min(getNumWords(), res.getNumWords());
    std::memcpy(res.rawWords(), rawWords(), copyWords * sizeof(uint64_t));
    res.clearUnusedBits();
    return res;
  }

  APInt zext(unsigned width) const {
    APInt res(width, 0);
    if (width == 0 || bitWidth_ == 0)
      return res;
    unsigned copyWords = std::min(getNumWords(), res.getNumWords());
    std::memcpy(res.rawWords(), rawWords(), copyWords * sizeof(uint64_t));
    res.clearUnusedBits();
    return res;
  }

  APInt sext(unsigned width) const {
    APInt res = zext(width);
    if (!isNegative() || width <= bitWidth_)
      return res;
    uint64_t *dst = res.rawWords();
    unsigned startWord = bitWidth_ / kBitsPerWord;
    unsigned startBit = bitWidth_ % kBitsPerWord;
    if (startBit != 0) {
      dst[startWord] |= (~uint64_t{0} << startBit);
      ++startWord;
    }
    unsigned dstWords = res.getNumWords();
    for (unsigned i = startWord; i < dstWords; ++i)
      dst[i] = ~uint64_t{0};
    res.clearUnusedBits();
    return res;
  }

  APInt zextOrTrunc(unsigned width) const {
    if (width == bitWidth_)
      return *this;
    return width < bitWidth_ ? trunc(width) : zext(width);
  }

  APInt sextOrTrunc(unsigned width) const {
    if (width == bitWidth_)
      return *this;
    return width < bitWidth_ ? trunc(width) : sext(width);
  }

  APInt extractBits(unsigned numBits, unsigned bitPosition) const {
    APInt res(numBits, 0);
    if (numBits == 0 || bitPosition >= bitWidth_)
      return res;
    unsigned wordOff = bitPosition / kBitsPerWord;
    unsigned bitOff = bitPosition % kBitsPerWord;
    const uint64_t *src = rawWords();
    uint64_t *dst = res.rawWords();
    unsigned srcWords = getNumWords();
    unsigned dstWords = res.getNumWords();
    for (unsigned i = 0; i < dstWords && (wordOff + i) < srcWords; ++i) {
      uint64_t lo = src[wordOff + i] >> bitOff;
      uint64_t hi = 0;
      if (bitOff != 0 && (wordOff + i + 1U) < srcWords)
        hi = src[wordOff + i + 1U] << (kBitsPerWord - bitOff);
      dst[i] = lo | hi;
    }
    res.clearUnusedBits();
    return res;
  }

  void insertBits(const APInt &subBits, unsigned bitPosition) {
    unsigned n = subBits.getBitWidth();
    for (unsigned i = 0; i < n && (bitPosition + i) < bitWidth_; ++i) {
      if (subBits[i])
        setBit(bitPosition + i);
      else
        clearBit(bitPosition + i);
    }
    clearUnusedBits();
  }

  APInt operator~() const {
    APInt res(*this);
    res.flipAllBits();
    return res;
  }

  APInt &operator&=(const APInt &rhs) {
    uint64_t *dst = rawWords();
    const uint64_t *src = rhs.rawWords();
    unsigned nw = std::min(getNumWords(), rhs.getNumWords());
    for (unsigned i = 0; i < nw; ++i)
      dst[i] &= src[i];
    for (unsigned i = nw; i < getNumWords(); ++i)
      dst[i] = 0;
    clearUnusedBits();
    return *this;
  }

  APInt &operator&=(uint64_t rhs) {
    uint64_t *dst = rawWords();
    dst[0] &= rhs;
    for (unsigned i = 1; i < getNumWords(); ++i)
      dst[i] = 0;
    clearUnusedBits();
    return *this;
  }

  APInt &operator|=(const APInt &rhs) {
    uint64_t *dst = rawWords();
    const uint64_t *src = rhs.rawWords();
    unsigned nw = std::min(getNumWords(), rhs.getNumWords());
    for (unsigned i = 0; i < nw; ++i)
      dst[i] |= src[i];
    clearUnusedBits();
    return *this;
  }

  APInt &operator|=(uint64_t rhs) {
    if (bitWidth_ > 0)
      rawWords()[0] |= rhs;
    clearUnusedBits();
    return *this;
  }

  APInt &operator^=(const APInt &rhs) {
    uint64_t *dst = rawWords();
    const uint64_t *src = rhs.rawWords();
    unsigned nw = std::min(getNumWords(), rhs.getNumWords());
    for (unsigned i = 0; i < nw; ++i)
      dst[i] ^= src[i];
    clearUnusedBits();
    return *this;
  }

  APInt &operator^=(uint64_t rhs) {
    if (bitWidth_ > 0)
      rawWords()[0] ^= rhs;
    clearUnusedBits();
    return *this;
  }

  APInt operator&(const APInt &rhs) const {
    APInt res(*this);
    res &= rhs;
    return res;
  }

  APInt operator&(uint64_t rhs) const {
    APInt res(*this);
    res &= rhs;
    return res;
  }

  APInt operator|(const APInt &rhs) const {
    APInt res(*this);
    res |= rhs;
    return res;
  }

  APInt operator|(uint64_t rhs) const {
    APInt res(*this);
    res |= rhs;
    return res;
  }

  APInt operator^(const APInt &rhs) const {
    APInt res(*this);
    res ^= rhs;
    return res;
  }

  APInt operator^(uint64_t rhs) const {
    APInt res(*this);
    res ^= rhs;
    return res;
  }

  APInt shl(unsigned shiftAmt) const {
    APInt res(bitWidth_, 0);
    if (bitWidth_ == 0 || shiftAmt >= bitWidth_)
      return res;
    if (shiftAmt == 0)
      return *this;
    unsigned wordShift = shiftAmt / kBitsPerWord;
    unsigned bitShift = shiftAmt % kBitsPerWord;
    const uint64_t *src = rawWords();
    uint64_t *dst = res.rawWords();
    unsigned nw = getNumWords();
    for (unsigned i = wordShift; i < nw; ++i) {
      uint64_t v = src[i - wordShift] << bitShift;
      if (bitShift != 0 && i > wordShift)
        v |= (src[i - wordShift - 1U] >> (kBitsPerWord - bitShift));
      dst[i] = v;
    }
    res.clearUnusedBits();
    return res;
  }

  APInt shl(const APInt &shiftAmt) const {
    if (shiftAmt.uge(bitWidth_))
      return APInt(bitWidth_, 0);
    return shl(static_cast<unsigned>(shiftAmt.getZExtValue()));
  }

  APInt lshr(unsigned shiftAmt) const {
    if (bitWidth_ == 0 || shiftAmt >= bitWidth_)
      return APInt(bitWidth_, 0);
    if (shiftAmt == 0)
      return *this;
    return extractBits(bitWidth_ - shiftAmt, shiftAmt).zext(bitWidth_);
  }

  APInt lshr(const APInt &shiftAmt) const {
    if (shiftAmt.uge(bitWidth_))
      return APInt(bitWidth_, 0);
    return lshr(static_cast<unsigned>(shiftAmt.getZExtValue()));
  }

  APInt ashr(unsigned shiftAmt) const {
    if (bitWidth_ == 0)
      return *this;
    bool neg = isNegative();
    if (shiftAmt >= bitWidth_)
      return neg ? getAllOnes(bitWidth_) : APInt(bitWidth_, 0);
    if (shiftAmt == 0)
      return *this;
    APInt shifted = extractBits(bitWidth_ - shiftAmt, shiftAmt);
    return neg ? shifted.sext(bitWidth_) : shifted.zext(bitWidth_);
  }

  APInt ashr(const APInt &shiftAmt) const {
    if (shiftAmt.uge(bitWidth_))
      return isNegative() ? getAllOnes(bitWidth_) : APInt(bitWidth_, 0);
    return ashr(static_cast<unsigned>(shiftAmt.getZExtValue()));
  }

  APInt operator<<(unsigned shiftAmt) const { return shl(shiftAmt); }

  APInt &operator<<=(unsigned shiftAmt) {
    *this = shl(shiftAmt);
    return *this;
  }

  APInt &operator+=(const APInt &rhs) {
    if (bitWidth_ == 0)
      return *this;
    uint64_t *dst = rawWords();
    const uint64_t *src = rhs.rawWords();
    unsigned nw = getNumWords();
    unsigned rnw = rhs.getNumWords();
    uint64_t carry = 0;
    for (unsigned i = 0; i < nw; ++i) {
      uint64_t a = dst[i];
      uint64_t b = (i < rnw) ? src[i] : uint64_t{0};
      uint64_t sum1 = a + b;
      uint64_t c1 = (sum1 < a) ? uint64_t{1} : uint64_t{0};
      uint64_t sum2 = sum1 + carry;
      uint64_t c2 = (sum2 < sum1) ? uint64_t{1} : uint64_t{0};
      dst[i] = sum2;
      carry = c1 + c2;
    }
    clearUnusedBits();
    return *this;
  }

  APInt &operator+=(uint64_t rhs) {
    if (bitWidth_ == 0 || rhs == 0)
      return *this;
    uint64_t *dst = rawWords();
    unsigned nw = getNumWords();
    uint64_t carry = rhs;
    for (unsigned i = 0; i < nw && carry != 0; ++i) {
      uint64_t prev = dst[i];
      dst[i] = prev + carry;
      carry = (dst[i] < prev) ? uint64_t{1} : uint64_t{0};
    }
    clearUnusedBits();
    return *this;
  }

  APInt &operator-=(const APInt &rhs) {
    if (bitWidth_ == 0)
      return *this;
    uint64_t *dst = rawWords();
    const uint64_t *src = rhs.rawWords();
    unsigned nw = getNumWords();
    unsigned rnw = rhs.getNumWords();
    uint64_t borrow = 0;
    for (unsigned i = 0; i < nw; ++i) {
      uint64_t a = dst[i];
      uint64_t b = (i < rnw) ? src[i] : uint64_t{0};
      uint64_t diff1 = a - b;
      uint64_t b1 = (a < b) ? uint64_t{1} : uint64_t{0};
      uint64_t diff2 = diff1 - borrow;
      uint64_t b2 = (diff1 < borrow) ? uint64_t{1} : uint64_t{0};
      dst[i] = diff2;
      borrow = b1 + b2;
    }
    clearUnusedBits();
    return *this;
  }

  APInt &operator-=(uint64_t rhs) {
    if (bitWidth_ == 0 || rhs == 0)
      return *this;
    uint64_t *dst = rawWords();
    unsigned nw = getNumWords();
    uint64_t borrow = rhs;
    for (unsigned i = 0; i < nw && borrow != 0; ++i) {
      uint64_t prev = dst[i];
      dst[i] = prev - borrow;
      borrow = (prev < borrow) ? uint64_t{1} : uint64_t{0};
    }
    clearUnusedBits();
    return *this;
  }

  APInt operator-() const {
    if (bitWidth_ == 0)
      return *this;
    APInt res = ~(*this);
    res += uint64_t{1};
    return res;
  }

  APInt &operator++() {
    *this += uint64_t{1};
    return *this;
  }

  APInt &operator--() {
    *this -= uint64_t{1};
    return *this;
  }

  APInt operator+(const APInt &rhs) const {
    APInt res(*this);
    res += rhs;
    return res;
  }

  APInt operator+(uint64_t rhs) const {
    APInt res(*this);
    res += rhs;
    return res;
  }

  APInt operator-(const APInt &rhs) const {
    APInt res(*this);
    res -= rhs;
    return res;
  }

  APInt operator-(uint64_t rhs) const {
    APInt res(*this);
    res -= rhs;
    return res;
  }

  APInt operator*(const APInt &rhs) const {
    APInt res(bitWidth_, 0);
    if (bitWidth_ == 0 || isZero() || rhs.isZero())
      return res;
    const uint64_t *a = rawWords();
    const uint64_t *b = rhs.rawWords();
    uint64_t *dst = res.rawWords();
    unsigned nw = getNumWords();
    unsigned rnw = rhs.getNumWords();
    for (unsigned i = 0; i < nw; ++i) {
      if (a[i] == 0)
        continue;
      multiplyAccumulateRow(a[i], b, rnw, dst + i, nw - i);
    }
    res.clearUnusedBits();
    return res;
  }

  APInt operator*(uint64_t rhs) const {
    APInt res(bitWidth_, 0);
    if (bitWidth_ == 0 || rhs == 0 || isZero())
      return res;
    multiplyAccumulateRow(rhs, rawWords(), getNumWords(), res.rawWords(),
                          res.getNumWords());
    res.clearUnusedBits();
    return res;
  }

  APInt &operator*=(const APInt &rhs) {
    *this = *this * rhs;
    return *this;
  }

  APInt &operator*=(uint64_t rhs) {
    *this = *this * rhs;
    return *this;
  }

  static void udivrem(const APInt &lhs, const APInt &rhs, APInt &quotient,
                      APInt &remainder) {
    unsigned w = lhs.getBitWidth();
    quotient = APInt(w, 0);
    remainder = APInt(w, 0);
    if (w == 0 || rhs.isZero() || lhs.isZero())
      return;
    if (lhs.ult(rhs)) {
      remainder = lhs;
      return;
    }
    if (lhs.getActiveBits() <= kBitsPerWord &&
        rhs.getActiveBits() <= kBitsPerWord) {
      uint64_t lv = lhs.getZExtValue();
      uint64_t rv = rhs.getZExtValue();
      if (rv == 0)
        return;
      quotient = APInt(w, lv / rv);
      remainder = APInt(w, lv % rv);
      return;
    }
    unsigned ab = lhs.getActiveBits();
    for (unsigned step = ab; step > 0; --step) {
      unsigned bitIdx = step - 1U;
      remainder <<= 1U;
      if (lhs[bitIdx])
        remainder.setBit(0);
      if (remainder.uge(rhs)) {
        remainder -= rhs;
        quotient.setBit(bitIdx);
      }
    }
  }

  APInt udiv(const APInt &rhs) const {
    APInt q;
    APInt r;
    udivrem(*this, rhs, q, r);
    return q;
  }

  APInt urem(const APInt &rhs) const {
    APInt q;
    APInt r;
    udivrem(*this, rhs, q, r);
    return r;
  }

  APInt sdiv(const APInt &rhs) const {
    bool lhsNeg = isNegative();
    bool rhsNeg = rhs.isNegative();
    APInt absLhs = lhsNeg ? -(*this) : *this;
    APInt absRhs = rhsNeg ? -rhs : rhs;
    APInt q = absLhs.udiv(absRhs);
    return (lhsNeg != rhsNeg) ? -q : q;
  }

  APInt srem(const APInt &rhs) const {
    bool lhsNeg = isNegative();
    bool rhsNeg = rhs.isNegative();
    APInt absLhs = lhsNeg ? -(*this) : *this;
    APInt absRhs = rhsNeg ? -rhs : rhs;
    APInt r = absLhs.urem(absRhs);
    return lhsNeg ? -r : r;
  }

  bool operator==(const APInt &rhs) const {
    if (bitWidth_ != rhs.bitWidth_)
      return false;
    if (bitWidth_ == 0)
      return true;
    const uint64_t *a = rawWords();
    const uint64_t *b = rhs.rawWords();
    unsigned nw = getNumWords();
    for (unsigned i = 0; i < nw; ++i) {
      if (a[i] != b[i])
        return false;
    }
    return true;
  }

  bool operator!=(const APInt &rhs) const { return !(*this == rhs); }

  bool operator==(uint64_t rhs) const {
    return getActiveBits() <= kBitsPerWord && getZExtValue() == rhs;
  }

  bool operator!=(uint64_t rhs) const { return !(*this == rhs); }

  bool ult(const APInt &rhs) const { return compareUnsigned(rhs) < 0; }
  bool ule(const APInt &rhs) const { return compareUnsigned(rhs) <= 0; }
  bool ugt(const APInt &rhs) const { return compareUnsigned(rhs) > 0; }
  bool uge(const APInt &rhs) const { return compareUnsigned(rhs) >= 0; }

  bool ult(uint64_t rhs) const {
    return getActiveBits() <= kBitsPerWord && getZExtValue() < rhs;
  }

  bool ugt(uint64_t rhs) const {
    return getActiveBits() > kBitsPerWord || getZExtValue() > rhs;
  }

  bool ule(uint64_t rhs) const { return !ugt(rhs); }
  bool uge(uint64_t rhs) const { return !ult(rhs); }

  bool slt(const APInt &rhs) const { return compareSigned(rhs) < 0; }
  bool sle(const APInt &rhs) const { return compareSigned(rhs) <= 0; }
  bool sgt(const APInt &rhs) const { return compareSigned(rhs) > 0; }
  bool sge(const APInt &rhs) const { return compareSigned(rhs) >= 0; }

  bool slt(int64_t rhs) const {
    if (getSignificantBits() > kBitsPerWord)
      return isNegative();
    return getSExtValue() < rhs;
  }

  bool sgt(int64_t rhs) const {
    if (getSignificantBits() > kBitsPerWord)
      return !isNegative();
    return getSExtValue() > rhs;
  }

  bool sle(int64_t rhs) const { return !sgt(rhs); }
  bool sge(int64_t rhs) const { return !slt(rhs); }

  std::string toString(unsigned radix, bool isSigned,
                       bool upperCase = true) const {
    if (isZero())
      return "0";
    bool neg = isSigned && isNegative();
    APInt mag = neg ? -(*this) : *this;
    std::string revDigits = mag.formatUnsignedReversed(radix, upperCase);
    if (neg)
      revDigits.push_back('-');
    std::reverse(revDigits.begin(), revDigits.end());
    return revDigits;
  }

  template <typename StrT>
  void toString(StrT &out, unsigned radix, bool isSigned,
                bool formatAsCLiteral = false, bool upperCase = true) const {
    std::string formatted = toString(radix, isSigned, upperCase);
    if (formatAsCLiteral && (radix == 2U || radix == 8U || radix == 16U)) {
      const char *prefix = detail::cLiteralPrefix(radix);
      if (!formatted.empty() && formatted[0] == '-')
        formatted.insert(1U, prefix);
      else
        formatted.insert(0U, prefix);
    }
    out.append(formatted.begin(), formatted.end());
  }

private:
  std::array<uint64_t, kInlineWords> inlineWords_{};
  std::vector<uint64_t> heapWords_;
  unsigned bitWidth_ = 1U;

  static constexpr unsigned wordsForBits(unsigned bits) {
    return bits == 0 ? 1U : (bits + kBitsPerWord - 1U) / kBitsPerWord;
  }

  unsigned getNumWords() const { return wordsForBits(bitWidth_); }

  bool isInline() const { return getNumWords() <= kInlineWords; }

  uint64_t *rawWords() {
    return isInline() ? inlineWords_.data() : heapWords_.data();
  }

  const uint64_t *rawWords() const {
    return isInline() ? inlineWords_.data() : heapWords_.data();
  }

  uint64_t topWordMask() const {
    if (bitWidth_ == 0)
      return 0;
    unsigned rem = bitWidth_ % kBitsPerWord;
    return rem == 0 ? ~uint64_t{0} : ((uint64_t{1} << rem) - 1U);
  }

  void initStorage(uint64_t fill) {
    unsigned nw = getNumWords();
    if (nw <= kInlineWords) {
      inlineWords_.fill(fill);
      heapWords_.clear();
    } else {
      inlineWords_.fill(0);
      heapWords_.assign(nw, fill);
    }
  }

  void clearUnusedBits() {
    if (bitWidth_ == 0) {
      inlineWords_[0] = 0;
      return;
    }
    rawWords()[getNumWords() - 1U] &= topWordMask();
  }

  static void multiplyAccumulateRow(uint64_t factor, const uint64_t *row,
                                    unsigned rowWords, uint64_t *dstSlice,
                                    unsigned maxWords) {
    uint64_t carry = 0;
    for (unsigned j = 0; j < rowWords && j < maxWords; ++j) {
      uint64_t lo = 0;
      uint64_t hi = 0;
      detail::mul64To128(factor, row[j], lo, hi);
      uint64_t s1 = dstSlice[j] + lo;
      uint64_t c1 = (s1 < dstSlice[j]) ? uint64_t{1} : uint64_t{0};
      uint64_t s2 = s1 + carry;
      uint64_t c2 = (s2 < s1) ? uint64_t{1} : uint64_t{0};
      dstSlice[j] = s2;
      carry = hi + c1 + c2;
    }
    if (carry != 0 && rowWords < maxWords)
      dstSlice[rowWords] += carry;
  }

  void parseFromString(std::string_view str, uint8_t radix) {
    if (bitWidth_ == 0 || str.empty() || radix < 2U || radix > 36U)
      return;
    bool isNeg = false;
    size_t pos = 0;
    if (str[0] == '-') {
      isNeg = true;
      pos = 1;
    } else if (str[0] == '+') {
      pos = 1;
    }
    for (; pos < str.size(); ++pos) {
      unsigned digit = detail::decodeRadixChar(str[pos]);
      if (digit >= radix)
        break;
      *this *= static_cast<uint64_t>(radix);
      *this += static_cast<uint64_t>(digit);
    }
    if (isNeg)
      *this = -(*this);
  }

  int compareUnsigned(const APInt &rhs) const {
    unsigned maxWords = std::max(getNumWords(), rhs.getNumWords());
    const uint64_t *a = rawWords();
    const uint64_t *b = rhs.rawWords();
    for (unsigned idx = maxWords; idx > 0; --idx) {
      unsigned i = idx - 1U;
      uint64_t av = (i < getNumWords()) ? a[i] : uint64_t{0};
      uint64_t bv = (i < rhs.getNumWords()) ? b[i] : uint64_t{0};
      if (av < bv)
        return -1;
      if (av > bv)
        return 1;
    }
    return 0;
  }

  int compareSigned(const APInt &rhs) const {
    bool aNeg = isNegative();
    bool bNeg = rhs.isNegative();
    if (aNeg != bNeg)
      return aNeg ? -1 : 1;
    return compareUnsigned(rhs);
  }

  std::string formatPowerOfTwoReversed(unsigned bitsPerDigit,
                                       bool upperCase) const {
    unsigned ab = getActiveBits();
    std::string out;
    out.reserve((ab + bitsPerDigit - 1U) / bitsPerDigit);
    for (unsigned pos = 0; pos < ab; pos += bitsPerDigit) {
      unsigned chunk = std::min(bitsPerDigit, ab - pos);
      auto digit =
          static_cast<unsigned>(extractBits(chunk, pos).getZExtValue());
      out.push_back(detail::encodeRadixDigit(digit, upperCase));
    }
    return out;
  }

  std::string formatGeneralRadixReversed(unsigned radix, bool upperCase) const {
    std::string out;
    if (getActiveBits() <= kBitsPerWord) {
      uint64_t v = getZExtValue();
      while (v != 0) {
        auto rem = static_cast<unsigned>(v % radix);
        out.push_back(detail::encodeRadixDigit(rem, upperCase));
        v /= radix;
      }
      return out;
    }
    APInt cur(*this);
    APInt rad(bitWidth_, radix);
    while (!cur.isZero()) {
      APInt q;
      APInt r;
      udivrem(cur, rad, q, r);
      auto rem = static_cast<unsigned>(r.getZExtValue());
      out.push_back(detail::encodeRadixDigit(rem, upperCase));
      cur = std::move(q);
    }
    return out;
  }

  std::string formatUnsignedReversed(unsigned radix, bool upperCase) const {
    if (radix == 2U)
      return formatPowerOfTwoReversed(1U, upperCase);
    if (radix == 8U)
      return formatPowerOfTwoReversed(3U, upperCase);
    if (radix == 16U)
      return formatPowerOfTwoReversed(4U, upperCase);
    return formatGeneralRadixReversed(radix, upperCase);
  }
};

} // namespace nsx::fe::compat

#endif // NSX_FRONTEND_APINTCOMPAT_H
