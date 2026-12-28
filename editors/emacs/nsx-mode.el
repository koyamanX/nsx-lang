;;; nsx-mode.el --- Major mode for NSX hardware description language -*- lexical-binding: t; -*-
;; SPDX-License-Identifier: Apache-2.0

;; Author: nsx-lang contributors
;; Version: 1.0.0
;; Package-Requires: ((emacs "27.1"))
;; Keywords: languages, hardware, hdl, nsx, nsl
;; URL: https://github.com/nsx-lang/nsx-lang

;;; Commentary:

;; Major mode for editing NSX (Next Synthesis eXtended) and legacy NSL
;; hardware description files (.nsx, .nsl).  Provides font-lock highlighting
;; synchronized 100% with `specs/reserved-words.csv', block indentation,
;; `nsx fmt' buffer formatting, and automatic `eglot' registration for `nsxd'.

;;; Code:

(require 'rx)

(defgroup nsx nil
  "Major mode for editing NSX hardware description files."
  :group 'languages
  :prefix "nsx-")

(defcustom nsx-indent-offset 4
  "Indentation step in spaces for NSX blocks."
  :type 'integer
  :safe #'integerp
  :group 'nsx)

(defcustom nsx-executable "nsx"
  "Path to the `nsx' CLI executable."
  :type 'string
  :group 'nsx)

(defcustom nsx-lsp-executable "nsxd"
  "Path to the `nsxd' language server executable."
  :type 'string
  :group 'nsx)

(defconst nsx-mode-declaration-keywords
  '("declare" "func" "function" "interface" "module"
    "param_int" "param_str" "parameter" "simulation" "struct")
  "NSX declaration and module-structure keywords.")

(defconst nsx-mode-type-keywords
  '("first_state" "func_in" "func_out" "func_self" "inout" "input"
    "integer" "label" "label_name" "mem" "output" "proc_name" "reg"
    "state_name" "variable" "wire" "bool")
  "NSX port, signal, and storage-type keywords.")

(defconst nsx-mode-control-keywords
  '("alt" "any" "else" "finish" "for" "generate" "goto"
    "if" "invoke" "proc" "return" "seq" "state" "while")
  "NSX parallel, sequential, and procedural control keywords.")

(defconst nsx-mode-reserved-keywords
  '("accept_on" "alias" "always" "always_comb" "always_ff" "always_latch"
    "and" "assert" "assign" "assume" "automatic" "before" "begin" "bind"
    "bins" "binsof" "bit" "break" "buf" "bufif0" "bufif1" "byte" "case"
    "casex" "casez" "cell" "chandle" "checker" "class" "clocking" "cmos"
    "config" "const" "constraint" "context" "continue" "cover" "covergroup"
    "coverpoint" "cross" "deassign" "default" "defparam" "design" "disable"
    "dist" "do" "edge" "end" "endcase" "endchecker" "endclass" "endclocking"
    "endconfig" "endfunction" "endgenerate" "endgroup" "endinterface"
    "endmodule" "endpackage" "endprimitive" "endprogram" "endproperty"
    "endsequence" "endspecify" "endtable" "endtask" "enum" "event"
    "eventually" "expect" "export" "extends" "extern" "final" "first_match"
    "force" "foreach" "forever" "fork" "forkjoin" "genvar" "global" "highz0"
    "highz1" "iff" "ifnone" "ignore_bins" "illegal_bins" "implements"
    "implies" "import" "incdir" "include" "initial" "inside" "instance" "int"
    "interconnect" "intersect" "join" "join_any" "join_none" "large" "let"
    "liblist" "library" "local" "localparam" "logic" "longint" "macromodule"
    "matches" "medium" "modport" "nand" "negedge" "nettype" "new" "nexttime"
    "nmos" "nor" "noshowcancelled" "not" "notif0" "notif1" "null" "or"
    "package" "packed" "pmos" "posedge" "primitive" "priority" "program"
    "property" "protected" "pull0" "pull1" "pulldown" "pullup"
    "pulsestyle_ondetect" "pulsestyle_onevent" "pure" "rand" "randc"
    "randcase" "randsequence" "rcmos" "real" "realtime" "ref" "reject_on"
    "release" "repeat" "restrict" "rnmos" "rpmos" "rtran" "rtranif0"
    "rtranif1" "s_always" "s_eventually" "s_nexttime" "s_until"
    "s_until_with" "scalared" "sequence" "shortint" "shortreal"
    "showcancelled" "signed" "small" "soft" "solve" "specify" "specparam"
    "static" "string" "strong" "strong0" "strong1" "super" "supply0"
    "supply1" "sync_accept_on" "sync_reject_on" "table" "tagged" "task"
    "this" "throughout" "time" "timeprecision" "timeunit" "tran" "tranif0"
    "tranif1" "tri" "tri0" "tri1" "triand" "trior" "trireg" "type" "typedef"
    "union" "unique" "unique0" "unsigned" "until" "until_with" "untyped"
    "use" "uwire" "var" "vectored" "virtual" "void" "wait" "wait_order"
    "wand" "weak" "weak0" "weak1" "wildcard" "with" "within" "wor" "xnor"
    "xor")
  "Verilog-2005 and SystemVerilog-2023 reserved words prohibited as NSX identifiers.")

