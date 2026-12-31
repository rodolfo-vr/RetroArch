/*  RetroArch - A frontend for libretro.
 *
 *  RetroArch is free software: you can redistribute it and/or modify it under the terms
 *  of the GNU General Public License as published by the Free Software Found-
 *  ation, either version 3 of the License, or (at your option) any later version. */

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include <features/features_cpu.h>
#include <file/file_path.h>
#include <formats/rvorbis.h>
#include <formats/rwav.h>
#include <rthreads/rthreads.h>
#include <streams/file_stream.h>
#include <string/stdstring.h>

#include "menu_klang.h"
#include "../audio/audio_driver.h"
#include "../configuration.h"
#include "../retrorama.h"
#include "../runloop.h"
#include "../verbosity.h"

#if defined(HAVE_XAUDIO2) && defined(HAVE_THREADS)
#define KLANG_XAUDIO2
#include "../audio/drivers/xaudio.h"
#endif

#define KLANG_RATE       48000
#define KLANG_VOICES     4
#define KLANG_SETS       8                  /* folders retrorama/klang/1 and so on, a piece and its tones in each */
#define KLANG_ROUNDS     2                  /* so often a piece is played before the next one */
#define KLANG_TURN_US    2000000            /* it goes for the next one */
#define KLANG_AHEAD_US   15000000           /* and so long before that the next one is read */
#define KLANG_STEP_US    8000               /* of a fade */
#define KLANG_IN_US      1500000            /* the music comes */
#define KLANG_OUT_US     350000             /* and goes */
#define KLANG_START_US   700000             /* the same, into a game */
#define KLANG_BEAT_US    2000000            /* no frame for so long: the menu is not there */
#define KLANG_ALONE_US   INT64_C(600000000) /* nobody at the controller */
#define KLANG_REST_US    2500000            /* the longest tone and some more, then all of it stops */
#define KLANG_REPEAT_US  45000              /* a held direction: no more ticks than this */

typedef struct
{
   int16_t *pcm;    /* two channels */
   unsigned frames;
} klang_sound_t;

/* What the main thread says, under the lock; it is held for a few lines at most. */
static struct
{
   slock_t *lock;
   scond_t *cond;
   sthread_t *thread;
   retro_time_t beat;
   retro_time_t fade;    /* how long the next change of the music takes */
   float gain;
   unsigned tones;       /* a bit for each that is due */
   bool music;
   bool quit;
} kl;

/* Main thread */
static int8_t       kl_there;   /* 1 yes, -1 no, 0 not looked yet */
static retro_time_t kl_touched;
static retro_time_t kl_tick;

/* The thread's own */
static klang_sound_t kl_music;
static klang_sound_t kl_next;                          /* read already, comes after it */
static klang_sound_t kl_tone[KLANG_SETS][KLANG_TONES]; /* all of them stay: one may still be heard */
static bool kl_good[KLANG_SETS];                       /* there is music in this one */
static struct
{
   rvorbis *v;
   void *file;
   klang_sound_t s;
   unsigned at;
   int set;
   retro_time_t began;
} kl_l;

static const char * const kl_files[KLANG_TONES] = {
   "up.wav", "down.wav", "ok.wav", "cancel.wav", "notice.wav", "start.wav"
};

/* ---- the way out ---- */

#ifdef KLANG_XAUDIO2
static struct
{
   IXAudio2 *engine;
   IXAudio2MasteringVoice *master;
   IXAudio2SourceVoice *music;
   IXAudio2SourceVoice *voice[KLANG_VOICES];
   unsigned next;
   bool runs;
} kl_x;

static void kl_out_free(void)
{
   int i;
   if (kl_x.engine)
      IXAudio2_StopEngine(kl_x.engine);
   if (kl_x.music)
      IXAudio2SourceVoice_DestroyVoice(kl_x.music);
   for (i = 0; i < KLANG_VOICES; i++)
      if (kl_x.voice[i])
         IXAudio2SourceVoice_DestroyVoice(kl_x.voice[i]);
   if (kl_x.master)
      IXAudio2MasteringVoice_DestroyVoice(kl_x.master);
   if (kl_x.engine)
      IXAudio2_Release(kl_x.engine);
   memset(&kl_x, 0, sizeof(kl_x));
}

