#include "camp.h"
#include "config.h"
#include "log.h"

#include <math.h>
#include <psp2/pgf.h>
#include <psp2/ctrl.h>
#include <psp2/sysmodule.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <vitaGL.h>

enum { WIDTH = 960, HEIGHT = 544, ATLAS = 512, CELL = 24, FONT_GLYPHS = 257 };
enum { ICON_GLYPH = FONT_GLYPHS, GLYPHS = ICON_GLYPH + (CAMP_ICON_END - CAMP_ICON_CROSS) };
enum {
    TEXT = 0xf5f2f1, DIM = 0xc6bfbd, MUTED = 0x817a78,
    GOLD = 0xffd474, RED_TEXT = 0xff6268, RED_EDGE = 0xed3943,
};

typedef struct {
    float x, y, r, g, b, a, u, v;
} Vertex;

typedef struct {
    int x, y, w, h, left, top;
    float advance;
} Glyph;

static Vertex vertices[4096];
static unsigned count, atlas;
static int font_tried;
static Glyph glyphs[GLYPHS];

static void *font_alloc(void *user, unsigned len)
{
    (void)user;
    return malloc(len);
}

static void font_free(void *user, void *p)
{
    (void)user;
    free(p);
}

/* Whether unit point (x, y) of an icon (-1..1, y down) is cut out of its disc. */
static int icon_cut(int icon, float x, float y, const uint8_t *mask, const Glyph *letter)
{
    const float ax = fabsf(x), ay = fabsf(y);
    switch (icon) {
    case CAMP_ICON_CIRCLE: {
        const float r = sqrtf(x * x + y * y);
        return r >= 0.30f && r <= 0.58f;
    }
    case CAMP_ICON_CROSS:
        return ax <= 0.52f && ay <= 0.52f &&
               (fabsf(x - y) <= 0.21f || fabsf(x + y) <= 0.21f);
    case CAMP_ICON_TRIANGLE: {
        /* equilateral, pointing up, its centre a little low; outline 0.18 wide */
        const float py = y - 0.12f, r = 0.36f;
        const float a = py, b = 0.866f * x - 0.5f * py, c = -0.866f * x - 0.5f * py;
        const float far = a > b ? (a > c ? a : c) : (b > c ? b : c);
        return far <= r && far >= r - 0.18f;
    }
    case CAMP_ICON_SQUARE: {
        const float m = ax > ay ? ax : ay;
        return m <= 0.42f && m >= 0.26f;
    }
    default: {
        /* the DS's letter, its cap height 55% of the disc, from the font's own mask */
        if (!letter || !letter->w || !letter->h)
            return 0;
        const float units = 1.1f / letter->h;
        const int u = (int)floorf(x / units + letter->w * 0.5f);
        const int v = (int)floorf(y / units + letter->h * 0.5f);
        if (u < 0 || v < 0 || u >= letter->w || v >= letter->h)
            return 0;
        return mask[(letter->y + v) * ATLAS + letter->x + u] > 110;
    }
    }
}

static void build_icons(uint8_t *mask)
{
    const Glyph *cap = &glyphs['M'];
    int d = cap->h + 3;
    if (d > CELL - 2)
        d = CELL - 2;
    for (int icon = CAMP_ICON_CROSS; icon < CAMP_ICON_END; ++icon) {
        const unsigned c = ICON_GLYPH + (icon - CAMP_ICON_CROSS), slot = c - 32;
        const Glyph *letter = icon >= CAMP_ICON_A ? &glyphs[(unsigned char)"ABXY"[icon - CAMP_ICON_A]] : NULL;
        Glyph *g = &glyphs[c];
        g->x = (slot % (ATLAS / CELL)) * CELL + 1;
        g->y = (slot / (ATLAS / CELL)) * CELL + 1;
        g->w = g->h = d;
        g->left = 1;
        g->top = cap->top + (d - cap->h) / 2;
        g->advance = d + 2;
        for (int y = 0; y < d; ++y)
            for (int x = 0; x < d; ++x) {
                int hits = 0;
                for (int s = 0; s < 16; ++s) {
                    const float ux = ((x + ((s & 3) + 0.5f) / 4) / d) * 2 - 1;
                    const float uy = ((y + ((s >> 2) + 0.5f) / 4) / d) * 2 - 1;
                    hits += ux * ux + uy * uy <= 1.0f && !icon_cut(icon, ux, uy, mask, letter);
                }
                mask[(g->y + y) * ATLAS + g->x + x] = (uint8_t)(hits * 255 / 16);
            }
    }
}

int camp_font_ready(void)
{
    if (font_tried)
        return atlas != 0;
    font_tried = 1;
    if (sceSysmoduleIsLoaded(SCE_SYSMODULE_PGF) < 0 &&
        sceSysmoduleLoadModule(SCE_SYSMODULE_PGF) < 0)
        return 0;
    SceFontNewLibParams params = {.numFonts = 1, .allocFunc = font_alloc, .freeFunc = font_free};
    SceFontStyle style = {
        .fontH = 10, .fontV = 10, .fontFamily = SCE_FONT_FAMILY_SANS_SERIF,
        .fontLanguage = SCE_FONT_LANGUAGE_LATIN,
    };
    unsigned err = 0;
    SceFontLibHandle lib = sceFontNewLib(&params, &err);
    if (!lib || err)
        return 0;
    const int index = sceFontFindOptimumFont(lib, &style, &err);
    SceFontHandle font = err ? NULL : sceFontOpen(lib, index, 0, &err);
    uint8_t *mask = calloc(ATLAS * ATLAS, 1);
    uint32_t *rgba = malloc(ATLAS * ATLAS * sizeof(*rgba));
    if (font && !err && mask && rgba) {
        for (unsigned c = 32; c < FONT_GLYPHS; ++c) {
            SceFontCharInfo ci;
            const unsigned code = c == 256 ? 0x0153 : c;
            if (sceFontGetCharInfo(font, code, &ci) < 0 || ci.bitmapWidth > CELL - 2 ||
                ci.bitmapHeight > CELL - 2)
                continue;
            Glyph *g = &glyphs[c];
            const unsigned slot = c - 32;
            g->x = (slot % (ATLAS / CELL)) * CELL + 1;
            g->y = (slot / (ATLAS / CELL)) * CELL + 1;
            g->w = ci.bitmapWidth;
            g->h = ci.bitmapHeight;
            g->left = (int)ci.bitmapLeft;
            g->top = (int)ci.bitmapTop;
            g->advance = ci.sfp26AdvanceH / 64.0f;
            if (g->w && g->h) {
                SceFontGlyphImage img = {
                    .pixelFormat = SCE_FONT_PIXELFORMAT_8, .xPos64 = g->x << 6, .yPos64 = g->y << 6,
                    .bufWidth = ATLAS, .bufHeight = ATLAS, .bytesPerLine = ATLAS,
                    .bufferPtr = (unsigned)(uintptr_t)mask,
                };
                if (sceFontGetCharGlyphImage(font, code, &img) < 0)
                    g->w = g->h = 0;
            }
        }
        if (glyphs['M'].w && glyphs['M'].advance > 0.0f) {
            build_icons(mask);
            for (int i = 0; i < ATLAS * ATLAS; ++i)
                rgba[i] = 0x00ffffffu | (uint32_t)mask[i] << 24;
            glGenTextures(1, &atlas);
            glBindTexture(GL_TEXTURE_2D, atlas);
            glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, ATLAS, ATLAS, 0, GL_RGBA, GL_UNSIGNED_BYTE, rgba);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        }
    }
    if (font)
        sceFontClose(font);
    sceFontDoneLib(lib);
    free(mask);
    free(rgba);
    LOG("camp: system type atlas %s", atlas ? "ready" : "unavailable");
    return atlas != 0;
}

