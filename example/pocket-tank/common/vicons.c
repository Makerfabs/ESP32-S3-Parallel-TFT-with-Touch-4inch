/* vicons.c - the fish card's icons drawn in code (vicons.h; 0.4.4 item 8, approved by Strato 11-27). Every board's
 * fish card draws these; render.c makes each icon's bitmap once per scale (vicon_icon) and blits it.
 *
 * THE FORMAT. An icon is bytes, quarter-pixel coordinates on its design grid (0..size):
 *   header: outline r g b, ring width, ring alpha, halo width, halo alpha        (widths in quarter pixels)
 *   shapes, in painting order, until a 0:
 *     op = kind (VI_POLY / VI_ELL / VI_LINE) | shading (VI_V / VI_D / VI_H) | VI_SIL / VI_SEP | VI_A
 *     VI_POLY: n, then n x,y pairs (any simple polygon, even-odd)     VI_ELL: cx cy rx ry     VI_LINE: x0 y0 x1 y1 width
 *     VI_R (an ellipse): a turn follows its four numbers, in degrees, signed (clockwise on the screen)
 *     colour r g b; with shading a second colour r g b and the number of bands; with VI_A an alpha
 *   VI_SIL: the shape belongs to the icon's silhouette - the outline ring and the halo go round it, under everything
 *   VI_SEP: the shape's own ring is painted just before it, over what is already there (a line between two parts)
 * THE LOOK. Each output pixel is sampled at its centre, so edges are hard at every scale and at 1x land on the same
 * pixels as the old art's grid. Shading follows the shape's own outline (11-27, Strato: a straight band edge across a
 * round body "looks wrong"): a pixel's band is how many copies of the outline, nudged a step toward the light (the
 * top left) or away from it, still hold it - so the lit rim runs along the upper-left edge and the dark rim along the
 * lower-right edge, every band boundary a curve parallel to the edge, never a straight cut. The bands byte: the
 * count in its low four bits (the middle band is the body), the step in quarter pixels in its high four (0 = 1 px).
 * VI_V / VI_H / VI_D pick the light's direction: from above, from the left, from the top left. The ring and the halo
 * scale with the icon. */
#include "vicons.h"
#include <math.h>
#include <stdlib.h>

enum { VI_POLY = 1, VI_ELL = 2, VI_LINE = 3, VI_V = 1 << 2, VI_D = 2 << 2, VI_H = 3 << 2, VI_SIL = 1 << 4, VI_SEP = 1 << 5, VI_A = 1 << 6, VI_R = 1 << 7 };

typedef struct {
    int kind, shade, flags, n;
    float *x, *y;                       /* poly points (n); ell: cx cy rx ry in x[0..1] y[0..1]; line: ends + width in x[2] */
    float *m;                           /* poly: each edge's dx/dy (0 for a flat edge), edge i runs from point i-1 to i */
    float *il;                          /* poly: each edge's 1 / length^2 (0 for a point) */
    float bx0, by0, bx1, by1;           /* bounding box (the shading's extent) */
    float ca, sa;                       /* an ellipse's turn (cos, sin) */
    float irx[3], iry[3];               /* an ellipse's 1 / (radius + g) for the three growths (0, the ring, ring + halo) */
    float il0;                          /* a line's 1 / length^2 */
    uint8_t c0[3], c1[3], bands, alpha;
} vshape_t;

/* cos for a turn of under a half circle, by its series: the same bits on every host and board (libm's may differ in the
   last place, which could move a pixel the pinned hashes would see; --selftest-vicons). The build turns off fused
   multiply-adds for this file (sim/Makefile, firmware CMakeLists) for the same reason. */
static float vi_cos(float x) {
    float x2 = x * x, term = 1, sum = 1;
    for (int k = 1; k <= 9; k++) { term = -term * x2 / (float)((2 * k - 1) * (2 * k)); sum += term; }
    return sum;
}
/* THE SCRATCH (the review, 11-27): an icon is parsed ONCE into shapes and their points, with every division the inside
   test needs done here (the S3 has no float divide in hardware) - not re-read for every pixel. Its room comes from the
   allocator render.c sets (PSRAM on the boards: never internal RAM); unset, the heap. */
