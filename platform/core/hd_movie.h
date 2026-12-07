#ifndef KH_HD_MOVIE_H
#define KH_HD_MOVIE_H

#include "paths.h"
#include <stddef.h>
#include <stdint.h>

#define KH_MOVIE_DIR KH_DATA_DIR "/movie"

typedef struct {
    int first, end, x, y, u, v, w, h;
    int fade_in, fade_out;
} MovieSubtitleLine;

typedef struct {
    MovieSubtitleLine *lines;
    size_t count;
    unsigned texture;
    int picture_w, picture_h, atlas_w, atlas_h, rate;
    uint64_t start_ms;
} MovieSubtitles;

/* Game thread requests playback. The display thread owns AvPlayer and GL. */
int kh_hd_movie_play(const char *key, int skippable);
int kh_hd_movie_begin(const char *key, const char *fallback, int skippable);
int kh_hd_movie_skip_button(int native_start);
void kh_hd_movie_wait(const char *fallback);
void kh_hd_movie_service(void);
void video_draw_movie(const void *pixels, unsigned width, unsigned height,
                      const MovieSubtitles *subtitles, uint64_t time_ms);

#endif
