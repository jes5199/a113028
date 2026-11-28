#!/usr/bin/env bash
# Self-test for certcheck_c (the C/GMP certificate checker).
#   - builds ./certcheck_c from certcheck_c.c;
#   - every certs/test/ok_* must PASS (plain file, and gzip piped via zcat to '-');
#   - every certs/test/bad_* must FAIL, and the FAIL message must contain the
#     file's "# expect: ..." text (a negative failing for the wrong reason is a
#     test failure). A .gz negative is fed through zcat; it must FAIL, but the
#     reason is zcat's business (the C checker does not decompress);
#   - multi-file exit status, missing file;
#   - R cap boundary via --test-rule: base 64, n=3, In={1,2,4} has exactly
#     65536 candidates (accepted); base 32, n=4, In={1,2,4,8} has 131072
#     (rejected). (No base <= 64 region with exactly 65537 was found.)
#   - R can go red on the fast path: base 64, W=1, n=3, In={1,2,4} contains
#     valid N > 1.
# Exits nonzero on any mismatch.
set -u
cd "$(dirname "$0")/.."
gcc -O2 -Wall -Werror -o certcheck_c certcheck_c.c -lgmp || { echo "SELFTEST FAIL: build"; exit 1; }
CK=./certcheck_c
T=certs/test
fails=0; n_ok=0; n_bad=0
tmp=$(mktemp -d); trap 'rm -rf "$tmp"' EXIT

oks=( "$T"/ok_* ); bads=( "$T"/bad_* )
[ -e "${oks[0]}" ] && [ -e "${bads[0]}" ] || { echo "SELFTEST FAIL: no test files under $T"; exit 1; }
echo "corpus: ${#oks[@]} ok_*, ${#bads[@]} bad_*"

expect_pass() {  # label output rc
  if [ "$3" -eq 0 ] && [[ $2 == PASS\ * ]]; then
    echo "ok   $1  -> $2"; n_ok=$((n_ok+1))
  else
    echo "XX   $1 expected PASS, rc=$3: $2"; fails=$((fails+1))
  fi
}

for f in "${oks[@]}"; do
  out=$($CK "$f"); rc=$?
  expect_pass "$f" "$out" $rc
  gzip -c "$f" > "$tmp/$(basename "$f").gz"
  out=$(zcat "$tmp/$(basename "$f").gz" | $CK -); rc=$?
  expect_pass "zcat $(basename "$f").gz | -" "$out" $rc
done

for f in "${bads[@]}"; do
  exp=$(grep -a -m1 '^# expect: ' "$f" | sed 's/^# expect: //; s/\r$//')
  if [[ $f == *.gz ]]; then
    out=$(zcat "$f" 2>/dev/null | $CK -); rc=$?
    exp=""
  else
    if [ -z "$exp" ]; then echo "XX   $f has no '# expect:' line"; fails=$((fails+1)); continue; fi
    out=$($CK "$f"); rc=$?
  fi
  if [ $rc -ne 0 ] && [[ $out == FAIL\ * ]] && [[ $out == *"$exp"* ]]; then
    echo "ok   $f  -> $out"; n_bad=$((n_bad+1))
  else
    echo "XX   $f expected FAIL containing '$exp', rc=$rc: $out"; fails=$((fails+1))
  fi
done

$CK "${oks[@]}" >/dev/null; rc=$?
if [ $rc -eq 0 ]; then echo "ok   multi-file all-ok exits 0"; else echo "XX   multi-file all-ok rc=$rc"; fails=$((fails+1)); fi
$CK "${oks[@]}" "$T/bad_b03_wrong_w.cert" >/dev/null; rc=$?
if [ $rc -eq 1 ]; then echo "ok   multi-file with one bad exits 1"; else echo "XX   multi-file with one bad rc=$rc"; fails=$((fails+1)); fi
$CK "$tmp/does_not_exist.cert" >/dev/null; rc=$?
if [ $rc -eq 1 ]; then echo "ok   missing file exits 1"; else echo "XX   missing file rc=$rc"; fails=$((fails+1)); fi

tr_case() {  # label want(PASS|FAIL) substring args...
  local label=$1 want=$2 sub=$3; shift 3
  local wrc=0; [ "$want" == FAIL ] && wrc=1
  out=$($CK --test-rule "$@"); rc=$?
  if [[ $out == "$want"* ]] && [[ $out == *"$sub"* ]] && [ $rc -eq $wrc ]; then
    echo "ok   $label -> $out"
  else
    echo "XX   $label expected $want '$sub', rc=$rc: $out"; fails=$((fails+1))
  fi
}
BIGW=$(python3 -c 'print(64**70)')
tr_case "R cap: 65536 accepted"  PASS "R_candidates=65536" 64 "$BIGW" 3 1,2,4 - - R
tr_case "R cap: 131072 rejected" FAIL "candidate count 131072 exceeds cap 65536" 32 "$BIGW" 4 1,2,4,8 - - R
tr_case "R fast path goes red"   FAIL "R: found valid N=" 64 1 3 1,2,4 - - R

echo "----"
echo "positives passed: $n_ok   negatives failed as expected: $n_bad   mismatches: $fails"
if [ $fails -eq 0 ]; then echo "SELFTEST GREEN"; exit 0; else echo "SELFTEST RED"; exit 1; fi
