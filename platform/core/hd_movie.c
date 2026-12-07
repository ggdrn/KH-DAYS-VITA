#include "hd_movie.h"

#include "config.h"
#include "log.h"
#include "audio/audio_out.h"
#include "stb_image.h"

#include <ctype.h>
#include <malloc.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <psp2/audioout.h>
#include <psp2/avplayer.h>
#include <psp2/ctrl.h>
#include <psp2/display.h>
#include <psp2/gxm.h>
#include <psp2/io/stat.h>
#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/sysmem.h>
#include <psp2/kernel/threadmgr.h>
#include <psp2/sysmodule.h>
#include <vitaGL.h>

#define PATH_SIZE 128
#define MAX_CLIPS 8
#define VIDEO_BUFFERS 5
#define START_TIMEOUT_US 5000000

enum { IDLE, QUEUED, PLAYED, SKIPPED, FAILED };
enum { CLIP_FAILED, CLIP_ENDED, CLIP_SKIPPED };
static int s_request;
static char s_completed_movie[8];
static struct {
    char paths[MAX_CLIPS][PATH_SIZE];
    int count, skippable;
} s_course;

static void free_subtitles(MovieSubtitles *subtitles)
{
    if (subtitles->texture)
        glDeleteTextures(1, &subtitles->texture);
    free(subtitles->lines);
    *subtitles = (MovieSubtitles){0};
}

#define SUBTITLE_DIR KH_MOVIE_DIR "/subtitles"

static int load_subtitle_language(const char *movie, const char *language, MovieSubtitles *subtitles)
{
    const char *stem = strrchr(movie, '/') + 1;
    const size_t stem_len = strcspn(stem, "_.");
    char path[PATH_SIZE];
    snprintf(path, sizeof(path), SUBTITLE_DIR "/%s/%.*s.txt", language, (int)stem_len, stem);
    FILE *manifest = fopen(path, "r");
    if (!manifest)
        return 0;

    /* The converter names an excerpt <stem>_<start>_<end> and uses p for the decimal point. */
    if (stem[stem_len] == '_') {
        char seconds[16];
        const char *start = stem + stem_len + 1;
        const size_t len = strcspn(start, "_");
        if (len < sizeof(seconds) && start[len] == '_') {
            memcpy(seconds, start, len);
            seconds[len] = '\0';
            char *decimal = strchr(seconds, 'p');
            if (decimal)
                *decimal = '.';
            subtitles->start_ms = (uint64_t)(strtod(seconds, NULL) * 1000.0 + 0.5);
        }
    }

    size_t capacity = 0;
    char buffer[256], atlas[64] = "";
    while (fgets(buffer, sizeof(buffer), manifest)) {
        if (sscanf(buffer, "picture %d %d", &subtitles->picture_w, &subtitles->picture_h) == 2 ||
            sscanf(buffer, "rate %d", &subtitles->rate) == 1 ||
            sscanf(buffer, "atlas %63s", atlas) == 1)
            continue;
        MovieSubtitleLine line = {0};
        const int fields = sscanf(buffer, "line %d %d %d %d %d %d %d %d %d %d",
                                  &line.first, &line.end, &line.x, &line.y, &line.u, &line.v,
                                  &line.w, &line.h, &line.fade_in, &line.fade_out);
        if ((fields != 8 && fields != 10) || line.first < 0 || line.end <= line.first ||
            line.u < 0 || line.v < 0 || line.w <= 0 || line.h <= 0)
            continue;
        if (subtitles->count == capacity) {
            capacity = capacity ? 2 * capacity : 32;
            MovieSubtitleLine *lines = realloc(subtitles->lines, capacity * sizeof(*lines));
            if (!lines) {
                free_subtitles(subtitles);
                break;
            }
            subtitles->lines = lines;
        }
        subtitles->lines[subtitles->count++] = line;
    }
    fclose(manifest);

    if (subtitles->count && subtitles->picture_w > 0 && subtitles->picture_h > 0 &&
        subtitles->rate > 0 && subtitles->rate <= 120 && atlas[0] && !strpbrk(atlas, "/\\:")) {
        snprintf(path, sizeof(path), SUBTITLE_DIR "/%s/%s", language, atlas);
        int w, h;
        if (stbi_info(path, &w, &h, NULL) && w > 0 && h > 0 && w <= 2048 && h <= 2048) {
            unsigned char *rgba = stbi_load(path, &w, &h, NULL, 4);
            if (rgba) {
                subtitles->atlas_w = w;
                subtitles->atlas_h = h;
                glActiveTexture(GL_TEXTURE0);
                glGenTextures(1, &subtitles->texture);
                if (subtitles->texture) {
                    glBindTexture(GL_TEXTURE_2D, subtitles->texture);
                    glGetError();
                    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, rgba);
                    if (glGetError() != GL_NO_ERROR)
                        free_subtitles(subtitles);
                    else {
                        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
                        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
                    }
                }
                stbi_image_free(rgba);
            }
        }
    }
    if (subtitles->texture) {
        LOG("movie: %u %s subtitle lines from %s", (unsigned)subtitles->count, language, path);
        return 1;
    } else {
        LOG("movie: could not load %s subtitles for %s", language, movie);
        free_subtitles(subtitles);
        return 0;
    }
}