static bool kl_out_submit(IXAudio2SourceVoice *v, const klang_sound_t *s, bool loop)
{
   XAUDIO2_BUFFER b;
   memset(&b, 0, sizeof(b));
   b.Flags      = XAUDIO2_END_OF_STREAM;
   b.AudioBytes = s->frames * 2 * sizeof(int16_t);
   b.pAudioData = (const BYTE*)s->pcm;
   b.LoopCount  = loop ? XAUDIO2_LOOP_INFINITE : 0;
   return SUCCEEDED(IXAudio2SourceVoice_SubmitSourceBuffer(v, &b, NULL));
}

static bool kl_out_voice(IXAudio2SourceVoice **v)
{
   WAVEFORMATEX wf;
   memset(&wf, 0, sizeof(wf));
   wf.wFormatTag      = WAVE_FORMAT_PCM;
   wf.nChannels       = 2;
   wf.nSamplesPerSec  = KLANG_RATE;
   wf.wBitsPerSample  = 16;
   wf.nBlockAlign     = 4;
   wf.nAvgBytesPerSec = KLANG_RATE * 4;
   if (SUCCEEDED(IXAudio2_CreateSourceVoice(kl_x.engine, v, &wf,
         XAUDIO2_VOICE_NOSRC, XAUDIO2_DEFAULT_FREQ_RATIO, NULL, NULL, NULL)))
      return true;
   *v = NULL;
   return false;
}

/* The piece can be freed afterwards: only when its voice is gone nobody reads it any more */
static void kl_out_music_free(void)
{
   if (kl_x.music)
      IXAudio2SourceVoice_DestroyVoice(kl_x.music);
   kl_x.music = NULL;
}

static bool kl_out_open(void)
{
   int i;
   if (kl_x.engine)
      return true;
   if (FAILED(XAudio2Create(&kl_x.engine, 0, XAUDIO2_DEFAULT_PROCESSOR)))
   {
      kl_x.engine = NULL;
      return false;
   }
   if (FAILED(IXAudio2_CreateMasteringVoice(kl_x.engine, &kl_x.master,
         2, KLANG_RATE, 0, NULL, NULL, AudioCategory_GameEffects)))
      goto error;
   for (i = 0; i < KLANG_VOICES; i++)
      if (!kl_out_voice(&kl_x.voice[i]))
         goto error;
   kl_x.runs = true;
   return true;
error:
   kl_out_free();
   return false;
}

static bool kl_out_run(bool on)
{
   if (!on)
   {
      if (kl_x.engine && kl_x.runs)
      {
         XAUDIO2_PERFORMANCE_DATA perf;
         IXAudio2_GetPerformanceData(kl_x.engine, &perf);
         IXAudio2_StopEngine(kl_x.engine);
         RARCH_LOG("[Klang] Rests. %.2f %% of a core, %u dropouts.\n", perf.TotalCyclesSinceLastQuery
               ? 100.0 * (double)perf.AudioCyclesSinceLastQuery / (double)perf.TotalCyclesSinceLastQuery : 0.0,
               (unsigned)perf.GlitchesSinceEngineStarted);
      }
      kl_x.runs = false;
      return true;
   }
   if (!kl_out_open())
   {
      RARCH_WARN("[Klang] No way out for the sound of the menu.\n");
      return false;
   }
   if (!kl_x.runs && FAILED(IXAudio2_StartEngine(kl_x.engine)))
   {
      kl_out_free();
      return false;
   }
   kl_x.runs = true;
   return true;
}

static void kl_out_tone(const klang_sound_t *s, float gain)
{
   IXAudio2SourceVoice *v = kl_x.voice[kl_x.next];
   kl_x.next              = (kl_x.next + 1) % KLANG_VOICES;
   IXAudio2SourceVoice_Stop(v, 0, XAUDIO2_COMMIT_NOW);
   IXAudio2SourceVoice_FlushSourceBuffers(v);
   IXAudio2SourceVoice_SetVolume(v, gain, XAUDIO2_COMMIT_NOW);
   if (kl_out_submit(v, s, false))
      IXAudio2SourceVoice_Start(v, 0, XAUDIO2_COMMIT_NOW);
}

static void kl_out_tones_volume(float gain)
{
   int i;
   for (i = 0; i < KLANG_VOICES; i++)
      IXAudio2SourceVoice_SetVolume(kl_x.voice[i], gain, XAUDIO2_COMMIT_NOW);
}

static bool kl_out_music(void)
{
   if (!kl_x.music && !kl_out_voice(&kl_x.music))
      return false;
   IXAudio2SourceVoice_SetVolume(kl_x.music, 0.0f, XAUDIO2_COMMIT_NOW);
   return kl_out_submit(kl_x.music, &kl_music, true)
         && SUCCEEDED(IXAudio2SourceVoice_Start(kl_x.music, 0, XAUDIO2_COMMIT_NOW));
}

