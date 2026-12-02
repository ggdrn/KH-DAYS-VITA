#include "camp.h"
#include "config.h"
#include "input.h"
#include "log.h"

#include <psp2/ctrl.h>
#include "nitro/overlay.h"

#include <string.h>

extern volatile int data_ov008_02090f0c[2], data_ov025_020b574c[2];
extern volatile uintptr_t data_ov008_02090f04[2], data_ov025_020b5744[2];
extern volatile uintptr_t data_ov008_02090f24, gGameState;
extern int kh_is_game_heap(unsigned long address, unsigned long size);
extern int Ov008_GetLocalPlayerIndex(void);
extern int Ov025_GetLocalPlayerCharacter(int slot);
extern int Ov008_IsSessionReady(void);
extern int GameState_GetField(int offset, int bits);
extern int GameState_IsFlagSet(int flag);
extern int GetLanguage(void);

static const int story_entries[] = {1, 2, 3, 4, 5, 6, 9};
static const int story_help[] = {9, 10, 12, 15, 11, 16, 17};
static const int submenu_help[] = {18, 19, 13, 14};

typedef struct {
    uintptr_t panel;
    unsigned present;
    unsigned value[CAMP_FIELDS][2];
} CampFields;

static CampFields fields[2];
static volatile unsigned publishing;

static unsigned word(uintptr_t at)
{
    return *(const volatile uint32_t *)at;
}

static unsigned half(uintptr_t at)
{
    return *(const volatile uint16_t *)at;
}

static unsigned byte(uintptr_t at)
{
    return *(const volatile uint8_t *)at;
}

/* The game's A/B/X/Y icon (0..3) in its text; the DS's letter when the Vita button has none. */
static uint16_t button_icon(int ds)
{
    const uint16_t icon = camp_button_icon(ds);
    return icon ? icon : (uint16_t)(CAMP_ICON_A + ds);
}

/* The native glyph codes of a text as the Vita font draws them: `bytes` of UTF-16 at p. */
static void copy_chars(uintptr_t p, unsigned bytes, uint16_t *dst, int capacity)
{
    int n = 0;
    for (unsigned k = 0; k + 1 < bytes && n + 1 < capacity; k += 2) {
        const unsigned c = half(p + k);
        if (!c)
            break;
        if (c == 0x3336) { /* the START label spans three DS glyphs */
            if (n + 5 < capacity) {
                static const uint16_t start[] = {'S', 'T', 'A', 'R', 'T'};
                memcpy(dst + n, start, sizeof(start));
                n += 5;
            }
            k += 4;
        } else if (c == 0x3349 || c == 0x3314 || c == 0x3322 || c == 0x334d) {
            /* the European fonts' A, B, X and Y icons */
            dst[n++] = button_icon(c == 0x3349 ? 0 : c == 0x3314 ? 1 : c == 0x3322 ? 2 : 3);
        } else if (c >= 0xe000 && c <= 0xe003) {
            dst[n++] = button_icon(c - 0xe000); /* the same icons in the "all" fonts */
        } else if (c == 10 || (c >= 32 && c < 0xe000))
            dst[n++] = (uint16_t)c;
    }
    dst[n] = 0;
}