#ifdef KH_WITH_GAME
static unsigned art_texture(int w, int h, const uint32_t *pixels)
{
    unsigned tex;
    glGenTextures(1, &tex);
    glBindTexture(GL_TEXTURE_2D, tex);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    return tex;
}
#endif

static unsigned face_texture(int character)
{
#ifdef KH_WITH_GAME
    static unsigned faces[19], attempted;
    if (character < 0 || character >= 19)
        return 0;
    if (!(attempted & (1u << character))) {
        uint32_t pixels[48 * 48];
        attempted |= 1u << character;
        if (kh_camp_portrait(character, pixels))
            faces[character] = art_texture(48, 48, pixels);
    }
    return faces[character];
#else
    (void)character;
    return 0;
#endif
}

static unsigned token_texture(void)
{
    static unsigned texture;
#ifdef KH_WITH_GAME
    static int attempted;
    if (!attempted) {
        uint32_t pixels[64 * 16] = {0};
        uint32_t tile[16 * 16];
        int loaded = 0;
        attempted = 1;
        for (int i = 0; i < 2; ++i) {
            if (kh_camp_token(i, tile)) {
                for (int y = 0; y < 16; ++y)
                    memcpy(pixels + y * 64 + i * 32, tile + y * 16, 16 * sizeof(*tile));
                loaded = 1;
            }
        }
        if (loaded)
            texture = art_texture(64, 16, pixels);
    }
#endif
    return texture;
}

static void batch(unsigned texture, int blend)
{
    if (!count)
        return;
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_CULL_FACE);
    glEnableClientState(GL_VERTEX_ARRAY);
    glEnableClientState(GL_COLOR_ARRAY);
    glVertexPointer(2, GL_FLOAT, sizeof(Vertex), &vertices[0].x);
    glColorPointer(4, GL_FLOAT, sizeof(Vertex), &vertices[0].r);
    if (texture) {
        glEnable(GL_TEXTURE_2D);
        glBindTexture(GL_TEXTURE_2D, texture);
        glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE);
        glEnableClientState(GL_TEXTURE_COORD_ARRAY);
        glTexCoordPointer(2, GL_FLOAT, sizeof(Vertex), &vertices[0].u);
    } else {
        glDisable(GL_TEXTURE_2D);
        glDisableClientState(GL_TEXTURE_COORD_ARRAY);
    }
    if (texture || blend) {
        glEnable(GL_BLEND);
        glBlendFunc(blend == 2 ? GL_ONE : GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    }
    glDrawArrays(GL_TRIANGLES, 0, count);
    glDisable(GL_BLEND);
    glDisableClientState(GL_COLOR_ARRAY);
    glDisableClientState(GL_VERTEX_ARRAY);
    glDisableClientState(GL_TEXTURE_COORD_ARRAY);
    glEnable(GL_TEXTURE_2D);
    count = 0;
}

static Vertex vertex(float x, float y, unsigned rgb, float u, float v)
{
    return (Vertex){x, y, ((rgb >> 16) & 255) / 255.f, ((rgb >> 8) & 255) / 255.f,
                    (rgb & 255) / 255.f, 1, u, v};
}

static void quad(Vertex a, Vertex b, Vertex c, Vertex d)
{
    if (count + 6 > sizeof(vertices) / sizeof(vertices[0]))
        return;
    vertices[count++] = a;
    vertices[count++] = b;
    vertices[count++] = c;
    vertices[count++] = b;
    vertices[count++] = d;
    vertices[count++] = c;
}

static void panel(float x, float y, float w, float h, float slant, unsigned top, unsigned bottom)
{
    quad(vertex(x, y, top, 0, 0), vertex(x + w, y, top, 0, 0),
         vertex(x, y + h, bottom, 0, 0), vertex(x + w - slant, y + h, bottom, 0, 0));
}

static void image(float x, float y, float w, float h, float u, float v, float uw, float vh, unsigned tint)
{
    quad(vertex(x, y, tint, u, v), vertex(x + w, y, tint, u + uw, v),
         vertex(x, y + h, tint, u, v + vh), vertex(x + w, y + h, tint, u + uw, v + vh));
}

static void orbit(float cx, float cy, float rx, float ry, unsigned colour)
{
    for (int i = 0; i < 48; ++i) {
        const float a = 6.2831853f * i / 48, b = 6.2831853f * (i + 1) / 48;
        const float ca = cosf(a), sa = sinf(a), cb = cosf(b), sb = sinf(b);
        quad(vertex(cx + ca * rx, cy + sa * ry, colour, 0, 0),
             vertex(cx + cb * rx, cy + sb * ry, colour, 0, 0),
             vertex(cx + ca * (rx - 1.2f), cy + sa * (ry - 1.2f), colour, 0, 0),
             vertex(cx + cb * (rx - 1.2f), cy + sb * (ry - 1.2f), colour, 0, 0));
    }
}

