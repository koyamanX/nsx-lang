// SPDX-License-Identifier: Apache-2.0
#ifndef NSX_FORMAT_FORMAT_H
#define NSX_FORMAT_FORMAT_H

#include <string>

namespace nsx::format {

/// Formats NSX/NSL source code while preserving comments, literals, and order.
std::string formatNsxSource(const std::string &rawInput);

} // namespace nsx::format

#endif // NSX_FORMAT_FORMAT_H
