/*
 * certcheck_c.c -- fast, independent checker for A113028 maximality
 * certificates, format v1 (docs/certs/CERT-FORMAT.md).
 *
 * Written from the spec only.  Behavioural parity target: scripts/certcheck.py
 * (same PASS line byte-for-byte, same FAIL shape, same exit status).
 *
 * Build:  gcc -O2 -Wall -o certcheck_c certcheck_c.c -lgmp
 * Usage:  ./certcheck_c FILE [FILE ...]      (FILE '-' = stdin; plain text,
 *                                             pipe .gz through zcat)
 *         ./certcheck_c --test-rule B W n IN OUT PREFIX TOKEN [ARGS...]
 *             apply one rule to one explicit region (IN/OUT/PREFIX are
 *             comma-separated digit lists or '-' for empty); test hook.
 * Env:    CERTCHECK_STATS=1  -> per-file stats (R leaves, R candidates,
 *                               seconds, candidates/s) on stderr.
 *
 * Bases are limited to 2..64 (64-bit digit masks); a larger base is a FAIL.
 */
#include <errno.h>
#include <gmp.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

typedef unsigned __int128 u128;
typedef uint64_t u64;

#define R_CAP 65536
#define MAXB 64

/* ------------------------------------------------------------------ errors */

static jmp_buf fail_jmp;
static char fail_msg[4096];
static long long fail_line; /* -1: no line */

static void fail(long long line, const char *fmt, ...)
    __attribute__((format(printf, 2, 3), noreturn));
static void fail(long long line, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(fail_msg, sizeof fail_msg, fmt, ap);
    va_end(ap);
    fail_line = line;
    longjmp(fail_jmp, 1);
}

/* Python repr() of a printable-ASCII str. */
static void py_repr(const char *s, size_t len, char *out, size_t cap) {
    int has_sq = memchr(s, '\'', len) != NULL;
    int has_dq = memchr(s, '"', len) != NULL;
    char q = (has_sq && !has_dq) ? '"' : '\'';
    size_t o = 0;
    if (o + 1 < cap) out[o++] = q;
    for (size_t i = 0; i < len && o + 3 < cap; i++) {
        char c = s[i];
        if (c == '\\' || c == q) out[o++] = '\\';
        out[o++] = c;
    }
    if (o + 1 < cap) out[o++] = q;
    out[o] = 0;
}

static void u128_str(u128 x, char *buf) {
    char tmp[64];
    int n = 0;
    if (x == 0) tmp[n++] = '0';
    while (x) { tmp[n++] = '0' + (int)(x % 10); x /= 10; }
    for (int i = 0; i < n; i++) buf[i] = tmp[n - 1 - i];
    buf[n] = 0;
}

static void mpz_set_u128(mpz_t z, u128 x) {
    mpz_set_ui(z, (unsigned long)(u64)(x >> 64));
    mpz_mul_2exp(z, z, 64);
    mpz_add_ui(z, z, (unsigned long)(u64)x);
}

/* --------------------------------------------------------------- line I/O */

typedef struct {
    FILE *f;
    char *buf;
    size_t cap, beg, end;
    int eof;
    long long lineno;
} Reader;

/* Returns 1 and sets *s,*len for the next line (without '\n'), 0 at EOF.
 * Enforces '\n' termination and printable ASCII. */
static int next_line(Reader *r, char **s, size_t *len) {
    for (;;) {
        char *nl = memchr(r->buf + r->beg, '\n', r->end - r->beg);
        if (nl) {
            char *st = r->buf + r->beg;
            size_t l = (size_t)(nl - st);
            r->beg += l + 1;
            r->lineno++;
            for (size_t i = 0; i < l; i++) {
                unsigned char b = (unsigned char)st[i];
                if (b > 0x7e || b < 0x20)
                    fail(r->lineno, "byte 0x%02x is not printable ASCII "
                         "(no CR, tab, or non-ASCII allowed)", b);
            }
            *s = st;
            *len = l;
            return 1;
        }
        if (r->eof) {
            if (r->end > r->beg) {
                r->lineno++;
                /* Python checks termination before bytes for the last line */
                fail(r->lineno, "line not terminated by \\n (truncated file?)");
            }
            return 0;
        }
        /* compact / grow, then read more */
        if (r->beg > 0) {
            memmove(r->buf, r->buf + r->beg, r->end - r->beg);
            r->end -= r->beg;
            r->beg = 0;
        }
        if (r->end == r->cap) {
            r->cap *= 2;
            r->buf = realloc(r->buf, r->cap);
            if (!r->buf) { fprintf(stderr, "out of memory\n"); exit(3); }
        }
        size_t got = fread(r->buf + r->end, 1, r->cap - r->end, r->f);
        r->end += got;
        if (got == 0) {
            if (ferror(r->f)) fail(-1, "cannot read: %s", strerror(errno));
            r->eof = 1;
        }
    }
}