static const Glyph *glyph(unsigned code)
{
    if (code >= CAMP_ICON_CROSS && code < CAMP_ICON_END)
        code = ICON_GLYPH + (code - CAMP_ICON_CROSS);
    else if (code == 0x0153 || code == 0x0152)
        code = 256;
    else if (code == 0x2019)
        code = 39;
    else if (code == 0x2026)
        code = '.';
    return code < GLYPHS && glyphs[code].advance > 0 ? &glyphs[code] : &glyphs['?'];
}

static void label(const uint16_t *s, float x, float y, float scale, float max, unsigned rgb, int align)
{
    float width = 0;
    for (const uint16_t *p = s; *p && *p != '\n'; ++p)
        width += glyph(*p)->advance;
    if (width <= 0)
        return;
    if (width * scale > max)
        scale = max / width;
    x -= width * scale * (align == 2 ? 1.0f : align == 1 ? 0.5f : 0.0f);
    for (; *s && *s != '\n'; ++s) {
        const Glyph *g = glyph(*s);
        if (g->w && g->h)
            image(x + g->left * scale, y - g->top * scale, g->w * scale, g->h * scale,
                  (float)g->x / ATLAS, (float)g->y / ATLAS, (float)g->w / ATLAS, (float)g->h / ATLAS, rgb);
        x += g->advance * scale;
    }
}

static void ascii(const char *s, float x, float y, float scale, float max, unsigned rgb, int align)
{
    uint16_t buf[32];
    unsigned n = 0;
    while (n + 1 < sizeof(buf) / sizeof(buf[0]) && s[n]) {
        buf[n] = (uint8_t)s[n];
        ++n;
    }
    buf[n] = 0;
    label(buf, x, y, scale, max, rgb, align);
}

static void stat(const KhCampView *v, int field, float x, float y, float max, float scale)
{
    if (!(v->available & (1u << field))) {
        ascii("--", x, y, 1.03f * scale, max, MUTED, 2);
        return;
    }
    const uint32_t a = v->field[field][0], b = v->field[field][1];
    char text[32];
    if (field == 0x13 && a < 21 && v->status[a][0]) {
        label(v->status[a], x, y, 1.03f * scale, max, GOLD, 2);
        return;
    }
    if (field == 0x11)
        snprintf(text, sizeof(text), "%u / %u", (unsigned)a, (unsigned)b);
    else if ((int32_t)a < 0 || field == 0x13)
        strcpy(text, "--");
    else
        snprintf(text, sizeof(text), "%u", (unsigned)a);
    ascii(text, x, y, 1.03f * scale, max, GOLD, 2);
}

static const uint16_t *const options[5][13] = {
    {u"Panels", u"Holo-Missions", u"Files", u"Tutorials", u"Config", u"Save", u"Title Screen",
     u"Shop", u"Character", u"Mission Config", u"Challenges", u"Roxas’s Diary", u"Enemy Profiles"},
    {u"Panneaux", u"Holo-missions", u"Archives", u"Tutoriels", u"Options", u"Sauvegarder", u"Écran titre",
     u"Boutique", u"Personnage", u"Options mission", u"Défis", u"Journal de Roxas", u"Ennemis"},
    {u"Tafeln", u"Holo-Missionen", u"Dateien", u"Tutorials", u"Optionen", u"Speichern", u"Titelbildschirm",
     u"Laden", u"Charakter", u"Missionseinstellungen", u"Herausforderungen", u"Roxas’ Tagebuch", u"Gegnerprofile"},
    {u"Pannelli", u"Olo-missioni", u"Archivi", u"Tutorial", u"Opzioni", u"Salva", u"Schermata titoli",
     u"Negozio", u"Personaggio", u"Opzioni missione", u"Sfide", u"Diario di Roxas", u"Nemici"},
    {u"Paneles", u"Holomisiones", u"Archivos", u"Tutoriales", u"Opciones", u"Guardar", u"Pantalla de título",
     u"Tienda", u"Personaje", u"Opciones de misión", u"Desafíos", u"Diario de Roxas", u"Enemigos"},
};
static const uint16_t *const story_title[] = {u"Story", u"Histoire", u"Geschichte", u"Storia", u"Historia"};
static const uint16_t *const mission_title[] = {u"Mission Mode", u"Mode mission", u"Missionsmodus",
                                                 u"Modalità missione", u"Modo misión"};
static const uint16_t *const normal_missions[] = {u"Normal Missions", u"Missions normales", u"Normale Missionen",
                                                   u"Missioni normali", u"Misiones normales"};
static const uint16_t *const yes[] = {u"Yes", u"Oui", u"Ja", u"Sì", u"Sí"};
static const uint16_t *const no[] = {u"No", u"Non", u"Nein", u"No", u"No"};
static const uint16_t *const days[] = {u"DAY", u"JOUR", u"TAG", u"GIORNO", u"DÍA"};
static const uint16_t *const game_mode[] = {u"Game Mode", u"Mode de jeu", u"Spielmodus",
                                            u"Modalità di gioco", u"Modo de juego"};
static const uint16_t *const difficulty[5][3] = {
    {u"Beginner",u"Standard",u"Proud"}, {u"Débutant",u"Normal",u"Expert"}, {u"Anfänger",u"Normal",u"Profi"},
    {u"Principiante",u"Normale",u"Esperto"}, {u"Principiante",u"Normal",u"Experto"},
};

static float line_width(const uint16_t *start, const uint16_t *end)
{
    float width = 0;
    while (start < end)
        width += glyph(*start++)->advance;
    return width;
}

static void help(const uint16_t *text)
{
    uint16_t line[160];
    while (*text == ' ' || *text == '\n')
        ++text;
    for (int row = 0; row < 2 && *text; ++row) {
        const uint16_t *end = text, *last_space = NULL;
        while (*end && *end != '\n' && line_width(text, end + 1) < 390) {
            if (*end == ' ')
                last_space = end;
            ++end;
        }
        if (row == 0 && *end && *end != '\n' && last_space && last_space > text)
            end = last_space;
        if (row == 1)
            while (*end && *end != '\n')
                ++end;
        const size_t length = (size_t)(end - text);
        memcpy(line, text, length * sizeof(*line));
        line[length] = 0;
        label(line, 291, 473 + row * 22, 1.22f, 485, TEXT, 0);
        text = end;
        while (*text == ' ' || *text == '\n')
            ++text;
    }
}

