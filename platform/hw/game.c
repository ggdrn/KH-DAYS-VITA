/* Runs the game: the DS side is prepared, NitroMain (the decomp's `main`, renamed by
 * -Dmain=NitroMain) starts on its own thread, and the Vita's main thread becomes the display:
 * every Vita VBlank it samples the controls into the DS registers, raises the DS VBlank
 * interrupt and presents the two screens.
 *
 * What the boot ROM and the ARM7 leave in memory before the ARM9 starts is set up here: the
 * cartridge header in the shared area and the ARM7's PXI handlers. */
#include "audio/audio_out.h"
#include "audio/snd7.h"
#include "hw/gpu2d.h"
#include "hw/gpu3d.h"
#include "hw/gx3d.h"
#include "hw/capture.h"
#include "hw/textures.h"
#include "hw/vram.h"
#include "hw/io.h"
#include "hw/fieldhud.h"
#include "hw/memmap.h"
#include "hw/overlays.h"
#include "hw/shared_area.h"
#include "config.h"
#include "camp.h"
#include "console.h"
#include "portmenu.h"
#include "workers.h"
#include "fault.h"
#include "input.h"
#include "log.h"
#include "nitro/arm7.h"
#include "nitro/backup.h"
#include "nitro/button_glyphs.h"
#include "nitro/card.h"
#include "nitro/cpu.h"
#include "nitro/overlay.h"
#include "nitro/romfs.h"
#include "rom.h"
#include "video.h"
#include "hd_movie.h"
#include "threadstat.h"

#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/threadmgr.h>
#include <psp2/power.h>
#include <psp2/io/stat.h>
#include <stdio.h>
#include <string.h>
#include <psp2/kernel/cpu.h>

extern uint32_t kh_reset_parameter(void); /* nitro/asm_replacements.c */
#include <psp2/display.h>

static int s_gpu3d;          /* the GPU 3D renderer is up */
static uint64_t s_render_total, s_window_start; /* 2D time and wall clock since the last report */
static uint32_t s_render_max;

extern void NitroMain(void);

#define GAME_STACK_SIZE (1024 * 1024)

#define HW_ROM_HEADER_BUF 0x027ffe00u
#define HW_CARD_ROM_HEADER 0x027ffa80u
#define HW_ROM_HEADER_SIZE 0x160u
#define HW_BUTTON_XY_BUF 0x027fffa8u
#define HW_VBLANK_COUNT_BUF 0x027ffc3cu

/* The firmware's touch calibration (NVRAMConfig.ncd.tp, user settings + 0x58): two screen
 * points and the raw ADC values they read. The port reports touches as raw = pixel * these
 * factors, and the SDK's TP_GetUserInfo turns them back into pixels. */
#define HW_TP_CALIBRATION 0x027ffcd8u
#define TP_RAW_PER_X 16
#define TP_RAW_PER_Y 21

static uint32_t s_top[256 * 192], s_bottom[256 * 192];
static int s_console; /* the on-screen log: off at start, L+R+Start toggles it */

static int game_thread(SceSize args, void *argp)
{
    (void)args;
    (void)argp;
    kh_cpu_set_owner();
    LOG("game: NitroMain");
    log_flush();
    NitroMain();
    LOG("game: NitroMain returned");
    return 0;
}

static void boot_state(void)
{
    kh_romfs_init();
    kh_button_glyphs_init();
    kh_gx3d_init();
    audio_out_init();
    s_gpu3d = kh_gpu3d_init(kh_config.render_scale);
    kh_gpu2d_init();
    kh_gpu2d_profiling = kh_log_verbose; /* where the 2D time goes, in the statistics */
    workers_init();
    kh_hw_reset();
    memcpy(KH_SHARED(HW_ROM_HEADER_BUF), rom_header(), HW_ROM_HEADER_SIZE);
    memcpy(KH_SHARED(HW_CARD_ROM_HEADER), rom_header(), HW_ROM_HEADER_SIZE);
    *(volatile uint16_t *)KH_SHARED(HW_BUTTON_XY_BUF) = 0x2c00; /* nothing held, lid open */
    {
        volatile uint8_t *tp = KH_SHARED(HW_TP_CALIBRATION);
        const uint16_t x1 = 16, y1 = 16, x2 = 240, y2 = 176;
        *(volatile uint16_t *)(tp + 0) = x1 * TP_RAW_PER_X;
        *(volatile uint16_t *)(tp + 2) = y1 * TP_RAW_PER_Y;
        tp[4] = (uint8_t)x1, tp[5] = (uint8_t)y1;
        *(volatile uint16_t *)(tp + 6) = x2 * TP_RAW_PER_X;
        *(volatile uint16_t *)(tp + 8) = y2 * TP_RAW_PER_Y;
        tp[10] = (uint8_t)x2, tp[11] = (uint8_t)y2;
    }
    /* the card ID the boot read, where CARDi_CheckPulledOutCore compares it */
    *(volatile uint32_t *)KH_SHARED(0x027ff800) = KH_CARD_ID;
    *(volatile uint32_t *)KH_SHARED(0x027ffc00) = KH_CARD_ID;
    /* the firmware's user settings: the language (bits 0-2 at +0x64), which the game reads at
     * boot (Game_ReadLocalProfile) to pick its text, screens and fonts: 1 English, 2 French,
     * 3 German, 4 Italian, 5 Spanish (config language). Left at 0, the game took English. */
    *(volatile uint16_t *)KH_SHARED(0x027ffc80 + 0x64) = (uint16_t)(kh_config.language & 7);
    /* OS_ResetSystem's parameter survives the reset (asm_replacements.c): Boot_InitScene picks
     * the first scene from it */
    *(volatile uint32_t *)KH_SHARED(0x027ffc20) = kh_reset_parameter();
    kh_cpu_init();
    kh_arm7_init();
    kh_overlays_snapshot();
}

static uint32_t s_render_us; /* the last frame's 2D rendering time, both engines */
static volatile uint32_t s_vblanks; /* VBlanks raised so far (vblank_thread) */
/* 30 fps pacing (the log, every 600 display frames): game frames new in each swap shown (0: the
 * same picture twice, a hitch; 2 or more: one never shown), VBlanks between swaps, and VBlanks
 * between the game's own frames (its SWAP_BUFFERS published) */
static uint32_t s_pace_new[4], s_pace_gap[4], s_game_gap[4], s_pace_runs;
static uint32_t s_shown_serial;              /* the game frame the last swap showed */
static volatile uint32_t s_game_frame_vb;    /* the VBlank of the game's last frame */
static uint32_t s_pace_waits, s_pace_wait_us, s_pace_wait_miss;
static uint32_t s_2d_skipped;      /* displayed frames that reused the last 2D image */
static volatile uint32_t s_debug_shown = 0x80000000u; /* VBlank of the last debug mode change */

/* Where the display loop is, for the stall monitor: it runs on its own, so a display loop
 * stuck in a call (GPU, worker, a lock) still gets reported. */
static volatile const char *s_stage = "start";
static volatile uint32_t s_beats;

static int stall_monitor(SceSize args, void *argp)
{
    uint32_t last = 0, still = 0;
    (void)args;
    (void)argp;
    for (;;) {
        sceKernelDelayThread(1000000);
        if (s_beats != last) {
            last = s_beats;
            still = 0;
        } else if (++still == 3) {
            LOG("monitor: the display loop has been in '%s' for 3 s", (const char *)s_stage);
            log_flush();
        }
    }
    return 0;
}

/* The Vita going to sleep (power button, low battery): the save and the log are written out
 * first, so nothing waits on the second the save flush normally lets pass, in case the system
 * then closes the app. Callbacks run on the thread that sleeps in a ...CB call. */
static int power_callback(int notify_id, int count, int arg, void *common)
{
    (void)notify_id;
    (void)count;
    (void)common;
    if (arg & (SCE_POWER_CB_SYSTEM_SUSPEND | SCE_POWER_CB_APP_SUSPEND |
               SCE_POWER_CB_LOW_BATTERY_SUSPEND | SCE_POWER_CB_THERMAL_SUSPEND)) {
        kh_backup_flush();
        LOG("power: suspending (%08x), save written", (unsigned)arg);
        log_flush();
    }
    return 0;
}

static int power_thread(SceSize args, void *argp)
{
    SceUID cb = sceKernelCreateCallback("kh_power_cb", 0, power_callback, NULL);
    (void)args;
    (void)argp;
    if (cb < 0 || scePowerRegisterCallback(cb) < 0)
        LOG("power: no suspend callback (%08x)", (unsigned)cb);
    for (;;)
        sceKernelDelayThreadCB(1000000);
    return 0;
}

/* The 2D frame as chunks of lines, both engines, shared by the display thread and the
 * helper core (platform/core/workers.c). */
#define BANDS 8
#define BAND_LINES (192 / BANDS)

/* the third "engine" of a frame's 2D: engine A's graphics for a display capture (capture.c),
 * drawn in bands with the rest */
#define ENG_CAPTURE 2

typedef struct {
    uint32_t *fb[3]; /* engine A's screen, engine B's, the capture's source A */
    int a3d[BANDS];
    int eng[3], neng; /* the engines drawn this frame */
} Frame2d;

/* engine A was among the engines drawn: only then do the bands say where its 3D pixels are */
static int drew_a(const Frame2d *f)
{
    int i;
    for (i = 0; i < f->neng; i++)
        if (f->eng[i] == KH_ENGINE_A)
            return 1;
    return 0;
}

/* which screens' pictures a finished 2D drawing renewed (bit 0 top, bit 1 bottom): only those
 * are uploaded (each upload is about a millisecond of the display thread) */
static int drawn_screens(const Frame2d *f, int a_on_top)
{
    int i, m = 0;
    for (i = 0; i < f->neng; i++)
        if (f->eng[i] != ENG_CAPTURE)
            m |= (f->eng[i] == KH_ENGINE_A) == a_on_top ? 1 : 2;
    return m;
}

/* per-stage display times since the last report, for the 10 s line */
static uint64_t s_t3d_total, s_join_total, s_present_total;
static uint64_t s_present_cpu, s_help_cpu, s_loop_cpu; /* the display thread's CPU time */
static uint32_t s_2d_async; /* 2D pictures drawn over two Vita frames (60 fps mode) */
static uint32_t s_dual_drawn, s_dual_skipped; /* dual-3D toggles drawn, and passed over */
static uint32_t s_dual_gap[4];
static uint32_t s_dual_misbuilt; /* dual-3D frames built while A was on the screen they show on */ /* VBlanks between a dual-3D fight's top-screen swaps */
static uint32_t s_locked;
/* 60 fps: display frames swapped, those swapped a VBlank late or more, and of these the ones
 * with over 14 ms of the display thread's own work (the rest: the GPU, or the thread waiting) */
static uint32_t s_swaps60, s_late60, s_late60_cpu;
static uint32_t s_help_wall;
static volatile uint32_t s_portmenu_vblanks; /* VBlanks held back while the port menu was open */
static uint32_t s_test_swaps, s_test_late; /* config debug = 3: the GPU test's current mode */ /* the last display frame's 2D help after its swap (wall time) */   /* display frames swapped two VBlanks apart (the screen at 30 fps) */
static uint32_t s_t3d_max, s_join_max, s_present_max, s_prep_max; /* the worst frame's */

static inline void stage_max(uint32_t *max, uint64_t us)
{
    if (us > *max)
        *max = (uint32_t)us;
}

/* this display frame's stages, for the slow-frame lines of the detailed log */
static struct {
    uint32_t prep, t3d, join, present, capture;
} s_cur;

/* the 2D's CPU time per engine (both cores together), for the statistics */
static volatile uint32_t s_2d_engine_us[3];
/* the frames each engine's 2D was drawn in, for those times per drawn frame: in dual 3D only
 * one display loop in five draws (the others wait for a toggle), and the times divided by the
 * 600 loops read a fifth of what a frame takes (0.8.4's log) */
static uint32_t s_2d_engine_n[3];

static void render_chunk(int chunk, void *arg)
{
    Frame2d *f = arg;
    const int engine = f->eng[chunk % f->neng], band = chunk / f->neng;
    const uint64_t t = sceKernelGetProcessTimeWide();
    int r = engine == ENG_CAPTURE
                ? kh_gpu2d_render_graphics_lines(KH_ENGINE_A, f->fb[engine], band * BAND_LINES,
                                                 (band + 1) * BAND_LINES)
                : kh_gpu2d_render_lines(engine, f->fb[engine], band * BAND_LINES,
                                        (band + 1) * BAND_LINES);
    if (engine == KH_ENGINE_A)
        f->a3d[band] = r;
    __atomic_add_fetch(&s_2d_engine_us[engine], (uint32_t)(sceKernelGetProcessTimeWide() - t),
                       __ATOMIC_RELAXED);
}

/* Engine B showing nothing but a bitmap BG3 from bank C or bitmap sprites from bank D, sub
 * BG / sub OBJ: the bank a capture went to (the dual-3D scenes), -1 otherwise. */
static int engine_b_bank(uint32_t db, uint8_t cnt_c, uint8_t cnt_d)
{
    if (((db >> 16) & 1) && ((db >> 8) & 0x1f) == 0x08 && (cnt_c & 0x87) == 0x84)
        return 2;
    if (((db >> 16) & 1) && ((db >> 8) & 0x1f) == 0x10 && (cnt_d & 0x87) == 0x84)
        return 3;
    return -1;
}

static volatile int s_dump_2d; /* L+R+Triangle: the 2D side of the frame too */
static volatile int s_fast_forward; /* L+R+Square */
static void dump_2d(int a_on_top);
static void dynamic_resolution(int late);
static void dual_resolution(void);

/* the last screen toggle of a dual-3D scene (kh_dual3d_toggled), with the display registers
 * as the game set them for that frame: read later, they were sometimes the next frame's */
static volatile uint32_t s_toggle_seq, s_toggle_vb = 0x80000000u, s_toggle_serial;
/* the last toggle the display finished showing, and the last whose 2D it has drawn */
static volatile uint32_t s_toggle_done, s_toggle_drawn;
static volatile int s_toggle_top;
typedef struct {
    uint32_t dispcnt_a, dispcnt_b, vramcnt, dispcapcnt;
    uint16_t bright_a, bright_b;
} ToggleRegs;
static ToggleRegs s_toggle_regs;
/* the toggle's 3D frame (kh_gx3d_pin's copy): taken with the toggle, not when the display
 * gets to the 3D; a toggle the game made meanwhile (its wait run out) had put the other
 * screen's view on this one (0.5.2: the 3D jumped between the screens) */
static const KhGxFrame *volatile s_toggle_frame;