/* Split into tokens on single spaces (strict).  Returns count. */
#define MAXTOK 4096
typedef struct { const char *s; size_t len; } Tok;

static int tokenize(char *s, size_t len, long long line, Tok *t, int maxt) {
    if (len == 0) fail(line, "blank line");
    int n = 0;
    size_t i = 0, st = 0;
    for (;;) {
        if (i == len || s[i] == ' ') {
            if (i == st)
                fail(line, "tokens must be separated by single spaces "
                     "(no leading/trailing/double spaces)");
            if (n == maxt) fail(line, "too many tokens on one line (> %d)", maxt);
            t[n].s = s + st;
            t[n].len = i - st;
            n++;
            if (i == len) break;
            st = i + 1;
        }
        i++;
    }
    return n;
}

static int tok_is(const Tok *t, const char *lit) {
    size_t l = strlen(lit);
    return t->len == l && memcmp(t->s, lit, l) == 0;
}

/* Validate unsigned decimal without leading zeros. */
static void check_num(const Tok *t, long long line, const char *what) {
    int ok = t->len > 0;
    for (size_t i = 0; ok && i < t->len; i++)
        if (t->s[i] < '0' || t->s[i] > '9') ok = 0;
    if (ok && t->len > 1 && t->s[0] == '0') ok = 0;
    if (!ok) {
        char rep[1024];
        py_repr(t->s, t->len, rep, sizeof rep);
        fail(line, "%s %s is not an unsigned decimal without leading zeros",
             what, rep);
    }
}

/* Parsed number: value if it fits in 63 bits, else big=1. */
static u64 num_small(const Tok *t, int *big) {
    if (t->len > 18) { *big = 1; return 0; }
    u64 v = 0;
    for (size_t i = 0; i < t->len; i++) v = v * 10 + (u64)(t->s[i] - '0');
    *big = 0;
    return v;
}

static u64 num_mod(const Tok *t, u64 mod) {
    u64 r = 0;
    for (size_t i = 0; i < t->len; i++) r = (r * 10 + (u64)(t->s[i] - '0')) % mod;
    return r;
}

/* ------------------------------------------------------------- checker */

typedef struct {
    u64 inm, outm, pmask;
    long long line; /* line of the node that created this region */
    uint8_t n, plen, root;
    uint8_t p[MAXB];
} Region;

static int B;
static u64 FULL;           /* digits 1..B-1 */
static u64 MULT[MAXB + 1]; /* MULT[q] = digits in 1..B-1 divisible by q */
static mpz_t W;
static char *Wstr;
static int nW;
static uint8_t Wd[MAXB]; /* W's digits, most significant first */
static u64 MINV;          /* floor(2^64/B)+1, exact quotient for x < 2^58 */
static int KMAX;          /* max k with B^k <= 2^57 */
static u64 cnt[128];
static u64 n_nodes;
static u64 r_leaves, r_cands;

static inline u64 divB(u64 x) { return (u64)(((u128)x * MINV) >> 64); }

static u64 gcd64(u64 a, u64 b) {
    while (b) { u64 t = a % b; a = b; b = t; }
    return a;
}

static void list_digits(u64 mask, char *out, size_t cap) {
    /* Python list repr of digits, descending */
    size_t o = 0;
    o += snprintf(out + o, cap - o, "[");
    int first = 1;
    for (int d = MAXB - 1; d >= 0; d--)
        if ((mask >> d) & 1) {
            o += snprintf(out + o, cap - o, first ? "%d" : ", %d", d);
            first = 0;
            if (o >= cap - 8) break;
        }
    snprintf(out + o, cap - o, "]");
}

static u64 pool_of(const Region *r) { return FULL & ~r->outm & ~r->pmask; }

/* returns D mask, or 0 if not determined (D is never empty when determined
 * for n >= 1... except n=0, which cannot occur) */
