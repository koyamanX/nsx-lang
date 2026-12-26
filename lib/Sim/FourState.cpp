// SPDX-License-Identifier: Apache-2.0
#include "nsx/Sim/FourState.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace nsx::sim {

namespace {

int decodeHexDigit(char c) {
  if (c >= '0' && c <= '9')
    return c - '0';
  if (c >= 'a' && c <= 'f')
    return 10 + (c - 'a');
  if (c >= 'A' && c <= 'F')
    return 10 + (c - 'A');
  return -1;
}

std::vector<bool> parseHexBitPlane(std::string_view hexStr, unsigned width) {
  std::vector<bool> plane(width, false);
  unsigned bitPos = 0;
  for (size_t i = hexStr.size(); i > 0 && bitPos < width; --i) {
    char c = hexStr[i - 1];
    if (c == '_')
      continue;
    int nib = std::max(decodeHexDigit(c), 0);
    for (unsigned k = 0; k < 4U && bitPos < width; ++k, ++bitPos)
      plane[bitPos] = (((nib >> k) & 1) != 0);
  }
  return plane;
}

std::string applyFieldPadding(const std::string &core, int fieldWidth,
                              bool zeroPad) {
  if (fieldWidth <= 0 || static_cast<int>(core.size()) >= fieldWidth)
    return core;
  char padCh = zeroPad ? '0' : ' ';
  return std::string(static_cast<size_t>(fieldWidth) - core.size(), padCh) +
         core;
}

std::string formatDecimalBits(const std::vector<Bit4> &bits) {
  std::vector<uint32_t> chunks;
  uint32_t cur = 0;
  unsigned shift = 0;
  for (Bit4 b : bits) {
    if (b == Bit4::B1)
      cur |= (1U << shift);
    ++shift;
    if (shift == 16U) {
      chunks.push_back(cur);
      cur = 0;
      shift = 0;
    }
  }
  if (shift > 0U || chunks.empty())
    chunks.push_back(cur);
  while (chunks.size() > 1U && chunks.back() == 0U)
    chunks.pop_back();
  if (chunks.size() == 1U && chunks[0] == 0U)
    return "0";

  std::string digits;
  while (chunks.size() != 1U || chunks[0] != 0U) {
    uint64_t rem = 0;
    for (size_t i = chunks.size(); i > 0; --i) {
      uint64_t acc = (rem << 16U) | chunks[i - 1];
      chunks[i - 1] = static_cast<uint32_t>(acc / 10ULL);
      rem = acc % 10ULL;
    }
    digits.push_back(static_cast<char>('0' + rem));
    while (chunks.size() > 1U && chunks.back() == 0U)
      chunks.pop_back();
  }
  std::reverse(digits.begin(), digits.end());
  return digits;
}

std::string formatOctalBits(const std::vector<Bit4> &bits) {
  std::string out;
  for (size_t i = 0; i < bits.size(); i += 3U) {
    unsigned val = 0;
    for (size_t k = 0; k < 3U && (i + k) < bits.size(); ++k) {
      if (bits[i + k] == Bit4::B1)
        val |= (1U << k);
    }
    out.push_back(static_cast<char>('0' + val));
  }
  while (out.size() > 1U && out.back() == '0')
    out.pop_back();
  std::reverse(out.begin(), out.end());
  return out.empty() ? "0" : out;
}

std::string formatAsciiString(const std::vector<Bit4> &bits) {
  size_t nbytes = (bits.size() + 7U) / 8U;
  std::string out;
  for (size_t idx = nbytes; idx > 0; --idx) {
    size_t base = (idx - 1U) * 8U;
    unsigned byteVal = 0;
    for (size_t k = 0; k < 8U && (base + k) < bits.size(); ++k) {
      if (bits[base + k] == Bit4::B1)
        byteVal |= (1U << k);
    }
    if (byteVal != 0U)
      out.push_back(static_cast<char>(byteVal));
  }
  return out;
}

Vec4 rippleAddSub(const Vec4 &aw, const Vec4 &bw, unsigned w, bool subtract) {
  std::vector<Bit4> res(w, Bit4::B0);
  bool carry = subtract;
  for (unsigned i = 0; i < w; ++i) {
    bool ba = (aw.bit(i) == Bit4::B1);
    bool bbRaw = (bw.bit(i) == Bit4::B1);
    bool bb = subtract ? !bbRaw : bbRaw;
    bool sum = ((ba != bb) != carry);
    carry = (ba && bb) || (carry && (ba != bb));
    res[i] = sum ? Bit4::B1 : Bit4::B0;
  }
  return Vec4(std::move(res));
}

bool parseDecimalToBits(unsigned targetWidth, std::string_view digits,
                        Vec4 &out) {
  if (digits.empty())
    return false;
  Vec4 acc = Vec4::allZero(std::max(1U, targetWidth));
  Vec4 ten = Vec4::fromUint64(std::max(4U, targetWidth), 10ULL);
  for (char c : digits) {
    if (c == '_')
      continue;
    if (c < '0' || c > '9')
      return false;
    Vec4 dig = Vec4::fromUint64(std::max(4U, targetWidth),
                                static_cast<uint64_t>(c - '0'));
    acc = Vec4::add(Vec4::mul(acc, ten, targetWidth), dig, targetWidth);
  }
  out = acc.resizeUnsigned(targetWidth);
  return true;
}

unsigned radixBitStep(char base) {
  switch (base) {
  case 'h':
  case 'H':
    return 4U;
  case 'o':
  case 'O':
    return 3U;
  case 'b':
  case 'B':
    return 1U;
  default:
    return 0U;
  }
}

int maxDigitForStep(unsigned step) {
  if (step == 4U)
    return 15;
  if (step == 3U)
    return 7;
  return 1;
}

bool appendRadixDigitBits(char c, unsigned step, std::vector<Bit4> &rawLsb,
                          Bit4 &lastTop) {
  if (c == 'x' || c == 'X' || c == '?') {
    rawLsb.insert(rawLsb.end(), step, Bit4::BX);
    lastTop = Bit4::BX;
    return true;
  }
  if (c == 'z' || c == 'Z') {
    rawLsb.insert(rawLsb.end(), step, Bit4::BZ);
    lastTop = Bit4::BZ;
    return true;
  }
  int dv = decodeHexDigit(c);
  if (dv < 0 || dv > maxDigitForStep(step))
    return false;
  for (unsigned k = 0; k < step; ++k)
    rawLsb.push_back(((dv >> k) & 1) != 0 ? Bit4::B1 : Bit4::B0);
  lastTop = Bit4::B0;
  return true;
}

bool parseRadixDigits(unsigned targetWidth, char base, std::string_view body,
                      Vec4 &out) {
  if (base == 'd' || base == 'D')
    return parseDecimalToBits(targetWidth, body, out);
  unsigned step = radixBitStep(base);
  if (step == 0U)
    return false;

  std::vector<Bit4> rawLsb;
  Bit4 lastTop = Bit4::B0;
  for (size_t i = body.size(); i > 0; --i) {
    char c = body[i - 1];
    if (c == '_')
      continue;
    if (!appendRadixDigitBits(c, step, rawLsb, lastTop))
      return false;
  }
  if (rawLsb.empty())
    return false;
  Bit4 pad = (lastTop == Bit4::BZ || lastTop == Bit4::BX) ? lastTop : Bit4::B0;
  std::vector<Bit4> sized(targetWidth, pad);
  for (unsigned i = 0; i < targetWidth && i < rawLsb.size(); ++i)
    sized[i] = rawLsb[i];
  out = Vec4(std::move(sized));
  return true;
}

} // namespace