static const char *face_button(unsigned button)
{
    switch (button) {
    case SCE_CTRL_CROSS: return "X";
    case SCE_CTRL_CIRCLE: return "O";
    case SCE_CTRL_SQUARE: return "[]";
    case SCE_CTRL_TRIANGLE: return "/\\";
    case SCE_CTRL_START: return "START";
    case SCE_CTRL_SELECT: return "SELECT";
    case SCE_CTRL_LTRIGGER: return "L";
    case SCE_CTRL_RTRIGGER: return "R";
    }
    return "";
}

/* The Vita button that presses the game's A, B, X or Y (0..3) in the menus: A and B the
 * other way round with confirm_cross. */
static unsigned role_button(int ds)
{
    static const int buttons[] = {KH_BTN_A, KH_BTN_B, KH_BTN_X, KH_BTN_Y};
    return kh_config.button[buttons[kh_config.confirm_cross && ds < 2 ? 1 - ds : ds]];
}

uint16_t camp_button_icon(int ds)
{
    if (ds < 0 || ds > 3)
        return 0;
    if (!kh_config.button_icons)
        return (uint16_t)(CAMP_ICON_A + ds);
    switch (role_button(ds)) {
    case SCE_CTRL_CROSS: return CAMP_ICON_CROSS;
    case SCE_CTRL_CIRCLE: return CAMP_ICON_CIRCLE;
    case SCE_CTRL_TRIANGLE: return CAMP_ICON_TRIANGLE;
    case SCE_CTRL_SQUARE: return CAMP_ICON_SQUARE;
    }
    return 0;
}

/* A footer's button, right-aligned at x: its icon, or its name when it is not a face button. */
static void button_mark(int ds, float x, float y, float scale, float max, unsigned rgb)
{
    const uint16_t icon[] = {camp_button_icon(ds), 0};
    if (icon[0])
        label(icon, x, y, scale * 1.15f, max, rgb, 2);
    else
        ascii(face_button(role_button(ds)), x, y, scale, max, rgb, 2);
}

static int language_index(const KhCampView *v)
{
    return v->language >= 1 && v->language <= 5 ? v->language - 1 : 0;
}

static void draw_fade(uint16_t brightness)
{
    const int fade = brightness & 31, mode = brightness >> 14;
    if (fade && (mode == 1 || mode == 2)) {
        /* A single fade covers the typography, chrome and the live model together. */
        const unsigned rgb = mode == 1 ? 0xffffff : 0;
        panel(0, 0, WIDTH, HEIGHT, 0, rgb, rgb);
        for (unsigned i = 0; i < count; ++i)
            vertices[i].a = (fade > 16 ? 16 : fade) / 16.0f;
        batch(0, 1);
    }
}

static void draw_status(const KhCampView *v, float x, float y, float w, float h)
{
    static const int level[] = {2, 3, 5, 6};
    static const int labels[] = {4, 5, 6, 7, 8, 9, 10, 12, 14};
    static const int fields[] = {7, 9, 11, 12, 13, 14, 15, 17, 19};
    const unsigned face = face_texture(v->character);
    const int lang = language_index(v), compact = w < 170;
    const float sx = w / 327.f, sy = h / 351.f;
    const float scale = sx < sy ? sx : sy;
    const float left = x + 16 * sx, right = x + w - 18 * sx;
    const float face_size = 61 * scale;
    const float head_x = left + (face ? face_size + 12 * sx : 0);
    const float head_y = y + 47 * sy;

    panel(x, y, w, h, 0, 0x685a5b, 0x292424);
    panel(x + 2, y + 2, w - 4, h - 4, 0, 0x262424, 0x131313);
    panel(left, y + 15 * sy, 39 * sx, 3 * sy, 0, RED_EDGE, RED_EDGE);
    if (face)
        panel(left, y + 27 * sy, face_size + 4, face_size + 4, 0, 0xa6393c, 0x464040);
    for (int i = 0; i < 10; ++i)
        panel(left, y + (102 + i * 23) * sy, right - left, 1, 0, 0x464040, 0x464040);
    batch(0, 0);

    if (face) {
        image(left + 2, y + 27 * sy + 2, face_size, face_size, 0, 0, 1, 1, 0xffffff);
        batch(face, 1);
    }

    label(v->name, head_x, head_y, (compact ? 1.52f : 2.12f) * scale, right - head_x, TEXT, 0);
    for (int i = 0; i < 4; ++i) {
        const float label_left = compact ? left : head_x;
        const float column = (right - label_left) / 2;
        const float lx = label_left + column * (i & 1);
        const float ly = y + ((compact ? 81 : 72) + (compact ? 13 : 21) * (i / 2)) * sy;
        label(v->status[i], lx, ly, 1.01f * scale, column * 0.60f, RED_TEXT, 0);
        stat(v, level[i], lx + column - 4 * sx, ly, column * 0.30f, scale);
    }
    for (int i = 0; i < 9; ++i) {
        const float ly = y + (120 + i * 23) * sy;
        label(v->status[labels[i]], left, ly, 1.09f * scale, 182 * sx, RED_TEXT, 0);
        stat(v, fields[i], right, ly, 112 * sx, scale);
    }
    label(game_mode[lang], left, y + 328 * sy, 1.09f * scale, 135 * sx, RED_TEXT, 0);
    if (v->story && v->difficulty >= 0 && v->difficulty < 3)
        label(difficulty[lang][v->difficulty], right, y + 328 * sy, 1.06f * scale, 145 * sx, GOLD, 2);
    else if (!v->story)
        label(mission_title[lang], right, y + 328 * sy, 1.06f * scale, 145 * sx, GOLD, 2);
    batch(atlas, 0);
}