/* How far it has really come, frames; it does not move when nothing is heard */
static uint64_t kl_out_played(void)
{
   XAUDIO2_VOICE_STATE state;
   if (!kl_x.music)
      return 0;
   IXAudio2SourceVoice_GetState(kl_x.music, &state, 0);
   return state.SamplesPlayed;
}

static void kl_out_volume(float gain)
{
   if (kl_x.music)
      IXAudio2SourceVoice_SetVolume(kl_x.music, gain, XAUDIO2_COMMIT_NOW);
}
#else
/* Elsewhere it says what it would do */
#define KL_SAY(...) (RARCH_DBG("[Klang] %u ms: ", (unsigned)(cpu_features_get_time_usec() / 1000 % 100000000)), RARCH_DBG(__VA_ARGS__))
static void kl_out_free(void) { KL_SAY("closed\n"); }
static bool kl_out_run(bool on) { KL_SAY("engine %s\n", on ? "on" : "off"); return true; }
static void kl_out_tone(const klang_sound_t *s, float gain) { KL_SAY("tone of %u, %.3f\n", s->frames, gain); }
static void kl_out_tones_volume(float gain) { }
static bool kl_out_music(void) { KL_SAY("music of %u\n", kl_music.frames); return true; }
static void kl_out_music_free(void) { KL_SAY("music off\n"); }
static uint64_t kl_out_played(void) { return 0; }
static void kl_out_volume(float gain) { }
#endif

/* ---- the thread ---- */

/* Under the lock. true: far more time has gone than was asked for, the console has slept. */
static bool kl_wait(int64_t us)
{
   retro_time_t since = cpu_features_get_time_usec();
   if (us < 0)
   {
      scond_wait(kl.cond, kl.lock);
      return false;
   }
   if (us)
      scond_wait_timeout(kl.cond, kl.lock, us);
   return cpu_features_get_time_usec() - since > us + INT64_C(2000000);
}

static bool kl_path(char *s, size_t len, int set, const char *file)
{
   char name[32];
   snprintf(name, sizeof(name), "%d/%s", set + 1, file);
   return retrorama_path(s, len, "klang", name) && path_is_valid(s);
}

static bool kl_load_tone(klang_sound_t *s, int set, const char *file)
{
   char path[PATH_MAX_LENGTH];
   rwav_t wav;
   void *buf   = NULL;
   int64_t len = 0;
   if (!kl_path(path, sizeof(path), set, file) || !filestream_read_file(path, &buf, &len))
      return false;
   memset(&wav, 0, sizeof(wav));
   if (rwav_load(&wav, buf, (size_t)len) == RWAV_ITERATE_DONE)
   {
      if (     wav.format == RWAV_FORMAT_PCM && wav.bitspersample == 16 && wav.numchannels == 2
            && wav.samplerate == KLANG_RATE && wav.numsamples
            && (s->pcm = (int16_t*)malloc(wav.numsamples * 2 * sizeof(int16_t))))
      {
         memcpy(s->pcm, wav.samples, wav.numsamples * 2 * sizeof(int16_t));
         s->frames = (unsigned)wav.numsamples;
      }
      rwav_free(&wav);
   }
   free(buf);
   return s->frames != 0;
}

static void kl_sound_free(klang_sound_t *s)
{
   free(s->pcm);
   memset(s, 0, sizeof(*s));
}

static void kl_load_stop(void)
{
   if (kl_l.v)
      rvorbis_close(kl_l.v);
   free(kl_l.file);
   kl_sound_free(&kl_l.s);
   memset(&kl_l, 0, sizeof(kl_l));
}

/* A piece by chance, not the one of the last time; that is remembered from one start to the next */
static int kl_pick(int last)
{
   int i, n = 0;
   uint64_t r = (uint64_t)cpu_features_get_time_usec() * UINT64_C(0x9E3779B97F4A7C15);
   for (i = 0; i < KLANG_SETS; i++)
      n += kl_good[i] && i != last;
   if (!n)
      return last >= 0 && kl_good[last] ? last : -1;
   n = (int)((r >> 33) % (unsigned)n);
   for (i = 0; i < KLANG_SETS; i++)
      if (kl_good[i] && i != last && !n--)
         break;
   return i;
}

