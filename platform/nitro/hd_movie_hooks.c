#include "hd_movie.h"

#include "nitro/overlay.h"
#include <stdint.h>
#include <stdio.h>
#include <string.h>

extern int kh_is_game_heap(unsigned long address, unsigned long size);
extern uint32_t data_ov023_0208a784[];
extern unsigned char data_0204c240;
extern void GameState_SetField(int field, int bits, int value);
extern void SoundMgr_StopAllSePlayers(void);

static char s_movie[4];
static char s_active_stem[8];
static int s_credits;

void kh_hd_movie_stream(int slot, const char *path)
{
    if (slot > 1 || s_movie[0] || !path)
        return;
    if (*path == '/')
        ++path;
    if (strncmp(path, "mv/", 3) == 0)
        path += 3;
    else if (!s_credits || strcmp(path, "843.z") != 0)
        return;
    for (int i = 0; i < 3; ++i)
        if (path[i] < '0' || path[i] > '9')
            return;
    if (path[3] == '.' || path[3] == '_')
        memcpy(s_movie, path, 3);
}

void kh_hd_movie_stream_reset(void)
{
    s_movie[0] = '\0';
}

void kh_hd_movie_stream_start(int skippable)
{
    if (!s_movie[0] || s_active_stem[0])
        return;

    char key[8], stem[8];
    snprintf(key, sizeof(key), "mv_%s", s_movie);
    snprintf(stem, sizeof(stem), "hd%s", s_movie);
    kh_hd_movie_stream_reset();
    if (kh_hd_movie_begin(key, stem, skippable) > 0)
        memcpy(s_active_stem, stem, sizeof(stem));
}

int kh_hd_movie_native_start(int pressed)
{
    return s_active_stem[0] ? kh_hd_movie_skip_button(pressed) : pressed;
}

static void finish_stream(void)
{
    if (s_active_stem[0]) {
        kh_hd_movie_wait(s_active_stem);
        s_active_stem[0] = '\0';
    }
}

void kh_hd_movie_stream_stop(void)
{
    kh_hd_movie_stream_reset();
    if (!s_credits)
        finish_stream();
}

void kh_hd_movie_credits(int active)
{
    if (!active)
        finish_stream(); /* the credits roll has its own exit after the DS movie ends */
    s_credits = active;
}

enum {
    EVENT_VM = 0x4b88,
    EVENT_SHARED_ARCHIVE = 0x1db4c,
    VM_DEPTH = 0x124,
    VM_ENTRY_SIZE = 0x48,
    VM_SKIP_TARGET = 0x584,
    VM_SKIP_REQUEST = 0x588,
    SKIP_MARK_FIELD = 0x2484,
    MAX_EVENT_ENTRIES = 4,
};

static struct {
    const char *commands;
    unsigned entry;
} s_events[MAX_EVENT_ENTRIES];
static char *s_skip_pending;
static char *s_skip_landing;

static uintptr_t event_scene(void *state)
{
    if (!kh_overlay_loaded(23))
        return 0;
    const uintptr_t scene = data_ov023_0208a784[1];
    return (uintptr_t)state == scene + EVENT_VM &&
           kh_is_game_heap(scene, EVENT_SHARED_ARCHIVE + sizeof(uint32_t)) ? scene : 0;
}

void kh_hd_event_reset(void)
{
    memset(s_events, 0, sizeof(s_events));
    s_skip_pending = s_skip_landing = NULL;
}

/* Use the archive handle and member number the action interpreter actually loaded. */
void kh_hd_event_loaded(void *state, unsigned archive, unsigned entry, const char *data)
{
    const uintptr_t scene = event_scene(state);
    const unsigned next = *(const unsigned *)((const char *)state + VM_DEPTH) + 1;
    if (scene && next < MAX_EVENT_ENTRIES) {
        s_events[next].commands = archive == *(const unsigned *)(scene + EVENT_SHARED_ARCHIVE)
                                  ? data + 4 : NULL;
        s_events[next].entry = entry;
    }
}

void kh_hd_event_branch(char *state, int operand)
{
    if (!event_scene(state))
        return;
    if (operand == -1) {
        if (s_skip_landing == state) {
            GameState_SetField(SKIP_MARK_FIELD, 1, 0);
            s_skip_landing = NULL;
        }
        return;
    }

    if (data_0204c240 & 4u)
        return; /* Mission Mode keeps its own scenes, as on PC. */
    const unsigned depth = *(const unsigned *)(state + VM_DEPTH);
    if (depth >= MAX_EVENT_ENTRIES)
        return;
    const char *commands = *(const char **)(state + 4 + depth * VM_ENTRY_SIZE + 0xc);
    if (!commands || commands != s_events[depth].commands)
        return;

    char key[24];
    snprintf(key, sizeof(key), "EV_S_%u", s_events[depth].entry);
    if (kh_hd_movie_play(key, 1))
        s_skip_pending = state;
}

void kh_hd_event_step(char *state)
{
    if (s_skip_pending == state) {
        s_skip_pending = NULL;
        if (*(const unsigned *)(state + VM_SKIP_TARGET)) {
            SoundMgr_StopAllSePlayers();
            *(unsigned *)(state + VM_SKIP_REQUEST) = 1;
            s_skip_landing = state;
        }
    }
}
