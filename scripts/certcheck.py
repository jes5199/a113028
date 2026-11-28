#!/usr/bin/env python3
"""Independent checker for A113028 maximality certificates, format v1.

Written from docs/certs/CERT-FORMAT.md only (no generator code consulted).
Standard library only; big ints throughout; explicit stack (no recursion).

Usage: python3 scripts/certcheck.py FILE [FILE ...]     (FILE may be .gz)
Prints one line per file:
    PASS base=B value=W nodes=N rules={...}
    FAIL <file>: <reason> (line L)
Exit status 0 iff every file passes.

Strict readings taken where the spec is silent (see the report that came
with this file): physical line 1 must be the header (no comment before
it); blank lines are rejected; every line, including the last, must end
in '\\n'; '\\r', tabs and non-ASCII bytes are rejected everywhere, comment
lines included; a node token may not carry leading/trailing/double spaces.
"""
import gzip
import math
import re
import sys

R_CAP = 65536
NUM_RE = re.compile(r'(0|[1-9][0-9]*)\Z')
ROOT = None  # sentinel region for the root


class CertError(Exception):
    def __init__(self, msg, line=None):
        super().__init__(msg)
        self.msg = msg
        self.line = line


def lcm_all(xs):
    out = 1
    for x in xs:
        out = out * x // math.gcd(out, x)
    return out


def digits_of(v, base):
    """Base-`base` digit string of v, most significant first; [] for v == 0."""
    ds = []
    while v:
        v, d = divmod(v, base)
        ds.append(d)
    ds.reverse()
    return ds


def parse_num(tok, line, what):
    if not NUM_RE.match(tok):
        raise CertError('%s %r is not an unsigned decimal without leading zeros'
                        % (what, tok), line)
    return int(tok)


def is_valid(N, base):
    if N <= 0:
        return False
    ds = digits_of(N, base)
    if len(set(ds)) != len(ds) or 0 in ds:
        return False
    return all(N % d == 0 for d in ds)


def iter_lines(path):
    """Yield (lineno, text) with strict encoding checks."""
    opener = gzip.open if path.endswith('.gz') else open
    with opener(path, 'rb') as f:
        lineno = 0
        for raw in f:
            lineno += 1
            if not raw.endswith(b'\n'):
                raise CertError('line not terminated by \\n (truncated file?)', lineno)
            body = raw[:-1]
            for b in body:
                if b > 0x7e or b < 0x20:
                    raise CertError('byte 0x%02x is not printable ASCII '
                                    '(no CR, tab, or non-ASCII allowed)' % b, lineno)
            yield lineno, body.decode('ascii')


def tokens(text, lineno):
    if text == '':
        raise CertError('blank line', lineno)
    toks = text.split(' ')
    if any(t == '' for t in toks):
        raise CertError('tokens must be separated by single spaces '
                        '(no leading/trailing/double spaces)', lineno)
    return toks