static void kl_load_start(int set)
{
   char path[PATH_MAX_LENGTH];
   int64_t len = 0;
   int err;
   kl_l.set    = set;
   kl_l.began  = cpu_features_get_time_usec();
   if (     kl_path(path, sizeof(path), set, "bgm.ogg")
         && filestream_read_file(path, &kl_l.file, &len)
         && (kl_l.v = rvorbis_open_memory((const unsigned char*)kl_l.file, (int)len, &err, NULL)))
   {
      unsigned frames = rvorbis_stream_length_in_samples(kl_l.v);
      if (     rvorbis_get_info(kl_l.v).sample_rate == KLANG_RATE
            && frames && frames <= KLANG_RATE * 300
            && (kl_l.s.pcm = (int16_t*)malloc(frames * 2 * sizeof(int16_t))))
      {
         kl_l.s.frames = frames;
         return;
      }
   }
   RARCH_WARN("[Klang] The music of %d cannot be used.\n", set + 1);
   kl_good[set] = false;
   kl_load_stop();
}

/* A bit of it, so that a tone never waits long. true: done, it is in kl_next */
static bool kl_load_step(void)
{
   unsigned part = kl_l.s.frames - kl_l.at;
   int got;
   if (part > 8192)
      part = 8192;
   got = part ? rvorbis_get_samples_s16_interleaved(kl_l.v, 2, kl_l.s.pcm + kl_l.at * 2, part * 2) : 0;
   if (got > 0)
   {
      kl_l.at += got;
      if (kl_l.at < kl_l.s.frames)
         return false;
   }
   kl_l.s.frames = kl_l.at;
   if (!kl_l.at)
   {
      kl_good[kl_l.set] = false;
      kl_load_stop();
      return false;
   }
   RARCH_LOG("[Klang] Piece %d, %u s, read in %u ms.\n", kl_l.set + 1, kl_l.at / KLANG_RATE,
         (unsigned)((cpu_features_get_time_usec() - kl_l.began) / 1000));
   kl_next = kl_l.s;
   memset(&kl_l.s, 0, sizeof(kl_l.s));
   return true;
}

