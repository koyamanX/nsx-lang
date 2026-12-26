// SPDX-License-Identifier: Apache-2.0
#ifndef NSX_VERSION_H
#define NSX_VERSION_H

#if defined(NSX_HAS_GENERATED_VERSION_INC)
#include "nsx/Version.h.inc"
#endif

#ifndef NSX_VERSION_STRING
#define NSX_VERSION_STRING "0.1.0"
#endif

namespace nsx {

inline constexpr const char *getNsxVersionString() noexcept {
  return NSX_VERSION_STRING;
}

} // namespace nsx

#endif // NSX_VERSION_H