static void record_field(int story, const void *panel, int field, const unsigned *value, int animate)
{
    const uintptr_t addr = (uintptr_t)panel;
    const volatile int *pages = story ? data_ov025_020b574c : data_ov008_02090f0c;
    const unsigned displayed = (1u << 2) | (1u << 3) | (1u << 5) | (1u << 6) |
                               (1u << 7) | (1u << 9) | (0x1fu << 11) | (7u << 17);
    if (pages[1] != 0 || field < 0 || field >= CAMP_FIELDS || !(displayed & (1u << field)) || !value)
        return;
    unsigned a = value[0], b = 0;
    switch (field) {
    case 7: case 9: case 11: case 13: {
        static const int offset[] = {[7] = 0, [9] = 2, [11] = 4, [13] = 6};
        if (animate)
            a += (int16_t)half(addr + 0x1e0 + offset[field]);
        const int cap = field == 13 ? 255 : 999;
        if ((int)a > cap)
            a = cap;
        break;
    }
    case 12:
        if (animate)
            a += word(addr + 0x1dc);
        a = (int)a > 0x64000 ? 100 : (int)a >> 12;
        break;
    case 0x11:
        b = value[1];
        if (gGameState && byte(gGameState + 0x811) + 15 > 120)
            b = 120;
        break;
    case 0x12:
        b = value[1];
        break;
    }
    CampFields *f = &fields[story];
    __atomic_add_fetch(&publishing, 1, __ATOMIC_SEQ_CST);
    if (__atomic_load_n(&f->panel, __ATOMIC_RELAXED) != addr) {
        __atomic_store_n(&f->panel, addr, __ATOMIC_RELAXED);
        __atomic_store_n(&f->present, 0, __ATOMIC_RELAXED);
    }
    __atomic_store_n(&f->value[field][0], a, __ATOMIC_RELAXED);
    __atomic_store_n(&f->value[field][1], b, __ATOMIC_RELAXED);
    __atomic_or_fetch(&f->present, 1u << field, __ATOMIC_RELAXED);
    __atomic_add_fetch(&publishing, 1, __ATOMIC_SEQ_CST);
}

/* The ability list's description: ScrollMenuMoveTo draws the selected entry's text as
 * the status panel's field 0 (DrawPageBElement), the game thread alone. */
static int describing = -1;
static uint16_t description_draft[160];

static void record_description(int story, int field, const unsigned *value)
{
    if (field != 0 || describing != story || !value)
        return;
    const uintptr_t text = value[0];
    unsigned bytes = 0;
    while (bytes < 1024 && kh_is_game_heap(text + bytes, 2) && half(text + bytes))
        bytes += 2;
    copy_chars(text, bytes + 2, description_draft, 160);
}

#define STATUS_HOOK(NAME, STORY) \
    extern void __real_##NAME(void *, int, unsigned, int, unsigned *, int); \
    void __wrap_##NAME(void *p, int field, unsigned delta, int style, unsigned *v, int animate) \
    { \
        record_description(STORY, field, v); \
        record_field(STORY, p, field, v, animate); \
        __real_##NAME(p, field, delta, style, v, animate); \
    }
STATUS_HOOK(Ov008_DrawStatusField, 0)
STATUS_HOOK(Ov025_DrawStatusField, 1)

static void reset_fields(int story)
{
    __atomic_add_fetch(&publishing, 1, __ATOMIC_SEQ_CST);
    __atomic_store_n(&fields[story].present, 0, __ATOMIC_RELAXED);
    __atomic_add_fetch(&publishing, 1, __ATOMIC_SEQ_CST);
}

#define STATUS_INIT(NAME, STORY) \
    extern void __real_##NAME(void *); \
    void __wrap_##NAME(void *p) \
    { \
        reset_fields(STORY); \
        __real_##NAME(p); \
    }
STATUS_INIT(Ov008_DrawStatusPage, 0)
STATUS_INIT(Ov025_DrawStatusPage, 1)

/* Each native text record starts with its length, including the header. */
static void copy_text(uintptr_t table, int id, uint16_t *dst, int capacity)
{
    if (id < 0 || (unsigned)id >= word(table + 4))
        return;
    uintptr_t p = word(table + 8);
    for (int i = 0; i <= id; ++i) {
        if (!kh_is_game_heap(p, 4))
            return;
        const unsigned len = word(p);
        if (len < 4 || len > 4096 || !kh_is_game_heap(p, len))
            return;
        if (i == id) {
            copy_chars(p + 4, len - 4, dst, capacity);
            return;
        }
        p += len;
    }
}

static unsigned read_locks(uintptr_t context, int story, int submenu)
{
    const uintptr_t list = context + 0x4a38;
    const unsigned count = half(list + 8), link = half(list + 10);
    unsigned result = 0;
    uintptr_t p = word(list);
    if (link > 0x100)
        return 0;
    for (unsigned n = 0; n < count && n < 128 && kh_is_game_heap(p, 0x108); ++n) {
        const int id = (int)word(p + 0x0c);
        if (byte(p + 0x84) & 1u) {
            for (int row = 0; row < (submenu ? 2 : CAMP_OPTIONS); ++row) {
                const int option = !story ? 101 + row : submenu ? 10 + (submenu - 1) * 2 + row
                                                                : story_entries[row];
                if (id == option)
                    result |= 1u << row;
            }
        }
        p = word(p + link + 4);
    }
    return result;
}

