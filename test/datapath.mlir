// SPDX-License-Identifier: Apache-2.0
module {
  hw.module @datapath(in %a : i4, in %b : i4, in %clk : i1, in %we : i1,
                      out sum : i8, out low : i4, out r : i8) {
    %a_ext = nsx.resize %a : i4 to i8
    %b_ext = nsx.resize %b : i4 to i8
    %sum = nsx.add %a_ext, %b_ext : i8
    %low = nsx.resize %sum : i8 to i4
    %r = nsx.reg %sum, %clk, %we name "r" : i8
    hw.output %sum, %low, %r : i8, i4, i8
  }
}
