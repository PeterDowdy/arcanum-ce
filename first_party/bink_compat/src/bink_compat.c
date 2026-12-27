#include "bink_compat.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN 1
#include <windows.h>
#else
#include <signal.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#endif

typedef void(BINKCALL* BINKCLOSE)(HBINK);
typedef int(BINKCALL* BINKCOPYTOBUFFER)(HBINK, void*, int, unsigned, unsigned, unsigned, unsigned);
typedef int(BINKCALL* BINKDDSURFACETYPE)(void*);
typedef int(BINKCALL* BINKDOFRAME)(HBINK);
typedef void(BINKCALL* BINKNEXTFRAME)(HBINK);
typedef HBINK(BINKCALL* BINKOPEN)(const char*, unsigned);
typedef BINKSNDOPEN(BINKCALL* BINKOPENMILES)(void*);
typedef int(BINKCALL* BINKSETSOUNDSYSTEM)(BINKSNDSYSOPEN, void*);
typedef void(BINKCALL* BINKSETSOUNDTRACK)(unsigned);
typedef int(BINKCALL* BINKWAIT)(HBINK);

#if defined(_WIN32) && !defined(_WIN64)
static HMODULE binkw32;
#endif

static BINKCLOSE _BinkClose;
static BINKCOPYTOBUFFER _BinkCopyToBuffer;
static BINKDDSURFACETYPE _BinkDDSurfaceType;
static BINKDOFRAME _BinkDoFrame;
static BINKNEXTFRAME _BinkNextFrame;
static BINKOPEN _BinkOpen;
static BINKOPENMILES _BinkOpenMiles;
static BINKSETSOUNDSYSTEM _BinkSetSoundSystem;
static BINKSETSOUNDTRACK _BinkSetSoundTrack;
static BINKWAIT _BinkWait;

/* Cross-platform FFmpeg-backed Bink1 fallback (Linux, macOS, 64-bit Windows). */

static BINKSNDOPEN g_snd_open = NULL;
static unsigned g_sound_track = 0;

typedef struct BinkFfmpeg {
    BINK base;
    uint32_t fps_num;
    uint32_t fps_den;
    uint32_t num_audio_tracks;
    uint64_t start_time_ms;
    FILE* video_pipe;
    FILE* audio_pipe;
#ifndef _WIN32
    pid_t video_pid;
    pid_t audio_pid;
#endif
    uint8_t* frame_buf;
    size_t frame_bytes;
    bool has_frame;
    BINKSND snd;
    bool snd_open;
    size_t audio_bytes_per_frame;
} BinkFfmpeg;

static uint64_t bink_now_ms(void)
{
#ifdef _WIN32
    return (uint64_t)GetTickCount64();
#else
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000ULL + (uint64_t)(ts.tv_nsec / 1000000L);
#endif
}

static uint32_t read_le32(const uint8_t* p)
{
    return (uint32_t)p[0]
        | ((uint32_t)p[1] << 8)
        | ((uint32_t)p[2] << 16)
        | ((uint32_t)p[3] << 24);
}

#ifndef _WIN32
static FILE* spawn_ffmpeg_pipe(char* const argv[], pid_t* out_pid)
{
    int pipefd[2];
    if (pipe(pipefd) != 0) {
        return NULL;
    }

    pid_t pid = fork();
    if (pid < 0) {
        close(pipefd[0]);
        close(pipefd[1]);
        return NULL;
    }

    if (pid == 0) {
        close(pipefd[0]);
        dup2(pipefd[1], STDOUT_FILENO);
        close(pipefd[1]);
        FILE* devnull = fopen("/dev/null", "wb");
        if (devnull != NULL) {
            dup2(fileno(devnull), STDERR_FILENO);
            fclose(devnull);
        }
        execvp("ffmpeg", argv);
        _exit(127);
    }

    close(pipefd[1]);
    FILE* f = fdopen(pipefd[0], "rb");
    if (f == NULL) {
        close(pipefd[0]);
        kill(pid, SIGTERM);
        waitpid(pid, NULL, 0);
        return NULL;
    }

    *out_pid = pid;
    return f;
}

static void close_ffmpeg_pipe(FILE** pipe_ptr, pid_t* pid_ptr)
{
    if (*pipe_ptr != NULL) {
        fclose(*pipe_ptr);
        *pipe_ptr = NULL;
    }
    if (*pid_ptr > 0) {
        kill(*pid_ptr, SIGKILL);
        waitpid(*pid_ptr, NULL, 0);
        *pid_ptr = -1;
    }
}
#endif