(defconst nsx-mode-builtins
  '("_delay" "_display" "_finish" "_init" "_int" "_log10" "_monitor" "_pow"
    "_random" "_readmemb" "_readmemh" "_real" "_sqrt" "_stop" "_time" "_write")
  "NSX built-in underscore functions and simulation tasks.")

(defvar nsx-mode-syntax-table
  (let ((st (make-syntax-table)))
    (modify-syntax-entry ?_ "_" st)
    (modify-syntax-entry ?/ ". 124b" st)
    (modify-syntax-entry ?* ". 23" st)
    (modify-syntax-entry ?\n "> b" st)
    (modify-syntax-entry ?\r "> b" st)
    (modify-syntax-entry ?\" "\"" st)
    (modify-syntax-entry ?\\ "\\" st)
    (modify-syntax-entry ?\' "." st)
    (modify-syntax-entry ?: "." st)
    (modify-syntax-entry ?= "." st)
    st)
  "Syntax table for `nsx-mode'.")

(defconst nsx-mode-font-lock-keywords
  (list
   ;; Attributes #[...]
   '("#\\[[^]\n]*\\]" . font-lock-preprocessor-face)
   ;; Preprocessor directives (#include, #define, ...)
   '("^[ \t]*#[ \t]*\\(?:include\\|define\\|undef\\|ifdef\\|ifndef\\|if\\|elif\\|else\\|endif\\|pragma\\)\\_>"
     . font-lock-preprocessor-face)
   '("\\_<\\(?:__FILE__\\|__LINE__\\|__VA_ARGS__\\)\\_>" . font-lock-constant-face)
   ;; Module / struct / interface names
   '("\\_<\\(?:declare\\|module\\|struct\\)\\_>[ \t]+\\([A-Za-z][A-Za-z0-9_]*\\)"
     1 font-lock-type-face)
   ;; Control / state / proc definition names
   '("\\_<\\(?:func\\|proc\\|state\\)\\_>[ \t]+\\([A-Za-z][A-Za-z0-9_.]*\\)"
     1 font-lock-function-name-face)
   ;; Keywords & types
   (cons (regexp-opt nsx-mode-declaration-keywords 'symbols) font-lock-keyword-face)
   (cons (regexp-opt nsx-mode-control-keywords 'symbols) font-lock-keyword-face)
   (cons (regexp-opt nsx-mode-type-keywords 'symbols) font-lock-type-face)
   (cons (regexp-opt nsx-mode-reserved-keywords 'symbols) font-lock-keyword-face)
   ;; Built-in simulation tasks (_display, ...) and $-system tasks ($display, $assert, ...)
   (cons (regexp-opt nsx-mode-builtins 'symbols) font-lock-builtin-face)
   '("\\$[A-Za-z_][A-Za-z0-9_]*\\_>" . font-lock-builtin-face)
   '("\\_<\\(?:m_clock\\|p_reset\\)\\_>" . font-lock-variable-name-face)
   ;; Sized / unsized hardware bit literals (8'hFF, 4'b10xz, W'h3, '0, '1, 'x, 'z, 0x9A)
   '("\\(?:\\_<[0-9]+\\|\\_<[A-Za-z][A-Za-z0-9_]*\\)?'[sS]?[bBoOdDhH][0-9a-fA-FxXzZ_?]+"
     . font-lock-constant-face)
   '("'\\(?:[01xXzZ]\\)\\_>" . font-lock-constant-face)
   '("\\_<0[bBoOxX][0-9a-fA-FxXzZ_]+\\_>" . font-lock-constant-face)
   '("\\_<[0-9]+\\(?:\\.[0-9]+\\)?\\(?:[eE][+-]?[0-9]+\\)?\\_>" . font-lock-constant-face))
  "Font-lock highlighting rules for `nsx-mode'.")

(defun nsx--calculate-indent ()
  "Calculate target column indentation for the current line in `nsx-mode'."
  (save-excursion
    (beginning-of-line)
    (if (looking-at-p "^[ \t]*#")
        0
      (let* ((closing-p (looking-at-p "^[ \t]*[]})]"))
             (ppss (syntax-ppss))
             (depth (nth 0 ppss)))
        (max 0 (* nsx-indent-offset (- depth (if closing-p 1 0))))))))

(defun nsx-indent-line ()
  "Indent the current line as NSX hardware description source."
  (interactive)
  (let ((indent (nsx--calculate-indent))
        (offset (- (current-column) (current-indentation))))
    (indent-line-to indent)
    (when (> offset 0)
      (forward-char offset))))

(defun nsx-format-buffer ()
  "Format the current NSX file on disk and revert buffer using `nsx fmt'."
  (interactive)
  (unless buffer-file-name
    (user-error "Buffer must be visiting a file to run `nsx fmt'"))
  (save-buffer)
  (let* ((default-directory (file-name-directory buffer-file-name))
         (last-line (max 1 (count-lines (point-min) (point-max))))
         (line-range (format "1:%d" last-line))
         (exit-code (call-process nsx-executable nil "*nsx-fmt*" nil
                                  "fmt" "--lines" line-range buffer-file-name)))
    (if (zerop exit-code)
        (revert-buffer t t t)
      (user-error "`nsx fmt' failed (see *nsx-fmt* buffer)"))))

(defvar nsx-mode-map
  (let ((map (make-sparse-keymap)))
    (define-key map (kbd "C-c C-f") #'nsx-format-buffer)
    map)
  "Keymap for `nsx-mode'.")

;;;###autoload
(define-derived-mode nsx-mode prog-mode "NSX"
  "Major mode for editing NSX and legacy NSL hardware description files."
  :syntax-table nsx-mode-syntax-table
  :group 'nsx
  (setq-local font-lock-defaults '(nsx-mode-font-lock-keywords nil nil))
  (setq-local comment-start "// ")
  (setq-local comment-end "")
  (setq-local comment-start-skip "\\(?://+\\|/\\*+\\)[ \t]*")
  (setq-local indent-line-function #'nsx-indent-line)
  (setq-local indent-tabs-mode nil)
  (setq-local tab-width nsx-indent-offset))

;;;###autoload
(add-to-list 'auto-mode-alist '("\\.nsx\\'" . nsx-mode))
;;;###autoload
(add-to-list 'auto-mode-alist '("\\.nsl\\'" . nsx-mode))

(defvar eglot-server-programs)
(with-eval-after-load 'eglot
  (when (boundp 'eglot-server-programs)
    (add-to-list 'eglot-server-programs
                 `(nsx-mode . (,nsx-lsp-executable "--stdio")))))

(provide 'nsx-mode)
;;; nsx-mode.el ends here