Bit4 bit4Not(Bit4 b) {
  if (b == Bit4::B0)
    return Bit4::B1;
  if (b == Bit4::B1)
    return Bit4::B0;
  return Bit4::BX;
}

Bit4 bit4And(Bit4 a, Bit4 b) {
  if (a == Bit4::B0 || b == Bit4::B0)
    return Bit4::B0;
  if (a == Bit4::B1 && b == Bit4::B1)
    return Bit4::B1;
  return Bit4::BX;
}

Bit4 bit4Or(Bit4 a, Bit4 b) {
  if (a == Bit4::B1 || b == Bit4::B1)
    return Bit4::B1;
  if (a == Bit4::B0 && b == Bit4::B0)
    return Bit4::B0;
  return Bit4::BX;
}

Bit4 bit4Xor(Bit4 a, Bit4 b) {
  if ((a == Bit4::B0 || a == Bit4::B1) && (b == Bit4::B0 || b == Bit4::B1))
    return (a != b) ? Bit4::B1 : Bit4::B0;
  return Bit4::BX;
}

Bit4 bit4Resolve(Bit4 a, Bit4 b) {
  if (a == Bit4::BZ)
    return b;
  if (b == Bit4::BZ)
    return a;
  if (a == Bit4::B0 && b == Bit4::B0)
    return Bit4::B0;
  if (a == Bit4::B1 && b == Bit4::B1)
    return Bit4::B1;
  return Bit4::BX;
}