static void *(*vi_alloc_fn)(size_t); static void (*vi_free_fn)(void *);
void vicon_set_alloc(void *(*alloc)(size_t), void (*release)(void *)) { vi_alloc_fn = alloc; vi_free_fn = release; }
static int vi_count(const uint8_t *p, int *pts) {          /* how many shapes and points an icon has */
    int n = 0; *pts = 0;
    for (int op; (op = *p++); n++) {
        const int kind = op & 3;
        if (kind == VI_POLY) { const int k = *p++; *pts += k; p += 2 * k; }
        else if (kind == VI_ELL) { p += 4; if (op & VI_R) p++; }
        else p += 5;
        p += 3; if ((op >> 2) & 3) p += 4; if (op & VI_A) p++;
    }
    return n;
}
/* read one shape at p into s, its points from *pool; returns the next op's position, or 0 at the end */
static const uint8_t *vi_read(const uint8_t *p, vshape_t *s, float **pool, const float g[3]) {
    int op = *p++;
    if (!op) return 0;
    s->kind = op & 3; s->shade = (op >> 2) & 3; s->flags = op;
    if (s->kind == VI_POLY) {
        s->n = *p++;
        s->x = *pool; s->y = s->x + s->n; s->m = s->y + s->n; s->il = s->m + s->n; *pool += 4 * s->n;
        s->bx0 = s->by0 = 1e9f; s->bx1 = s->by1 = -1e9f;
        for (int i = 0; i < s->n; i++) {
            s->x[i] = *p++ * 0.25f; s->y[i] = *p++ * 0.25f;
            if (s->x[i] < s->bx0) s->bx0 = s->x[i];
            if (s->x[i] > s->bx1) s->bx1 = s->x[i];
            if (s->y[i] < s->by0) s->by0 = s->y[i];
            if (s->y[i] > s->by1) s->by1 = s->y[i];
        }
        for (int i = 0, j = s->n - 1; i < s->n; j = i++) {
            const float dx = s->x[i] - s->x[j], dy = s->y[i] - s->y[j], l = dx * dx + dy * dy;
            s->m[i] = dy != 0 ? dx / dy : 0; s->il[i] = l > 0 ? 1.0f / l : 0;
        }
    } else if (s->kind == VI_ELL) {
        s->x = *pool; s->y = s->x + 3; *pool += 6;
        s->x[0] = p[0] * 0.25f; s->y[0] = p[1] * 0.25f; s->x[1] = p[2] * 0.25f; s->y[1] = p[3] * 0.25f; p += 4;
        s->ca = 1; s->sa = 0;
        float ex = s->x[1], ey = s->y[1];
        if (op & VI_R) {
            float t = (int8_t)*p++ * 0.0174533f; s->ca = vi_cos(t); s->sa = vi_cos(t - 1.5707964f);
            float hx = sqrtf(ex * ex * s->ca * s->ca + ey * ey * s->sa * s->sa), hy = sqrtf(ex * ex * s->sa * s->sa + ey * ey * s->ca * s->ca);
            ex = hx; ey = hy;
        }
        for (int k = 0; k < 3; k++) { s->irx[k] = 1.0f / (s->x[1] + g[k]); s->iry[k] = 1.0f / (s->y[1] + g[k]); }
        s->bx0 = s->x[0] - ex; s->bx1 = s->x[0] + ex; s->by0 = s->y[0] - ey; s->by1 = s->y[0] + ey;
    } else {
        s->x = *pool; s->y = s->x + 3; *pool += 6;
        s->x[0] = p[0] * 0.25f; s->y[0] = p[1] * 0.25f; s->x[1] = p[2] * 0.25f; s->y[1] = p[3] * 0.25f; s->x[2] = p[4] * 0.25f; p += 5;
        float h = s->x[2] / 2, dx = s->x[1] - s->x[0], dy = s->y[1] - s->y[0], l = dx * dx + dy * dy;
        s->il0 = l > 0 ? 1.0f / l : 0;
        s->bx0 = fminf(s->x[0], s->x[1]) - h; s->bx1 = fmaxf(s->x[0], s->x[1]) + h;
        s->by0 = fminf(s->y[0], s->y[1]) - h; s->by1 = fmaxf(s->y[0], s->y[1]) + h;
    }
    for (int k = 0; k < 3; k++) s->c0[k] = *p++;
    if (s->shade) { for (int k = 0; k < 3; k++) s->c1[k] = *p++; s->bands = *p++; if ((s->bands & 15) < 2) s->bands = (uint8_t)((s->bands & 0xf0) | 2); }
    s->alpha = (op & VI_A) ? *p++ : 255;
    return p;
}

