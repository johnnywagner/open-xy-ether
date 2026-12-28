// Synthlab engines: resonator, additive, barcode, ether, twist, gem (docs/ENGINES.md for what each knob does).
// Each one: a control routine once per 64-sample block (pitch, knob curves, coefficients, all in log2 through
// one exp2 table), then short sample loops with their state in registers, as stock's voices do.
// Change anything here, then run tools/test.sh: the golden test says whether any engine's sound changed.
#include "engines.h"

// Gem's anti-alias taper for an operator at increment inc, 20 (0.5 - f/fs)^4, Q30 (barcode and gem)
static inline q31 fm_nf(u32 inc) {
    if (inc >= 0x80000000u) return 0;
    q31 u = HALF - (q31)(inc >> 1);
    return mul(sq(sq(u)), QF(0.625)) << 4;
}
#define L2_FS Q16(15.428491)            // log2(44100)
#define L2_NYQ Q16(30.728)                    // log2 of ~18.3 kHz as a phase increment, Q16
#define NYQ_CAP 0x6a000000u             // ~18.3 kHz as a phase increment
#define HALF_CAP 0x3a000000u            // ~10 kHz: the half rate's top (resonator)
#define ADDITIVE_CAP 0x67580000u  // ~17.8 kHz: additive's, two semitones under ~20 kHz (additive_set)

static void zero(void *p, int bytes) {
    u32 *w = (u32 *)p;
    for (int i = 0; i < bytes / 4; ++i) w[i] = 0;
}
// The segment of a knob split into n equal parts, and the fraction inside it (clamped at the top).
INL int seg_of(q31 v, int n, q31 *frac) {
    int i = stepn(v, n);
    if (i >= n) { *frac = Q1; return n - 1; }
    *frac = stepfrac(v, n);
    return i;
}
// sqrt(eps) for a ring time, as eps_t60 gives eps.
INL q31 sqrt_eps_t60(i32 t60) { return (q31)exp2s((Q16(18.36) - t60 + Q16(31)) >> 1, 0); }
// A half-sine mallet: increment and amplitude for a hit lasting 2^l2t seconds, its area held.
INL void mallet(i32 l2t, q31 level, u32 *inc, q31 *amp) {
    *inc = exp2s(Q16(32) - l2t - L2_FS, 0);                  // (at the half rate)
    if (*inc > 0x2aaaaaaau) *inc = 0x2aaaaaaau;              // at least three samples, or the pulse falls between them
    *amp = mul(mul(QF(0.9), (q31)*inc), level);
}

