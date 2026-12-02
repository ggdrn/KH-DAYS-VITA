/* Presentation: the two finished 256x192 DS screens are uploaded as textures and drawn scaled on
 * the 960x544 display. How the DS image itself is produced (2D engines, 3D engine) lives in
 * platform/hw; this module only puts pixels on the screen. */
#ifndef KH_VIDEO_H
#define KH_VIDEO_H

#include <stdint.h>
#include "camp.h"
#include "title.h"

#define DS_SCREEN_W 256
#define DS_SCREEN_H 192

typedef enum {
    LAYOUT_TOP_MAIN = 0,  /* top screen over the whole display (16:9), touch screen small */
    LAYOUT_BOTTOM_MAIN,   /* touch screen large (4:3), top screen small */
    LAYOUT_SIDE_BY_SIDE,  /* both screens, 480x360 each */
    LAYOUT_LEFT_TOP,      /* top screen 4:3 on the left over the display's height, the touch
                           * screen small in the middle of the strip beside it */
    LAYOUT_LEFT_BOTTOM,   /* the same with the touch screen large */
    LAYOUT_COUNT
} ScreenLayout;

typedef struct {
    int x, y, w, h;
} ScreenRect;

void video_init(void);
void video_set_layout(ScreenLayout layout);
ScreenLayout video_layout(void);
/* Where the bottom (touch) screen currently is on the display. */
ScreenRect video_bottom_rect(void);
/* Whether display pixel (960x544) lies on the small screen (touching it swaps the screens). */
int video_on_inset(int px, int py);
/* Experimental single screen (config single_screen): on, the top screen alone over the display
 * and the config's panels (parts of the bottom screen) over it; game.c turns it on in missions. */
void video_set_single_screen(int on);
/* config single_screen before the game (the title's overlay): one screen at a time, the
 * title's menu on the left over the player's picture (ux0:data/khdays/menu_bg.png). */
void video_set_single_menus(int on);
void video_set_title(const KhTitleView *view, int screen, uint16_t brightness);
/* config single_screen out of the field's action: a scene whose bottom screen is black (a
 * dialogue) shown as the top screen alone over the display; the world / mission selection as
 * the top screen over the display and the bottom one (the list) beside it, on the right. */
void video_set_single_scene(int on);
void video_set_single_select(int on);
/* The shared camp view, using the game's interactive menu and status panel. */
void video_set_single_camp(const KhCampView *view, int engine_a_screen, uint16_t master_bright);
int video_camp_panels_active(void);
/* The bottom screen's picture is all black: as the small screen it is left out (a black box in
 * the corner during the field's conversations looked like a fault). */
void video_set_inset_blank(int blank);
/* An autohide panel's visibility, 0 hidden .. 1 shown: in between, it slides in from its edge. */
void video_set_panel_visibility(int i, float vis);
/* Single screen: the bottom screen holds a tutorial page, shown whole in the middle instead of
 * the panels. */
void video_set_tutorial(int on);
/* In the field: the top screen's HUD blocks drawn at config hud_size, each in its corner. */
void video_set_hud_shrink(int on);
/* the boxes (x0 y0 x1 y1, DS pixels) the HUD fills in its top-left, bottom-left and
 * bottom-right corners in the picture about to be shown (gpu2d kh_gpu2d_hud_box) */
void video_set_hud_boxes(const int boxes[3][4]);
/* the same corners' notices standing apart from the HUD (gpu2d kh_gpu2d_note_box), drawn at
 * their own size at the display's edge with config hud 2 */
void video_set_note_boxes(const int boxes[3][4]);

int video_single_screen(void);
int video_single_scene(void);
/* Single screen in the field: khdays-port's HUD pieces (hw/fieldhud.c) drawn over the top screen
 * and the panels, the first listed on top; the top screen's 2D left out in the holes (x0 y0 x1
 * y1, DS pixels) where they come from; with hearts_moved, the hearts' corner not drawn again
 * smaller (config hud_size); config panels with their bit in panels_off left out. count 0: none. */
