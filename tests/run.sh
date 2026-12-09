#!/bin/sh
# SPDX-License-Identifier: MIT
#
# whoson's test suite, on z/OS. `make check` runs it as
#
#   env _BPXK_AUTOCVT=ON CC=ibm-clang sh tests/run.sh WHOSON UNIT LEAKPROBE VERSION
#
# with the binary under test, the unit-test binary (tests/unit.c), the heap
# gate's negative control (tests/leakprobe.c) and the version the Makefile
# says it built. _BPXK_AUTOCVT=ON makes this shell's output readable in the
# ISO8859-1 pipe zopen collects the check log through; CC is the compiler
# the static analysis targets use. Those targets are run with `make`: the
# Makefile is POSIX, so IBM's make and GNU make both do. (Passing $(MAKE)
# down would make GNU `make -n check` run the suite.)
#
# Five groups:
#   memory       the unit tests and every mode of whoson under the Language
#                Environment heap checker; a leak in the program's own code
#                or heap damage fails (tests/heapchk.sh). The gate is shown to
#                work on a program that leaks and overruns on purpose.
#   correctness  the unit tests (control blocks laid out by the test,
#                every error path), then the real table on this system: its
#                shape, its order, the SSH session this suite runs in, and the
#                options.
#   security     hostile arguments and environment, PATH and ENV hijacking,
#                closed descriptors, no free descriptor, an empty environment,
#                the program's file attributes, and the view of an
#                unprivileged user.
#   character    tests/tagging.sh: files are written ISO8859-1, pipes work.
#   analysis     make tidy, cppcheck and scan-build: clang-tidy, cppcheck and
#                the compiler's static analyzer, each clean. A tool that is
#                not installed is a skip, not a pass.
#
# Output is the contract CI and zopen read, so it does not change shape:
#   ok - GROUP: name
#   not ok - GROUP: name        followed by "#   reason" lines
#   ok - GROUP: name # SKIP why
# one line per test, the unit tests included (as "unit: name"), and last
#   whoson tests: P passed, S skipped, F failed
# which buildenv's zopen_check_results and ci/report.sh read. Exit status is
# 0 only when nothing failed.
#
# Scratch space is build/test under the source tree (zFS), never /tmp, which
# is memory on some systems; it is removed on success and kept on failure.
# shellcheck disable=SC2012,SC2016,SC3045
# ls -E/-l are read for z/OS attributes; ulimit -n is in z/OS sh.
set -u

