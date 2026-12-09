#!/bin/sh
# SPDX-License-Identifier: MIT
#
# Turn the log of tests/run.sh into counts a CI system can show.
#
# Usage: sh ci/report.sh LOG
#
# Reads the lines tests/run.sh promises:
#   ok - GROUP: name
#   ok - GROUP: name # SKIP why
#   not ok - GROUP: name        then "#   reason" lines
#   whoson tests: P passed, S skipped, F failed
# and writes, next to LOG:
#   junit.xml    one testcase per test, classname GROUP, with failure and
#                skipped elements: what CI dashboards read
#   summary.md   the counts, then every failure with its reasons and every
#                skip with its why
#   counts       "passed=P", "skipped=S", "failed=F" and "total=T", one per
#                line: what ci/release.sh publishes
# and prints "passed P, skipped S, failed F".
#
# Exit status: 0 when the suite reached its summary line, the lines add up to
# it, and nothing failed; 1 otherwise. A log cut short (the suite crashed, the
# connection dropped) has no summary or does not add up, and fails here even
# though no test said "not ok".
set -u

log=$1
dir=$(dirname "$log")
[ -r "$log" ] || { echo "report: cannot read $log" >&2; exit 1; }

awk -v junit="$dir/junit.xml" -v md="$dir/summary.md" -v counts="$dir/counts" '
function xml(s) {
    gsub(/&/, "\\&amp;", s); gsub(/</, "\\&lt;", s); gsub(/>/, "\\&gt;", s)
    gsub(/"/, "\\&quot;", s)
    # Anything that is not printable ASCII would make the XML invalid.
    gsub(/[^ -~\n]/, "?", s)
    return s
}
function add(kind, text,    g, n) {
    n = ++count
    status[n] = kind
    g = text
    if (match(text, /^[^:]+: /)) {
        group[n] = substr(text, 1, RLENGTH - 2)
        name[n] = substr(text, RLENGTH + 1)
    } else {
        group[n] = "whoson"
        name[n] = text
    }
    why[n] = ""
}
/^ok - .* # SKIP / {
    t = $0; sub(/^ok - /, "", t)
    s = t; sub(/.* # SKIP /, "", s); sub(/ # SKIP .*/, "", t)
    add("skip", t); why[count] = s; skipped++; last = 0; next
}
/^ok - / { t = $0; sub(/^ok - /, "", t); add("pass", t); passed++; last = 0; next }
/^not ok - / {
    t = $0; sub(/^not ok - /, "", t); add("fail", t); failed++; last = count
    next
}
/^#   / && last {
    r = $0; sub(/^#   /, "", r)
    why[last] = why[last] (why[last] == "" ? "" : "\n") r
    next
}
/^whoson tests: [0-9]+ passed, [0-9]+ skipped, [0-9]+ failed$/ {
    sp = $3; ss = $5; sf = $7; seen = 1; next
}
{ last = 0 }
END {
    problem = ""
    if (!seen)
        problem = "the log has no summary line: the suite did not finish"
    else if (sp != passed || ss != skipped || sf != failed)
        problem = sprintf("the summary (%d passed, %d skipped, %d failed) does not match the lines (%d, %d, %d)", sp, ss, sf, passed, skipped, failed)

    total = passed + skipped + failed
    printf "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n" > junit
    printf "<testsuites tests=\"%d\" failures=\"%d\" skipped=\"%d\">\n", total + (problem != ""), failed + (problem != ""), skipped > junit
    printf "  <testsuite name=\"whoson on z/OS\" tests=\"%d\" failures=\"%d\" skipped=\"%d\">\n", total + (problem != ""), failed + (problem != ""), skipped > junit
    for (i = 1; i <= count; i++) {
        printf "    <testcase classname=\"%s\" name=\"%s\"", xml(group[i]), xml(name[i]) > junit
        if (status[i] == "pass") {
            printf "/>\n" > junit
        } else if (status[i] == "skip") {
            printf "><skipped message=\"%s\"/></testcase>\n", xml(why[i]) > junit
        } else {
            printf "><failure message=\"%s\">%s</failure></testcase>\n", xml(name[i]), xml(why[i]) > junit
        }
    }
    if (problem != "")
        printf "    <testcase classname=\"suite\" name=\"ran to completion\"><failure message=\"%s\"/></testcase>\n", xml(problem) > junit
    printf "  </testsuite>\n</testsuites>\n" > junit

    printf "## whoson tests on z/OS\n\n" > md
    printf "| passed | skipped | failed |\n|---:|---:|---:|\n| %d | %d | %d |\n\n", passed, skipped, failed > md
    if (problem != "")
        printf "**%s**\n\n", problem > md
    if (failed) {
        printf "### Failed\n\n" > md
        for (i = 1; i <= count; i++)
            if (status[i] == "fail") {
                printf "- `%s: %s`\n", group[i], name[i] > md
                if (why[i] != "") {
                    w = why[i]; gsub(/\n/, "\n  ", w)
                    printf "  ```\n  %s\n  ```\n", w > md
                }
            }
        printf "\n" > md
    }
    if (skipped) {
        printf "### Skipped\n\n" > md
        for (i = 1; i <= count; i++)
            if (status[i] == "skip")
                printf "- `%s: %s`: %s\n", group[i], name[i], why[i] > md
        printf "\n" > md
    }
    printf "passed=%d\nskipped=%d\nfailed=%d\ntotal=%d\n", passed, skipped, failed + (problem != ""), total > counts
    printf "passed %d, skipped %d, failed %d\n", passed, skipped, failed
    if (problem != "") {
        print "report: " problem
        exit 1
    }
    exit failed ? 1 : 0
}
' "$log"
rc=$?
exit $rc
