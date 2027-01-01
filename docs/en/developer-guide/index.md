<!-- SPDX-License-Identifier: Apache-2.0 -->
# Developer Guide

A quick guide to the `nsx-lang` repository layout and contribution policy. For full policy details, see [CONTRIBUTION.md](https://github.com/koyamanX/nsx-lang/blob/develop/CONTRIBUTION.md).

## Repository Directory Structure

```text
nsx-lang/
├── include/nsx/        # Public C++ headers (Frontend / Lint / Verify / Sim / Diagram / LSP / Driver)
├── lib/                # C++ libraries (parser, sema, CIRCT & debug SV codegen, Bitwuzla verify, etc.)
├── tools/              # Executables (nsx / nsxc / nsxd / nsx-opt / nsx-wasm)
├── stdlib/             # Standard hardware IP packages (fifo / arbiter / sram / sync / io)
├── packages/ui/        # Shared UI components (@nsx/ui: diagrams, waveforms, 3-way cross-probe)
├── wasm/               # Browser WebAssembly engine (@nsx/wasm)
├── web/                # Zero-install Web Studio (@nsx/web-studio)
├── docs/               # Multilingual VitePress documentation (@nsx/docs: JA / EN / ZH)
├── editors/            # Editor integrations (VS Code vscode-nsx / Vim / Neovim / Emacs)
├── .skills/            # AI coding agent skills (nsx-design / nsx-spec-review)
├── cmake/ & packaging/ # CMake / CPack packaging rules, AI plugins, and third-party notices
├── specs/              # Language/CLI/JSON specs, Quint model, Lean 4 proofs, compliance cases & RTM
├── test/               # CTest unit, integration, and E2E test suites
└── scripts/            # Toolchain env setup (env.sh), Pages builder, and submodule regression scripts
```

## Contribution Workflow (`CONTRIBUTION.md` Summary)

All changes—including code, tests, specifications, and documentation—follow these steps:

1. **Link an Issue**: Reuse an existing matching Issue or create one before opening a Pull Request.
2. **Verify Compliance & Sign Off (`git commit -s`)**: Review your changes against [LICENSE.md](https://github.com/koyamanX/nsx-lang/blob/develop/LICENSE.md) (Apache-2.0) and [NOTICE.md](https://github.com/koyamanX/nsx-lang/blob/develop/NOTICE.md) (independent clean-room policy), and add your personal `Signed-off-by: Name <email>` trailer to every commit.
3. **Open a Pull Request**: Reference the Issue in the PR description (e.g., `関連 #123` or `Closes #123`) along with a summary of changes and verification results.
4. **Pass Required Checks & Review**: Pass `NSX contribution policy`, `NSX specification`, and `NSX build and tests`, and obtain the required review approval on the latest commit before merging.

## Branching & Protection Rules

- **`master`**: Release branch (release tags, including patch releases, live on `master`).
- **`develop`**: Integration branch for ongoing development.
- **Working Branches**: Branch off the target branch with `feature/<issue>-<slug>` or `fix/<issue>-<slug>` (one branch per PR, deleted after merge).
- Direct pushes, force pushes, and branch deletion on `master` and `develop` are prohibited for everyone.

```text
feature/<id>-<slug>  ──(feature PR)──▶  develop  ──(release PR)──▶  master
fix/<id>-<slug>      ──(normal fix)──▶  develop
fix/<id>-<slug>      ──(hotfix PR)───────────────────────────────▶  master
                                        develop ◀──(auto-sync PR)─  master
```

## Using AI Tools

AI assistance is welcome for implementation, testing, documentation, and review. A human contributor must review all AI-generated material before submission and remains responsible for correctness, legal compliance, and addressing review feedback.

Prefix every commit subject (line 1) with **`[AI: ModelName]`** (comma-separated `[AI: ModelA, ModelB]` if multiple models were used, or **`[AI: none]`** if authored entirely by a human):

| AI Involvement | Commit Subject Prefix |
| --- | --- |
| AI only left review comments on human-authored changes | Keep `[AI: none]` |
| AI spotted a bug; human designed and wrote the fix | `[AI: none]` |
| Concrete AI-proposed code, fix, test, or wording was adopted | `[AI: ModelName]` |

### Quick Local Build & Test

```sh
source scripts/env.sh
cmake --build build -j 2
ctest --test-dir build --output-on-failure
```

For full local build prerequisites and verification suites, see [README.md on GitHub](https://github.com/koyamanX/nsx-lang/blob/develop/README.md).
