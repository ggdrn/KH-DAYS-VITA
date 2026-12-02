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

#endif