void kh_dual3d_toggled(void)
{
    /* The game toggles every VBlank; the display, drawing both screens' 2D, the 3D and the
     * screen copy, is slower than that, and showed every second toggle or so: the same screen
     * for several frames, then the other (0.0.89). While the scene runs the game waits for the
     * display to finish the last toggle (33 ms at most), so that each one is shown. */
    if (s_vblanks - s_toggle_vb < 8) {
        /* for the frame's 2D, 3D and capture only, not its swap: in the field's fights (ov022)
         * waiting for the swap too held the game back to some 25 top-screen frames a second
         * (0.5.1), and in the cutscenes it put the swap (5 ms) between every two game frames
         * (0.8.4's log: a scene on both screens at 18 fps) */
        const uint64_t until = sceKernelGetProcessTimeWide() + 33000;
        while (s_toggle_drawn != s_toggle_seq && sceKernelGetProcessTimeWide() < until)
            sceKernelDelayThread(100);
    }
    s_toggle_top = (KH_IO16(0x04000304) >> 15) & 1;
    s_toggle_serial = kh_gx3d_serial();
    s_toggle_regs.dispcnt_a = KH_IO32(0x04000000);
    s_toggle_regs.dispcnt_b = KH_IO32(0x04001000);
    s_toggle_regs.vramcnt = KH_IO32(0x04000240);
    s_toggle_regs.dispcapcnt = KH_IO32(0x04000064);
    s_toggle_regs.bright_a = KH_IO16(0x0400006c);
    s_toggle_regs.bright_b = KH_IO16(0x0400106c);
    /* the frame these screens are for, kept: the game may swap the next one before the
     * display gets to it (0.0.84 drew the next frame half the time) */
    kh_gx3d_pin();
    s_toggle_frame = kh_gx3d_pinned();
    s_toggle_vb = s_vblanks;
    __atomic_add_fetch(&s_toggle_seq, 1, __ATOMIC_RELEASE);
}

/* The single screen's autohide panels (config panel autohide: the INFORMATION bar, the mission
 * gauge): each one slides in for 7 s when what it shows changes to something new -- a picture
 * seen in the last few seconds (a marker blinking) does not count -- and stays while the game
 * is paused (its own pause state, however the pause menu was opened or closed) or the camera
 * is in its look view (Select's zoom on the player, from Ov002_Camera_UpdateFollow). */
#define PANEL_SHOW_US 7000000u
#define PANEL_SLIDE_US 300000.0f
#define PANEL_RECENT 8

static struct {
    float vis;
    uint64_t until;
    uint32_t seen[PANEL_RECENT];
    uint64_t seen_at[PANEL_RECENT];
} s_panels[KH_PANELS];
volatile int kh_camera_look;
volatile unsigned int kh_camera_look_seq;

/* the look view, while the field camera is still being updated (the flag is left as it was
 * when the field stops: a menu, a cutscene) */
static int camera_look(uint64_t now)
{
    static unsigned int seq;
    static uint64_t seq_at;
    if (kh_camera_look_seq != seq) {
        seq = kh_camera_look_seq;
        seq_at = now;
    }
    return kh_camera_look && now - seq_at < 200000u;
}
/* HUD size: a dialogue box on the top screen (seen in the layer map) */
static int s_dialog_open;
/* config single_screen: the bottom screen's pictures black in a row (video_set_single_scene) */
static int s_bottom_dark;
static uint32_t s_bottom_lit_since; /* the VBlank the bottom screen's last lit run began */
/* the same for the bottom screen's 2D pixels only (code 2D, or 2D over the 3D): the colour a
 * 3D-coded pixel holds is the backdrop under the 3D, unfaded, and read as something there it
 * put the single screen's overlay up before a cutscene's Sora came (0.8.4's log) */
static int s_bottom_2d_dark;
/* config single_screen, a scene (present): the bottom screen over the top one while it plays
 * something of its own. Told by the game's own events, to the frame: a movie's frames shown by
 * the engine on the bottom screen (Ov024_MobiClip_PresentOnVBlank counts them), and in a
 * dual-3D cutscene the bottom screen's last toggle drawing polygons (Sora); the sampled
 * pixels (s_bottom_dark) only for anything else, and not after an event ended until the
 * bottom screen has been black once (its last picture would hold the overlay up). */
static int s_in_scene, s_sora_bottom, s_scene_event, s_sample_mute;
static int s_scene_top_only; /* the opening movie: the top screen alone (scene_bottom_decide) */

/* top_only: only the bottom screen's own events (a movie, Sora) bring it over the top one,
 * not what is sampled there (the opening movie keeps the top screen alone) */
static void scene_bottom_decide(int a_on_top, int top_only)
{
    extern volatile unsigned int kh_movie_presents[2];
    static unsigned int seen[2];
    static uint32_t movie_vb[2] = { 0x80000000u, 0x80000000u };
    int e, movie, event;
    for (e = 0; e < 2; e++)
        if (kh_movie_presents[e] != seen[e]) {
            seen[e] = kh_movie_presents[e];
            movie_vb[e] = s_vblanks;
        }
    /* the engine on the bottom screen: B with A on top; a movie shows a frame every 2 to 4
     * VBlanks, so 8 without one is its end */
    movie = s_vblanks - movie_vb[a_on_top ? 1 : 0] < 8;
    event = movie || s_sora_bottom;
    if (event != s_scene_event) {
        static int was_movie;
        if (event)
            was_movie = movie;
        LOG("display: single screen scene, %s on the bottom screen %s",
            (event ? movie : was_movie) ? "a movie" : "Sora", event ? "starts" : "ends");
        if (!event)
            s_sample_mute = 1;
        s_scene_event = event;
    }
    if (s_bottom_2d_dark > 0)
        s_sample_mute = 0;
    if (movie && kh_config.single_screen)
        s_in_scene = s_in_scene || !kh_overlay_loaded(22);
    video_set_scene_bottom(s_in_scene &&
                           (event || (!top_only && !s_sample_mute && s_bottom_2d_dark < 30)));
}
/* config single_screen: the camp menus' selection pages up, one bit each from its start-up to
 * its tear-down: 1 the mission list (Ov025/Ov008_MissionList*), 2 the mission's confirmation
 * (Ov025/Ov008_MissionMenu*: its challenges too), 4 the day list (Ov025_ScrollList_*:
 * Holo-Missions) */
volatile unsigned int kh_mission_select_pages;
extern int PauseMenu_GetMode(void); /* the game's pause state: 0 running */

/* MASTER_BRIGHT brightening or darkening by a non-zero factor */
static int fading(uint16_t mb)
{
    const int mode = (mb >> 14) & 3;
    return (mode == 1 || mode == 2) && (mb & 31);
}

/* whether the panel's top 8 rows hold a few red pixels: the TARGET tab's letters */
static int panel_has_red(const uint32_t *fb, const int *p)
{
    int x, y, n = 0;
    for (y = p[KH_PANEL_SY]; y < p[KH_PANEL_SY] + 8 && y < p[KH_PANEL_SY] + p[KH_PANEL_SH]; y++)
        for (x = p[KH_PANEL_SX]; x < p[KH_PANEL_SX] + p[KH_PANEL_SW]; x++) {
            const uint32_t c = fb[y * 256 + x];
            const int r = c & 0xff, g = (c >> 8) & 0xff, b = (c >> 16) & 0xff;
            n += r > 150 && g < 90 && b < 90;
        }
    return n >= 6;
}

static uint32_t panel_hash(const uint32_t *fb, const int *p)
{
    uint32_t h = 2166136261u;
    int x, y;
    for (y = p[KH_PANEL_SY]; y < p[KH_PANEL_SY] + p[KH_PANEL_SH]; y++)
        for (x = p[KH_PANEL_SX]; x < p[KH_PANEL_SX] + p[KH_PANEL_SW]; x++)
            h = (h ^ (fb[y * 256 + x] & 0xffffffu)) * 16777619u;
    return h;
}

static void update_panels(int single, int drawn, const uint32_t *bottom_fb)
{
    static int was_single;
    static uint64_t last;
    static int was_paused;
    static uint64_t quiet_until;
    const uint64_t now = sceKernelGetProcessTimeWide();
    const float step = last ? (float)(now - last) / PANEL_SLIDE_US : 0.0f;
    int i, k, paused, look;
    last = now;
    if (!single) {
        was_single = 0;
        return;
    }
    if (!was_single) {
        /* the field (re)loaded -- an area change reloads its overlays: what the panels show
         * then is not news (0.1.6 brought them out at every area change) */
        was_single = 1;
        quiet_until = now + 2000000u;
    }
    look = camera_look(now);
    paused = PauseMenu_GetMode() != 0;
    /* a screen fading (an area change, a cutscene): nothing it shows meanwhile counts */
    if (fading(KH_IO16(0x0400006c)) || fading(KH_IO16(0x0400106c)))
        quiet_until = now + 1500000u;
    if (was_paused && !paused) {
        /* the pause menu closed: the panels go at once, and the screen changing back does
         * not bring them out again */
        for (i = 0; i < KH_PANELS; i++)
            s_panels[i].until = 0;
        quiet_until = now + 1000000u;
    }
    was_paused = paused;
    for (i = 0; i < KH_PANELS; i++) {
        const int *p = kh_config.panel[i];
        float target;
        if (!p[KH_PANEL_AUTOHIDE] || !p[KH_PANEL_SW] || !p[KH_PANEL_SH]) {
            video_set_panel_visibility(i, 1.0f);
            continue;
        }
        if (p[KH_PANEL_AUTOHIDE] == KH_SHOW_ON_RED) {
            if (drawn)
                s_panels[i].until = panel_has_red(bottom_fb, p) ? ~0ull : 0;
            target = now < s_panels[i].until ? 1.0f : 0.0f;
            goto slide;
        }
        if (drawn && p[KH_PANEL_AUTOHIDE] == KH_SHOW_ON_CHANGE) {
            const uint32_t h = panel_hash(bottom_fb, p);
            int known = 0, oldest = 0;
            for (k = 0; k < PANEL_RECENT; k++) {
                if (s_panels[i].seen[k] == h && now - s_panels[i].seen_at[k] < 30000000u) {
                    known = 1;
                    s_panels[i].seen_at[k] = now;
                    break;
                }
                if (s_panels[i].seen_at[k] < s_panels[i].seen_at[oldest])
                    oldest = k;
            }
            if (!known) {
                s_panels[i].seen[oldest] = h;
                s_panels[i].seen_at[oldest] = now;
                if (now >= quiet_until)
                    s_panels[i].until = now + PANEL_SHOW_US;
            }
        }
        target = (paused || look || now < s_panels[i].until) ? 1.0f : 0.0f;
    slide:
        if (s_panels[i].vis < target)
            s_panels[i].vis = s_panels[i].vis + step > target ? target : s_panels[i].vis + step;
        else if (s_panels[i].vis > target)
            s_panels[i].vis = s_panels[i].vis - step < target ? target : s_panels[i].vis - step;
        video_set_panel_visibility(i, s_panels[i].vis);
    }
}

/* HUD size, after each 2D picture of engine A is finished: a dialogue box (BG3 as the HUD's
 * bars, but across the bottom middle where the HUD never is: gpu2d counted it) keeps the HUD
 * as it is in the next pictures */
static void hud_after_2d(void)
{
    int z, boxes[3][4];
    s_dialog_open = __atomic_exchange_n(&kh_gpu2d_center_bg3, 0, __ATOMIC_RELAXED) >= 200;
    kh_gpu2d_banner_last = __atomic_exchange_n(&kh_gpu2d_banner_now, 0, __ATOMIC_RELAXED);
    {
        /* each corner's HUD: the block of lines joined to the screen's edge, gaps of a few
         * lines allowed (between the deck's bars); anything further away is a notice */
        static const int zone_y[3][2] = { { 0, 60 }, { 60, 192 }, { 90, 192 } };
        int y, last, found;
        /* top-left: down from the top (the first lines may be empty) */
        last = -1, found = 0;
        for (y = zone_y[0][0]; y < zone_y[0][1]; y++)
            if (kh_gpu2d_zone_rows[0][y])
                last = y, found = 1;
            else if (found ? y - last > 6 : y > 16)
                break;
        kh_gpu2d_zone_lim[0][0] = 0, kh_gpu2d_zone_lim[0][1] = last + 1;
        /* bottom ones: up from the bottom */
        for (z = 1; z < 3; z++) {
            last = zone_y[z][1], found = 0;
            for (y = zone_y[z][1] - 1; y >= zone_y[z][0]; y--)
                if (kh_gpu2d_zone_rows[z][y])
                    last = y, found = 1;
                else if (found ? last - y > 8 : zone_y[z][1] - y > 24)
                    break;
            kh_gpu2d_zone_lim[z][0] = last, kh_gpu2d_zone_lim[z][1] = zone_y[z][1];
        }
        memset((void *)kh_gpu2d_zone_rows, 0, sizeof(kh_gpu2d_zone_rows));
    }
    /* the boxes the HUD filled in this picture: the corners drawn again cover only those */
    for (z = 0; z < 3; z++) {
        boxes[z][0] = __atomic_exchange_n(&kh_gpu2d_hud_box[z][0], 256, __ATOMIC_RELAXED);
        boxes[z][1] = __atomic_exchange_n(&kh_gpu2d_hud_box[z][1], 192, __ATOMIC_RELAXED);
        boxes[z][2] = __atomic_exchange_n(&kh_gpu2d_hud_box[z][2], 0, __ATOMIC_RELAXED);
        boxes[z][3] = __atomic_exchange_n(&kh_gpu2d_hud_box[z][3], 0, __ATOMIC_RELAXED);
    }
    video_set_hud_boxes(boxes);
    for (z = 0; z < 3; z++) {
        boxes[z][0] = __atomic_exchange_n(&kh_gpu2d_note_box[z][0], 256, __ATOMIC_RELAXED);
        boxes[z][1] = __atomic_exchange_n(&kh_gpu2d_note_box[z][1], 192, __ATOMIC_RELAXED);
        boxes[z][2] = __atomic_exchange_n(&kh_gpu2d_note_box[z][2], 0, __ATOMIC_RELAXED);
        boxes[z][3] = __atomic_exchange_n(&kh_gpu2d_note_box[z][3], 0, __ATOMIC_RELAXED);
    }
    video_set_note_boxes(boxes);
}

/* The trace after an enemy's defeat: some enemies (the Possessor) flash the screen white as
 * they go, which the DS does not. For DEFEAT_TRACE_VB VBlanks after each of the first
 * DEFEAT_TRACES defeats, every display frame whose 3D or effect registers differ from the
 * last one logged is logged (kh_gpu3d_describe, the blending, the brightness, the capture). */