static int determined(const Region *r, u64 pool, u64 *D) {
    int m = r->n - r->plen;
    u64 ip = r->inm | r->pmask;
    int h1 = __builtin_popcountll(ip) == r->n;
    int h2 = __builtin_popcountll(pool) == m;
    u64 d2 = r->pmask | pool;
    if (h1 && h2 && ip != d2)
        fail(-1, "internal: both determinations hold but disagree");
    if (h1) { *D = ip; return 1; }
    if (h2) { *D = d2; return 1; }
    return 0;
}

/* lcm of digit set, exact in u128 (lcm(1..63) < 2^90) */
static u128 lcm_mask(u64 D) {
    static const int primes[] = {2, 3, 5, 7, 11, 13, 17, 19, 23, 29, 31, 37,
                                 41, 43, 47, 53, 59, 61};
    u128 L = 1;
    for (size_t i = 0; i < sizeof primes / sizeof primes[0]; i++) {
        int p = primes[i];
        if (p >= B) break;
        int q = p, best = 1;
        while (q < B) {
            if (D & MULT[q]) best = q;
            q *= p;
        }
        L *= (u128)best;
    }
    return L;
}

static void prefix_mpz(mpz_t z, const Region *r) {
    mpz_set_ui(z, 0);
    for (int i = 0; i < r->plen; i++) {
        mpz_mul_ui(z, z, (unsigned long)B);
        mpz_add_ui(z, z, r->p[i]);
    }
}

static void fail_found(long long line, const mpz_t N) __attribute__((noreturn));
static void fail_found(long long line, const mpz_t N) {
    char *s = mpz_get_str(NULL, 10, N);
    fail(line, "R: found valid N=%s > W=%s", s, Wstr);
}

/* --- rule R --------------------------------------------------------- */

enum { CMP_OK, CMP_FAILANY, CMP_THRESH };

static void rule_R_gmp(const Region *r, u64 restm, u128 L128, long long line) {
    int m = r->n - r->plen;
    mpz_t P, Bm, base, L, rr, cntz, v, t, N;
    mpz_inits(P, Bm, base, L, rr, cntz, v, t, N, NULL);
    prefix_mpz(P, r);
    mpz_ui_pow_ui(Bm, (unsigned long)B, (unsigned long)m);
    mpz_mul(base, P, Bm);
    mpz_set_u128(L, L128);
    mpz_neg(rr, base);
    mpz_fdiv_r(rr, rr, L);
    if (mpz_cmp(Bm, rr) > 0) {
        mpz_sub(cntz, Bm, rr);
        mpz_cdiv_q(cntz, cntz, L);
    } else
        mpz_set_ui(cntz, 0);
    if (mpz_cmp_ui(cntz, R_CAP) > 0) {
        char *s = mpz_get_str(NULL, 10, cntz);
        fail(line, "R: candidate count %s exceeds cap %d", s, R_CAP);
    }
    u64 count = mpz_get_ui(cntz);
    r_leaves++;
    r_cands += count;
    mpz_set(v, rr);
    for (u64 i = 0; i < count; i++) {
        mpz_set(t, v);
        u64 seen = 0;
        int ok = 1;
        for (int j = 0; j < m; j++) {
            unsigned long d = mpz_tdiv_q_ui(t, t, (unsigned long)B);
            u64 bit = 1ULL << d;
            if (!(restm & bit) || (seen & bit)) { ok = 0; break; }
            seen |= bit;
        }
        if (ok && mpz_sgn(t) == 0) {
            mpz_add(N, base, v);
            if (mpz_cmp(N, W) > 0) fail_found(line, N);
        }
        mpz_add(v, v, L);
    }
    mpz_clears(P, Bm, base, L, rr, cntz, v, t, N, NULL);
}