char bit4ToChar(Bit4 b) {
  switch (b) {
  case Bit4::B0:
    return '0';
  case Bit4::B1:
    return '1';
  case Bit4::BX:
    return 'x';
  case Bit4::BZ:
    return 'z';
  }
  return 'x';
}

Vec4::Vec4() : bits_(1U, Bit4::B0) {}

Vec4::Vec4(std::vector<Bit4> lsbBits) : bits_(std::move(lsbBits)) {
  if (bits_.empty())
    bits_.push_back(Bit4::B0);
}

Vec4 Vec4::allZero(unsigned width) {
  return Vec4(std::vector<Bit4>(std::max(1U, width), Bit4::B0));
}

Vec4 Vec4::allOne(unsigned width) {
  return Vec4(std::vector<Bit4>(std::max(1U, width), Bit4::B1));
}

Vec4 Vec4::allX(unsigned width) {
  return Vec4(std::vector<Bit4>(std::max(1U, width), Bit4::BX));
}

Vec4 Vec4::allZ(unsigned width) {
  return Vec4(std::vector<Bit4>(std::max(1U, width), Bit4::BZ));
}

Vec4 Vec4::fromBool(bool b) {
  return Vec4(std::vector<Bit4>{b ? Bit4::B1 : Bit4::B0});
}

Vec4 Vec4::fromUint64(unsigned width, uint64_t val) {
  unsigned w = std::max(1U, width);
  std::vector<Bit4> out(w, Bit4::B0);
  for (unsigned i = 0; i < w && i < 64U; ++i)
    out[i] = (((val >> i) & 1ULL) != 0ULL) ? Bit4::B1 : Bit4::B0;
  return Vec4(std::move(out));
}

Vec4 Vec4::fromHexMasks(const HexMaskLiteral &lit) {
  unsigned w = std::max(1U, lit.width);
  auto valPlane = parseHexBitPlane(lit.valHex, w);
  std::vector<bool> zPlane = lit.hasZ ? parseHexBitPlane(lit.zMaskHex, w)
                                      : std::vector<bool>(w, false);
  std::vector<bool> xPlane = lit.hasX ? parseHexBitPlane(lit.xMaskHex, w)
                                      : std::vector<bool>(w, false);
  std::vector<Bit4> out(w, Bit4::B0);
  for (unsigned i = 0; i < w; ++i) {
    if (xPlane[i])
      out[i] = Bit4::BX;
    else if (zPlane[i])
      out[i] = Bit4::BZ;
    else
      out[i] = valPlane[i] ? Bit4::B1 : Bit4::B0;
  }
  return Vec4(std::move(out));
}

