#!/usr/bin/env bash
# Self-test for scripts/certcheck.py.
#   - every certs/test/ok_* must PASS (plain and gzip-compressed);
#   - every certs/test/bad_* must FAIL, and the FAIL message must contain the
#     file's "# expect: ..." text, so a negative that fails for the wrong
#     reason is caught as a test failure, not counted as a success;
#   - multi-file exit status, and the R cap boundary (65536 ok, 65537 rejected).
# Exits nonzero on any mismatch.
set -u
cd "$(dirname "$0")/.."
export PYTHONDONTWRITEBYTECODE=1
CK="python3 scripts/certcheck.py"
T=certs/test
fails=0; n_ok=0; n_bad=0
tmp=$(mktemp -d); trap 'rm -rf "$tmp"' EXIT

oks=( "$T"/ok_* ); bads=( "$T"/bad_* )
# Guard against a vacuous run (glob matched nothing).
[ -e "${oks[0]}" ] && [ -e "${bads[0]}" ] || { echo "SELFTEST FAIL: no test files under $T"; exit 1; }

check_ok() {  # file
  out=$($CK "$1"); rc=$?
  if [ $rc -eq 0 ] && [[ $out == PASS\ * ]]; then
    echo "ok   $1  -> $out"; n_ok=$((n_ok+1))
  else
    echo "XX   $1 expected PASS, rc=$rc: $out"; fails=$((fails+1))
  fi
}

for f in "${oks[@]}"; do
  check_ok "$f"
  gzip -c "$f" > "$tmp/$(basename "$f").gz"
  check_ok "$tmp/$(basename "$f").gz"
done

for f in "${bads[@]}"; do
  exp=$(grep -a -m1 '^# expect: ' "$f" | sed 's/^# expect: //; s/\r$//')
  if [ -z "$exp" ]; then echo "XX   $f has no '# expect:' line"; fails=$((fails+1)); continue; fi
  out=$($CK "$f"); rc=$?
  if [ $rc -ne 0 ] && [[ $out == FAIL\ * ]] && [[ $out == *"$exp"* ]]; then
    echo "ok   $f  -> $out"; n_bad=$((n_bad+1))
  else
    echo "XX   $f expected FAIL containing '$exp', rc=$rc: $out"; fails=$((fails+1))
  fi
done

# Multi-file exit status: all ok -> 0; one bad among oks -> 1.
$CK "${oks[@]}" >/dev/null; rc=$?
if [ $rc -eq 0 ]; then echo "ok   multi-file all-ok exits 0"; else echo "XX   multi-file all-ok rc=$rc"; fails=$((fails+1)); fi
$CK "${oks[@]}" "$T/bad_b03_wrong_w.cert" >/dev/null; rc=$?
if [ $rc -eq 1 ]; then echo "ok   multi-file with one bad exits 1"; else echo "XX   multi-file with one bad rc=$rc"; fails=$((fails+1)); fi
$CK "$tmp/does_not_exist.cert" >/dev/null; rc=$?
if [ $rc -eq 1 ]; then echo "ok   missing file exits 1"; else echo "XX   missing file rc=$rc"; fails=$((fails+1)); fi

# R cap boundary: region n=1, In={1} in base B has D={1}, L=1, m=1, so the
# candidate count is exactly B. B=65536 must pass, B=65537 must be rejected.
python3 - <<'EOF' || fails=$((fails+1))
import sys
sys.path.insert(0, 'scripts')
from certcheck import Checker, CertError
reg = (1, 1 << 1, 0, (), 0)
assert Checker(65536, 1).apply(reg, ['R'], 1) == []
try:
    Checker(65537, 1).apply(reg, ['R'], 1)
except CertError as e:
    assert 'exceeds cap 65536' in e.msg, e.msg
else:
    raise AssertionError('count 65537 was accepted')
print('ok   R cap boundary: 65536 accepted, 65537 rejected')
EOF

echo "----"
echo "positives passed: $n_ok   negatives failed as expected: $n_bad   mismatches: $fails"
if [ $fails -eq 0 ]; then echo "SELFTEST GREEN"; exit 0; else echo "SELFTEST RED"; exit 1; fi
