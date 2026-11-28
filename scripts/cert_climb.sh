#!/bin/bash
# cert_climb.sh LO HI [cap] — emit, independently check, commit and push one
# certificate per base, smallest first. Stops at the first base that fails
# any step (generation, independent check, commit, push).
#
# The gate is the exit status of scripts/certcheck.py: a certificate the
# checker does not PASS is deleted and never committed.
set -u
cd "$(dirname "$0")/.."
LO=$1; HI=$2; CAP=${3:-65536}
gcc -O2 -Wall -o certgen certgen.c -lgmp || exit 1
mkdir -p certs
for B in $(seq "$LO" "$HI"); do
  BB=$(printf %02d "$B")
  W=$(awk -v b="$B" '$1==b{print $2}' b113028.txt)
  [ -n "$W" ] || { echo "b$BB: no b-file value"; exit 1; }
  f=certs/b$BB.cert
  t0=$(date +%s)
  ( ulimit -v 4000000; nice -n 19 ./certgen "$B" "$W" "$CAP" > "$f" 2> "certs/.b$BB.gen" ) \
    || { echo "b$BB: generator failed: $(cat certs/.b$BB.gen)"; rm -f "$f"; exit 1; }
  t1=$(date +%s)
  chk=$( ( ulimit -v 4000000; nice -n 19 python3 scripts/certcheck.py "$f" ) 2>&1 ) \
    || { echo "b$BB: CHECK FAILED: $chk"; rm -f "$f"; exit 1; }
  t2=$(date +%s)
  echo "$chk" | grep -q '^PASS' || { echo "b$BB: checker exited 0 without PASS: $chk"; rm -f "$f"; exit 1; }
  gen=$(cat "certs/.b$BB.gen"); rm -f "certs/.b$BB.gen"
  sz=$(stat -c %s "$f")
  if [ "$sz" -gt 20000000 ]; then gzip -9 -f "$f"; f=$f.gz
    python3 scripts/certcheck.py "$f" | grep -q '^PASS' || { echo "b$BB: gz recheck failed"; exit 1; }
  fi
  git add "$f"
  git commit -q -m "certs: a($B) maximality certificate (format v1)

$gen
gen ${t0:+$((t1-t0))}s; independent check ($((t2-t1))s): $chk

Co-Authored-By: Claude Opus 5.5 <noreply@anthropic.com>" || { echo "b$BB: commit failed"; exit 1; }
  pushed=0
  for i in 1 2 3; do
    if git push -q; then pushed=1; break; fi
    git pull -q --rebase --autostash
  done
  [ "$pushed" = 1 ] || { echo "b$BB: push failed"; exit 1; }
  echo "b$BB OK $(git log --oneline -1 | cut -c1-8) $gen | $chk"
done
