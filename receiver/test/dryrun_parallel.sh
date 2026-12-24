#!/bin/sh
# Runs dryrun_install.sh's scenarios side by side: every "-- X:" block with the shared preamble, in its own process and
# its own temporary directory. Same checks as the sequential run, in minutes instead of a quarter of an hour.
#   test/dryrun_parallel.sh [jobs] [shell ...]      default: 10 jobs, sh ksh dash bash
set -u
t=$(CDPATH= cd -- "$(dirname "$0")" && pwd); jobs="${1:-10}"; [ $# -gt 0 ] && shift
[ $# -gt 0 ] || set -- /bin/sh /bin/ksh /bin/dash /bin/bash
d=$(mktemp -d "${TMPDIR:-/tmp}/w2par.XXXXXX")
python3 -I - "$t/dryrun_install.sh" "$d" <<'P'
import re, sys
s = open(sys.argv[1]).read()
end = s.index('echo "== $SHELL_UNDER_TEST:')
starts = [m.start() for m in re.finditer(r'(?m)^echo "-- ', s[:end])]
pre, tail = s[:starts[0]], s[end:]
lab = re.search(r'(?ms)^labsetup\(\) \{.*?^\}\n', s).group(0)       # defined between two scenarios
pre = pre.replace('here=$(CDPATH= cd -- "$(dirname "$0")/.." && pwd)', 'here="$W2_HERE"')
assert 'W2_HERE' in pre
blocks = [s[a:b] for a, b in zip(starts, starts[1:] + [end])]
n = 0
for i, b in enumerate(blocks):
    open(f"{sys.argv[2]}/{i:02d}.sh", "w").write(pre + lab + b.replace(lab, "") + tail)
    n += len(re.findall(r'(?m)^check "', b))
print(f"{len(blocks)} scenarios")
P
W2_HERE=$(dirname "$t"); export W2_HERE
for s in "$@"; do for f in "$d"/[0-9]*.sh; do echo "$s $f"; done; done \
  | xargs -P "$jobs" -L 1 sh -c '"$0" "$1" "$0" > "$1.$(basename "$0").log" 2>&1'
rc=0
for s in "$@"; do
  n=$(basename "$s"); ok=$(cat "$d"/*."$n".log | grep -c '^  ok'); bad=$(cat "$d"/*."$n".log | grep -c '^  FAIL')
  un=$(grep -L "^== $s: 0 failure" "$d"/*."$n".log | wc -l | tr -d ' ')
  echo "== $s: $ok checks ok, $bad failed, $un scenario(s) not clean"; [ "$bad$un" = 00 ] || rc=1
done
if [ $rc = 0 ]; then rm -rf "${d:?}"; else grep -H "^  FAIL" "$d"/*.log | sed "s,$d/,," ; echo "logs: $d"; fi
exit $rc
