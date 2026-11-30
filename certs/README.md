# Maximality certificates

One file per base, `bNN.cert` (or `bNN.cert.gz` when over 20 MB). The format
is v1, frozen: [docs/certs/CERT-FORMAT.md](../docs/certs/CERT-FORMAT.md).
Each certificate claims `a(B) = W` and carries a proof tree showing that no
valid number exceeds `W`. A checker replays that tree with bounded arithmetic
and never searches.

## How a certificate gets here

`scripts/cert_climb.sh LO HI 4096` does the following for each base in turn:

1. Emit the certificate with `certgen.c`.
2. Check it with the independent checkers.
3. Commit and push it, one commit per base.
4. Stop at the first failure.

The checkers work as follows:

- **`certcheck_c.c`** (C/GMP) must PASS every certificate.
- **`scripts/certcheck.py`** (Python) also runs whenever the certificate needs
  at most 1.5×10⁹ R-candidates. When both run, their PASS lines must be
  byte-identical.

Each certificate's commit message records which checkers ran.

Both checkers were written by separate agents working from the format spec
alone, without reading the generator. Selftests:
`scripts/certcheck_selftest.sh` and `scripts/certcheck_c_selftest.sh`. Each
runs 6 good and 48 bad hand-made certificates, and each was shown to go red
when it should.

All committed certificates use R-cap 4096. That is the size swarm measured as
safe for Lean kernel memory per declaration.

## Controls (the gates are known to fire)

- **Understated W.** Given `a(10)−1` or `a(16)−1`, the generator stops with
  exit 3 and prints the true value.
- **The published a(46).** Given the published b-file term (`…975200`), the
  generator stops with exit 3, and the larger valid number it prints is
  exactly this project's corrected a(46) (`…479200`). The search that
  certifies `b46.cert` rediscovers the correction on its own.
- **Tampering.** Eight hand-tampered real certificates (b10–b30) were all
  rejected, each at the rule that was broken. The changes were: swapping a
  rule, dropping a forced modulus, changing a split digit, closing W's own
  branch with `B`, deleting a line, lowering W, and a wrong base.

## Checker coverage per base

| bases | C checker | Python checker |
|-------|-----------|----------------|
| 2–42 | PASS | PASS (identical line) |
| 43–46 | PASS | PASS (identical line; backfilled outside the climb, 2.3–13.6 h each) |
| 47 | PASS | PASS (identical line; 5240 s) |
| 48 | PASS (570 s) | not run (6.4×10¹⁰ candidates, about 70 h in Python) |
| 49–58 | PASS (each commit message has the time) | not run (10¹⁰–10¹² candidates each) |

From b52 on, certificates larger than 20 MB uncompressed are stored at
`gzip -9`. The climb keeps the recompressed file only if its decompressed
sha256 equals that of the stream the checkers passed.

`certgen` gained a 128-bit fast path for R at commit `1c19003`. Regenerating
b02–b47 with the new binary gives byte-identical certificates, all 46 of them,
so the change affects only speed and never the content of a certificate.