static void load_subtitles(const char *movie, MovieSubtitles *subtitles)
{
    static const char *const languages[] = {"en", "fr", "de", "it", "es"};
    if (load_subtitle_language(movie, "pt-br", subtitles))
        return;

    int language = kh_config.language - 1;
    if (language < 0 || language >= (int)(sizeof(languages) / sizeof(languages[0])))
        language = 0;
    FILE *selection = fopen(SUBTITLE_DIR "/official-language.txt", "r");
    if (selection) {
        char code[16];
        if (fscanf(selection, "%15s", code) == 1)
            for (int i = 0; i < (int)(sizeof(languages) / sizeof(languages[0])); ++i)
                if (strcmp(code, languages[i]) == 0)
                    language = i;
        fclose(selection);
    }
    load_subtitle_language(movie, languages[language], subtitles);
}

/* Each filename is a stem selected by the extractor, with a baked-in time range when needed. */
static int movie_path(char path[PATH_SIZE], const char *stem)
{
    SceIoStat stat;
    for (const unsigned char *c = (const unsigned char *)stem; *c; ++c)
        if (!isalnum(*c) && *c != '_')
            return 0;
    const int length = snprintf(path, PATH_SIZE, KH_MOVIE_DIR "/%s.mp4", stem);
    return length > 0 && length < PATH_SIZE && sceIoGetstat(path, &stat) >= 0 &&
           SCE_S_ISREG(stat.st_mode) && stat.st_size > 0;
}

static int find_course(const char *key, const char *fallback)
{
    FILE *manifest = fopen(KH_MOVIE_DIR "/scenes.txt", "r");
    int count = 0;
    if (manifest) {
        char line[256];
        while (fgets(line, sizeof(line), manifest)) {
            char *save;
            const char *entry = strtok_r(line, " \t\r\n", &save);
            if (!entry || strcmp(key, entry) != 0)
                continue;
            const char *first = strtok_r(NULL, " \t\r\n", &save);
            if (first && strcmp(first, "skip") == 0) {
                const char *previous = strtok_r(NULL, " \t\r\n", &save);
                fclose(manifest);
                if (previous && strcmp(previous, s_completed_movie) == 0) {
                    s_completed_movie[0] = '\0';
                    return -1;
                }
                return 0;
            }
            for (const char *stem = first; stem;
                 stem = strtok_r(NULL, " \t\r\n", &save)) {
                if (count == MAX_CLIPS || !movie_path(s_course.paths[count], stem)) {
                    count = 0;
                    break;
                }
                ++count;
            }
            /* A mapped range must be used in full or the original scene should play. */
            fclose(manifest);
            return count;
        }
        fclose(manifest);
    }
    return fallback && movie_path(s_course.paths[0], fallback);
}

/* Returns -1 when the map says the preceding HD movie already showed this event. */
int kh_hd_movie_begin(const char *key, const char *fallback, int skippable)
{
    if (__atomic_load_n(&s_request, __ATOMIC_ACQUIRE) != IDLE)
        return 0;
    s_course.count = find_course(key, fallback);
    if (fallback)
        s_completed_movie[0] = '\0';
    if (s_course.count <= 0)
        return s_course.count;
    s_course.skippable = skippable;
    __atomic_store_n(&s_request, QUEUED, __ATOMIC_RELEASE);
    return 1;
}

static int wait_for_video(const char *fallback)
{
    int result;
    while ((result = __atomic_load_n(&s_request, __ATOMIC_ACQUIRE)) == QUEUED)
        sceKernelDelayThread(1000);
    __atomic_store_n(&s_request, IDLE, __ATOMIC_RELEASE);
    if (result == PLAYED && fallback)
        snprintf(s_completed_movie, sizeof(s_completed_movie), "%s", fallback);
    return result == PLAYED || result == SKIPPED;
}