static float seg_d2(float px, float py, float ax, float ay, float bx, float by, float il) {
    float dx = bx - ax, dy = by - ay, t = ((px - ax) * dx + (py - ay) * dy) * il;
    if (t < 0) t = 0; else if (t > 1) t = 1;
    float ex = ax + dx * t - px, ey = ay + dy * t - py;
    return ex * ex + ey * ey;
}

/* is (px, py) inside the shape grown by g design pixels? gi: which of the three growths g is (0, the ring, ring + halo) */
static int vi_in(const vshape_t *s, float px, float py, float g, int gi) {
    if (px < s->bx0 - g || px > s->bx1 + g || py < s->by0 - g || py > s->by1 + g) return 0;
    if (s->kind == VI_ELL) {
        float ux = px - s->x[0], uy = py - s->y[0];
        float dx = (ux * s->ca + uy * s->sa) * s->irx[gi], dy = (uy * s->ca - ux * s->sa) * s->iry[gi];
        return dx * dx + dy * dy <= 1.0f;
    }
    if (s->kind == VI_LINE) {
        float h = s->x[2] / 2 + g;
        return seg_d2(px, py, s->x[0], s->y[0], s->x[1], s->y[1], s->il0) <= h * h;
    }
    int in = 0;
    for (int i = 0, j = s->n - 1; i < s->n; j = i++)
        if ((s->y[i] > py) != (s->y[j] > py) && px < s->x[j] + s->m[i] * (py - s->y[j])) in = !in;
    if (in || g <= 0) return in;
    for (int i = 0, j = s->n - 1; i < s->n; j = i++)
        if (seg_d2(px, py, s->x[j], s->y[j], s->x[i], s->y[i], s->il[i]) <= g * g) return 1;
    return 0;
}

static void vi_colour(const vshape_t *s, float px, float py, float out[3]) {
    if (!s->shade) { for (int k = 0; k < 3; k++) out[k] = s->c0[k]; return; }
    const int B = s->bands & 15, mid = (B - 1) / 2;
    const float step = (s->bands >> 4 ? (s->bands >> 4) : 4) * 0.25f;
    const float dx = s->shade == 1 ? 0 : s->shade == 3 ? 1 : 0.7071f, dy = s->shade == 3 ? 0 : s->shade == 1 ? 1 : 0.7071f;
    int b = mid;
    for (int j = 1; j <= mid; j++)                                  /* toward the light: the lit rim */
        if (!vi_in(s, px - dx * step * j, py - dy * step * j, 0, 0)) { b = j - 1; break; }   /* (the edge itself: the lightest) */
    if (b == mid)
        for (int j = 1; j <= B - 1 - mid; j++)                      /* away from it: the shaded rim */
            if (!vi_in(s, px + dx * step * j, py + dy * step * j, 0, 0)) { b = B - j; break; }   /* (the edge itself: the darkest) */
    const float f = (float)b / (B - 1);
    for (int k = 0; k < 3; k++) out[k] = s->c0[k] + (s->c1[k] - s->c0[k]) * f;
}

