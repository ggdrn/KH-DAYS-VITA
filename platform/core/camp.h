#ifndef KH_CAMP_H
#define KH_CAMP_H

#include <stdint.h>

#define CAMP_OPTIONS 7
#define CAMP_FIELDS 21
#define CAMP_ABILITY_ROWS 8
#define CAMP_SAVE_SLOTS 3

enum { CAMP_GRID_X = 440, CAMP_GRID_Y = 79, CAMP_GRID_W = 496, CAMP_GRID_H = 372 };

enum { CAMP_HUB, CAMP_PANELS, CAMP_SAVE, CAMP_LOAD, CAMP_NEWGAME };
#define CAMP_DIFFICULTIES 3

/* Button icons inside the menus' text: private-use codes the Vita font draws as a filled
 * circle with the symbol cut out, as the game's own font draws its A/B/X/Y icons. */
enum {
    CAMP_ICON_CROSS = 0xf000, CAMP_ICON_CIRCLE, CAMP_ICON_TRIANGLE, CAMP_ICON_SQUARE,
    CAMP_ICON_A, CAMP_ICON_B, CAMP_ICON_X, CAMP_ICON_Y, CAMP_ICON_END,
};

typedef struct {
    uint16_t name[64], detail[32];
    unsigned kind, linked;
} KhCampAbility;

typedef struct {
    unsigned day, level, munny, difficulty, seconds, crown, face;
    int state;
} KhCampSlot;

typedef struct {
    int page;
    int story, language, selected, submenu, question, yes, day, difficulty, character;
    unsigned locked, available;
    unsigned munny, hearts;
    uint32_t field[CAMP_FIELDS][2];
    uint16_t status[21][32], name[32];
    uint16_t description[160], notice[96];
    int abilities_focus, abilities_top, abilities_active, abilities_count;
    KhCampAbility abilities[CAMP_ABILITY_ROWS];
    uint16_t ability_help[160]; /* the selected ability's description, while the list has focus */
    int guest, busy;
    KhCampSlot slots[CAMP_SAVE_SLOTS];
    /* New Game (CAMP_NEWGAME): the game's own text for the difficulty choice. `selected` is
     * the difficulty, `question` the confirmation, `yes` its choice, `busy` the game starting. */
    uint16_t heading[32], prompt[64], mode_name[CAMP_DIFFICULTIES][32];
    uint16_t mode_help[CAMP_DIFFICULTIES][128], answer[2][16];
} KhCampView;

/* The game owns the pages and handles input. The display reads their current state. */
int kh_camp_read(KhCampView *view);
uint16_t kh_camp_panel_input(uint16_t held, int active);
void kh_camp_panel_touch(int touching, int px, int py, int active);
int kh_camp_portrait(int character, uint32_t out[48 * 48]);
int kh_camp_token(int crown, uint32_t out[16 * 16]);
int camp_font_ready(void);
/* The menus' icon for the game's A, B, X or Y (0..3): config button_icons' style; 0 when
 * the Vita button behind it has no icon (L, R, START, SELECT). */
uint16_t camp_button_icon(int ds);
/* Panels' ability list at Vita pixel (px, py): the visible row (0..7), or CAMP_HIT_ABOVE /
 * CAMP_HIT_BELOW beside the rows (in the list's column), CAMP_HIT_NONE elsewhere. *inside
 * tells whether the point is on the list's frame itself. */
enum { CAMP_HIT_NONE = -1, CAMP_HIT_ABOVE = -2, CAMP_HIT_BELOW = -3 };
int camp_ability_hit(int focus, int px, int py, int *inside);
void camp_draw(const KhCampView *view, unsigned model, float scroll, uint16_t brightness);
void camp_draw_panels(const KhCampView *view, uint16_t brightness);
void camp_draw_save(const KhCampView *view, uint16_t brightness);
void camp_draw_newgame(const KhCampView *view, uint16_t brightness);

#endif