int kh_hd_movie_play(const char *key, int skippable)
{
    const int request = kh_hd_movie_begin(key, NULL, skippable);
    return request < 0 || (request > 0 && wait_for_video(NULL));
}

int kh_hd_movie_skip_button(int native_start)
{
    const int state = __atomic_load_n(&s_request, __ATOMIC_ACQUIRE);
    if (state == SKIPPED)
        return 1;
    if (state == QUEUED)
        return 0;  /* the player sees Start first and then asks the native movie to skip */
    return native_start;
}

void kh_hd_movie_wait(const char *fallback)
{
    wait_for_video(fallback);
}

static void *alloc_cpu(void *ctx, uint32_t alignment, uint32_t size)
{
    (void)ctx;
    return memalign(alignment, size);
}

static void free_cpu(void *ctx, void *data)
{
    (void)ctx;
    free(data);
}

static void *alloc_frame(void *ctx, uint32_t alignment, uint32_t size)
{
    (void)ctx;
    (void)alignment;
    const uint32_t page = 1024 * 1024;
    size = (size + page - 1) & ~(page - 1);
    SceUID block = sceKernelAllocMemBlock("kh_movie_frame",
                                        SCE_KERNEL_MEMBLOCK_TYPE_USER_MAIN_PHYCONT_NC_RW,
                                        size, NULL);
    if (block < 0) {
        LOG("movie: frame allocation of %u bytes failed (%08x)", (unsigned)size, block);
        return NULL;
    }
    void *base;
    if (sceKernelGetMemBlockBase(block, &base) < 0 ||
        sceGxmMapMemory(base, size, SCE_GXM_MEMORY_ATTRIB_RW) < 0) {
        sceKernelFreeMemBlock(block);
        return NULL;
    }
    return base;
}

static void free_frame(void *ctx, void *data)
{
    (void)ctx;
    SceUID block = sceKernelFindMemBlockByAddr(data, 0);
    sceGxmUnmapMemory(data);
    if (block >= 0)
        sceKernelFreeMemBlock(block);
}

typedef struct {
    SceAvPlayerHandle player;
    int port;
    int stop;
} MovieAudio;

static int movie_audio(SceSize args, void *arg)
{
    (void)args;
    MovieAudio *audio = *(MovieAudio **)arg;
    while (!__atomic_load_n(&audio->stop, __ATOMIC_ACQUIRE)) {
        SceAvPlayerFrameInfo frame;
        if (sceAvPlayerIsActive(audio->player) && sceAvPlayerGetAudioData(audio->player, &frame)) {
            if (frame.details.audio.size >= 1024 * 2 * sizeof(int16_t) &&
                frame.details.audio.channelCount == 2 && frame.details.audio.sampleRate == 48000)
                sceAudioOutOutput(audio->port, frame.pData);
        } else {
            sceKernelDelayThread(1000);
        }
    }
    return 0;
}

static unsigned buttons(void)
{
    SceCtrlData pad = {0};
    sceCtrlPeekBufferPositive(0, &pad, 1);
    return pad.buttons;
}