static void kl_thread(void *data)
{
   char last_path[PATH_MAX_LENGTH];
   int i, k;
   int set              = -1;    /* whose tones are heard, whose music was the last one */
   int next_set         = -1;
   float level          = 0.0f;  /* of the music, 0 to 1 */
   float told           = -1.0f; /* what its voice has been told */
   bool plays           = false;
   bool turn            = false; /* it goes because the next one comes */
   bool runs            = false;
   retro_time_t last    = cpu_features_get_time_usec();
   retro_time_t quiet   = last;  /* since then there is nothing to be heard */
   retro_time_t refused = 0;
   int64_t played       = 0;     /* us of this piece */

   for (k = 0; k < KLANG_SETS; k++)
   {
      char path[PATH_MAX_LENGTH];
      kl_good[k] = kl_path(path, sizeof(path), k, "bgm.ogg");
      for (i = 0; i < KLANG_TONES; i++)
         kl_load_tone(&kl_tone[k][i], k, kl_files[i]);
   }
   if (retrorama_path(last_path, sizeof(last_path), "klang", "zuletzt.txt"))
   {
      char *was = path_is_valid(last_path) ? retrorama_read(last_path) : NULL;
      if (was && *was >= '1' && *was < '1' + KLANG_SETS)
         set = *was - '1';
      free(was);
   }
   else
      last_path[0] = '\0';
   if ((next_set = kl_pick(set)) >= 0)
      set = next_set; /* the first tones belong to the piece that comes */
   RARCH_LOG("[Klang] Tones read in %u ms.\n", (unsigned)((cpu_features_get_time_usec() - last) / 1000));

   for (;;)
   {
      retro_time_t now, fade, passed;
      int64_t whole;
      unsigned tones;
      float gain, want;
      bool music, slept = false;

      slock_lock(kl.lock);
      now   = cpu_features_get_time_usec();
      music = kl.music && now - kl.beat < KLANG_BEAT_US;
      want  = music && kl_music.frames && !turn ? 1.0f : 0.0f;
      if (!kl.quit && !kl.tones && !kl_l.v)
      {
         int64_t us;
         if (level != want)
            us = refused ? 500000 : now - last < KLANG_STEP_US ? KLANG_STEP_US - (now - last) : 0;
         else if (plays)
            us = level * level * kl.gain != told ? 0 : 250000;
         else if (music && (kl_next.frames || next_set >= 0))
            us = refused ? 500000 : 0;
         else if (runs)
            us = now - quiet < KLANG_REST_US ? KLANG_REST_US - (now - quiet) : 0;
         else
            us = -1;
         if (us)
            slept = kl_wait(us);
      }
      if (kl.quit)
      {
         slock_unlock(kl.lock);
         break;
      }
      now      = cpu_features_get_time_usec();
      tones    = kl.tones;
      kl.tones = 0;
      gain     = kl.gain;
      fade     = turn ? KLANG_TURN_US : kl.fade;
      music    = kl.music && now - kl.beat < KLANG_BEAT_US;
      slock_unlock(kl.lock);
      passed   = now - last;
      last     = now;

      /* What was open before a sleep may be no more */
      if (runs && slept)
      {
         kl_out_free();
         runs  = plays = turn = false;
         level = 0.0f;
      }

      if (!runs && (tones || (music && (kl_music.frames || kl_next.frames))))
      {
         if (refused && now - refused < INT64_C(5000000))
            tones = 0; /* no way out just now, asked again later */
         else if ((runs = kl_out_run(true)))
         {
            refused = 0;
            quiet   = now;
         }
         else
            refused = now;
      }

      if (tones && runs && set >= 0)
      {
         if (tones & (1 << KLANG_START)) /* the key that started it is part of it */
         {
            kl_out_tones_volume(0.0f);
            tones = 1 << KLANG_START;
         }
         for (i = 0; i < KLANG_TONES; i++)
            if ((tones & (1 << i)) && kl_tone[set][i].frames)
               kl_out_tone(&kl_tone[set][i], gain);
         quiet = now;
      }

      /* The next piece is read when the menu wants music and has none, or this one comes to its end */
      whole = kl_music.frames * INT64_C(1000000) / KLANG_RATE * KLANG_ROUNDS;
      if (plays)
         played += passed;
      if (kl_l.v)
      {
         if (!music)
            kl_load_stop();
         else if (kl_load_step())
         {
            next_set = kl_l.set;
            kl_load_stop();
         }
      }
      else if (music && !kl_next.frames && !turn
            && (!kl_music.frames || (plays && played > whole - KLANG_AHEAD_US)))
      {
         if (kl_music.frames || next_set < 0)
            next_set = kl_pick(set);
         if (next_set >= 0 && next_set != (kl_music.frames ? set : -1))
         {
            kl_load_start(next_set);
            if (!kl_l.v)
               next_set = kl_pick(set);
         }
         else if (kl_music.frames) /* there is only this one */
            played = 0;
      }
      if (kl_next.frames && plays && played > whole - KLANG_TURN_US)
         turn = true;

      want = music && kl_music.frames && !turn && runs ? 1.0f : 0.0f;
      if (level != want)
      {
         float step = (float)passed / (float)(fade > 0 ? fade : KLANG_OUT_US);
         if (step > 0.1f)
            step = 0.1f;
         if (want > level)
            level = level + step > want ? want : level + step;
         else
            level = level - step < want ? want : level - step;
      }
      if (level > 0.0f && !plays && kl_music.frames)
      {
         if (!(plays = kl_out_music()))
         {
            kl_out_free();
            runs    = false;
            level   = 0.0f;
            refused = now;
         }
         told   = -1.0f;
         played = 0;
      }
      if (plays && level * level * gain != told)
      {
         told = level * level * gain;
         kl_out_volume(told);
      }
      /* Gone: for the next one, or for a game. After a game there is another one. */
      if (kl_music.frames && level <= 0.0f && (turn || (!music && !kl_l.v)))
      {
         if (plays)
            RARCH_LOG("[Klang] Piece %d was on for %u s, %u s heard.\n", set + 1,
                  (unsigned)(played / 1000000), (unsigned)(kl_out_played() / KLANG_RATE));
         kl_out_music_free();
         kl_sound_free(&kl_music);
         plays = turn = false;
         quiet = now;
         if (!kl_next.frames)
            next_set = kl_pick(set);
      }
      if (!music && kl_next.frames && !kl_music.frames)
         kl_sound_free(&kl_next);
      if (kl_next.frames && !kl_music.frames)
      {
         char line[4];
         kl_music = kl_next;
         memset(&kl_next, 0, sizeof(kl_next));
         set      = next_set;
         next_set = -1;
         snprintf(line, sizeof(line), "%d", set + 1);
         if (*last_path)
            retrorama_write(last_path, line);
      }

      if (runs && !plays && (!music || !kl_l.v) && now - quiet >= KLANG_REST_US)
      {
         kl_out_run(false);
         runs = false;
      }
   }

   kl_out_free();
   kl_load_stop();
   for (k = 0; k < KLANG_SETS; k++)
      for (i = 0; i < KLANG_TONES; i++)
         kl_sound_free(&kl_tone[k][i]);
   kl_sound_free(&kl_music);
   kl_sound_free(&kl_next);
}