bool Vec4::parseLiteral(unsigned targetWidth, std::string_view text,
                        Vec4 &out) {
  unsigned w = std::max(1U, targetWidth);
  while (!text.empty() &&
         std::isspace(static_cast<unsigned char>(text.front())) != 0)
    text.remove_prefix(1);
  while (!text.empty() &&
         std::isspace(static_cast<unsigned char>(text.back())) != 0)
    text.remove_suffix(1);
  if (text.empty())
    return false;
  if (text == "x" || text == "X") {
    out = allX(w);
    return true;
  }
  if (text == "z" || text == "Z") {
    out = allZ(w);
    return true;
  }
  if (text.size() > 2U && text[0] == '0' &&
      (text[1] == 'x' || text[1] == 'X')) {
    return parseRadixDigits(w, 'h', text.substr(2), out);
  }
  if (text.size() > 2U && text[0] == '0' &&
      (text[1] == 'b' || text[1] == 'B')) {
    return parseRadixDigits(w, 'b', text.substr(2), out);
  }
  size_t tick = text.find('\'');
  if (tick != std::string_view::npos && tick + 2U <= text.size()) {
    char base = text[tick + 1U];
    return parseRadixDigits(w, base, text.substr(tick + 2U), out);
  }
  return parseDecimalToBits(w, text, out);
}

Bit4 Vec4::bit(unsigned lsbIndex) const {
  return (lsbIndex < bits_.size()) ? bits_[lsbIndex] : Bit4::BX;
}

void Vec4::setBit(unsigned lsbIndex, Bit4 b) {
  if (lsbIndex < bits_.size())
    bits_[lsbIndex] = b;
}

bool Vec4::isKnown() const {
  return std::all_of(bits_.begin(), bits_.end(), [](Bit4 b) {
    return b == Bit4::B0 || b == Bit4::B1;
  });
}

bool Vec4::hasXZ() const { return !isKnown(); }

bool Vec4::isAllZero() const {
  return std::all_of(bits_.begin(), bits_.end(),
                     [](Bit4 b) { return b == Bit4::B0; });
}

bool Vec4::isAllZ() const {
  return std::all_of(bits_.begin(), bits_.end(),
                     [](Bit4 b) { return b == Bit4::BZ; });
}

std::optional<uint64_t> Vec4::toUint64() const {
  if (!isKnown())
    return std::nullopt;
  for (size_t i = 64U; i < bits_.size(); ++i) {
    if (bits_[i] == Bit4::B1)
      return std::nullopt;
  }
  uint64_t acc = 0;
  for (size_t i = 0; i < bits_.size() && i < 64U; ++i) {
    if (bits_[i] == Bit4::B1)
      acc |= (1ULL << i);
  }
  return acc;
}

std::string Vec4::toBinString() const {
  std::string out;
  out.reserve(bits_.size());
  for (size_t i = bits_.size(); i > 0; --i)
    out.push_back(bit4ToChar(bits_[i - 1]));
  return out;
}

