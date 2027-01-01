<!-- SPDX-License-Identifier: Apache-2.0 -->
# Third-Party Notices

Binary, editor extension, standard library, AI skill/plugin, and static web distributions of **nsx-lang** (`nsx`, `nsxc`, `nsxd`, `nsx-opt`, the bundled `firtool` executable, packaged standard library sources `share/nsx/stdlib/`, packaged Vim/Neovim & Emacs support `share/nsx/editors/`, packaged AI skill & plugin bundles `share/nsx/skills/` and `share/nsx/plugins/`, `vscode-nsx` `.vsix`, `@nsx/wasm`, `@nsx/ui`, **NSX Web Studio** `web/dist/`, and the static **NSX 1.0 Documentation** site `docs/.vitepress/dist/`) statically link or redistribute the following third-party software components in addition to [LICENSE.md](../LICENSE.md) and [NOTICE.md](../NOTICE.md).

> Note: `share/nsx/stdlib/`, `share/nsx/editors/`, `share/nsx/skills/`, `share/nsx/plugins/`, `@nsx/ui`, and the `vscode-nsx` (`.vsix`) extension archive consist solely of first-party **nsx-lang** code distributed under [LICENSE.md](../LICENSE.md) (`Apache-2.0`) and [NOTICE.md](../NOTICE.md), with zero bundled third-party runtime libraries.

---

## 1. LLVM / MLIR / CIRCT