static void rule_R(const Region *r, u64 D, long long line) {
    int m = r->n - r->plen;
    u64 restm = D & ~r->pmask;
    if (__builtin_popcountll(restm) != m) fail(line, "internal: |rest| != m");
    u128 L = lcm_mask(D);
    const u128 LIM = (u128)1 << 126;

    u128 Bm = 1;
    int big = 0;
    for (int i = 0; i < m; i++) {
        if (Bm > LIM / (u128)B) { big = 1; break; }
        Bm *= (u128)B;
    }
    if (big || L > LIM) { rule_R_gmp(r, restm, L, line); return; }

    /* r = (-P*B^m) mod L */
    u128 rr;
    if (L < ((u128)1 << 64)) {
        u64 L64 = (u64)L, Pm = 0;
        for (int i = 0; i < r->plen; i++)
            Pm = (u64)(((u128)Pm * (u64)B + r->p[i]) % L64);
        u64 Bmm = (u64)(Bm % L);
        u64 prod = (u64)(((u128)Pm * Bmm) % L64);
        rr = prod ? (u128)(L64 - prod) : 0;
    } else {
        mpz_t P, z, Lz;
        mpz_inits(P, z, Lz, NULL);
        prefix_mpz(P, r);
        mpz_set_u128(z, Bm);
        mpz_mul(z, z, P);
        mpz_neg(z, z);
        mpz_set_u128(Lz, L);
        mpz_fdiv_r(z, z, Lz);
        /* z < L <= 2^126: export into u128 */
        u64 lo = mpz_getlimbn(z, 0);
        u64 hi = mpz_size(z) > 1 ? mpz_getlimbn(z, 1) : 0;
        rr = ((u128)hi << 64) | lo;
        mpz_clears(P, z, Lz, NULL);
    }
    u128 count = (Bm > rr) ? (Bm - rr + L - 1) / L : 0;
    if (count > R_CAP) {
        char s[64];
        u128_str(count, s);
        fail(line, "R: candidate count %s exceeds cap %d", s, R_CAP);
    }
    r_leaves++;
    r_cands += (u64)count;
    if (count == 0) return;

    /* how does N = p ++ digits(v) compare with W? */
    int mode;
    u128 Wlow = 0;
    if (r->n < nW) mode = CMP_OK;
    else if (r->n > nW) mode = CMP_FAILANY;
    else {
        int c = 0;
        for (int i = 0; i < r->plen && !c; i++)
            c = (r->p[i] > Wd[i]) - (r->p[i] < Wd[i]);
        if (c < 0) mode = CMP_OK;
        else if (c > 0) mode = CMP_FAILANY;
        else {
            mode = CMP_THRESH;
            for (int i = r->plen; i < r->n; i++) Wlow = Wlow * (u128)B + Wd[i];
        }
    }

    int k = m < KMAX ? m : KMAX;
    u64 Bk = 1;
    for (int i = 0; i < k; i++) Bk *= (u64)B;
    int kh = m - k;
    u64 lo = (u64)(rr % Bk), Llo = (u64)(L % Bk);
    u128 hi = rr / Bk, Lhi = L / Bk;
    const u64 restmc = restm;

    for (u128 i = 0; i < count; i++) {
        if (i) {
            lo += Llo;
            hi += Lhi;
            if (lo >= Bk) { lo -= Bk; hi++; }
        }
        u64 seen = 0, t = lo;
        int j;
        for (j = 0; j < k; j++) {
            u64 q = divB(t);
            u64 bit = 1ULL << (t - q * (u64)B);
            if (!(restmc & bit) || (seen & bit)) break;
            seen |= bit;
            t = q;
        }
        if (j < k) continue;
        if (kh) {
            int ok = 1;
            if (hi < ((u128)1 << 58)) {
                u64 h = (u64)hi;
                for (j = 0; j < kh; j++) {
                    u64 q = divB(h);
                    u64 bit = 1ULL << (h - q * (u64)B);
                    if (!(restmc & bit) || (seen & bit)) { ok = 0; break; }
                    seen |= bit;
                    h = q;
                }
            } else {
                u128 h = hi;
                for (j = 0; j < kh; j++) {
                    u64 d = (u64)(h % (u128)B);
                    u64 bit = 1ULL << d;
                    if (!(restmc & bit) || (seen & bit)) { ok = 0; break; }
                    seen |= bit;
                    h /= (u128)B;
                }
            }
            if (!ok) continue;
        }
        /* v's m digits form a permutation of rest: a valid N in R */
        if (mode == CMP_OK) continue;
        u128 v = hi * (u128)Bk + lo;
        if (mode == CMP_THRESH && v <= Wlow) continue;
        mpz_t P, N, vz;
        mpz_inits(P, N, vz, NULL);
        prefix_mpz(P, r);
        mpz_ui_pow_ui(N, (unsigned long)B, (unsigned long)m);
        mpz_mul(N, N, P);
        mpz_set_u128(vz, v);
        mpz_add(N, N, vz);
        if (mpz_cmp(N, W) <= 0) { /* cannot happen; trust the big compare */
            mpz_clears(P, N, vz, NULL);
            fail(line, "internal: fast comparison disagrees with GMP");
        }
        fail_found(line, N);
    }
}

/* --- other rules ---------------------------------------------------- */