namespace {

char encodeHexNibble(const std::vector<Bit4> &bits, size_t base, size_t cnt) {
  static constexpr std::array<char, 16> kHex = {
      '0', '1', '2', '3', '4', '5', '6', '7',
      '8', '9', 'a', 'b', 'c', 'd', 'e', 'f'};
  bool anyX = false;
  bool anyZ = false;
  bool any01 = false;
  unsigned val = 0;
  for (size_t k = 0; k < cnt; ++k) {
    Bit4 b = bits[base + k];
    if (b == Bit4::BX) {
      anyX = true;
    } else if (b == Bit4::BZ) {
      anyZ = true;
    } else {
      any01 = true;
      if (b == Bit4::B1)
        val |= (1U << k);
    }
  }
  if (anyX || (anyZ && any01))
    return 'x';
  if (anyZ)
    return 'z';
  return kHex[val & 0xFU];
}

std::string trimLeadingZeros(const std::string &s) {
  size_t nz = s.find_first_not_of('0');
  return (nz == std::string::npos) ? "0" : s.substr(nz);
}

std::string formatHexSpec(const std::string &rawHex, bool upper, int fieldWidth,
                          bool zeroPad) {
  std::string trimmed = trimLeadingZeros(rawHex);
  if (upper) {
    for (char &ch : trimmed)
      ch = static_cast<char>(std::toupper(static_cast<unsigned char>(ch)));
  }
  return applyFieldPadding(trimmed, fieldWidth, zeroPad);
}

std::string formatLowByteChar(const std::vector<Bit4> &bits, int fieldWidth) {
  size_t limit = std::min<size_t>(8U, bits.size());
  bool allLowZ = true;
  bool anyLowUnknown = false;
  uint8_t byteVal = 0;
  for (size_t k = 0; k < limit; ++k) {
    Bit4 b = bits[k];
    if (b != Bit4::BZ)
      allLowZ = false;
    if (b == Bit4::BX || b == Bit4::BZ) {
      anyLowUnknown = true;
    } else if (b == Bit4::B1) {
      byteVal |= static_cast<uint8_t>(1U << k);
    }
  }
  if (anyLowUnknown)
    return applyFieldPadding(allLowZ ? "z" : "x", fieldWidth, false);
  if (byteVal == 0U)
    return "";
  return applyFieldPadding(std::string(1U, static_cast<char>(byteVal)),
                           fieldWidth, false);
}

} // namespace

std::string Vec4::toHexString() const {
  size_t nibbles = (bits_.size() + 3U) / 4U;
  std::string out;
  out.reserve(nibbles);
  for (size_t n = nibbles; n > 0; --n) {
    size_t base = (n - 1U) * 4U;
    size_t cnt = std::min<size_t>(4U, bits_.size() - base);
    out.push_back(encodeHexNibble(bits_, base, cnt));
  }
  return out;
}

std::string Vec4::formatSpec(char spec, int fieldWidth, bool zeroPad) const {
  if (spec == 'b' || spec == 'B') {
    return applyFieldPadding(trimLeadingZeros(toBinString()), fieldWidth,
                             zeroPad);
  }
  if (spec == 'c' || spec == 'C')
    return formatLowByteChar(bits_, fieldWidth);
  if (!isKnown())
    return applyFieldPadding(isAllZ() ? "z" : "x", fieldWidth, false);
  if (spec == 'd' || spec == 'D')
    return applyFieldPadding(formatDecimalBits(bits_), fieldWidth, zeroPad);
  if (spec == 'o' || spec == 'O')
    return applyFieldPadding(formatOctalBits(bits_), fieldWidth, zeroPad);
  if (spec == 'h' || spec == 'x' || spec == 'H' || spec == 'X') {
    return formatHexSpec(toHexString(), spec == 'H' || spec == 'X', fieldWidth,
                         zeroPad);
  }
  if (spec == 's' || spec == 'S')
    return applyFieldPadding(formatAsciiString(bits_), fieldWidth, false);
  return std::string("%") + spec;
}

Bit4 Vec4::truth() const {
  bool anyX = false;
  for (Bit4 b : bits_) {
    if (b == Bit4::B1)
      return Bit4::B1;
    if (b != Bit4::B0)
      anyX = true;
  }
  return anyX ? Bit4::BX : Bit4::B0;
}

Bit4 Vec4::selectCondBit() const {
  Bit4 b0 = bit(0);
  if (b0 == Bit4::B1)
    return Bit4::B1;
  if (b0 == Bit4::B0)
    return Bit4::B0;
  return Bit4::BX;
}

Vec4 Vec4::resizeUnsigned(unsigned outWidth) const {
  unsigned w = std::max(1U, outWidth);
  std::vector<Bit4> out(w, Bit4::B0);
  for (unsigned i = 0; i < w && i < bits_.size(); ++i)
    out[i] = bits_[i];
  return Vec4(std::move(out));
}

Vec4 Vec4::resizeSigned(unsigned outWidth) const {
  unsigned w = std::max(1U, outWidth);
  Bit4 signBit = bits_.empty() ? Bit4::BX : bits_.back();
  std::vector<Bit4> out(w, signBit);
  for (unsigned i = 0; i < w && i < bits_.size(); ++i)
    out[i] = bits_[i];
  return Vec4(std::move(out));
}

