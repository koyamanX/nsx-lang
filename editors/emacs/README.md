# NSX Emacs Major Mode (`nsx-mode.el`)

Emacs major mode (`nsx-mode`, derived from `prog-mode`) for NSX (`.nsx`) and legacy NSL (`.nsl`) hardware description files, with built-in `nsxd` LSP integration via `eglot`.

## Features

- Automatic activation on `*.nsx` and `*.nsl` via `auto-mode-alist`.
- Complete `font-lock-defaults` synchronized 100% with `specs/reserved-words.csv`:
  - Module and structure declarations (`declare`, `module`, `interface`, `simulation`, `struct`, `param_int`, `param_str`, `func`)
  - Ports, signals, and storage types (`input`, `output`, `inout`, `wire`, `reg`, `mem`, `func_in`, `func_out`, `func_self`, `proc_name`, `state_name`, `first_state`, `integer`, `variable`)
  - Parallel/sequential control constructs (`any`, `alt`, `seq`, `if`, `else`, `while`, `for`, `goto`, `return`, `proc`, `state`, `finish`, `invoke`, `generate`)
  - Attributes (`#[...]`), preprocessor directives (`#include`, `#define`, `#ifdef`), built-in simulation tasks (`_display`, `_finish`, `$display`, `$assert`), hardware bit literals (`8'hFF`, `4'b1010`, `4'bz`, `0x9A`, `'0`, `'1`, `'z`), and `//` / `/* ... */` comments.
- Block indentation (`nsx-indent-line`, customizable via `nsx-indent-offset`).
- Buffer formatting helper `M-x nsx-format-buffer` (`C-c C-f`) invoking `nsx fmt`.
- Out-of-the-box `eglot-server-programs` registration for `nsxd --stdio`.

## Installation

### `init.el` (`load-path`)

```elisp
(add-to-list 'load-path "/path/to/nsx-lang/editors/emacs")
(require 'nsx-mode)
```

### `use-package` + `eglot` (Emacs 29+)

```elisp
(use-package nsx-mode
  :load-path "/path/to/nsx-lang/editors/emacs"
  :mode ("\\.nsx\\'" "\\.nsl\\'")
  :custom
  (nsx-executable "nsx")
  (nsx-lsp-executable "nsxd")
  :hook
  (nsx-mode . eglot-ensure))
```

### `lsp-mode`

```elisp
(with-eval-after-load 'lsp-mode
  (add-to-list 'lsp-language-id-configuration '(nsx-mode . "nsx"))
  (lsp-register-client
   (make-lsp-client
    :new-connection (lsp-stdio-connection '("nsxd" "--stdio"))
    :activation-fn (lsp-activate-on "nsx")
    :server-id 'nsxd)))
```

## License

Apache-2.0 (see repository root `LICENSE.md` and `NOTICE.md`).