/* paint colour c at alpha a (0..1) over the pixel (premultiplied-free 'over') */
static void vi_over(float px[4], const float c[3], float a) {
    float na = a + px[3] * (1 - a);
    if (na <= 0) return;
    const float inv = 1.0f / na;                         /* (one divide, not three: the S3 has no float divide in hardware) */
    for (int k = 0; k < 3; k++) px[k] = (c[k] * a + px[k] * px[3] * (1 - a)) * inv;
    px[3] = na;
}

int vicon_side(const vicon_t *ic, float s) { int n = (int)(ic->size * s + 0.5f); return n < 1 ? 1 : n; }

int vicon_render(const vicon_t *ic, float s, uint16_t *rgb, uint8_t *a) {
    const int side = vicon_side(ic, s);
    const float k = (float)side / ic->size, ik = 1.0f / k;  /* the exact scale the whole pixels give */
    const uint8_t *h = ic->ops;
    const float oc[3] = { h[0], h[1], h[2] }, ring = h[3] * 0.25f, ra = h[4] / 255.0f, halo = h[5] * 0.25f, ha = h[6] / 255.0f;
    const float g[3] = { 0, ring, ring + halo };
    const uint8_t *body = h + 7;
    int pts, n = vi_count(body, &pts);
    const size_t bytes = sizeof(vshape_t) * n + sizeof(float) * (4 * pts + 6 * n);
    void *mem = vi_alloc_fn ? vi_alloc_fn(bytes) : malloc(bytes);
    if (!mem) return 0;
    vshape_t *sh = mem; float *pool = (float *)(sh + n);
    const uint8_t *p = body;
    for (int i = 0; i < n; i++) p = vi_read(p, &sh[i], &pool, g);
    for (int j = 0; j < side; j++)
        for (int i = 0; i < side; i++) {
            const float x = (i + 0.5f) * ik, y = (j + 0.5f) * ik;
            float px[4] = { 0, 0, 0, 0 }, c[3];
            int halo_in = 0, ring_in = 0;
            for (int q = 0; q < n; q++) {
                if (!(sh[q].flags & (VI_SIL | VI_SEP))) continue;
                if (!halo_in && halo > 0 && vi_in(&sh[q], x, y, g[2], 2)) halo_in = 1;
                if ((sh[q].flags & VI_SIL) && !ring_in && vi_in(&sh[q], x, y, g[1], 1)) ring_in = 1;
            }
            if (halo_in) vi_over(px, oc, ha);
            if (ring_in) vi_over(px, oc, ra);
            for (int q = 0; q < n; q++) {
                if ((sh[q].flags & VI_SEP) && vi_in(&sh[q], x, y, g[1], 1)) vi_over(px, oc, ra);
                if (vi_in(&sh[q], x, y, 0, 0)) { vi_colour(&sh[q], x, y, c); vi_over(px, c, sh[q].alpha / 255.0f); }
            }
            const int r = (int)(px[0] + 0.5f), gg = (int)(px[1] + 0.5f), b = (int)(px[2] + 0.5f);
            rgb[j * side + i] = (uint16_t)(((r >> 3) << 11) | ((gg >> 2) << 5) | (b >> 3));
            a[j * side + i] = (uint8_t)(px[3] * 255 + 0.5f);
        }
    if (vi_alloc_fn && vi_free_fn) vi_free_fn(mem); else free(mem);
    return 1;
}

/* ---- the icons ----
 * Q(v): a design-pixel coordinate in quarter pixels; C(0xrrggbb): a colour's three bytes. Traced over the old art on
 * its own grid; that art is kept in working-assets/icons-044/old-art (removed from assets/icons when these were wired). */
#define Q(v) ((uint8_t)((v) * 4 + 0.5))
#define C(c) (uint8_t)((c) >> 16 & 255), (uint8_t)((c) >> 8 & 255), (uint8_t)((c) & 255)
#define P(n) VI_POLY, n
#define HEAD(rgb, ring, ra, halo, ha) C(rgb), Q(ring), ra, Q(halo), ha

#include "vicons_art.inc"