#define DEFEAT_TRACES 16
#define DEFEAT_TRACE_VB 120
static volatile uint32_t s_defeat_vb;
static volatile int s_defeats;
/* For BURST_VB VBlanks after any defeat, a translucent polygon over the whole screen is left
 * out (gpu3d kh_gpu3d_drop_veil): the Possessor's dying veil, seen as a white flash (0.7.22's
 * trace: from 7 VBlanks after the defeat, for about 45); after a Possessor's, its burst too
 * (kh_gpu3d_burst_update) */
#define BURST_VB 180
static volatile uint32_t s_burst_vb, s_possessor_vb;
static volatile int s_burst_seen, s_possessor_seen;

void kh_vita_enemy_defeated(const void *enemy)
{
    s_burst_vb = s_vblanks;
    s_burst_seen = 1;
    /* a Possessor's (or a Massive Possessor's) overlay loaded: its burst is left out too */
    if (kh_overlay_loaded(117) || kh_overlay_loaded(118) || kh_overlay_loaded(185) ||
        kh_overlay_loaded(186) || kh_overlay_loaded(187)) {
        s_possessor_vb = s_vblanks;
        s_possessor_seen = 1;
    }
    if (s_defeats >= DEFEAT_TRACES)
        return;
    s_defeat_vb = s_vblanks;
    s_defeats++;
    LOG("trace: enemy defeated (kind %u, defeat %d)%s%s", (unsigned)(*(const uint16_t *)((const uint8_t *)enemy + 0x19c) & 0x1ff),
        s_defeats, kh_overlay_loaded(117) || kh_overlay_loaded(118) ? ", a Possessor's overlay loaded" : "",
        kh_overlay_loaded(185) || kh_overlay_loaded(186) || kh_overlay_loaded(187)
            ? ", a Massive Possessor's overlay loaded" : "");
}

static void defeat_trace(const KhGxFrame *f)
{
    static char last[1024];
    char line[1024];
    int k;
    const uint32_t since = s_vblanks - s_defeat_vb;
    if (!s_defeats || since > DEFEAT_TRACE_VB)
        return;
    k = snprintf(line, sizeof(line), "A bld %04x/%04x/%02x mb %04x, B bld %04x/%04x/%02x mb %04x, "
                 "cap %08x, dispcnt %08x; ", KH_IO16(0x04000050), KH_IO16(0x04000052),
                 KH_IO16(0x04000054) & 31, KH_IO16(0x0400006c), KH_IO16(0x04001050),
                 KH_IO16(0x04001052), KH_IO16(0x04001054) & 31, KH_IO16(0x0400106c),
                 (unsigned)KH_IO32(0x04000064), (unsigned)KH_IO32(0x04000000));
    if (k > 0 && k < (int)sizeof(line))
        kh_gpu3d_describe(f, line + k, (int)sizeof(line) - k);
    if (strcmp(line, last)) {
        memcpy(last, line, sizeof(last));
        LOG("trace: +%u vb: %s", (unsigned)since, line);
    }
}

