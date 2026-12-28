# NSX Vim / Neovim Support

Syntax highlighting, filetype detection (`.nsx` / `.nsl`), block indentation, and `nsxd` LSP configuration for Vim and Neovim.

## Features

- Automatic filetype detection (`filetype=nsx`) for `*.nsx` and `*.nsl`.
- Complete syntax highlighting synchronized 100% with `specs/reserved-words.csv` and the NSX compiler lexer:
  - Module and structure declarations (`declare`, `module`, `interface`, `simulation`, `struct`, `param_int`, `param_str`, `func`)
  - Ports, signals, and storage elements (`input`, `output`, `inout`, `wire`, `reg`, `mem`, `func_in`, `func_out`, `func_self`, `proc_name`, `state_name`, `first_state`, `integer`, `variable`)
  - Parallel/sequential control constructs (`any`, `alt`, `seq`, `if`, `else`, `while`, `for`, `goto`, `return`, `proc`, `state`, `finish`, `invoke`, `generate`)
  - Hardware bit-width literals (`8'hFF`, `4'b1010`, `4'bz`, `0x9A`, `0b0011`, `'0`, `'1`, `'z`), width casts (`8'`, `16#`), attributes (`#[...]`), preprocessor directives (`#include`, `#define`, `#ifdef`), built-in tasks (`_display`, `_finish`, `$display`, `$assert`), and comments (`//`, `/* ... */`).
- C/Rust-style block indentation and `commentstring=//\ %s`.

## Installation

### Native Vim Package (`~/.vim/pack`)

Symlink or copy `editors/vim` into your Vim packages directory:

```bash
mkdir -p ~/.vim/pack/nsx/start
ln -s /path/to/nsx-lang/editors/vim ~/.vim/pack/nsx/start/vim-nsx
```

### `vim-plug`

```vim
Plug '/path/to/nsx-lang/editors/vim'
```

### Neovim (`lazy.nvim`)

```lua
{
  dir = "/path/to/nsx-lang/editors/vim",
  name = "nsx.vim",
  ft = { "nsx" },
}
```

## `nsxd` Language Server Setup (Neovim)

### Neovim 0.11+ (`vim.lsp.config`)

```lua
vim.lsp.config("nsxd", {
  cmd = { "nsxd", "--stdio" },
  filetypes = { "nsx" },
  root_markers = { "nsx.toml", ".git" },
})
vim.lsp.enable("nsxd")
```

### `nvim-lspconfig`

```lua
local lspconfig = require("lspconfig")
local configs = require("lspconfig.configs")

if not configs.nsxd then
  configs.nsxd = {
    default_config = {
      cmd = { "nsxd", "--stdio" },
      filetypes = { "nsx" },
      root_dir = lspconfig.util.root_pattern("nsx.toml", ".git"),
      single_file_support = true,
    },
  }
end

lspconfig.nsxd.setup({})
```

## Formatting (`nsx fmt`)

With `nsxd` attached, `:lua vim.lsp.buf.format()` formats the buffer (and ranges) using the built-in NSX formatter. Without LSP attached, save the buffer and run the buffer-local `:NsxFormat` command (which saves changes, runs `nsx fmt --lines 1:<last-line> <file>` from the project directory, checks the exit status, and reloads the formatted file), or run `:update` followed by `nsx fmt --lines 1:<last-line> <file>` from the `nsx.toml` project directory and `:edit!` after it succeeds.

## License

Apache-2.0 (see repository root `LICENSE.md` and `NOTICE.md`).