#define NOINL static __attribute__((noinline))
// To the output rate: the half-band's two allpass paths at the half rate (each 2 first-order sections; old Resonator's),
// the even outputs from one, the odd from the other. Worked at half scale, so no state overflows.
static const q31 HB_C[4] = { 291422081, 914074010, 1498467125, 1944787603 };
// (Q4 1: the input is at a quarter scale, as resonator sums it, so it is doubled, saturating, where the others are halved;
// Q4 2: at half scale already, as ether sums it.)
template <int Q4> NOINL q31 half_up(Half *z, const q31 *in, q31 *out) {
    q31 pk = 0;
    q31 h = z->h, a0 = z->a0, a1 = z->a1, b0 = z->b0, b1 = z->b1;
    const q31 c0 = HB_C[0], c1 = HB_C[1], c2 = HB_C[2], c3 = HB_C[3];
    for (int n = HB; n; --n) {
        const q31 s = Q4 == 1 ? adds(in[0], in[0]) : Q4 == 2 ? in[0] : in[0] >> 1; ++in;
        const q31 t0 = adds(mul(c0, subs(s, a0)), h), t1 = adds(mul(c2, subs(t0, a1)), a0);   // (saturating: a full-scale
        const q31 u0 = adds(mul(c1, subs(s, b0)), h), u1 = adds(mul(c3, subs(u0, b1)), b0);   // pulse swings the states past it)
        h = s; a0 = t0; a1 = t1; b0 = u0; b1 = u1;
        if (Q4 == 1) { out[0] = t1; out[1] = u1; out += 2;   // (rounded and doubled after: rs_pass, from the peak)
            const q31 ax = t1 ^ (t1 >> 31), ay = u1 ^ (u1 >> 31); pk = ax > pk ? ax : pk; pk = ay > pk ? ay : pk; continue; }
        out[0] = adds(t1, t1); out[1] = adds(u1, u1); out += 2;
    }
    z->h = h; z->a0 = a0; z->a1 = a1; z->b0 = b0; z->b1 = b1;
    return pk;
}
// ----------------------------------------------------------------------------
// 4. ether: ten partials with the odd harmonics of other tunings. halo, light, orbit, unison.
// ----------------------------------------------------------------------------
// The 7th, 11th and 13th harmonics sit between the notes of our scale; a tone built on them is still on
// its note but sounds from somewhere else. Halo crossfades a plain harmonic series into one led by
// them. Light moves the upper five partials through a detuned unison and thirteen even steps, every one in tune, in pitch order, laid out as stock Axis's
// ratio is (the fifth at 25, two octaves at 50; eleven steps until 4 Dec 2026): a second voice's harmonics 1 .. 5 on the
// note, the two detuned apart (00 .. 12, below), a fourth, a fifth, an octave, an octave and a fourth, a twelfth, two octaves, two octaves and a
// fourth, two octaves and a fifth, two octaves and a harmonic 7th, three octaves, three octaves and a whole tone (the overtones 6, 7, 8, 9 in
// turn), then three octaves and a fourth and three octaves and a fifth
// over the note (ETH_UR), fourths and fifths taking turns; the lower five stay on the note's harmonics. Orbit is Risset's harmonic
// arpeggio: each partial's level follows c = (1 + cos(2 pi k t)) / 2 raised to a power that orbit takes through 0, 1, 2, 4
// and 8 (at 00, 25, 50, 75 and 99, blended straight between), so the partials light up one after another in slow, turning
// patterns, one turn in about 21.5 s. Unison doubles the tone, one copy tuned up and one down, up to 26 cents apart each way
// (squared, so the low end is fine): from a slow phasing to a wide, beating chorus, the note in the middle.
static const uint8_t ETH_K[NE] = { 1, 2, 3, 4, 5, 7, 9, 11, 13, 14 };
// cos w = 1 - 2 sin^2(w / 2) for a sine's increment, worked out again only when the increment changes
INL q31 eth_cos(u32 inc) { q31 s2 = sq(sin_hq(inc >> 1)); return Q1 - s2 - s2; }
// The partials are recursive sines (y = 2 cos w y1 - y2, one multiply a sample) at half scale, restarted exactly from their
// phases every block, so they cannot drift; each is added into out (at half the level) times a gain ramped straight across
// the block from where the last block's ended to this one's, so a level never steps (a knob's jump, a p-lock or the
// orbit's own movement). For a partial's two unison copies played as one sine, the gain is also their envelope (below),
// drawn in 2^sh straight pieces, g[0] .. g[2^sh]. (Out of line and counted down, so the compiler keeps a hardware loop.)
template <int SH> NOINL void eth_one(q31 *out, u32 p, u32 i, q31 c, const q31 *g) {
    q31 y1 = sin_hq(p - i) >> 1, y2 = sin_hq(p - (i << 1)) >> 1;
    for (int k = 0; k < 1 << SH; ++k) {
        const q31 ad = ((g[k + 1] >> 5) - (g[k] >> 5)) << SH;
        q31 ga = g[k];
        for (int n = HB / 2 >> SH; n; --n) {
            y2 = (mul(c, y1) << 1) - y2; ga += ad; out[0] = adds(out[0], mul(y2, ga));
            y1 = (mul(c, y2) << 1) - y1; ga += ad; out[1] = adds(out[1], mul(y1, ga));
            out += 2;
        }
    }
}
// A unison partial whose copies beat fast: its envelope in two or four pieces (rare: only the top partials at a wide unison).
NOINL void eth_beat(q31 *out, u32 m, u32 in, q31 c, q31 *g, q31 A0, q31 tu, u32 d, u32 st, int sh) {
    const q31 ld = (tu - A0) >> sh;
    for (int j = 1; j <= 1 << sh; ++j) g[j << (2 - sh)] = mul((A0 + ld * j) << 1, sin_fast(d + (st >> sh) * (u32)j));
    if (sh == 1) { g[1] = (g[0] >> 1) + (g[2] >> 1); g[3] = (g[2] >> 1) + (g[4] >> 1); }   // (two pieces, as four)
    eth_one<2>(out, m, in, c, g);
}
// A partial's level along the orbit: c to the power 0, 1, 2, 4, 8 across the orbit knob's quarters.
static q31 eth_orbit(const Ether *s, int i, int oi, q31 of) {
    const int k = ETH_K[i];
    q31 a = s->a0[i];
    if (k > 1) {
        q31 c = (Q1 >> 1) + (sin_fast(s->orb * (u32)k + 0x40000000u) >> 1);
        q31 pw[5] = { Q1, c, sq(c), 0, 0 };
        pw[3] = sq(pw[2]); pw[4] = sq(pw[3]);
        a = mul(a, pw[oi] + mul(pw[oi + 1] - pw[oi], of));
    }
    return s->ic[i] ? a : 0;
}
// Partial i's increment and cos w for the latest note, light and unison (out of line: a held note skips it). Without unison
// both copies are kept on the note, so a partial still waiting to be retuned when unison comes on plays in tune.
// The note's own increment (at the half rate) times the partial's ratio: whole for the lower five, which stay on the note's
// harmonics, ETH_UR (Q25) for the upper five; none past ~10.3 kHz (with unison's upper copy), the half band's edge (cap).
NOINL void eth_part(Ether *s, int i) {
    const u32 bi = s->bi, cap = s->cap;
    u32 in;
    if (i < 5) {
        const u32 k = ETH_K[i]; in = (bi >> 16) * k > (cap >> 16) ? 0 : bi * k;
        if (s->ws == 0) in = (u32)mul((q31)(in >> 1), s->wl) << 2;   // light under 13: the note's own harmonics detuned down
    }
    else {
        q31 ur = (q31)ETH_UR[s->ws * 5 + i - 5];
        if (s->ws == 0) ur = mul(ur, s->wd) << 1;             // light under 13: the second voice detuned up (wd, Q30)
        const u32 m = bi > cap ? 0xffffffffu : (u32)mul((q31)bi, ur); in = m > cap >> 6 ? 0 : m << 6;
    }
    s->ic[i] = in;
    s->cv[i] = eth_cos(in);                                   // the copies, up and down by du (to first order below), are
    s->ua[i] = s->du ? (u32)mul((q31)(in >> 1), (q31)(s->ud >> 1)) << 3 : in;   // played as one sine at their mean (below)
}
// What the knobs and the note set, kept while they hold. A change marks what it touches: the note, light or unison every
// partial's tuning (five a block, so each follows within a block, 1.45 ms), halo every partial's level (taken up as the
// orbit's round robin comes to it, a third a block, as the orbit's own levels are). So a moving knob or a bend costs a
// held note's block plus five partials' tuning at most.
INL void ether_keys(Voice *v, const q31 *p) {
    Ether *s = &v->u.ether;
    if (p[3] != s->key[3]) {
        const i32 du = mul(sq(p[3]), Q16(0.0217));            // unison: each copy up to 26 cents off the note
        s->uq = HALF + (du >= 164 ? QF(0.2071) : mul(QF(0.2071), du * 13094412));   // Q30: two copies apart add in power
        s->du = du;
        s->ud = du ? exp2s(Q16(30) + du, 0) : 0;              // the copies' tuning, as a ratio (Q30)
        s->cap = exp2s(Q16(30.9) - du, 0);
        s->key[3] = p[3]; s->tp = (1 << NE) - 1;
    }
    if (v->note != s->key[0] || p[1] != s->key[2]) {
        const q31 lv = p[1];                                  // light: 00 .. 12 one sweep, the second voice on the note, in
        if (lv < QF(0.1295)) {                                // tune at 00 and pulled apart to 50 cents at 12, the second
            s->ws = 0;                                        // voice up and the note's harmonics down, 25 cents each, so
            const q31 x = mul(lv, QF(0.9652)) << 3;           // the pair stays centred on the note (squared, so it starts
            const i32 dc = mul(Q16(25.0 / 1200), sq(x));      // slow); 13 .. 99 thirteen even steps (as Axis's ratio: the
            s->wd = exp2s(Q16(30) + dc, 0);                   // fifth at 25, two octaves at 50). A knob's word is its
            s->wl = exp2s(Q16(30) - dc, 0);                   // value / 100 exactly, so 13 starts the fourth
        } else {                                              // (B) each value's row (ETH_LV): the steps, and a cluster in every gap from the octave up
            const int v = (mul(lv, QF(0.78125)) + (1 << 23)) >> 24;   // (the value, rounded: lv x 100)
            s->ws = ETH_LV[v > 99 ? 99 : v];
        }
        s->bi = exp2s(note_log2inc(v->note) + Q16(1), 0);
        s->key[0] = v->note; s->key[2] = p[1]; s->tp = (1 << NE) - 1;
    }
    if (p[0] != s->key[1]) { s->key[1] = p[0]; s->hp = (1 << NE) - 1; s->hn = NE; }
}
#define ETH_TUNES 1   // partials retuned a block, when the note or a knob moves
// Partial i's level (log2, crossfaded in dB so it moves evenly) along halo: 20 .. 80 crossfades the plain series into the one
// led by the 7th, 11th and 13th (as 00 .. 99 did until 30 Nov 2026); under 20 the plain series darkens, its partials tilted down
// by up to log2 k (6 dB an octave at 00); over 80 the crossfade carries on past the halo, to 1.75 of the way at 99. Each end
// starts at the middle's pace and quickens (a d + (1 - a) d^2), so the knob only widens. (A level common to every partial,
// taken off over 80 so they stay under 1, is put back by eth_k, which holds the sum.)
INL q31 eth_a0(int i, q31 x) {
    const i32 l0 = ETH_L0[i], dl = ETH_L1[i] - ETH_L0[i];
    if (x < QF(0.2)) {
        const q31 d = mul(QF(0.2) - x, QF(0.625)) << 3;      // 0 .. 1 from 20 down to 00
        return exp2q(l0 - mul(LOG2K[ETH_K[i]], mul(QF(0.26), d) + mul(QF(0.74), sq(d))));
    }
    if (x <= QF(0.8)) return exp2q(l0 + mul(dl, mul(x - QF(0.2), QF(0.8333333)) << 1));
    const q31 e = mul(x - QF(0.8), QF(0.625)) << 3;          // 0 .. 1 from 80 up to 99
    const q31 h = mul(QF(1.0 / 3), e) + mul(QF(0.4166667), sq(e));   // past the halo, 0 .. 0.75
    return exp2q(l0 + dl + mul(dl - Q16(3), h));
}
// The level that holds ether equally loud along halo (tools/measure/ether_level.cpp measures it and fits these): log2 of the
// gain (Q8 octaves), rows orbit 00, 25, 50, 75, 99 (where its power changes course), columns halo 00, 05 .. 95, 100 (so 20 and
// 80, where eth_a0 changes course, are points), drawn straight between. eth_k holds the partials' power, but the ear hears the
// same power quieter low down and spread over fewer bands: without it halo 00 (nearly a sine) was ~9 dB under the default and
// 99 ~2.5 dB over at orbit 99 (level at orbit 00, so orbit is the second axis). 0 at the default (halo 78, orbit 99); a cut
// where it was louder, a lift where it was quieter, held where the peaks would pass 0.92 of full scale (the lowest halo
// stays a few dB under). Only the level: every partial keeps its share.
static const int16_t ETH_LEVEL[5][21] = {
    {  197,  176,  140,  107,   88,   86,   78,   69,   59,   49,   38,   28,   19,   10,    4,    0,  -10,  -19,  -25,  -22,  -13, },
    {  218,  203,  188,  161,  123,  118,  112,  105,   96,   85,   73,   61,   47,   34,   20,    8,   -3,  -14,  -25,  -25,   -7, },
    {  231,  220,  208,  159,  123,  119,  113,  107,   98,   88,   77,   64,   51,   37,   24,    9,   -3,  -17,  -32,  -40,  -30, },
    {  248,  241,  208,  151,  118,  114,  109,  102,   94,   85,   74,   63,   50,   37,   23,   10,   -4,  -19,  -38,  -52,  -47, },
    {  249,  249,  188,  139,  109,  106,  101,   95,   88,   79,   70,   59,   47,   35,   22,    9,   -3,  -20,  -40,  -58,  -55, },
};
static const q31 ETH_SHARE[NE + 1] = { 0, Q1, QF(1.0 / 2), QF(1.0 / 3), QF(1.0 / 4), QF(1.0 / 5), QF(1.0 / 6), QF(1.0 / 7), QF(1.0 / 8),
                                       QF(1.0 / 9), QF(1.0 / 10) };   // 1 / n