static void present(void)
{
    /* POWCNT1 bit 15: engine A on the top screen */
    int a_on_top = (KH_IO16(0x04000304) >> 15) & 1;
    /* Dual 3D (3D on both screens, one frame each in turn): the game swaps the screens to
     * match each 3D frame a little after the VBlank that shows it (Gfx_ToggleCaptureMode,
     * which calls kh_dual3d_toggled). Read at the VBlank, POWCNT was sometimes the previous
     * frame's and sometimes the next one's: the picture jumped between the screens (0.0.80 to
     * 0.0.83). While the scene runs, the display waits for that toggle (8 ms at most) and
     * takes the screens it recorded. */
    const int dual = s_vblanks - s_toggle_vb < 8;
    /* Dual 3D in the field's action (a fight with a second 3D view on the bottom screen: Sora,
     * ov091, beside Roxas in Olympus) with the single screen on: only the top screen's frames
     * are drawn, the bottom one's (its 3D drawn for a screen copy the single screen does not
     * show) done at once. Drawn like a cutscene, both screens' 2D and 3D every toggle with the
     * game waiting for each, the single screen went off, the screen fell to 40 fps and the 3D
     * jumped between the two views (0.5.0's log). */
    const int dual_field = dual && kh_overlay_loaded(22);
    /* a dual-3D cutscene: each screen drawn from what it keeps, its own 2D and 3D (video.c
     * video_set_dual_keep), no copy of engine A's picture made on the GPU */
    const int keep = dual && !dual_field;
    /* the single screen gives way to both for the first 10 s of such a fight (Sora is on the
     * bottom screen then), and comes back after; a pause of the toggles under 2 s (the pause
     * menu) is the same fight */
    static uint32_t dual_field_since, dual_field_last = 0x80000000u;
    /* A normal pause stops the battle's alternating 3D frames for longer than the
     * two-second gap used to identify a new fight. Keep its age across that gap: otherwise
     * resuming restarts the dual-screen hand-off and can leave the active view mostly black. */
    static int dual_field_paused;
    const int pause_open = PauseMenu_GetMode() != 0;
    if (pause_open && (dual_field || s_vblanks - dual_field_last < 120))
        dual_field_paused = 1;
    if (dual_field) {
        if (s_vblanks - dual_field_last > 120 && !dual_field_paused)
            dual_field_since = s_vblanks;
        dual_field_last = s_vblanks;
        dual_field_paused = 0;
    }
    const int dual_top_only = dual_field && kh_config.single_screen &&
                              s_vblanks - dual_field_since >= 600;
    static ToggleRegs tr;
    const KhGxFrame *toggle_frame = NULL;
    int trace_before = a_on_top;
    uint32_t trace_wait = 0;
    int trace_polys = -1;
    uint32_t toggle_seq = 0;
    if (dual) {
        const uint64_t t = sceKernelGetProcessTimeWide(), until = t + 8000;
        while (s_toggle_seq == s_toggle_done && sceKernelGetProcessTimeWide() < until)
            sceKernelDelayThread(200);
        trace_wait = (uint32_t)(sceKernelGetProcessTimeWide() - t);
        if (s_toggle_seq == s_toggle_done) {
            /* no new toggle: the screens stay as shown. Drawn again, they mixed this toggle's
             * registers with the next frame's VRAM, which the VBlank had already brought */
            return;
        }
        toggle_seq = s_toggle_seq;
        a_on_top = s_toggle_top;
        tr = s_toggle_regs;
        toggle_frame = s_toggle_frame;
        if (dual_top_only && !a_on_top) {
            /* the bottom screen's frame: nothing of it is shown */
            s_toggle_drawn = toggle_seq;
            s_toggle_done = toggle_seq;
            s_dual_skipped++;
            return;
        }
        s_dual_drawn++;
    }
    /* 30 fps: the Vita's screen at 30 too, each swap shown for two VBlanks (the display
     * queue's own wait, exact; 0.4.9 held every other display frame by the VBlank thread's
     * count, which comes a little after the VBlank itself: one swap in three VBlanks, 20 a
     * second). Each display frame is then a new game frame, its 3D shown at once and its 2D
     * drawn with it (33 ms to do both). Not in dual 3D (a screen per VBlank) nor with the
     * port menu open. */
    /* A dual-3D fight on both screens is held to two VBlanks a swap too (a pair of toggles,
     * the top screen's frame swapped): left to the toggles' own pace, a top-screen frame
     * finished a little after the VBlank stayed up three VBlanks and the next one a single
     * one, and the scenery shook (0.5.3). 0.5.2 held it too, but drew engine B on every
     * toggle: a pair did not fit in two VBlanks. With the single screen (bottom frames
     * passed over) the toggles pace it. */
    /* A movie (the player's loop, Ov024_MobiClip_UpdatePlayback, ran in the last half second)
     * at 30 too, in the 60 fps mode as well: its pictures come at 30 a second, and the screen
     * left at 60 showed them unevenly, at some 51 a second (0.5.0's known issues) */
    extern volatile unsigned int kh_mobiclip_passes;
    static uint32_t movie_passes, movie_vb = 0x80000000u;
    if (kh_mobiclip_passes != movie_passes) {
        movie_passes = kh_mobiclip_passes;
        movie_vb = s_vblanks;
    }
    const int movie = s_vblanks - movie_vb < 30;
    /* config fps 60 (experimental) runs as fast as the GPU lets it, 40 or 50 a second in a heavy
     * fight: 0.7.43 to 0.8.4 dropped to a steady 30 for 10 s to a minute when it fell behind,
     * and the player who chose 60 seldom saw more than 30 (0.8.4's logs) */
    const int lock30 = (!kh_config.frame_interpolation || movie) &&
                       (!dual || (dual_field && !dual_top_only)) && !portmenu_is_open();
    /* config confirm_cross (input.c): the fonts' A and B drawn to match */
    kh_button_glyphs_menu(kh_config.confirm_cross);
    video_set_swap_interval(lock30 ? 2 : 1);
    s_locked += (uint32_t)lock30;
    /* Scripted scenes can cut to another camera and rebuild runs of one material in a
     * different order from one game frame to the next.  Pairing the old and new runs for the
     * optional 60 Hz clip-space mix crosses two unrelated cameras: w passes through zero and
     * the composed picture flashes black; it can also join two body parts (mission 24's large
     * duplicate Genie).  ov023 is the field event script, while video_single_scene covers
     * one-screen scenes outside it.  Present those authored 30 Hz frames directly; gameplay
     * keeps interpolation. */
    const int scripted_scene = kh_overlay_loaded(23) || video_single_scene();
    kh_gpu3d_direct = dual || lock30 || s_dialog_open || scripted_scene;
    {
        /* a new dual-3D scene: the screen memories are the last scene's */
        static int was_dual;
        static uint32_t dual_vb = 0x80000000u, keep_vb = 0x80000000u;
        if (dual && !was_dual)
            video_forget_screen_memory();
        was_dual = dual;
        /* a fight's smaller copies until 2 s without a toggle: a pause in it keeps them (the
         * cutscenes make none, video_set_dual_keep) */
        if (dual_field)
            dual_vb = s_vblanks;
        video_set_capture_dual(s_vblanks - dual_vb < 120);
        /* the cutscenes' second 3D target given back 2 s after the last one (6 MB of video
         * memory at 4x), made again by the next */
        if (keep)
            keep_vb = s_vblanks;
        else if (s_vblanks - keep_vb == 120)
            kh_gpu3d_drop_second_target();
    }
    /* the 2D drawn with the frame's own layers: the game changes engine A's visible layers
     * (and B's) with every screen it draws for */
    kh_gpu2d_dispcnt_override[KH_ENGINE_A] = dual ? tr.dispcnt_a : 0;
    kh_gpu2d_dispcnt_override[KH_ENGINE_B] = dual ? tr.dispcnt_b : 0;
    /* experimental single screen (config single_screen): in the field (ov022, its action code,
     * loaded; the same test as the widescreen 3D) with engine A on the top screen, the top
     * screen alone and the bottom one's map, target and mission gauge as panels over it */
    /* the world / mission selection (the camp menus' mission list, the mission's confirmation
     * and the day list, ov025 in the field and ov008, from each page's start-up to its
     * tear-down; Mission Mode's selection, ov006): the world over the whole display, the
     * bottom screen beside it on the right */
    if (!kh_overlay_loaded(25) && !kh_overlay_loaded(8))
        kh_mission_select_pages = 0;
    KhCampView camp_view;
    /* The hub uses engine A on top. Panels moves it to the touch screen
     * during GridMenuInitStep (InitializeSavePageGraphics). */
    const int camp = kh_config.single_screen && !dual && !movie && !pause_open &&
                     kh_camp_read(&camp_view) && (a_on_top || camp_view.page != CAMP_HUB);
    const uint16_t camp_brightness = camp && (camp_view.page == CAMP_LOAD || camp_view.page == CAMP_NEWGAME) && a_on_top
                                         ? KH_IO16(0x0400106c) : KH_IO16(0x0400006c);
    video_set_single_camp(camp ? &camp_view : NULL, a_on_top ? 0 : 1, camp_brightness);
    /* Theater Mode keeps the player's two-screen layout (config layout); the opening movie
     * (ov012 sets engine A on the bottom screen and plays on the top one) is a one-screen
     * scene: the top screen alone over the display */
    const int theater = kh_config.single_screen && kh_title_theater();
    const int opening = kh_config.single_screen && !theater && kh_title_opening();
    KhTitleView title_view;
    const int title = kh_config.single_screen && !dual && !movie && !camp && !theater &&
                      kh_title_read(&title_view);
    video_set_title(title ? &title_view : NULL,
                    title ? title_view.engine == a_on_top : 0,
                    title && title_view.engine ? KH_IO16(0x0400106c) : KH_IO16(0x0400006c));
    const int world_select = kh_config.single_screen && !dual && !camp &&
                       (kh_mission_select_pages != 0 ||
                        (kh_overlay_loaded(6) && !kh_overlay_loaded(22)));
    video_set_single_select(world_select);
    const int single = kh_config.single_screen && (!dual || dual_top_only) && a_on_top &&
                       kh_overlay_loaded(22) && !world_select && !camp;
    video_set_single_screen(single);
    /* and before the game (the title's overlay, ov000: the logos, the title, its menus): one
     * screen at a time, the title's menu over the player's picture */
    const int menus = kh_config.single_screen && !dual && kh_overlay_loaded(0) &&
                      !kh_overlay_loaded(22) && !world_select && !camp && !title &&
                      !theater && !opening;
    video_set_single_menus(menus);
    /* A scene out of the field's action: the top screen alone over the display, its 3D
     * widescreen. It starts with half a second of a black bottom screen (a dialogue, an event
     * scene; not a fade's moment) or with 3D on both screens (a cutscene; until 2 s without a
     * toggle). Within it, the bottom screen showing something (sampled below, as for the small
     * screen: a scene of its own, Sora, a video) comes over the top one in the middle, half
     * see-through (video_set_scene_bottom), and goes after half a second black. Lit for 15 s
     * without a cutscene (a menu after the scene, most likely), the player's own layout comes
     * back. 0.8.4 and before: anything on the bottom screen gave the layout back at once. */
    {
        const int cutscene = s_vblanks - s_toggle_vb < 120 && !kh_overlay_loaded(22);
        const int scene_ok = kh_config.single_screen && !dual_field && !kh_overlay_loaded(22) &&
                             !world_select && !menus && !camp && !title && !theater &&
                             (cutscene || opening || a_on_top);
        if (!cutscene)
            s_sora_bottom = 0;
        if (!scene_ok)
            s_in_scene = 0;
        else if (cutscene || opening || s_bottom_dark >= 30)
            s_in_scene = 1;
        else if (s_vblanks - s_bottom_lit_since > 900 && !s_scene_event && s_bottom_2d_dark < 30)
            s_in_scene = 0;
        s_scene_top_only = opening;
        scene_bottom_decide(a_on_top, opening);
        video_set_single_scene(s_in_scene);
    }
    /* a tutorial page (Ov002_OpenTutorialPage leaves the sub engine with BG2 and BG3 alone,
     * which nothing else in the field does) is shown whole; while the game is paused the bottom
     * screen is drawn without the fade it gets behind the pause menu, the panels being part of
     * the menu then */
    const int tutorial = single && ((KH_IO32(0x04001000) >> 8) & 0x1f) == 0x0c;
    video_set_tutorial(tutorial);
    /* DETAIL restores the legacy composition. Calling the inactive path also clears
     * pieces, panel placement and flat-3D relocation when returning to Simple/OFF. */
    kh_fieldhud_frame(single && !tutorial && kh_config.single_screen == KH_SINGLE_DETAIL,
                      PauseMenu_GetMode() != 0, s_dialog_open, s_bottom);
    /* the field's HUD at config hud_size (engine A, with the 3D, on top in the field) */
    /* not while paused: the pause menu's buttons reach into the HP gauge's corner. The 2D
     * gives the HUD's own layers (BG1, BG3) in its corners codes of their own (gpu2d
     * hud_codes), which the composition leaves out and draws again smaller: no texture, no
     * upload and no pass over the screen more than without it (0.1.12-0.1.15 sorted the HUD
     * out with a layer map and a texture of its own, and lost up to 20 frames a second) */
    const int hud_wanted = !camp && (!dual || dual_top_only) && a_on_top && kh_overlay_loaded(22) &&
                           PauseMenu_GetMode() == 0 &&
                           (kh_config.hud_size < 100 || video_hud_edges());
    const int hud_on = hud_wanted && !s_dialog_open;
    {
        /* config partner_swap: a dialogue or a movie needs Roxas (Ov022_RefreshSlotRows); out
         * of the field the swap is over (a new mission starts with Roxas) */
        extern volatile int kh_partner_swap_index, kh_partner_swap_hold, kh_partner_swap_member,
            kh_partner_swap_fresh;
        kh_partner_swap_hold = s_dialog_open || movie;
        if (!kh_overlay_loaded(22)) {
            extern volatile int kh_partner_swap_slot;
            /* each one keeps its own party record (0.7.42), nothing to give back */
            kh_partner_swap_index = kh_partner_swap_member = 0;
            kh_partner_swap_slot = -1;
            kh_partner_swap_fresh = 1;
        }
    }
    static int hud_was;
    /* the last 2D picture had its HUD taken out (or not): redrawn when that changes */
    const int hud_changed = hud_on != hud_was;
    hud_was = hud_on;
    /* the corners are drawn whenever the HUD size is on (with nothing marked, they draw
     * nothing); gpu2d marks the HUD (2) or only watches for a dialogue (1) */
    video_set_hud_shrink(hud_wanted);
    kh_gpu2d_hud_mode = hud_on ? 2 : hud_wanted ? 1 : 0;
    kh_gpu2d_note_edges = hud_on && video_hud_edges();
    kh_gpu2d_plain[KH_ENGINE_B] = single && PauseMenu_GetMode() != 0;
    /* with the detailed log, once a second: this frame's GPU time measured alone */
    if (kh_config.debug == 3) {
        /* the GPU test: 5 s in each mode in turn, each one's late swaps logged */
        static const char *const names[5] = { "as usual", "2D not smoothed", "no 3D",
                                              "plain screens", "3D at 1x" };
        static int phase = -1;
        const int p = (int)((s_vblanks / 300) % 5);
        if (p != phase) {
            if (phase >= 0)
                LOG("gpu test: %s: %u swaps, %u a VBlank late", names[phase],
                    (unsigned)s_test_swaps, (unsigned)s_test_late);
            s_test_swaps = s_test_late = 0;
            phase = p;
            video_gpu_test = p == 1 ? 1 : p == 3 ? 2 : 0;
            kh_gpu3d_test_skip = p == 2;
            kh_gpu3d_set_scale(p == 4 ? 1 : kh_config.render_scale);
        }
    }
    if (lock30 && !dual && kh_gx3d_serial() == s_shown_serial &&
        s_vblanks - s_game_frame_vb < 8) {
        /* 30 fps: the game's frames come every two VBlanks, and so do the swaps, each on its
         * own clock: a game frame finished just as a swap took the picture went to the next
         * one, which showed the same picture twice and then skipped one -- up to 55 of 600
         * swaps (0.7.39's log) with the game itself regular. The display waits for the game's
         * next frame (a VBlank at most) and so takes each one just after it is done. Not while
         * the game makes no frames (a still screen). */
        const uint64_t t = sceKernelGetProcessTimeWide(), until = t + 17000;
        s_stage = "wait for the game frame";
        while (kh_gx3d_serial() == s_shown_serial && sceKernelGetProcessTimeWide() < until)
            sceKernelDelayThread(200);
        s_pace_waits++;
        s_pace_wait_us += (uint32_t)(sceKernelGetProcessTimeWide() - t);
        s_pace_wait_miss += kh_gx3d_serial() == s_shown_serial;
    }
    s_shown_serial = kh_gx3d_serial(); /* the frame this swap takes */
    const int gpu_probe = kh_config.debug == 3 ? 0 : video_gpu_probe_begin();
    uint64_t t0 = sceKernelGetProcessTimeWide();
    unsigned tex3d = 0, raw3d;
    int a3d = 0, i, draw2d;
    static Frame2d f2d;
    static uint32_t seen_serial, serial_vb, drawn_vb, pending;
    static int last_a3d;
    static int shortcut_l_was;
    static unsigned shortcut_sync_frames;
    /* the 2D of a new game frame is drawn by the helpers over this Vita frame and the next,
     * and shown with the next one, where the new frame's 3D (after its halfway mix at 60 fps)
     * is shown too; it no longer has to fit in one frame with everything else */
    static int async_2d, async_top;
    int upload2d = 0, upload_mask = 0, capture_gfx = 0;

    /* Opening the field shortcut changes the top HUD over several game writes.  Its 4:3
     * composition otherwise leaves a 2D job running into the next display frame, where it
     * can combine the old top rows with the new ones.  At a reduced HUD size that mixed
     * picture is visible for longer because the marked corner is drawn in another pass.
     * Keep the 2D job synchronous for the whole L hold and for four settling pictures after
     * release; a fixed three pictures after the initial press ended before every write. */
    {
        const int l_down = !(KH_IO16(0x04000130) & DS_KEY_L);
        const int shortcut_4_3 = kh_config.aspect == KH_ASPECT_WIDE && kh_config.hud == 1 &&
                                 kh_config.hud_size < 100 && kh_overlay_loaded(22);
        if (shortcut_4_3 && l_down)
            shortcut_sync_frames = 2; /* reset each display frame: never reaches zero held */
        else if (shortcut_4_3 && shortcut_l_was && !l_down)
            shortcut_sync_frames = 4;
        shortcut_l_was = l_down;
    }


    if (async_2d) {
        uint64_t t = sceKernelGetProcessTimeWide(), d;
        s_stage = "2d join";
        workers_join();
        async_2d = 0;
        upload2d = 1;
        upload_mask = drawn_screens(&f2d, async_top);
        if (drew_a(&f2d)) {
            last_a3d = 0;
            for (i = 0; i < BANDS; i++)
                last_a3d |= f2d.a3d[i];
            hud_after_2d();
        }
        d = sceKernelGetProcessTimeWide() - t;
        s_join_total += d;
        s_cur.join += (uint32_t)d;
        stage_max(&s_join_max, d);
    }

    /* The 2D image only changes when the game has finished a frame (its SWAP_BUFFERS) and the
     * VBlank after it has applied the frame's OAM and register updates: at the game's 30 fps
     * every other display frame would draw the same picture again. At least every 4 VBlanks
     * regardless, for effects that VBlank handlers run on their own. */
    {
        const uint32_t serial = kh_gx3d_serial(), vb = s_vblanks;
        if (serial != seen_serial) {
            seen_serial = serial;
            serial_vb = vb;
            pending = 1;
        }
        /* dual 3D: the engines change screens with every toggle, so both are drawn each
         * time (a skipped one left the other engine's picture on its screen, 0.0.88) */
        draw2d = dual || hud_changed || shortcut_sync_frames || (pending && vb != serial_vb) ||
                 vb - drawn_vb >= 4;
        if (draw2d) {
            pending = 0;
            drawn_vb = vb;
        } else {
            s_2d_skipped++;
        }
    }

    /* the helper core starts on the 2D chunks while this thread sends the 3D frame to the
     * GPU (engine A's 3D layer is on: DISPCNT bits 3 and 8), then both share what is left */
    f2d.fb[KH_ENGINE_A] = a_on_top ? s_top : s_bottom;
    f2d.fb[KH_ENGINE_B] = a_on_top ? s_bottom : s_top;
    {
        /* the small screen (layout inset) is redrawn every other frame: 30 Hz is plenty at
         * that size, and it is a third of the 2D work saved */
        static uint32_t parity;
        const int inset = video_inset_screen(); /* 0 top, 1 bottom, -1 none */
        const int inset_engine = inset < 0 ? -1 : ((inset == 0) == a_on_top ? KH_ENGINE_A : KH_ENGINE_B);
        /* dual 3D: engine B's screen shows the last picture engine A gave it, its own 2D (a
         * bitmap the size of the screen) is not seen; it was half the 2D time there */
        /* a fight's bottom-screen frame only feeds the bottom screen's memory: engine B's
         * picture (on top) is not shown */
        const int skip_b = (dual_field && !a_on_top) || (dual && engine_b_bank(tr.dispcnt_b,
                                                 (uint8_t)(tr.vramcnt >> 16),
                                                 (uint8_t)(tr.vramcnt >> 24)) >= 0 &&
                           ((tr.dispcnt_a >> 16) & 3) != 2 &&
                           (keep ? video_kept(a_on_top ? 1 : 0)
                                 : video_screen_memory_valid(a_on_top ? 1 : 0)));
        /* single screen: the bottom screen only shows through small panels; drawn one 2D
         * frame in three (every other one for a tutorial page) it was a third of the 2D time
         * at full rate (0.1.6) */
        static uint32_t single_parity;
        const int skip_single_b = single && (tutorial ? (single_parity & 1) : (single_parity % 3));
        f2d.neng = 0;
        if (draw2d) {
            if (single)
                single_parity++;
            for (i = 0; i < 2; i++)
                if (i == KH_ENGINE_B && (skip_b || skip_single_b))
                    continue;
                else if (dual || i != inset_engine || (parity & 1))
                    f2d.eng[f2d.neng++] = i;
            parity++;
        }
        /* A display capture armed with engine A's graphics as source A (the pause menu's
         * blurred field, dialogue blends): drawn here in bands on both cores with the frame's
         * 2D, which is then joined before the capture. The capture drew them on its own, on
         * one core, after the frame's 2D: 47 display frames of 21-36 ms in a row when the
         * pause menu opened at 60 fps (0.5.6's log). */
        capture_gfx = 0;
        if (!dual) {
            const uint32_t cnt = KH_IO32(0x04000064);
            if ((cnt & 0x80000000u) && ((cnt >> 29) & 3) != 1 && !((cnt >> 24) & 1)) {
                static uint32_t gfx[256 * 192];
                f2d.fb[ENG_CAPTURE] = gfx;
                f2d.eng[f2d.neng++] = ENG_CAPTURE;
                capture_gfx = 1;
            }
        }
    }
    {
        /* widescreen in the field (ov022, the field's action code, is loaded; menus over a
         * 3D model keep the DS's picture) when engine A's screen is drawn wider than 4:3 */
        const int wide_ok = !camp && kh_config.aspect == KH_ASPECT_WIDE &&
                            (kh_overlay_loaded(22) || video_single_scene() || world_select);
        int k;
        for (k = 0; k < 2; k++) {
            const float aspect = video_screen_aspect(k);
            kh_gx3d_wide_screen[k] = wide_ok && aspect > 1.4f ? (4.0f / 3.0f) / aspect : 1.0f;
        }
        /* dual 3D: each frame takes its own screen's (gx3d.h) */
        kh_gx3d_dual = dual;
        kh_gx3d_wide_x = kh_gx3d_wide_screen[a_on_top ? 0 : 1];
        /* config hud: the 2D kept 4:3 in the middle while the 3D is wide (1), its HUD's
         * corners then drawn at the display's edges (2) */
        /* (not the mission selection: its 2D, the starry sky and the banners, across the
         * display with the world) */
        video_set_hud_scale(kh_config.hud && !world_select && kh_gx3d_wide_x < 0.999f ? kh_gx3d_wide_x
                                                                                 : 1.0f);
    }
    {
        const KhGxFrame *frame3d = NULL;
        const int on3d = (KH_IO32(0x04000000) & 0x108) == 0x108 && s_gpu3d;
        /* a dual-3D cutscene: each screen's 3D in its own target, kept for it */
        video_set_dual_keep(keep);
        kh_gpu3d_select_target(keep && !a_on_top ? 1 : 0);
        if (on3d) {
            /* new textures first, decoded on both cores while the helper is free */
            uint64_t t = sceKernelGetProcessTimeWide();
            s_stage = "3d textures";
            frame3d = dual ? toggle_frame : kh_gx3d_acquire();
            if (!dual && frame3d)
                s_shown_serial = frame3d->serial; /* the frame this swap shows */
            trace_polys = frame3d ? frame3d->npoly : -1;
            /* a dual-3D frame is built with engine A on the other screen than it is shown */
            if (dual && frame3d && frame3d->built_a_top == a_on_top)
                s_dual_misbuilt++;
            defeat_trace(frame3d);
            kh_gpu3d_drop_veil = s_burst_seen &&
                                 s_vblanks - s_burst_vb < BURST_VB;
            kh_gpu3d_burst_update(dual ? NULL : frame3d,
                                  s_possessor_seen &&
                                      s_vblanks - s_possessor_vb < BURST_VB);
            kh_gpu3d_prepare(frame3d);
            s_cur.prep = (uint32_t)(sceKernelGetProcessTimeWide() - t);
            stage_max(&s_prep_max, s_cur.prep);
        }
        s_stage = "2d";
        if (f2d.neng)
            memset(f2d.a3d, 0, sizeof(f2d.a3d));
        for (i = 0; i < f2d.neng; i++)
            s_2d_engine_n[f2d.eng[i]]++;
        /* the 2D is joined a frame later (the 3D waits a frame for it, gpu3d.c): the second
         * helper, on the game's core, can take a share of it while the game waits for its
         * next frame. At 30 fps too since 0.4.0: joined at once there, the display thread
         * waited about 4 ms a frame for it (0.1.27's log) */
        /* a dual-3D cutscene: joined at once, but with the spare helper too: the game core is
         * free while the game waits for this toggle's 2D (kh_dual3d_toggled), and the 2D on two
         * cores was most of a toggle (0.8.4's log: 11 ms of 22). Not in the field's fights,
         * where the game core has the fight to run. */
        if (f2d.neng && !shortcut_sync_frames && (keep || (!dual && !lock30 && !capture_gfx)))
            workers_begin_spare(render_chunk, BANDS * f2d.neng, &f2d);
        else
            workers_begin(render_chunk, BANDS * f2d.neng, &f2d);
        if (f2d.neng && !dual && !lock30 && !capture_gfx) {
            async_2d = !shortcut_sync_frames;
            async_top = a_on_top;
            if (async_2d)
                s_2d_async++;
        }
        s_stage = "3d";
        {
            uint64_t t = sceKernelGetProcessTimeWide(), d;
            if (on3d) {
                tex3d = kh_gpu3d_render(frame3d);
            }
            d = sceKernelGetProcessTimeWide() - t;
            s_t3d_total += d;
            s_cur.t3d = (uint32_t)d;
            stage_max(&s_t3d_max, d);
        }
        if (!async_2d) {
            uint64_t t = sceKernelGetProcessTimeWide(), d;
            s_stage = "2d join";
            workers_join();
            d = sceKernelGetProcessTimeWide() - t;
            s_join_total += d;
            s_cur.join += (uint32_t)d;
            stage_max(&s_join_max, d);
            if (f2d.neng) {
                upload2d = 1;
                upload_mask = drawn_screens(&f2d, a_on_top);
                /* engine A on the small screen is drawn every other time: when only the
                 * other engine was, A's 3D pixels are where they were (0.0.78 flickered) */
                if (drew_a(&f2d)) {
                    last_a3d = 0;
                    for (i = 0; i < BANDS; i++)
                        last_a3d |= f2d.a3d[i];
                    hud_after_2d();
                }
            }
        }
        if (shortcut_sync_frames)
            shortcut_sync_frames--;
    }
    /* which pixels are 3D: from the last 2D picture finished */
    a3d = last_a3d;
    s_render_us = (uint32_t)(sceKernelGetProcessTimeWide() - t0);
    s_render_total += s_render_us;
    if (s_render_us > s_render_max)
        s_render_max = s_render_us;
    raw3d = tex3d; /* for the capture, which sees the 3D layer whatever is displayed */
    if (!a3d)
        tex3d = 0;
    /* PauseMenu_Open also handles cutscene Continue/Skip, without battle ov022.
     * The blend registers guard the effect; do not restrict it to missions. */
    video_set_pause_dim(PauseMenu_GetMode() != 0,
                         KH_IO16(0x04000050), KH_IO16(0x04000054));
    video_set_3d(tex3d ? (a_on_top ? 0 : 1) : -1, tex3d, KH_IO16(0x0400006c),
                 /* BG0HOFS scrolls the 3D layer: 9 bits, signed */
                 (int)((int16_t)(KH_IO16(0x04000010) << 7) >> 7), KH_IO16(0x04000052),
                 (uint16_t)(kh_ds_palette[0] | kh_ds_palette[1] << 8));
    if (keep) {
        /* engine A's screen keeps this toggle's picture; a cross-fade (engine A showing a
         * VRAM bank) shows the game's own capture instead */
        if (((tr.dispcnt_a >> 16) & 3) == 2)
            video_keep_drop(a_on_top ? 0 : 1);
        else
            video_keep_screen(a_on_top ? 0 : 1, tex3d, tr.bright_a,
                              (int)((int16_t)(KH_IO16(0x04000010) << 7) >> 7), KH_IO16(0x04000052),
                              (uint16_t)(kh_ds_palette[0] | kh_ds_palette[1] << 8));
    }
    if (a3d && !tex3d && upload2d) {
        /* no 3D to lay in: the 3D pixels show what is under them */
        uint32_t *fb = a_on_top ? s_top : s_bottom;
        int i;
        for (i = 0; i < 256 * 192; i++)
            fb[i] |= 0xff000000u;
        upload_mask |= a_on_top ? 1 : 2;
    }
    /* the display capture the game armed for this frame (dialogue screen blends) */
    s_stage = "capture";
    {
        /* dual 3D: the frame's own capture, once per toggle (its enable bit cleared too) */
        static uint32_t captured_seq;
        /* engine A showing a VRAM bank itself (the cross-fades of these scenes: display
         * mode 2, each capture blended with the last): the game's own captures are needed */
        const int a_shows_bank = ((tr.dispcnt_a >> 16) & 3) == 2;
        if (!dual) {
            const uint64_t t = sceKernelGetProcessTimeWide();
            if (capture_gfx)
                kh_capture_use_graphics(f2d.fb[ENG_CAPTURE]);
            if (kh_capture_run(raw3d))
                s_cur.capture = (uint32_t)(sceKernelGetProcessTimeWide() - t);
        } else if (captured_seq != toggle_seq && !(dual_field && a_on_top) &&
                   (a_shows_bank || !keep)) {
            /* (a cutscene's screens keep their own pictures: no copy but the game's own) */
            /* (a fight's top-screen frame is shown live, never from its copy: none made) */
            /* not the game's own capture into bank C or D: what engine A drew is kept for the
             * screen it was on, and that screen shows it while engine B has it. The banks'
             * roles did not follow a fixed two-frame turn (the Sora video on the bottom screen
             * takes three toggles in four VBlanks), and a screen showed the other one's
             * picture now and then (0.0.80 to 0.0.87). */
            captured_seq = toggle_seq; /* this one's: the game may have toggled again since */
            if (a_shows_bank)
                kh_capture_run_regs(raw3d, tr.dispcapcnt, tr.dispcnt_a);
            else
                kh_capture_screen(a_on_top ? s_top : s_bottom, tex3d, a_on_top ? 0 : 1,
                              tex3d ? tr.bright_a : 0);
            KH_IO32(0x04000064) &= ~0x80000000u;
        }
    }
    {
        /* a screen showing a VRAM bank a capture went to shows the capture: engine A in VRAM
         * display mode (dialogue blends), or engine B with nothing but a bitmap BG3 from bank C
         * or bitmap sprites from bank D (the dual-3D scenes: 3D on both screens, one frame each,
         * the other screen showing the last capture) */
        const uint32_t dc = dual ? tr.dispcnt_a : KH_IO32(0x04000000);
        const uint32_t db = dual ? tr.dispcnt_b : KH_IO32(0x04001000);
        const uint8_t cnt_c = dual ? (uint8_t)(tr.vramcnt >> 16) : kh_ds_io[0x242];
        const uint8_t cnt_d = dual ? (uint8_t)(tr.vramcnt >> 24) : kh_ds_io[0x243];
        const int bank_a = ((dc >> 16) & 3) == 2 ? (int)((dc >> 18) & 3) : -1;
        int bank_b = engine_b_bank(db, cnt_c, cnt_d);
        /* dual 3D: engine B's screen shows the last picture engine A gave it, or with engine
         * A showing a bank, the bank's capture as on the DS (0.0.88 to 0.0.90 kept the
         * cross-fades' banks stale) */
        video_show_capture(a_on_top ? 0 : 1, kh_capture_shown(bank_a, !dual) ? bank_a : -1,
                           dual ? tr.bright_a : KH_IO16(0x0400006c));
        if (keep && !(bank_b >= 0 && bank_a < 0))
            video_keep_drop(a_on_top ? 1 : 0); /* engine B's own picture there: shown live */
        if (keep && bank_b >= 0 && bank_a < 0)
            bank_b = -1; /* the picture engine A left there, kept (video_kept) */
        else if (dual && bank_b >= 0 && bank_a < 0)
            bank_b = VIDEO_SCREEN_MEMORY + (a_on_top ? 1 : 0); /* its own brightness */
        else if (!kh_capture_shown(bank_b, !dual))
            bank_b = -1;
        video_show_capture(a_on_top ? 1 : 0, bank_b,
                           dual ? tr.bright_b : KH_IO16(0x0400106c));
    }
    /* dual 3D: the toggle's 2D, 3D and capture are done (the capture read its VRAM bank):
     * the game goes on to its next frame while this one is swapped */
    if (dual)
        s_toggle_drawn = toggle_seq;
    if (kh_log_verbose && dual) {
        /* dual 3D, frame by frame: what each screen gets (the first 240 frames of the run) */
        static int traced;
        if (traced++ < 600) {
            LOG("dual: vb %u serial %u (toggled at %u) polys %d top %d->%d waited %uus cap %08x "
                "showA %d showB %d 2d %d/%d a3d %d tex %u dispcnt %08x %08x", (unsigned)s_vblanks, (unsigned)kh_gx3d_serial(),
                (unsigned)s_toggle_serial, trace_polys, trace_before,
                a_on_top, (unsigned)trace_wait, (unsigned)KH_IO32(0x04000064),
                video_shown_bank(a_on_top ? 0 : 1), video_shown_bank(a_on_top ? 1 : 0),
                draw2d, f2d.neng, a3d, tex3d, (unsigned)tr.dispcnt_a,
                (unsigned)tr.dispcnt_b);
        }
    }
    if (s_dump_2d) {
        s_dump_2d = 0;
        dump_2d(a_on_top);
    }
    update_panels(video_single_screen(), upload2d && (upload_mask & 2), s_bottom);
    if (upload2d && (upload_mask & 2)) {
        /* the bottom screen all black (sampled): the small screen is not drawn */
        int k, lit = 0, lit2d = 0;
        for (k = 0; k < 256 * 192 && !(lit && lit2d); k += 7) {
            const uint32_t c = s_bottom[k];
            lit |= (c & 0xe0e0e0u) != 0;
            lit2d |= (c & 0xe0e0e0u) != 0 && (c >> 24) >= KH_GPU2D_OVER_3D;
        }
        s_bottom_2d_dark = lit2d ? 0 : s_bottom_2d_dark + (s_bottom_2d_dark < 1000);
        video_set_inset_blank(a_on_top && !lit);
        /* a cutscene's 3D on the bottom screen (its 2D black under it) is something too */
        lit |= keep && !a_on_top && trace_polys > 0;
        /* and the event the overlay follows: this bottom toggle drew Sora or not */
        if (keep && !a_on_top)
            s_sora_bottom = trace_polys > 0;
        s_bottom_dark = lit ? 0 : s_bottom_dark + (s_bottom_dark < 1000);
        if (!lit)
            s_bottom_lit_since = s_vblanks;
        /* at once: the overlay comes with the frame that brings it */
        if (kh_config.single_screen)
            scene_bottom_decide(a_on_top, s_scene_top_only);
    }
    s_stage = "present";
    {
        uint64_t t = sceKernelGetProcessTimeWide();
        const uint64_t c = threadstat_self_us();
        const uint32_t *top = upload2d && (upload_mask & 1) ? s_top : NULL;
        const uint32_t *bottom = upload2d && (upload_mask & 2) ? s_bottom : NULL;
        /* A dual-3D fight's bottom-screen frame is not shown by itself: it only feeds the
         * bottom screen's memory (the capture), which the next top-screen frame shows. Swapped
         * too, each screen showed in turn its live picture and the copy, drawn with other
         * filtering: the scenery shimmered (0.5.0) */
        if (dual_field && !a_on_top) {
            video_run_capture(top, bottom);
        } else {
            video_present(top, bottom);
            if (lock30 && !dual) {
                /* the 30 fps pacing (above) */
                static uint32_t last_serial, last_vc, repeats_in_row;
                /* the game frame drawn (taken at kh_gx3d_acquire), not the count after the
                 * swap: a frame published while this one was drawn was counted here and the
                 * next swap showed "0 new" (0.7.39 / 0.7.40's figures) */
                const uint32_t ser = s_shown_serial, vc = (uint32_t)sceDisplayGetVcount();
                const uint32_t n = ser - last_serial, d = vc - last_vc;
                s_pace_new[n > 3 ? 3 : n]++;
                s_pace_gap[d < 2 ? 0 : d > 4 ? 3 : d - 1]++;
                /* a repeat then a double: the game's frame landed just past the swap */
                if (n == 0)
                    repeats_in_row++;
                else {
                    if (repeats_in_row && n >= 2)
                        s_pace_runs++;
                    repeats_in_row = 0;
                }
                last_serial = ser;
                last_vc = vc;
            }
            if (dual_field) {
                /* VBlanks between a fight's top-screen swaps (1, 2, 3, 4 or more) */
                static uint32_t last_vc;
                const uint32_t vc = (uint32_t)sceDisplayGetVcount(), d = vc - last_vc;
                last_vc = vc;
                s_dual_gap[d < 1 ? 0 : d > 4 ? 3 : d - 1]++;
            }
        }
        if (dual)
            s_toggle_done = toggle_seq;
        t = sceKernelGetProcessTimeWide() - t;
        s_present_cpu += threadstat_self_us() - c;
        s_present_total += t;
        stage_max(&s_present_max, t);
        s_cur.present = (uint32_t)t;
    }
    {
        /* a display frame over 20 ms (a VBlank missed): its stages, to find the hitches */
        const uint32_t total = (uint32_t)(sceKernelGetProcessTimeWide() - t0);
        static uint32_t logged;
        uint32_t up, sw;
        /* the 3D's size is the dual-3D policy's for 2 s after its last frame: the game's
         * toggles come and go at a scene's edges (an event's cutscene), and each policy undoing
         * the other's size at every frame made the 3D target again twice in 18 ms, and vitaGL's
         * garbage collector faulted (the feat_one_screen test, 2026-10-16) */
        static uint32_t dual_seen_vb = 0x80000000u;
        int after_dual;
        if (dual)
            dual_seen_vb = s_vblanks;
        after_dual = s_vblanks - dual_seen_vb < 120;
        video_present_times(&up, &sw);
        if (!lock30 && !dual) {
            static uint32_t last_vc;
            const uint32_t vc = (uint32_t)sceDisplayGetVcount();
            if (last_vc && !gpu_probe) {
                s_swaps60++;
                s_test_swaps++;
                s_test_late += vc - last_vc >= 2;
                if (vc - last_vc >= 2) {
                    s_late60++;
                    /* this frame's work, and the 2D the thread helped with after the last swap */
                    s_late60_cpu += total - (sw < total ? sw : total) + s_help_wall > 14000;
                }
            }
            if (last_vc && !gpu_probe && kh_config.debug != 3 && !after_dual) {
                dynamic_resolution(vc - last_vc >= 2);
            }
            last_vc = vc;
        } else if (dual && kh_config.debug != 3) {
            dual_resolution();
        } else if (lock30 && kh_config.debug != 3 && !after_dual) {
            /* 30 fps: the configured size (two VBlanks a frame leave the GPU room) */
            const int top = kh_config.render_scale * 4;
            if (kh_gpu3d_scale_quarters() != top)
                kh_gpu3d_set_scale_quarters(top);
        }
        /* the swap's own wait (two VBlanks a swap at 30 fps) is not the frame's work */
        if (kh_log_verbose && total - (sw < total ? sw : total) > 20000 && logged < 400) {
            logged++;
            LOG("slow frame: %uus at vb %u: textures %uus, 3d submit %uus, 2d wait %uus, "
                "capture %uus, present %uus (uploads %uus, swap %uus)%s", (unsigned)total,
                (unsigned)s_vblanks, (unsigned)s_cur.prep, (unsigned)s_cur.t3d,
                (unsigned)s_cur.join, (unsigned)s_cur.capture,
                (unsigned)s_cur.present, (unsigned)up, (unsigned)sw, dual ? " (dual 3D)" : "");
        }
        memset(&s_cur, 0, sizeof(s_cur));
    }
    /* the 2D drawn over two frames: this thread is idle until the next VBlank, so it takes
     * its share of the chunks rather than leave them all to the helper (which shares its
     * core with the sound) */
    s_help_wall = 0;
    if (async_2d) {
        const uint64_t c = threadstat_self_us(), w = sceKernelGetProcessTimeWide();
        s_stage = "2d help";
        workers_help();
        s_help_cpu += threadstat_self_us() - c;
        s_help_wall = (uint32_t)(sceKernelGetProcessTimeWide() - w);
    }
    s_stage = "loop";
    s_beats++;
}