/* Apply rule at region; push children onto stack (in reverse so the first
 * child is on top).  Returns rule index char. */
static Region *stk;
static size_t sp, scap;

static void push(const Region *r) {
    if (sp == scap) {
        scap = scap ? scap * 2 : 1024;
        stk = realloc(stk, scap * sizeof *stk);
        if (!stk) { fprintf(stderr, "out of memory\n"); exit(3); }
    }
    stk[sp++] = *r;
}

static void apply(const Region *r, Tok *t, int nt, long long line) {
    char rep[1100];
    int nargs = nt - 1;
    const Tok *rule = &t[0];
    char rc = rule->len == 1 ? rule->s[0] : 0;

    if (r->root) {
        if (rc != 'L') {
            py_repr(rule->s, rule->len, rep, sizeof rep);
            fail(line, "root must use rule L, got %s", rep);
        }
        if (nargs) fail(line, "rule L takes no arguments");
        Region c;
        memset(&c, 0, sizeof c);
        c.line = line;
        for (int n = 1; n <= B - 1; n++) { /* push n=1 first: n=B-1 on top */
            c.n = (uint8_t)n;
            push(&c);
        }
        return;
    }
    if (rc == 'L') fail(line, "rule L is allowed only at the root");

    int m = r->n - r->plen;
    u64 pool = pool_of(r);
    int npool = __builtin_popcountll(pool);

    switch (rc) {
    case 'I': {
        if (nargs != 1) fail(line, "rule I takes exactly one argument");
        check_num(&t[1], line, "I digit");
        int big;
        u64 d = num_small(&t[1], &big);
        char pl[400];
        if (big || d >= MAXB || !((pool >> d) & 1)) {
            list_digits(pool, pl, sizeof pl);
            fail(line, "I %.*s: precondition d in pool fails (pool=%s)",
                 (int)t[1].len, t[1].s, pl);
        }
        if ((r->inm >> d) & 1)
            fail(line, "I %d: precondition d not in In fails", (int)d);
        Region c = *r;
        c.line = line;
        c.outm |= 1ULL << d;
        push(&c);
        c.outm = r->outm;
        c.inm |= 1ULL << d;
        push(&c);
        return;
    }
    case 'P': {
        if (nargs) fail(line, "rule P takes no arguments");
        if (m < 1) fail(line, "P: precondition m >= 1 fails (m=%d)", m);
        Region c = *r;
        c.line = line;
        c.plen = r->plen + 1;
        for (int d = 1; d < B; d++) /* ascending push: largest on top */
            if ((pool >> d) & 1) {
                c.p[r->plen] = (uint8_t)d;
                c.pmask = r->pmask | (1ULL << d);
                push(&c);
            }
        return;
    }
    case 'E': {
        if (nargs) fail(line, "rule E takes no arguments");
        int inp = __builtin_popcountll(r->inm & ~r->pmask);
        if (!(inp > m || npool < m))
            fail(line, "E: region not empty by counting "
                 "(|In\\p|=%d, m=%d, |pool|=%d)", inp, m, npool);
        return;
    }
    case 'B': {
        if (nargs) fail(line, "rule B takes no arguments");
        if (npool < m) fail(line, "B: precondition |pool| >= m fails");
        /* UB digit string: p ++ top m digits of pool; compare by length then
         * lexicographically against W's digits. */
        uint8_t ub[MAXB];
        int ln = 0;
        for (int i = 0; i < r->plen; i++) ub[ln++] = r->p[i];
        u64 pm = pool;
        for (int i = 0; i < m; i++) {
            int d = 63 - __builtin_clzll(pm);
            ub[ln++] = (uint8_t)d;
            pm &= ~(1ULL << d);
        }
        int c;
        if (ln != nW) c = ln > nW ? 1 : -1;
        else {
            c = 0;
            for (int i = 0; i < ln && !c; i++) c = (ub[i] > Wd[i]) - (ub[i] < Wd[i]);
        }
        if (c > 0) {
            mpz_t U;
            mpz_init_set_ui(U, 0);
            for (int i = 0; i < ln; i++) {
                mpz_mul_ui(U, U, (unsigned long)B);
                mpz_add_ui(U, U, ub[i]);
            }
            if (mpz_cmp(U, W) <= 0) fail(line, "internal: B compare disagrees");
            fail(line, "B: UB=%s > W=%s", mpz_get_str(NULL, 10, U), Wstr);
        }
        return;
    }
    case 'U': {
        for (int i = 1; i < nt; i++) check_num(&t[i], line, "U modulus");
        u64 known = r->inm | r->pmask;
        u64 G = 1;
        for (int d = 1; d < B; d++)
            if ((known >> d) & 1) { u64 g = gcd64((u64)d, (u64)B); G = G / gcd64(G, g) * g; }
        for (int i = 1; i < nt; i++) {
            int big;
            u64 mu = num_small(&t[i], &big);
            if (!big && mu < 1) fail(line, "U: modulus must be positive");
            int f1, nondiv;
            if (!big && mu < MAXB) {
                f1 = (known & MULT[mu]) != 0;
                nondiv = __builtin_popcountll(pool & ~MULT[mu]);
            } else { /* mu exceeds every digit */
                f1 = 0;
                nondiv = npool;
            }
            if (!(f1 || nondiv < m))
                fail(line, "U: modulus %.*s is not forced", (int)t[i].len, t[i].s);
            u64 g = gcd64((u64)B, num_mod(&t[i], (u64)B));
            G = G / gcd64(G, g) * g;
        }
        u64 cand = m >= 1 ? pool : (1ULL << r->p[r->plen - 1]);
        u64 bad = cand & MULT[G];
        if (bad) {
            mpz_t M, x, gz;
            mpz_init_set_ui(M, 1);
            mpz_inits(x, gz, NULL);
            for (int d = 1; d < B; d++)
                if ((known >> d) & 1) mpz_lcm_ui(M, M, (unsigned long)d);
            for (int i = 1; i < nt; i++) {
                char tmp[1100];
                memcpy(tmp, t[i].s, t[i].len < 1099 ? t[i].len : 1099);
                tmp[t[i].len < 1099 ? t[i].len : 1099] = 0;
                mpz_set_str(x, tmp, 10);
                mpz_lcm(M, M, x);
            }
            mpz_gcd_ui(gz, M, (unsigned long)B);
            if (mpz_cmp_ui(gz, G) != 0) fail(line, "internal: U gcd disagrees");
            char bl[400];
            list_digits(bad, bl, sizeof bl);
            fail(line, "U: M=%s G=%d divides candidate units digit(s) %s",
                 mpz_get_str(NULL, 10, M), (int)G, bl);
        }
        return;
    }
    case 'S':
    case 'R': {
        if (nargs) fail(line, "rule %c takes no arguments", rc);
        u64 D;
        if (!determined(r, pool, &D))
            fail(line, "%c: precondition D determined fails", rc);
        if (rc == 'S') {
            u64 q = 1, sum = 0;
            for (int d = 1; d < B; d++)
                if ((D >> d) & 1) {
                    u64 g = gcd64((u64)d, (u64)(B - 1));
                    q = q / gcd64(q, g) * g;
                    sum += (u64)d;
                }
            if (sum % q == 0)
                fail(line, "S: sum(D)=%d is divisible by q=%d", (int)sum, (int)q);
            return;
        }
        rule_R(r, D, line);
        return;
    }
    default:
        py_repr(rule->s, rule->len, rep, sizeof rep);
        fail(line, "unknown rule token %s", rep);
    }
}

