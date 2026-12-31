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
static klang_sound_t kl_tone[KLANG_TONES];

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

static bool kl_out_open(void)
{
   int i;
   WAVEFORMATEX wf;
   if (kl_x.engine)
      return true;
   memset(&wf, 0, sizeof(wf));
   wf.wFormatTag      = WAVE_FORMAT_PCM;
   wf.nChannels       = 2;
   wf.nSamplesPerSec  = KLANG_RATE;
   wf.wBitsPerSample  = 16;
   wf.nBlockAlign     = 4;
   wf.nAvgBytesPerSec = KLANG_RATE * 4;
   if (FAILED(XAudio2Create(&kl_x.engine, 0, XAUDIO2_DEFAULT_PROCESSOR)))
   {
      kl_x.engine = NULL;
      return false;
   }
   if (FAILED(IXAudio2_CreateMasteringVoice(kl_x.engine, &kl_x.master,
         2, KLANG_RATE, 0, NULL, NULL, AudioCategory_GameEffects)))
      goto error;
   for (i = 0; i < KLANG_VOICES; i++)
      if (FAILED(IXAudio2_CreateSourceVoice(kl_x.engine, &kl_x.voice[i], &wf,
            XAUDIO2_VOICE_NOSRC, XAUDIO2_DEFAULT_FREQ_RATIO, NULL, NULL, NULL)))
         goto error;
   if (FAILED(IXAudio2_CreateSourceVoice(kl_x.engine, &kl_x.music, &wf,
         XAUDIO2_VOICE_NOSRC, XAUDIO2_DEFAULT_FREQ_RATIO, NULL, NULL, NULL)))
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
         XAUDIO2_VOICE_STATE state;
         IXAudio2SourceVoice_GetState(kl_x.music, &state, 0);
         IXAudio2_StopEngine(kl_x.engine);
         RARCH_LOG("[Klang] Rests, %u s of music so far.\n", (unsigned)(state.SamplesPlayed / KLANG_RATE));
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

/* fresh: the voice has not got the music yet */
static void kl_out_music(bool on, bool fresh)
{
   if (on && fresh)
      kl_out_submit(kl_x.music, &kl_music, true);
   if (on)
      IXAudio2SourceVoice_Start(kl_x.music, 0, XAUDIO2_COMMIT_NOW);
   else
      IXAudio2SourceVoice_Stop(kl_x.music, 0, XAUDIO2_COMMIT_NOW);
}

static void kl_out_volume(float gain)
{
   IXAudio2SourceVoice_SetVolume(kl_x.music, gain, XAUDIO2_COMMIT_NOW);
}
#else
/* Elsewhere it says what it would do */
#define KL_SAY(...) (RARCH_DBG("[Klang] %u ms: ", (unsigned)(cpu_features_get_time_usec() / 1000 % 100000000)), RARCH_DBG(__VA_ARGS__))
static void kl_out_free(void) { KL_SAY("closed\n"); }
static bool kl_out_run(bool on) { KL_SAY("engine %s\n", on ? "on" : "off"); return true; }
static void kl_out_tone(const klang_sound_t *s, float gain) { KL_SAY("tone of %u, %.3f\n", s->frames, gain); }
static void kl_out_tones_volume(float gain) { }
static void kl_out_music(bool on, bool fresh) { KL_SAY("music %s%s, %u\n", on ? "on" : "off", on && fresh ? " from the start" : "", kl_music.frames); }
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

static bool kl_load(klang_sound_t *s, const char *file)
{
   char path[PATH_MAX_LENGTH];
   void *buf   = NULL;
   int64_t len = 0;
   if (     !retrorama_path(path, sizeof(path), "klang", file) || !path_is_valid(path)
         || !filestream_read_file(path, &buf, &len))
      return false;
   if (string_is_equal(path_get_extension(file), "wav"))
   {
      rwav_t wav;
      memset(&wav, 0, sizeof(wav));
      if (rwav_load(&wav, buf, (size_t)len) == RWAV_ITERATE_DONE)
      {
         if (     wav.bitspersample == 16 && wav.numchannels == 2
               && wav.samplerate == KLANG_RATE && wav.numsamples
               && (s->pcm = (int16_t*)malloc(wav.numsamples * 2 * sizeof(int16_t))))
         {
            memcpy(s->pcm, wav.samples, wav.numsamples * 2 * sizeof(int16_t));
            s->frames = (unsigned)wav.numsamples;
         }
         rwav_free(&wav);
      }
   }
   else
   {
      int err;
      rvorbis *v = rvorbis_open_memory((const unsigned char*)buf, (int)len, &err, NULL);
      if (v)
      {
         unsigned frames = rvorbis_stream_length_in_samples(v), at = 0;
         if (     rvorbis_get_info(v).sample_rate == KLANG_RATE
               && frames && frames <= KLANG_RATE * 300
               && (s->pcm = (int16_t*)malloc(frames * 2 * sizeof(int16_t))))
         {
            while (at < frames)
            {
               unsigned part = frames - at < 4096 ? frames - at : 4096;
               int got       = rvorbis_get_samples_s16_interleaved(v, 2, s->pcm + at * 2, part * 2);
               if (got <= 0)
                  break;
               at += got;
            }
            s->frames = at;
         }
         rvorbis_close(v);
      }
   }
   free(buf);
   if (!s->frames)
   {
      free(s->pcm);
      s->pcm = NULL;
      RARCH_WARN("[Klang] %s cannot be used.\n", file);
   }
   return s->frames != 0;
}

static void kl_thread(void *data)
{
   int i;
   float level          = 0.0f;  /* of the music, 0 to 1 */
   float set            = -1.0f; /* what its voice has been told */
   float gain_was       = -1.0f;
   bool plays           = false; /* the voice of the music runs */
   bool fresh           = true;  /* and has not got it yet */
   bool runs            = false;
   bool tried           = false; /* to load the music */
   retro_time_t last    = cpu_features_get_time_usec();
   retro_time_t quiet   = last;  /* since then there is nothing to be heard */
   retro_time_t refused = 0;

   for (i = 0; i < KLANG_TONES; i++)
      kl_load(&kl_tone[i], kl_files[i]);
   RARCH_LOG("[Klang] Tones read in %u ms.\n", (unsigned)((cpu_features_get_time_usec() - last) / 1000));

   for (;;)
   {
      retro_time_t now, fade;
      unsigned tones;
      float gain, want;
      bool music, slept = false;

      slock_lock(kl.lock);
      now = cpu_features_get_time_usec();
      for (;;)
      {
         music = kl.music && now - kl.beat < KLANG_BEAT_US;
         want  = music && (kl_music.frames || !tried) ? 1.0f : 0.0f;
         if (kl.quit || kl.tones)
            break;
         if (level != want || (plays && gain_was != kl.gain))
         {
            /* one step of the fade */
            if (now - last < KLANG_STEP_US)
               slept = kl_wait(KLANG_STEP_US - (now - last));
            now = cpu_features_get_time_usec();
            break;
         }
         if (plays)
            slept = kl_wait(250000);
         else if (runs)
         {
            if (now - quiet >= KLANG_REST_US)
               break;
            slept = kl_wait(KLANG_REST_US - (now - quiet));
         }
         else
            kl_wait(-1);
         last = now = cpu_features_get_time_usec();
         if (slept)
            break;
      }
      if (kl.quit)
      {
         slock_unlock(kl.lock);
         break;
      }
      tones    = kl.tones;
      kl.tones = 0;
      gain     = kl.gain;
      fade     = kl.fade;
      music    = kl.music && now - kl.beat < KLANG_BEAT_US;
      slock_unlock(kl.lock);

      if (music && !tried)
      {
         tried = true;
         last  = now;
         kl_load(&kl_music, "bgm.ogg");
         now   = cpu_features_get_time_usec();
         RARCH_LOG("[Klang] Music of %u s read in %u ms.\n",
               kl_music.frames / KLANG_RATE, (unsigned)((now - last) / 1000));
         last  = now;
      }
      want = music && kl_music.frames ? 1.0f : 0.0f;

      /* What was open before a sleep may be no more */
      if (runs && slept)
      {
         kl_out_free();
         runs  = plays = false;
         fresh = true;
         level = 0.0f;
         last  = now;
      }

      if (!runs && (tones || want > 0.0f))
      {
         if (now - refused < INT64_C(5000000) && refused)
         {
            /* No way out just now, asked again later */
            slock_lock(kl.lock);
            if (!kl.quit)
               scond_wait_timeout(kl.cond, kl.lock, 500000);
            slock_unlock(kl.lock);
            last = cpu_features_get_time_usec();
            continue;
         }
         if (!(runs = kl_out_run(true)))
         {
            refused = now;
            fresh   = true;
            continue;
         }
         refused = 0;
         quiet   = last = now = cpu_features_get_time_usec();
      }

      if (tones && runs)
      {
         if (tones & (1 << KLANG_START)) /* the key that started it is part of it */
         {
            kl_out_tones_volume(0.0f);
            tones = 1 << KLANG_START;
         }
         for (i = 0; i < KLANG_TONES; i++)
            if ((tones & (1 << i)) && kl_tone[i].frames)
               kl_out_tone(&kl_tone[i], gain);
         quiet = now;
      }

      if (runs && level != want)
      {
         float step = (float)(now - last) / (float)(fade > 0 ? fade : KLANG_OUT_US);
         if (step > 0.1f)
            step = 0.1f;
         if (want > level)
            level = level + step > want ? want : level + step;
         else
            level = level - step < want ? want : level - step;
         if (level > 0.0f && !plays)
         {
            kl_out_volume(0.0f);
            kl_out_music(true, fresh);
            plays = true;
            fresh = false;
         }
         else if (level <= 0.0f && plays)
         {
            kl_out_volume(0.0f);
            kl_out_music(false, false); /* goes on from here the next time */
            plays = false;
            quiet = now;
            set   = -1.0f;
         }
      }
      if (plays && level * level * gain != set)
      {
         set = level * level * gain;
         kl_out_volume(set);
      }
      gain_was = gain;
      last     = now;

      if (runs && !plays && level == want && now - quiet >= KLANG_REST_US)
      {
         kl_out_run(false);
         runs = false;
      }
   }

   kl_out_free();
   for (i = 0; i < KLANG_TONES; i++)
      free(kl_tone[i].pcm);
   free(kl_music.pcm);
   memset(kl_tone, 0, sizeof(kl_tone));
   memset(&kl_music, 0, sizeof(kl_music));
}

/* ---- for the main thread ---- */

bool klang_there(void)
{
   if (!kl_there)
   {
      char path[PATH_MAX_LENGTH];
      if (retrorama_path(path, sizeof(path), "klang", "ok.wav") && path_is_valid(path))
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
