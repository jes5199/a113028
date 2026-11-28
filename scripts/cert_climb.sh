#!/bin/bash
# cert_climb.sh LO HI [cap] — emit, independently check, commit and push one
# certificate per base, smallest first. Stops at the first base that fails
# any step (generation, a check, commit, push).
#
# Gate: the C checker (certcheck_c) must PASS every certificate. The Python
# checker also runs when the certificate's R-candidate work is at most
# PY_MAX (default 1.5e9, about 75 min of Python); when both run, their PASS
# lines must be byte-identical. The commit message records which checkers
# ran. A certificate that fails any check is deleted and never committed.
set -u
cd "$(dirname "$0")/.."
LO=$1; HI=$2; CAP=${3:-4096}; PY_MAX=${PY_MAX:-1500000000}
gcc -O2 -Wall -o certgen certgen.c -lgmp || exit 1
gcc -O2 -Wall -o certcheck_c certcheck_c.c -lgmp || exit 1
mkdir -p certs
for B in $(seq "$LO" "$HI"); do
  BB=$(printf %02d "$B")
  W=$(awk -v b="$B" '$1==b{print $2}' b113028.txt)
  [ -n "$W" ] || { echo "b$BB: no b-file value"; exit 1; }
  f=certs/b$BB.cert
  t0=$(date +%s)
  ( ulimit -v 4000000; nice -n 19 ./certgen "$B" "$W" "$CAP" > "$f" 2> "certs/.b$BB.gen" ) \
    || { echo "b$BB: generator failed: $(cat certs/.b$BB.gen)"; rm -f "$f" "certs/.b$BB.gen"; exit 1; }
  t1=$(date +%s)
  gen=$(cat "certs/.b$BB.gen"); rm -f "certs/.b$BB.gen"
  rwork=$(echo "$gen" | sed -n 's/.*r_work=\([0-9]*\).*/\1/p')
  cchk=$( ( ulimit -v 4000000; nice -n 19 ./certcheck_c "$f" ) 2>&1 ) \
    || { echo "b$BB: C CHECK FAILED: $cchk"; rm -f "$f"; exit 1; }
  echo "$cchk" | grep -q '^PASS' || { echo "b$BB: C checker exited 0 without PASS"; rm -f "$f"; exit 1; }
  t2=$(date +%s)
  checkers="C ($((t2-t1))s)"
  if [ "${rwork:-0}" -le "$PY_MAX" ]; then
    pchk=$( ( ulimit -v 4000000; nice -n 19 python3 scripts/certcheck.py "$f" ) 2>&1 ) \
      || { echo "b$BB: PYTHON CHECK FAILED: $pchk"; rm -f "$f"; exit 1; }
    [ "$pchk" = "$cchk" ] || { echo "b$BB: checkers disagree: C=[$cchk] PY=[$pchk]"; rm -f "$f"; exit 1; }
    t3=$(date +%s)
    checkers="$checkers + Python ($((t3-t2))s), PASS lines identical"
  else
    checkers="$checkers only (Python skipped: r_work $rwork > $PY_MAX)"
  fi
  sz=$(stat -c %s "$f")
  if [ "$sz" -gt 20000000 ]; then
    gzip -9 -f "$f"; f=$f.gz
    g=$(zcat "$f" | ./certcheck_c - ) || { echo "b$BB: gz recheck failed"; exit 1; }
    [ "${g#PASS}" != "$g" ] || { echo "b$BB: gz recheck no PASS"; exit 1; }
  fi
  git add "$f"
  git commit -q -m "certs: a($B) maximality certificate (format v1)

$gen
gen $((t1-t0))s; independent checks: $checkers
$cchk

Co-Authored-By: Claude Opus 5.5 <noreply@anthropic.com>" || { echo "b$BB: commit failed"; exit 1; }
  pushed=0
  for i in 1 2 3; do
    if git push -q; then pushed=1; break; fi
    git pull -q --rebase --autostash
  done
  [ "$pushed" = 1 ] || { echo "b$BB: push failed"; exit 1; }
  echo "b$BB OK $(git log --oneline -1 | cut -c1-8) $gen | $checkers"
done