void camp_draw(const KhCampView *v, unsigned model, float scroll, uint16_t brightness)
{
    const int lang = language_index(v);
    const int rows = v->submenu ? 2 : CAMP_OPTIONS;
    const int selected = v->question ? -1 : v->selected;
    const int show_day = v->story;
    static const int mission_options[] = {1, 0, 7, 8, 9, 5, 6};
    char num[32];

    panel(0, 0, WIDTH, HEIGHT, 0, 0x1c1b1b, 0x080808);
    panel(0, 0, WIDTH, 59, 0, 0x2a2929, 0x131212);
    panel(0, 58, WIDTH, 1, 0, 0x514548, 0x514548);
    panel(24, 57, 228, 3, 0, RED_EDGE, 0x5f1317);

    panel(269, 76, 326, 351, 0, 0xdc282e, 0x77191d);
    panel(271, 78, 322, 347, 0, 0x222121, 0x151414);
    panel(276, 83, 312, 310, 0, 0x252424, 0x151414);
    enum { DAY_LEFT = 286, DAY_LABEL_W = 62, DAY_NUMBER_X = 393, DAY_NUMBER_W = 33 };
    if (show_day)
        panel(DAY_LEFT - 6, 87, 120, 24, 5, 0x861a1f, 0x4e1014);
    orbit(431, 338, 139, 34, 0x61252a);
    orbit(431, 338, 117, 25, 0x421e22);
    panel(277, 389, 310, 1, 0, 0x5b3236, 0x5b3236);
    if (v->available & (1u << 18)) {
        panel(425, 397, 72, 22, 6, 0x272424, 0x191818);
        panel(508, 397, 72, 22, 6, 0x312423, 0x201918);
    }
    for (int i = 0; i < rows; ++i) {
        const int y = 77 + i * 50;
        const int on = i == selected;
        panel(23, y + 3, 231, 45, 17, 0x080808, 0x080808);
        panel(22, y, 230, 44, 17, on ? 0xf54d52 : 0x5e5354, on ? 0x9f0e14 : 0x292727);
        panel(24, y + 2, 225, 40, 15, on ? 0xdd2027 : 0x343131, on ? 0xa70b12 : 0x212020);
        panel(24, y + 2, on ? 5 : 2, 40, 0, on ? 0xff8e87 : 0x5c4c4f, on ? 0xc3292e : 0x373031);
        if (on) {
            const float cy = y + 22;
            quad(vertex(36, cy, RED_TEXT, 0, 0), vertex(41, cy - 5, RED_TEXT, 0, 0),
                 vertex(41, cy + 5, RED_TEXT, 0, 0), vertex(46, cy, RED_TEXT, 0, 0));
        }
    }
    panel(0, 443, WIDTH, 101, 0, 0x242222, 0x101010);
    panel(24, 443, 912, 2, 0, 0x6a4549, 0x6a4549);
    panel(264, 460, 1, 58, 0, 0x4b383a, 0x4b383a);
    if (v->question) {
        panel(786, 478, 70, 28, 6, v->yes ? 0xa51d23 : 0x322929, 0x25181a);
        panel(864, 478, 70, 28, 6, v->yes ? 0x322929 : 0xa51d23, 0x25181a);
    }
    batch(0, 0);

    if (model) {
        /* DS model viewport before BG0 scroll. Its texture stores premultiplied alpha. */
        const float sx = 117, sy = v->story ? 22 : 29;
        const float sw = v->story ? 134 : 87, sh = v->story ? 116 : 101;
        const float scale = v->story ? 2.13f : 2.57f;
        image(432 - sw * scale / 2, 381 - sh * scale, sw * scale, sh * scale,
              sx / 256.0f + scroll, 1.0f - sy / 192.0f, sw / 256.0f, -sh / 192.0f, 0xffffff);
        batch(model, 2);
    }

    draw_status(v, 609, 76, 327, 351);
    if (v->available & (1u << 18)) {
        const unsigned token = token_texture();
        if (token) {
            image(430, 396, 22, 22, 0, 0, 0.25f, 1, 0xffffff);
            image(513, 396, 22, 22, 0.5f, 0, 0.25f, 1, 0xffffff);
            batch(token, 1);
        }
    }

    label(v->story ? story_title[lang] : mission_title[lang], 24, 37, 1.94f, 224, TEXT, 0);
    label(v->notice, 928, 35, 1.16f, 640, RED_TEXT, 2);
    for (int i = 0; i < rows; ++i) {
        const uint16_t *name = options[lang][v->story ? i : mission_options[i]];
        if (v->submenu == 1)
            name = i ? options[lang][10] : normal_missions[lang];
        else if (v->submenu == 2)
            name = options[lang][11 + i];
        label(name, 54, 105 + i * 50, 1.43f, 176, v->locked & (1u << i) ? MUTED : TEXT, 0);
    }
    if (show_day) {
        label(days[lang], DAY_LEFT, 104, 1.0f, DAY_LABEL_W, TEXT, 0);
        snprintf(num, sizeof(num), "%d", v->day);
        ascii(num, DAY_NUMBER_X, 104, 1.06f, DAY_NUMBER_W, GOLD, 2);
    }
    label(v->status[13], 286, 412, 1.02f, 136, DIM, 0);
    if (v->available & (1u << 18)) {
        snprintf(num, sizeof(num), "%u", (unsigned)v->field[18][0]);
        ascii(num, 484, 413, 1.05f, 30, GOLD, 2);
        snprintf(num, sizeof(num), "%u", (unsigned)v->field[18][1]);
        ascii(num, 567, 413, 1.05f, 30, GOLD, 2);
    }
    ascii("MUNNY", 26, 475, 1.0f, 112, DIM, 0);
    snprintf(num, sizeof(num), "%u", v->munny);
    ascii(num, 242, 475, 1.43f, 95, GOLD, 2);
    label(v->status[11], 26, 504, 1.05f, 118, DIM, 0);
    snprintf(num, sizeof(num), "%u", v->hearts);
    ascii(num, 242, 504, 1.43f, 95, GOLD, 2);
    help(v->description);
    if (v->question) {
        label(yes[lang], 820, 497, 1.16f, 54, v->yes ? TEXT : DIM, 1);
        label(no[lang], 899, 497, 1.16f, 54, v->yes ? DIM : TEXT, 1);
    } else if (selected >= 0) {
        button_mark(0, 873, 500, 1.0f, 57, RED_TEXT);
        ascii("OK", 885, 500, 1.0f, 46, DIM, 0);
    }
    batch(atlas, 0);

    draw_fade(brightness);
}

static const uint16_t *const abilities_title[] = {
    u"Abilities", u"Compétences", u"Fähigkeiten", u"Abilità", u"Habilidades",
};
static const uint16_t *const status_title[] = {
    u"Status", u"Statut", u"Status", u"Status", u"Estado",
};