// ETH_LEVEL at halo x and orbit's segment oi and fraction of (as ether_render has them), log2 Q16
INL i32 eth_lvl(q31 x, int oi, q31 of) {
    q31 f; const int i = seg_of(x, 20, &f);
    const int16_t *r0 = ETH_LEVEL[oi], *r1 = ETH_LEVEL[oi + 1];
    const i32 a = r0[i] + mul(r0[i + 1] - r0[i], f), b = r1[i] + mul(r1[i + 1] - r1[i], f);
    return (a + mul(b - a, of)) << 8;
}
// A partial's level is tg K << 2: a / sqrt(sum a^2 / 4) times the level, over 2 (+4.5 dB on 0.2, 26 Nov 2026; 0.92 the level
// velocity 0.8 gave before the OP-XY's own velocity took it over), times halo's (hl, ETH_LEVEL); with unison, each copy's
// (times 1 .. 1.41).
static q31 eth_k(const Ether *s) {
    q31 S = 0;
    for (int i = 0; i < NE; ++i) S += mul(s->tg[i], s->tg[i]) >> 2;
    if (S < 0x10000) S = 0x10000;                             // (partial 1, a = 1, keeps it over 1/4)
    const int n = norm_bits(S) & ~1, sh = (n >> 1) - 2;       // the level held: G = 1 / sqrt(sum a^2 / 4), Q28, from a seed
    const q31 xn = S << n;                                    // and two Newton steps (as sqrt_q31), held under 8
    q31 y = RSQRT_T[(xn >> 25) - 16];
    for (int k = 0; k < 2; ++k) y = mul(y, (3 << 28) - (mul(xn, mul(y, y)) >> 1)) << 2;
    const q31 G = sh <= 0 ? y >> -sh : y > (0x7fffffff >> sh) ? 0x7fffffff : y << sh;
    const q31 K = mul(mul(G, QF(0.336 * 0.92)), s->hg) << 1;  // (halo's level, Q30: hg = 2^hl, under 2)
    return s->du ? mul(K, s->uq) : K;
}
// The level that holds it even (ETH_LEVEL) a share of the way: with halo's partials 1 / those left, so it lands with the last
// and keeps step with the sound; else a third (orbit's pace); the last few steps at once, so held knobs land on it. Out of
// line, and only while it moves: a held note's block skips it (on the device each code line a block costs far more than in
// the simulator: this, inline, was ~0.17% of every block).
NOINL void eth_level(Ether *s, q31 orb, int oi, q31 of, int hn) {
    if (s->key[1] != s->hk[0] || orb != s->hk[1]) { s->ht = eth_lvl(s->key[1], oi, of); s->hk[0] = s->key[1]; s->hk[1] = orb; }
    const i32 t = s->ht, dl = t - s->hl;
    s->hl = hn <= 1 || (dl > -64 && dl < 64) ? t : s->hl + mul(dl, ETH_SHARE[hn]);
    s->hg = (q31)exp2s(s->hl, 30);
}
static void ether_render(Voice *v, const q31 *p, q31 *final) {
    Ether *s = &v->u.ether;
    const q31 orb = p[2];
    q31 of; const int oi = seg_of(orb, 4, &of);
    if (v->first) {
        s->orb = 0x18000000u + (rnd(&v->rng) >> 3);           // start partway through the pattern, not where all align
        s->orb += 290000u;
        s->key[0] = -1; s->key[3] = -1;
        ether_keys(v, p);
        for (int i = 0; i < NE; ++i) { eth_part(s, i); s->a0[i] = eth_a0(i, p[0]); }
        s->key[1] = s->hk[0] = p[0]; s->hk[1] = orb; s->hl = s->ht = eth_lvl(p[0], oi, of); s->hg = (q31)exp2s(s->hl, 30);
        for (int i = 0; i < NE; ++i) s->tg[i] = eth_orbit(s, i, oi, of);
        const q31 K = eth_k(s);
        for (int i = 0; i < NE; ++i) {                        // the levels the sound starts on (the copies together: twice one)
            s->gl[i] = s->ic[i] ? mul(s->tg[i], K) << 2 : 0;
            s->gg[i] = s->du ? s->gl[i] << 1 : s->gl[i];
        }
        s->tp = s->hp = 0;
        for (int n = 0; n < BLOCK; ++n) final[n] = 0;         // the setting up only, the sound from the next (1.45 ms later)
        return;
    }
    s->orb += 290000u;                                        // the arpeggio turns once in ~21.5 s
    ether_keys(v, p);
    for (int j = 0, n = 0; j < NE && n < ETH_TUNES && s->tp; ++j) {   // the partials' tuning, in turn
        const int i = s->tr; s->tr = i == NE - 1 ? 0 : i + 1;
        if (s->tp >> i & 1) { eth_part(s, i); s->tp &= ~(1 << i); ++n; }
    }
    int hn = 3;                                               // (orbit's own pace: its levels take three blocks)
    for (int j = 0; j < NE && s->hp; ++j) {                   // halo's levels, one partial a block, in turn
        const int i = s->hr; s->hr = i == NE - 1 ? 0 : i + 1;
        if (s->hp >> i & 1) { s->a0[i] = eth_a0(i, s->key[1]); s->hp &= ~(1 << i); hn = s->hn; if (s->hn) --s->hn; break; }
    }
    if (s->key[1] != s->hk[0] || orb != s->hk[1] || s->hl != s->ht) eth_level(s, orb, oi, of, hn);   // (ETH_LEVEL, moving)
    s->rr = s->rr >= 2 ? 0 : s->rr + 1;                       // the orbit moves slowly: a third of the partials' levels a block
    for (int i = s->rr; i < NE; i += 3) s->tg[i] = eth_orbit(s, i, oi, of);
    q31 K = eth_k(s);
    q31 out[HB];                                              // at the half rate (partials above ~10 kHz left out), half scale
    for (int n = 0; n < HB; ++n) out[n] = 0;
    if (!s->du) {
        // unison just turned off: a partial's two copies may sit apart (the beat they had got to). Snapping them together put
        // every partial back in step at once, as at the note's start, and the start was heard again; instead the gap closes over
        // ~0.2 s (its half shrinks 1/128 a block), the pair played as one sine at their mean, its envelope turning
        for (int i = 0; i < NE; ++i) {
            const u32 in = s->ic[i];
            const q31 A = in ? mul(s->tg[i], K) << 2 : 0;
            s->gl[i] = A;
            u32 m = s->ph[i]; q31 e1 = Q1, g0 = s->gg[i];
            if (s->ph2[i] != s->ph[i]) {
                const i32 d = (i32)(s->ph[i] - s->ph2[i]) >> 1;   // half the difference; the mean is ph2 + d
                m = s->ph2[i] + (u32)d;
                if ((u32)d != s->dh[i]) g0 = -g0;             // (half a turn from where unison left its mean: the other side)
                i32 dn = d - (d >> 7);
                if (dn > -256 && dn < 256) dn = 0;            // (then in step: one sine again)
                e1 = sin_fast((u32)dn + 0x40000000u);
                s->ph2[i] = m + (in << 5) - (u32)dn; s->ph[i] = m + (in << 5) + (u32)dn;
            } else { s->ph[i] += in << 5; s->ph2[i] = s->ph[i]; }
            q31 g[2]; g[1] = mul(A, e1); g[0] = g0;
            s->gg[i] = g[1]; s->dh[i] = (u32)((i32)(s->ph[i] - s->ph2[i]) >> 1);
            if (in) eth_one<0>(out, m, in, s->cv[i], g);
        }
    }
    else {
        // unison: a partial's two copies, a = in (1 + u) and b = in (1 - u), are one sine at in times 2 cos of half their
        // difference (dh, kept on its own: half of ph - ph2 would jump half a turn, with the mean, once a beat, and the gain
        // carried from the block before would then start on the wrong side): an envelope that turns (a - in) a block, drawn straight in one, two or four pieces (each under half a
        // radian: within 3% of the curve; at most ~1.4 radians a block, at 26 cents and 10.3 kHz)
        for (int i = 0; i < NE; ++i) {
            const u32 in = s->ic[i], a = s->ua[i], b = in - (a - in);
            const q31 tu = in ? mul(s->tg[i], K) << 2 : 0, A0 = s->gl[i];
            s->gl[i] = tu;
            if (!in) { s->gg[i] = 0; continue; }
            const u32 d = s->dh[i] + 0x40000000u, st = (a - in) << 5;   // half the difference, as a cosine's phase
            const int sh = st < 0x14000000u ? 0 : st < 0x28000000u ? 1 : 2;
            q31 g[5];
            g[0] = s->gg[i];
            const u32 m = s->ph2[i] + d - 0x40000000u;
            if (!sh) {
                g[1] = s->gg[i] = mul(tu << 1, sin_fast(d + st));
                eth_one<0>(out, m, in, s->cv[i], g);
            } else { eth_beat(out, m, in, s->cv[i], g, A0, tu, d, st, sh); s->gg[i] = g[4]; }
            s->ph[i] += a << 5; s->ph2[i] += b << 5; s->dh[i] += st;
        }
    }
    half_up<2>(&s->up, out, final);
}