/* -------------------------------------------------------------- per file */

static void setup_base(int base) {
    B = base;
    FULL = (B == 64) ? ~1ULL : ((1ULL << B) - 2);
    for (int q = 1; q <= MAXB; q++) {
        MULT[q] = 0;
        for (int d = q; d < B; d += q) MULT[q] |= 1ULL << d;
    }
    MINV = (u64)(((u128)1 << 64) / (u128)B) + 1;
    KMAX = 0;
    u128 x = 1;
    while (x * (u128)B <= ((u128)1 << 57)) { x *= (u128)B; KMAX++; }
}

/* W valid in base B?  Also fills Wd/nW. */
static int w_valid(void) {
    if (mpz_sgn(W) <= 0) return 0;
    mpz_t t;
    mpz_init_set(t, W);
    uint8_t tmp[MAXB + 1];
    int n = 0;
    u64 seen = 0;
    int ok = 1;
    while (mpz_sgn(t)) {
        if (n == B) { ok = 0; break; } /* more digits than B-1: repeats */
        unsigned long d = mpz_tdiv_q_ui(t, t, (unsigned long)B);
        if (d == 0 || ((seen >> d) & 1)) { ok = 0; break; }
        seen |= 1ULL << d;
        tmp[n++] = (uint8_t)d;
    }
    mpz_clear(t);
    if (!ok) return 0;
    for (int d = 1; d < B; d++)
        if (((seen >> d) & 1) && !mpz_divisible_ui_p(W, (unsigned long)d)) return 0;
    nW = n;
    for (int i = 0; i < n; i++) Wd[i] = tmp[n - 1 - i];
    return 1;
}