static void page_background(void)
{
    panel(0, 0, WIDTH, HEIGHT, 0, 0x1c1b1b, 0x080808);
    panel(0, 0, WIDTH, 65, 0, 0x292727, 0x151313);
    panel(0, 63, WIDTH, 2, 0, 0x562226, 0x562226);
    panel(24, 62, 228, 3, 0, RED_EDGE, 0x6d161a);
    panel(0, 460, WIDTH, 84, 0, 0x282323, 0x101010);
    panel(24, 460, 912, 2, 0, 0x6a4549, 0x6a4549);
}

/* The abilities column: narrow beside Status, or wide with the description box under it. */
enum { ABILITY_FOCUS_H = 287, ABILITY_HELP_Y = 373, ABILITY_HELP_H = 78 };

static void ability_frame(int focus, float *x, float *y, float *w, float *h)
{
    *x = focus ? 163 : 24;
    *y = focus ? 80 : 134;
    *w = focus ? 260 : 127;
    *h = focus ? ABILITY_FOCUS_H : 255;
}

int camp_ability_hit(int focus, int px, int py, int *inside)
{
    float x, y, w, h;
    ability_frame(focus, &x, &y, &w, &h);
    const float pitch = (h - 64) / CAMP_ABILITY_ROWS, first = y + 45;
    *inside = px >= x && px < x + w && py >= y && py < y + h;
    if (px < x || px >= x + w)
        return CAMP_HIT_NONE;
    if (py < first)
        return CAMP_HIT_ABOVE;
    if (py >= first + pitch * CAMP_ABILITY_ROWS)
        return CAMP_HIT_BELOW;
    return (int)((py - first) / pitch);
}

/* Word-wrapped text in up to `rows` lines; the native line breaks are joined, the Vita's
 * column being wider than the DS's. */
static void paragraph(const uint16_t *text, float x, float y, float width, float scale,
                      float line_h, int rows, unsigned rgb)
{
    uint16_t flat[160], line[160];
    unsigned n = 0;
    for (const uint16_t *p = text; *p && n + 1 < sizeof(flat) / sizeof(flat[0]); ++p) {
        const uint16_t c = *p == '\n' ? ' ' : *p;
        if (c != ' ' || (n && flat[n - 1] != ' '))
            flat[n++] = c;
    }
    flat[n] = 0;
    const uint16_t *start = flat;
    const float limit = width / scale;
    for (int row = 0; row < rows && *start; ++row) {
        const uint16_t *end = start, *last_space = NULL;
        while (*end && line_width(start, end + 1) <= limit) {
            if (*end == ' ')
                last_space = end;
            ++end;
        }
        if (*end && last_space && last_space > start && row + 1 < rows)
            end = last_space;
        if (end == start)
            ++end;
        const size_t length = (size_t)(end - start);
        memcpy(line, start, length * sizeof(*line));
        line[length] = 0;
        label(line, x, y + row * line_h, scale, width, rgb, 0);
        start = end;
        while (*start == ' ')
            ++start;
    }
}

static void draw_ability_help(const KhCampView *v)
{
    const float x = 163, y = ABILITY_HELP_Y, w = 260, h = ABILITY_HELP_H;
    panel(x, y, w, h, 0, 0x5d5353, 0x35272a);
    panel(x + 2, y + 2, w - 4, h - 4, 0, 0x211e1e, 0x121111);
    panel(x + 12, y + 7, 3, h - 14, 0, RED_EDGE, 0x6d161a);
    batch(0, 0);
    paragraph(v->ability_help, x + 23, y + 20, w - 35, 1.0f, 17, 4, TEXT);
    batch(atlas, 0);
}

static void draw_abilities(const KhCampView *v, float x, float y, float w, float h)
{
    const int lang = language_index(v), compact = w < 170;
    const float pitch = (h - 64) / CAMP_ABILITY_ROWS, left = x + 12;
    const float font = compact ? .78f : 1.19f;
    const unsigned kind[] = {0xd74b51, 0xd295e7, 0xe1bf75, 0x83c6d3, 0xd4c3ac, 0xa494ef};
    panel(x, y, w, h, 0, v->abilities_focus ? RED_EDGE : 0x5d5353, 0x35272a);
    panel(x + 2, y + 2, w - 4, h - 4, 0, 0x2b2727, 0x151414);
    panel(left, y + 36, w - 24, 1, 0, 0x6a4549, 0x6a4549);
    for (int i = 0; i < CAMP_ABILITY_ROWS && v->abilities_top + i < v->abilities_count; ++i) {
        const KhCampAbility *row = &v->abilities[i];
        const float ry = y + 45 + pitch * i;
        const unsigned mark = row->kind < sizeof(kind) / sizeof(kind[0]) ? kind[row->kind] : RED_TEXT;
        const int on = v->abilities_focus && v->abilities_top + i == v->abilities_active;
        panel(left, ry, w - 24, pitch - 3, 5, on ? 0xa5262b : 0x332b2b, on ? 0x5c141a : 0x242020);
        panel(left, ry + 3, on ? 4 : 2, pitch - 9, 0, mark, mark);
    }
    batch(0, 0);

    label(abilities_title[lang], left, y + 27, compact ? 1.1f : 1.5f, w - 24, TEXT, 0);
    for (int i = 0; i < CAMP_ABILITY_ROWS && v->abilities_top + i < v->abilities_count; ++i) {
        const KhCampAbility *row = &v->abilities[i];
        const float base = y + 45 + pitch * i + pitch * .63f;
        const int show_link = row->linked && !compact;
        label(row->name, left + 9, base, font, w - (compact ? 55 : show_link ? 144 : 88), TEXT, 0);
        label(row->detail, x + w - 19, base, font, compact ? 24 : 53, GOLD, 2);
        if (show_link)
            ascii("LINK", x + w - 80, base, .83f, 40, RED_TEXT, 2);
    }
    if (v->abilities_count > CAMP_ABILITY_ROWS) {
        char range[24];
        snprintf(range, sizeof(range), "%d / %d", v->abilities_active + 1, v->abilities_count);
        ascii(range, x + w - 12, y + h - 8, .8f, w - 24, DIM, 2);
    }
    batch(atlas, 0);
}