/* ---- for the main thread ---- */

bool klang_there(void)
{
   if (!kl_there)
   {
      char path[PATH_MAX_LENGTH];
      if (retrorama_path(path, sizeof(path), "klang", "1/ok.wav") && path_is_valid(path))
         kl_there = 1;
   }
   return kl_there > 0;
}

static float kl_gain(const settings_t *settings)
{
   return audio_state_get_ptr()->mixer_mute_enable ? 0.0f
         : (float)pow(10.0, settings->floats.audio_mixer_volume / 20.0);
}

static bool kl_ready(void)
{
   if (kl.thread)
      return true;
   if (kl_there < 0)
      return false;
   if (!klang_there())
   {
      kl_there = -1; /* not looked for again each frame */
      return false;
   }
   if (!kl.lock && !(kl.lock = slock_new()))
      return false;
   if (!kl.cond && !(kl.cond = scond_new()))
      return false;
   kl.quit = false;
   if (!(kl.thread = sthread_create(kl_thread, NULL)))
      kl_there = -1;
   return kl.thread != NULL;
}

void klang_frame(void)
{
   settings_t *settings = config_get_ptr();
   retro_time_t now;
   float gain;
   bool music, tell;
   if (!settings->bools.audio_enable_menu)
   {
      if (!kl.thread || !kl.music)
         return;
   }
   else if (!kl_ready())
      return;
   now   = cpu_features_get_time_usec();
   gain  = kl_gain(settings);
   if (!kl_touched)
      kl_touched = now;
   music = settings->bools.audio_enable_menu && settings->bools.audio_enable_menu_bgm
         && !(runloop_get_flags() & RUNLOOP_FLAG_CORE_RUNNING)
         && !runloop_is_content_switching()
         && now - kl_touched < KLANG_ALONE_US;
   slock_lock(kl.lock);
   tell    = music != kl.music || gain != kl.gain;
   if (music != kl.music)
      kl.fade = music ? KLANG_IN_US : KLANG_OUT_US;
   kl.beat  = now;
   kl.gain  = gain;
   kl.music = music;
   if (tell)
      scond_signal(kl.cond);
   slock_unlock(kl.lock);
}

void klang_touched(void)
{
   kl_touched = cpu_features_get_time_usec();
}

void klang_tone(enum klang_tone tone)
{
   settings_t *settings = config_get_ptr();
   bool on;
   switch (tone)
   {
      case KLANG_UP:
      case KLANG_DOWN:
         on = settings->bools.audio_enable_menu_scroll;
         break;
      case KLANG_CANCEL:
         on = settings->bools.audio_enable_menu_cancel;
         break;
      case KLANG_NOTICE:
         on = settings->bools.audio_enable_menu_notice;
         break;
      default:
         on = settings->bools.audio_enable_menu_ok;
         break;
   }
   if (!on || !settings->bools.audio_enable_menu || !kl_ready())
      return;
   if (tone == KLANG_UP || tone == KLANG_DOWN)
   {
      retro_time_t now = cpu_features_get_time_usec();
      if (now - kl_tick < KLANG_REPEAT_US)
         return;
      kl_tick = now;
   }
   slock_lock(kl.lock);
   kl.tones |= 1 << tone;
   kl.gain   = kl_gain(settings);
   scond_signal(kl.cond);
   slock_unlock(kl.lock);
}

void klang_start(void)
{
   klang_tone(KLANG_START);
   if (!kl.thread)
      return;
   slock_lock(kl.lock);
   kl.music = false;
   kl.fade  = KLANG_START_US;
   scond_signal(kl.cond);
   slock_unlock(kl.lock);
}

void klang_deinit(void)
{
   if (kl.thread)
   {
      slock_lock(kl.lock);
      kl.quit = true;
      scond_signal(kl.cond);
      slock_unlock(kl.lock);
      sthread_join(kl.thread);
   }
   if (kl.cond)
      scond_free(kl.cond);
   if (kl.lock)
      slock_free(kl.lock);
   memset(&kl, 0, sizeof(kl));
   kl_there   = 0;
   kl_touched = 0;
}