Vec4 Vec4::slice(unsigned msb, unsigned lsb) const {
  if (msb >= lsb) {
    unsigned len = msb - lsb + 1U;
    std::vector<Bit4> out(len, Bit4::BX);
    for (unsigned k = 0; k < len; ++k)
      out[k] = bit(lsb + k);
    return Vec4(std::move(out));
  }
  unsigned len = lsb - msb + 1U;
  std::vector<Bit4> out(len, Bit4::BX);
  for (unsigned k = 0; k < len; ++k)
    out[k] = bit(lsb - k);
  return Vec4(std::move(out));
}

Vec4 Vec4::bitSelect(const Vec4 &idx) const {
  if (!idx.isKnown())
    return allX(1U);
  auto iv = idx.toUint64();
  if (!iv.has_value() || *iv >= bits_.size())
    return allX(1U);
  return Vec4(std::vector<Bit4>{bits_[static_cast<size_t>(*iv)]});
}

Vec4 Vec4::concat(const std::vector<Vec4> &msbFirstParts) {
  if (msbFirstParts.empty())
    return allZero(1U);
  std::vector<Bit4> out;
  for (size_t i = msbFirstParts.size(); i > 0; --i) {
    const auto &part = msbFirstParts[i - 1].bits();
    out.insert(out.end(), part.begin(), part.end());
  }
  return Vec4(std::move(out));
}

Vec4 Vec4::bitNot(const Vec4 &v, unsigned outWidth) {
  Vec4 r = v.resizeUnsigned(outWidth);
  std::vector<Bit4> out(r.width(), Bit4::BX);
  for (unsigned i = 0; i < r.width(); ++i)
    out[i] = bit4Not(r.bit(i));
  return Vec4(std::move(out));
}

Vec4 Vec4::bitAnd(const Vec4 &a, const Vec4 &b, unsigned outWidth) {
  Vec4 aw = a.resizeUnsigned(outWidth);
  Vec4 bw = b.resizeUnsigned(outWidth);
  std::vector<Bit4> out(aw.width(), Bit4::BX);
  for (unsigned i = 0; i < aw.width(); ++i)
    out[i] = bit4And(aw.bit(i), bw.bit(i));
  return Vec4(std::move(out));
}

Vec4 Vec4::bitOr(const Vec4 &a, const Vec4 &b, unsigned outWidth) {
  Vec4 aw = a.resizeUnsigned(outWidth);
  Vec4 bw = b.resizeUnsigned(outWidth);
  std::vector<Bit4> out(aw.width(), Bit4::BX);
  for (unsigned i = 0; i < aw.width(); ++i)
    out[i] = bit4Or(aw.bit(i), bw.bit(i));
  return Vec4(std::move(out));
}

Vec4 Vec4::bitXor(const Vec4 &a, const Vec4 &b, unsigned outWidth) {
  Vec4 aw = a.resizeUnsigned(outWidth);
  Vec4 bw = b.resizeUnsigned(outWidth);
  std::vector<Bit4> out(aw.width(), Bit4::BX);
  for (unsigned i = 0; i < aw.width(); ++i)
    out[i] = bit4Xor(aw.bit(i), bw.bit(i));
  return Vec4(std::move(out));
}

Vec4 Vec4::resolve(const Vec4 &a, const Vec4 &b, unsigned outWidth) {
  unsigned w = std::max(1U, outWidth);
  std::vector<Bit4> out(w, Bit4::BZ);
  for (unsigned i = 0; i < w; ++i) {
    Bit4 da = (i < a.width()) ? a.bit(i) : Bit4::BZ;
    Bit4 db = (i < b.width()) ? b.bit(i) : Bit4::BZ;
    out[i] = bit4Resolve(da, db);
  }
  return Vec4(std::move(out));
}

