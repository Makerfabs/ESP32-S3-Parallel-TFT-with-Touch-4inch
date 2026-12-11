/* vicons.h - THE FISH CARD'S ICONS DRAWN IN CODE (0.4.4 item 8; the look approved by Strato 11-27, wired on every board).
 *
 * Each icon is a short list of shapes (filled polygons, ellipses, thick lines) on its old pixel grid (16 or 24
 * design pixels), coordinates in quarter pixels. vicon_render() rasterizes it at any scale - 1, 1.5, 2, 3 ... -
 * sampling each output pixel at its centre: hard edges, no blur, and at 1x the same grid the pixel art used.
 * The pixel-art look comes from the shapes' own dark outline ring (and a faint halo outside it, as the old art
 * had), shading in a few flat bands, and small highlight shapes. The result is an RGB565 + alpha bitmap the size
 * of the icon at that scale, made once per scale and blitted like the old icon_t (cached by the caller). */
#ifndef POCKET_TANK_VICONS_H
#define POCKET_TANK_VICONS_H
#include <stddef.h>
#include <stdint.h>

typedef struct { uint8_t size; const uint8_t *ops; } vicon_t;

/* the output's side in pixels at scale s (s > 0) */
int  vicon_side(const vicon_t *ic, float s);
/* rasterize at scale s into rgb[side*side] (RGB565) and a[side*side] (0 = clear); 0 = no room for its scratch (a few KB,
   from the allocator below), nothing written */
int  vicon_render(const vicon_t *ic, float s, uint16_t *rgb, uint8_t *a);
/* where the scratch comes from (render.c: PSRAM only on the boards); unset, the heap */
void vicon_set_alloc(void *(*alloc)(size_t), void (*release)(void *));

extern const vicon_t vicon_hunger, vicon_energy, vicon_stress, vicon_trust;          /* 24: the needs */
extern const vicon_t vicon_shy, vicon_bold, vicon_solo, vicon_social,                 /* 16: the traits' poles */
                     vicon_cautious, vicon_curious, vicon_unknown;                     /* 16: an unrevealed trait */
#endif
