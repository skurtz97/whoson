# Changelog

## 1.18

whoson is now built for z/OS 3.1 (`-mzos-target=zosv3r1`), the release it is
tested on, and needs 3.1 or later; 1.17 targeted 2.5.

Fixes, each found by the new test suite and each with a test that fails on
1.17 (named in brackets):

- `$(whoson --version)`, and `$(whoson)` in general, returned garbage under
  z/OS `/bin/sh`. Its command substitution collects the output in an unlinked
  temporary file and reads it back as EBCDIC; whoson tagged that file
  ISO8859-1 and wrote ASCII into it. A file with no name is now treated like
  a pipe. [`options: $(whoson --version) is ...`,
  `unit: output_unlinked_file`]
- `ps` was started through `popen()`, that is `/bin/sh -c`, and z/OS sh runs
  the file `$ENV` names even when it is not interactive: setting `ENV` ran
  code inside whoson. `ps` is now started with `spawn()`, by absolute path,
  with no shell, standard input closed and no other descriptor inherited.
  [`security: PATH, ENV and IFS do not change what runs`]
- An ignored `SIGCHLD` inherited from the caller made every run fail with
  `whoson: ps failed`, because `waitpid()` could not collect `ps`. whoson now
  sets the default. [`security: an inherited ignored SIGCHLD does not break
  it`, `unit: sigchld_ignored`]
