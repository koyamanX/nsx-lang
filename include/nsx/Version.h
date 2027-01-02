// SPDX-License-Identifier: Apache-2.0
#ifndef NSX_VERSION_H
#define NSX_VERSION_H

#ifdef NSX_HAS_GENERATED_VERSION_INC
#include "nsx/Version.h.inc"
#endif

#ifndef NSX_VERSION_STRING
#error "NSX_VERSION_STRING must be provided by generated nsx/Version.h.inc or compile definition"
#endif

namespace nsx {

constexpr const char *getNsxVersionString() noexcept {
  return NSX_VERSION_STRING;
}

} // namespace nsx

#endif // NSX_VERSION_H