static void read_status(KhCampView *view, int story, uintptr_t status)
{
    int character = -1;
    view->story = story;
    view->language = GetLanguage();
    view->munny = word(gGameState + 8);
    view->hearts = word(gGameState + 12);
    if (story) {
        character = Ov025_GetLocalPlayerCharacter(0);
        if (character <= 0 || character >= 19)
            character = 12;
        view->day = GameState_GetField(0, 9);
        view->difficulty = GameState_GetField(0x40a, 2);
    } else {
        const int self = Ov008_GetLocalPlayerIndex() & 0xff;
        const uintptr_t session = data_ov008_02090f24;
        if (self < 4 && kh_is_game_heap(session, 0x4c4))
            character = byte(session + 0x4ac + self * 6 + 2);
    }
    for (int i = 0; i < 21; i++)
        copy_text(status + 0x58, i, view->status[i], 32);
    view->character = character;
    if (character >= 0 && character < 19)
        copy_text(status + 0x58, 21 + character, view->name, 32);

    const unsigned before = __atomic_load_n(&publishing, __ATOMIC_ACQUIRE);
    const CampFields *f = &fields[story];
    if (!(before & 1u) && __atomic_load_n(&f->panel, __ATOMIC_RELAXED) == status) {
        view->available = __atomic_load_n(&f->present, __ATOMIC_RELAXED);
        for (int i = 0; i < CAMP_FIELDS; ++i)
            for (int j = 0; j < 2; ++j)
                view->field[i][j] = __atomic_load_n(&f->value[i][j], __ATOMIC_RELAXED);
        if (__atomic_load_n(&publishing, __ATOMIC_SEQ_CST) != before)
            view->available = 0;
    }
}

static int read_camp(KhCampView *view, int story, uintptr_t context)
{
    if (!kh_is_game_heap(context, 0x95a4) || !kh_is_game_heap(gGameState, 16))
        return 0;
    const uintptr_t menu = word(context + 0x959c), status = word(context + 0x95a0);
    if (!kh_is_game_heap(menu, 0x5c8) || !kh_is_game_heap(status, 0x64))
        return 0;
    const int entry = (int)word(menu + 0x88);
    int help = -1, notice = -1;
    int selected = -1, submenu = 0;
    const int question = entry == 7 || entry == 8;
    if (question) {
        selected = 6;
        help = 21;
    } else if (story) {
        for (int i = 0; i < CAMP_OPTIONS; ++i)
            if (entry == story_entries[i]) {
                selected = i;
                help = story_help[i];
            }
        if (entry >= 10 && entry <= 13) {
            selected = (entry - 10) % 2;
            submenu = (entry - 10) / 2 + 1;
            help = submenu_help[entry - 10];
        } else if (selected < 0)
            return 0;
    } else if (entry == 9 || (entry >= 101 && entry <= 107)) {
        if (entry != 9)
            selected = entry - 101;
        help = GameState_IsFlagSet(0x200c) && !Ov008_IsSessionReady() ? 32 : half(menu + 0x5c4);
    } else
        return 0;

    memset(view, 0, sizeof(*view));
    view->selected = selected;
    view->submenu = submenu;
    view->question = question;
    view->yes = entry == 7;
    view->locked = selected < 0 ? 0x7f : read_locks(context, story, submenu);
    if (!story) {
        notice = half(menu + 0x5c0);
        if (notice < 22 || notice > 28)
            notice = -1;
    }
    copy_text(menu + 4, help, view->description, 160);
    copy_text(menu + 4, notice, view->notice, 96);
    read_status(view, story, status);
    return 1;
}


/* Use the native X-held abilities navigation while the Vita's abilities
 * pane has focus. B returns focus to the inventory before leaving Panels. */
