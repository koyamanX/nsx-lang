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

function! s:StripComments(line) abort
  let l:out = ''
  let l:idx = 0
  let l:len = strlen(a:line)
  let l:in_str = 0

  while l:idx < l:len
    let l:ch = a:line[l:idx]
    let l:next = (l:idx + 1 < l:len) ? a:line[l:idx + 1] : ''
    if l:in_str
      let l:out .= l:ch
      if l:ch ==# '\' && l:idx + 1 < l:len
        let l:idx += 1
        let l:out .= a:line[l:idx]
      elseif l:ch ==# '"'
        let l:in_str = 0
      endif
      let l:idx += 1
      continue
    endif

    if l:ch ==# '"'
      let l:in_str = 1
      let l:out .= l:ch
      let l:idx += 1
      continue
    endif

    if l:ch ==# '/' && l:next ==# '/'
      break
    endif

    if l:ch ==# '/' && l:next ==# '*'
      let l:end = stridx(a:line, '*/', l:idx + 2)
      if l:end < 0
        break
      endif
      let l:out .= ' '
      let l:idx = l:end + 2
      continue
    endif

    let l:out .= l:ch
    let l:idx += 1
  endwhile

  return l:out
endfunction

function! s:IsInBlockCommentStart(lnum) abort
  if !has('syntax_items')
    return 0
  endif
  let l:col = indent(a:lnum) + 1
  let l:syn = synIDattr(synID(a:lnum, l:col, 1), 'name')
  return l:syn ==# 'nsxBlockComment' || l:syn ==# 'nsxTodo'
endfunction

function! s:CleanCodeLine(lnum) abort
  let l:raw = getline(a:lnum)
  if s:IsInBlockCommentStart(a:lnum)
    let l:close = stridx(l:raw, '*/')
    if l:close < 0
      return ''
    endif
    let l:raw = strpart(l:raw, l:close + 2)
  endif
  return trim(s:StripComments(l:raw))
endfunction

function! s:PrevCodeLnum(lnum) abort
  let l:cur = a:lnum - 1
  while l:cur > 0
    let l:txt = s:CleanCodeLine(l:cur)
    if !empty(l:txt) && l:txt !~# '^#'
      return l:cur
    endif
    let l:cur -= 1
  endwhile
  return 0
endfunction

function! GetNsxIndent() abort
  let l:lnum = v:lnum
  let l:curr = s:CleanCodeLine(l:lnum)
  if l:curr =~# '^#'
    return 0
  endif

  let l:prev_lnum = s:PrevCodeLnum(l:lnum)
  if l:prev_lnum == 0
    return 0
  endif

  let l:prev = s:CleanCodeLine(l:prev_lnum)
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
