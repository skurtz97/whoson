#!/bin/sh
# SPDX-License-Identifier: MIT
#
# Cut a whoson release by hand, after testing it on z/OS through buildenv.
#
# Usage: sh ci/release.sh [SSH-DESTINATION]      (default: cbt)
#
# Run on main, at the commit to release. In order, and stopping at the first
# thing wrong:
#   1. the tree is clean and HEAD is origin/main;
#   2. VERSION in the Makefile and WHOSON_VERSION in buildenv agree, the tag
#      v<version> does not exist yet, and CHANGELOG.md has a section for it;
#   3. ci/cbt.sh dev tests HEAD on z/OS through `zopen build` with buildenv,
#      and nothing may fail or be skipped;
#   4. the annotated tag v<version> is made and pushed;
#   5. the GitHub release is created: the notes open with the test counts,
#      then the CHANGELOG.md section; attached are the source archive (git
#      archive of the tag, the file buildenv's ZOPEN_STABLE_URL fetches), its
#      sha256, the test log and a JUnit file.
# Afterwards, `sh ci/cbt.sh stable` builds and tests the published archive.
set -eu

dest=${1:-cbt}
top=$(git rev-parse --show-toplevel)
cd "$top"

die() {
    echo "release: $*" >&2
    exit 1
}

# 1. What is released is exactly what is on main.
git fetch -q origin main --tags
[ -z "$(git status --porcelain)" ] || die "the working tree is not clean"
[ "$(git rev-parse HEAD)" = "$(git rev-parse origin/main)" ] ||
    die "HEAD is not origin/main"

# 2. One version everywhere, and not released before.
version=$(sed -n 's/^VERSION[[:space:]]*=[[:space:]]*//p' Makefile)
port=$(sed -n 's/^WHOSON_VERSION="\(.*\)"/\1/p' buildenv)
[ -n "$version" ] || die "no VERSION in the Makefile"
[ "$version" = "$port" ] || die "buildenv says $port, the Makefile $version"
tag=v$version
if git rev-parse -q --verify "refs/tags/$tag" >/dev/null; then
    die "$tag exists already"
fi
notes=$(awk -v v="$version" '
    $0 == "## " v { on = 1; next }
    on && /^## / { exit }
    on { print }
' CHANGELOG.md)
[ -n "$notes" ] || die "CHANGELOG.md has no section \"## $version\""

# 3. Tested on z/OS, through the port, with nothing failed or skipped.
sh ci/cbt.sh dev "$dest" || die "the z/OS suite did not pass"
# shellcheck source=/dev/null # written by ci/report.sh
. build/ci/counts
# shellcheck disable=SC2154 # set by build/ci/counts
{ [ "$failed" -eq 0 ] && [ "$skipped" -eq 0 ] && [ "$total" -gt 0 ]; } ||
    die "z/OS: $passed passed, $skipped skipped, $failed failed of $total"

# 4. The tag.
git tag -a "$tag" -m "whoson $version"
git push -q origin "$tag"

# 5. The release.
rel=build/release
rm -rf "$rel"
mkdir -p "$rel"
git archive --format=tar.gz --prefix="whoson-$version/" \
    -o "$rel/whoson-$version.tar.gz" "$tag"
(cd "$rel" && sha256sum "whoson-$version.tar.gz" >"whoson-$version.tar.gz.sha256")
cp build/ci/check.log "$rel/whoson-$version-zos-tests.log"
cp build/ci/junit.xml "$rel/whoson-$version-zos-tests.junit.xml"
zos=$(awk '/^# whoson / { print; exit }' build/ci/check.log | sed 's/^# //')
{
    echo "## Tests"
    echo
    echo "Tested on z/OS through the zopen port (\`zopen build\` with"
    echo "\`buildenv\`, which runs \`make check\`): **$total tests run, $passed"
    echo "passed, $skipped skipped, $failed failed**."
    echo
    echo "Memory (Language Environment heap checker), correctness, security,"
    echo "character sets and static analysis; the full log and a JUnit file"
    echo "are attached. ($zos)"
    echo
    echo "## Changes"
    printf '%s\n' "$notes"
} >"$rel/notes.md"
gh release create "$tag" --verify-tag \
    --title "whoson $version" \
    --notes-file "$rel/notes.md" \
    "$rel/whoson-$version.tar.gz" \
    "$rel/whoson-$version.tar.gz.sha256" \
    "$rel/whoson-$version-zos-tests.log" \
    "$rel/whoson-$version-zos-tests.junit.xml"
echo "release: $tag published: $total tests run, $passed passed"