static void sample_input(void);

/* 60 fps: the 3D drawn smaller while the GPU cannot keep up. The GPU test (0.5.9, debug = 3)
 * left the 3D at 3x and the screens' composition each fitting in a VBlank on their own, not
 * together: a field full of Heartless lost 8-12% of its swaps, none with the 3D at 1x or
 * without the composition. Over 120 swaps: more than 6 late, a step of 0.5x down (to 2x at
 * least); none late three times running, and 30 s after the last step down, 0.5x back up to
 * config render_scale. */
static void dynamic_resolution(int late)
{
    static uint32_t swaps, lates, calm, hold_until;
    const int top = kh_config.render_scale * 4, floor_q = top < 8 ? top : 8;
    const int q = kh_gpu3d_scale_quarters();
    if (!kh_config.dynamic_res) {
        /* config dynamic_res off: the configured size, always */
        if (q != top)
            kh_gpu3d_set_scale_quarters(top);
        swaps = lates = calm = 0;
        return;
    }
    swaps++;
    lates += (uint32_t)late;
    if (swaps < 120)
        return;
    if (q > top) {
        kh_gpu3d_set_scale_quarters(top); /* render_scale lowered in the port menu */
    } else if (lates > 6 && q > floor_q) {
        kh_gpu3d_set_scale_quarters(q - 2);
        hold_until = s_vblanks + 1800;
        calm = 0;
        LOG("display: 60 fps: %u of 120 swaps late, 3D down to %d.%02dx", (unsigned)lates,
            (q - 2) / 4, (q - 2) % 4 * 25);
    } else if (lates == 0) {
        if (++calm >= 3 && q < top && (int32_t)(s_vblanks - hold_until) >= 0) {
            kh_gpu3d_set_scale_quarters(q + 2);
            calm = 0;
            LOG("display: 60 fps: no swap late for 6 s, 3D up to %d.%02dx", (q + 2) / 4,
                (q + 2) % 4 * 25);
        }
    } else {
        calm = 0;
    }
    swaps = lates = 0;
}

