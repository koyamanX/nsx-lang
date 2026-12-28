" SPDX-License-Identifier: Apache-2.0
" Vim/Neovim syntax file for NSX (Next Synthesis eXtended) and legacy NSL
" Language: NSX / NSL
" Maintainer: nsx-lang contributors

if exists('b:current_syntax')
  finish
endif

let s:cpo_save = &cpo
set cpo&vim

syn case match
syn iskeyword @,48-57,_

" Operators (defined early so multi-char operators, macro splices, and comments take priority)
syn match   nsxOperator "[=+\-*/%!~&|^<>?:]"
syn match   nsxOperator "<->\|->\|\~&\|\~|\|\~\^\|==\|!=\|<=\|>=\|<<\|>>\|&&\|||\|++\|--"
syn match   nsxSyncAssign ":="

" NSX active & NSL-compatible declaration / structure keywords (10)
syn keyword nsxDeclKeyword
      \ declare func function interface module
      \ param_int param_str parameter simulation struct

" NSX active & NSL-compatible port / signal / storage keywords (16)
syn keyword nsxStorageType
      \ first_state func_in func_out func_self inout input integer
      \ label label_name mem output proc_name reg state_name variable wire

" NSX active & NSL-compatible control-flow & statement keywords (14)
syn keyword nsxControlKeyword
      \ alt any else finish for generate goto
      \ if invoke proc return seq state while

" Verilog-2005 / SystemVerilog-2023 reserved words from specs/reserved-words.csv (231)
syn keyword nsxReservedKeyword
      \ accept_on alias always always_comb always_ff always_latch and assert
      \ assign assume automatic before begin bind bins binsof bit break buf
      \ bufif0 bufif1 byte case casex casez cell chandle checker class clocking
      \ cmos config const constraint context continue cover covergroup
      \ coverpoint cross deassign default defparam design disable dist do edge
      \ end endcase endchecker endclass endclocking endconfig endfunction
      \ endgenerate endgroup endinterface endmodule endpackage endprimitive
      \ endprogram endproperty endsequence endspecify endtable endtask enum
      \ event eventually expect export extends extern final first_match force
      \ foreach forever fork forkjoin genvar global highz0 highz1 iff ifnone
      \ ignore_bins illegal_bins implements implies import incdir include
      \ initial inside instance int interconnect intersect join join_any
      \ join_none large let liblist library local localparam logic longint
      \ macromodule matches medium modport nand negedge nettype new nexttime
      \ nmos nor noshowcancelled not notif0 notif1 null or package packed pmos
      \ posedge primitive priority program property protected pull0 pull1
      \ pulldown pullup pulsestyle_ondetect pulsestyle_onevent pure rand randc
      \ randcase randsequence rcmos real realtime ref reject_on release repeat
      \ restrict rnmos rpmos rtran rtranif0 rtranif1 s_always s_eventually
      \ s_nexttime s_until s_until_with scalared sequence shortint shortreal
      \ showcancelled signed small soft solve specify specparam static string
      \ strong strong0 strong1 super supply0 supply1 sync_accept_on
      \ sync_reject_on table tagged task this throughout time timeprecision
      \ timeunit tran tranif0 tranif1 tri tri0 tri1 triand trior trireg type
      \ typedef union unique unique0 unsigned until until_with untyped use
      \ uwire var vectored virtual void wait wait_order wand weak weak0 weak1
      \ wildcard with within wor xnor xor

" Extra common HDL type alias
syn keyword nsxStorageType bool

" NSX built-in underscore functions & simulation tasks (16) and $-prefixed system tasks
syn keyword nsxBuiltin
      \ _delay _display _finish _init _int _log10 _monitor _pow
      \ _random _readmemb _readmemh _real _sqrt _stop _time _write
syn match   nsxSystemTask "\$[A-Za-z_][A-Za-z0-9_]*\>"

" Implicit clock and reset identifiers
syn keyword nsxSpecialIdent m_clock p_reset

