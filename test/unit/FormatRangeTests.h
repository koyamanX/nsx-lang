// SPDX-License-Identifier: Apache-2.0
#ifndef NSX_TEST_UNIT_FORMATRANGETESTS_H
#define NSX_TEST_UNIT_FORMATRANGETESTS_H

namespace nsx::test {

/// Runs unit tests for `formatNsxRange`, `computeNsxRangeEdit`, and
/// `NSXFormat` edge-case preservation and idempotence (#157).
bool runFormatRangeTests();

} // namespace nsx::test

#endif // NSX_TEST_UNIT_FORMATRANGETESTS_H