static void bink_ffmpeg_close(HBINK bnk)
{
    BinkFfmpeg* b = (BinkFfmpeg*)bnk;
    if (b == NULL) {
        return;
    }

    if (b->snd_open && b->snd.Close != NULL) {
        b->snd.Close(&b->snd);
        b->snd_open = false;
    }

#ifdef _WIN32
    if (b->video_pipe != NULL) {
        _pclose(b->video_pipe);
        b->video_pipe = NULL;
    }
    if (b->audio_pipe != NULL) {
        _pclose(b->audio_pipe);
        b->audio_pipe = NULL;
    }
#else
    close_ffmpeg_pipe(&b->video_pipe, &b->video_pid);
    close_ffmpeg_pipe(&b->audio_pipe, &b->audio_pid);
#endif

    free(b->frame_buf);
    free(b);
}

static HBINK bink_ffmpeg_open(const char* name, unsigned flags)
{
    if (name == NULL) {
        return NULL;
    }

    char path_buf[1024];
    size_t nlen = strlen(name);
    if (nlen >= sizeof(path_buf)) {
        return NULL;
    }
    memcpy(path_buf, name, nlen + 1);
#ifndef _WIN32
    for (size_t i = 0; i < nlen; i++) {
        if (path_buf[i] == '\\') {
            path_buf[i] = '/';
        }
    }
#endif

    FILE* hdr_file = fopen(path_buf, "rb");
    if (hdr_file == NULL) {
        return NULL;
    }

    uint8_t hdr[44];
    size_t nread = fread(hdr, 1, sizeof(hdr), hdr_file);
    fclose(hdr_file);
    if (nread < sizeof(hdr) || hdr[0] != 'B' || hdr[1] != 'I' || hdr[2] != 'K') {
        return NULL;
    }

    uint32_t num_frames = read_le32(hdr + 8);
    uint32_t width = read_le32(hdr + 20);
    uint32_t height = read_le32(hdr + 24);
    uint32_t fps_num = read_le32(hdr + 28);
    uint32_t fps_den = read_le32(hdr + 32);
    uint32_t num_audio_tracks = read_le32(hdr + 40);

    if (width == 0 || height == 0 || num_frames == 0 || width > 4096 || height > 4096) {
        return NULL;
    }
    if (fps_num == 0 || fps_den == 0) {
        fps_num = 15;
        fps_den = 1;
    }

    BinkFfmpeg* b = (BinkFfmpeg*)calloc(1, sizeof(*b));
    if (b == NULL) {
        return NULL;
    }

    b->base.Width = width;
    b->base.Height = height;
    b->base.Frames = num_frames;
    b->base.FrameNum = 1;
    b->fps_num = fps_num;
    b->fps_den = fps_den;
    b->num_audio_tracks = num_audio_tracks;
    b->frame_bytes = (size_t)width * (size_t)height * 4;
    b->frame_buf = (uint8_t*)calloc(1, b->frame_bytes);
#ifndef _WIN32
    b->video_pid = -1;
    b->audio_pid = -1;
#endif
    if (b->frame_buf == NULL) {
        free(b);
        return NULL;
    }

#ifdef _WIN32
    char vcmd[1536];
    snprintf(vcmd, sizeof(vcmd),
        "ffmpeg -v error -i \"%s\" -map 0:v:0 -f rawvideo -pix_fmt bgra pipe:1",
        path_buf);
    b->video_pipe = _popen(vcmd, "rb");
#else
    char* vargv[] = {
        "ffmpeg", "-v", "error", "-i", path_buf,
        "-map", "0:v:0", "-f", "rawvideo", "-pix_fmt", "bgra", "pipe:1", NULL
    };
    b->video_pipe = spawn_ffmpeg_pipe(vargv, &b->video_pid);
#endif
    if (b->video_pipe == NULL) {
        bink_ffmpeg_close(&b->base);
        return NULL;
    }

    if (num_audio_tracks > 0 && g_snd_open != NULL) {
        unsigned track_idx = ((flags & BINKSNDTRACK) != 0 && g_sound_track < num_audio_tracks)
            ? g_sound_track
            : 0;
        char amap[32];
        snprintf(amap, sizeof(amap), "0:a:%u", track_idx);

        if (g_snd_open(&b->snd, 44100, 16, 2, 0, &b->base) != 0) {
            b->snd_open = true;
            /* 44100 Hz * 2 channels * 2 bytes/sample = 176400 bytes/sec */
            size_t bpf = (size_t)((176400ULL * (uint64_t)fps_den) / (uint64_t)fps_num);
            b->audio_bytes_per_frame = (bpf & ~(size_t)3);

#ifdef _WIN32
            char acmd[1536];
            snprintf(acmd, sizeof(acmd),
                "ffmpeg -v error -i \"%s\" -map %s -f s16le -ac 2 -ar 44100 pipe:1",
                path_buf, amap);
            b->audio_pipe = _popen(acmd, "rb");
#else
            char* aargv[] = {
                "ffmpeg", "-v", "error", "-i", path_buf,
                "-map", amap, "-f", "s16le", "-ac", "2", "-ar", "44100", "pipe:1", NULL
            };
            b->audio_pipe = spawn_ffmpeg_pipe(aargv, &b->audio_pid);
#endif
        }
    }

    b->start_time_ms = bink_now_ms();
    return &b->base;
}

