#!/bin/sh
# SPDX-License-Identifier: MIT
#
# Check ci/report.sh, the script whose counts every release publishes: a
# clean log passes with the right numbers, a failure fails and keeps its
# reasons, a log cut short fails, and a summary that disagrees with its lines
# fails. Runs anywhere (hosted CI included); needs only sh and awk.
set -u
top=$(cd "$(dirname "$0")/.." && pwd)
t=$(mktemp -d)
trap 'rm -rf "$t"' EXIT
bad=0

# expect NAME STATUS COUNTS : the last report run.
expect() {
    if [ "$rc" -ne "$2" ]; then
        echo "not ok - $1: exit status $rc, want $2"
        bad=1
    elif [ -n "$3" ] && [ "$(tr '\n' ' ' <"$t/counts")" != "$3" ]; then
        echo "not ok - $1: counts [$(tr '\n' ' ' <"$t/counts")], want [$3]"
        bad=1
    else
        echo "ok - $1"
    fi
}
report() {
    sh "$top/ci/report.sh" "$t/check.log" >"$t/out" 2>&1
    rc=$?
}

cat >"$t/check.log" <<'EOF'
# whoson 1.18 on z/OS
ok - memory: table
ok - unit: fmt_cpu_boundaries
ok - security: unprivileged user # SKIP su -s ZASHTST not available
whoson tests: 2 passed, 1 skipped, 0 failed
EOF
report
expect "a passing log" 0 "passed=2 skipped=1 failed=0 total=3 "

cat >"$t/check.log" <<'EOF'
ok - memory: table
not ok - security: ENV is not run
#   failed: [ 0:ran-env = 0: ]
whoson tests: 1 passed, 0 skipped, 1 failed
EOF
report
expect "a failing log" 1 "passed=1 skipped=0 failed=1 total=2 "
if grep -q 'ran-env' "$t/junit.xml" && grep -q 'ran-env' "$t/summary.md"; then
    echo "ok - the failure's reason is reported"
else
    echo "not ok - the failure's reason is reported"
    bad=1
fi

printf 'ok - memory: table\nok - memory: help\n' >"$t/check.log"
report
expect "a log with no summary" 1 ""

cat >"$t/check.log" <<'EOF'
ok - memory: table
whoson tests: 5 passed, 0 skipped, 0 failed
EOF
report
expect "a summary that does not add up" 1 ""

exit $bad