#define VIDEO_PIECE_KEYS 4
#define VIDEO_PIECES 8
#define VIDEO_HOLES 4
typedef struct {
    int lower;          /* from the bottom screen, else the top screen's 2D */
    int mirror_y;       /* its source turned over top to bottom */
    float src[4];       /* x, y, w, h: DS pixels of its screen */
    float dst[4];       /* x0, y0, x1, y1: display pixels */
    float fade[4];      /* left, top, right, bottom: display pixels over which it fades out, 0 none */
    uint16_t keys[VIDEO_PIECE_KEYS]; /* BGR555 colours not drawn */
    int key_count;
    int see;            /* see_colour (BGR555) drawn at see_opacity over what is under it */
    uint16_t see_colour;
    float see_opacity;
} VideoPiece;
void video_set_field_hud(const VideoPiece *pieces, int count, const float holes[][4], int nholes,
                         int hearts_moved, unsigned panels_off);
ScreenRect video_screen_rect(int screen);
/* Config panel i drawn in r (display pixels) instead of its configured place, as the single
 * screen's field HUD lays it out (the target beside the map); NULL: its own place again. */
void video_set_panel_place(int i, const ScreenRect *r);
/* Display pixel (960x544) -> DS touch-screen pixel; 0 when it is not on the touch screen. */
int video_map_touch(int px, int py, int *x, int *y);
/* The width/height of the display rectangle a screen (0 top, 1 bottom) is drawn into. */
float video_screen_aspect(int screen);
/* The screen drawn small (0 top, 1 bottom), -1 when both are full size. */
int video_inset_screen(void);
/* Swap which screen is the large one (top-main <-> bottom-main). */
void video_swap_screens(void);
/* A 480x272 RGBA layer drawn over everything, scaled to the full display (NULL: none). */
#define VIDEO_OVERLAY_W 480
#define VIDEO_OVERLAY_H 272
void video_set_overlay(const uint32_t *pixels);
/* The overlay's pixels changed: upload them at the next present (a new pointer does it too). */
void video_overlay_changed(void);
/* The 2D's horizontal scale on the 3D screen: 1, or < 1 to keep it 4:3 in the middle of a
 * widescreen 3D (config hud). */
void video_set_hud_scale(float scale);
/* Extend mission/cutscene pause BG0 brightness decrease into widescreen side regions. */
void video_set_pause_dim(int paused, uint16_t bldcnt, uint16_t bldy);
/* config hud 2 with the 2D kept 4:3: the HUD's corners drawn at the display's edges. */
int video_hud_edges(void);
/* Lay the screens out again (after the port menu changed the aspect or the inset size). */
void video_relayout(void);

/* For the next video_present: screen (0 top, 1 bottom, -1 none) carries engine A's 3D layer
 * (alpha codes from hw/gpu2d.h) to lay in from the GL texture tex, then the engine's master
 * brightness (its 0x0400006c value) applied after. */
/* hofs: the 3D layer's horizontal scroll (BG0HOFS, G3X_SetHOffset), in DS pixels. */
/* bldalpha: engine A's BLDALPHA, backdrop: its BGR555 backdrop colour, for 2D layers
 * blended over the 3D one */
void video_set_3d(int screen, unsigned tex, uint16_t master_bright, int hofs, uint16_t bldalpha,
                  uint16_t backdrop);

/* The display capture, done on the GPU in the next video_present (platform/hw/capture.c):
 * gfx is engine A's graphics screen (256x192, alpha = gpu2d.h codes; NULL with src3d, the 3D
 * layer alone), tex3d the 3D layer, srcb source B (256x192 RGBA, bottom row first) or NULL
 * and srcb_bank the bank whose capture is source B (-1 none). The result, ka * source A + kb *
 * source B, is held for VRAM bank dest (0-3), or for VIDEO_SCREEN_MEMORY + screen. */
/* not a VRAM bank: the last picture engine A gave a screen (0 top, 1 bottom) */
#define VIDEO_SCREEN_MEMORY 4
void video_capture(const uint32_t *gfx, int src3d, unsigned tex3d, float ka, float kb,
                   const uint32_t *srcb, int srcb_bank, int dest);