- Piped into an IBM tool under `_TAG_REDIR_OUT=txt`, which zopen sets,
  the table came out garbled about a third of the time. The shell marks such
  a pipe as text without a CCSID; at whoson's first write the runtime tagged
  it 819 (an ASCII program's CCSID) over the EBCDIC bytes, and a reader that
  had not tagged the pipe itself yet converted them again. whoson now tags
  that pipe IBM-1047 before writing. [`character: a pipe under
  _TAG_REDIR_OUT=txt, read late (grep)` and `(awk)`]
- Output into an untagged file whoson may not tag (another user's) was ASCII
  in a file every z/OS reader takes for EBCDIC. It is now EBCDIC there.
  [`security: unprivileged user, same header`]
- The reads of the ASVT entries themselves were outside the fault guard: an
  entry that could not be read ended the program instead of skipping one
  address space. [`unit: asvt_entries_unreadable`]
- The process-table buffer was reused without being cleared, so a process
  for which `w_getpsent()` returned no path took the previous process's name,
  and could pass for `sshd`. [`unit: stale_path_not_sshd`]
- `ps` output is parsed strictly (`strtol`/`strtoul`, ranges checked, nothing
  after the ASID), not with `sscanf`, whose behaviour on an out-of-range
  number is undefined; a parse error quotes at most 80 bytes of the line, and
  the map is freed on the out-of-memory path. [`unit: ps_line_hostile`,
  `unit: ps_hostile_line`]
- `WHOSON_DEBUG` could write past its line buffer had a line ever been longer
  than 256 bytes (`snprintf` returns the length it wanted). A control block
  pointer that is not aligned is read a byte at a time instead of with a
  misaligned load. [`unit: table_debug`, `unit: misaligned_reads`,
  `unit: wild_pointers`]
- Character tests use their own ASCII classes instead of `<ctype.h>`, whose
  z/OS macros follow the locale and read a table at a fixed address.

Testing:

- `make check` is a test suite on z/OS (`tests/run.sh`, 106 tests at this
  release): the unit tests (`tests/unit.c`, which compiles `whoson.c` with
  stand-ins for common storage, the process table and `ps`, so every error
  path runs), the real table on the system, security (hostile arguments and
  environment, closed descriptors, no free descriptor, an unprivileged user
  through RACF), character sets, and static analysis. Everything runs under
  Language Environment's heap checker, and a leak in whoson's own code or
  heap damage fails (`tests/heapchk.sh`, which `tests/leakprobe.c` proves can
  see both). The old check asked for `HEAPCHK(ON,1,32)`, whose call depth of
  0 never produces the leak report.
- The documented `zopen build -b DEV` built the stable tarball: `-b` is
  zopen-build's build type. The DEV line is `zopen build --build DEV`.
- `make analyze` runs clang-tidy, cppcheck and the compiler's static
  analyzer on z/OS, warnings as errors. clang-tidy works there now: two
  `-D`s map z/OS's `va_list` builtins.
- The suite runs through the zopen port: `ci/cbt.sh` copies a commit (or,
  after a release, nothing but `buildenv`, which fetches the published
  archive) to a z/OS system over ssh, runs `zopen build` there and brings the
  check log back; `ci/report.sh` counts it. `buildenv` reads the same summary
  line, and now pulls in clang-tidy and cppcheck for the check step so the
  analysis tests run rather than skip. Each release publishes its counts:
  1.18 ran 106 tests, 106 passed, 0 skipped, 0 failed (z/OS 3.1, through
  `zopen build`). The README keeps the table.
- Releases are cut by hand (`ci/release.sh`) after the suite has passed on
  z/OS; `.github/workflows/release.yml` is gone. GitHub's hosted CI keeps the
  checks that need no z/OS: clang-format, shellcheck, the report parser, the
  Makefile and `buildenv`.

Also:

- whoson is now MIT-licensed only; it was MIT, Apache-2.0 or BSD-2-Clause,
  at your option.
- `zopen build` judges the build by both checks `make check` runs. It used to
  count the program's own run only, so a failing `tests/tagging.sh` still
  read as a passing build: zopen does not test the check step's exit status,
  and the script's `tagging: ok` reaches the log in EBCDIC, where the old
  check could not have read it anyway.
- The files zopencommunity's pipeline uses are in place (`cicd-*.groovy`,
  `CODEOWNERS`, and the `build_and_test`, `bump` and `codeql-workflow`
  workflows, which run only once the repository belongs to zopencommunity),
  and `.gitignore` covers what `zopen build` leaves in the tree.

## 1.17

- The target that writes the compiler listing is now `make listing`; `make list`
  still works and calls it. The formatter is given `-o whoson.listing` instead
  of having its standard output redirected into the file.
- Nothing else to rebuild: the rest of the changes since 1.16 are repository
  housekeeping. `C-PROGRAMMING-STANDARDS.md` is now `STANDARDS.md`, the text is
  7-bit ASCII throughout, and CI mirrors `main` and the tags to
  git.abendless.com.

## 1.16

- No change to `whoson` itself: 1.16 is the release whose notes are generated
  from the pull requests merged since the previous one, so the GitHub release
  page lists the changes instead of repeating the section below. The archive,
  the `VERSION` check on the tag, and the hand-written history here are
  unchanged.

## 1.15

- A terminal is now left alone, which removes the last way `whoson` could
  disturb the session it was started from. 1.12 through 1.14 armed IBM-1047
  conversion on the shell's own pty and saved/restored the setting around it;
  the arming turned out to be unnecessary, because an ASCII write at a pty is
  converted by the runtime anyway. Measured on CBT: 1.14 and a build that never
  touches conversion produce byte-identical tables in zash, bash and zsh, and
  a plain ASCII `printf` at an ssh pty arrives readable in all of them.

## 1.14

- The character-set rule for ASCII builds was wrong about pipes and inherited
  descriptors: zopen tags a file an ASCII program creates ISO8859-1 and leaves
  a descriptor the program did not create alone. Tested against the zopen bash
  port, which tags its own redirections and pipes `ISO8859-1` while `/bin/sh`
  leaves them untagged. `make check` now runs `tests/tagging.sh`, which fails
  if the output file is tagged IBM-1047 or the table does not survive a pipe.

## 1.13

- Running `whoson` with its output to a pipe no longer leaves that pipe with
  a character conversion set. 1.12 saved `QUERYCVT`'s answer for stdout and
  stderr and put it back at exit, but on a pipe that answer describes the
  asking program rather than the descriptor, so the restore pinned a CCSID
  on the open file description and the next program writing to the same pipe
  had its output converted the wrong way: `sh -c 'whoson; md5sum x'` printed
  the table and then a garbled line. Only a terminal's setting is saved now,
  where the query does report the real state, and EBCDIC-tagged output that
  is not going to a terminal is converted in place instead of arming the
  descriptor.

## 1.12

- Running `whoson` no longer changes what the shell writes after it exits.
  It armed character conversion on its own stdout and stderr, which are the
  shell's open file descriptions, and switched conversion off again before
  exiting: the shell then wrote raw ASCII at a terminal that decodes
  IBM-1047, so every later prompt, echo and builtin was garbage until the
  terminal was reset. The setting in effect at startup is now saved with
  `QUERYCVT`, before `emit()` arms anything, and put back at exit and from
  the fault handler. Untagged descriptors are only tagged when they are
  regular files, so the table stays readable through `head`, `grep` or `od`
  as well as at the terminal.
- The CPU column prints a compact duration (`2.34s`, `12m31s`, `1h02m`,
  `3d04h`) instead of `hours:minutes:seconds`, so a long session no longer
  reads `1947:50:11`.
- The ASCB, CSCB and ASSB overlays are packed C23 structs with every offset
  the walk reads pinned by `static_assert`; hand-written padding arrays are
  gone.
- The CSCB is validated by its eye-catcher and `CHASID`, and the ASSB by its
  eye-catcher, before either supplies a userid, logon procedure or CPU time.
- The runtime's own diagnostics, and the `ps` child's storage report, are
  written as text instead of EBCDIC: a stdout or stderr that is a regular file
  is tagged ISO8859-1 at startup, so `make check > log 2>&1` gets readable
  text. An interactive `make check` still has the runtime write its report
  straight at the terminal, which is the runtime's own choice of descriptor
  and not something `emit()` can convert.
- The source follows `C-PROGRAMMING-STANDARDS.md`: C23 (`nullptr`,
  `constexpr` widths, `static_assert`), a Doxygen block on every function,
  type and global, `-Wstrict-prototypes -Wmissing-prototypes`, and
  `make format` / `make tidy` targets.

## 1.1.0

Rewritten to read the system directly, and packaged as a zopen port. This is
the first release since 1.0.0; the entries below are the changes since then.

- A `buildenv` makes the tree a zopen port: `zopen build` fetches the release
tarball, builds with the zopen clang, runs `make check` and installs under
`$ZOPEN_INSTALL_DIR`. The stable port and the GitHub release are the same
archive.
- The session table is sized from `ASVTMAXU` plus the number of processes,
  and rows are no longer collapsed by ASID, so separate sessions that share an
  address space (`_BPX_SHAREAS`) are all listed.
- Rewritten without ZOAU and without a console display. Sessions are read
  straight out of common storage, walking CVT -> ASVT -> ASCB, which needs no
  APF authorization, no supervisor state and no key zero; SSH sessions come
  from `w_getpsent()` and their address space id from `ps -o pid,xasid`. The
  ZOAU shared library, `LIBPATH` and the `AC=1`/`extattr +a` install are gone.
- Only sessions are listed. Started tasks, OMVS daemons and the processes
  inside a session no longer appear as rows, so the table answers "who is
  logged on" rather than "what is running".
- `TYPE` is one of three: `TSO/E`, `z/OSMF` or `SSH`. `z/OSMF` is a TSO/E
  session whose logon procedure is the z/OSMF one (`IZUFPROC` by default, per
  the z/OSMF Configuration Guide's `COMMONPROC`/`FILEPROC`), which is how
  z/OSMF actually logs a user on; it is not a separate kind of session.
- `JOBNAME` and `LOGONPROC` are separate columns: `ASCBJBNI` is the job name
  (falling back to `ASCBJBNS` when it is blank), and the logon procedure comes
  from the session's CSCB (`CHCLS`), not from `ASCBJBNS`.
- `CPU` adds `ASSBASST` to `ASCBEJST` + `ASCBSRBT` and converts TOD units with
  `>> 12`; the earlier code multiplied by 1024, overstating CPU time by 2^22.
- The ASVT walk validates each ASCB, and a fault while reading a terminated
  address space skips that row instead of abending. All tables are allocated
  after the scans that size them, so no fixed ceiling is left behind.
- `SSH` rows come from the process tree (parent `sshd`, child not `sshd`), not
  from `-R`, so OpenSSH 9.8's `sshd-session` and unauthenticated preauth
  children are handled. Rows join to the ASCB by ASID.
- Output follows the zopen character-set convention: files are tagged
  ISO8859-1 (CCSID 819) and receive ASCII; terminals, pipes and EBCDIC files
  are IBM-1047 with the runtime converting from ASCII (`F_CONTROL_CVT`). The
  same tag drives how `ps` output is read.
- Requires z/OS 2.5 or later. Revises the tooling docs, CI comment and issue
  templates to drop ZOAU and the old console displays.
- The README lists what the table does not show: session start time, JES job
  id, frames, swap state, CEA application tag and the SSH tty/remote host.

## 1.0.0

First release.

- Lists TSO/E sessions from `DISPLAY TS,A` and SSH sessions from
  `DISPLAY OMVS,A=ALL`, through the ZOAU shared library vector rather than a
  shell call to `opercmd`: user, session type, status, address space id, pid,
  job id, CPU time, elapsed time, service class, priority and region.
- `CPU` for an SSH session comes from `CT_SECS` on its own OMVS process; both
  it and the TSO/E `CT` print as seconds.milliseconds.
- `PROCS` counts the processes below the session's pid, since each z/OS fork
  gets its own address space.
- `USER` is the display's `USERID=`, which is not always the job name.
- Started tasks are dropped: the `sshd` listener process is recognised by its
  parent being init, and its daemon account is left out.
- Output leaves with `write(2)` in the character set the destination expects,
  and `--help` / `--version` / errors take the same path.
- Builds with IBM Open XL C/C++ 2.2 (clang 21.1), `-std=c17 -O3 -m64`, ASCII
  character mode; `make list` writes a compiler listing.
