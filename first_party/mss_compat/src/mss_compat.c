#include "mss_compat.h"

#include <stdlib.h>

#include <SDL3/SDL.h>
#include <SDL3_mixer/SDL_mixer.h>

struct AUDIO {
    MIX_Audio* audio;
    MIX_Track* track;
};

struct STREAM {
    MIX_Audio* audio;
    MIX_Track* track;
    int loops;
};

static MIX_Mixer* mixer;
static bool mss_compat_initialized = false;

void AILCALL AIL_close_stream(HSTREAM stream)
{
    if (stream == NULL) {
        return;
    }

    if (stream->track != NULL) {
        MIX_DestroyTrack(stream->track);
    }
    if (stream->audio != NULL) {
        MIX_DestroyAudio(stream->audio);
    }
    free(stream);
}

int AILCALL AIL_digital_handle_reacquire(HDIGDRIVER drvr)
{
    (void)drvr;
    if (mixer != NULL) {
        MIX_SetMixerGain(mixer, 1.0f);
    }
    return 1;
}

int AILCALL AIL_digital_handle_release(HDIGDRIVER drvr)
{
    (void)drvr;
    if (mixer != NULL) {
        MIX_SetMixerGain(mixer, 0.0f);
    }
    return 1;
}

HSTREAM AILCALL AIL_open_stream(HDIGDRIVER dig, const char* filename, int stream_mem)
{
    (void)dig;
    (void)stream_mem;

    if (mixer == NULL || filename == NULL) {
        return NULL;
    }

    MIX_Audio* audio = MIX_LoadAudio(mixer, filename, false);
    if (audio == NULL) {
        return NULL;
    }

    MIX_Track* track = MIX_CreateTrack(mixer);
    if (track == NULL) {
        MIX_DestroyAudio(audio);
        return NULL;
    }

    HSTREAM stream = malloc(sizeof(*stream));
    if (stream == NULL) {
        MIX_DestroyTrack(track);
        MIX_DestroyAudio(audio);
        return NULL;
    }

    stream->track = track;
    stream->audio = audio;
    stream->loops = 1;
    MIX_SetTrackAudio(stream->track, stream->audio);
    return stream;
}

void AILCALL AIL_quick_handles(HDIGDRIVER* pdig, HMDIDRIVER* pmdi, HDLSDEVICE* pdls)
{
    if (pdig != NULL) {
        *pdig = NULL;
    }

    if (pmdi != NULL) {
        *pmdi = NULL;
    }

    if (pdls != NULL) {
        *pdls = NULL;
    }
}

HAUDIO AILCALL AIL_quick_load_mem(void const* mem, unsigned size)
{
    if (mixer == NULL || mem == NULL || size == 0) {
        return NULL;
    }

    MIX_Audio* mix_audio = MIX_LoadAudio_IO(mixer, SDL_IOFromConstMem(mem, size), true, true);
    if (mix_audio == NULL) {
        return NULL;
    }

    MIX_Track* track = MIX_CreateTrack(mixer);
    if (track == NULL) {
        MIX_DestroyAudio(mix_audio);
        return NULL;
    }

    HAUDIO audio = malloc(sizeof(*audio));
    if (audio == NULL) {
        MIX_DestroyTrack(track);
        MIX_DestroyAudio(mix_audio);
        return NULL;
    }

    audio->track = track;
    audio->audio = mix_audio;
    MIX_SetTrackAudio(audio->track, audio->audio);
    return audio;
}

int AILCALL AIL_quick_play(HAUDIO audio, unsigned loop_count)
{
    SDL_PropertiesID props;
    bool ret;
    Sint64 loops;

    if (audio == NULL || audio->track == NULL) {
        return 0;
    }

    loops = (loop_count == 0) ? -1 : (Sint64)(loop_count - 1);

    props = SDL_CreateProperties();
    SDL_SetNumberProperty(props, MIX_PROP_PLAY_LOOPS_NUMBER, loops);
    ret = MIX_PlayTrack(audio->track, props);
    SDL_DestroyProperties(props);

    return ret ? 1 : 0;
}

void AILCALL AIL_quick_set_volume(HAUDIO audio, int volume, int extravol)
{
    MIX_StereoGains gains;

    if (audio == NULL || audio->track == NULL) {
        return;
    }

    MIX_SetTrackGain(audio->track, (float)volume / 128.0f);

    if (extravol < 0) {
        extravol = 0;
    } else if (extravol > 127) {
        extravol = 127;
    }

    if (extravol < 64) {
        gains.left = 1.0f;
        gains.right = (float)extravol / 64.0f;
    } else {
        gains.left = (float)(127 - extravol) / 63.0f;
        gains.right = 1.0f;
    }

    MIX_SetTrackStereo(audio->track, &gains);
}

void AILCALL AIL_quick_shutdown(void)
{
    if (mixer != NULL) {
        MIX_DestroyMixer(mixer);
        mixer = NULL;
    }
}

int AILCALL AIL_quick_startup(int use_digital, int use_MIDI, unsigned output_rate, int output_bits, int output_channels)
{
    mixer = MIX_CreateMixerDevice(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, NULL);
    if (mixer == NULL) {
        return 0;
    }

    return 1;
}

int AILCALL AIL_quick_status(HAUDIO audio)
{
    if (MIX_TrackPlaying(audio->track)) {
        return QSTAT_PLAYING;
    } else if (MIX_GetTrackRemaining(audio->track) == 0) {
        return QSTAT_DONE;
    } else {
        return 0;
    }
}

void AILCALL AIL_quick_unload(HAUDIO audio)
{
    MIX_DestroyTrack(audio->track);
    MIX_DestroyAudio(audio->audio);
    free(audio);
}

void AILCALL AIL_set_stream_loop_count(HSTREAM stream, int count)
{
    stream->loops = count;
}

void AILCALL AIL_set_stream_volume(HSTREAM stream, int volume)
{
    MIX_SetTrackGain(stream->track, (float)volume / 128.0f);
}

void AILCALL AIL_start_stream(HSTREAM stream)
{
    Sint64 loops;
    SDL_PropertiesID props;

    if (stream == NULL || stream->track == NULL) {
        return;
    }

    loops = (stream->loops == 0) ? -1 : (Sint64)(stream->loops - 1);
    props = SDL_CreateProperties();
    SDL_SetNumberProperty(props, MIX_PROP_PLAY_LOOPS_NUMBER, loops);
    MIX_PlayTrack(stream->track, props);
    SDL_DestroyProperties(props);
}

int AILCALL AIL_stream_status(HSTREAM stream)
{
    if (stream != NULL && stream->track != NULL && MIX_TrackPlaying(stream->track)) {
        return SMP_PLAYING;
    } else {
        return 0;
    }
}

bool mss_compat_init(void)
{
    if (!MIX_Init()) {
        return false;
    }

    mss_compat_initialized = true;
    return true;
}

void mss_compat_exit(void)
{
    if (mss_compat_initialized) {
        MIX_Quit();
        mss_compat_initialized = false;
    }
}