static int ability_focus;
/* The list as last shown (read_panels) and the row a touch asks for (-1 none). */
static int shown_top, shown_count, shown_active, touch_row = -1;

uint16_t kh_camp_panel_input(uint16_t held, int active)
{
    static int was_x, suppress_b;
    const int x = (held & DS_KEY_X) != 0;
    const int pressed = x && !was_x;
    was_x = x;
    if (!active) {
        suppress_b = 0;
        __atomic_store_n(&ability_focus, 0, __ATOMIC_RELEASE);
        __atomic_store_n(&touch_row, -1, __ATOMIC_RELEASE);
        return held;
    }

    int focus = __atomic_load_n(&ability_focus, __ATOMIC_RELAXED);
    if (focus && (held & DS_KEY_B)) {
        focus = 0;
        suppress_b = 1;
    } else if (pressed) {
        focus = !focus;
    }
    suppress_b = suppress_b && (held & DS_KEY_B);
    if (suppress_b)
        held &= ~DS_KEY_B;
    __atomic_store_n(&ability_focus, focus, __ATOMIC_RELEASE);
    if (!focus)
        __atomic_store_n(&touch_row, -1, __ATOMIC_RELEASE);
    return (held & ~DS_KEY_X) | (focus ? DS_KEY_X : 0);
}

/* A touch on the ability list gives it focus and picks the row under the finger; dragging
 * past the rows keeps scrolling one row at a time. The game moves its own cursor
 * (TickMenuScrollInput below), as with Up/Down. */
void kh_camp_panel_touch(int touching, int px, int py, int active)
{
    static int down, owned, ticks;
    if (!active || !touching) {
        down = 0;
        return;
    }
    const int focus = __atomic_load_n(&ability_focus, __ATOMIC_ACQUIRE);
    int inside;
    const int hit = camp_ability_hit(focus, px, py, &inside);
    const int top = __atomic_load_n(&shown_top, __ATOMIC_ACQUIRE);
    const int count = __atomic_load_n(&shown_count, __ATOMIC_ACQUIRE);
    const int current = __atomic_load_n(&shown_active, __ATOMIC_ACQUIRE);
    int first = 0;
    if (!down) {
        down = 1;
        ticks = 0;
        owned = first = inside;
        if (inside && !focus) {
            /* The list grows once it has focus: this touch only picks the row. */
            __atomic_store_n(&ability_focus, 1, __ATOMIC_RELEASE);
            owned = 0;
        }
    }
    if ((!owned && !first) || count <= 0)
        return;
    int row = -1;
    if (hit >= 0) {
        row = top + hit < count ? top + hit : count - 1;
    } else if (owned && (hit == CAMP_HIT_ABOVE || hit == CAMP_HIT_BELOW) && ++ticks % 6 == 0) {
        row = current + (hit == CAMP_HIT_ABOVE ? -1 : 1);
        if (row < 0 || row >= count)
            row = -1;
    }
    if (row >= 0 && row != current)
        __atomic_store_n(&touch_row, row, __ATOMIC_RELEASE);
}

typedef int (*AbilityFormat)(int, int, void *, int, ...);

extern int Ov008_VariadicMapForward(int, int, void *, int, ...);
extern int Ov025_VariadicMapForward(int, int, void *, int, ...);
extern void Text_FormatUtf16(void *, int, const void *, ...);
extern void *NNS_FndGetNextListObject(void *list, void *object);

static struct {
    unsigned version;
    uintptr_t panel;
    int top, count;
    KhCampAbility rows[CAMP_ABILITY_ROWS];
} ability_window[2];