/* Dual 3D (a scene with 3D on both screens, one frame each in turn): every toggle is a whole 3D
 * frame, two for each picture of the scene, and the game waits for each. At the configured 4x
 * the GPU took some 28 ms a frame and the scene ran at 40 game frames a second, its characters
 * slowed down (0.7.42's log, a scene on both screens); nothing lowered the 3D there, the 60 fps
 * step-down only watches single frames. Here: 2.5x at most as the scene starts (render_scale if
 * lower), then each second, fewer toggles than 90% of the VBlanks (the DS toggles at every one): 0.5x down (to 1.5x at least);
 * three seconds at 98% or more: 0.5x back up, to that start at most. Out of the scene the usual
 * policies (30 fps: render_scale; 60 fps: dynamic_resolution) take it back. */
static void dual_resolution(void)
{
    static uint32_t vb0, serial0, calm, was_vb = 0x80000000u;
    /* cutscenes: render_scale, kept: their 3D cost the GPU 1 ms a toggle at 1.5x, and lowered
     * the toggles came no faster (0.8.4's log), held back by the screen copies, which the
     * screens' own pictures replace now (video_set_dual_keep). The field's fights (ov022),
     * still copied, step down to 1.5x. */
    const int field = kh_overlay_loaded(22);
    const int top = kh_config.render_scale * 4, start = field && top > 10 ? 10 : top;
    const int floor_q = !field ? start : start < 6 ? start : 6;
    const int q = kh_gpu3d_scale_quarters();
    const uint32_t vb = s_vblanks, serial = kh_gx3d_serial();
    if (vb - was_vb > 120) {
        /* a new dual-3D scene */
        /* (a cutscene's raised too, to render_scale: the 60 fps mode may have lowered it) */
        if (q > start || (!field && q < start)) {
            kh_gpu3d_set_scale_quarters(start);
            LOG("display: dual 3D scene: 3D at %d.%02dx", start / 4, start % 4 * 25);
        }
        vb0 = vb, serial0 = serial, calm = 0;
    }
    was_vb = vb;
    if (vb - vb0 < 60)
        return;
    {
        const uint32_t toggles = serial - serial0, vbs = vb - vb0;
        if (toggles * 100 < vbs * 90 && q > floor_q) {
            kh_gpu3d_set_scale_quarters(q - 2);
            calm = 0;
            LOG("display: dual 3D: %u toggles in %u VBlanks, 3D down to %d.%02dx",
                (unsigned)toggles, (unsigned)vbs, (q - 2) / 4, (q - 2) % 4 * 25);
        } else if (toggles * 100 >= vbs * 98) {
            if (++calm >= 3 && q < start) {
                kh_gpu3d_set_scale_quarters(q + 2);
                calm = 0;
                LOG("display: dual 3D: on time for 3 s, 3D up to %d.%02dx", (q + 2) / 4,
                    (q + 2) % 4 * 25);
            }
        } else {
            calm = 0;
        }
    }
    vb0 = vb, serial0 = serial;
}

/* The 60 fps mix's clock: the display's own VBlank count. s_vblanks comes from the VBlank
 * thread a little after the VBlank (after the input), and the display frame right after it
 * now and then read the last one's count: two frames at one point of the mix, then a jump. */
static uint32_t display_vblanks(void)
{
    return (uint32_t)sceDisplayGetVcount();
}

/* "60 FPS (jogo 30)": the 3D frames shown per second (the game's own and the mixed ones in
 * between) and the game's, measured over the last second */
static const char *fps_label(void)
{
    static char label[32];
    static uint64_t since;
    static uint32_t serial0, mixes0;
    const uint64_t now = sceKernelGetProcessTimeWide();
    if (!since) {
        since = now;
        serial0 = kh_gx3d_serial();
        mixes0 = kh_gpu3d_mixes;
        snprintf(label, sizeof(label), "-- FPS");
    } else if (now - since >= 1000000) {
        const uint32_t game = kh_gx3d_serial() - serial0, mixes = kh_gpu3d_mixes - mixes0;
        const uint32_t shown = game + mixes > 60 ? 60 : game + mixes;
        snprintf(label, sizeof(label), "%u FPS (jogo %u)", (unsigned)shown, (unsigned)game);
        since = now;
        serial0 = kh_gx3d_serial();
        mixes0 = kh_gpu3d_mixes;
    }
    return label;
}

/* Diagnosis dump of the displayed frame's 2D side: both screens as composed (alpha = the
 * gpu2d.h code per pixel), engine A's layers one by one, and the display registers. */
static void dump_2d(int a_on_top)
{
    static const char dir[] = "ux0:data/khdays/dump";
    static uint32_t layer[5][256 * 192];
    uint32_t *bg[4] = { layer[0], layer[1], layer[2], layer[3] };
    char path[96];
    FILE *f;
    int i, e;

    sceIoMkdir(dir, 0777);
    kh_gpu3d_dump_tga("ux0:data/khdays/dump/screen_a.tga", a_on_top ? s_top : s_bottom, 256, 192);
    kh_gpu3d_dump_tga("ux0:data/khdays/dump/screen_b.tga", a_on_top ? s_bottom : s_top, 256, 192);
    for (e = 0; e < 2; e++) {
        kh_gpu2d_dump_layers(e, bg, layer[4]);
        for (i = 0; i < 5; i++) {
            snprintf(path, sizeof(path), "%s/%c_%s%d.tga", dir, e ? 'b' : 'a', i < 4 ? "bg" : "obj",
                     i < 4 ? i : 0);
            kh_gpu3d_dump_tga(path, layer[i], 256, 192);
        }
    }
    f = fopen("ux0:data/khdays/dump/registers.txt", "w");
    if (f) {
        for (e = 0; e < 2; e++) {
            const uint32_t base = e ? 0x04001000u : 0x04000000u;
            fprintf(f, "engine %c:", e ? 'B' : 'A');
            for (i = 0; i < 0x70; i += 2) {
                if (i % 32 == 0)
                    fprintf(f, "\n  %03x:", i);
                fprintf(f, " %04x", KH_IO16(base + i));
            }
            fprintf(f, "\n");
        }
        fprintf(f, "DISP3DCNT %04x POWCNT1 %04x VRAMCNT %08x %08x\n", KH_IO16(0x04000060),
                KH_IO16(0x04000304), (unsigned)KH_IO32(0x04000240), (unsigned)KH_IO32(0x04000244));
        fprintf(f, "backdrop A %04x B %04x\n", kh_ds_palette[0] | kh_ds_palette[1] << 8,
                kh_ds_palette[0x400] | kh_ds_palette[0x401] << 8);
        {
            /* every bank: what it is mapped as and how much of it holds data */
            static const uint32_t size[9] = { 0x20000, 0x20000, 0x20000, 0x20000, 0x10000,
                                              0x4000, 0x4000, 0x8000, 0x4000 };
            int b;
            for (b = 0; b < 9; b++) {
                const uint32_t *w = (const uint32_t *)kh_vram_bank_home(b);
                uint32_t k, nz = 0;
                for (k = 0; k < size[b] / 4; k++)
                    nz += w[k] != 0;
                fprintf(f, "bank %c: cnt %02x, %u%% non-zero\n", 'A' + b, kh_vram_bank_cnt(b),
                        (unsigned)(nz * 100 / (size[b] / 4)));
            }
        }
        fclose(f);
    }
    LOG("display: dumped the 2D layers to %s", dir);
}

/* VBlank at the Vita's own 60 Hz, whatever the rendering costs: the game counts time in
 * VBlanks, so tying them to the display loop slowed the whole game down with every frame
 * that took longer than 16.7 ms to draw. */

static int vblank_thread(SceSize args, void *argp)
{
    (void)args;
    (void)argp;
    for (;;) {
        sceDisplayWaitVblankStart();
        s_vblanks++;
        sample_input();
        /* the port menu holds the game: no VBlank reaches it, so nothing advances */
        if (portmenu_is_open()) {
            s_portmenu_vblanks++;
            continue;
        }
        /* dual 3D: the VBlank brings the next frame's VRAM and sprites (the game's transfers
         * run in its handler), so it waits for the display to have drawn the 2D of the last
         * toggle (25 ms at most); before, a screen was now and then drawn with half of the
         * next frame (0.0.91) */
        if (s_vblanks - s_toggle_vb < 8) {
            const uint64_t until = sceKernelGetProcessTimeWide() + 25000;
            while (s_toggle_drawn != s_toggle_seq && sceKernelGetProcessTimeWide() < until)
                sceKernelDelayThread(100);
        }
        {
            /* fast-forward (L+R+Square): two or three DS VBlanks per Vita frame, spread over
             * it; the game runs as fast as its core allows, the sound keeps its own pace */
            const int n = s_fast_forward ? kh_config.fast_forward : 1;
            int k;
            for (k = 0; k < n; k++) {
                if (k)
                    sceKernelDelayThread(16000 / n);
                kh_hw_vblank_start_us = sceKernelGetProcessTimeWide();
                (*(volatile uint32_t *)KH_SHARED(HW_VBLANK_COUNT_BUF))++;
                if (KH_IO16(0x04000004) & 0x08) /* DISPSTAT: VBlank IRQ enabled */
                    kh_irq_raise(KH_IRQ_VBLANK);
            }
        }
    }
    return 0;
}

static void sample_input(void)
{
    InputState in;
    input_poll(&in);
    if (in.port_menu)
        portmenu_toggle();
    if (in.fast_forward && !portmenu_is_open()) {
        s_fast_forward = !s_fast_forward;
        LOG("input: fast-forward %s", s_fast_forward ? "on" : "off");
    }
    if (portmenu_is_open()) {
        /* the game sees no button and no touch while the menu has them */
        portmenu_input(in.vita_buttons, sceKernelGetProcessTimeWide());
        KH_IO16(0x04000130) = 0x03ff;
        *(volatile uint16_t *)KH_SHARED(HW_BUTTON_XY_BUF) = 0x2c00;
        kh_arm7_touch(0, 0, 0);
        return;
    }
    if (in.swap_screens)
        video_swap_screens();
    if (in.debug_cycle) {
        static const char *const names[KH_GPU3D_DEBUG_MODES] = {
            "normal", "opaque polygons in frame order", "textures re-hashed every frame",
            "texture-coordinate generation off" };
        kh_gpu3d_debug = (kh_gpu3d_debug + 1) % KH_GPU3D_DEBUG_MODES;
        s_debug_shown = s_vblanks;
        LOG("debug: 3D mode %d (%s)", kh_gpu3d_debug, names[kh_gpu3d_debug]);
    }
    if (in.dump_3d) {
        kh_gpu3d_request_dump();
        s_dump_2d = 1;
    }
    if (in.toggle_console)
        s_console = !s_console;
    const int panels = kh_config.single_screen && video_camp_panels_active();
    kh_camp_panel_touch(in.front_touching, in.front_x, in.front_y, panels);
    const uint16_t held = kh_camp_panel_input(in.held, panels);
    KH_IO16(0x04000130) = (uint16_t)(~held & 0x03ff);
    /* X and Y live at bits 10 and 11 of the ARM7's word, active low */
    *(volatile uint16_t *)KH_SHARED(HW_BUTTON_XY_BUF) =
        (uint16_t)((in.extkeys | DS_KEY_X | DS_KEY_Y) & ~(held & (DS_KEY_X | DS_KEY_Y)));
    /* raw ADC units, as the calibration written by boot_state defines them */
    kh_arm7_touch(in.touching, in.touch_x * TP_RAW_PER_X, in.touch_y * TP_RAW_PER_Y);
}

