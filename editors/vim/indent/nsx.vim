" SPDX-License-Identifier: Apache-2.0
" Vim/Neovim indentation rules for NSX / NSL

if exists('b:did_indent')
  finish
endif
let b:did_indent = 1

setlocal indentexpr=GetNsxIndent()
setlocal indentkeys=0{,0},0),0],!^F,o,O,e,:
setlocal nosmartindent
setlocal nocindent

let b:undo_indent = 'setlocal indentexpr< indentkeys< smartindent< cindent<'

if exists('*GetNsxIndent')
  finish
endif

function! s:StripLineComment(line) abort
  return substitute(a:line, '//.*$', '', '')
endfunction

function! s:PrevCodeLnum(lnum) abort
  let l:cur = a:lnum - 1
  while l:cur > 0
    let l:txt = trim(s:StripLineComment(getline(l:cur)))
    if !empty(l:txt)
      return l:cur
    endif
    let l:cur -= 1
  endwhile
  return 0
endfunction

function! GetNsxIndent() abort
  let l:lnum = v:lnum
  let l:curr = trim(s:StripLineComment(getline(l:lnum)))
  if l:curr =~# '^#'
    return 0
  endif

  let l:prev_lnum = s:PrevCodeLnum(l:lnum)
  if l:prev_lnum == 0
    return 0
  endif

  let l:prev = trim(s:StripLineComment(getline(l:prev_lnum)))
  let l:ind = indent(l:prev_lnum)
  let l:sw = shiftwidth()

  if l:prev =~# '[{(\[]\s*$'
    let l:ind += l:sw
  endif

  if l:curr =~# '^[})\]]'
    let l:ind -= l:sw
  endif

  return l:ind < 0 ? 0 : l:ind
endfunction
