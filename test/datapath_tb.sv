// SPDX-License-Identifier: Apache-2.0
`timescale 1ns/1ps
module datapath_tb;
  logic [3:0] a, b;
  logic       clk, we;
  logic [7:0] sum, r;
  logic [3:0] low;

  datapath dut(.a(a), .b(b), .clk(clk), .we(we), .sum(sum), .low(low), .r(r));

  logic [7:0] expected_r;
  int errors = 0;

  initial begin
    clk = 0;
    we = 1;
    a = 0;
    b = 0;
    #1;
    for (int ia = 0; ia < 16; ia++) begin
      for (int ib = 0; ib < 16; ib++) begin
        for (int iwe = 0; iwe < 2; iwe++) begin
          for (int k = 0; k < 8; k++) begin
            a = ia[3:0];
            b = ib[3:0];
            we = iwe[0];
            #1;
            if (sum !== (a + b) || low !== ((a + b) & 4'hF)) begin
              errors++;
            end
            expected_r = we ? {4'h0, a} + {4'h0, b} : r;
            clk = 1;
            #1;
            if (r !== expected_r) errors++;
            clk = 0;
            #1;
          end
        end
      end
    end
    if (errors != 0) $fatal(1, "datapath_tb failed with %0d errors", errors);
    $display("PASS datapath_tb");
    $finish;
  end
endmodule
