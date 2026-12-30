// ether: the guide's Cube ring example (ui-manifesto/synth-screens.md, "Cube ring"), on ether's knobs. Frozen at the
// screens lab's final settings (profile can5, 25 Nov 2026); the lab's archive is ~/Desktop/xyfwmods/synthlab/ui.
// A ring of ten small isometric cubes, one per partial, round a light in its middle: a floating crystal (an
// octahedron), flat shaded and edged in black like the cubes. A lit cube with a tail fading to black behind it
// goes round and round the ring. No header bar: the titles and values sit on black.
//   halo     the tail's length: one cube at 00, seven by 99, as more partials glow
//   light    the light's glow: at 00 the crystal's top face dark grey and its far faces darkest grey, white at 99
//   orbit    the cubes themselves turning round the ring, the light riding along: from slow (a turn about every
//            60 s) at 00 to about a turn every 3 s at 99
//   unison   the light's speed round the ring: about 1.3 cubes a second at 00, 4.5 at 50, 12 at 99
// Fixed: while a note sounds the light runs a little faster (up to about one more cube a second, easing in
// and out); faces turned to the light brighten and faces turned away darken, so the shading follows each cube
// round the ring. Each note bounces the next cube along the ring (the first note the lit one), up and down
// with a little second hop, and swells the crystal a little.
// Building it: the cubes are alike, so the ten triples of face nodes draw whichever cubes are at each depth,
// furthest first; the light sits between the back five cubes and the front five, so it shows behind the
// near side of the ring and in front of the far side.
#include "common.h"

#define CX 240
#define CY 128
#define N 10
#define S 17.f
#define RR 74
#define FACES 3
#define LIGHT0 (N * FACES)              // nodes 30..33: the crystal's four faces
#define LIGHTS 4
#define LIGHT_Y (CY - 12)               // the crystal floats at the cubes' middle height
#define WHITE 9                         // palette 9: white, edged in black as the cubes
#define HOP 410                         // Q10 s: a bounce's main arc, then a small one a third as long
#define NODES (LIGHT0 + LIGHTS)

// the fixed amounts (0..1024): how much faster a note runs the light, how high it bounces a cube, how much the
// light lights the cubes' faces
#define ORBIT 310               // a note adds up to 0.9 cube a second
#define LIFT 879                // a bounce up to 24 px
#define SHINE 1024
// the knobs' ranges: unison (knob 4) sweeps 46..99 of the light's speeds, orbit (knob 3) 23..99 of the ring's spin
#define UNI_LO 46
#define UNI_HI 99
#define SPIN_LO 23
#define SPIN_HI 99
static i32 sweep(const xyd_input *in, u32 k, i32 lo, i32 hi) {
    return xyd_clamp(((lo * 1024 + (hi - lo) * xyd_amount(in->parameters[k])) * 10592) >> 20, 0, 1024);
}

typedef struct {
    sc_life life;
    i32 spin;         // Q10 cubes: how far the light has travelled along the cubes
    i32 rush;         // Q10 cubes a second: orbit's extra speed while a note sounds, easing
    u32 turn;         // Q16 turns: how far the ring of cubes has turned (spin)
    i32 hop[N];       // Q10 s since each cube's bounce started, or -1
    i32 last;         // the cube the last note bounced, or -1
    u8 ready;
    u16 entrance;
} ether_state;

static void iso(float *o, float x, float y, float z) { o[0] = (x - y) * .866f; o[1] = (x + y) * .5f - z; }

static void cube_faces(xyd_art *a, u32 slot) {
    float p[8];
    // a cube's faces around its own origin (its back corner on the ground): left, right, top
    iso(p, 0, S, S); iso(p + 2, S, S, S); iso(p + 4, S, S, 0); iso(p + 6, 0, S, 0);
    art_path(a, (int)(FACES * slot), p, 4, G_32, G_K, .5f);
    iso(p, S, 0, S); iso(p + 2, S, S, S); iso(p + 4, S, S, 0); iso(p + 6, S, 0, 0);
    art_path(a, (int)(FACES * slot + 1), p, 4, G_19, G_K, .5f);
    iso(p, 0, 0, S); iso(p + 2, S, 0, S); iso(p + 4, S, S, S); iso(p + 6, 0, S, S);
    art_path(a, (int)(FACES * slot + 2), p, 4, G_32, G_K, .5f);
}


