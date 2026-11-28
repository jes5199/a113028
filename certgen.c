/* certgen.c — emit A113028 maximality certificates, format v1.
 *
 * Spec: docs/certs/CERT-FORMAT.md.  This program searches for the proof
 * tree; it trusts nothing it emits (scripts/certcheck.py re-checks every
 * certificate independently before commit).
 *
 *   certgen B W [cap] > certs/bBB.cert
 *
 * W is the claimed a(B) in decimal.  If the search meets a valid N > W the
 * program aborts with exit 3 (the claim is refuted; no certificate).
 *
 * Strategy (per length n, B-1 down to 1): close with E/B/U/S when any
 * applies; while D is undetermined split I on the largest undecided pool
 * digit; once D is determined use R if its candidate count is <= cap,
 * otherwise split P.
 *
 * Build: gcc -O2 -o certgen certgen.c -lgmp
 */
#include <gmp.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef uint64_t set_t; /* bit d = digit d, 1 <= d <= 63 */

static int B;
static mpz_t W;
static long cap = 65536;
static int pp_B[16], n_pp_B; /* prime powers exactly dividing B */
static FILE *out;
static long long cnt[128];
static long long r_work; /* total R candidates enumerated */

#define POP(x) __builtin_popcountll(x)

static void emit(const char *s) {
    fputs(s, out);
    fputc('\n', out);
    cnt[(unsigned char)s[0]]++;
}

static unsigned long gcdul(unsigned long a, unsigned long b) {
    while (b) { unsigned long t = a % b; a = b; b = t; }
    return a;
}

/* pool, descending, into arr; returns count */
static int pool_list(set_t pool, int *arr) {
    int c = 0;
    for (int d = B - 1; d >= 1; d--)
        if (pool >> d & 1) arr[c++] = d;
    return c;
}

static int forced(int mu, int m, set_t known, set_t pool) {
    for (int d = mu; d < B; d += mu)
        if (known >> d & 1) return 1;
    int nonmult = 0;
    for (int d = 1; d < B; d++)
        if ((pool >> d & 1) && d % mu) nonmult++;
    return nonmult < m;
}

static void set_lcm(mpz_t L, set_t s) {
    mpz_set_ui(L, 1);
    for (int d = 1; d < B; d++)
        if (s >> d & 1) mpz_lcm_ui(L, L, d);
}

/* region: n, In, Out, prefix p[0..plen) ; Pval = value of prefix */
static int pfx[64];