static int next_content(Reader *rd, char **s, size_t *len, const char *expect) {
    while (next_line(rd, s, len))
        if (!(*len > 0 && (*s)[0] == '#')) return 1;
    fail(-1, "unexpected end of file, expected %s", expect);
}

static Tok toks[MAXTOK];

static void check_stream(Reader *rd) {
    char *s;
    size_t len;
    int nt;
    if (!next_line(rd, &s, &len)) fail(1, "empty file");
    if (!(len == 14 && memcmp(s, "a113028-cert 1", 14) == 0))
        fail(rd->lineno, "line 1 must be exactly \"a113028-cert 1\"");

    next_content(rd, &s, &len, "base line");
    nt = tokenize(s, len, rd->lineno, toks, MAXTOK);
    if (nt != 2 || !tok_is(&toks[0], "base")) fail(rd->lineno, "expected \"base <B>\"");
    check_num(&toks[1], rd->lineno, "base");
    {
        int big;
        u64 b = num_small(&toks[1], &big);
        if (!big && b < 2) fail(rd->lineno, "base must be >= 2");
        if (big || b > MAXB)
            fail(rd->lineno, "base %.*s exceeds %d (unsupported by this checker)",
                 (int)toks[1].len, toks[1].s, MAXB);
        setup_base((int)b);
    }

    next_content(rd, &s, &len, "value line");
    nt = tokenize(s, len, rd->lineno, toks, MAXTOK);
    if (nt != 2 || !tok_is(&toks[0], "value")) fail(rd->lineno, "expected \"value <W>\"");
    check_num(&toks[1], rd->lineno, "value");
    free(Wstr);
    Wstr = malloc(toks[1].len + 1);
    memcpy(Wstr, toks[1].s, toks[1].len);
    Wstr[toks[1].len] = 0;
    mpz_set_str(W, Wstr, 10);
    if (mpz_sgn(W) < 1) fail(rd->lineno, "value must be positive");
    if (!w_valid()) fail(rd->lineno, "W=%s is not valid in base %d", Wstr, B);

    next_content(rd, &s, &len, "tree line");
    if (!(len == 4 && memcmp(s, "tree", 4) == 0)) fail(rd->lineno, "expected \"tree\"");

    sp = 0;
    Region root;
    memset(&root, 0, sizeof root);
    root.root = 1;
    root.line = rd->lineno;
    push(&root);
    int end_seen = 0;
    while (next_line(rd, &s, &len)) {
        if (len > 0 && s[0] == '#') continue;
        long long ln = rd->lineno;
        nt = tokenize(s, len, ln, toks, MAXTOK);
        if (nt == 1 && tok_is(&toks[0], "end")) {
            if (sp)
                fail(ln, "\"end\" reached with %zu node(s) still expected "
                     "(first missing child of node at line %lld)",
                     sp, stk[sp - 1].line);
            end_seen = 1;
            break;
        }
        if (!sp) fail(ln, "extra node after the tree closed");
        Region cur = stk[--sp];
        apply(&cur, toks, nt, ln);
        n_nodes++;
        cnt[(unsigned char)toks[0].s[0]]++; /* only 1-char tokens get here */
    }
    if (!end_seen) fail(-1, "missing \"end\" line");
    while (next_line(rd, &s, &len))
        if (!(len > 0 && s[0] == '#')) fail(rd->lineno, "content after \"end\"");
}

static double now(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec + ts.tv_nsec * 1e-9;
}