Vec4 Vec4::add(const Vec4 &a, const Vec4 &b, unsigned outWidth) {
  unsigned w = std::max(1U, outWidth);
  Vec4 aw = a.resizeUnsigned(w);
  Vec4 bw = b.resizeUnsigned(w);
  if (aw.hasXZ() || bw.hasXZ())
    return allX(w);
  return rippleAddSub(aw, bw, w, /*subtract=*/false);
}

Vec4 Vec4::sub(const Vec4 &a, const Vec4 &b, unsigned outWidth) {
  unsigned w = std::max(1U, outWidth);
  Vec4 aw = a.resizeUnsigned(w);
  Vec4 bw = b.resizeUnsigned(w);
  if (aw.hasXZ() || bw.hasXZ())
    return allX(w);
  return rippleAddSub(aw, bw, w, /*subtract=*/true);
}

Vec4 Vec4::mul(const Vec4 &a, const Vec4 &b, unsigned outWidth) {
  unsigned w = std::max(1U, outWidth);
  Vec4 aw = a.resizeUnsigned(w);
  Vec4 bw = b.resizeUnsigned(w);
  if (aw.hasXZ() || bw.hasXZ())
    return allX(w);
  Vec4 acc = allZero(w);
  for (unsigned k = 0; k < w; ++k) {
    if (bw.bit(k) != Bit4::B1)
      continue;
    std::vector<Bit4> shifted(w, Bit4::B0);
    for (unsigned i = k; i < w; ++i)
      shifted[i] = aw.bit(i - k);
    acc = rippleAddSub(acc, Vec4(std::move(shifted)), w, /*subtract=*/false);
  }
  return acc;
}

namespace {

Vec4 shiftVec(const Vec4 &a, const Vec4 &sh, unsigned outWidth, bool isLeft) {
  unsigned w = std::max(1U, outWidth);
  Vec4 aw = a.resizeUnsigned(w);
  if (aw.hasXZ() || sh.hasXZ())
    return Vec4::allX(w);
  auto shOpt = sh.toUint64();
  if (!shOpt.has_value() || *shOpt >= w)
    return Vec4::allZero(w);
  auto s = static_cast<unsigned>(*shOpt);
  std::vector<Bit4> out(w, Bit4::B0);
  if (isLeft) {
    for (unsigned i = s; i < w; ++i)
      out[i] = aw.bit(i - s);
  } else {
    for (unsigned i = 0; i + s < w; ++i)
      out[i] = aw.bit(i + s);
  }
  return Vec4(std::move(out));
}

} // namespace

Vec4 Vec4::shl(const Vec4 &a, const Vec4 &sh, unsigned outWidth) {
  return shiftVec(a, sh, outWidth, /*isLeft=*/true);
}

Vec4 Vec4::shr(const Vec4 &a, const Vec4 &sh, unsigned outWidth) {
  return shiftVec(a, sh, outWidth, /*isLeft=*/false);
}

Vec4 Vec4::cmp(std::string_view pred, const Vec4 &a, const Vec4 &b) {
  unsigned w = std::max(a.width(), b.width());
  Vec4 aw = a.resizeUnsigned(w);
  Vec4 bw = b.resizeUnsigned(w);
  if (aw.hasXZ() || bw.hasXZ())
    return allX(1U);
  int rel = 0; // -1: a < b, 0: a == b, +1: a > b
  for (unsigned idx = w; idx > 0; --idx) {
    Bit4 ba = aw.bit(idx - 1U);
    Bit4 bb = bw.bit(idx - 1U);
    if (ba != bb) {
      rel = (ba == Bit4::B0) ? -1 : 1;
      break;
    }
  }
  bool res = false;
  if (pred == "eq")
    res = (rel == 0);
  else if (pred == "ne")
    res = (rel != 0);
  else if (pred == "ult")
    res = (rel < 0);
  else if (pred == "ule")
    res = (rel <= 0);
  else if (pred == "ugt")
    res = (rel > 0);
  else if (pred == "uge")
    res = (rel >= 0);
  return fromBool(res);
}

