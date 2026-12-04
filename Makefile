# SPDX-License-Identifier: MIT OR Apache-2.0 OR BSD-2-Clause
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
VERSION   = 1.17
CCDIR     = /usr/lpp/IBM/cnw/v2r2/openxl/bin
CC        = $(CCDIR)/ibm-clang
CPPFLAGS  = -D_XOPEN_SOURCE=600 -D_POSIX_C_SOURCE=200809L -D_ALL_SOURCE \
	    -D_EXT -D_OPEN_SYS -D_OPEN_SYS_FILE_EXT=1 \
	    -DWHOSON_VERSION=\"$(VERSION)\"
CFLAGS    = -std=c23 -O3 -m64 -mzos-target=zosv2r5 -fzos-le-char-mode=ascii \
	    -Wall -Wextra -Wpedantic -Wshadow -Wconversion \
	    -Wstrict-prototypes -Wmissing-prototypes
CEEOPTS   = HEAPCHK(ON,1,32),RPTSTG(ON),FILETAG(AUTOCVT,AUTOTAG),POSIX(ON)

.PHONY: all install check listing list format tidy clean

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

# CEE's heap checker catches overruns; RPTSTG prints the storage report at
# exit, which is how leaks show up without a debugger.
install: whoson
	mkdir -p $(BINDIR)
	cp whoson $(BINDIR)/whoson
	chmod 755 $(BINDIR)/whoson

# The two gates that run off-platform, named as the standards document asks.
# tidy needs the z/OS headers, so it only runs on z/OS.
format:
	clang-format -i whoson.c

tidy:
	clang-tidy whoson.c -- $(CPPFLAGS) -std=c23

# tests/tagging.sh arrives untagged from git, and sh reads a script as text,
# so the file has to be tagged before the recipe can run it.
check: whoson
	_CEE_RUNOPTS="$(CEEOPTS)" ./whoson
	chtag -tc819 tests/tagging.sh
	sh tests/tagging.sh ./whoson

# Deleted by name pattern, not by an enumerated list: the bare product, any
# variant beside it, ad-hoc objects, a log a run was redirected into, and the
# listing intermediates. whoson.c is the one whoson* name that must survive.
clean:
	rm -f whoson whoson-* *.o *.txt *.json *.listing