static void go(int n, set_t In, set_t Out, int plen, const mpz_t Pval) {
    set_t full = ((set_t)2 << (B - 1)) - 2; /* digits 1..B-1 */
    set_t pset = 0;
    for (int i = 0; i < plen; i++) pset |= (set_t)1 << pfx[i];
    set_t pool = full & ~Out & ~pset;
    int m = n - plen;
    int parr[64];
    int np = pool_list(pool, parr);
    set_t inrest = In & ~pset;

    /* E */
    if (POP(inrest) > m || np < m) { emit("E"); return; }

    /* B */
    {
        mpz_t ub; mpz_init_set(ub, Pval);
        for (int i = 0; i < m; i++) { mpz_mul_ui(ub, ub, B); mpz_add_ui(ub, ub, parr[i]); }
        int ok = mpz_cmp(ub, W) <= 0;
        mpz_clear(ub);
        if (ok) { emit("B"); return; }
    }

    /* U */
    {
        set_t known = In | pset;
        /* M = lcm(known ∪ ms); only gcd(M,B) matters: gcd(lcm(S),B) = lcm(gcd(s,B)) */
        unsigned long g = 1;
        for (int d = 1; d < B; d++)
            if (known >> d & 1) { unsigned long t = gcdul(d, B); g = g / gcdul(g, t) * t; }
        char buf[512]; int pos = sprintf(buf, "U");
        for (int i = 0; i < n_pp_B; i++)
            if (forced(pp_B[i], m, known, pool)) {
                unsigned long t = pp_B[i];
                g = g / gcdul(g, t) * t;
                pos += sprintf(buf + pos, " %d", pp_B[i]);
            }
        g = gcdul(g, B);
        int alive = 0;
        if (m == 0) alive = pfx[plen - 1] % g == 0;
        else for (int i = 0; i < np; i++) if (parr[i] % g == 0) { alive = 1; break; }
        if (!alive) { emit(buf); return; }
    }

    /* determined? */
    set_t D = 0; int det = 0;
    if (POP(In | pset) == n) { D = In | pset; det = 1; }
    else if (np == m) { D = pset | pool; det = 1; }

    if (det) {
        mpz_t L; mpz_init(L); set_lcm(L, D);
        unsigned long q = mpz_gcd_ui(NULL, L, B - 1);
        if (B == 2) q = 1;
        unsigned long sum = 0;
        for (int d = 1; d < B; d++) if (D >> d & 1) sum += d;
        if (q > 1 && sum % q) { emit("S"); mpz_clear(L); return; }

        /* R candidate count */
        mpz_t Bm, r, c, v, t;
        mpz_inits(Bm, r, c, v, t, NULL);
        mpz_ui_pow_ui(Bm, B, m);
        mpz_mul(r, Pval, Bm); mpz_neg(r, r); mpz_mod(r, r, L);
        if (mpz_cmp(r, Bm) >= 0) mpz_set_ui(c, 0);
        else { mpz_sub(c, Bm, r); mpz_sub_ui(c, c, 1); mpz_fdiv_q(c, c, L); mpz_add_ui(c, c, 1); }
        if (mpz_cmp_ui(c, cap) <= 0) {
            set_t rest = D & ~pset;
            if (mpz_sizeinbase(Bm, 2) <= 126 && mpz_sizeinbase(L, 2) <= 126) {
                /* fixed-width fast path; same enumeration, same decisions */
                typedef unsigned __int128 u128;
                u128 Bm1 = 0, L1 = 0, r1 = 0;
                mpz_export(&Bm1, NULL, -1, sizeof Bm1, 0, 0, Bm);
                mpz_export(&L1, NULL, -1, sizeof L1, 0, 0, L);
                mpz_export(&r1, NULL, -1, sizeof r1, 0, 0, r);
                for (u128 v1 = r1; v1 < Bm1; v1 += L1) {
                    r_work++;
                    u128 t1 = v1;
                    set_t seen = 0; int len = 0, bad = 0;
                    while (t1) {
                        unsigned dg = (unsigned)(t1 % (unsigned)B);
                        t1 /= (unsigned)B;
                        len++;
                        if (dg == 0 || !(rest >> dg & 1) || (seen >> dg & 1)) { bad = 1; break; }
                        seen |= (set_t)1 << dg;
                    }
                    if (bad || len != m || seen != rest) continue;
                    mpz_import(v, 1, -1, sizeof v1, 0, 0, &v1);
                    mpz_mul(t, Pval, Bm); mpz_add(t, t, v);
                    if (mpz_cmp(t, W) > 0) {
                        fprintf(stderr, "REFUTED: valid N > W found: ");
                        mpz_out_str(stderr, 10, t); fputc('\n', stderr);
                        exit(3);
                    }
                }
                mpz_set(v, Bm); /* skip the GMP loop below */
            } else mpz_set(v, r);
            for (; mpz_cmp(v, Bm) < 0; mpz_add(v, v, L)) {
                r_work++;
                mpz_set(t, v);
                set_t seen = 0; int len = 0, bad = 0;
                while (mpz_sgn(t)) {
                    unsigned long dg = mpz_fdiv_q_ui(t, t, B);
                    len++;
                    if (dg == 0 || !(rest >> dg & 1) || (seen >> dg & 1)) { bad = 1; break; }
                    seen |= (set_t)1 << dg;
                }
                if (bad || len != m || seen != rest) continue;
                mpz_mul(t, Pval, Bm); mpz_add(t, t, v);
                if (mpz_cmp(t, W) > 0) {
                    fprintf(stderr, "REFUTED: valid N > W found: ");
                    mpz_out_str(stderr, 10, t); fputc('\n', stderr);
                    exit(3);
                }
            }
            mpz_clears(Bm, r, c, v, t, L, NULL);
            emit("R");
            return;
        }
        mpz_clears(Bm, r, c, v, t, L, NULL);
        /* P split */
        emit("P");
        mpz_t np2; mpz_init(np2);
        for (int i = 0; i < np; i++) {
            pfx[plen] = parr[i];
            mpz_mul_ui(np2, Pval, B); mpz_add_ui(np2, np2, parr[i]);
            go(n, In, Out, plen + 1, np2);
        }
        mpz_clear(np2);
        return;
    }

    /* undetermined: I split on the largest undecided pool digit */
    int d = -1;
    for (int i = 0; i < np; i++) if (!(In >> parr[i] & 1)) { d = parr[i]; break; }
    if (d < 0) { fprintf(stderr, "internal: no split digit\n"); exit(2); }
    char buf[32]; sprintf(buf, "I %d", d); emit(buf);
    go(n, In | (set_t)1 << d, Out, plen, Pval);
    go(n, In, Out | (set_t)1 << d, plen, Pval);
}

int main(int argc, char **argv) {
    if (argc < 3) { fprintf(stderr, "usage: certgen B W [cap]\n"); return 1; }
    B = atoi(argv[1]);
    if (B < 2 || B > 64) { fprintf(stderr, "base out of range (2..64)\n"); return 1; }
    mpz_init(W);
    if (mpz_set_str(W, argv[2], 10) || mpz_sgn(W) <= 0) { fprintf(stderr, "bad W\n"); return 1; }
    if (argc > 3) cap = atol(argv[3]);
    if (cap > 65536) { fprintf(stderr, "cap > 65536 violates format v1\n"); return 1; }
    { int x = B; for (int p = 2; x > 1; p++) if (x % p == 0) { int q = 1; while (x % p == 0) { x /= p; q *= p; } pp_B[n_pp_B++] = q; } }
    out = stdout;
    static char obuf[1 << 20]; setvbuf(out, obuf, _IOFBF, sizeof obuf);
    fprintf(out, "a113028-cert 1\nbase %d\nvalue ", B);
    mpz_out_str(out, 10, W);
    fprintf(out, "\n# generator: certgen.c (format v1), R cap %ld\ntree\n", cap);
    emit("L");
    mpz_t z; mpz_init_set_ui(z, 0);
    for (int n = B - 1; n >= 1; n--) go(n, 0, 0, 0, z);
    fprintf(out, "end\n");
    fflush(out);
    long long tot = 0;
    for (int i = 0; i < 128; i++) tot += cnt[i];
    fprintf(stderr, "base %d nodes %lld  L=%lld I=%lld P=%lld E=%lld B=%lld U=%lld S=%lld R=%lld  r_work=%lld\n",
            B, tot, cnt['L'], cnt['I'], cnt['P'], cnt['E'], cnt['B'], cnt['U'], cnt['S'], cnt['R'], r_work);
    return 0;
}
