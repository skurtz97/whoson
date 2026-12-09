# SPDX-License-Identifier: MIT
# SPDX-FileCopyrightText: 2026 Sean Kurtz
# shellcheck disable=SC2283
# ^ cleaners lint this file as shell; `NAME = value` is make syntax.
#
# whoson - build for z/OS with IBM Open XL C/C++ (ibm-clang).
#
# No external library: session data is read straight out of common storage
# (CVT -> ASVT -> ASCB), which needs no authorization, so there is no ZOAU
# import member and no LIBPATH to set at run time.
#
# -mzos-target=zosv3r1: whoson is built for, and tested on, z/OS 3.1. The
# binary may use what 3.1 provides, so it needs 3.1 or later to run.
#
# -m64 is here for one reason: the ASCII character mode below is only
# accepted by the 64-bit target. The default 31-bit target is standard
# linkage (s390-ibm-zos-stdlink) and rejects it with "option
# '-fzos-le-char-mode=ascii' is incompatible with target triple". Nothing in
# the source needs 64 bits - the control block pointers are 32-bit - so if
# the ASCII mode is ever dropped, -m64 goes with it.
#
# ASCII character mode is deliberate: the source is tagged ISO8859-1, so
# literals stay ASCII. Output is converted by the C runtime from the
# descriptor's tag (emit()): an untagged file is tagged ISO8859-1 (CCSID 819),
# a terminal, pipe or EBCDIC file IBM-1047, and the tag also tells read() what
# ps wrote. _OPEN_SYS and _OPEN_SYS_FILE_EXT expose __fchattr(), attrib_t and
# F_CONTROL_CVT.
#
# Every build is the release build: -O3, no -g, and a z/OS program object has
# no symbol table to remove.
#
# POSIX make syntax: z/OS has IBM's make as well as GNU make. Avoid ?=,
# which IBM's make does not accept; .PHONY is supported by both.

# ~/.local/bin is enough now that the program is not authorized; the install
# target stays overridable for a system-wide /usr/local/sbin copy.
PREFIX    = $(HOME)/.local
BINDIR    = $(PREFIX)/bin
# The release workflow refuses a tag that does not match this, and the binary
# reports it through --version.
VERSION   = 1.18
CCDIR     = /usr/lpp/IBM/cnw/v2r2/openxl/bin
CC        = $(CCDIR)/ibm-clang
CPPFLAGS  = -D_XOPEN_SOURCE=600 -D_POSIX_C_SOURCE=200809L -D_ALL_SOURCE \
	    -D_EXT -D_OPEN_SYS -D_OPEN_SYS_FILE_EXT=1 \
	    -DWHOSON_VERSION=\"$(VERSION)\"
CFLAGS    = -std=c23 -O3 -m64 -mzos-target=zosv3r1 -fzos-le-char-mode=ascii \
	    -Wall -Wextra -Wpedantic -Wshadow -Wconversion \
	    -Wstrict-prototypes -Wmissing-prototypes
# clang-tidy and cppcheck are zopen's; the analyzer is the compiler's own.
TIDY      = clang-tidy
CPPCHECK  = cppcheck
# zopen's clang-tidy parses the z/OS headers but not their va_list builtins;
# these map them to the generic ones so the file compiles for the analysis.
TIDYFLAGS = '-D__builtin_zos_va_start(a,b)=__builtin_va_start(a,b)' \
	    '-D__builtin_zos_va_end(a)=__builtin_va_end(a)'

.PHONY: all install check analyze listing list format tidy cppcheck \
	scan-build clean

all: whoson

whoson: whoson.c
	$(CC) $(CPPFLAGS) $(CFLAGS) -o $@ whoson.c

# Open XL 2.2 can write a listing of the compile, which the formatter shipped
# with it renders as pseudo assembly with offsets, grouped by function.  The
# binary and the listing come out of the same compile, so they cannot
# disagree; whoson.json is the intermediate the formatter reads.
listing:
	$(CC) $(CPPFLAGS) $(CFLAGS) -mzos-listing=json -mzos-listing-file-name=whoson.json -o whoson whoson.c
	"$$(dirname "$$(command -v $(CC))")/ibm-clang-listing-formatter" -o whoson.listing whoson.json

list: listing

install: whoson
	mkdir -p $(BINDIR)
	cp whoson $(BINDIR)/whoson
	chmod 755 $(BINDIR)/whoson

format:
	clang-format -i whoson.c tests/unit.c tests/leakprobe.c

# The test helpers are built with the program's own compiler and flags: the
# unit tests compile whoson.c itself (tests/unit.c), and leakprobe is the
# heap gate's negative control.
build/unit: whoson.c tests/unit.c
	mkdir -p build
	$(CC) $(CPPFLAGS) $(CFLAGS) -o $@ tests/unit.c

build/leakprobe: tests/leakprobe.c
	mkdir -p build
	$(CC) $(CPPFLAGS) $(CFLAGS) -O0 -o $@ tests/leakprobe.c

# The suite runs on z/OS only (tests/run.sh says what it covers). Scripts
# arrive untagged from a release tarball, and sh reads a script as text, so
# they are tagged first. _BPXK_AUTOCVT=ON makes the shell's own output
# readable in the ISO8859-1 pipe zopen logs the check step through.
check: whoson build/unit build/leakprobe
	chtag -tc819 tests/run.sh tests/heapchk.sh tests/tagging.sh
	env _BPXK_AUTOCVT=ON CC=$(CC) sh tests/run.sh ./whoson build/unit \
	    build/leakprobe $(VERSION)

# Static analysis, on z/OS: clang-tidy with .clang-tidy (its clang-analyzer-*
# checks included), cppcheck, and the compiler's own static analyzer. Each
# one fails the target on a finding. The analyzer's fixed-address check is
# off for the compiler run alone: reading fixed addresses is what whoson
# does, and tidy honours the NOLINT on the four accessors that do it.
analyze: tidy cppcheck scan-build

tidy:
	$(TIDY) --warnings-as-errors='*' whoson.c tests/unit.c tests/leakprobe.c \
	    -- $(CPPFLAGS) $(TIDYFLAGS) -std=c23 -m64

cppcheck:
	$(CPPCHECK) --enable=warning,style,portability,performance \
	    --check-level=exhaustive --inline-suppr --error-exitcode=1 -q \
	    --std=c11 '-Dnullptr=((void*)0)' -Dconstexpr=const -D__MVS__ \
	    -D__clang__ -DWHOSON_VERSION='"$(VERSION)"' \
	    --suppress=missingIncludeSystem whoson.c

scan-build:
	mkdir -p build
	$(CC) --analyze $(CPPFLAGS) -std=c23 -m64 -fzos-le-char-mode=ascii \
	    -Xanalyzer -analyzer-disable-checker=core.FixedAddressDereference \
	    -Xanalyzer -analyzer-werror -o build/whoson.plist whoson.c

# Deleted by name pattern, not by an enumerated list: the bare product, any
# variant beside it, ad-hoc objects, a log a run was redirected into, the
# listing intermediates, and build/ (test helpers, test scratch, CEEDUMPs).
# whoson.c is the one whoson* name that must survive.
clean:
	rm -rf build
	rm -f whoson whoson-* *.o *.txt *.json *.listing CEEDUMP.*
