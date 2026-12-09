#!/bin/sh
# SPDX-License-Identifier: MIT
#
# Build and test whoson on a z/OS system through its zopen port (buildenv),
# over ssh, and bring the test log back. This is how whoson is tested before
# a release, and how its published test counts are produced.
#
# Usage: sh ci/cbt.sh [dev|stable] [SSH-DESTINATION]
#
#   dev     (default) the commit HEAD names (git archive), or with
#           WHOSON_CI_WORKTREE=1 the working tree as it is. It is copied into
#           a directory of its own under ~/tmp on the z/OS side and built in
#           place: zopen build --build DEV with ZOPEN_DEV_TYPE=LOCAL.
#   stable  only buildenv is copied; zopen build fetches the release archive
#           ZOPEN_STABLE_URL names and builds that, exactly as the port will.
#           Run it after publishing a release, to test what was published.
#
# Either way zopen installs into a scratch directory with --no-set-active, so
# the system's active whoson is not touched, and the work directory is
# removed afterwards whatever happened. zopen runs the check step (`make
# check`, tests/run.sh) and judges it with buildenv's zopen_check_results.
#
# Writes, under build/ci:
#   check.log   the check step's log, as zopen kept it (ASCII)
#   zopen.log   zopen build's own output
#   status      zopen build's exit status on z/OS
# then runs ci/report.sh on check.log, which prints the counts and writes
# junit.xml, summary.md and counts beside it. The exit status is non-zero if
# zopen build failed or the report did.
# shellcheck disable=SC2029,SC2329
# $remote is meant to expand here; $HOME is escaped to expand on z/OS.
set -eu

line=${1:-dev}
dest=${2:-cbt}
case $line in
dev) zline=DEV ;;
stable) zline=STABLE ;;
*)
    echo "usage: sh ci/cbt.sh [dev|stable] [SSH-DESTINATION]" >&2
    exit 2
    ;;
esac
top=$(git rev-parse --show-toplevel)
cd "$top"
outdir=$top/build/ci
rm -rf "$outdir"
mkdir -p "$outdir"
tarball=$outdir/src.tar

if [ "$line" = stable ]; then
    tar cf "$tarball" buildenv
    what="the release archive buildenv names ($(sed -n 's/^WHOSON_VERSION="\(.*\)"/\1/p' buildenv))"
elif [ "${WHOSON_CI_WORKTREE:-0}" = 1 ]; then
    git ls-files -co --exclude-standard | tar cf "$tarball" -T -
    what="working tree of $(git rev-parse --short HEAD)"
else
    git archive --format=tar -o "$tarball" HEAD
    what="commit $(git rev-parse --short HEAD)"
fi

# One directory per run, so runs never share state.
id=$(date +%Y%m%d%H%M%S)-$$
remote="tmp/whoson-ci-$id"
cleanup() {
    ssh "$dest" "rm -rf \"\$HOME/$remote\" \"\$HOME/$remote-install\"" \
        >/dev/null 2>&1 || true
}
trap cleanup EXIT
trap 'exit 1' HUP INT TERM

echo "ci: zopen build of the $what on $dest in ~/$remote"
ssh "$dest" "mkdir -p \"\$HOME/$remote\""
scp -q "$tarball" "$dest:$remote/src.tar"

# The archive must arrive byte for byte: an ssh session to z/OS can convert
# text on the way, and a converted tar would test something else. cksum is
# POSIX, so both ends compute the same CRC.
here=$(cksum <"$tarball" | awk '{ print $1, $2 }')
there=$(ssh "$dest" "cksum <\"\$HOME/$remote/src.tar\"" | awk '{ print $1, $2 }')
if [ "$here" != "$there" ]; then
    echo "ci: the archive changed in transit ($here here, $there there)" >&2
    exit 1
fi

# git archive records every file as owned by root; `tar xo` gives them to
# the user extracting, who can then tag them (a privileged user would
# otherwise restore root's ownership, and chtag would be refused).
# Sources are ISO8859-1; a file untagged on z/OS is read as EBCDIC. A
# non-interactive ssh session has no zopen environment until zopen-config is
# sourced. Logs are written to files and printed afterwards: that way they
# arrive in ASCII, whatever the session does to a program writing to it.
set +e
ssh "$dest" ". /usr/local/zopen/etc/zopen-config >/dev/null 2>&1
    cd \"\$HOME/$remote\" &&
    tar xof src.tar && tar tf src.tar | grep -v '/\$' | xargs chtag -tc ISO8859-1 &&
    rm src.tar &&
    ZOPEN_DEV_TYPE=LOCAL ZOPEN_INSTALL_DIR=\"\$HOME/$remote-install\" \\
        zopen build --build $zline --no-set-active >zopen.log 2>&1
    echo \$? >status"
transport=$?
ssh "$dest" "cd \"\$HOME/$remote\" && cat status" >"$outdir/status" 2>/dev/null
ssh "$dest" "cd \"\$HOME/$remote\" && cat zopen.log" >"$outdir/zopen.log" 2>/dev/null
ssh "$dest" "cd \"\$HOME/$remote\" && f=\$(ls log.$zline/*_check.log 2>/dev/null | tail -1) &&
    cat \"\$f\"" >"$outdir/check.log" 2>/dev/null
set -e

status=$(cat "$outdir/status" 2>/dev/null || echo '?')
if [ ! -s "$outdir/check.log" ]; then
    echo "ci: no check log (ssh status $transport, zopen build status $status)" >&2
    tail -20 "$outdir/zopen.log" >&2 2>/dev/null || true
    exit 1
fi
echo "ci: zopen build on $dest exited $status"
rc=0
sh "$top/ci/report.sh" "$outdir/check.log" || rc=1
[ "$status" = 0 ] || rc=1
exit $rc