if [ $# -ne 4 ]; then
    echo "usage: sh tests/run.sh WHOSON UNIT LEAKPROBE VERSION" >&2
    exit 2
fi
abspath() {
    case $1 in
    /*) echo "$1" ;;
    *) echo "$(pwd)/$1" ;;
    esac
}
W=$(abspath "$1")
U=$(abspath "$2")
L=$(abspath "$3")
V=$4
top=$(pwd)
out=$top/build/test
rm -rf "$out"
mkdir -p "$out/tmp" "$out/dumps" || exit 2
TMPDIR=$out/tmp
export TMPDIR
unset WHOSON_DEBUG WHOSON_ZOSMF_PROCS
# The runtime options zopen and z/OS UNIX set up: an untagged file a program
# creates is tagged with the program's character set, and the shell's own
# output is converted. Every run below uses them, the heap runs included.
BASEOPTS="FILETAG(AUTOCVT,AUTOTAG),POSIX(ON)"
_CEE_RUNOPTS=$BASEOPTS
export _CEE_RUNOPTS

pass=0
fail=0
skips=0

ok() {
    pass=$((pass + 1))
    echo "ok - $1"
}
notok() {
    fail=$((fail + 1))
    echo "not ok - $1"
    shift
    # z/OS sh with set -u refuses "$@" when it is empty.
    while [ $# -gt 0 ]; do
        echo "#   $1"
        shift
    done
}
skip() {
    skips=$((skips + 1))
    echo "ok - $1 # SKIP $2"
}
# check NAME CONDITION-COMMAND... : ok when the command succeeds.
check() {
    name=$1
    shift
    if "$@"; then ok "$name"; else notok "$name" "failed: $*"; fi
}

# The heap checker's options: check the heap at every call, report every
# block not freed with a 10-deep traceback, and turn heap pools off so
# individual blocks are checked (Programming Reference, HEAPCHK). RPTSTG
# writes the storage report to stderr, kept beside the dump for comparison
# between runs (STANDARDS.md 1.4).
CHKOPTS="$BASEOPTS,HEAPCHK(ON,1,0,10,0),HEAPPOOLS(OFF)"
HEAPOPTS="$CHKOPTS,RPTSTG(ON)"
hopts=$HEAPOPTS

# heaprun TAG CMD... : run CMD under the heap checker in its own dump
# directory, stdout and stderr to files; sets hstatus and hpid.
heaprun() {
    tag=$1
    shift
    hdir=$out/dumps/$tag
    mkdir -p "$hdir"
    # Tagged before the program writes: an ASCII program's output then reads
    # back as text, whether or not the runtime would have tagged it.
    : >"$hdir/stdout"
    : >"$hdir/stderr"
    chtag -tc ISO8859-1 "$hdir/stdout" "$hdir/stderr"
    # Run from the dump directory as well: a descendant that writes its dump
    # to the working directory instead of _CEE_DMPTARG (the unit tests'
    # stand-in for ps does) then still writes it here, not into the tree.
    _CEE_DMPTARG=$hdir _CEE_RUNOPTS=$hopts \
        sh -c 'cd "$0" && echo $$ >pid && exec "$@"' "$hdir" "$@" \
        >>"$hdir/stdout" 2>>"$hdir/stderr"
    hstatus=$?
    hpid=$(cat "$hdir/pid")
}

# heapgate NAME : the last heaprun ended normally and leaked nothing.
heapgate() {
    if [ "$hstatus" -ge 128 ]; then
        notok "$1" "ended by signal or abend, status $hstatus (heap damage?)"
        return
    fi
    report=$(sh "$top/tests/heapchk.sh" "$hdir" "$hpid")
    case $? in
    0) ok "$1" ;;
    1) notok "$1" "$report" ;;
    *) notok "$1" "no heap report: $report" ;;
    esac
}

echo "# whoson $V on $(uname -s) $(uname -r).$(uname -v) $(uname -n)"

# ---------------------------------------------------------------------------
# memory: the gate itself

heaprun probe-leak "$L" leak
r=$(sh "$top/tests/heapchk.sh" "$hdir" "$hpid")
if [ $? -eq 1 ]; then
    case $r in
    *probe_alloc*) ok "memory: heap gate reports a deliberate leak" ;;
    *) notok "memory: heap gate reports a deliberate leak" \
        "leak found but not attributed to probe_alloc: $r" ;;
    esac
else
    notok "memory: heap gate reports a deliberate leak" "$r"
fi
heaprun probe-clean "$L" clean
heapgate "memory: heap gate passes a program that frees"
heaprun probe-overrun "$L" overrun
if [ "$hstatus" -ne 0 ]; then
    ok "memory: heap checker stops a heap overrun (status $hstatus)"
else
    notok "memory: heap checker stops a heap overrun" "status 0"
fi

# ---------------------------------------------------------------------------
# correctness and memory: the unit tests, under the heap checker

# Without RPTSTG: the unit tests' stand-in for ps is a shell, which inherits
# the options and would print its storage report into the stderr the tests
# compare.
hopts=$CHKOPTS
heaprun unit "$U"
hopts=$HEAPOPTS
ufile=$hdir/stdout
up=$(awk '/^unit: / { print $2 }' "$ufile")
uf=$(awk '/^unit: / { print $4 }' "$ufile")
if [ -z "$up" ]; then
    notok "unit tests ran" "no summary, status $hstatus" \
        "$(tail -5 "$ufile")"
else
    # Every unit test counts as a test of its own, in the suite's format.
    awk '
        /^ok [0-9]+ - / { sub(/^ok [0-9]+ - /, ""); print "ok - unit: " $0 }
        /^not ok [0-9]+ - / {
            sub(/^not ok [0-9]+ - /, ""); print "not ok - unit: " $0
        }
        /^#/ { print }
    ' "$ufile"
    pass=$((pass + up))
    fail=$((fail + uf))
    if [ "$uf" -ne 0 ] || [ "$hstatus" -ne 0 ]; then
        notok "unit tests exit status" "status $hstatus, $uf failed"
    fi
fi
heapgate "memory: unit tests leak nothing and damage no heap"

# ---------------------------------------------------------------------------
# memory: whoson itself, in every mode

heaprun table "$W"
heapgate "memory: table"
heaprun help "$W" --help
heapgate "memory: --help"
heaprun version "$W" --version
heapgate "memory: --version"
heaprun badarg "$W" --bogus
heapgate "memory: unknown argument"
WHOSON_DEBUG=1 WHOSON_ZOSMF_PROCS=A,B,IZUFPROC heaprun debug "$W"
heapgate "memory: WHOSON_DEBUG and WHOSON_ZOSMF_PROCS"
# An error path on the live system: with no descriptor free, popen() fails.
# The shell keeps the pid through both execs, so the dump is still found.
heaprun nofd sh -c 'ulimit -n 3 && exec "$0"' "$W"
if [ "$hstatus" -eq 1 ]; then
    heapgate "memory: error path (no free descriptor)"
else
    notok "memory: error path (no free descriptor)" "status $hstatus, want 1"
fi

# ---------------------------------------------------------------------------
# correctness: the real table

t=$out/table.txt
"$W" >"$t" 2>"$out/table.err"
st=$?
check "table: exit status 0" [ "$st" -eq 0 ]
check "table: nothing on stderr" [ ! -s "$out/table.err" ]
hdr=$(head -1 "$t")
check "table: header" [ "$hdr" = "USER     TYPE   ASID JOBNAME  LOGONPROC  PID      CPU" ]

# Columns (print_rows): USER 1-8, TYPE 10-15, ASID 17-20, JOBNAME 22-29,
# LOGONPROC 31-40, PID 42-49, CPU from 51.
bad=$(awk 'NR > 1 {
    line = $0
    u = substr(line, 1, 8); ty = substr(line, 10, 6); as = substr(line, 17, 4)
    pid = substr(line, 42, 8); cpu = substr(line, 51)
    sub(/ +$/, "", ty); sub(/ +$/, "", pid)
    why = ""
    if (length(line) < 55) why = "short"
    else if (ty != "TSO/E" && ty != "z/OSMF" && ty != "SSH") why = "type " ty
    else if (as !~ /^[0-9A-F][0-9A-F][0-9A-F][0-9A-F]$/ && as != "-   ") why = "asid " as
    else if (cpu !~ /^[0-9]+\.[0-9][0-9]s$/ && cpu !~ /^[0-9]+m[0-5][0-9]s$/ &&
             cpu !~ /^[0-9]+h[0-5][0-9]m$/ && cpu !~ /^[0-9]+d[0-2][0-9]h$/) why = "cpu " cpu
    else if (ty == "SSH" && pid !~ /^[0-9]+$/) why = "ssh pid " pid
    else if (ty != "SSH" && pid != "-") why = "tso pid " pid
    else if (ty != "SSH" && as == "-   ") why = "tso without asid"
    else if (substr(line, 9, 1) != " " || substr(line, 16, 1) != " " ||
             substr(line, 21, 1) != " " || substr(line, 30, 1) != " " ||
             substr(line, 41, 1) != " " || substr(line, 50, 1) != " ") why = "columns"
    if (why != "") { print NR ": " why ": " line; exit }
}' "$t")
check "table: every row well formed" [ -z "$bad" ]
[ -n "$bad" ] && echo "#   $bad"

order=$(awk '
function hex(s,    i, n) {
    n = 0
    for (i = 1; i <= length(s); i++)
        n = n * 16 + index("0123456789ABCDEF", substr(s, i, 1)) - 1
    return n
}
NR > 1 {
    as = substr($0, 17, 4)
    a = (as == "-   ") ? 0 : hex(as)
    key = sprintf("%-8s %05d %010d", substr($0, 1, 8), a, substr($0, 42, 8) + 0)
    if (NR > 2 && key < prev) { print NR ": " $0; exit }
    prev = key
}' "$t")
check "table: sorted by user, ASID, pid" [ -z "$order" ]

# The SSH session this suite runs in: the ancestor whose parent is sshd.
me=$$
login=
while [ "$me" -gt 1 ] 2>/dev/null; do
    parent=$(ps -o ppid= -p "$me" 2>/dev/null | tr -d ' ')
    [ -z "$parent" ] && break
    pcomm=$(ps -o comm= -p "$parent" 2>/dev/null)
    case $pcomm in
    */sshd | sshd | */sshd-session | sshd-session)
        login=$me
        break
        ;;
    esac
    me=$parent
done
if [ -n "$login" ]; then
    asid=$(ps -o xasid= -p "$login" | tr -d ' ' | tr '[:lower:]' '[:upper:]')
    row=$(awk -v p="$login" 'substr($0, 10, 3) == "SSH" && substr($0, 42, 8) + 0 == p' "$t")
    if [ -z "$row" ]; then
        notok "table: lists this suite's own SSH session (pid $login)" \
            "$(ps -o pid,ppid,xasid,comm -p "$login")" "$(cat "$t")"
    else
        ok "table: lists this suite's own SSH session (pid $login)"
        # Both in hex; compare without leading zeros.
        ras=$(echo "$row" | awk '{ s = substr($0, 17, 4); sub(/^0+/, "", s); print s }')
        want=$(echo "$asid" | awk '{ sub(/^0+/, ""); print }')
        check "table: its ASID matches ps ($want)" [ "$ras" = "$want" ]
        ruser=$(echo "$row" | awk '{ print $1 }')
        check "table: its user is $(id -un | cut -c1-8)" \
            [ "$ruser" = "$(id -un | cut -c1-8)" ]
    fi
else
    skip "table: lists this suite's own SSH session" "not run under sshd"
fi

# Twenty runs back to back while address spaces come and go.
n=0
i=0
while [ $i -lt 20 ]; do
    "$W" >"$out/loop.txt" 2>&1 || n=$((n + 1))
    [ "$(head -1 "$out/loop.txt")" = "$hdr" ] || n=$((n + 1))
    i=$((i + 1))
done
check "table: 20 consecutive runs all succeed" [ "$n" -eq 0 ]

# ---------------------------------------------------------------------------
# correctness: options

# Through z/OS sh's command substitution, which collects the output in an
# unlinked temporary file and reads it back as EBCDIC.
vout=$("$W" --version)
check "options: \$(whoson --version) is $V" [ "$vout" = "whoson $V" ]
vout=$("$W" -V)
check "options: -V is $V" [ "$vout" = "whoson $V" ]
"$W" --help >"$out/help.txt" 2>&1
st=$?
check "options: --help exits 0" [ "$st" -eq 0 ]
check "options: --help shows usage" [ "$(head -1 "$out/help.txt")" = "usage: whoson [--help | --version]" ]
"$W" -h >"$out/h.txt" 2>&1
check "options: -h is --help" cmp -s "$out/help.txt" "$out/h.txt"
"$W" --nope >"$out/bad.out" 2>"$out/bad.err"
st=$?
check "options: unknown argument exits 1" [ "$st" -eq 1 ]
check "options: unknown argument writes no stdout" [ ! -s "$out/bad.out" ]
check "options: unknown argument is named on stderr" \
    [ "$(head -1 "$out/bad.err")" = "whoson: unknown argument: --nope" ]

WHOSON_DEBUG=1 "$W" >"$out/dbg.out" 2>"$out/dbg.err"
ntso=$(awk 'NR > 1 && (substr($0, 10, 5) == "TSO/E" || substr($0, 10, 6) == "z/OSMF")' "$out/dbg.out" | awk 'END { print NR }')
ndbg=$(awk '/^whoson: ASID / ' "$out/dbg.err" | awk 'END { print NR }')
check "options: WHOSON_DEBUG, one line per TSO/E space ($ntso)" [ "$ntso" -eq "$ndbg" ]
check "options: WHOSON_DEBUG leaves the table alone" [ "$(head -1 "$out/dbg.out")" = "$hdr" ]

proc=$(awk 'NR > 1 && substr($0, 10, 5) == "TSO/E" { p = substr($0, 31, 10); sub(/ +$/, "", p); if (p != "-") { print p; exit } }' "$t")
if [ -n "$proc" ]; then
    WHOSON_ZOSMF_PROCS="X, $proc ,Y" "$W" >"$out/zosmf.txt"
    n=$(awk -v p="$proc" 'NR > 1 { q = substr($0, 31, 10); sub(/ +$/, "", q); if (q == p && substr($0, 10, 5) == "TSO/E") print }' "$out/zosmf.txt" | awk 'END { print NR }')
    check "options: WHOSON_ZOSMF_PROCS reclassifies $proc" [ "$n" -eq 0 ]
else
    skip "options: WHOSON_ZOSMF_PROCS reclassifies" "no TSO/E session logged on"
fi

# ---------------------------------------------------------------------------
# security

"$W" '%n%n%s%s%x' >"$out/fmt.out" 2>"$out/fmt.err"
st=$?
r=$(head -1 "$out/fmt.err")
check "security: a format string argument is printed, not interpreted" \
    [ "$st:$r" = "1:whoson: unknown argument: %n%n%s%s%x" ]

big=$(awk 'BEGIN { s = "A"; while (length(s) < 100000) s = s s; print s }')
"$W" "$big" >/dev/null 2>"$out/big.err"
st=$?
sz=$(wc -c <"$out/big.err" | tr -d ' ')
check "security: a 128 KB argument fails cleanly" [ "$st" -eq 1 ]
check "security: its message is bounded ($sz bytes)" [ "$sz" -lt 1200 ]

WHOSON_ZOSMF_PROCS=$big "$W" >/dev/null 2>&1
check "security: a 128 KB WHOSON_ZOSMF_PROCS is harmless" [ $? -eq 0 ]

# PATH, ENV and IFS cannot redirect what whoson runs: /bin/ps and /bin/sh are
# named by absolute path, and the shell popen() starts is not interactive.
evil=$out/evil
mkdir -p "$evil"
for prog in ps sh cat awk; do
    printf '#!/bin/sh\ntouch "%s/ran-%s"\necho "PID ASID"\necho "1 1"\n' \
        "$evil" "$prog" >"$evil/$prog"
    chmod 755 "$evil/$prog"
done
printf 'touch "%s/ran-env"\n' "$evil" >"$evil/envfile"
PATH=$evil:$PATH ENV=$evil/envfile IFS=/ "$W" >"$out/evil.txt" 2>&1
st=$?
ran=$(ls "$evil" | awk '/^ran-/')
check "security: PATH, ENV and IFS do not change what runs" [ "$st:$ran" = "0:" ]
check "security: and the table is the same shape" \
    [ "$(head -1 "$out/evil.txt")" = "$hdr" ]

env -i "$W" >"$out/envi.txt" 2>&1
st=$?
check "security: runs with an empty environment" \
    [ "$st:$(head -1 "$out/envi.txt")" = "0:$hdr" ]

"$W" >&- 2>"$out/closed.err"
st=$?
check "security: closed stdout is an error, not a crash (status $st)" [ "$st" -eq 1 ]
"$W" --bogus 2>&- >/dev/null
st=$?
check "security: closed stderr is not a crash (status $st)" [ "$st" -eq 1 ]
"$W" <&- >/dev/null 2>&1
check "security: closed stdin does not matter" [ $? -eq 0 ]

# An ignored SIGCHLD survives exec; whoson must still collect ps.
(trap '' CHLD && exec "$W") >"$out/chld.txt" 2>&1
st=$?
check "security: an inherited ignored SIGCHLD does not break it" \
    [ "$st:$(head -1 "$out/chld.txt")" = "0:$hdr" ]

(ulimit -n 3 && exec "$W") >/dev/null 2>"$out/nofd.err"
st=$?
check "security: no free descriptor fails cleanly (status $st)" [ "$st" -eq 1 ]

# The program asks for no privilege: no set-ID bits, no APF authorization,
# not program controlled, no shared library or shared address space flag.
perm=$(ls -l "$W" | awk '{ print $1 }')
case $perm in
*s* | *S*) notok "security: no setuid or setgid bit" "$perm" ;;
*) ok "security: no setuid or setgid bit ($perm)" ;;
esac
ext=$(ls -E "$W" | awk '{ print $2 }')
case $ext in
*a* | *p*) notok "security: not APF-authorized or program controlled" "extattr $ext" ;;
*) ok "security: not APF-authorized or program controlled ($ext)" ;;
esac