static void publish_abilities(int story, uintptr_t panel, int top, int count, AbilityFormat format)
{
    KhCampAbility rows[CAMP_ABILITY_ROWS] = {0};
    void *list = (void *)(panel + 0x1cc);
    int i = 0;
    for (const int *node = NNS_FndGetNextListObject(list, NULL); node && i < top + CAMP_ABILITY_ROWS;
         node = NNS_FndGetNextListObject(list, (void *)node)) {
        if (!node[8])
            continue;
        const int row = i++ - top;
        if (row < 0)
            continue;
        KhCampAbility *item = &rows[row];
        item->kind = node[2];
        item->linked = node[6] != 0;
        if (node[3] >= 0) {
            format(panel + 0x58, 0x37, item->name, 64, node[5], node[3]);
        } else {
            const uintptr_t text = (uint32_t)node[5];
            for (int k = 0; k < 63 && kh_is_game_heap(text + 2 * k, 2); ++k) {
                item->name[k] = half(text + 2 * k);
                if (!item->name[k])
                    break;
            }
        }
        item->name[63] = 0;
        if (node[4] > 0) {
            if (node[2] == 3)
                format(panel + 0x58, 0x38, item->detail, 32, node[4]);
            else
                Text_FormatUtf16(item->detail, 32, u"%d", node[4]);
        }
        item->detail[31] = 0;
    }

    __atomic_add_fetch(&ability_window[story].version, 1, __ATOMIC_SEQ_CST);
    __atomic_store_n(&ability_window[story].panel, panel, __ATOMIC_RELAXED);
    __atomic_store_n(&ability_window[story].top, top, __ATOMIC_RELAXED);
    __atomic_store_n(&ability_window[story].count, count, __ATOMIC_RELAXED);
    unsigned char *out = (void *)ability_window[story].rows;
    const unsigned char *in = (const void *)rows;
    for (unsigned j = 0; j < sizeof(rows); ++j)
        __atomic_store_n(out + j, in[j], __ATOMIC_RELAXED);
    __atomic_add_fetch(&ability_window[story].version, 1, __ATOMIC_SEQ_CST);
}

static struct {
    unsigned version;
    uintptr_t panel;
    int row;
    uint16_t text[160];
} ability_help[2];

static void publish_description(int story, uintptr_t panel, int row)
{
    __atomic_add_fetch(&ability_help[story].version, 1, __ATOMIC_SEQ_CST);
    __atomic_store_n(&ability_help[story].panel, panel, __ATOMIC_RELAXED);
    __atomic_store_n(&ability_help[story].row, row, __ATOMIC_RELAXED);
    for (int i = 0; i < 160; ++i)
        __atomic_store_n(&ability_help[story].text[i], description_draft[i], __ATOMIC_RELAXED);
    __atomic_add_fetch(&ability_help[story].version, 1, __ATOMIC_SEQ_CST);
}

extern volatile uint16_t gPadHeld;
extern int PlaySound(int, int);

/* ScrollMenuMoveTo(menu, row, draw, arg): with draw set, the row's description is drawn.
 * TickMenuScrollInput(menu): the list's Up/Down while X is held; a touched row is taken
 * there, in the game's own frame, as Up/Down would be. */