static uint32_t s_last_progress, s_stuck_frames;

/* The registers code busy-waits on, for the watchdog: a loop that calls nothing of the port
 * is usually waiting for one of these to change. */
static void log_wait_registers(void)
{
    LOG("regs: DMA0 %08x DMA1 %08x DMA2 %08x DMA3 %08x", (unsigned)KH_IO32(0x040000b8),
        (unsigned)KH_IO32(0x040000c4), (unsigned)KH_IO32(0x040000d0), (unsigned)KH_IO32(0x040000dc));
    LOG("regs: DISPSTAT %04x VCOUNT %04x GXSTAT %08x IF %08x IPCSYNC %04x IPCFIFOCNT %04x",
        KH_IO16(0x04000004), KH_IO16(0x04000006), (unsigned)KH_IO32(0x04000600),
        (unsigned)KH_IO32(0x04000214), KH_IO16(0x04000180), KH_IO16(0x04000184));
    LOG("regs: ROMCTRL %08x AUXSPICNT %04x EXMEMCNT %04x DIVCNT %04x SQRTCNT %04x",
        (unsigned)KH_IO32(0x040001a4), KH_IO16(0x040001a0), KH_IO16(0x04000204),
        KH_IO16(0x04000280), KH_IO16(0x040002b0));
}

/* The registers that mark the boot's progress, compared once per frame: every change is
 * logged (interrupts switched on, screens configured, VRAM banks mapped). */
static void watch_registers(uint32_t frame)
{
    static const struct {
        const char *name;
        uint32_t addr;
        int size;
    } regs[] = {
        { "IME", 0x04000208, 2 },     { "IE", 0x04000210, 4 },       { "DISPCNT_A", 0x04000000, 4 },
        { "DISPCNT_B", 0x04001000, 4 }, { "POWCNT1", 0x04000304, 2 }, { "VRAMCNT_A-D", 0x04000240, 4 },
        { "VRAMCNT_E-G", 0x04000244, 4 }, { "VRAMCNT_H-I", 0x04000248, 2 },
        { "MASTER_BRIGHT_A", 0x0400006c, 2 }, { "MASTER_BRIGHT_B", 0x0400106c, 2 },
        { "DISPCNT_A_MODE", 0x04000002, 2 },
    };
    static uint32_t last[sizeof(regs) / sizeof(regs[0])];
    static int logged;
    unsigned i;
    for (i = 0; i < sizeof(regs) / sizeof(regs[0]); i++) {
        uint32_t v = regs[i].size == 2 ? KH_IO16(regs[i].addr) : KH_IO32(regs[i].addr);
        if (regs[i].name[0] == 'V' && regs[i].addr == 0x04000244)
            v &= 0x00ffffff; /* 0x04000247 is WRAMCNT */
        if (v == last[i])
            continue;
        if (regs[i].name[0] == 'V' || regs[i].addr == 0x04000002 || logged++ < 400)
            LOGV("reg: f%u %s %0*x -> %0*x", (unsigned)frame, regs[i].name, regs[i].size * 2,
                (unsigned)last[i], regs[i].size * 2, (unsigned)v);
        last[i] = v;
    }
}

/* At most one 3D frame per VBlank, as on the DS, whose geometry engine stalls after a swap
 * until the next VBlank. Some scenes rely on it: the dual-3D cutscenes' loop does not wait for
 * the VBlank itself and swapped two or three times a frame here, half of them empty frames,
 * which flickered (0.0.81: 1252 swaps in 10 s). */
static void swap_wait(void)
{
    static uint32_t last;
    volatile uint32_t *count = (volatile uint32_t *)KH_SHARED(HW_VBLANK_COUNT_BUF);
    const uint64_t give_up = sceKernelGetProcessTimeWide() + 50000;
    while (*count == last && sceKernelGetProcessTimeWide() < give_up)
        sceKernelDelayThread(200);
    last = *count;
    {
        /* the 30 fps pacing: VBlanks between the game's frames (2 at its 30 fps) */
        static uint32_t vb_prev;
        const uint32_t g = s_vblanks - vb_prev;
        vb_prev = s_vblanks;
        s_game_gap[g < 1 ? 0 : g > 3 ? 3 : g]++;
        s_game_frame_vb = s_vblanks;
    }
    {
        /* Game-side hitches in the field: a 3D frame more than 50 ms after the one before it
         * (the game's 30 fps is 33 ms), with the cartridge reads made meanwhile (the reads
         * are the game thread's own: the memory card takes ~6.6 ms a 64 KiB block) */
        static uint64_t prev;
        static uint32_t io0, calls0, wait0, logged, menu0;
        const uint64_t now = sceKernelGetProcessTimeWide();
        uint32_t io, calls, wait;
        rom_totals(&io, &calls, &wait);
        /* not a frame the port menu held back (0.7.2's log: 5.4 s "hitches") */
        const uint32_t menu = s_portmenu_vblanks;
        if (prev && now - prev > 50000 && kh_overlay_loaded(22) && menu == menu0 && logged < 300) {
            logged++;
            LOG("hitch: game frame of %u ms: card %u ms in %u file reads, %u ms waiting for "
                "the read-ahead", (unsigned)((now - prev) / 1000), (unsigned)((io - io0) / 1000),
                (unsigned)(calls - calls0), (unsigned)((wait - wait0) / 1000));
        }
        prev = now;
        io0 = io, calls0 = calls, wait0 = wait, menu0 = menu;
    }
}

static void set_volume(int percent)
{
    snd7_port_volume = (float)percent / 100.0f;
}