void camp_draw_panels(const KhCampView *v, uint16_t brightness)
{
    const int lang = language_index(v);
    const int detail = v->abilities_focus;
    char value[24];
    page_background();
    panel(CAMP_GRID_X - 3, CAMP_GRID_Y - 3, CAMP_GRID_W + 6, CAMP_GRID_H + 6,
          0, 0x8a4549, 0x3e2c2e);
    panel(270, 471, 1, 57, 0, 0x4b383a, 0x4b383a);
    batch(0, 0);

    float ax, ay, aw, ah;
    ability_frame(detail, &ax, &ay, &aw, &ah);
    draw_status(v, detail ? 24 : 163, detail ? 134 : 80, detail ? 127 : 260, detail ? 255 : 371);
    draw_abilities(v, ax, ay, aw, ah);
    if (detail)
        draw_ability_help(v);

    label(options[lang][0], 24, 41, 2.08f, 224, TEXT, 0);
    ascii("MUNNY", 27, 489, .94f, 120, DIM, 0);
    snprintf(value, sizeof(value), "%u", v->munny);
    ascii(value, 249, 489, 1.32f, 107, GOLD, 2);
    label(v->status[11], 27, 517, .97f, 130, DIM, 0);
    snprintf(value, sizeof(value), "%u", v->hearts);
    ascii(value, 249, 517, 1.32f, 107, GOLD, 2);
    button_mark(2, 345, 503, 1.02f, 61, RED_TEXT);
    label(detail ? status_title[lang] : abilities_title[lang], 357, 503, 1.25f, 155, TEXT, 0);
    batch(atlas, 0);
    draw_fade(brightness);
}

static const uint16_t *const load_title[] = {u"Load", u"Charger", u"Laden", u"Carica", u"Cargar"};
static const uint16_t *const empty_slot[] = {
    u"Empty slot", u"Emplacement vide", u"Leerer Spielstand", u"Slot vuoto", u"Ranura vacía",
};
static const uint16_t *const broken_slot[] = {
    u"Corrupted data", u"Données corrompues", u"Beschädigte Daten", u"Dati danneggiati", u"Datos dañados",
};
static const uint16_t *const pick_load[] = {
    u"Select data to load.", u"Sélectionnez les données à charger.", u"Spielstand zum Laden wählen.",
    u"Scegli i dati da caricare.", u"Selecciona los datos que quieras cargar.",
};
static const uint16_t *const pick_save[] = {
    u"Select a slot to save.", u"Sélectionnez un emplacement.", u"Speicherplatz auswählen.",
    u"Scegli uno slot in cui salvare.", u"Selecciona una ranura para guardar.",
};
static const uint16_t *const guest_title[] = {
    u"Guest Play", u"Jouer en invité", u"Als Gast spielen", u"Gioca come ospite", u"Jugar como invitado",
};
static const uint16_t *const cancel[] = {u"Cancel", u"Annuler", u"Zurück", u"Annulla", u"Cancelar"};
static const uint16_t *const erase[] = {u"Delete", u"Effacer", u"Löschen", u"Elimina", u"Borrar"};

void camp_draw_save(const KhCampView *v, uint16_t brightness)
{
    static const int faces[] = {12, 7, 13};
    const int lang = language_index(v), loading = v->page == CAMP_LOAD;
    char value[24];
    page_background();
    panel(113, 86, 734, 352, 17, 0x605052, 0x2b2224);
    panel(116, 89, 728, 346, 15, 0x1e191b, 0x0e0d0d);
    for (int i = 0; i < CAMP_SAVE_SLOTS; ++i) {
        const int y = 102 + 108 * i, active = v->selected == i;
        panel(129, y + 4, 704, 91, 21, 0x0b0a0a, 0x0b0a0a);
        panel(128, y, 706, 91, 21, active ? 0xed4249 : 0x625757, active ? 0x7c171c : 0x383035);
        panel(131, y + 3, 700, 85, 18, active ? 0x922027 : 0x302c2d, active ? 0x4d1117 : 0x1b1819);
        panel(133, y + 6, active ? 5 : 2, 78, 0, active ? GOLD : 0x53494a, active ? RED_EDGE : 0x332a2c);
        panel(208, y + 17, 50, 59, 5, active ? 0x762329 : 0x42393d, 0x231a1e);
    }
    if (v->question) {
        panel(657, 501, 127, 28, 8, v->yes ? 0xad292f : 0x392d2f, 0x351b20);
        panel(793, 501, 127, 28, 8, v->yes ? 0x392d2f : 0xad292f, 0x351b20);
    }
    batch(0, 0);

    for (int i = 0; i < CAMP_SAVE_SLOTS; ++i) {
        const KhCampSlot *row = &v->slots[i];
        if (row->state != 1)
            continue;
        const int y = 102 + 108 * i;
        const unsigned face = face_texture(faces[row->face < 3 ? row->face : 0]);
        const unsigned token = row->crown ? token_texture() : 0;
        if (face) {
            image(208, y + 23, 49, 49, 0, 0, 1, 1, 0xffffff);
            batch(face, 1);
        }
        if (token) {
            image(167, y + 7, 22, 22, .5f, 0, .25f, 1, 0xffffff);
            batch(token, 1);
        }
    }

    label(loading ? load_title[lang] : options[lang][5], 24, 41, 2.08f, 224, TEXT, 0);
    for (int i = 0; i < CAMP_SAVE_SLOTS; ++i) {
        const int y = 102 + 108 * i;
        const KhCampSlot *row = &v->slots[i];
        snprintf(value, sizeof(value), "%02d", i + 1);
        ascii(value, 175, y + 56, 1.89f, 55, i == v->selected ? GOLD : TEXT, 1);
        if (row->state != 1) {
            label(row->state == 2 ? broken_slot[lang] : empty_slot[lang],
                  280, y + 56, 1.34f, 470, row->state == 2 ? RED_TEXT : DIM, 0);
            continue;
        }
        label(days[lang], 280, y + 39, 1.16f, 61, DIM, 0);
        snprintf(value, sizeof(value), "%u", row->day);
        ascii(value, 352, y + 39, 1.53f, 68, TEXT, 0);
        snprintf(value, sizeof(value), "LV %u", row->level);
        ascii(value, 280, y + 72, 1.31f, 90, RED_TEXT, 0);
        if (row->difficulty < 3)
            label(difficulty[lang][row->difficulty], 377, y + 72, 1.2f, 163, DIM, 0);
        else if (row->difficulty == 3)
            ascii("Critical", 377, y + 72, 1.2f, 163, DIM, 0);
        ascii("MUNNY", 555, y + 38, .94f, 96, DIM, 0);
        snprintf(value, sizeof(value), "%u", row->munny);
        ascii(value, 649, y + 72, 1.59f, 103, GOLD, 2);
        snprintf(value, sizeof(value), "%u:%02u", row->seconds / 3600, row->seconds / 60 % 60);
        ascii(value, 801, y + 54, 1.64f, 125, TEXT, 2);
    }
    ascii("MUNNY", 26, 484, .88f, 105, DIM, 0);
    snprintf(value, sizeof(value), "%u", v->munny);
    ascii(value, 202, 518, 1.50f, 110, GOLD, 2);
    if (v->description[0]) {
        const uint16_t *tail = v->description;
        while (*tail && *tail != '\n')
            ++tail;
        label(v->description, 226, 483, 1.18f, 685, TEXT, 0);
        if (*tail == '\n')
            label(tail + 1, 226, 502, .98f, v->question ? 411 : 685, DIM, 0);
    } else {
        const uint16_t *hint = v->guest && v->selected == CAMP_SAVE_SLOTS ? guest_title[lang]
                             : loading ? pick_load[lang] : pick_save[lang];
        label(hint, 226, 483, 1.20f, 670, TEXT, 0);
    }
    if (v->question) {
        label(yes[lang], 720, 520, 1.11f, 108, v->yes ? GOLD : TEXT, 1);
        label(no[lang], 855, 520, 1.11f, 108, v->yes ? TEXT : GOLD, 1);
    } else if (!v->busy) {
        const uint16_t *action = loading ? load_title[lang] : options[lang][5];
        button_mark(0, 556, 520, 1.05f, 49, GOLD);
        label(action, 568, 520, 1.05f, 99, TEXT, 0);
        button_mark(1, 706, 520, 1.05f, 49, RED_TEXT);
        label(cancel[lang], 718, 520, 1.05f, 100, TEXT, 0);
        if (loading && v->selected < CAMP_SAVE_SLOTS && v->slots[v->selected].state > 0) {
            button_mark(2, 852, 520, 1.05f, 44, RED_TEXT);
            label(erase[lang], 864, 520, 1.05f, 64, TEXT, 0);
        }
    }
    if (v->guest && v->selected != CAMP_SAVE_SLOTS && !v->question && !v->busy)
        label(guest_title[lang], 926, 42, 1.0f, 219, DIM, 2);
    batch(atlas, 0);
    draw_fade(brightness);
}