#define LIST_HOOKS(NAME, STORY) \
    extern int __real_##NAME##_ScrollMenuMoveTo(void *, int, int, int); \
    int __wrap_##NAME##_ScrollMenuMoveTo(void *menu, int row, int draw, int arg) \
    { \
        const int was = describing; \
        if (draw) { \
            describing = STORY; \
            description_draft[0] = 0; \
        } \
        const int result = __real_##NAME##_ScrollMenuMoveTo(menu, row, draw, arg); \
        describing = was; \
        if (draw && kh_config.single_screen) \
            publish_description(STORY, (uintptr_t)menu, (int)word((uintptr_t)menu + 0x50)); \
        return result; \
    } \
    extern void __real_##NAME##_TickMenuScrollInput(int); \
    void __wrap_##NAME##_TickMenuScrollInput(int menu) \
    { \
        if ((gPadHeld & DS_KEY_X) && (int)word(menu + 0x44) != 1 && \
            __atomic_load_n(&touch_row, __ATOMIC_ACQUIRE) >= 0) { \
            const int row = __atomic_exchange_n(&touch_row, -1, __ATOMIC_ACQ_REL); \
            if (row >= 0 && row != (int)word(menu + 0x50) && \
                __wrap_##NAME##_ScrollMenuMoveTo((void *)menu, row, 1, 0)) \
                PlaySound(0, 0); \
            *(volatile int *)(menu + 0x10) = 0; \
            return; \
        } \
        __real_##NAME##_TickMenuScrollInput(menu); \
    }
LIST_HOOKS(Ov008, 0)
LIST_HOOKS(Ov025, 1)

#define ABILITIES_HOOK(NAME, STORY) \
    extern int __real_##NAME##_DrawListWindow(int, int, int, int); \
    int __wrap_##NAME##_DrawListWindow(int panel, int top, int draw, int flags) \
    { \
        const int count = __real_##NAME##_DrawListWindow(panel, top, draw, flags); \
        const volatile int *pages = STORY ? data_ov025_020b574c : data_ov008_02090f0c; \
        if (kh_config.single_screen && (pages[0] == 0 || pages[0] == 2) && pages[1] == 0) \
            publish_abilities(STORY, (uint32_t)panel, top < 0 ? 0 : top, count, NAME##_VariadicMapForward); \
        return count; \
    }
ABILITIES_HOOK(Ov008, 0)
ABILITIES_HOOK(Ov025, 1)

static int read_panels(KhCampView *view, int story, uintptr_t context)
{
    if (!kh_is_game_heap(context, 0x95a4) || !kh_is_game_heap(gGameState, 16))
        return 0;
    const uintptr_t menu = word(context + 0x959c), status = word(context + 0x95a0);
    if (!kh_is_game_heap(menu, 0x20a0) || !kh_is_game_heap(status, 0x240) ||
        (int)word(menu) < 6)
        return 0;
    memset(view, 0, sizeof(*view));
    view->page = CAMP_PANELS;
    view->abilities_focus = __atomic_load_n(&ability_focus, __ATOMIC_ACQUIRE);
    read_status(view, story, status);
    view->abilities_active = word(status + 0x50);
    const unsigned version = __atomic_load_n(&ability_window[story].version, __ATOMIC_ACQUIRE);
    if (!(version & 1u) && __atomic_load_n(&ability_window[story].panel, __ATOMIC_RELAXED) == status) {
        view->abilities_count = __atomic_load_n(&ability_window[story].count, __ATOMIC_RELAXED);
        view->abilities_top = __atomic_load_n(&ability_window[story].top, __ATOMIC_RELAXED);
        const unsigned char *in = (const void *)ability_window[story].rows;
        unsigned char *out = (void *)view->abilities;
        for (unsigned i = 0; i < sizeof(view->abilities); ++i)
            out[i] = __atomic_load_n(in + i, __ATOMIC_RELAXED);
        if (__atomic_load_n(&ability_window[story].version, __ATOMIC_SEQ_CST) != version)
            view->abilities_count = 0;
    }
    __atomic_store_n(&shown_top, view->abilities_top, __ATOMIC_RELEASE);
    __atomic_store_n(&shown_count, view->abilities_count, __ATOMIC_RELEASE);
    __atomic_store_n(&shown_active, view->abilities_active, __ATOMIC_RELEASE);

    const unsigned help = __atomic_load_n(&ability_help[story].version, __ATOMIC_ACQUIRE);
    if (view->abilities_focus && !(help & 1u) &&
        __atomic_load_n(&ability_help[story].panel, __ATOMIC_RELAXED) == status &&
        __atomic_load_n(&ability_help[story].row, __ATOMIC_RELAXED) == view->abilities_active) {
        for (int i = 0; i < 160; ++i)
            view->ability_help[i] = __atomic_load_n(&ability_help[story].text[i], __ATOMIC_RELAXED);
        view->ability_help[159] = 0;
        if (__atomic_load_n(&ability_help[story].version, __ATOMIC_SEQ_CST) != help)
            view->ability_help[0] = 0;
    }
    return 1;
}

extern volatile uintptr_t data_ov000_0205ac24;
extern volatile unsigned gSceneCtl[];

static void read_slots(KhCampView *view, uintptr_t first, int loading)
{
    for (int i = 0; i < CAMP_SAVE_SLOTS; ++i) {
        const uintptr_t slot = first + i * (loading ? 0x20 : 0x1c);
        view->slots[i] = (KhCampSlot){
            .state = (int)word(slot + 0x10), .day = half(slot), .level = half(slot + 2),
            .munny = word(slot + 4), .difficulty = word(slot + 8), .seconds = word(slot + 0xc),
            .crown = word(slot + (loading ? 0x18 : 0x14)),
            .face = word(slot + (loading ? 0x1c : 0x18)),
        };
    }
}

static void save_prompt(KhCampView *view, uintptr_t table, int record, int note)
{
    uint16_t prompt[120] = {0};
    copy_text(table, record, prompt, 120);
    int n = 0;
    for (int i = 0; prompt[i] && n < 119; ++i) {
        if (prompt[i] == '%' && (prompt[i + 1] == 'd' || prompt[i + 1] == 'u')) {
            view->description[n++] = '1' + view->selected;
            ++i;
        } else {
            view->description[n++] = prompt[i];
        }
    }
    if (note >= 0) {
        view->description[n++] = '\n';
        copy_text(table, note, view->description + n, 160 - n);
    }
}

static int read_save(KhCampView *view, uintptr_t context)
{
    if (!kh_is_game_heap(context, 0x95a0))
        return 0;
    const uintptr_t menu = word(context + 0x959c);
    if (!kh_is_game_heap(menu, 0x245) || word(menu + 0xc) < 3)
        return 0;
    const unsigned phase = word(menu + 4), selected = word(menu);
    if (phase > 5 || selected >= CAMP_SAVE_SLOTS)
        return 0;
    memset(view, 0, sizeof(*view));
    view->page = CAMP_SAVE;
    view->language = GetLanguage();
    view->selected = selected;
    view->question = phase == 1;
    view->yes = word(menu + 0x64) != 0;
    view->busy = phase >= 2;
    read_slots(view, menu + 0x10, 0);
    view->munny = kh_is_game_heap(gGameState, 16) ? word(gGameState + 8) : 0;
    int record = 1;
    if (phase == 1)
        record = view->slots[selected].state != 0 ? 2 : 3;
    else if (phase >= 2) {
        static const int messages[] = {11, 7, 10, 13};
        record = messages[phase - 2];
        if (phase == 4 && !word(menu + 0x240))
            record = 13;
    }
    save_prompt(view, menu + 0x158, record, -1);
    return 1;
}

static int read_load(KhCampView *view)
{
    if (!kh_overlay_loaded(0) || gSceneCtl[2] != 1)
        return 0;
    const uintptr_t menu = data_ov000_0205ac24;
    if (!kh_is_game_heap(menu, 0x6a4c) || word(menu + 0x4cb8) == 0)
        return 0;
    const unsigned phase = word(menu + 0x4ad0), selected = word(menu + 0x4b08);
    const int guest = byte(menu + 0x4acc) != 0;
    if (phase < 1 || phase > 6 || selected > (guest ? 3u : 2u))
        return 0;
    memset(view, 0, sizeof(*view));
    view->page = CAMP_LOAD;
    view->language = GetLanguage();
    view->selected = selected;
    view->guest = guest;
    view->yes = word(menu + 0x4b70) != 0;
    read_slots(view, menu + 0x4b10, 1);
    if (selected < CAMP_SAVE_SLOTS && view->slots[selected].state == 1)
        view->munny = view->slots[selected].munny;
    int record = -1, note = -1;
    const unsigned error = word(menu + 0x6a48);
    const int second = word(menu + 0x4ad4) != 0;
    if (error & 0xffff) {
        view->busy = 1;
        record = error >> 16 ? 19 : 20;
        note = 21;
    } else if (phase == 3) {
        view->question = 1;
        record = second ? 16 : selected == 3 ? 17 : 3;
        if (!second && selected == 3)
            note = 18;
    } else if (phase == 4) {
        view->busy = 1;
        record = word(menu + 0x4ae0) == 2 ? 10 : 9;
    } else if (phase == 5 && selected < CAMP_SAVE_SLOTS) {
        view->question = 1;
        record = second ? 22 : view->slots[selected].state == 2 ? 14 : 4;
        if (record == 4)
            note = 5;
    } else if (phase == 6) {
        view->busy = 1;
    }
    if (record >= 0)
        save_prompt(view, menu + 0x4cb4, record, note);
    return 1;
}

/* New Game's difficulty choice: the title's sub-scene (Ov000_InitSubScene's context) while the
 * title waits for it (Ov000_WaitSubMenuResult), then the fade that starts the game. Its mode
 * (+0x4bc4): 0/1 fade out/in, 2 the difficulty list, 3 the confirmation, 4 cancelled,
 * 5 starting. +0x20 is the difficulty, +0x24 the confirmation's choice (0 Yes), +0x4bb8 the
 * text record of UI/newgame/ngm_*.s (13 entries). */
extern volatile uintptr_t data_ov000_0205ac28;
extern void Ov000_WaitSubMenuResult(void), Ov000_TickBootFadeTransition(void);

static int read_newgame(KhCampView *view)
{
    static int starting;
    if (!kh_overlay_loaded(0) || gSceneCtl[2] != 1 || !kh_is_game_heap(gSceneCtl[0], 0x24)) {
        starting = 0;
        return 0;
    }
    typedef void (*Update)(void);
    const Update update = (Update)word(gSceneCtl[0] + 0x14);
    const int fading = update == Ov000_TickBootFadeTransition;
    if (update != Ov000_WaitSubMenuResult && !(fading && starting)) {
        starting = 0;
        return 0;
    }
    const uintptr_t context = data_ov000_0205ac28;
    if (!kh_is_game_heap(context, 0x4bcc))
        return 0;
    const unsigned mode = word(context + 0x4bc4), choice = word(context + 0x20);
    const uintptr_t text = context + 0x4bb8;
    if (mode > 5 || choice >= CAMP_DIFFICULTIES || word(text + 4) < 13)
        return 0;
    if (!fading)
        starting = mode == 5;
    memset(view, 0, sizeof(*view));
    view->page = CAMP_NEWGAME;
    view->language = GetLanguage();
    view->selected = choice;
    view->question = mode == 3 || mode == 5;
    view->yes = view->question && word(context + 0x24) == 0;
    view->busy = mode == 5 || fading;
    copy_text(text, 9, view->heading, 32);
    copy_text(text, view->question ? 1 : 0, view->prompt, 64);
    copy_text(text, 8, view->notice, 96);
    if (view->question)
        copy_text(text, 10, view->description, 160);
    for (int i = 0; i < CAMP_DIFFICULTIES; ++i) {
        copy_text(text, 2 + i, view->mode_name[i], 32);
        copy_text(text, 5 + i, view->mode_help[i], 128);
    }
    copy_text(text, 11, view->answer[0], 16);
    copy_text(text, 12, view->answer[1], 16);
    return 1;
}

int kh_camp_read(KhCampView *view)
{
    static int last_panel_overlay = -1, last_status_page, last_ready;
    int panel_overlay = -1;
    if (read_load(view) || read_newgame(view))
        return 1;
    for (int story = 1; story >= 0; --story) {
        const int overlay = story ? 25 : 8;
        if (!kh_overlay_loaded(overlay))
            continue;
        const volatile int *pages = story ? data_ov025_020b574c : data_ov008_02090f0c;
        const uintptr_t context = story ? data_ov025_020b5744[1] : data_ov008_02090f04[1];
        if (pages[0] == 2) {
            panel_overlay = overlay;
            const int status_page = pages[1];
            const int ready = status_page == 0 && read_panels(view, story, context);
            if (panel_overlay != last_panel_overlay || status_page != last_status_page || ready != last_ready) {
                LOG("Panels state: overlay=%d status_page=%d ready=%d", overlay, status_page, ready);
                last_panel_overlay = panel_overlay;
                last_status_page = status_page;
                last_ready = ready;
            }
            if (ready)
                return 1;
        }
        if ((pages[0] == 0 && pages[1] == 0 && read_camp(view, story, context)) ||
            (pages[0] == 4 && read_save(view, context))) {
            last_panel_overlay = panel_overlay;
            return 1;
        }
    }
    last_panel_overlay = panel_overlay;
    return 0;
}