- **Components**: LLVM Support / MLIR / CIRCT static libraries (`firtool-1.164.0` SDK) and bundled `firtool` binary from [llvm/circt](https://github.com/llvm/circt)
- **License**: Apache License v2.0 with LLVM Exceptions (`Apache-2.0 WITH LLVM-exception`)
- **Full Apache-2.0 License Text**: See [LICENSE.md](../LICENSE.md)

```text
---- LLVM Exceptions to the Apache 2.0 License ----

As an exception, if, as a result of your compiling your source code, portions
of this Software are embedded into an Object form of such source code, you
may redistribute such embedded portions in such Object form without complying
with the conditions of Sections 4(a), 4(b) and 4(d) of the License.

In addition, if you combine or link compiled forms of this Software with
software that is licensed under the GPLv2 ("Combined Software") and if a
court of law determines that the patent allocation provisions of GPLv2 apply
to the Combined Software, the copyright holders of the Software hereby agree
to intentionally waive the application of the patent allocation provisions
of that third party license to the extent that the waiver is necessary for
such Combination to remain compliant with GPLv2, provided that the Combined
Software is not itself a derivative work of the Software.
```

---

## 2. mimalloc

- **Component**: `microsoft/mimalloc` (statically linked into the upstream Linux `firrtl-bin` `firtool` binary)
- **License**: MIT License

```text
MIT License

Copyright (c) 2018-2025 Microsoft Research, Daan Leijen

Permission is hereby granted, free of charge, to any person obtaining a copy
of this software and associated documentation files (the "Software"), to deal
in the Software without restriction, including without limitation the rights
to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
copies of the Software, and to permit persons to whom the Software is
furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in all
copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
SOFTWARE.
```

---

## 3. Bitwuzla

- **Component**: [bitwuzla/bitwuzla](https://github.com/bitwuzla/bitwuzla) (`0.8.2`, statically linked into `NSXVerify` in GMP-free mode)
- **License**: MIT License

```text
Bitwuzla is a Satisfiability Modulo Theories (SMT) Solver for bit-vectors,
floating-points, arrays and uninterpreted functions.

Copyright (C) 2018-2025 by its authors and contributors and their institutional
affiliations as listed in file AUTHORS (Aina Niemetz, Mathias Preiner, and contributors).

MIT License

Permission is hereby granted, free of charge, to any person obtaining a
copy of this software and associated documentation files (the "Software"),
to deal in the Software without restriction, including without limitation
the rights to use, copy, modify, merge, publish, distribute, sublicense,
and/or sell copies of the Software, and to permit persons to whom the
Software is furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included
in all copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL
THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR
OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE,
ARISING FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR
OTHER DEALINGS IN THE SOFTWARE.
```

---

## 4. CaDiCaL

- **Component**: [arminbiere/cadical](https://github.com/arminbiere/cadical) (`rel-2.1.2`, SAT solver backend statically linked with Bitwuzla)
- **License**: MIT License

```text
MIT License

Copyright (c) 2016-2021 Armin Biere, Johannes Kepler University Linz, Austria
Copyright (c) 2020-2021 Mathias Fleury, Johannes Kepler University Linz, Austria
Copyright (c) 2020-2021 Nils Froleyks, Johannes Kepler University Linz, Austria
Copyright (c) 2022-2024 Katalin Fazekas, Vienna University of Technology, Austria
Copyright (c) 2021-2024 Armin Biere, University of Freiburg, Germany
Copyright (c) 2021-2024 Mathias Fleury, University of Freiburg, Germany
Copyright (c) 2023-2024 Florian Pollitt, University of Freiburg, Germany
Copyright (c) 2024-2024 Tobias Faller, University of Freiburg, Germany

Permission is hereby granted, free of charge, to any person obtaining a copy
of this software and associated documentation files (the "Software"), to deal
in the Software without restriction, including without limitation the rights
to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
copies of the Software, and to permit persons to whom the Software is
furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in all
copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
SOFTWARE.
```

---

## 5. SymFPU

- **Component**: [martin-cs/symfpu](https://github.com/martin-cs/symfpu) (`22d993d880f66b2e470c3928e0e61bdf61419702`, header-only symbolic floating-point templates compiled into Bitwuzla under BSD 3-Clause)
- **License**: BSD 3-Clause License

```text
SymFPU is copyright (C) 2018 by Martin Brain, University of Oxford.

Redistribution and use in source and binary forms, with or without
modification, are permitted provided that the following conditions are
met:

    (1) Redistributions of source code must retain the above copyright
        notice, this list of conditions and the following disclaimer.

    (2) Redistributions in binary form must reproduce the above copyright
        notice, this list of conditions and the following disclaimer in
        the documentation and/or other materials provided with the
        distribution.

    (3) The name of the author may not be used to
        endorse or promote products derived from this software without
        specific prior written permission.

THIS SOFTWARE IS PROVIDED BY THE AUTHOR ``AS IS'' AND ANY EXPRESS OR
IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE IMPLIED
WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE ARE
DISCLAIMED. IN NO EVENT SHALL THE AUTHOR BE LIABLE FOR ANY DIRECT,
INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES
(INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR
SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS INTERRUPTION)
HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN CONTRACT,
STRICT LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING
IN ANY WAY OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF THE
POSSIBILITY OF SUCH DAMAGE.
```

---

## 6. Monaco Editor

- **Component**: [microsoft/monaco-editor](https://github.com/microsoft/monaco-editor) (bundled offline into static **NSX Web Studio** `web/dist/` distribution)
- **License**: MIT License

```text
The MIT License (MIT)

Copyright (c) 2016 - present Microsoft Corporation

Permission is hereby granted, free of charge, to any person obtaining a copy
of this software and associated documentation files (the "Software"), to deal
in the Software without restriction, including without limitation the rights
to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
copies of the Software, and to permit persons to whom the Software is
furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in all
copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
SOFTWARE.
```

---

## 7. VitePress, Vue.js, and VueUse

- **Components**: [vuejs/vitepress](https://github.com/vuejs/vitepress), [vuejs/core](https://github.com/vuejs/core), and [vueuse/vueuse](https://github.com/vueuse/vueuse) (client runtime bundled into static **NSX 1.0 Documentation** `docs/.vitepress/dist/` distribution)
- **License**: MIT License

```text
The MIT License (MIT)

Copyright (c) 2018-present, Yuxi (Evan) You and Vue contributors
Copyright (c) 2019-present, Yuxi (Evan) You
Copyright (c) 2019-PRESENT Anthony Fu <https://github.com/antfu>

Permission is hereby granted, free of charge, to any person obtaining a copy
of this software and associated documentation files (the "Software"), to deal
in the Software without restriction, including without limitation the rights
to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
copies of the Software, and to permit persons to whom the Software is
furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in all
copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
SOFTWARE.
```

---

## 8. VitePress Local Search Client Libraries (`MiniSearch`, `mark.js`, `focus-trap`, `tabbable`)

- **Components**: [lucaong/minisearch](https://github.com/lucaong/minisearch), [julmot/mark.js](https://github.com/julmot/mark.js), [focus-trap/focus-trap](https://github.com/focus-trap/focus-trap), and [focus-trap/tabbable](https://github.com/focus-trap/tabbable) (client local-search modal runtime bundled into static **NSX 1.0 Documentation** `docs/.vitepress/dist/` distribution)
- **License**: MIT License

```text
MIT License

Copyright (c) 2018 Luca Ongaro
Copyright (c) 2014–2018 Julian Kühnel
Copyright (c) 2015-2016 David Clark

Permission is hereby granted, free of charge, to any person obtaining a copy
of this software and associated documentation files (the "Software"), to deal
in the Software without restriction, including without limitation the rights
to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
copies of the Software, and to permit persons to whom the Software is
furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in all
copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
SOFTWARE.
```

---

## 9. Emscripten C/C++ Runtime and musl libc

- **Components**: [emscripten-core/emscripten](https://github.com/emscripten-core/emscripten) JS loader/runtime glue, `musl` C standard library, and LLVM `libc++` / `libc++abi` (`Apache-2.0 WITH LLVM-exception`, see Section 1) statically linked into `@nsx/wasm` (`nsx_frontend.js` / `nsx_frontend.wasm`) and **NSX Web Studio** (`web/dist/wasm/`)
- **License**: MIT License / University of Illinois/NCSA Open Source License (Emscripten) and MIT License (`musl` libc)

```text
Emscripten (MIT / University of Illinois/NCSA Open Source License)

Copyright (c) 2010-2025 Emscripten authors.

Permission is hereby granted, free of charge, to any person obtaining a copy
of this software and associated documentation files (the "Software"), to deal
in the Software without restriction, including without limitation the rights
to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
copies of the Software, and to permit persons to whom the Software is
furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in
all copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN
THE SOFTWARE.

----------------------------------------------------------------------
musl libc (MIT License)

Copyright (c) 2005-2020 Rich Felker, et al.

Permission is hereby granted, free of charge, to any person obtaining
a copy of this software and associated documentation files (the
"Software"), to deal in the Software without restriction, including
without limitation the rights to use, copy, modify, merge, publish,
distribute, sublicense, and/or sell copies of the Software, and to
permit persons to whom the Software is furnished to do so, subject to
the following conditions:

The above copyright notice and this permission notice shall be
included in all copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND,
EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF
MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT.
IN NO EVENT SHALL THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY
CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT,
TORT OR OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION WITH THE
SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.
```