class Checker:
    def __init__(self, base, W):
        self.B = base
        self.W = W
        self.full = ((1 << base) - 2)  # bitmask of digits 1..B-1

    # region = (n, inm, outm, p_tuple, pmask)

    def pool(self, reg):
        n, inm, outm, p, pmask = reg
        excl = outm | pmask
        return [d for d in range(self.B - 1, 0, -1) if not (excl >> d) & 1]

    @staticmethod
    def mask_digits(mask):
        out = []
        d = 0
        while mask:
            if mask & 1:
                out.append(d)
            mask >>= 1
            d += 1
        return out

    def determined(self, reg, pool):
        """Return the bitmask of D if determined, else None."""
        n, inm, outm, p, pmask = reg
        m = n - len(p)
        ip = inm | pmask
        d1 = ip if bin(ip).count('1') == n else None
        d2 = None
        if len(pool) == m:
            d2 = pmask
            for d in pool:
                d2 |= 1 << d
        if d1 is not None and d2 is not None and d1 != d2:
            # The spec asserts these agree; if they ever do not, the region
            # data is inconsistent and we refuse rather than pick one.
            raise CertError('internal: both determinations hold but disagree')
        return d1 if d1 is not None else d2

    def apply(self, reg, toks, line):
        """Check the rule at a node; return list of child regions in order."""
        B, W = self.B, self.W
        rule = toks[0]
        args = toks[1:]
        if reg is ROOT:
            if rule != 'L':
                raise CertError('root must use rule L, got %r' % rule, line)
            if args:
                raise CertError('rule L takes no arguments', line)
            return [(n, 0, 0, (), 0) for n in range(B - 1, 0, -1)]
        if rule == 'L':
            raise CertError('rule L is allowed only at the root', line)

        n, inm, outm, p, pmask = reg
        m = n - len(p)
        pool = self.pool(reg)

        if rule == 'I':
            if len(args) != 1:
                raise CertError('rule I takes exactly one argument', line)
            d = parse_num(args[0], line, 'I digit')
            if d not in pool:
                raise CertError('I %d: precondition d in pool fails (pool=%s)'
                                % (d, pool), line)
            if (inm >> d) & 1:
                raise CertError('I %d: precondition d not in In fails' % d, line)
            return [(n, inm | (1 << d), outm, p, pmask),
                    (n, inm, outm | (1 << d), p, pmask)]

        if rule == 'P':
            if args:
                raise CertError('rule P takes no arguments', line)
            if m < 1:
                raise CertError('P: precondition m >= 1 fails (m=%d)' % m, line)
            return [(n, inm, outm, p + (d,), pmask | (1 << d)) for d in pool]

        if rule == 'E':
            if args:
                raise CertError('rule E takes no arguments', line)
            in_minus_p = bin(inm & ~pmask).count('1')
            if not (in_minus_p > m or len(pool) < m):
                raise CertError('E: region not empty by counting '
                                '(|In\\p|=%d, m=%d, |pool|=%d)'
                                % (in_minus_p, m, len(pool)), line)
            return []

        if rule == 'B':
            if args:
                raise CertError('rule B takes no arguments', line)
            if len(pool) < m:
                raise CertError('B: precondition |pool| >= m fails', line)
            UB = 0
            for d in list(p) + pool[:m]:
                UB = UB * B + d
            if UB > W:
                raise CertError('B: UB=%d > W=%d' % (UB, W), line)
            return []

        if rule == 'U':
            mus = [parse_num(a, line, 'U modulus') for a in args]
            known = self.mask_digits(inm | pmask)
            for mu in mus:
                if mu < 1:
                    raise CertError('U: modulus must be positive', line)
                f1 = any(x % mu == 0 for x in known)
                nondiv = sum(1 for x in pool if x % mu != 0)
                f2 = nondiv < m
                if not (f1 or f2):
                    raise CertError('U: modulus %d is not forced' % mu, line)
            M = lcm_all(known + mus)
            G = math.gcd(M, B)
            if m >= 1:
                cand = pool
            else:
                cand = [p[-1]]
            bad = [x for x in cand if x % G == 0]
            if bad:
                raise CertError('U: M=%d G=%d divides candidate units digit(s) %s'
                                % (M, G, bad), line)
            return []

        if rule == 'S' or rule == 'R':
            if args:
                raise CertError('rule %s takes no arguments' % rule, line)
            Dm = self.determined(reg, pool)
            if Dm is None:
                raise CertError('%s: precondition D determined fails' % rule, line)
            D = self.mask_digits(Dm)
            L = lcm_all(D)
            if rule == 'S':
                q = math.gcd(L, B - 1)
                if sum(D) % q == 0:
                    raise CertError('S: sum(D)=%d is divisible by q=%d'
                                    % (sum(D), q), line)
                return []
            # R
            restm = Dm & ~pmask
            if bin(restm).count('1') != m:
                raise CertError('internal: |rest| != m', line)
            P = 0
            for d in p:
                P = P * B + d
            Bm = B ** m
            base_val = P * Bm
            r = (-base_val) % L
            count = (Bm - r + L - 1) // L if Bm > r else 0
            if count > R_CAP:
                raise CertError('R: candidate count %d exceeds cap %d'
                                % (count, R_CAP), line)
            lo = B ** (m - 1) if m >= 1 else 0
            v = r
            while v < Bm:
                if v >= lo:
                    ds = digits_of(v, B)
                    if len(ds) == m:
                        dm = 0
                        for x in ds:
                            dm |= 1 << x
                        if dm == restm and len(set(ds)) == m:
                            N = base_val + v
                            if N > W:
                                raise CertError('R: found valid N=%d > W=%d'
                                                % (N, W), line)
                v += L
            return []

        raise CertError('unknown rule token %r' % rule, line)