static int play_clip(const char *path, int skippable)
{
    SceAvPlayerInitData init = {0};
    init.memoryReplacement.allocate = alloc_cpu;
    init.memoryReplacement.deallocate = free_cpu;
    init.memoryReplacement.allocateTexture = alloc_frame;
    init.memoryReplacement.deallocateTexture = free_frame;
    init.basePriority = 0xa0;
    init.numOutputVideoFrameBuffers = VIDEO_BUFFERS;
    init.autoStart = true;
    const SceAvPlayerHandle player = sceAvPlayerInit(&init);
    /* On the console this handle is a user-space pointer, even though VitaSDK
     * declares it as int. SCE status codes occupy a separate address range. */
    if (player == 0 || player == -1 || ((uint32_t)player >> 24) == 0x80) {
        LOG("movie: AvPlayer init failed (%08x)", player);
        return CLIP_FAILED;
    }

    MovieSubtitles subtitles = {0};
    load_subtitles(path, &subtitles);

    LOG("movie: opening %s (player %08x)", path, (unsigned)player);
    log_flush();
    int outcome = CLIP_FAILED;
    const int source = sceAvPlayerAddSource(player, path);
    if (source < 0) {
        LOG("movie: could not open %s (%08x)", path, source);
        free_subtitles(&subtitles);
        sceAvPlayerClose(player);
        return CLIP_FAILED;
    }

    MovieAudio audio = { .player = player };
    audio.port = sceAudioOutOpenPort(SCE_AUDIO_OUT_PORT_TYPE_MAIN, 1024, 48000, SCE_AUDIO_OUT_MODE_STEREO);
    SceUID thread = -1;
    if (audio.port >= 0) {
        int level = kh_config.volume * SCE_AUDIO_VOLUME_0DB / 100;
        int volume[2] = {level, level};
        sceAudioOutSetVolume(audio.port, SCE_AUDIO_VOLUME_FLAG_L_CH | SCE_AUDIO_VOLUME_FLAG_R_CH, volume);
        thread = sceKernelCreateThread("kh_movie_audio", movie_audio, 0x10000100 - 18, 0x4000, 0,
                                      SCE_KERNEL_CPU_MASK_USER_2, NULL);
        MovieAudio *arg = &audio;
        if (thread >= 0 && sceKernelStartThread(thread, sizeof(arg), &arg) < 0) {
            sceKernelDeleteThread(thread);
            thread = -1;
        }
    }
    if (thread < 0)
        LOG("movie: audio output unavailable for %s", path);

    unsigned old = buttons();
    const uint64_t until = sceKernelGetProcessTimeWide() + START_TIMEOUT_US;
    SceAvPlayerFrameInfo picture = {0};
    int paused = 0;
    for (;;) {
        const unsigned pressed = buttons();
        const unsigned edges = pressed & ~old;
        old = pressed;
        if (picture.pData && skippable && (edges & SCE_CTRL_START)) {
            outcome = CLIP_SKIPPED;
            break;
        }
        if (picture.pData && (edges & SCE_CTRL_SELECT)) {
            const int status = paused ? sceAvPlayerResume(player) : sceAvPlayerPause(player);
            if (status >= 0)
                paused = !paused;
        }

        if (!paused) {
            const int active = sceAvPlayerIsActive(player);
            if (active) {
                SceAvPlayerFrameInfo frame;
                if (sceAvPlayerGetVideoData(player, &frame)) {
                    if (!picture.pData) {
                        LOG("movie: first frame %ux%u", (unsigned)frame.details.video.width,
                            (unsigned)frame.details.video.height);
                        log_flush();
                    }
                    picture = frame;
                }
            } else if (picture.pData) {
                outcome = CLIP_ENDED;
                break;
            }
        }
        if (!picture.pData && sceKernelGetProcessTimeWide() >= until)
            break;
        video_draw_movie(picture.pData, picture.details.video.width, picture.details.video.height,
                         &subtitles, picture.timeStamp);
        sceDisplayWaitVblankStart();
    }

    __atomic_store_n(&audio.stop, 1, __ATOMIC_RELEASE);
    if (thread >= 0) {
        sceKernelWaitThreadEnd(thread, NULL, NULL);
        sceKernelDeleteThread(thread);
    }
    if (audio.port >= 0)
        sceAudioOutReleasePort(audio.port);
    /* AvPlayer owns the frames submitted to GXM. */
    glFinish();
    free_subtitles(&subtitles);
    sceAvPlayerStop(player);
    sceAvPlayerClose(player);
    LOG("movie: %s result %d", path, outcome);
    log_flush();
    return outcome;
}

void kh_hd_movie_service(void)
{
    if (__atomic_load_n(&s_request, __ATOMIC_ACQUIRE) != QUEUED)
        return;

    static int module_loaded;
    int result = FAILED;
    if (!module_loaded) {
        const int status = sceSysmoduleLoadModule(SCE_SYSMODULE_AVPLAYER);
        if (status < 0) {
            LOG("movie: AVPLAYER module unavailable (%08x)", status);
            goto done;
        }
        module_loaded = 1;
    }
    audio_out_mute_movie(1);
    for (int i = 0; i < s_course.count; ++i) {
        const int outcome = play_clip(s_course.paths[i], s_course.skippable);
        if (outcome == CLIP_FAILED)
            break;
        if (outcome == CLIP_SKIPPED) {
            result = SKIPPED;
            break;
        }
        if (i + 1 == s_course.count)
            result = PLAYED;
    }
    audio_out_mute_movie(0);

done:
    __atomic_store_n(&s_request, result, __ATOMIC_RELEASE);
}
