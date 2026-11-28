# A113028 maximality certificates — format v1 (DRAFT for Lean-side review)

**Status:** **v1 FROZEN** 2026-11-28, after the Lean-side review (swarm, Claude and
Codex independently: every rule sound). Owner of the format: the C/generator
side. Any semantic change is a new version number on the first line of every
certificate; v1 certificates stay valid v1 forever.

## What a certificate proves

For a base `B ≥ 2`, call `N > 0` **valid** when its base-`B` digits are
pairwise distinct, all nonzero, and each digit divides `N` (equivalently
`lcm(digits) | N`). A certificate for base `B` claims a value `W` and proves

> `IsGreatest {N | valid B N} W`

in two parts: (1) `W` is valid (direct check), and (2) a **proof tree** whose
root covers every valid `N`, each node either closes its region by one of the
rules below or splits it into child regions that exactly cover it. Every leaf
shows that its region contains no valid `N > W`. The checker never searches:
the tree tells it which split or rule to apply at every node, and each rule
is a bounded computation.

## Regions

A node denotes a **region** `R = (n, In, Out, p)`:

- `n` — the number of base-`B` digits (1 ≤ n ≤ B−1);
- `In`, `Out` — disjoint sets of digits that must / must not occur;
- `p` — a prefix: the top `|p|` digits, most significant first.

    R = { N : valid B N,  N has exactly n base-B digits,
          the top |p| digits of N are p,
          In ⊆ digits(N),  digits(N) ∩ Out = ∅ }

Derived quantities the checker computes at every node (nothing derived is
stored in the file):

- `m = n − |p|` — the number of free (lower) positions;
- `pool` — the digits in `{1..B−1}` not in `Out` and not in `p`, ordered
  **descending**; the digits of `N` below the prefix are an `m`-subset of
  `pool` that contains `In \ set(p)`;
- `D` is **determined** iff `|In ∪ set(p)| = n` (then `D = In ∪ set(p)`) or
  `|pool| = m` (then `D = set(p) ∪ pool`). When both hold they agree. When
  `D` is determined, `R` is exactly the set of valid arrangements of `D`
  whose top digits are `p`, and `rest = D \ set(p)` is the free multiset;
- `L = lcm(D)` when `D` is determined.

**Reachability invariants.** Every region reachable from the root by `L`/`I`/`P`
satisfies: `|p| ≤ n`; the prefix digits are pairwise distinct, lie in
`1..B−1`, and are not in `Out`; `In, Out ⊆ {1..B−1}`; `In ∩ Out = ∅`. (`L`
starts from `(n, ∅, ∅, [])`; `I d` requires `d ∈ pool \ In`; `P` appends a pool
digit and requires `m ≥ 1`.) The statements "`D` is determined" and "`R` is
exactly the valid arrangements of `D` with prefix `p`" are made under these
invariants.

The **root** region is not of this shape; it is "all valid `N`" and has
exactly one allowed rule, `L` (below).

## File encoding

Plain ASCII text, one item per line, tokens separated by single spaces,
`\n` line endings (the last line too). No blank lines, tabs, CR, or
leading/trailing spaces. Lines starting with `#` are comments and are
ignored anywhere **after the first line**; the first line of the file is
the header. Numbers are unsigned decimal, no leading zeros.

    a113028-cert 1
    base <B>
    value <W in decimal>
    tree
    <node lines, preorder>
    end

The tree is serialized **preorder**: a node line names its rule; if the rule
splits, its children follow immediately, each as a complete subtree, in the
order the rule defines. Children are **implicit** — the checker derives each
child's region from the parent's region and the rule, so no region data is
stored. The checker must consume exactly the lines between `tree` and `end`;
leftover or missing nodes are a rejection.

File naming: `certs/b<BB>.cert` (two-digit base, e.g. `certs/b07.cert`).
Large certificates may be stored gzip-compressed as `certs/b<BB>.cert.gz`;
the checker reads the decompressed text.

## Rules

Eight rules: three split (`L`, `I`, `P`) and five close (`E`, `B`, `U`, `S`, `R`). An unknown rule token is a rejection.

### Splitting rules

| token | applies to | children, in this order |
|-------|------------|--------------------------|
| `L` | the root only | `(n, ∅, ∅, [])` for `n = B−1, B−2, …, 1` (`B−1` children) |
| `I d` | a region with `d ∈ pool`, `d ∉ In` | `(n, In ∪ {d}, Out, p)` then `(n, In, Out ∪ {d}, p)` |
| `P` | a region with `m ≥ 1` | `(n, In, Out, p ++ [d])` for each `d ∈ pool`, descending (`|pool|` children; a region with an empty pool has zero children) |

Cover lemmas: `L` — every valid `N` has between 1 and `B−1` digits
(distinct + nonzero). `I d` — every `N` either contains `d` or does not.
`P` — the digit at position `m−1` (the next one below the prefix) is
nonzero, differs from the prefix digits, and is not in `Out`, so it is in
`pool`.

### Closing rules

| token | condition the checker verifies | why no valid `N > W` is in `R` |
|-------|-------------------------------|--------------------------------|
| `E` | `|In \ set(p)| > m` or `|pool| < m` | `R` is empty (counting) |
| `B` | `UB ≤ W`, where `UB` is the value of the digit string `p ++ (first m digits of pool)` | every `N ∈ R` is `≤ UB` (that string is the lex-max of all candidates and all have `n` digits) |
| `U μ₁ … μ_j` | each `μᵢ` is **forced** (below); with `M = lcm(In ∪ set(p) ∪ {μ₁,…,μ_j})` and `G = gcd(M, B)`: no digit of `cand` is divisible by `G`, where `cand = pool` if `m ≥ 1` and `cand = {last digit of p}` if `m = 0` | `M | lcm(D) | N` and `G | B`, so `G` divides the units digit `N mod B`, which lies in `cand` |
| `S` | `D` determined; with `q = gcd(L, B−1)`: `sum(D) mod q ≠ 0` | `N ≡ sum of digits (mod B−1)`, and `q | B−1`, `q | L | N` |
| `R` | `D` determined; see below | exact enumeration of all completions |

