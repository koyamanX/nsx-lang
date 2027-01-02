" SPDX-License-Identifier: Apache-2.0
" Vim/Neovim filetype plugin for NSX / NSL

if exists('b:did_ftplugin')
  finish
endif
let b:did_ftplugin = 1

let s:cpo_save = &cpo
set cpo&vim

setlocal commentstring=//\ %s
setlocal comments=sO:*\ -,mO:*\ \ ,exO:*/,s1:/*,mb:*,ex:*/,://
setlocal formatoptions-=t formatoptions+=croqlj
setlocal suffixesadd=.nsx,.nsl
setlocal iskeyword=@,48-57,_

if !exists('*s:NsxFormatBuffer')
  function s:NsxFormatBuffer() abort
    let l:file = expand('%:p')
    if empty(l:file)
      echohl ErrorMsg | echomsg 'NsxFormat: buffer must be visiting a file' | echohl None
      return
    endif
    update
    let l:range = '1:' . max([1, line('$')])
    let l:save_cwd = getcwd()
    try
      call chdir(expand('%:p:h'))
      let l:out = system('nsx fmt --lines ' . l:range . ' ' . shellescape(l:file))
    finally
      call chdir(l:save_cwd)
    endtry
    if v:shell_error != 0
      echohl ErrorMsg | echomsg 'nsx fmt failed: ' . trim(l:out) | echohl None
      return
    endif
    edit!
  endfunction
endif

command! -buffer -bar NsxFormat call <SID>NsxFormatBuffer()

if exists('loaded_matchit') && !exists('b:match_words')
  let b:match_ignorecase = 0
  let b:match_words = '{:},\[:\],(:),^\s*#\s*if\%(def\|ndef\)\>:^\s*#\s*\%(elif\|else\)\>:^\s*#\s*endif\>'
endif

let b:undo_ftplugin = 'setlocal commentstring< comments< formatoptions< suffixesadd< iskeyword<'
      \ . ' | unlet! b:match_ignorecase b:match_words'
      \ . ' | silent! delcommand -buffer NsxFormat'

let &cpo = s:cpo_save
unlet s:cpo_save
