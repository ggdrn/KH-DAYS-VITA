/* Translate the native title scene's live display state. The game still
 * handles its menu, choices, fades and timing. */
#include "title.h"
#include "nitro/overlay.h"

#include <stdint.h>

extern volatile uintptr_t gSceneCtl[];
extern int kh_is_game_heap(unsigned long address, unsigned long size);
extern void Ov000_FreshBootGfxSetup(void);
extern void Ov000_LogoFadeState(void), Ov000_LogoFadeState2(void), Ov000_LogoFadeState3(void);
extern void Ov000_HandoffState(void), Ov000_MenuFadeInState(void);
extern void Ov000_TickMenuLoop(void), Ov000_TickMenuLevelChange(void);
extern void Ov000_TickFadeOutToScene(void), Ov000_BootFadeAndSubScreenSetup(void);
extern void Ov000_TickFadeThenPublishContext(void), Ov000_FadeOutAndStartMovie(void);
extern void Ov000_ReentryState(void), Ov000_TickBootFadeIn(void);
extern void Ov000_StartMovieFromMenuRow(void), Ov000_WaitSubSceneThenMenu(void);
extern void Ov000_LeaveTitleForScene(void), Ov000_WaitLaunchedSceneThenMenu(void);
extern void Ov000_FinishMoviePlayback_2(void), Ov000_FinishMoviePlayback(void);

typedef void (*Update)(void);

/* The title scene's current state, or NULL out of it. */
static Update title_update(void)
{
    if (!kh_overlay_loaded(0) || gSceneCtl[2] != 1)
        return 0;
    const uintptr_t object = gSceneCtl[0];
    if (!kh_is_game_heap(object, 0x24))
        return 0;
    return *(const volatile Update *)(object + 0x14);
}

/* Ov000_TickFadeThenPublishContext hands over to Theater Mode's own scene object (its list,
 * its movies through ov024, and the opening or ov011 it launches) and waits in
 * Ov000_FinishMoviePlayback until the list closes. */
int kh_title_theater(void)
{
    return title_update() == Ov000_FinishMoviePlayback;
}

/* The opening movie: ov012 alone as scene 11 (after New Game), or launched by the idle title
 * (Ov000_FadeOutAndStartMovie, then Ov000_FinishMoviePlayback_2). Not when Theater plays it. */
int kh_title_opening(void)
{
    return kh_overlay_loaded(12) && !kh_title_theater();
}

int kh_title_read(KhTitleView *view)
{
    if (!kh_overlay_loaded(0) || gSceneCtl[2] != 1)
        return 0;
    const uintptr_t object = gSceneCtl[0];
    if (!kh_is_game_heap(object, 0x24))
        return 0;
    const Update update = *(const volatile Update *)(object + 0x14);
    const uintptr_t state = *(const volatile uintptr_t *)(object + 0x20);
    if (!kh_is_game_heap(state, 4))
        return 0;
    const unsigned counter = *(const volatile unsigned *)state;

    if (update == Ov000_FreshBootGfxSetup || update == Ov000_LogoFadeState ||
        update == Ov000_LogoFadeState2 || update == Ov000_LogoFadeState3 ||
        update == Ov000_HandoffState) {
        /* The three native pairs are Disney/Square Enix, h.a.n.d./MobiClip,
         * and copyright/Nintendo. Present the upper then the lower card,
         * each during half of its original timing window. */
        *view = (KhTitleView){.mode = TITLE_CARD,
                             .engine = counter >= 45 || update == Ov000_HandoffState};
        return 1;
    }

    /* Movies and the scenes the title launches keep their own pictures. */
    if (update == Ov000_StartMovieFromMenuRow || update == Ov000_WaitSubSceneThenMenu ||
        update == Ov000_LeaveTitleForScene || update == Ov000_WaitLaunchedSceneThenMenu ||
        update == Ov000_FinishMoviePlayback_2 || update == Ov000_FinishMoviePlayback || kh_overlay_loaded(11) || kh_overlay_loaded(12) ||
        kh_overlay_loaded(24))
        return 0;

    /* Every other title state uses the Vita title, never the DS title picture: its menu
     * fade-in (MenuFadeInState, the sub screen's brightness from white) included. A state
     * without a readable menu shows the background and logo alone. */
    const KhTitleView bare = {.mode = TITLE_MENU, .engine = 1};
    const int known = update == Ov000_MenuFadeInState || update == Ov000_TickMenuLoop ||
                      update == Ov000_TickMenuLevelChange || update == Ov000_TickFadeOutToScene ||
                      update == Ov000_BootFadeAndSubScreenSetup ||
                      update == Ov000_TickFadeThenPublishContext ||
                      update == Ov000_FadeOutAndStartMovie || update == Ov000_ReentryState ||
                      update == Ov000_TickBootFadeIn;
    if (!known || !kh_is_game_heap(state, 0x4c58)) {
        *view = bare;
        return 1;
    }
    const volatile uint8_t *menu = (const volatile uint8_t *)state;
    const unsigned page = menu[0x4c2d];
    if (page > 2)
        return 0;
    *view = (KhTitleView){.mode = TITLE_MENU, .engine = 1, .cursor = menu[0x4c2e + page]};
    if (page == 0) {
        view->option[0] = TITLE_STORY;
        view->option[1] = TITLE_MISSION;
        view->option[2] = TITLE_THEATER;
        view->rows = *(const volatile unsigned *)(state + 0x4c54) ? 3 : 2;
    } else if (menu[0x4c31]) {
        /* The Vita's existing Mission Mode handler offers Solo. */
        view->option[0] = TITLE_SOLO;
        view->rows = 1;
    } else {
        view->option[0] = TITLE_NEW;
        view->option[1] = TITLE_CONTINUE;
        view->rows = menu[0x4c53] ? 2 : 1;
    }
    if (view->cursor >= view->rows)
        view->cursor = 0;
    return 1;
}