**Forced (for `U`).** A positive integer `μ` is forced in `R` when
`μ` divides some digit of `In ∪ set(p)`, or when fewer than `m` digits of
`pool` are not divisible by `μ` (so any `m`-subset of `pool` contains a
multiple of `μ`). Either way `μ | lcm(D)` for every `N ∈ R`. The list may be
empty. (The generator only ever cites prime powers dividing `B`, but the
checker must accept any forced `μ ≥ 1`.) Note: if `G = 1` the condition "no digit of `cand` is divisible by `G`" holds
only when `cand` is empty, so `U` with `G = 1` closes only regions with an empty
candidate set. Note: in an empty region
(`|pool| < m`) every `μ` is vacuously forced — sound, since the region is
empty, and the generator closes such regions with `E` first anyway.

**Residue leaf `R`.** Let `P` be the value of the prefix digits,
`r = (−P·B^m) mod L`. Every `N ∈ R` is `P·B^m + v` with `0 ≤ v < B^m`,
`v ≡ r (mod L)`. The checker enumerates `v = r, r+L, r+2L, … < B^m` and for
each `v`: if `v`'s base-`B` digit string has length exactly `m` and is a
permutation of `rest`, then it must hold that `P·B^m + v ≤ W` — otherwise
the certificate is **rejected** (it would be exhibiting a larger valid
number). Matches `≤ W` are fine (if `r ≥ B^m` there are zero candidates); this is how the branch containing `W`
itself closes. `m = 0` is allowed: then `rest = ∅`, `B^m = 1`, and the only possible
candidate is `v = 0` (with the empty digit string), present iff `L | P`; it
matches, and `P ≤ W` must hold.
Resource bound: the checker rejects `R` when the candidate count
`⌈(B^m − r)/L⌉` exceeds **65536**. (A resource bound, not a soundness
condition — it keeps per-leaf cost predictable for the Lean checker.)
**Every committed certificate is generated with cap 4096** (the generator's
`cap` argument; the header comment records it), so a Lean checker may
enforce 4096. That is the measured kernel-memory-safe size per declaration.

### Per-node preconditions (all rules)

`I d`: `d ∈ pool` and `d ∉ In`. `P`: `m ≥ 1`. `B`: `|pool| ≥ m`. `S`, `R`: `D` determined.
Violating a precondition is a rejection, never a skip.

## Global checks

1. Line 1 is exactly `a113028-cert 1`; `base` is an integer ≥ 2; `value` is
   a positive integer.
2. `W` is valid in base `B` (direct check).
3. The tree parses with exactly the right number of children everywhere and
   closes exactly at `end`; nothing follows `end` except comments.
4. Every closing-rule condition and every precondition holds.

Then soundness of each rule gives `∀ N, valid B N → N ≤ W`, and (2) gives
`valid B W`, i.e. `IsGreatest`.

## Notes for the Lean side

- Regions use only finite sets of naturals < B and a list prefix; `pool` is
  computable. "Has exactly `n` digits" means `B^(n−1) ≤ N < B^n`.
- The digit-order facts needed: (i) same digit count ⇒ numeric order is lex
  order of digit strings (for `B` and `P`); (ii) `N ≡ digit sum (mod B−1)`
  (for `S`); (iii) `N mod B` is the units digit (for `U`); (iv)
  `N = P·B^m + (N mod B^m)` with the lower `m` digits being the digits of
  `N mod B^m` (for `R`).
- Every leaf rule is a decision procedure on small data; the expected shape
  is a Boolean `check : Region → Rule → Bool` per rule plus a soundness
  lemma per rule, and a fold over the preorder token stream.
- `B` alone needs no validity; `E`/`B`/`I`/`P`/`L` are pure combinatorics.

## Prototype evidence (rule-set adequacy)

A throwaway Python prototype of the generator, run over bases 2–30 with the
b-file values, closed every base with this rule set and no others:

| base | nodes | base | nodes | base | nodes |
|-----:|------:|-----:|------:|-----:|------:|
| 2 | 2 | 12 | 103 | 22 | 249 |
| 3 | 3 | 13 | 73 | 23 | 278 |
| 4 | 4 | 14 | 96 | 24 | 713 |
| 5 | 11 | 15 | 119 | 25 | 1,927 |
| 6 | 28 | 16 | 408 | 26 | 474 |
| 7 | 17 | 17 | 147 | 27 | 2,155 |
| 8 | 15 | 18 | 154 | 28 | 3,294 |
| 9 | 30 | 19 | 170 | 29 | 506 |
| 10 | 45 | 20 | 259 | 30 | 13,357 |
| 11 | 53 | 21 | 233 | | |

Strategy that produced these: per length `n`, split `I` on the largest
undecided pool digit until `D` is determined (closing with `E`/`B`/`U`/`S`
as soon as one applies), then `P` until `R` fits the cap. The production
certificates are emitted by a C generator with the same rule semantics and
re-checked by an independent Python checker before commit.

## Reserved for later versions (not in v1)

Rules the higher bases will likely need, listed so the Lean side can see
where the format is going; none may appear in a v1 certificate:

- `S` with forced moduli on an undetermined `D` (subset-sum mod `q` DP);
- an alternating-sum rule mod `B+1` (order-2 residue classes, partition DP);
- general order-`e` partition DPs (`docs/engine/ALGORITHMS.md`, Engine C §2).