static int bink_ffmpeg_wait(HBINK bnk)
{
    BinkFfmpeg* b = (BinkFfmpeg*)bnk;
    if (b == NULL) {
        return 0;
    }

    uint64_t elapsed = bink_now_ms() - b->start_time_ms;
    uint64_t target = ((uint64_t)(b->base.FrameNum - 1) * 1000ULL * (uint64_t)b->fps_den) / (uint64_t)b->fps_num;
    return (elapsed < target) ? 1 : 0;
}

static int bink_ffmpeg_do_frame(HBINK bnk)
{
    BinkFfmpeg* b = (BinkFfmpeg*)bnk;
    if (b == NULL || b->video_pipe == NULL) {
        return -1;
    }

    size_t got = fread(b->frame_buf, 1, b->frame_bytes, b->video_pipe);
    if (got == b->frame_bytes) {
        b->has_frame = true;
    } else {
        /* End of stream or ffmpeg missing: terminate cleanly at final frame. */
        b->base.FrameNum = b->base.Frames;
        return 0;
    }

    if (b->audio_pipe != NULL && b->snd_open && b->snd.Lock != NULL && b->snd.Unlock != NULL) {
        size_t remaining = b->audio_bytes_per_frame;
        while (remaining > 0) {
            u8* dst = NULL;
            u32 avail = 0;
            if (!b->snd.Lock(&b->snd, &dst, &avail) || dst == NULL || avail == 0) {
                break;
            }
            size_t to_read = remaining < (size_t)avail ? remaining : (size_t)avail;
            size_t aread = fread(dst, 1, to_read, b->audio_pipe);
            if (aread > 0) {
                b->snd.Unlock(&b->snd, (u32)aread);
                remaining -= aread;
            } else {
                b->snd.Unlock(&b->snd, 0);
#ifdef _WIN32
                _pclose(b->audio_pipe);
                b->audio_pipe = NULL;
#else
                close_ffmpeg_pipe(&b->audio_pipe, &b->audio_pid);
#endif
                break;
            }
        }
    }

    return 0;
}

static int bink_ffmpeg_copy_to_buffer(HBINK bnk, void* dest, int destpitch, unsigned destheight, unsigned destx, unsigned desty, unsigned flags)
{
    BinkFfmpeg* b = (BinkFfmpeg*)bnk;
    (void)flags;

    if (b == NULL || dest == NULL || !b->has_frame) {
        return -1;
    }

    unsigned copy_h = b->base.Height;
    if (desty + copy_h > destheight) {
        if (desty >= destheight) {
            return 0;
        }
        copy_h = destheight - desty;
    }

    size_t row_bytes = (size_t)b->base.Width * 4;
    const uint8_t* src = b->frame_buf;
    uint8_t* dst = (uint8_t*)dest + (size_t)desty * (size_t)destpitch + (size_t)destx * 4;

    for (unsigned y = 0; y < copy_h; y++) {
        memcpy(dst, src, row_bytes);
        src += row_bytes;
        dst += destpitch;
    }

    return 0;
}

static void bink_ffmpeg_next_frame(HBINK bnk)
{
    BinkFfmpeg* b = (BinkFfmpeg*)bnk;
    if (b != NULL && b->base.FrameNum < b->base.Frames) {
        b->base.FrameNum++;
    }
}

void BINKCALL BinkClose(HBINK bnk)
{
    if (_BinkClose != NULL) {
        _BinkClose(bnk);
    } else {
        bink_ffmpeg_close(bnk);
    }
}

int BINKCALL BinkCopyToBuffer(HBINK bnk, void* dest, int destpitch, unsigned destheight, unsigned destx, unsigned desty, unsigned flags)
{
    if (_BinkCopyToBuffer != NULL) {
        return _BinkCopyToBuffer(bnk, dest, destpitch, destheight, destx, desty, flags);
    } else {
        return bink_ffmpeg_copy_to_buffer(bnk, dest, destpitch, destheight, destx, desty, flags);
    }
}