/* New Game: the three difficulties on the left as the Save/Load slots, the selected one's
 * description on the right, the game's confirmation in the footer. The text is the game's. */
void camp_draw_newgame(const KhCampView *v, uint16_t brightness)
{
    const int lang = language_index(v);
    page_background();
    for (int i = 0; i < CAMP_DIFFICULTIES; ++i) {
        const int y = 102 + 108 * i, active = v->selected == i, faded = v->question && !active;
        panel(25, y + 4, 400, 91, 21, 0x0b0a0a, 0x0b0a0a);
        panel(24, y, 402, 91, 21, active ? 0xed4249 : faded ? 0x3a3334 : 0x625757,
              active ? 0x7c171c : faded ? 0x221d1f : 0x383035);
        panel(27, y + 3, 396, 85, 18, active ? 0x922027 : faded ? 0x1d1a1b : 0x302c2d,
              active ? 0x4d1117 : faded ? 0x121011 : 0x1b1819);
        panel(29, y + 6, active ? 5 : 2, 78, 0, active ? GOLD : 0x53494a, active ? RED_EDGE : 0x332a2c);
        for (int pip = 0; pip < CAMP_DIFFICULTIES; ++pip) {
            const unsigned on = pip <= i ? (active ? GOLD : faded ? 0x6a5a40 : 0xb89a5c) : 0x2a2425;
            panel(312 + pip * 26, y + 38, 18, 18, 5, on, pip <= i ? (active ? 0xc9922f : 0x4a3b28) : 0x1a1617);
        }
    }
    panel(448, 86, 488, 352, 17, 0x605052, 0x2b2224);
    panel(451, 89, 482, 346, 15, 0x1e191b, 0x0e0d0d);
    panel(476, 154, 190, 3, 0, RED_EDGE, 0x6d161a);
    if (v->notice[0])
        panel(476, 362, 3, 50, 0, RED_EDGE, 0x6d161a);
    if (v->question) {
        panel(657, 501, 127, 28, 8, v->yes ? 0xad292f : 0x392d2f, 0x351b20);
        panel(793, 501, 127, 28, 8, v->yes ? 0x392d2f : 0xad292f, 0x351b20);
    }
    batch(0, 0);

    label(v->heading[0] ? v->heading : game_mode[lang], 24, 41, 2.08f, 400, TEXT, 0);
    if (v->prompt[0])
        label(v->prompt, 936, 42, 1.12f, 440, DIM, 2);
    for (int i = 0; i < CAMP_DIFFICULTIES; ++i) {
        const int y = 102 + 108 * i, active = v->selected == i, faded = v->question && !active;
        label(v->mode_name[i][0] ? v->mode_name[i] : difficulty[lang][i], 58, y + 57, 1.62f, 240,
              active ? GOLD : faded ? MUTED : TEXT, 0);
    }
    const int s = v->selected;
    label(v->mode_name[s][0] ? v->mode_name[s] : difficulty[lang][s], 476, 140, 1.86f, 430, GOLD, 0);
    paragraph(v->mode_help[s], 476, 200, 432, 1.28f, 30, 5, TEXT);
    if (v->notice[0])
        paragraph(v->notice, 490, 380, 418, 1.02f, 22, 2, RED_TEXT);

    if (v->question) {
        if (v->description[0])
            label(v->description, 26, 506, 1.18f, 610, TEXT, 0);
        label(v->answer[0][0] ? v->answer[0] : yes[lang], 720, 520, 1.11f, 108, v->yes ? GOLD : TEXT, 1);
        label(v->answer[1][0] ? v->answer[1] : no[lang], 855, 520, 1.11f, 108, v->yes ? TEXT : GOLD, 1);
    } else if (!v->busy) {
        button_mark(0, 706, 520, 1.05f, 49, GOLD);
        ascii("OK", 718, 520, 1.05f, 99, TEXT, 0);
        button_mark(1, 852, 520, 1.05f, 49, RED_TEXT);
        label(cancel[lang], 864, 520, 1.05f, 72, TEXT, 0);
    }
    batch(atlas, 0);
    draw_fade(brightness);
}
