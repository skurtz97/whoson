#!/bin/sh
# SPDX-License-Identifier: MIT
#
# Read the Language Environment heap storage diagnostics report of one
# process and fail when any storage it left allocated was obtained by the
# program itself.
#
# Usage: sh tests/heapchk.sh DUMPDIR PID
#
# The program has to have run with HEAPCHK's call-depth suboption set, e.g.
# _CEE_RUNOPTS="HEAPCHK(ON,1,0,10,0),HEAPPOOLS(OFF)", and _CEE_DMPTARG=DUMPDIR:
# at normal termination LE then writes CEEDUMP.<date>.<time>.<pid> there, with
# a "Heap Storage Diagnostics" section listing every block not freed, each with
# a traceback (z/OS Language Environment Programming Reference, HEAPCHK;
# Debugging Guide, "Diagnosing storage leak problems"). Child processes inherit
# the options and write dumps of their own, so the dump is chosen by PID.
#
# The runtime keeps some storage until the enclave ends (locale tables, DLL
# initialisation, the block popen() keeps after pclose()), and those show up
# too. What decides is who asked for the block: skipping LE's own heap-get
# frames (CELQV*, CEEV*, CELQCZST) and the C allocation entry points
# (malloc, calloc, realloc, strdup, ...), the next frame is the caller. When
# that frame is in the program's own load module -- "*PATHNAM" for a program
# run from the file system -- the program leaked it. Otherwise the runtime
# did, and it is listed as such but does not fail.
#
# Exit status: 0 clean, 1 leaks, 2 no report (HEAPCHK was not in effect or the
# program did not end normally).
set -u
dir=$1
pid=$2

dump=
for f in "$dir"/CEEDUMP.*."$pid"; do
    [ -f "$f" ] && dump=$f
done
if [ -z "$dump" ]; then
    echo "heapchk: no CEEDUMP for pid $pid in $dir"
    exit 2
fi

awk -v dump="$dump" '
function skip(name) {
    if (name ~ /^CELQV/ || name ~ /^CEEV/ || name == "CELQCZST")
        return 1
    if (name == "malloc" || name == "calloc" || name == "realloc" ||
        name == "strdup" || name == "strndup" || name == "aligned_alloc" ||
        name == "posix_memalign" || name == "__malloc31" ||
        name == "__malloc24")
        return 1
    return 0
}
function frame(name, mod) {
    if (decided || skip(name))
        return
    decided = 1
    owner = mod
    caller = name
}
function finish() {
    if (!inentry)
        return
    if (owner == "*PATHNAM") {
        leaks++
        printf "heapchk: leak of %d bytes at %s, from %s:%s\n", \
            len, stg, caller, trace
    } else {
        runtime++
    }
    inentry = 0
}
/Heap Storage Diagnostics/ { insec = 1; seen = 1; next }
!insec { next }
/CEE3846I|Additional Language Specific/ { finish(); insec = 0; next }
/Stg Addr/ || /^CEE3DMP/ || /^ASID:/ || /^ *$/ { next }
{
    if (NF == 7 && $1 ~ /^[0-9A-F]+$/ && length($1) >= 8) {
        finish()
        inentry = 1
        decided = 0
        owner = ""
        caller = ""
        trace = ""
        stg = $1
        len = 0
        # The length is hexadecimal.
        h = $3
        for (i = 1; i <= length(h); i++)
            len = len * 16 + index("0123456789ABCDEF", substr(h, i, 1)) - 1
        frame($4, $7)
        trace = " " $4
        next
    }
    if (!inentry)
        next
    if (NF == 4) {
        frame($1, $4)
        trace = trace " " $1
    } else if (NF == 1) {
        pending = $1
    } else if (NF == 3 && pending != "") {
        frame(pending, $3)
        trace = trace " " pending
        pending = ""
    }
}
END {
    finish()
    if (!seen) {
        print "heapchk: " dump " has no Heap Storage Diagnostics section"
        exit 2
    }
    printf "heapchk: %d leaked by the program, %d kept by the runtime\n", \
        leaks, runtime
    exit leaks ? 1 : 0
}
' "$dump"