// ============================================================================
typedef void (*RenderFn)(Voice *, const q31 *, q31 *);
static const RenderFn RENDER[ENGINE_COUNT] = {
    ether_render, ether_render, ether_render, ether_render, ether_render, ether_render,
};
// Each engine's state: syn_start clears only the voice's header and that (additive's less its tables, the others are under 400 bytes).
static const int STATE_BYTES[ENGINE_COUNT] = {
    (int)sizeof(Ether), (int)sizeof(Ether), (int)sizeof(Ether), (int)sizeof(Ether), (int)sizeof(Ether), (int)sizeof(Ether),
};
SYN_API void syn_start(Voice *v, i32 engine, i32 note_q8, q31 velocity, u32 seed) {
    engine = engine < 0 || engine >= ENGINE_COUNT ? 0 : engine;
    zero(v, (int)((char *)&v->u - (char *)v) + STATE_BYTES[engine]);
    v->engine = engine;
    v->note = note_q8;
    v->vel = clampq(velocity, 0, Q1);
    v->rng = seed ? seed : 0x9e3779b9u;
    v->first = 1;
}

// Which knobs glide (a bit each, knob 1 the lowest): as stock's engines do, each continuous knob follows the host's word through
// a one-pole, a fifth of the way a block (6.5 ms, stock Wavetable's), so an LFO, a turn or a p-lock, which the OP-XY steps once a
// block, moves the sound smoothly. The three that change the sound most a step (barcode's depth and feedback, twist's res;
// KNOB_SLOW) go a tenth of the way (13.8 ms, stock Hardsync's). It takes the word at once on a note's first block, and once within 1/1024 of it, so a
// held knob is exactly the host's (and the engines' change detectors rest). The stepped knobs take it as it is, as stock's do:
// resonator's body, barcode's ratio and color, ether's light, gem's cut. Additive's are all left as they are: it takes its
// knobs once a table round (49 ms) and crossfades.
#define KNOB_SMOOTH 0xefd60eu                                 // four bits an engine, resonator's the lowest: 0xe 0x0 0x6 0xd 0xf 0xe
#define KNOB_SLOW 0x040600u                                   // of those, the slow ones: barcode 0x6, twist 0x4
SYN_API void syn_render(Voice *v, const q31 *params, q31 *out) {
    u32 sm = v->first ? 0 : KNOB_SMOOTH >> (v->engine << 2), sl = KNOB_SLOW >> (v->engine << 2);
    q31 *kp = v->kp;
    for (int i = 4; i; --i, sm >>= 1, sl >>= 1, ++kp) {
        const q31 w = clampq(*params++, 0, Q1), d = w - *kp;
        if (UNLIKELY(d != 0))                                 // (a held knob: nothing to do)
            *kp = sm & 1 && (u32)d + (1u << 21) >= (1u << 22) ? *kp + mul(d, sl & 1 ? QF(0.1) : QF(0.2)) : w;
    }
    RENDER[v->engine](v, v->kp, out);
    v->first = 0;
}

