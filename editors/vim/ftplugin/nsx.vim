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

if executable('nsx')
  setlocal formatprg=nsx\ fmt
endif

if exists('loaded_matchit') && !exists('b:match_words')
  let b:match_ignorecase = 0
  let b:match_words = '{:},\[:\],(:),^\s*#\s*if\%(def\|ndef\)\>:^\s*#\s*\%(elif\|else\)\>:^\s*#\s*endif\>'
endif

let b:undo_ftplugin = 'setlocal commentstring< comments< formatoptions< suffixesadd< iskeyword< formatprg<'
      \ . ' | unlet! b:match_ignorecase b:match_words'

let &cpo = s:cpo_save
unlet s:cpo_save