" Numbers: decimal fallback first, then width casts, floats, 0x/0b/0o, unsized bits, and full sized literals
syn match   nsxDecimalNumber "\<[0-9]\+\>"
syn match   nsxWidthCast "\<[0-9]\+['#]"
syn match   nsxFloatNumber "\<[0-9]\+\.[0-9]\+\%([eE][+-]\?[0-9]\+\)\?\>"
syn match   nsxFloatNumber "\<[0-9]\+[eE][+-]\?[0-9]\+\>"
syn match   nsxZeroBasedNumber "\<0[bB][01xXzZ_]\+\>"
syn match   nsxZeroBasedNumber "\<0[oO][0-7xXzZ_]\+\>"
syn match   nsxZeroBasedNumber "\<0[xX][0-9a-fA-FxXzZ_]\+\>"
syn match   nsxUnsizedBit  "\%([0-9A-Za-z_]\)\@<!'[01xXzZ]\>"
syn match   nsxBasedNumber "\<[0-9]\+'[sS]\?[bB][01xXzZ_?]\+"
syn match   nsxBasedNumber "\<[0-9]\+'[sS]\?[oO][0-7xXzZ_?]\+"
syn match   nsxBasedNumber "\<[0-9]\+'[sS]\?[dD][0-9_]\+"
syn match   nsxBasedNumber "\<[0-9]\+'[sS]\?[hH][0-9a-fA-FxXzZ_?]\+"
syn match   nsxBasedNumber "\<[A-Za-z][A-Za-z0-9_]*'[sS]\?[bBoOdDhH][0-9a-fA-FxXzZ_?]\+"
syn match   nsxBasedNumber "\%([0-9A-Za-z_]\)\@<!'[sS]\?[bBoOdDhH][0-9a-fA-FxXzZ_?]\+"

" Strings and format escapes
syn match   nsxEscape contained "\\[ntr\"'\\]"
syn match   nsxFormatSpec contained "%[bodxc%]"
syn region  nsxString start=+"+ skip=+\\\\\|\\"+ end=+"+ oneline contains=nsxEscape,nsxFormatSpec,@Spell

" Attributes (#[...]) and Preprocessor directives (#include, #define, ..., macro splice, line continuation)
syn region  nsxAttribute start="#\[" end="\]" contains=nsxString,nsxBasedNumber,nsxUnsizedBit,nsxZeroBasedNumber,nsxFloatNumber,nsxDecimalNumber,nsxLineComment,nsxBlockComment
syn match   nsxPreProc "^\s*#\s*\%(include\|define\|undef\|ifdef\|ifndef\|if\|elif\|else\|endif\|pragma\)\>"
syn match   nsxPreProc "\\$"
syn keyword nsxPredefinedMacro __FILE__ __LINE__ __VA_ARGS__
syn match   nsxMacroSplice "%[A-Za-z_][A-Za-z0-9_]*%"

" Comments (defined after operators so // and /* ... */ win over /)
syn keyword nsxTodo contained TODO FIXME XXX NOTE
syn match   nsxLineComment "//.*$" contains=nsxTodo,@Spell
syn region  nsxBlockComment start="/\*" end="\*/" contains=nsxTodo,@Spell

hi def link nsxTodo             Todo
hi def link nsxLineComment      Comment
hi def link nsxBlockComment     Comment
hi def link nsxAttribute        PreProc
hi def link nsxPreProc          PreProc
hi def link nsxPredefinedMacro  Constant
hi def link nsxMacroSplice      PreProc
hi def link nsxDeclKeyword      Keyword
hi def link nsxStorageType      Type
hi def link nsxControlKeyword   Conditional
hi def link nsxReservedKeyword  Keyword
hi def link nsxBuiltin          Function
hi def link nsxSystemTask       Function
hi def link nsxSpecialIdent     Identifier
hi def link nsxEscape           SpecialChar
hi def link nsxFormatSpec       SpecialChar
hi def link nsxString           String
hi def link nsxBasedNumber      Number
hi def link nsxUnsizedBit       Number
hi def link nsxZeroBasedNumber  Number
hi def link nsxWidthCast        Operator
hi def link nsxFloatNumber      Float
hi def link nsxDecimalNumber    Number
hi def link nsxSyncAssign       Operator
hi def link nsxOperator         Operator

let b:current_syntax = 'nsx'

let &cpo = s:cpo_save
unlet s:cpo_save