def check_file(path):
    lines = iter_lines(path)
    counts = {}

    def next_content(expect):
        for ln, text in lines:
            if text.startswith('#'):
                continue
            return ln, text
        raise CertError('unexpected end of file, expected %s' % expect)

    # Line 1: exactly the header, physically first.
    try:
        ln, text = next(lines)
    except StopIteration:
        raise CertError('empty file', 1)
    if text != 'a113028-cert 1':
        raise CertError('line 1 must be exactly "a113028-cert 1"', ln)

    ln, text = next_content('base line')
    t = tokens(text, ln)
    if len(t) != 2 or t[0] != 'base':
        raise CertError('expected "base <B>"', ln)
    B = parse_num(t[1], ln, 'base')
    if B < 2:
        raise CertError('base must be >= 2', ln)

    ln, text = next_content('value line')
    t = tokens(text, ln)
    if len(t) != 2 or t[0] != 'value':
        raise CertError('expected "value <W>"', ln)
    W = parse_num(t[1], ln, 'value')
    if W < 1:
        raise CertError('value must be positive', ln)
    if not is_valid(W, B):
        raise CertError('W=%d is not valid in base %d' % (W, B), ln)

    ln, text = next_content('tree line')
    if text != 'tree':
        raise CertError('expected "tree"', ln)
    tree_line = ln

    ck = Checker(B, W)
    # Stack of (region, line of the node that created it), top = next expected.
    stack = [(ROOT, tree_line)]
    nodes = 0
    end_seen = False
    for ln, text in lines:
        if text.startswith('#'):
            continue
        toks = tokens(text, ln)
        if toks == ['end']:
            if stack:
                reg, parent = stack[-1]
                raise CertError('"end" reached with %d node(s) still expected '
                                '(first missing child of node at line %d)'
                                % (len(stack), parent), ln)
            end_seen = True
            break
        if not stack:
            raise CertError('extra node after the tree closed', ln)
        reg, _ = stack.pop()
        children = ck.apply(reg, toks, ln)
        nodes += 1
        counts[toks[0]] = counts.get(toks[0], 0) + 1
        for c in reversed(children):
            stack.append((c, ln))
    if not end_seen:
        raise CertError('missing "end" line')
    for ln, text in lines:
        if not text.startswith('#'):
            raise CertError('content after "end"', ln)
    return B, W, nodes, counts


def main(argv):
    if len(argv) < 2:
        sys.stderr.write('usage: certcheck.py FILE [FILE ...]\n')
        return 2
    ok = True
    for path in argv[1:]:
        try:
            B, W, nodes, counts = check_file(path)
        except CertError as e:
            ok = False
            where = ' (line %d)' % e.line if e.line is not None else ''
            print('FAIL %s: %s%s' % (path, e.msg, where))
            continue
        except (OSError, EOFError, gzip.BadGzipFile) as e:
            ok = False
            print('FAIL %s: cannot read: %s' % (path, e))
            continue
        rs = ','.join('%s:%d' % (k, counts[k]) for k in sorted(counts))
        print('PASS base=%d value=%d nodes=%d rules={%s}' % (B, W, nodes, rs))
    return 0 if ok else 1


if __name__ == '__main__':
    sys.exit(main(sys.argv))