static void art(xyd_art *a) {
    art_begin(a, 0, 0, NODES, 10);   // greys 0..8 and white 9
    sc_panel(a, 0);                       // no header bar: the titles and values sit on black
    for (u32 k = 0; k < N / 2; k++) cube_faces(a, k);           // the far five
    {
        // the crystal: an octahedron, its middle corners left, front, right; four faces toward us
        const float w = 11, t = 24;
        float L[2], F[2], R[2], T[2], B[2];
        iso(L, -w, w, 0); iso(F, w, w, 0); iso(R, w, -w, 0); iso(T, 0, 0, t); iso(B, 0, 0, -t);
        const float *tris[4][3] = {{T, L, F}, {T, F, R}, {B, L, F}, {B, F, R}};
        for (u32 k = 0; k < 4; k++) {
            float q[6];
            for (u32 v = 0; v < 3; v++) { q[2 * v] = tris[k][v][0]; q[2 * v + 1] = tris[k][v][1]; }
            art_path(a, LIGHT0 + (int)k, q, 3, G_32, G_K, .5f);
        }
    }
    for (u32 k = N / 2; k < N; k++) cube_faces(a, k);           // the near five
    static const u32 ramp[9] = {G_K, G_19, G_32, G_4B, G_64, G_7D, G_96, G_AF, G_CD};
    for (u32 i = 0; i < 9; i++) art_palette(a, i, ramp[i], G_K, .5f);
    art_palette(a, WHITE, 0xFFFFFFu, G_K, .5f);
}
// how many greys a face gains (toward the line, up to 4) or loses (away, up to 2)
static i32 face_light(i32 light, i32 toward) {
    if (toward >= 0) return (((light * toward) >> 10) * 4 + 512) >> 10;
    return -((((light * -toward) >> 10) * 2 + 512) >> 10);
}
static void reset(void *s) { ether_state *e = (ether_state *)s; e->life.ready = 0; xyd_notes_reset(&e->life.notes); e->ready = 0; }

