# Contributing to whoson

Small tool, small rules.

## Building

whoson is a single C23 file with no external library, so it builds on z/OS
and nowhere else:

```sh
make            # -> ./whoson
make check      # the test suite, on z/OS (README.md, Testing)
make analyze    # clang-tidy, cppcheck, the compiler's static analyzer
make format     # clang-format -i on the C sources
make install    # -> ~/.local/bin/whoson
```

Needs IBM Open XL C/C++ 2.2 (`ibm-clang`, pinned by absolute path in the
`Makefile`) and z/OS 3.1 or later: the build targets 3.1
(`-mzos-target=zosv3r1`), the release the suite runs on.

`buildenv` is the zopen port. From a checkout or a release tree:

```sh
zopen build             # stable: the release tarball
zopen build --build DEV # the git tree on main
```

It builds with the compiler zopen detects, runs `make check`, and installs
`whoson` under `$ZOPEN_INSTALL_DIR`; on a system where `/usr/local/zopen` is
read-only, `export ZOPEN_INSTALL_DIR=~/.local/zopen` first. Bump
`WHOSON_VERSION` there with `VERSION`
in the `Makefile`; CI checks they agree.

GNU make and IBM's make both have to parse the Makefile: keep it to POSIX make
syntax (`?=` is out), and let `make -n` stay free of side effects.

## Style

`STANDARDS.md` is the authority for language level, types,
comments and the Makefile targets; this list is only what a change here has to
remember.

- Warnings are bugs. The tree builds with `-Wall -Wextra -Wpedantic -Wshadow
  -Wconversion -Wstrict-prototypes -Wmissing-prototypes`; a warning from any
  of them, or from `make analyze` (clang-tidy with `.clang-tidy`, cppcheck,
  and the compiler's static analyzer, warnings as errors), gets fixed rather
  than silenced. All three run on z/OS: clang-tidy and cppcheck are zopen's,
  and the Makefile maps z/OS's `va_list` builtins, which zopen's LLVM does
  not know. A real false positive is suppressed at its line, with the reason.
  The Ubuntu CI job enforces clang-format and shellcheck.
- C23: `nullptr` rather than `NULL`, `static_assert`, and `constexpr` for the
  buffer and column widths. Compiler-only attributes go through a macro
  (`PRINTFLIKE`).
- Types are `typedef struct name { ... } name;`, and no variable, function
  or field reuses a type name.
- `make format` before committing; `.clang-format` is the authority, and CI
  checks the result against clang-format 23.1.5.
- Comments say why, not what, and the file header says what the control-block
  walk and the process table give and what they do not. Functions, types and
  globals carry a Doxygen `@brief`; struct members carry `/**< */`.

## Tests

`make check` on z/OS is the gate, and its counts are published: CI shows them
for every push and pull request, and every release states them. So:

- A bug fix comes with a test that fails without the fix. Name the test in
  the `CHANGELOG.md` entry.
- A new test goes into `tests/unit.c` when it is about the C (it can lay out
  any control block, process table or `ps` output, and make any read fault),
  or into `tests/run.sh` when it needs the real system. Keep the output
  format `tests/run.sh` documents; `ci/report.sh` and `buildenv` read it.
- A test that cannot run somewhere (no tool, no test user) is a skip with the
  reason, never a pass.
- `sh ci/cbt.sh dev HOST` runs the suite on a z/OS host through the zopen
  port, the way a release is tested; `WHOSON_CI_WORKTREE=1` includes
  uncommitted changes.

## Changes

- One PR per change, branched from `main`, merged through the PR, and squashed
  (`gh pr merge --squash`) so `main` reads one commit per change.
- Touching how a control block or a `ps` row is parsed means saying which field
  was wrong and what the probe or `ps` showed. Do not adjust an example to make
  a claim true.
- No binaries in the tree, and nothing generated (`.clangd` indexes,
  `whoson.json`) gets committed.

## Releasing

1. Bump `VERSION` in the `Makefile`, `WHOSON_VERSION` in `buildenv`, and add
   the entry to `CHANGELOG.md`.
2. Test it on z/OS: `sh ci/cbt.sh dev HOST` must end with nothing failed.
   Add its counts to the README's Test results table and the
   `CHANGELOG.md` entry, and merge.
3. On `main`, `sh ci/release.sh HOST`. It refuses a tree that differs from
   `origin/main` or a `VERSION` that disagrees with `buildenv`, tests the
   commit on z/OS through `buildenv` again and stops unless nothing failed,
   then tags `v<version>`, pushes the tag and creates the GitHub release: the
   notes open with the counts and the `CHANGELOG.md` section, and the source
   archive (`git archive` of the tag) with its sha256, the test log and a
   JUnit file are attached.
4. `sh ci/cbt.sh stable HOST` then builds and tests the published archive
   through `buildenv`, as the zopen port will.

There is no binary in a release: whoson only builds on z/OS, so a release
ships the sources and the build instructions.
