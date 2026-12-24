// SPDX-License-Identifier: Apache-2.0
#ifndef NSX_FRONTEND_FRONTENDSUPPORT_H
#define NSX_FRONTEND_FRONTENDSUPPORT_H

// IWYU pragma: begin_exports
#if defined(NSX_STANDALONE_FRONTEND)
#include "APIntCompat.h"
#else
#include "llvm/ADT/APInt.h"
#include "llvm/ADT/SmallString.h"
#include "llvm/ADT/StringRef.h"
#include "llvm/Support/MathExtras.h"
#endif
// IWYU pragma: end_exports

#include <cstdint>
#include <string>

namespace nsx::fe {

#if defined(NSX_STANDALONE_FRONTEND)
using FeAPInt = compat::APInt;

inline std::string apIntToHex(const FeAPInt &val) {
  return val.toString(16U, /*isSigned=*/false);
}

inline unsigned log2Ceil32(uint32_t value) {
  return compat::Log2_32_Ceil(value);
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
#endif

} // namespace nsx::fe

#endif // NSX_FRONTEND_FRONTENDSUPPORT_H