/* For the next video_present: screen (0 top, 1 bottom) shows the capture held for VRAM bank
 * bank (0-3, VIDEO_SCREEN_MEMORY + 0/1; -1 none), with its engine's master brightness (its 0x0400006c value). */
void video_show_capture(int screen, int bank, uint16_t master_bright);
/* The last video_present's time in its texture uploads and in the buffer swap (us). */
/* video_present's wall time by step since the last call: the capture, the clear (the first
 * draw into the display's buffer), the screens, the overlay (and the GPU probe), the swap */
#define VIDEO_SEGMENTS 5
void video_take_segments(uint64_t out[VIDEO_SEGMENTS]);
/* the display thread's CPU time inside vglSwapBuffers, the wall time there, and the time in
 * the screens' uploads, since the last call */
void video_take_swap_cpu(uint64_t *cpu_us, uint64_t *wall_us, uint64_t *upload_us);
void video_present_times(uint32_t *upload_us, uint32_t *swap_us);
/* With the detailed log: at the start of a display frame, drains the GPU once a second and
 * returns 1 for that frame, whose GPU time video_present then measures; the time the GPU still
 * worked once the frame was sent, average and worst since the last call (us). */
int video_gpu_probe_begin(void);
void video_take_gpu_probe(uint32_t *avg_us, uint32_t *max_us);
/* The screen memories (VIDEO_SCREEN_MEMORY) dropped, at the start of a dual-3D scene: they
 * held the last one's pictures (0.0.96 showed one for a frame); whether a screen has one. */
void video_forget_screen_memory(void);
/* A dual-3D scene runs (1) or not: the screen copies are made smaller in one (video.c). */
void video_set_capture_dual(int dual);
/* The dual-3D cutscenes: each screen drawn from what it keeps (video.c), no copy made. On or
 * off drops what the screens keep. */
void video_set_dual_keep(int on);
/* The log's 10 s line: vitaGL's free video memory and RAM (textures past the video memory go
 * to the slower RAM). */
void video_log_memory(void);
/* config single_screen, a scene (video_set_single_scene): the bottom screen shows something,
 * drawn in the middle over the top one, half see-through (1), or not (0). */
void video_set_scene_bottom(int on);
/* Engine A's screen this toggle: its 3D (0 for none), master brightness, BG0HOFS, BLDALPHA
 * and backdrop colour kept with the 2D just uploaded for it. */
void video_keep_screen(int screen, unsigned tex3d, uint16_t master_bright, int hofs,
                       uint16_t bldalpha, uint16_t backdrop);
void video_keep_drop(int screen);
/* the screen draws from what it keeps */
int video_kept(int screen);
int video_screen_memory_valid(int screen);
/* the master brightness a screen memory is shown with (VIDEO_SCREEN_MEMORY) */
void video_screen_memory_bright(int screen, uint16_t master_bright);
/* the bank a screen shows the capture of, -1 none (diagnosis) */
int video_shown_bank(int screen);

/* A CG shader program with attribs[i] at location i; 0 (logged) on failure. */
unsigned video_build_program(const char *vs, const char *fs, const char *const *attribs,
                             int nattribs);

/* top/bottom: 256x192 RGBA8888 pixels. */
/* each swap shown for this many VBlanks: 1 (60 fps), 2 (the screen at 30 fps) */
void video_set_swap_interval(int vblanks);
void video_present(const uint32_t *top, const uint32_t *bottom);
/* The frame's screens uploaded and its pending capture done, without drawing or swapping (the
 * dual-3D fights: the bottom screen's frame only feeds its screen memory, game.c) */
void video_run_capture(const uint32_t *top, const uint32_t *bottom);

/* config debug = 3 (game.c): 1 the 2D drawn without smoothing, 2 the screens as plain quads */
extern volatile int video_gpu_test;

/* A Vita touch (display pixels) on the top screen's picture, in DS pixels of its 2D (config
 * hud's 4:3 middle taken into account); 0 when it is not on the top screen. */
int video_map_top(int px, int py, int *x, int *y);

#endif