# An unprivileged user: the TSO/E half reads common storage and works the
# same; the SSH half sees only what w_getpsent() lets that user see, so no
# other user's SSH session appears (README, Requirements).
if (cd / && su -s ZASHTST -c true) </dev/null >/dev/null 2>&1; then
    chmod 755 "$out" "$top/build" 2>/dev/null
    (cd / && su -s ZASHTST -c "\"$W\"") </dev/null >"$out/unpriv.txt" 2>"$out/unpriv.err"
    st=$?
    check "security: unprivileged user, exit 0" [ "$st" -eq 0 ]
    check "security: unprivileged user, same header" [ "$(head -1 "$out/unpriv.txt")" = "$hdr" ]
    other=$(awk 'NR > 1 && substr($0, 10, 3) == "SSH" && $1 != "ZASHTST"' "$out/unpriv.txt")
    check "security: unprivileged user sees no other user's SSH session" [ -z "$other" ]
    # TSO/E rows come from common storage; compare the sets of ASIDs, and
    # retry once in case someone logged on or off in between.
    tsoset() { awk 'NR > 1 && substr($0, 10, 3) != "SSH" { print substr($0, 17, 4) }' "$1" | sort; }
    same=no
    for _ in 1 2 3; do
        "$W" >"$out/priv.txt" 2>/dev/null
        (cd / && su -s ZASHTST -c "\"$W\"") </dev/null >"$out/unpriv.txt" 2>/dev/null
        if [ "$(tsoset "$out/priv.txt")" = "$(tsoset "$out/unpriv.txt")" ]; then
            same=yes
            break
        fi
    done
    check "security: unprivileged user sees the same TSO/E sessions" [ "$same" = yes ]