void kh_game_run(void)
{
    int i, entries = 0;
    uint32_t frame = 0;
    SceUID th;

    for (i = 0; i < kh_overlay_count; i++)
        entries += kh_overlays[i].entry != NULL;
    LOG("game: %d overlays, %d with an entry", kh_overlay_count, entries);

    boot_state();
    input_init();
    kh_gx3d_swap_wait = swap_wait;
    kh_gpu3d_clock = display_vblanks;
    portmenu_on_scale = kh_gpu3d_set_scale;
    portmenu_on_texture_filter = kh_gpu3d_reload_textures;
    portmenu_on_volume = set_volume;
    set_volume(kh_config.volume);

    /* the display keeps core 0 whatever the game does; the game runs on core 1 */
    sceKernelChangeThreadCpuAffinityMask(sceKernelGetThreadId(), SCE_KERNEL_CPU_MASK_USER_0);
    sceKernelChangeThreadPriority(0, KH_DISPLAY_PRIORITY);
    threadstat_add("display", sceKernelGetThreadId());
    th = sceKernelCreateThread("kh_game", game_thread, KH_COMPUTE_PRIORITY, GAME_STACK_SIZE, 0,
                               KH_GAME_CPU_MASK, NULL);
    if (th < 0) {
        LOG("game: create thread failed %08x", th);
        return;
    }
    threadstat_add("game", th);
    sceKernelStartThread(th, 0, NULL);
    th = sceKernelCreateThread("kh_vblank", vblank_thread, 0x10000100 - 30, 0x4000, 0,
                               SCE_KERNEL_CPU_MASK_USER_2, NULL);
    if (th >= 0) {
        threadstat_add("vblank", th);
        sceKernelStartThread(th, 0, NULL);
    }
    th = sceKernelCreateThread("kh_power", power_thread, 0x10000100 - 20, 0x4000, 0,
                               SCE_KERNEL_CPU_MASK_USER_2, NULL);
    if (th >= 0)
        sceKernelStartThread(th, 0, NULL);
    th = sceKernelCreateThread("kh_monitor", stall_monitor, 0x10000100 - 20, 0x4000, 0,
                               SCE_KERNEL_CPU_MASK_USER_2, NULL);
    if (th >= 0)
        sceKernelStartThread(th, 0, NULL);

    for (;;) {
        char status[96];
        uint32_t progress;

        s_stage = "movie";
        kh_hd_movie_service();
        s_stage = "input";
        watch_registers(frame);
        s_stage = "save";
        kh_backup_tick();

        snprintf(status, sizeof(status),
                 "f%u irq%u pre%u sw%u IE%08x IME%d DISP%08x",
                 (unsigned)frame, (unsigned)kh_cpu_irqs_delivered, (unsigned)kh_cpu_preempted,
                 (unsigned)kh_cpu_switches, (unsigned)KH_IO32(0x04000210),
                 KH_IO16(0x04000208) & 1, (unsigned)KH_IO32(0x04000000));
        if (portmenu_is_open()) {
            video_set_overlay(portmenu_render());
        } else if (s_vblanks - s_debug_shown < 180) {
            /* a debug mode change: the console for 3 s, its top line naming the mode */
            snprintf(status, sizeof(status), "3D DEBUG MODE %d", kh_gpu3d_debug);
            video_set_overlay(console_render(status));
        } else {
            static char label[48];
            label[0] = 0;
            if (kh_config.show_fps)
                snprintf(label, sizeof(label), "%s", fps_label());
            if (s_fast_forward)
                snprintf(label + strlen(label), sizeof(label) - strlen(label), "%s>> %dx",
                         label[0] ? "  " : "", kh_config.fast_forward);
            video_set_overlay(s_console ? console_render(status)
                              : label[0] ? portmenu_render_fps(label) : NULL);
        }
        present(); /* waits for the Vita's VBlank */

        /* watchdog: the game side has done nothing observable for 5 s. Interrupts do not
         * count: VBlanks keep arriving while every NitroSDK thread is stuck (0.0.18: the main
         * thread asleep in OS_WaitIrq); a running frame loop switches threads every frame. */
        progress = kh_cpu_switches + kh_card_reads;
        if (progress != s_last_progress || portmenu_is_open()) {
            s_last_progress = progress;
            s_stuck_frames = 0;
        } else if (++s_stuck_frames == 300) {
            LOG("watchdog: no progress for 5 s (%s)", status);
            kh_cpu_log_state();
            log_wait_registers();
            kh_cpu_log_owner_stack();
            kh_probe_arm();
            log_flush();
        }
        if (s_stuck_frames > 300) {
            if (kh_probe_report()) {
                log_flush();
            } else if (s_stuck_frames == 420) {
                LOG("probe: no port call from the running thread in 2 s: it spins on memory "
                    "(see the registers above)");
                log_flush();
            }
        }
        if ((++frame % 600) == 0) {
            KhGx3dStats gs;
            {
                uint64_t now = sceKernelGetProcessTimeWide();
                static uint32_t vb_last;
                LOG("game: %s 2d avg %uus max %uus, %u vblanks, %u.%u fps", status,
                    (unsigned)(s_render_total / 600), (unsigned)s_render_max,
                    (unsigned)(s_vblanks - vb_last),
                    (unsigned)(6000000000ull / (now - s_window_start)) / 10,
                    (unsigned)(6000000000ull / (now - s_window_start)) % 10);
                {
                    /* the game core's load (time not idle in OS_Halt), and the colour effects
                     * of both engines: a screen that turns dark or bright shows here */
                    static uint64_t halt_last;
                    const uint64_t halt = kh_cpu_halt_us;
                    const uint64_t idle = (halt - halt_last) * 1000 / (now - s_window_start + 1);
                    const unsigned busy = idle >= 1000 ? 0 : 1000 - (unsigned)idle;
                    halt_last = halt;
                    LOG("display: per frame 3d submit %uus, 2d after it %uus, present %uus; 2d "
                        "reused in %u of 600, %u drawn over two frames; game core %u.%u%% busy",
                        (unsigned)(s_t3d_total / 600), (unsigned)(s_join_total / 600),
                        (unsigned)(s_present_total / 600), (unsigned)s_2d_skipped,
                        (unsigned)s_2d_async, busy / 10, busy % 10);
                    s_2d_async = 0;
                    if (s_locked)
                        LOG("display: screen at 30 fps (two VBlanks a swap) in %u of 600 "
                            "display frames", (unsigned)s_locked);
                    if (s_pace_new[0] + s_pace_new[1] + s_pace_new[2] + s_pace_new[3]) {
                        LOG("display: 30 fps pacing: swaps with 0/1/2/3+ new game frames "
                            "%u/%u/%u/%u (0 = the same picture again, %u of them caught up "
                            "next); VBlanks between swaps <2/2/3/4+ %u/%u/%u/%u; VBlanks "
                            "between game frames 0/1/2/3+ %u/%u/%u/%u",
                            (unsigned)s_pace_new[0], (unsigned)s_pace_new[1],
                            (unsigned)s_pace_new[2], (unsigned)s_pace_new[3],
                            (unsigned)s_pace_runs, (unsigned)s_pace_gap[0],
                            (unsigned)s_pace_gap[1], (unsigned)s_pace_gap[2],
                            (unsigned)s_pace_gap[3], (unsigned)s_game_gap[0],
                            (unsigned)s_game_gap[1], (unsigned)s_game_gap[2],
                            (unsigned)s_game_gap[3]);
                    }
                    if (s_pace_waits)
                        LOG("display: 30 fps pacing: waited for the game's frame %u times, "
                            "%u us on average, %u of them in vain (a VBlank)",
                            (unsigned)s_pace_waits, (unsigned)(s_pace_wait_us / s_pace_waits),
                            (unsigned)s_pace_wait_miss);
                    s_pace_waits = s_pace_wait_us = s_pace_wait_miss = 0;
                    memset(s_pace_new, 0, sizeof(s_pace_new));
                    memset(s_pace_gap, 0, sizeof(s_pace_gap));
                    memset(s_game_gap, 0, sizeof(s_game_gap));
                    s_pace_runs = 0;
                    s_locked = 0;
                    if (s_swaps60)
                        LOG("display: 60 fps: %u swaps, %u of them a VBlank late or more: %u with "
                            "over 14 ms of display-thread work, %u with less (the GPU)",
                            (unsigned)s_swaps60, (unsigned)s_late60, (unsigned)s_late60_cpu,
                            (unsigned)(s_late60 - s_late60_cpu));
                    s_swaps60 = s_late60 = s_late60_cpu = 0;
                    if (s_dual_drawn + s_dual_skipped)
                    {
                        /* the scene's own pace: on the DS a toggle at every VBlank (60 a
                         * second), each screen's picture at 30 */
                        const uint64_t span = sceKernelGetProcessTimeWide() - s_window_start + 1;
                        const uint32_t per10 = (uint32_t)((uint64_t)(s_dual_drawn + s_dual_skipped) *
                                                          10000000ull / span);
                        LOG("display: dual 3D: %u toggles drawn, %u bottom-screen ones passed "
                            "over (single screen); %u.%u toggles a second (60 on the DS)",
                            (unsigned)s_dual_drawn, (unsigned)s_dual_skipped,
                            (unsigned)(per10 / 10), (unsigned)(per10 % 10));
                    }
                    s_dual_drawn = s_dual_skipped = 0;
                    if (s_dual_gap[0] + s_dual_gap[1] + s_dual_gap[2] + s_dual_gap[3])
                        LOG("display: dual 3D top-screen swaps %u/%u/%u/%u apart by 1/2/3/4+ "
                            "VBlanks", (unsigned)s_dual_gap[0], (unsigned)s_dual_gap[1],
                            (unsigned)s_dual_gap[2], (unsigned)s_dual_gap[3]);
                    memset(s_dual_gap, 0, sizeof(s_dual_gap));
                    if (s_dual_misbuilt)
                        LOG("display: dual 3D: %u frames built for the other screen",
                            (unsigned)s_dual_misbuilt);
                    s_dual_misbuilt = 0;
                    {
                        uint64_t sc, sw, su;
                        const uint64_t all = threadstat_self_us();
                        video_take_swap_cpu(&sc, &sw, &su);
                        LOG("display: thread cpu per frame %uus: present %uus (uploads %uus, in "
                            "the swap %uus of its %uus), 2d help %uus, the rest (3d, 2d set-up) "
                            "%uus",
                            (unsigned)((all - s_loop_cpu) / 600), (unsigned)(s_present_cpu / 600),
                            (unsigned)(su / 600), (unsigned)(sc / 600), (unsigned)(sw / 600),
                            (unsigned)(s_help_cpu / 600),
                            (unsigned)((all - s_loop_cpu - s_present_cpu - s_help_cpu) / 600));
                        s_loop_cpu = all;
                        {
                            uint64_t sg[VIDEO_SEGMENTS];
                            video_take_segments(sg);
                            LOG("display: present per frame: capture %uus, clear %uus, screens "
                                "%uus, overlay %uus, swap %uus", (unsigned)(sg[0] / 600),
                                (unsigned)(sg[1] / 600), (unsigned)(sg[2] / 600),
                                (unsigned)(sg[3] / 600), (unsigned)(sg[4] / 600));
                        }
                        s_present_cpu = s_help_cpu = 0;
                    }
                    {
                        uint32_t ga, gm;
                        video_take_gpu_probe(&ga, &gm);
                        LOG("display: gpu time of one frame drawn alone (1 a second): avg %uus, "
                            "worst %uus", (unsigned)ga, (unsigned)gm);
                    }
                    const uint32_t na = s_2d_engine_n[0], nb = s_2d_engine_n[1];
                    LOG("display: 2d cpu per frame drawn: engine A %uus in %u frames, B %uus in %u",
                        (unsigned)(na ? s_2d_engine_us[0] / na : 0),
                        (unsigned)na, (unsigned)(nb ? s_2d_engine_us[1] / nb : 0), (unsigned)nb);
                    s_2d_engine_us[0] = s_2d_engine_us[1] = s_2d_engine_us[2] = 0;
                    memset(s_2d_engine_n, 0, sizeof(s_2d_engine_n));
                    if (kh_gpu2d_profiling) {
                        uint32_t us[2][3], spr[2][3];
                        int k;
                        kh_gpu2d_take_profile(us, spr);
                        for (k = 0; k < 2; k++) {
                            const uint32_t n = (k ? nb : na) ? (k ? nb : na) : 1;
                            LOG("display: 2d %c per frame drawn: BGs %uus, sprites %uus, the "
                                "rest (layers, effects, output) %uus; sprite lines %u tiles, %u "
                                "bitmap, %u affine", "AB"[k],
                                (unsigned)(us[k][0] / n), (unsigned)(us[k][1] / n),
                                (unsigned)((us[k][2] - us[k][0] - us[k][1]) / n),
                                (unsigned)(spr[k][0] / n), (unsigned)(spr[k][1] / n),
                                (unsigned)(spr[k][2] / n));
                        }
                    }
                    LOG("display: worst frame: textures %uus, 3d submit %uus, 2d after it %uus, "
                        "present %uus", (unsigned)s_prep_max, (unsigned)s_t3d_max,
                        (unsigned)s_join_max, (unsigned)s_present_max);
                    s_prep_max = s_t3d_max = s_join_max = s_present_max = 0;
                    LOG("display: effects A %04x/%02x mb %04x, B %04x/%02x mb %04x, 3D %04x; "
                        "%u captures (DISPCAPCNT %08x)",
                        KH_IO16(0x04000050), KH_IO16(0x04000054) & 31, KH_IO16(0x0400006c),
                        KH_IO16(0x04001050), KH_IO16(0x04001054) & 31, KH_IO16(0x0400106c),
                        KH_IO16(0x04000060), (unsigned)kh_capture_take_count(),
                        (unsigned)KH_IO32(0x04000064));
                }
                s_2d_skipped = 0;
                s_t3d_total = s_join_total = s_present_total = 0;
                s_window_start = now;
                vb_last = s_vblanks;
                s_render_total = 0;
                s_render_max = 0;
            }
            kh_gx3d_take_stats(&gs);
            threadstat_log();
            video_log_memory();
            {
                /* the movie player's loop (Ov024_MobiClip_UpdatePlayback) and its waits */
                extern volatile unsigned int kh_mobiclip_passes;
                static uint32_t last[5];
                const uint32_t passes = kh_mobiclip_passes;
                uint32_t w[4];
                int k;
                for (k = 0; k < 4; k++)
                    w[k] = kh_cpu_wait_stats[k] - last[k + 1], last[k + 1] = kh_cpu_wait_stats[k];
                if (passes != last[0])
                    LOG("movie: %u passes of the player's loop, %u with nothing to do: %u slept, "
                        "%u back at once (%u an interrupt, %u a reschedule)",
                        (unsigned)(passes - last[0]), (unsigned)w[0], (unsigned)w[1],
                        (unsigned)(w[2] + w[3]), (unsigned)w[2], (unsigned)w[3]);
                last[0] = passes;
            }
            {
                KhGpu3dStats rs;
                kh_gpu3d_take_stats(&rs);
                if (rs.interpolated)
                    LOG("gpu3d: 10 s: %u frames shown in between (60 fps)",
                        (unsigned)rs.interpolated);
                {
                    const uint32_t *m = rs.mix_reason;
                    if (m[0] + m[1] + m[2] + m[3] + m[4] + m[5] + m[6] + m[7])
                        LOG("gpu3d: 10 s: new frames mixed %u; not: dual 3D %u, previous shown "
                            "once %u, previous still due %u, none before %u, 3D settings %u, "
                            "nothing paired %u, camera cut %u; vertices paired %u%%",
                            (unsigned)m[0], (unsigned)m[1], (unsigned)m[2], (unsigned)m[3],
                            (unsigned)m[4], (unsigned)m[5], (unsigned)m[6], (unsigned)m[7],
                            (unsigned)(rs.mix_vertices ? (uint64_t)rs.mix_paired * 100 /
                                                             rs.mix_vertices : 0));
                    if (m[0])
                        LOG("gpu3d: 10 s: of the paired vertices %u in models whose texture "
                            "coordinates moved; %u runs left unmixed, a nearer one took their "
                            "pair; %u particle vertices not mixed (a jump)",
                            (unsigned)rs.mix_uv_moved, (unsigned)rs.mix_runs_lost,
                            (unsigned)rs.mix_snapped);
                }
                if (rs.fresh + rs.replays) {
                    const uint32_t nf = rs.fresh ? rs.fresh : 1, nr = rs.replays ? rs.replays : 1;
                    LOG("gpu3d: 10 s: draws %u with polygons (%u polys, %u vertices, %u batches "
                        "each): clear %uus, vertex upload %uus, polygons and draws %uus, end %uus; "
                        "%u replays: clear %uus, upload %uus, draws %uus, end %uus",
                        (unsigned)rs.fresh, (unsigned)(rs.polys / nf), (unsigned)(rs.verts / nf),
                        (unsigned)(rs.fresh_batches / nf), (unsigned)(rs.setup_us[0] / nf),
                        (unsigned)(rs.upload_us3[0] / nf), (unsigned)(rs.body_us[0] / nf),
                        (unsigned)(rs.end_us[0] / nf), (unsigned)rs.replays,
                        (unsigned)(rs.setup_us[1] / nr), (unsigned)(rs.upload_us3[1] / nr),
                        (unsigned)(rs.body_us[1] / nr), (unsigned)(rs.end_us[1] / nr));
                    LOG("gpu3d: 10 s: 60 fps mix: pairing %uus per new frame (%u), mixing %uus "
                        "per in-between draw (%u)",
                        (unsigned)(rs.pairs ? rs.pair_us / rs.pairs : 0), (unsigned)rs.pairs,
                        (unsigned)(rs.mixats ? rs.mixat_us / rs.mixats : 0), (unsigned)rs.mixats);
                }
                if (rs.textures_decoded)
                    LOG("gpu3d: 10 s: %u textures decoded (%u live), %u ms decoding in parallel, "
                        "at most %u in one frame", (unsigned)rs.textures_decoded,
                        (unsigned)rs.textures_live, (unsigned)(rs.prepare_us / 1000),
                        (unsigned)rs.burst_max);
                if (rs.hashed)
                    LOG("gpu3d: 10 s: textures checked %u in %u ms, decoded in %u ms, uploaded in "
                        "%u ms; worst frame: %u checked in %u us, %u decoded in %u us, uploaded "
                        "in %u us", (unsigned)rs.hashed, (unsigned)(rs.hash_us / 1000),
                        (unsigned)(rs.decode_us / 1000), (unsigned)(rs.upload_us / 1000),
                        (unsigned)rs.worst_hashed, (unsigned)rs.worst_hash_us,
                        (unsigned)rs.worst_decoded, (unsigned)rs.worst_decode_us,
                        (unsigned)rs.worst_upload_us);
                if (kh_log_verbose && (rs.batches || rs.textures_decoded)) {
                    LOG("gpu3d: 10 s: %u us drawing, %u batches, %u textures decoded (%u live), "
                        "%u polys skipped", (unsigned)rs.render_us, (unsigned)rs.batches,
                        (unsigned)rs.textures_decoded, (unsigned)rs.textures_live,
                        (unsigned)rs.skipped);
                    LOG("gpu3d: textures by format %u/%u/%u/%u/%u/%u/%u (A3I5 4c 16c 256c 4x4 "
                        "A5I3 direct), %u from empty VRAM; slots tex %x pltt %02x; VRAMCNT "
                        "ahead of the applied banks %u times",
                        (unsigned)rs.fmt[1], (unsigned)rs.fmt[2], (unsigned)rs.fmt[3],
                        (unsigned)rs.fmt[4], (unsigned)rs.fmt[5], (unsigned)rs.fmt[6],
                        (unsigned)rs.fmt[7], (unsigned)rs.empty_src, rs.slots & 15,
                        (rs.slots >> 8) & 63, (unsigned)kh_tex_stale_vramcnt());
                    LOG("gpu3d: polygons by mode %u/%u/%u/%u (modulate decal toon shadow), "
                        "DISP3DCNT %04x", (unsigned)rs.modes[0], (unsigned)rs.modes[1],
                        (unsigned)rs.modes[2], (unsigned)rs.modes[3], (unsigned)rs.disp3dcnt);
                    LOG("gpu3d: textured polygons by texgen %u/%u/%u/%u (none texcoord normal "
                        "vertex), %u with one s,t at every vertex; %u of %u wanting a texture drawn "
                        "without; %u depth-equal", (unsigned)rs.texgen[0],
                        (unsigned)rs.texgen[1], (unsigned)rs.texgen[2], (unsigned)rs.texgen[3],
                        (unsigned)rs.flat_st, (unsigned)rs.tex_none, (unsigned)rs.tex_wanted,
                        (unsigned)rs.depth_equal);
                }
            }
            {
                RomStats rs2;
                rom_take_stats(&rs2);
                if (rs2.reads)
                    LOG("rom: 10 s: %u reads, %u from the cache, %u file reads in %u ms; read "
                        "ahead %u in %u ms, %u of them used, %u ms waited for them",
                        (unsigned)rs2.reads, (unsigned)rs2.hits, (unsigned)rs2.io_calls,
                        (unsigned)(rs2.io_us / 1000), (unsigned)rs2.ahead_calls,
                        (unsigned)(rs2.ahead_us / 1000), (unsigned)rs2.ahead_hits,
                        (unsigned)(rs2.wait_us / 1000));
            }
            {
                Snd7Stats ss;
                uint32_t out_run, out_wall;
                snd7_take_stats(&ss);
                audio_out_take_stats(&out_run, &out_wall);
                /* the audio thread's time by step (its run time is the cpu line's "audio") */
                if (ss.renders)
                    LOG("audio: 10 s: render %u ms (driver frames %u, mixing %u, limiter %u), "
                        "%u channels mixed on average; in sceAudioOutOutput %u ms run of %u ms",
                        (unsigned)((ss.frame_us + ss.mix_us + ss.out_us) / 1000),
                        (unsigned)(ss.frame_us / 1000), (unsigned)(ss.mix_us / 1000),
                        (unsigned)(ss.out_us / 1000),
                        (unsigned)(ss.samples ? ss.channel_samples / ss.samples : 0),
                        (unsigned)(out_run / 1000), (unsigned)(out_wall / 1000));
                if (ss.lists)
                    LOGV("snd: 10 s: %u command lists (%u commands), %u sequences started, %u notes, "
                        "%u alarms, %u unknown commands, %u unknown sequence ops", (unsigned)ss.lists,
                        (unsigned)ss.commands, (unsigned)ss.seq_starts, (unsigned)ss.notes,
                        (unsigned)ss.alarms, (unsigned)ss.unknown_cmd, (unsigned)ss.unknown_seq);
                if (ss.alarm_resyncs)
                    LOG("snd: 10 s: %u alarms so far behind they started again",
                        (unsigned)ss.alarm_resyncs);
            }
            if (gs.commands)
                LOGV("gx3d: 10 s: %u swaps, %u cmds, %u polys (%u culled), %u verts, %u unknown, "
                    "%u over RAM", (unsigned)gs.frames, (unsigned)gs.commands, (unsigned)gs.polygons,
                    (unsigned)gs.culled, (unsigned)gs.vertices, (unsigned)gs.unknown,
                    (unsigned)gs.overflows);
            log_flush();
        }
    }
}
