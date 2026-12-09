// SPDX-License-Identifier: Apache-2.0
#ifndef NSX_DIALECT_NSX_NSXOPS_TD
#define NSX_DIALECT_NSX_NSXOPS_TD

include "nsx/Dialect/NSX/NSXDialect.td"
include "mlir/Interfaces/SideEffectInterfaces.td"
include "mlir/Interfaces/InferTypeOpInterface.td"

class NSX_Op<string mnemonic, list<Trait> traits = []>
    : Op<NSX_Dialect, mnemonic, traits>;

// Note: NSX.td includes NSXOps.td, and add_mlir_dialect(NSX nsx) expects
// NSX.td to be the root TableGen file.

def NSX_ResizeOp : NSX_Op<"resize", [Pure]> {
  let summary = "Zero- or sign-resize an integer signal to a target bitwidth.";
  // @req NSX-2.2-014
  // @req NSX-2.2-017
  // @req NSX-2.4-014
  // @req NSX-2.4-015
  // @req NSX-2.4-016
  // @req NSX-2.4-017
  let arguments = (ins AnySignlessInteger:$input, UnitAttr:$is_signed);
  let results = (outs AnySignlessInteger:$result);
  let assemblyFormat = "(`signed` $is_signed^)? $input attr-dict `:` type($input) `to` type($result)";
  let hasVerifier = 1;
}

def NSX_SliceOp : NSX_Op<"slice", [Pure]> {
  let summary = "Extract a bit slice from msb_idx down/up to lsb_idx (inclusive).";
  // @req NSX-2.4-007
  let arguments = (ins AnySignlessInteger:$input, I32Attr:$msb_idx, I32Attr:$lsb_idx);
  let results = (outs AnySignlessInteger:$result);
  let assemblyFormat = "$input `[` $msb_idx `:` $lsb_idx `]` attr-dict `:` type($input) `->` type($result)";
  let hasVerifier = 1;
}

def NSX_ConcatOp : NSX_Op<"concat", [Pure]> {
  let summary = "Concatenate MSB-first integer signals.";
  // @req NSX-2.4-008
  let arguments = (ins Variadic<AnySignlessInteger>:$inputs);
  let results = (outs AnySignlessInteger:$result);
  let assemblyFormat = "$inputs attr-dict `:` functional-type($inputs, $result)";
  let hasVerifier = 1;
}

class NSX_BinOp<string mnemonic>
    : NSX_Op<mnemonic, [Pure, SameOperandsAndResultType]> {
  let arguments = (ins AnySignlessInteger:$lhs, AnySignlessInteger:$rhs);
  let results = (outs AnySignlessInteger:$result);
  let assemblyFormat = "$lhs `,` $rhs attr-dict `:` type($result)";
  let hasVerifier = 1;
}

// @req NSX-2.3-004
// @req NSX-2.3-005
def NSX_AddOp : NSX_BinOp<"add">;
def NSX_SubOp : NSX_BinOp<"sub">;
def NSX_MulOp : NSX_BinOp<"mul">;
// @req NSX-2.3-008
def NSX_AndOp : NSX_BinOp<"and">;
def NSX_OrOp  : NSX_BinOp<"or">;
def NSX_XorOp : NSX_BinOp<"xor">;

def NSX_NotOp : NSX_Op<"not", [Pure, SameOperandsAndResultType]> {
  let summary = "Bitwise NOT preserving the evaluation width.";
  // @req NSX-2.3-007
  let arguments = (ins AnySignlessInteger:$input);
  let results = (outs AnySignlessInteger:$result);
  let assemblyFormat = "$input attr-dict `:` type($result)";
  let hasVerifier = 1;
}

class NSX_ShiftOp<string mnemonic>
    : NSX_Op<mnemonic, [Pure, AllTypesMatch<["lhs", "result"]>]> {
  let arguments = (ins AnySignlessInteger:$lhs, AnySignlessInteger:$rhs);
  let results = (outs AnySignlessInteger:$result);
  let assemblyFormat = "$lhs `,` $rhs attr-dict `:` type($lhs) `,` type($rhs) `->` type($result)";
  let hasVerifier = 1;
}

def NSX_ShlOp : NSX_ShiftOp<"shl">;
def NSX_ShrOp : NSX_ShiftOp<"shr">;

def NSX_CmpOp : NSX_Op<"cmp", [Pure, SameTypeOperands]> {
  let summary = "Unsigned comparison or equality yielding a 1-bit result.";
  let arguments = (ins StrAttr:$predicate, AnySignlessInteger:$lhs, AnySignlessInteger:$rhs);
  let results = (outs I1:$result);
  let assemblyFormat = "$predicate $lhs `,` $rhs attr-dict `:` type($lhs)";
  let hasVerifier = 1;
}

def NSX_ReduceOp : NSX_Op<"reduce", [Pure]> {
  let summary = "Bitwise reduction (and/or/xor/nand/nor/xnor) yielding a 1-bit result.";
  let arguments = (ins StrAttr:$kind, AnySignlessInteger:$input);
  let results = (outs I1:$result);
  let assemblyFormat = "$kind $input attr-dict `:` type($input)";
  let hasVerifier = 1;
}

def NSX_MuxOp : NSX_Op<"mux", [Pure, AllTypesMatch<["true_val", "false_val", "result"]>]> {
  let summary = "2-to-1 multiplexer on a 1-bit selector.";
  let arguments = (ins I1:$cond, AnySignlessInteger:$true_val, AnySignlessInteger:$false_val);
  let results = (outs AnySignlessInteger:$result);
  let assemblyFormat = "$cond `,` $true_val `,` $false_val attr-dict `:` type($result)";
  let hasVerifier = 1;
}

def NSX_RegOp : NSX_Op<"reg", [AttrSizedOperandSegments, AllTypesMatch<["input", "result"]>]> {
  let summary = "Synchronous register with clock enable and optional sync/async reset.";
  // @req NSX-3.1-009
  // @req NSX-3.1-010
  // @req NSX-3.1-011
  // @req NSX-6.1-009
  // @req NSX-6.1-010
  let arguments = (ins
    AnySignlessInteger:$input,
    I1:$clk,
    I1:$ce,
    Optional<I1>:$reset,
    Optional<AnySignlessInteger>:$reset_value,
    OptionalAttr<StrAttr>:$name,
    UnitAttr:$is_async,
    UnitAttr:$power_on_zero,
    OptionalAttr<BoolAttr>:$active_high,
    OptionalAttr<BoolAttr>:$rising_edge
  );
  let results = (outs AnySignlessInteger:$result);
  let assemblyFormat = [{
    $input `,` $clk `,` $ce
    (`reset` $reset^ `,` $reset_value (`:` type($reset_value)^)?)?
    (`name` $name^)?
    (`async` $is_async^)?
    (`power_on_zero` $power_on_zero^)?
    (`active_high` $active_high^)?
    (`rising_edge` $rising_edge^)?
    attr-dict `:` type($result)
  }];
  let hasVerifier = 1;
}

#endif // NSX_DIALECT_NSX_NSXOPS_TD