int BINKCALL BinkDDSurfaceType(void* lpDDS)
{
    if (_BinkDDSurfaceType != NULL) {
        return _BinkDDSurfaceType(lpDDS);
    } else {
        return 3; /* BINKSURFACE32 */
    }
}

int BINKCALL BinkDoFrame(HBINK bnk)
{
    if (_BinkDoFrame != NULL) {
        return _BinkDoFrame(bnk);
    } else {
        return bink_ffmpeg_do_frame(bnk);
    }
}

void BINKCALL BinkNextFrame(HBINK bnk)
{
    if (_BinkNextFrame != NULL) {
        _BinkNextFrame(bnk);
    } else {
        bink_ffmpeg_next_frame(bnk);
    }
}

HBINK BINKCALL BinkOpen(const char* name, unsigned flags)
{
    if (_BinkOpen != NULL) {
        return _BinkOpen(name, flags);
    } else {
        return bink_ffmpeg_open(name, flags);
    }
}

BINKSNDOPEN BINKCALL BinkOpenMiles(void* param)
{
    if (_BinkOpenMiles != NULL) {
        return _BinkOpenMiles(param);
    } else {
        return NULL;
    }
}

int BINKCALL BinkSetSoundSystem(BINKSNDSYSOPEN open, void* param)
{
    if (_BinkSetSoundSystem != NULL) {
        return _BinkSetSoundSystem(open, param);
    } else {
        g_snd_open = (open != NULL) ? open(param) : NULL;
        return 1;
    }
}

void BINKCALL BinkSetSoundTrack(unsigned track)
{
    if (_BinkSetSoundTrack != NULL) {
        _BinkSetSoundTrack(track);
    } else {
        g_sound_track = track;
    }
}

int BINKCALL BinkWait(HBINK bnk)
{
    if (_BinkWait != NULL) {
        return _BinkWait(bnk);
    } else {
        return bink_ffmpeg_wait(bnk);
    }
}

bool bink_compat_init(void)
{
#if defined(_WIN32) && !defined(_WIN64)
    binkw32 = LoadLibraryA("binkw32.dll");
    if (binkw32 != NULL) {
        _BinkClose = (BINKCLOSE)GetProcAddress(binkw32, "_BinkClose@4");
        _BinkCopyToBuffer = (BINKCOPYTOBUFFER)GetProcAddress(binkw32, "_BinkCopyToBuffer@28");
        _BinkDDSurfaceType = (BINKDDSURFACETYPE)GetProcAddress(binkw32, "_BinkDDSurfaceType@4");
        _BinkDoFrame = (BINKDOFRAME)GetProcAddress(binkw32, "_BinkDoFrame@4");
        _BinkNextFrame = (BINKNEXTFRAME)GetProcAddress(binkw32, "_BinkNextFrame@4");
        _BinkOpen = (BINKOPEN)GetProcAddress(binkw32, "_BinkOpen@8");
        _BinkOpenMiles = (BINKOPENMILES)GetProcAddress(binkw32, "_BinkOpenMiles@4");
        _BinkSetSoundSystem = (BINKSETSOUNDSYSTEM)GetProcAddress(binkw32, "_BinkSetSoundSystem@8");
        _BinkSetSoundTrack = (BINKSETSOUNDTRACK)GetProcAddress(binkw32, "_BinkSetSoundTrack@4");
        _BinkWait = (BINKWAIT)GetProcAddress(binkw32, "_BinkWait@4");

        if (_BinkClose == NULL
            || _BinkCopyToBuffer == NULL
            || _BinkDDSurfaceType == NULL
            || _BinkDoFrame == NULL
            || _BinkNextFrame == NULL
            || _BinkOpen == NULL
            || _BinkOpenMiles == NULL
            || _BinkSetSoundSystem == NULL
            || _BinkSetSoundTrack == NULL
            || _BinkWait == NULL) {
            bink_compat_exit();
        }
    }
#endif

    return true;
}

void bink_compat_exit(void)
{
#if defined(_WIN32) && !defined(_WIN64)
    if (binkw32 != NULL) {
        FreeLibrary(binkw32);
        binkw32 = NULL;

        _BinkClose = NULL;
        _BinkCopyToBuffer = NULL;
        _BinkDDSurfaceType = NULL;
        _BinkDoFrame = NULL;
        _BinkNextFrame = NULL;
        _BinkOpen = NULL;
        _BinkOpenMiles = NULL;
        _BinkSetSoundSystem = NULL;
        _BinkSetSoundTrack = NULL;
        _BinkWait = NULL;
    }
#endif
    g_snd_open = NULL;
    g_sound_track = 0;
}