else
    skip "security: unprivileged user" "su -s ZASHTST not available"
fi

# ---------------------------------------------------------------------------
# character sets

chtag -tc ISO8859-1 "$top/tests/tagging.sh" 2>/dev/null
if sh "$top/tests/tagging.sh" "$W" >"$out/tagging.txt" 2>&1; then
    ok "character: tests/tagging.sh"
else
    notok "character: tests/tagging.sh" "$(cat "$out/tagging.txt")"
fi
# zopen's setting, _TAG_REDIR_OUT=txt: the pipe is marked text with no
# CCSID, and an IBM reader tags it IBM-1047 when it starts. whoson writes
# EBCDIC there; 1.17 let the runtime tag the pipe 819 at that first write,
# so a reader that started later took the EBCDIC for ASCII. That order is a
# race in real use (a third of the runs under zopen-build); here the reader
# is made to start a second late, so the test is deterministic.
for reader in "grep -q JOBNAME" "awk -v h=\"\$2\" 'NR == 1 { ok = (\$0 == h) } END { exit !ok }'"; do
    _TAG_REDIR_IN=txt _TAG_REDIR_OUT=txt \
        sh -c "\"\$1\" | { sleep 1; $reader; }" sh "$W" "$hdr"
    st=$?
    check "character: a pipe under _TAG_REDIR_OUT=txt, read late (${reader%% *})" \
        [ "$st" -eq 0 ]
