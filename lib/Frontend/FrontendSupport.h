// SPDX-License-Identifier: Apache-2.0
#ifndef NSX_FRONTEND_FRONTENDSUPPORT_H
#define NSX_FRONTEND_FRONTENDSUPPORT_H

// IWYU pragma: begin_exports
#ifdef NSX_STANDALONE_FRONTEND
#include "APIntCompat.h"
#else
#include "llvm/ADT/APInt.h"
#include "llvm/ADT/SmallString.h"
#include "llvm/ADT/StringRef.h"
#include "llvm/Support/MathExtras.h"
#endif
// IWYU pragma: end_exports

#ifndef NSX_STANDALONE_FRONTEND
#include <cmath>
#include <limits>
#endif
#include <cstdint>
#include <string>

namespace nsx::fe {

#ifdef NSX_STANDALONE_FRONTEND
using FeAPInt = compat::APInt;

inline std::string apIntToHex(const FeAPInt &val) {
  return val.toString(16U, /*isSigned=*/false);
}

inline unsigned log2Ceil32(uint32_t value) {
  return compat::Log2_32_Ceil(value);
}

inline double apIntSignedToDouble(const FeAPInt &val) {
  return val.signedRoundToDouble();
}
#else
using FeAPInt = llvm::APInt;

inline std::string apIntToHex(const FeAPInt &val) {
  llvm::SmallString<64> buf;
  val.toString(buf, 16U, /*Signed=*/false);
  return std::string(buf);
}

inline unsigned log2Ceil32(uint32_t value) {
  return llvm::Log2_32_Ceil(value);
}

inline double apIntSignedToDouble(const FeAPInt &val) {
  if (val.isZero())
    return 0.0;
  const bool neg = val.isNegative();
  llvm::APInt mag = neg ? -val : val;
  const unsigned active = mag.getActiveBits();
  if (active <= 64U) {
    const auto exact = static_cast<double>(mag.getZExtValue());
    return neg ? -exact : exact;
  }
  if (active > 1024U) {
    const double inf = std::numeric_limits<double>::infinity();
    return neg ? -inf : inf;
  }
  const uint64_t top54 = mag.extractBitsAsZExtValue(54U, active - 54U);
  uint64_t mantissa = top54 >> 1U;
  const bool halfBit = (top54 & 1U) != 0;
  const bool tailNonZero = !mag.trunc(active - 54U).isZero();
  if (halfBit && (tailNonZero || ((mantissa & 1U) != 0)))
    ++mantissa;
  const double scaled =
      std::ldexp(static_cast<double>(mantissa), static_cast<int>(active - 53U));
  return neg ? -scaled : scaled;
}
#endif

} // namespace nsx::fe

#endif // NSX_FRONTEND_FRONTENDSUPPORT_H