Vec4 Vec4::reduce(std::string_view kind, const Vec4 &v) {
  Bit4 res = Bit4::BX;
  if (kind == "and" || kind == "nand") {
    res = Bit4::B1;
    for (Bit4 b : v.bits())
      res = bit4And(res, b);
    if (kind == "nand")
      res = bit4Not(res);
  } else if (kind == "or" || kind == "nor") {
    res = Bit4::B0;
    for (Bit4 b : v.bits())
      res = bit4Or(res, b);
    if (kind == "nor")
      res = bit4Not(res);
  } else if (kind == "xor" || kind == "xnor") {
    res = Bit4::B0;
    for (Bit4 b : v.bits())
      res = bit4Xor(res, b);
    if (kind == "xnor")
      res = bit4Not(res);
  }
  return Vec4(std::vector<Bit4>{res});
}

Vec4 Vec4::mux(const Vec4 &cond, const Vec4 &tVal, const Vec4 &fVal,
               unsigned outWidth) {
  unsigned w = std::max(1U, outWidth);
  Vec4 tw = tVal.resizeUnsigned(w);
  Vec4 fw = fVal.resizeUnsigned(w);
  Bit4 c = cond.truth();
  if (c == Bit4::B1)
    return tw;
  if (c == Bit4::B0)
    return fw;
  std::vector<Bit4> out(w, Bit4::BX);
  for (unsigned i = 0; i < w; ++i) {
    Bit4 tb = tw.bit(i);
    Bit4 fb = fw.bit(i);
    if (tb == fb && (tb == Bit4::B0 || tb == Bit4::B1))
      out[i] = tb;
  }
  return Vec4(std::move(out));
}

namespace {

bool parseDisplayFieldWidth(std::string_view fmt, size_t &p, int &widthOut) {
  static constexpr int kMaxDisplayFieldWidth = 65536;
  int widthVal = 0;
  bool overflow = false;
  while (p < fmt.size() && fmt[p] >= '0' && fmt[p] <= '9') {
    if (!overflow) {
      int digit = fmt[p] - '0';
      widthVal = (widthVal * 10) + digit;
      if (widthVal > kMaxDisplayFieldWidth)
        overflow = true;
    }
    ++p;
  }
  widthOut = widthVal;
  return !overflow;
}

} // namespace

std::string formatSimDisplayString(std::string_view fmt,
                                   const std::vector<Vec4> &args) {
  std::string out;
  size_t ai = 0;
  for (size_t i = 0; i < fmt.size();) {
    if (fmt[i] != '%' || i + 1U >= fmt.size()) {
      out.push_back(fmt[i++]);
      continue;
    }
    if (fmt[i + 1U] == '%') {
      out.push_back('%');
      i += 2U;
      continue;
    }
    size_t p = i + 1U;
    bool zeroPad = false;
    if (p < fmt.size() && fmt[p] == '0') {
      zeroPad = true;
      ++p;
    }
    int widthVal = 0;
    bool widthOk = parseDisplayFieldWidth(fmt, p, widthVal);
    if (p >= fmt.size()) {
      out.push_back('%');
      ++i;
      continue;
    }
    if (!widthOk || ai >= args.size()) {
      out.append(fmt.substr(i, p - i + 1U));
      i = p + 1U;
      continue;
    }
    out += args[ai++].formatSpec(fmt[p], widthVal, zeroPad);
    i = p + 1U;
  }
  return out;
}

bool parseSimUint64(std::string_view text, uint64_t &out) {
  if (text.empty())
    return false;
  constexpr uint64_t kMaxU64 = std::numeric_limits<uint64_t>::max();
  uint64_t acc = 0;
  for (char ch : text) {
    if (ch < '0' || ch > '9')
      return false;
    auto digit = static_cast<uint64_t>(ch - '0');
    if (acc > (kMaxU64 - digit) / 10ULL)
      return false;
    acc = (acc * 10ULL) + digit;
  }
  out = acc;
  return true;
}

} // namespace nsx::sim