done

# Compared inside awk, and judged by its exit status alone: under zopen's
# _TAG_REDIR_OUT=txt, capturing awk's own output converts it a second time,
# which would test the capture rather than whoson.
check "character: the header survives a pipe" \
    sh -c '"$1" | awk -v h="$2" "NR == 1 { ok = (\$0 == h) } END { exit !ok }"' \
    sh "$W" "$hdr"

# ---------------------------------------------------------------------------
# analysis: the Makefile's targets, so a finding here is the same finding a
# developer gets from `make analyze`.

# analysis NAME TOOL TARGET
analysis() {
    if ! command -v "$2" >/dev/null 2>&1; then
        skip "analysis: $1" "$2 is not installed"
        return
    fi
    if (cd "$top" && make CC="${CC:-ibm-clang}" "$3") >"$out/$3.txt" 2>&1; then
        ok "analysis: $1"
    else
        notok "analysis: $1" "$(awk '/warning:|error:|style:|portability:|performance:/ { print; n++ } n == 20 { exit }' "$out/$3.txt")"
    fi
}
analysis "clang-tidy, .clang-tidy, warnings are errors" clang-tidy tidy
analysis "cppcheck, exhaustive" cppcheck cppcheck
analysis "compiler static analyzer" "${CC:-ibm-clang}" scan-build

# ---------------------------------------------------------------------------
# hygiene: what the suite ran must not leave dumps in the source tree.

stray=$(ls "$top" | awk '/^CEEDUMP\./' | awk 'END { print NR }')
check "hygiene: no CEEDUMP left in the source tree ($stray)" [ "$stray" -eq 0 ]

echo "whoson tests: $pass passed, $skips skipped, $fail failed"
if [ "$fail" -eq 0 ]; then
    rm -rf "$out"
    exit 0
fi
echo "# kept for inspection: $out"
exit 1
