#ifndef KH_TITLE_H
#define KH_TITLE_H

enum { TITLE_NONE, TITLE_CARD, TITLE_MENU };
enum { TITLE_STORY, TITLE_MISSION, TITLE_THEATER, TITLE_NEW, TITLE_CONTINUE, TITLE_SOLO };

typedef struct {
    int mode;
    int engine;             /* A = 0, B = 1 */
    unsigned rows, cursor;
    int option[3];
} KhTitleView;

int kh_title_read(KhTitleView *view);
/* Theater Mode (the title waits for its list and movies) and the opening movie (ov012: the
 * scene after New Game, or the title's attract run) -- game thread. */
int kh_title_theater(void);
int kh_title_opening(void);

#endif
