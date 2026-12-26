// SPDX-License-Identifier: Apache-2.0
#ifndef NSX_SIM_FOURSTATE_H
#define NSX_SIM_FOURSTATE_H

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace nsx::sim {

enum class Bit4 : uint8_t {
  B0 = 0,
  B1 = 1,
  BX = 2,
  BZ = 3,
};

Bit4 bit4Not(Bit4 b);
Bit4 bit4And(Bit4 a, Bit4 b);
Bit4 bit4Or(Bit4 a, Bit4 b);
Bit4 bit4Xor(Bit4 a, Bit4 b);
Bit4 bit4Resolve(Bit4 a, Bit4 b);
char bit4ToChar(Bit4 b);

struct HexMaskLiteral {
  unsigned width = 1;
  std::string_view valHex;
  std::string_view zMaskHex;
  bool hasZ = false;
  std::string_view xMaskHex = "0";
  bool hasX = false;
};

class Vec4 {
public:
  Vec4();
  explicit Vec4(std::vector<Bit4> lsbBits);

  static Vec4 allZero(unsigned width);
  static Vec4 allOne(unsigned width);
  static Vec4 allX(unsigned width);
  static Vec4 allZ(unsigned width);
  static Vec4 fromBool(bool b);
  static Vec4 fromUint64(unsigned width, uint64_t val);
  static Vec4 fromHexMasks(const HexMaskLiteral &lit);
  static bool parseLiteral(unsigned targetWidth, std::string_view text,
                           Vec4 &out);

  unsigned width() const { return static_cast<unsigned>(bits_.size()); }
  Bit4 bit(unsigned lsbIndex) const;
  void setBit(unsigned lsbIndex, Bit4 b);
  const std::vector<Bit4> &bits() const { return bits_; }

  bool isKnown() const;
  bool hasXZ() const;
  bool isAllZero() const;
  bool isAllZ() const;
  std::optional<uint64_t> toUint64() const;

  std::string toBinString() const;
  std::string toHexString() const;
  std::string formatSpec(char spec, int fieldWidth = 0,
                         bool zeroPad = false) const;

  bool operator==(const Vec4 &other) const { return bits_ == other.bits_; }
  bool operator!=(const Vec4 &other) const { return bits_ != other.bits_; }

  Bit4 truth() const;
  Bit4 selectCondBit() const;

  Vec4 resizeUnsigned(unsigned outWidth) const;
  Vec4 resizeSigned(unsigned outWidth) const;
  Vec4 slice(unsigned msb, unsigned lsb) const;
  Vec4 bitSelect(const Vec4 &idx) const;

  static Vec4 concat(const std::vector<Vec4> &msbFirstParts);
  static Vec4 bitNot(const Vec4 &v, unsigned outWidth);
  static Vec4 bitAnd(const Vec4 &a, const Vec4 &b, unsigned outWidth);
  static Vec4 bitOr(const Vec4 &a, const Vec4 &b, unsigned outWidth);
  static Vec4 bitXor(const Vec4 &a, const Vec4 &b, unsigned outWidth);
  static Vec4 resolve(const Vec4 &a, const Vec4 &b, unsigned outWidth);

  static Vec4 add(const Vec4 &a, const Vec4 &b, unsigned outWidth);
  static Vec4 sub(const Vec4 &a, const Vec4 &b, unsigned outWidth);
  static Vec4 mul(const Vec4 &a, const Vec4 &b, unsigned outWidth);
  static Vec4 shl(const Vec4 &a, const Vec4 &sh, unsigned outWidth);
  static Vec4 shr(const Vec4 &a, const Vec4 &sh, unsigned outWidth);
  static Vec4 cmp(std::string_view pred, const Vec4 &a, const Vec4 &b);
  static Vec4 reduce(std::string_view kind, const Vec4 &v);
  static Vec4 mux(const Vec4 &cond, const Vec4 &tVal, const Vec4 &fVal,
                  unsigned outWidth);

private:
  std::vector<Bit4> bits_;
};

std::string formatSimDisplayString(std::string_view fmt,
                                   const std::vector<Vec4> &args);

bool parseSimUint64(std::string_view text, uint64_t &out);

} // namespace nsx::sim

#endif // NSX_SIM_FOURSTATE_H