SYN_API i32 syn_voice_size(void) { return (i32)sizeof(Voice); }
// log2 of x > 0, Q16. Normalize the unsigned increment, then find its place in EXP2T
// (2^(i/256), Q30) and interpolate within that 1/256 octave.
static i32 log2_q16(u32 x) {
    const i32 shift = x >> 31 ? 0 : norm_pos((q31)x) + 1;
    const i32 e = 31 - shift;
    const u32 m = (x << shift) >> 1;
    // The eight fixed steps let Blackfin use constant offsets on changing pitches.
    u32 i = EXP2T[128] <= m ? 128 : 0;
    if (EXP2T[i + 64] <= m) i += 64;
    if (EXP2T[i + 32] <= m) i += 32;
    if (EXP2T[i + 16] <= m) i += 16;
    if (EXP2T[i +  8] <= m) i +=  8;
    if (EXP2T[i +  4] <= m) i +=  4;
    if (EXP2T[i +  2] <= m) i +=  2;
    if (EXP2T[i +  1] <= m) i +=  1;
    const u32 a = EXP2T[i], b = EXP2T[i + 1];
    return (e << 16) + (i32)(i << 8) + (i32)(((m - a) << 8) / (b - a));
}
SYN_API i32 syn_note_q8(u32 inc) {
    if (inc == 0) return 0;
    // Equal temperament (12 x 256 Q8 a Q16 octave), so an in-tune key's increment gives that key exactly, as the player
    // plays it (note_log2inc's own step, 5461 / 256, is 0.006% wider: up to 0.4 cent at the keyboard's ends).
    const i32 d = log2_q16(inc) - LOG2_INC_A4;
    return 69 * 256 + ((d * 3 + 32) >> 6);
}
