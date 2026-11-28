#!/bin/bash
# cert_climb.sh LO HI [cap] — emit, independently check, commit and push one
# certificate per base, smallest first. Stops at the first base that fails
# any step (generation, a check, commit, push).
#
# The certificate is streamed through gzip as it is generated, so a large
# tree never sits on disk uncompressed. If the decompressed text is at most
# 20 MB it is stored as plain certs/bNN.cert, otherwise as certs/bNN.cert.gz.
#
# Gate: the C checker (certcheck_c) must PASS every certificate. The Python
# checker also runs when the certificate's R-candidate work is at most
# PY_MAX (default 1.5e9); when both run, their PASS lines must be
# byte-identical. The commit message records which checkers ran. A
# certificate that fails any check is deleted and never committed.
#
# After the checks pass, a .gz certificate is recompressed with gzip -9
# (typically 4x smaller than the streamed -1) and kept only if its
# decompressed sha256 equals that of the checked stream.
#
# DRY=1 runs everything except git, writing into $CERTDIR (default certs/;
# DRY defaults it to a temp dir so a test can never overwrite a committed cert).
#
# Every heavy step runs in its own cgroup scope at CPUWeight=10 and
# MemoryMax=4G (nice alone does nothing across cgroup-v2 scopes on this box).
set -u -o pipefail
cd "$(dirname "$0")/.."
LO=$1; HI=$2; CAP=${3:-4096}; PY_MAX=${PY_MAX:-1500000000}
RUN="systemd-run --user --scope --quiet -p CPUWeight=10 -p MemoryMax=4G nice -n 19"
gcc -O2 -Wall -o certgen certgen.c -lgmp || exit 1
gcc -O2 -Wall -o certcheck_c certcheck_c.c -lgmp || exit 1
if [ -n "${DRY:-}" ]; then CERTDIR=${CERTDIR:-$(mktemp -d)}; else CERTDIR=${CERTDIR:-certs}; fi
mkdir -p "$CERTDIR"
for B in $(seq "$LO" "$HI"); do
  BB=$(printf %02d "$B")
  W=$(awk -v b="$B" '$1==b{print $2}' b113028.txt)
  [ -n "$W" ] || { echo "b$BB: no b-file value"; exit 1; }
  gz=$CERTDIR/b$BB.cert.gz; gen_err=$CERTDIR/.b$BB.gen
  t0=$(date +%s)
  $RUN bash -c "set -o pipefail; ./certgen '$B' '$W' '$CAP' 2> '$gen_err' | gzip -1 > '$gz'" \
    || { echo "b$BB: generator failed: $(cat "$gen_err")"; rm -f "$gz" "$gen_err"; exit 1; }
  t1=$(date +%s)
  gen=$(cat "$gen_err"); rm -f "$gen_err"
  rwork=$(echo "$gen" | sed -n 's/.*r_work=\([0-9]*\).*/\1/p')
  cchk=$($RUN bash -c "set -o pipefail; zcat '$gz' | ./certcheck_c -" 2>&1) \
    || { echo "b$BB: C CHECK FAILED: $cchk"; rm -f "$gz"; exit 1; }
  echo "$cchk" | grep -q '^PASS' || { echo "b$BB: C checker exited 0 without PASS"; rm -f "$gz"; exit 1; }
  t2=$(date +%s)
  checkers="C ($((t2-t1))s)"
  if [ "${rwork:-0}" -le "$PY_MAX" ]; then
    pchk=$($RUN python3 scripts/certcheck.py "$gz" 2>&1) \
      || { echo "b$BB: PYTHON CHECK FAILED: $pchk"; rm -f "$gz"; exit 1; }
    [ "$pchk" = "$cchk" ] || { echo "b$BB: checkers disagree: C=[$cchk] PY=[$pchk]"; rm -f "$gz"; exit 1; }
    t3=$(date +%s)
    checkers="$checkers + Python ($((t3-t2))s), PASS lines identical"
  else
    checkers="$checkers only (Python skipped: r_work $rwork > $PY_MAX)"
  fi
  f=$gz
  raw=$(zcat "$gz" | wc -c)
  if [ "$raw" -le "${RAW_MAX:-20000000}" ]; then
    zcat "$gz" > "$CERTDIR/b$BB.cert" && rm -f "$gz"; f=$CERTDIR/b$BB.cert
    g=$(./certcheck_c "$f") || { echo "b$BB: plain recheck failed"; exit 1; }
    [ "$g" = "$cchk" ] || { echo "b$BB: plain recheck differs"; exit 1; }
  else
    h1=$(zcat "$gz" | sha256sum)
    $RUN bash -c "set -o pipefail; zcat '$gz' | gzip -9 > '$gz.9'" || { echo "b$BB: recompress failed"; exit 1; }
    h2=$(zcat "$gz.9" | sha256sum)
    [ "$h1" = "$h2" ] || { echo "b$BB: recompressed content differs"; rm -f "$gz.9"; exit 1; }
    mv "$gz.9" "$gz"
    gzip -t "$gz" || { echo "b$BB: gzip integrity failed"; exit 1; }
  fi
  if [ -n "${DRY:-}" ]; then echo "b$BB DRY $f $(stat -c%s "$f")B $checkers | $cchk"; continue; fi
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