static void display(void *sv, const xyd_input *in, xyd_frame *f) {
    ether_state *s = (ether_state *)sv;
    const sc_note n = sc_life_update(&s->life, in, 30);
    static const char *const titles[4] = {"halo", "light", "orbit", "unison"};
    sc_own_header(f, in, titles);
    const i32 halo = xyd_amount(in->parameters[0]), bright = xyd_amount(in->parameters[1]), spin = sweep(in, 2, SPIN_LO, SPIN_HI);
    const i32 dt = xyd_clamp(in->elapsed, 0, 102), still = in->reduced_motion;
    // The ring opens out as the crystal rises. Keep the orbit and note hops independent.
    const i32 left = sc_entrance(&s->entrance, in, !s->ready, 640);
    const i32 opening = left ? (left * left + 200) / 400 : 0;   // 625 ms, squared remaining fraction
    const i32 radius = (RR << 10) - 10 * opening;
    if (!s->ready) {
        s->ready = 1; s->spin = 0; s->rush = 0; s->turn = 0; s->last = -1;
        for (u32 i = 0; i < N; i++) s->hop[i] = -1;
    }
    // unison, on the fourth knob: across its range, 0.1 .. 12 cubes a second (squared, so the lower half is
    // slow); a note adds a little more while it sounds, easing in and out
    const i32 uni = sweep(in, 3, UNI_LO, UNI_HI);
    const i32 u2 = (uni * uni) >> 10, u4 = (u2 * u2) >> 10;
    const i32 speed = uni > 20 ? 100 + ((u2 * 3996) >> 10) + ((u4 * 8192) >> 10) : 0;   // Q10 cubes/s: + u^4 opens up the top
    xyd_ease(&s->rush, n.held ? ORBIT * 3 : 0, in, 80);
    if (!still) {
        s->spin += ((speed + s->rush) * dt) >> 10;
        while (s->spin >= N << 10) s->spin -= N << 10;
        // spin: the ring itself turns, up to a third of a turn a second (squared, as unison)
        s->turn += (u32)(((((spin * spin) >> 10) * 21845) >> 10) * dt >> 10);
    }
    const u32 nearest = (u32)((s->spin + 512) >> 10);
    const u32 head = nearest == N ? 0 : nearest;
    // each note bounces the next cube along (the first note the lit one)
    if (n.fresh && !still) {
        s->last = s->last < 0 ? (i32)head : (s->last + 1) % N;
        s->hop[s->last] = 0;
    }
    for (u32 i = 0; i < N; i++)
        if (s->hop[i] >= 0) { s->hop[i] += dt; if (s->hop[i] > HOP + HOP / 3 || still) s->hop[i] = -1; }
    // the light: its glow alone (a note doesn't change the greys)
    static const u8 grey[9] = {0, 1, 2, 3, 4, 6, 7, 8, WHITE};        // K, 19, 32, 4B, 64, 96, AF, CD, white
    const i32 lv = 2 + (((bright * 6) + 512) >> 10);                  // 2..8: greys 32 .. white
    const i32 light = (SHINE * bright) >> 10;                        // how strongly it lights the cubes
    const i32 tail = 1 + ((halo * 6 + 512) >> 10);
    static const u8 ramp[8] = {8, 7, 6, 5, 4, 3, 2, 2};               // CD, AF, 96, 7D, 64, 4B, 32, 32
    // where each cube is on the ring, and which depth slot draws it (far first)
    i32 cx[N], cy[N], key[N], cs[N], sn_[N];
    u32 slot[N];
    for (u32 i = 0; i < N; i++) {
        // floor(i * 65536 / 10) for the ten cubes, in Q16 turns.
        static const u16 offset[N] = {0, 6553, 13107, 19660, 26214, 32768, 39321, 45875, 52428, 58982};
        const u32 t = offset[i] + s->turn;
        const i32 c = sc_cos_turns(t), sn = sc_sin_turns(t);
        const i32 x = ((radius * c) >> 10) - (i32)(S * 512);
        const i32 y = ((radius * sn) >> 10) - (i32)(S * 512);   // Q10 px on the ground
        cx[i] = (CX << 10) + (((x - y) * 887) >> 10);
        cy[i] = (CY << 10) + ((x + y) >> 1);
        key[i] = c + sn;                                              // larger is nearer
        cs[i] = c; sn_[i] = sn;
        u32 at = i;
        while (at && key[slot[at - 1]] > key[i]) { slot[at] = slot[at - 1]; at--; }
        slot[at] = i;
    }
    for (u32 k = 0; k < N; k++) {
        const u32 i = slot[k];
        const u32 dist = head >= i ? head - i : head + N - i;
        const i32 best = (i32)dist < tail ? (i32)dist : 99;
        const u32 top = best < 99 ? ramp[best > 7 ? 7 : best] : 2;
        i32 y = cy[i];
        if (s->hop[i] >= 0) {
            // a parabola 4a(1-a) over the main arc, then one a fifth as high
            const i32 h = s->hop[i] < HOP ? s->hop[i] : s->hop[i] - HOP, len = s->hop[i] < HOP ? HOP : HOP / 3;
            const i32 a = xyd_clamp(sc_udiv((u32)h << 10, (u32)len), 0, 1024);
            i32 up = (4 * ((a * (1024 - a)) >> 10) * ((LIFT * 28) >> 10));   // Q10 px, up to 28
            if (s->hop[i] >= HOP) up = (up * 205) >> 10;
            y -= up;
        }
        // shine: the left face looks along +y, the right along +x; toward the line is toward -(c, s)
        const i32 lf = face_light(light, -sn_[i]), rf = face_light(light, -cs[i]);
        xyd_place(f, FACES * k, cx[i], y, XYD_UNIT, (u32)xyd_clamp((i32)top + lf, 0, 8), XYD_FILL_AND_STROKE);
        xyd_place(f, FACES * k + 1, cx[i], y, XYD_UNIT, (u32)xyd_clamp((i32)top - 1 + rf, 0, 8), XYD_FILL_AND_STROKE);
        xyd_place(f, FACES * k + 2, cx[i], y, XYD_UNIT, top, XYD_FILL_AND_STROKE);
    }
    // the light: flat greys from glow (top brightest, sides a step and two down); a note swells it a little
    const i32 swell = XYD_UNIT + (s->life.level >> 3);
    // low in glow the faces turned from the light fall to the darkest grey (19), never to black
    static const i32 step[4] = {0, -1, -2, -3};                       // top left brightest .. bottom right
    for (u32 k = 0; k < LIGHTS; k++)
        xyd_place(f, LIGHT0 + k, CX << 10, (LIGHT_Y << 10) + 8 * opening, swell, grey[xyd_clamp(lv + step[k], 1, 8)], XYD_FILL_AND_STROKE);
}

typedef ether_state sc_state;   // the screen's state by one name, so a machine can check it fits its DisplayState
const xyd_screen screen_ether = {"ether", {"halo", "light", "orbit", "unison"}, sizeof(ether_state), art, reset, display};