static int check_path(const char *path) {
    Reader rd;
    memset(&rd, 0, sizeof rd);
    n_nodes = 0;
    r_leaves = r_cands = 0;
    memset(cnt, 0, sizeof cnt);
    double t0 = now();
    if (strcmp(path, "-") == 0) rd.f = stdin;
    else {
        rd.f = fopen(path, "rb");
        if (!rd.f) {
            int e = errno;
            printf("FAIL %s: cannot read: [Errno %d] %s: '%s'\n", path, e,
                   strerror(e), path);
            return 0;
        }
    }
    rd.cap = 1 << 20;
    rd.buf = malloc(rd.cap);
    int ok;
    if (setjmp(fail_jmp) == 0) {
        check_stream(&rd);
        ok = 1;
        printf("PASS base=%d value=%s nodes=%llu rules={", B, Wstr,
               (unsigned long long)n_nodes);
        const char *order = "BEILPRSU";
        int first = 1;
        for (const char *c = order; *c; c++)
            if (cnt[(unsigned char)*c]) {
                printf("%s%c:%llu", first ? "" : ",", *c,
                       (unsigned long long)cnt[(unsigned char)*c]);
                first = 0;
            }
        printf("}\n");
    } else {
        ok = 0;
        if (fail_line >= 0) printf("FAIL %s: %s (line %lld)\n", path, fail_msg, fail_line);
        else printf("FAIL %s: %s\n", path, fail_msg);
    }
    fflush(stdout);
    if (getenv("CERTCHECK_STATS")) {
        double dt = now() - t0;
        fprintf(stderr, "stats %s: nodes=%llu R_leaves=%llu R_candidates=%llu "
                "seconds=%.3f cand_per_s=%.3g\n", path,
                (unsigned long long)n_nodes, (unsigned long long)r_leaves,
                (unsigned long long)r_cands, dt, dt > 0 ? r_cands / dt : 0.0);
    }
    if (rd.f != stdin) fclose(rd.f);
    free(rd.buf);
    return ok;
}

/* --test-rule B W n IN OUT PREFIX TOKEN [ARGS...] */
static u64 parse_list(const char *s, uint8_t *arr, int *cntp) {
    u64 mask = 0;
    int c = 0;
    if (strcmp(s, "-") != 0) {
        const char *q = s;
        while (*q) {
            int d = (int)strtol(q, (char **)&q, 10);
            if (d < 1 || d >= MAXB) { fprintf(stderr, "bad digit\n"); exit(2); }
            mask |= 1ULL << d;
            if (arr) arr[c] = (uint8_t)d;
            c++;
            if (*q == ',') q++;
        }
    }
    if (cntp) *cntp = c;
    return mask;
}

static int test_rule(int argc, char **argv) {
    if (argc < 9) { fprintf(stderr, "usage: --test-rule B W n IN OUT PREFIX TOKEN [ARGS]\n"); return 2; }
    int b = atoi(argv[2]);
    if (b < 2 || b > MAXB) { fprintf(stderr, "base out of range\n"); return 2; }
    setup_base(b);
    free(Wstr);
    Wstr = strdup(argv[3]);
    mpz_set_str(W, Wstr, 10);
    if (!w_valid()) { /* the hook allows any positive W; derive digits anyway */
        mpz_t t;
        mpz_init_set(t, W);
        uint8_t tmp[4096];
        int n = 0;
        while (mpz_sgn(t) && n < 4096) tmp[n++] = (uint8_t)mpz_tdiv_q_ui(t, t, (unsigned long)B);
        mpz_clear(t);
        if (n > MAXB) n = MAXB + 1; /* longer than any region: compare by length */
        nW = n;
        for (int i = 0; i < n && i < MAXB; i++) Wd[i] = tmp[n - 1 - i];
    }
    Region r;
    memset(&r, 0, sizeof r);
    r.n = (uint8_t)atoi(argv[4]);
    r.inm = parse_list(argv[5], NULL, NULL);
    r.outm = parse_list(argv[6], NULL, NULL);
    int pl;
    r.pmask = parse_list(argv[7], r.p, &pl);
    r.plen = (uint8_t)pl;
    int nt = argc - 8;
    for (int i = 0; i < nt; i++) { toks[i].s = argv[8 + i]; toks[i].len = strlen(argv[8 + i]); }
    sp = 0;
    r_leaves = r_cands = 0;
    if (setjmp(fail_jmp) == 0) {
        apply(&r, toks, nt, 1);
        printf("PASS children=%zu R_candidates=%llu\n", sp, (unsigned long long)r_cands);
        return 0;
    }
    printf("FAIL test-rule: %s\n", fail_msg);
    return 1;
}

int main(int argc, char **argv) {
    mpz_init(W);
    if (argc >= 2 && strcmp(argv[1], "--test-rule") == 0) return test_rule(argc, argv);
    if (argc < 2) {
        fprintf(stderr, "usage: certcheck_c FILE [FILE ...]   (FILE may be '-')\n");
        return 2;
    }
    int all = 1;
    for (int i = 1; i < argc; i++)
        if (!check_path(argv[i])) all = 0;
    return all ? 0 : 1;
}
