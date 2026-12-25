/*  RetroArch - A frontend for libretro.
 *
 *  RetroArch is free software: you can redistribute it and/or modify it under the terms
 *  of the GNU General Public License as published by the Free Software Found-
 *  ation, either version 3 of the License, or (at your option) any later version. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <compat/strl.h>
#include <features/features_cpu.h>
#include <file/file_path.h>
#include <streams/file_stream.h>
#include <string/stdstring.h>

#include "paths.h"
#include "resume_guard.h"
#include "runloop.h"
#include "verbosity.h"

#define RESUME_GUARD_FRAMES 120       /* the core has run ... */
#define RESUME_GUARD_LATE   60        /* frames before an N64 core takes a state */
#define RESUME_GUARD_US     10000000  /* ... and ten seconds are over */
#define RESUME_GUARD_SLACK  90   /* seconds a save may be younger: it is written at the same exit */

static char resume_guard_try[PATH_MAX_LENGTH]; /* marker of the load being watched */
static unsigned resume_guard_frames    = 0;
static retro_time_t resume_guard_start = 0;

static bool resume_guard_played(void)
{
   return resume_guard_frames >= RESUME_GUARD_FRAMES
      && cpu_features_get_time_usec() - resume_guard_start >= RESUME_GUARD_US;
}

static void resume_guard_name(char *s, size_t len, const char *state, const char *ext)
{
   size_t _len = strlcpy(s, state, len);
   if (_len < len)
      strlcpy(s + _len, ext, len - _len);
}

static void resume_guard_set_aside(const char *state, const char *ext, const char *why)
{
   char to[PATH_MAX_LENGTH];
   resume_guard_name(to, sizeof(to), state, ext);
   if (path_is_valid(to))
      filestream_delete(to);
   filestream_rename(state, to);
   RARCH_WARN("[Resume] Not loading \"%s\": %s. Kept as \"%s\".\n", state, why, to);
}

static void resume_guard_core_id(char *s, size_t len)
{
   const char *core = path_get(RARCH_PATH_CORE);
   snprintf(s, len, "%s %ld", core ? path_basename_nocompression(core) : "",
         core ? (long)path_get_size(core) : 0L);
}

bool resume_guard_late_core(void)
{
   const char *core = path_get(RARCH_PATH_CORE);
   return core && (strstr(core, "mupen64plus") || strstr(core, "parallel_n64"));
}

bool resume_guard_late_ready(void)
{
   return !resume_guard_late_core() || resume_guard_frames >= RESUME_GUARD_LATE;
}

void resume_guard_begin(void)
{
   resume_guard_frames = 0;
   resume_guard_start  = cpu_features_get_time_usec();
}

void resume_guard_end(void)
{
   if (*resume_guard_try)
      filestream_delete(resume_guard_try);
   resume_guard_try[0] = '\0';
}

void resume_guard_frame(void)
{
   resume_guard_frames++;
   if (*resume_guard_try && !(resume_guard_frames & 63) && resume_guard_played())
      resume_guard_end();
}

bool resume_guard_may_load(const char *state)
{
   static const char *saves[] = { ".srm", ".dsv", ".sav" };
   char path[PATH_MAX_LENGTH];
   char base[PATH_MAX_LENGTH];
   char id[256];
   void *buf         = NULL;
   int64_t len       = 0;
   int64_t t_state   = 0;
   unsigned i;

   /* the last load of this very state never came to an end */
   resume_guard_name(path, sizeof(path), state, ".try");
   if (path_is_valid(path))
   {
      filestream_delete(path);
      resume_guard_set_aside(state, ".bad", "the game did not run on after its last load");
      return false;
   }

   /* another build of the core */
   resume_guard_name(path, sizeof(path), state, ".id");
   if (path_is_valid(path) && filestream_read_file(path, &buf, &len) && buf)
   {
      bool same;
      resume_guard_core_id(id, sizeof(id));
      same = string_is_equal((const char*)buf, id);
      free(buf);
      if (!same)
      {
         filestream_delete(path);
         resume_guard_set_aside(state, ".old", "it is from another build of the core");
         return false;
      }
   }

   /* the game's own save is newer */
   strlcpy(base, runloop_state_get_ptr()->name.savefile, sizeof(base));
   path_remove_extension(base);
   if (path_get_mtime(state, &t_state))
      for (i = 0; i < 3; i++)
      {
         int64_t t_save = 0;
         resume_guard_name(path, sizeof(path), base, saves[i]);
         if (     path_is_valid(path) && path_get_mtime(path, &t_save)
               && t_save > t_state + RESUME_GUARD_SLACK)
         {
            RARCH_WARN("[Resume] Not loading \"%s\": the save \"%s\" is %ld s newer.\n",
                  state, path, (long)(t_save - t_state));
            return false;
         }
      }

   resume_guard_name(resume_guard_try, sizeof(resume_guard_try), state, ".try");
   filestream_write_file(resume_guard_try, "1", 1);
   resume_guard_begin();
   return true;
}

bool resume_guard_may_save(const char *state)
{
   resume_guard_end();
   if (!resume_guard_played() && path_is_valid(state))
   {
      RARCH_LOG("[Resume] Only a short look, the state \"%s\" stays.\n", state);
      return false;
   }
   return true;
}

void resume_guard_saved(const char *state)
{
   char path[PATH_MAX_LENGTH];
   char id[256];
   resume_guard_name(path, sizeof(path), state, ".id");
   resume_guard_core_id(id, sizeof(id));
   filestream_write_file(path, id, strlen(id) + 1);
}
