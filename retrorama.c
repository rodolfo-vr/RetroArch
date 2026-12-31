/* Retrorama: profiles, achievements and challenges that live in files next to the saves, no account, no network.
 *
 * rc_client talks to its server through one function. Here that function answers from files:
 *   <root>/erfolge/<hash>.json      the game's achievements, the form of the "achievementsets" answer
 *   <root>/challenges/<id>.json     one challenge: the same form with one leaderboard in it
 *   <root>/challenges/<id>.state    where the challenge starts
 *   <root>/profile/<id>/erfolge.tsv        id, unix time, points, hash
 *   <root>/profile/<id>/bestzeiten.tsv     leaderboard id, best value, unix time, attempts that reached the goal
 *   <root>/aktiv.txt                id of the profile in use
 * All popups, trackers and lists of RetroArch work on top of that unchanged. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include <compat/strl.h>
#include <encodings/utf.h>
#include <features/features_cpu.h>
#include <retro_timers.h>
#include <file/file_path.h>
#include <lists/dir_list.h>
#include <lists/string_list.h>
#include <streams/file_stream.h>
#include <streams/rzip_stream.h>
#include <string/stdstring.h>

#include "retrorama.h"
#include "abend.h"
#include "paths.h"
#include "content.h"
#include "runloop.h"
#ifdef HAVE_GFX_WIDGETS
#include "gfx/gfx_widgets.h"
#endif
#include "cheevos/cheevos.h"
#include "verbosity.h"
#ifdef HAVE_MENU
#include "menu/menu_retrorama.h"
#endif

#define RR_FIRST "_erstes"

static char rr_id[64];
static char rr_name[64];
static char rr_challenge[64];
static char rr_order[96];     /* what start.txt said */
static char rr_help[16];      /* the game that is played with help */
static unsigned rr_help_level, rr_help_opt;
static struct { unsigned addr, from, when; uint8_t val, is; bool copy, cond; } rr_hold[16];
static unsigned rr_holds;
static bool rr_help_said;
static char rr_save_normal[PATH_MAX_LENGTH], rr_save_help[PATH_MAX_LENGTH];
static bool rr_profile_read = false;
static char *rr_cache_unlocks, *rr_cache_best;
static char rr_own_unlocks[72], rr_own_best[72];
#define RR_PLAYERS 12
static struct { char id[64]; char name[64]; char *times; } rr_all_best[RR_PLAYERS]; /* everybody's best times */
static unsigned rr_all_best_num;
static bool rr_all_best_read;
static bool rr_played = false; /* a game was loaded since the app started */
static bool rr_popup = false; /* a medal has been shown in this attempt */
static unsigned rr_again = 0; /* frames until the challenge starts over */

static void rr_cache_drop(void);
static const char *rr_text_of(const char *name, char **cache, char *owner);
#define RR_UNLOCKS() rr_text_of("erfolge.tsv", &rr_cache_unlocks, rr_own_unlocks)
static void rr_say(const char *msg, unsigned ms);
static void rr_titles_give(void);

static bool rr_safe(const char *s)
{
   if (!s || !*s)
      return false;
   for (; *s; s++)
      if (!(   (*s >= 'a' && *s <= 'z') || (*s >= 'A' && *s <= 'Z')
            || (*s >= '0' && *s <= '9') || *s == '-' || *s == '_'))
         return false;
   return true;
}

bool retrorama_root(char *s, size_t len)
{
   char tmp[DIR_MAX_LENGTH];
   const char *saves = dir_get_ptr(RARCH_DIR_SAVEFILE);
   if (!saves || !*saves)
      return false;
   strlcpy(tmp, saves, sizeof(tmp));
   path_parent_dir(tmp, strlen(tmp));
   fill_pathname_join_special(s, tmp, "retrorama", len);
   return path_is_directory(s);
}

static bool rr_path(char *s, size_t len, const char *a, const char *b)
{
   char root[DIR_MAX_LENGTH], tmp[PATH_MAX_LENGTH];
   if (!retrorama_root(root, sizeof(root)))
      return false;
   fill_pathname_join_special(tmp, root, a, sizeof(tmp));
   if (b)
      fill_pathname_join_special(s, tmp, b, len);
   else
      strlcpy(s, tmp, len);
   return true;
}

static char *rr_read(const char *path, int64_t *len)
{
   void *buf = NULL;
   int64_t n = 0;
   if (!path_is_valid(path))
   {
      /* rr_write() was cut off between its last two steps: the new file is whole, only its name is not */
      char tmp[PATH_MAX_LENGTH];
      snprintf(tmp, sizeof(tmp), "%s.neu", path);
      if (!path_is_valid(tmp) || filestream_rename(tmp, path) != 0)
         return NULL;
      RARCH_WARN("[Retrorama] \"%s\" taken from its new copy.\n", path);
   }
   if (!filestream_read_file(path, &buf, &n) || !buf)
      return NULL;
   if (len)
      *len = n;
   return (char*)buf; /* filestream_read_file terminates it */
}

/* Written next to the file first: a power cut leaves the old one, or the new one under the name rr_read()
 * looks for. The backup may be reading the file right now, so it is tried for a moment. */
static bool rr_write(const char *path, const char *data, size_t len)
{
   char tmp[PATH_MAX_LENGTH];
   int i;
   snprintf(tmp, sizeof(tmp), "%s.neu", path);
   if (filestream_write_file(tmp, data, (int64_t)len))
      for (i = 0; i < 6; i++)
      {
         if (i)
            retro_sleep(10);
         if (path_is_valid(path) && filestream_delete(path) != 0)
            continue;
         if (filestream_rename(tmp, path) == 0)
            return true;
      }
   RARCH_ERR("[Retrorama] \"%s\" could not be written.\n", path);
   if (path_is_valid(path)) /* the old one stays, so nobody is to look for the new one */
      filestream_delete(tmp);
   return false;
}

static void rr_first_line(char *s)
{
   s[strcspn(s, "\r\n\t")] = '\0';
}

static void rr_profile_load(void)
{
   char path[PATH_MAX_LENGTH];
   char *buf;
   if (rr_profile_read)
      return;
   rr_id[0] = rr_name[0] = '\0';
   if (!rr_path(path, sizeof(path), "aktiv.txt", NULL))
      return;
   rr_profile_read = true;
   if ((buf = rr_read(path, NULL)))
   {
      rr_first_line(buf);
      if (rr_safe(buf) && !string_is_equal(buf, RR_FIRST))
         strlcpy(rr_id, buf, sizeof(rr_id));
      free(buf);
   }
   if (retrorama_profile_dir(path, sizeof(path)))
   {
      strlcat(path, "/name.txt", sizeof(path));
      if ((buf = rr_read(path, NULL)))
      {
         rr_first_line(buf);
         strlcpy(rr_name, buf, sizeof(rr_name));
         free(buf);
      }
   }
   if (!*rr_name)
      strlcpy(rr_name, *rr_id ? rr_id : "Spieler 1", sizeof(rr_name));
}

const char *retrorama_profile_id(void)   { rr_profile_load(); return rr_id; }
const char *retrorama_profile_name(void) { rr_profile_load(); return rr_name; }

bool retrorama_profile_dir(char *s, size_t len)
{
   if (!rr_path(s, len, "profile", *rr_id ? rr_id : RR_FIRST))
      return false;
   return path_is_directory(s) || path_mkdir(s);
}

bool retrorama_profile_set(const char *id)
{
   char path[PATH_MAX_LENGTH];
   const char *v = (id && *id) ? id : RR_FIRST;
   if (!rr_safe(v) || !rr_path(path, sizeof(path), "aktiv.txt", NULL))
      return false;
   if (!rr_write(path, v, strlen(v)))
      return false;
   rr_profile_read = false;
   rr_profile_load();
   return true;
}

void retrorama_challenge_set(const char *id)
{
   strlcpy(rr_challenge, rr_safe(id) ? id : "", sizeof(rr_challenge));
}

const char *retrorama_challenge(void) { return rr_challenge; }

/* The order to start a challenge is a file: it survives the restart the app makes between some cores. */
static retro_time_t rr_restart_at;

bool retrorama_challenge_order(const char *id)
{
   char path[PATH_MAX_LENGTH];
   rr_restart_at = 0;
   return rr_safe(id) && rr_path(path, sizeof(path), "start.txt", NULL) && rr_write(path, id, strlen(id));
}

/* The app is about to start itself anew. This process has taken the order already: put it back for
 * the next one, and leave it alone until the end comes, which takes a moment. */
void retrorama_challenge_restart(void)
{
   char path[PATH_MAX_LENGTH];
   if (     (*rr_challenge || *rr_help || abend_on()) && *rr_order
         && rr_path(path, sizeof(path), "start.txt", NULL) && rr_write(path, rr_order, strlen(rr_order)))
      rr_restart_at = cpu_features_get_time_usec();
}

static retrorama_place_t rr_place;
/* what the start before this one has left */
static retrorama_place_t rr_left;
static char rr_left_content[PATH_MAX_LENGTH];
static char rr_left_label[256];
static bool rr_left_read;

void retrorama_place_set(const char *list, size_t row, const char *game, const char *db)
{
   if (!list || !*list || !game)
   {
      rr_place.list[0] = rr_place.game[0] = rr_place.db[0] = '\0';
      return;
   }
   strlcpy(rr_place.list, list, sizeof(rr_place.list));
   strlcpy(rr_place.game, game, sizeof(rr_place.game));
   strlcpy(rr_place.db, db ? db : "", sizeof(rr_place.db));
   rr_place.row = row;
}

void retrorama_place_save(const char *content, const char *label)
{
   char path[PATH_MAX_LENGTH], line[PATH_MAX_LENGTH * 2 + 1024];
   if (!rr_path(path, sizeof(path), "platz.tsv", NULL))
      return;
   if (content && *content && !abend_on())
   {
      const char *db = string_is_equal(content, rr_place.game) ? rr_place.db : NULL;
#ifdef HAVE_MENU
      if (!db) /* a mod, started from the page of its original */
         db = menu_goals_mod_db(content);
#endif
      snprintf(line, sizeof(line), "%s\t%u\t%s\t%s\t%s\t%s\n", rr_place.list, (unsigned)rr_place.row,
            rr_place.game, db ? db : "", label ? label : "", content);
      rr_write(path, line, strlen(line));
   }
   else if (path_is_valid(path))
      filestream_delete(path);
}

/* Good for one start only, whatever becomes of it */
static void rr_left_take(void)
{
   char path[PATH_MAX_LENGTH];
   char *f[6], *buf;
   size_t i;
   if (rr_left_read || !rr_path(path, sizeof(path), "platz.tsv", NULL))
      return;
   rr_left_read = true;
   if (!(buf = rr_read(path, NULL)))
      return;
   filestream_delete(path);
   buf[strcspn(buf, "\r\n")] = '\0';
   for (f[0] = buf, i = 1; i < ARRAY_SIZE(f) && (f[i] = strchr(f[i - 1], '\t')); i++)
      *f[i]++ = '\0';
   if (i == ARRAY_SIZE(f))
   {
      strlcpy(rr_left.list, f[0], sizeof(rr_left.list));
      strlcpy(rr_left.game, f[2], sizeof(rr_left.game));
      strlcpy(rr_left.db,   f[3], sizeof(rr_left.db));
      strlcpy(rr_left_label,   f[4], sizeof(rr_left_label));
      strlcpy(rr_left_content, f[5], sizeof(rr_left_content));
      rr_left.row = (size_t)strtoul(f[1], NULL, 10);
   }
   free(buf);
}

bool retrorama_place_load(retrorama_place_t *place)
{
   rr_left_take();
   if (!*rr_left.list)
      return false;
   *place          = rr_left;
   rr_left.list[0] = '\0';
   return true;
}

bool retrorama_place_name(const char *content, const char **label, const char **db)
{
   rr_left_take();
   if (!*rr_left_content || !content || !string_is_equal(content, rr_left_content))
      return false;
   if (*rr_left_label)
      *label = rr_left_label;
   if (*rr_left.db)
      *db    = rr_left.db;
   return true;
}

bool retrorama_help_order(const char *game, unsigned level, unsigned options)
{
   char path[PATH_MAX_LENGTH], line[96];
   rr_restart_at = 0;
   if (!rr_safe(game) || !rr_path(path, sizeof(path), "start.txt", NULL))
      return false;
   snprintf(line, sizeof(line), "hilfe %.15s %u %u", game, level, options);
   return rr_write(path, line, strlen(line));
}

bool retrorama_help(void) { return *rr_help != '\0'; }

/* hilfe/<game>.tsv: K, option, address, value or @address to take it from (energy: its maximum) and, if it
 * is to be held in play only, address and value of that */
static void rr_help_read(const char *order)
{
   char game[16], name[32], path[PATH_MAX_LENGTH];
   unsigned level = 0, opt = 0;
   char *buf, *line, *next;
   if (sscanf(order, "hilfe %15s %u %u", game, &level, &opt) != 3 || !rr_safe(game))
      return;
   snprintf(name, sizeof(name), "%s.tsv", game);
   if (!rr_path(path, sizeof(path), "hilfe", name) || !(buf = rr_read(path, NULL)))
      return;
   strlcpy(rr_help, game, sizeof(rr_help));
   rr_help_level = level;
   rr_help_opt   = opt;
   rr_help_said  = false;
   rr_holds      = 0;
   for (line = buf; line && *line; line = next)
   {
      unsigned o, a, v = 0, ca, cv;
      char val[12];
      int n;
      if ((next = strchr(line, '\n')))
         *next++ = '\0';
      n = sscanf(line, "K\t%u\t%x\t%11s\t%x\t%u", &o, &a, val, &ca, &cv);
      if (n < 3 || o > 31 || !(opt & (1u << o)) || rr_holds >= ARRAY_SIZE(rr_hold))
         continue;
      if (sscanf(val, *val == '@' ? "@%x" : "%u", &v) != 1)
         continue;
      rr_hold[rr_holds].copy = *val == '@';
      rr_hold[rr_holds].from = v;
      rr_hold[rr_holds].addr = a;
      rr_hold[rr_holds].val  = (uint8_t)v;
      rr_hold[rr_holds].cond = n == 5;
      rr_hold[rr_holds].when = n == 5 ? ca : 0;
      rr_hold[rr_holds].is   = n == 5 ? (uint8_t)cv : 0;
      rr_holds++;
   }
   free(buf);
}

static void rr_order_read(void)
{
   char path[PATH_MAX_LENGTH];
   char *buf;
   if (rr_restart_at)
   {
      if (cpu_features_get_time_usec() - rr_restart_at < 15000000)
         return;
      /* the restart was refused: nobody waits for this order any more */
      rr_restart_at = 0;
      retrorama_challenge_order_cancel();
   }
   if (     !rr_path(path, sizeof(path), "start.txt", NULL)
         || !(buf = rr_read(path, NULL)))
      return;
   rr_first_line(buf);
   filestream_delete(path);
   strlcpy(rr_order, buf, sizeof(rr_order));
   rr_help[0] = '\0';
   if (string_starts_with(buf, "abend "))
   {
      rr_challenge[0] = '\0';
      abend_order(buf + 6);
   }
   else if (string_starts_with(buf, "hilfe "))
   {
      rr_challenge[0] = '\0';
      rr_help_read(buf);
   }
   else
   {
      char name[80], def[PATH_MAX_LENGTH];
      snprintf(name, sizeof(name), "%.70s.json", buf);
      if (rr_safe(buf) && rr_path(def, sizeof(def), "challenges", name) && path_is_valid(def))
         retrorama_challenge_set(buf);
   }
   free(buf);
}

void retrorama_redirect(char *savefile_dir, size_t savefile_len, char *savestate_dir, size_t savestate_len)
{
   char base[PATH_MAX_LENGTH];
   if (*runloop_state_get_ptr()->runtime_content_path_basename)
      rr_played = true;
   rr_save_help[0] = '\0';
   rr_profile_load();
   rr_order_read();
   if (*rr_challenge || abend_on())
   {
      /* A challenge never sees or touches the real saves. */
      if (!rr_path(base, sizeof(base), *rr_challenge ? "challenge-ablage" : "abend-ablage", NULL))
      {
         abend_closed();
         rr_challenge[0] = '\0'; /* no place of its own: then an ordinary game */
         return;
      }
   }
   else if (*rr_help)
   {
      /* its own saves, one folder for each profile */
      char dir[PATH_MAX_LENGTH];
      if (!retrorama_profile_dir(dir, sizeof(dir)))
      {
         rr_help[0] = '\0';
         rr_holds   = 0;
         return;
      }
      fill_pathname_join_special(base, dir, "hilfe", sizeof(base));
      if (*rr_id)
         fill_pathname_join_special(rr_save_normal, dir, "saves", sizeof(rr_save_normal));
      else
         strlcpy(rr_save_normal, savefile_dir, sizeof(rr_save_normal));
      {
         size_t n = strlen(rr_save_normal);
         while (n > 1 && (rr_save_normal[n - 1] == '/' || rr_save_normal[n - 1] == '\\'))
            rr_save_normal[--n] = '\0';
      }
      fill_pathname_join_special(rr_save_help, base, "saves", sizeof(rr_save_help));
   }
   else if (!*rr_id || !retrorama_profile_dir(base, sizeof(base)))
      return;
   fill_pathname_join_special(savefile_dir,  base, "saves",  savefile_len);
   fill_pathname_join_special(savestate_dir, base, "states", savestate_len);
   path_mkdir(savefile_dir);
   path_mkdir(savestate_dir);
}

static char *rr_profile_file(const char *name, char *path, size_t len)
{
   rr_profile_load();
   if (!retrorama_profile_dir(path, len))
   {
      *path = '\0';
      return NULL;
   }
   strlcat(path, "/", len);
   strlcat(path, name, len);
   return rr_read(path, NULL);
}

unsigned retrorama_xp(void)
{
   unsigned id, points, sum = 0;
   long long when;
   const char *line;
   for (line = RR_UNLOCKS(); line && *line; line = strchr(line, '\n') ? strchr(line, '\n') + 1 : NULL)
      if (sscanf(line, "%u\t%lld\t%u", &id, &when, &points) == 3)
         sum += points;
   return sum;
}

/* The value of a parameter in "a=1&b=2". */
static bool rr_param(const char *post, const char *key, char *s, size_t len)
{
   size_t klen = strlen(key);
   const char *p = post;
   while (p && *p)
   {
      if (!strncmp(p, key, klen) && p[klen] == '=')
      {
         size_t n = strcspn(p + klen + 1, "&");
         strlcpy(s, p + klen + 1, n + 1 < len ? n + 1 : len);
         return true;
      }
      if ((p = strchr(p, '&')))
         p++;
   }
   *s = '\0';
   return false;
}

static void rr_answer(rc_client_server_callback_t callback, void *data, const char *body, size_t len)
{
   rc_api_server_response_t r;
   memset(&r, 0, sizeof(r));
   r.body             = body;
   r.body_length      = len;
   r.http_status_code = 200;
   callback(&r, data);
}

static size_t rr_quote(char *s, size_t len, const char *in)
{
   size_t n = 0;
   for (; *in && n + 2 < len; in++)
   {
      if ((unsigned char)*in < 0x20)
         continue;
      if (*in == '"' || *in == '\\')
         s[n++] = '\\';
      s[n++] = *in;
   }
   s[n] = '\0';
   return n;
}

/* Unlocks of this profile. Those of other games are in the list too, rc_client skips ids it does not know. */
static char *rr_unlocks(void)
{
   char path[PATH_MAX_LENGTH];
   char *line, *out, *buf = rr_profile_file("erfolge.tsv", path, sizeof(path));
   size_t size = 256 + (buf ? strlen(buf) * 4 : 0), n;
   unsigned id;
   long long when;
   bool first = true;
   if (!(out = (char*)malloc(size)))
   {
      free(buf);
      return NULL;
   }
   n = snprintf(out, size, "{\"Success\":true,\"ServerNow\":%lld,\"%s\":[", (long long)time(NULL),
         *rr_challenge ? "HardcoreUnlocks" : "Unlocks");
   for (line = buf; line && *line; line = strchr(line, '\n') ? strchr(line, '\n') + 1 : NULL)
      if (sscanf(line, "%u\t%lld", &id, &when) == 2 && n + 80 < size)
      {
         n    += snprintf(out + n, size - n, "%s{\"ID\":%u,\"When\":%lld}", first ? "" : ",", id, when);
         first = false;
      }
   strlcat(out, "]}", size);
   free(buf);
   return out;
}

/* titel.tsv: id, kind, how many, XP, badge, name, text, games as "id=achievements,..".
 * Kinds: spiele (at least one achievement in so many of the games), komplett (all of them in so
 * many), gold (so many gold medals; the ids are those of challenges). An achievement carries its
 * game: id / 10. */
static bool rr_title_reached(const char *kind, unsigned need, const char *games, const char *unlocks)
{
   unsigned n     = 0;
   bool gold      = !strcmp(kind, "gold"), all = !strcmp(kind, "komplett");
   const char *g, *line;
   for (g = games; g && *g; g = strchr(g, ',') ? strchr(g, ',') + 1 : NULL)
   {
      unsigned game, total, have = 0, id;
      if (sscanf(g, "%u=%u", &game, &total) != 2)
         continue;
      for (line = unlocks; line && *line; line = strchr(line, '\n') ? strchr(line, '\n') + 1 : NULL)
         if (     sscanf(line, "%u\t", &id) == 1 && id / 10 == game
               && (!gold || id % 10 == 1))
            have++;
      if (have >= (all ? total : 1))
         n++;
   }
   return need && n >= need;
}

/* Goes through the titles: with a table the menu's copy is filled, without one the new titles are given out. */
static unsigned rr_titles(const char *unlocks, retrorama_title_t *t, unsigned max, unsigned *id_new, unsigned *xp_new, char *name_new, size_t len)
{
   static char *kept; /* it changes with a new package of data only */
   char path[PATH_MAX_LENGTH];
   char *buf, *line, *next;
   unsigned n     = 0;
   if (!kept && rr_path(path, sizeof(path), "titel.tsv", NULL))
      kept        = rr_read(path, NULL);
   buf            = kept ? strdup(kept) : NULL;
   for (line = buf; line && *line; line = next)
   {
      char *f[8], *p = line;
      const char *u;
      unsigned id, have, i;
      bool done = false;
      if ((next = strchr(line, '\n')))
         *next++ = '\0';
      line[strcspn(line, "\r")] = '\0';
      for (i = 0; i < 8 && p; i++)
      {
         f[i] = p;
         if ((p = strchr(p, '\t')))
            *p++ = '\0';
      }
      if (i < 8)
         continue;
      id = (unsigned)strtoul(f[0], NULL, 10);
      for (u = unlocks; u && *u && !done; u = strchr(u, '\n') ? strchr(u, '\n') + 1 : NULL)
         done = sscanf(u, "%u\t", &have) == 1 && have == id;
      if (t)
      {
         if (n >= max)
            break;
         memset(&t[n], 0, sizeof(t[n]));
         t[n].done = done;
         t[n].xp   = (unsigned)strtoul(f[3], NULL, 10);
         strlcpy(t[n].badge, f[4], sizeof(t[n].badge));
         strlcpy(t[n].name,  f[5], sizeof(t[n].name));
         strlcpy(t[n].text,  f[6], sizeof(t[n].text));
         n++;
      }
      else if (!done && rr_title_reached(f[1], (unsigned)strtoul(f[2], NULL, 10), f[7], unlocks))
      {
         *id_new = id;
         *xp_new = (unsigned)strtoul(f[3], NULL, 10);
         strlcpy(name_new, f[5], len);
         n = 1;
         break;
      }
   }
   free(buf);
   return n;
}

unsigned retrorama_titles(const char *profile, retrorama_title_t *t, unsigned max)
{
   char dir[PATH_MAX_LENGTH], path[PATH_MAX_LENGTH];
   char *buf;
   unsigned n;
   if (!rr_path(dir, sizeof(dir), "profile", *profile ? profile : RR_FIRST))
      return 0;
   fill_pathname_join_special(path, dir, "erfolge.tsv", sizeof(path));
   buf = rr_read(path, NULL);
   n   = rr_titles(buf, t, max, NULL, NULL, NULL, 0);
   free(buf);
   return n;
}

static bool rr_unlock_add(unsigned id, unsigned points, const char *hash)
{
   char path[PATH_MAX_LENGTH], add[128];
   char *line, *out, *buf = rr_profile_file("erfolge.tsv", path, sizeof(path));
   unsigned have;
   size_t size;
   bool ok;
   if (!*path)
      return false;
   if (!buf && path_is_valid(path))
   {
      /* there, but not to be read: writing now would lose all the others */
      RARCH_ERR("[Retrorama] \"%s\" cannot be read, %u is not kept.\n", path, id);
      return false;
   }
   for (line = buf; line && *line; line = strchr(line, '\n') ? strchr(line, '\n') + 1 : NULL)
      if (sscanf(line, "%u\t", &have) == 1 && have == id)
      {
         free(buf);
         return true;
      }
   snprintf(add, sizeof(add), "%u\t%lld\t%u\t%.40s\n", id, (long long)time(NULL), points, hash);
   size = (buf ? strlen(buf) : 0) + strlen(add) + 1;
   if (!(out = (char*)malloc(size)))
   {
      free(buf);
      return false;
   }
   strlcpy(out, buf ? buf : "", size);
   strlcat(out, add, size);
   ok = rr_write(path, out, strlen(out));
   rr_cache_drop();
   if (ok)
   {
      /* what was just written need not be read again */
      free(rr_cache_unlocks);
      rr_cache_unlocks = out;
      snprintf(rr_own_unlocks, sizeof(rr_own_unlocks), "%s/", rr_id);
   }
   else
      free(out);
   free(buf);
   return ok;
}

/* Best value of this profile; writes the new one if it is better. */
static int rr_best(unsigned id, int score, bool lower, bool *known, bool *better)
{
   char path[PATH_MAX_LENGTH], add[96];
   char *line, *next, *out, *buf = rr_profile_file("bestzeiten.tsv", path, sizeof(path));
   int best = score, value;
   unsigned have, count = 0, c;
   long long when, best_when = (long long)time(NULL);
   size_t size = (buf ? strlen(buf) : 0) + sizeof(add) + 1;
   *known  = false;
   *better = false;
   if (     !*path || (!buf && path_is_valid(path))
         || !(out = (char*)malloc(size)))
   {
      free(buf);
      return score;
   }
   *out = '\0';
   for (line = buf; line && *line; line = next)
   {
      if ((next = strchr(line, '\n')))
         *next++ = '\0';
      if (sscanf(line, "%u\t%d\t%lld\t%u", &have, &value, &when, &c) == 4 && have == id)
      {
         *known  = true;
         *better = lower ? score < value : score > value;
         count   = c;
         if (lower ? value <= score : value >= score)
         {
            best      = value;
            best_when = when;
         }
         continue;
      }
      if (*line)
      {
         strlcat(out, line, size);
         strlcat(out, "\n", size);
      }
   }
   snprintf(add, sizeof(add), "%u\t%d\t%lld\t%u\n", id, best, best_when, count + 1);
   strlcat(out, add, size);
   rr_write(path, out, strlen(out));
   rr_cache_drop();
   free(out);
   free(buf);
   return best;
}

bool retrorama_server_call(const rc_api_request_t *request,
      rc_client_server_callback_t callback, void *data, rc_client_t *client)
{
   char root[DIR_MAX_LENGTH], what[32], hash[64], path[PATH_MAX_LENGTH], name[160], out[1024];
   const char *post = request->post_data;
   const rc_client_game_t *game;
   if (!retrorama_root(root, sizeof(root)))
      return false;
   out[0] = '\0';
   rr_profile_load();
   rr_param(post ? post : "", "r", what, sizeof(what));

   if (string_is_equal(what, "login2"))
   {
      unsigned xp = retrorama_xp();
      rr_quote(name, sizeof(name), rr_name);
      snprintf(out, sizeof(out), "{\"Success\":true,\"User\":\"%s\",\"Token\":\"lokal\",\"Score\":%u,\"SoftcoreScore\":%u,\"Messages\":0}",
            name, xp, xp);
   }
   else if (string_is_equal(what, "achievementsets"))
   {
      int64_t len = 0;
      char *buf   = NULL;
      if (abend_on())
      {
         len = (int64_t)abend_empty_game(out, sizeof(out));
         rr_answer(callback, data, out, (size_t)len);
         return true;
      }
      rr_param(post, "m", hash, sizeof(hash));
      if (*rr_help) /* the game without its achievements */
         snprintf(name, sizeof(name), "%s.json", rr_help);
      else if (*rr_challenge)
         snprintf(name, sizeof(name), "%s.json", rr_challenge);
      else
         snprintf(name, sizeof(name), "%s.json", rr_safe(hash) ? hash : "x");
      if (rr_path(path, sizeof(path), *rr_help ? "hilfe" : *rr_challenge ? "challenges" : "erfolge", name))
         buf = rr_read(path, &len);
      RARCH_LOG("[Retrorama] profile \"%s\", %s: %s\n", rr_name, name, buf ? "found" : "none");
      if (buf)
      {
         rr_answer(callback, data, buf, (size_t)len);
         free(buf);
         return true;
      }
      strlcpy(out, "{\"Success\":false,\"Error\":\"Unknown game\",\"Code\":\"not_found\",\"Status\":404}", sizeof(out));
   }
   else if (string_is_equal(what, "startsession"))
   {
      char *buf = rr_unlocks();
      if (buf)
      {
         rr_answer(callback, data, buf, strlen(buf));
         free(buf);
         return true;
      }
   }
   else if (string_is_equal(what, "awardachievement"))
   {
      rc_client_user_game_summary_t sum;
      const rc_client_achievement_t *a;
      unsigned id, xp;
      rr_param(post, "a", name, sizeof(name));
      id   = (unsigned)strtoul(name, NULL, 10);
      a    = rc_client_get_achievement_info(client, id);
      game = rc_client_get_game_info(client);
      rr_unlock_add(id, a ? a->points : 0, game && game->hash ? game->hash : "");
      rr_titles_give();
      memset(&sum, 0, sizeof(sum));
      rc_client_get_user_game_summary(client, &sum);
      xp = retrorama_xp();
      snprintf(out, sizeof(out), "{\"Success\":true,\"Score\":%u,\"SoftcoreScore\":%u,\"AchievementID\":%u,\"AchievementsRemaining\":%u}",
            xp, xp, id, sum.num_core_achievements - sum.num_unlocked_achievements);
      RARCH_LOG("[Retrorama] unlocked %u for \"%s\", %u XP\n", id, rr_name, xp);
   }
   else if (string_is_equal(what, "submitlbentry"))
   {
      const rc_client_leaderboard_t *lb;
      unsigned id;
      int score, best;
      bool known, better;
      rr_param(post, "i", name, sizeof(name));
      id    = (unsigned)strtoul(name, NULL, 10);
      rr_param(post, "s", name, sizeof(name));
      score = (int)strtol(name, NULL, 10);
      lb    = rc_client_get_leaderboard_info(client, id);
      best  = rr_best(id, score, lb && lb->lower_is_better, &known, &better);
      rr_quote(name, sizeof(name), rr_name);
      snprintf(out, sizeof(out), "{\"Success\":true,\"Response\":{\"Score\":%d,\"BestScore\":%d,"
            "\"RankInfo\":{\"Rank\":1,\"NumEntries\":\"1\"},\"TopEntries\":[{\"User\":\"%s\",\"Rank\":1,\"Score\":%d}]}}",
            score, best, name, best);
      {
         char msg[96];
         int t = (int)((int64_t)score * 100 / 60);
         snprintf(msg, sizeof(msg), "Geschafft in %d:%02d,%02d%s", t / 6000, t / 100 % 60, t % 100,
               better ? " · neue Bestzeit" : "");
         rr_say(msg, 4500);
      }
      RARCH_LOG("[Retrorama] challenge %u: %d, best %d%s\n", id, score, best, known ? "" : " (first)");
   }
   else if (string_is_equal(what, "ping"))
      strlcpy(out, "{\"Success\":true}", sizeof(out));

   if (!*out)
      strlcpy(out, "{\"Success\":false,\"Error\":\"Not available offline\"}", sizeof(out));
   rr_answer(callback, data, out, strlen(out));
   return true;
}

static void rr_say(const char *msg, unsigned ms)
{
#ifdef HAVE_GFX_WIDGETS
   if (dispwidget_get_ptr()->active)
      gfx_widget_set_generic_message(msg, ms);
   else
#endif
      runloop_msg_queue_push(msg, strlen(msg), 1, ms * 60 / 1000, true, NULL,
            MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_INFO);
}

/* After an achievement: may be the one that was missing for a title, or for two. */
static void rr_titles_give(void)
{
   char name[48], msg[256];
   unsigned id, xp, i;
   msg[0] = 0;
   for (i = 0; i < RETRORAMA_TITLES; i++)
   {
      if (     !rr_titles(RR_UNLOCKS(), NULL, 0, &id, &xp, name, sizeof(name))
            || !rr_unlock_add(id, xp, "titel"))
         break;
      strlcat(msg, *msg ? " und " : "Neuer Titel: ", sizeof(msg));
      strlcat(msg, name, sizeof(msg));
      RARCH_LOG("[Retrorama] title %u \"%s\"\n", id, name);
   }
   if (*msg)
      rr_say(msg, 5000);
}

void retrorama_help_save(const char *srm)
{
   char from[PATH_MAX_LENGTH];
   void *buf   = NULL;
   int64_t len = 0;
   size_t n    = strlen(rr_save_help);
   if (!*rr_help || !n || !srm || strncmp(srm, rr_save_help, n) || path_is_valid(srm))
      return;
   snprintf(from, sizeof(from), "%s%s", rr_save_normal, srm + n);
   if (path_is_valid(from) && filestream_read_file(from, &buf, &len) && len > 0)
      RARCH_LOG("[Retrorama] help starts with a copy of \"%s\": %s\n", from,
            filestream_write_file(srm, buf, len) ? "written" : "FAILED");
   free(buf);
}

void retrorama_challenge_over(bool reached)
{
   if (!*rr_challenge)
      return;
   rr_again = reached ? 300 : 90;
   if (!reached)
      rr_say("Nicht geschafft. Gleich nochmal!", 1200);
}

void retrorama_challenge_started(const char *name, const char *rule)
{
   char msg[256];
   snprintf(msg, sizeof(msg), "%s · %s", name, rule);
   rr_say(msg, 2500);
}

/* Gold brings silver and bronze along: one picture is enough. */
bool retrorama_popup_wanted(void)
{
   bool first = !rr_popup;
   if (!*rr_challenge)
      return true;
   rr_popup   = true;
   return first;
}

/* Read and applied right here, between two frames: the normal way of loading is closed while a
 * challenge runs, together with rewind, slow motion and cheats. */
static void rr_start_state(void)
{
   char path[PATH_MAX_LENGTH], name[80];
   void *buf   = NULL;
   int64_t len = 0;
   bool ok     = false;
   if (abend_on())
   {
      if (     abend_state(path, sizeof(path))
            && rzipstream_read_file(path, &buf, &len) && buf && len > 0)
         ok = content_deserialize_state(buf, (size_t)len);
      free(buf);
      RARCH_LOG("[Abend] start state \"%s\": %s\n", path, ok ? "loaded" : "FAILED");
      abend_state_loaded(ok);
      return;
   }
   if (*rr_help)
      snprintf(name, sizeof(name), "%s-%u.state", rr_help, rr_help_level);
   else
      snprintf(name, sizeof(name), "%s.state", rr_challenge);
   if (     rr_path(path, sizeof(path), *rr_help ? "hilfe" : "challenges", name)
         && rzipstream_read_file(path, &buf, &len) && buf && len > 0)
      ok = content_deserialize_state(buf, (size_t)len);
   free(buf);
   /* the clock and the conditions start from zero too */
   rcheevos_reset_game(true);
   rr_popup = false;
   RARCH_LOG("[Retrorama] start state of \"%s\": %s\n", *rr_help ? name : rr_challenge, ok ? "loaded" : "FAILED");
}

void retrorama_frame(void)
{
   unsigned i;
   if (rr_again && !--rr_again && (*rr_challenge || abend_on() || (*rr_help && rr_help_level)))
      rr_start_state();
   abend_frame();
   if (!*rr_help || rr_again)
      return;
   for (i = 0; i < rr_holds; i++)
   {
      uint8_t *p = rr_hold[i].cond ? rcheevos_patch_address(rr_hold[i].when) : NULL;
      if (rr_hold[i].cond && (!p || *p != rr_hold[i].is))
         continue;
      if (rr_hold[i].copy)
      {
         if (!(p = rcheevos_patch_address(rr_hold[i].from)))
            continue;
         rr_hold[i].val = *p;
      }
      if ((p = rcheevos_patch_address(rr_hold[i].addr)))
         *p = rr_hold[i].val;
   }
}

/* ---- cheats and coins ---- */

static bool rr_cheated, rr_coin, rr_coin_said;
static struct { uint8_t t; bool held; } rr_coins[16];
#define RR_COIN_DOWN  6 /* frames */
#define RR_COIN_WAIT 18 /* the machine has to count it before Start means anything */
#define RR_COIN_DONE 28

bool retrorama_cheats_begin(const char *core)
{
   char path[PATH_MAX_LENGTH];
   bool own   = *rr_challenge || abend_on(); /* these have rules of their own */
   rr_cheated = false;
   memset(rr_coins, 0, sizeof(rr_coins));
   rr_coin    = !own && core && (   string_is_equal(core, "FinalBurn Neo")
         || string_is_equal(core, "FB Alpha 2012") || string_is_equal(core, "MAME 2010"))
         && rr_path(path, sizeof(path), "muenzen-aus.txt", NULL) && !path_is_valid(path);
   if (rr_coin && !rr_coin_said)
   {
      rr_coin_said = true;
      rr_say("Start wirft die Münze selbst ein", 2500);
   }
   return !own;
}

void retrorama_cheat_used(void)
{
   if (!rr_cheated && !*rr_help)
      rr_say("Mit Cheats: Bis zum nächsten Start gibt es keine Erfolge", 2500);
   rr_cheated = true;
}

bool retrorama_cheated(void) { return rr_cheated; }
bool retrorama_coin_on(void) { return rr_coin; }

/* Once a frame and port. Start goes down: coin, a moment, Start. */
int16_t retrorama_coin(unsigned port, int16_t buttons)
{
   const int16_t coin = 1 << RETRO_DEVICE_ID_JOYPAD_SELECT, start = 1 << RETRO_DEVICE_ID_JOYPAD_START;
   bool now           = (buttons & start) != 0;
   if (!rr_coin || port >= ARRAY_SIZE(rr_coins))
      return buttons;
   if (now && !rr_coins[port].held && !rr_coins[port].t)
      rr_coins[port].t = 1;
   rr_coins[port].held = now;
   if (!rr_coins[port].t)
      return buttons;
   buttons &= ~start;
   if (rr_coins[port].t <= RR_COIN_DOWN)
      buttons |= coin;
   else if (rr_coins[port].t > RR_COIN_WAIT)
      buttons |= start;
   if (++rr_coins[port].t > RR_COIN_DONE)
      rr_coins[port].t = 0;
   return buttons;
}

void retrorama_content_closed(void)
{
   rr_challenge[0] = '\0';
   rr_help[0]      = '\0';
   rr_holds        = 0;
   rr_again        = 0;
   abend_closed();
}

void retrorama_game_ready(void)
{
   if (*rr_challenge || *rr_help || abend_on())
      rr_again = 2;
   if (*rr_help && !rr_help_said)
   {
      rr_help_said = true;
      rr_say("Mit Hilfe: Hier gibt es keine Erfolge", 2500);
   }
}

bool retrorama_abend_order(const char *id)
{
   char path[PATH_MAX_LENGTH], line[96];
   rr_restart_at = 0;
   if (!rr_safe(id) || !rr_path(path, sizeof(path), "start.txt", NULL))
      return false;
   snprintf(line, sizeof(line), "abend %s", id);
   return rr_write(path, line, strlen(line));
}

void retrorama_state_again(void)                                { rr_again = 1; }
void retrorama_say(const char *msg, unsigned ms)                { rr_say(msg, ms); }
char *retrorama_read(const char *path)                          { return rr_read(path, NULL); }
bool retrorama_write(const char *path, const char *text)        { return rr_write(path, text, strlen(text)); }

/* ---- for the menu ---- */

bool retrorama_path(char *s, size_t len, const char *dir, const char *file)
{
   return rr_path(s, len, dir, file);
}

static char *rr_rank_buf(void)
{
   char path[PATH_MAX_LENGTH];
   return rr_path(path, sizeof(path), "profilraenge.tsv", NULL) ? rr_read(path, NULL) : NULL;
}

/* profilraenge.tsv: level, from how many XP ("alle": for all achievements), name */
unsigned retrorama_ranks(retrorama_rank_t *r, unsigned max)
{
   char *buf = rr_rank_buf(), *line, *next;
   unsigned n = 0;
   for (line = buf; line && *line && n < max; line = next)
   {
      char *a, *b;
      if ((next = strchr(line, '\n')))
         *next++ = '\0';
      if (!(a = strchr(line, '\t')) || !(b = strchr(a + 1, '\t')))
         continue;
      *b++      = '\0';
      r[n].from = strcmp(a + 1, "alle") ? (unsigned)strtoul(a + 1, NULL, 10) : RETRORAMA_RANK_ALL;
      rr_first_line(b);
      strlcpy(r[n].name, b, sizeof(r[n].name));
      n++;
   }
   free(buf);
   return n;
}

static void rr_profile_read_dir(retrorama_profile_t *p, const char *dir)
{
   static retrorama_rank_t rank[RETRORAMA_RANKS];
   static unsigned ranks = 0;
   char path[PATH_MAX_LENGTH], sub[PATH_MAX_LENGTH];
   char *buf, *line;
   unsigned i, id, points;
   long long when;

   memset(p, 0, sizeof(*p));
   strlcpy(p->id, string_is_equal(dir, RR_FIRST) ? "" : dir, sizeof(p->id));
   strlcpy(p->name, *p->id ? p->id : "Spieler 1", sizeof(p->name));
   if (!ranks)
      ranks = retrorama_ranks(rank, RETRORAMA_RANKS);
   if (!rr_path(path, sizeof(path), "profile", dir))
      return;
   fill_pathname_join_special(sub, path, "name.txt", sizeof(sub));
   if ((buf = rr_read(sub, NULL)))
   {
      rr_first_line(buf);
      if (*buf)
         strlcpy(p->name, buf, sizeof(p->name));
      free(buf);
   }
   fill_pathname_join_special(sub, path, "bild.txt", sizeof(sub));
   if ((buf = rr_read(sub, NULL)))
   {
      int a = atoi(buf);
      if (a >= 0 && a < RETRORAMA_AVATARS)
         p->avatar = a;
      free(buf);
   }
   fill_pathname_join_special(sub, path, "erfolge.tsv", sizeof(sub));
   buf = rr_read(sub, NULL);
   for (line = buf; line && *line; line = strchr(line, '\n') ? strchr(line, '\n') + 1 : NULL)
      if (sscanf(line, "%u\t%lld\t%u", &id, &when, &points) == 3)
      {
         p->xp += points;
         p->count++;
      }
   free(buf);
   for (i = 0; i < ranks && rank[i].from != RETRORAMA_RANK_ALL && p->xp >= rank[i].from; i++)
   {
      p->level = (int)i;
      p->from  = rank[i].from;
      p->next  = (i + 1 < ranks && rank[i + 1].from != RETRORAMA_RANK_ALL) ? rank[i + 1].from : 0;
      strlcpy(p->rank, rank[i].name, sizeof(p->rank));
   }
}

unsigned retrorama_profile_list(retrorama_profile_t *p, unsigned max)
{
   char path[PATH_MAX_LENGTH];
   struct string_list *l;
   unsigned n = 0;
   size_t i;
   if (!max || !rr_path(path, sizeof(path), "profile", NULL))
      return 0;
   rr_profile_read_dir(&p[n++], RR_FIRST);
   if ((l = dir_list_new(path, NULL, true, true, false, false)))
   {
      dir_list_sort(l, false);
      for (i = 0; i < l->size && n < max; i++)
      {
         const char *id = path_basename(l->elems[i].data);
         if (     l->elems[i].attr.i == RARCH_DIRECTORY
               && rr_safe(id) && !string_is_equal(id, RR_FIRST))
            rr_profile_read_dir(&p[n++], id);
      }
      dir_list_free(l);
   }
   return n;
}

bool retrorama_profile_save(const retrorama_profile_t *p)
{
   char path[PATH_MAX_LENGTH], sub[PATH_MAX_LENGTH], b[16];
   const char *dir = *p->id ? p->id : RR_FIRST;
   if (!rr_safe(dir) || !rr_path(path, sizeof(path), "profile", dir))
      return false;
   if (!path_is_directory(path) && !path_mkdir(path))
      return false;
   fill_pathname_join_special(sub, path, "name.txt", sizeof(sub));
   if (!rr_write(sub, p->name, strlen(p->name)))
      return false;
   snprintf(b, sizeof(b), "%d", p->avatar);
   fill_pathname_join_special(sub, path, "bild.txt", sizeof(sub));
   rr_profile_read  = false;
   rr_all_best_read = false;
   return rr_write(sub, b, strlen(b));
}

/* The folder's name is not the player's: that one may change and holds any letters. */
bool retrorama_profile_new(const char *name, char *id, size_t len)
{
   retrorama_profile_t p;
   memset(&p, 0, sizeof(p));
   snprintf(p.id, sizeof(p.id), "p%lld", (long long)time(NULL));
   utf8cpy(p.name, sizeof(p.name), name, RETRORAMA_NAME_CHARS);
   p.avatar = (int)(time(NULL) % RETRORAMA_AVATARS);
   strlcpy(id, p.id, len);
   return retrorama_profile_save(&p);
}

/* The active profile's file, read once and again after a change */
static const char *rr_text_of(const char *name, char **cache, char *owner)
{
   char path[PATH_MAX_LENGTH], key[72];
   rr_profile_load();
   snprintf(key, sizeof(key), "%s/", rr_id);
   if (!*cache || strcmp(owner, key))
   {
      free(*cache);
      *cache = rr_profile_file(name, path, sizeof(path));
      if (!*cache && *path && path_is_valid(path))
         return ""; /* it cannot be read right now: asked for again next time */
      if (!*cache)
         *cache = strdup("");
      strlcpy(owner, key, 72);
   }
   return *cache;
}

static bool rr_line_of(const char *name, char **cache, char *owner, unsigned id, char *s, size_t len)
{
   const char *line;
   for (line = rr_text_of(name, cache, owner); line && *line; line = strchr(line, '\n') ? strchr(line, '\n') + 1 : NULL)
      if (strtoul(line, NULL, 10) == id)
      {
         strlcpy(s, line, len);
         return true;
      }
   return false;
}

static void rr_cache_drop(void)
{
   rr_own_unlocks[0] = rr_own_best[0] = '\0';
   rr_all_best_read  = false;
}

bool retrorama_unlocked(unsigned id)
{
   char s[64];
   return rr_line_of("erfolge.tsv", &rr_cache_unlocks, rr_own_unlocks, id, s, sizeof(s));
}

bool retrorama_best(unsigned id, int *value)
{
   char s[64];
   unsigned have;
   return rr_line_of("bestzeiten.tsv", &rr_cache_best, rr_own_best, id, s, sizeof(s))
      && sscanf(s, "%u\t%d", &have, value) == 2;
}

static void rr_all_best_load(void)
{
   static retrorama_profile_t p[RR_PLAYERS];
   unsigned i;
   if (rr_all_best_read)
      return;
   rr_all_best_read = true;
   for (i = 0; i < rr_all_best_num; i++)
      free(rr_all_best[i].times);
   rr_all_best_num = retrorama_profile_list(p, RR_PLAYERS);
   for (i = 0; i < rr_all_best_num; i++)
   {
      char dir[PATH_MAX_LENGTH], path[PATH_MAX_LENGTH];
      strlcpy(rr_all_best[i].id, p[i].id, sizeof(rr_all_best[i].id));
      strlcpy(rr_all_best[i].name, p[i].name, sizeof(rr_all_best[i].name));
      rr_all_best[i].times = NULL;
      if (!rr_path(dir, sizeof(dir), "profile", *p[i].id ? p[i].id : RR_FIRST))
         continue;
      fill_pathname_join_special(path, dir, "bestzeiten.tsv", sizeof(path));
      rr_all_best[i].times = rr_read(path, NULL);
   }
}

/* The best time of everybody who has a profile here. False while there is only one, or no time yet. */
bool retrorama_record(unsigned id, int *value, char *name, size_t len, bool *mine)
{
   unsigned i;
   bool found = false;
   rr_all_best_load();
   if (rr_all_best_num < 2)
      return false;
   for (i = 0; i < rr_all_best_num; i++)
   {
      char *line;
      for (line = rr_all_best[i].times; line && *line; line = strchr(line, '\n') ? strchr(line, '\n') + 1 : NULL)
      {
         unsigned have;
         int v;
         if (     sscanf(line, "%u\t%d", &have, &v) != 2 || have != id
               || (found && v >= *value))
            continue;
         found  = true;
         *value = v;
         *mine  = string_is_equal(rr_all_best[i].id, retrorama_profile_id());
         utf8cpy(name, len, rr_all_best[i].name, 14);
      }
   }
   return found;
}

void retrorama_challenge_order_cancel(void)
{
   char path[PATH_MAX_LENGTH];
   if (rr_path(path, sizeof(path), "start.txt", NULL) && path_is_valid(path))
      filestream_delete(path);
   if (rr_path(path, sizeof(path), "start.txt.neu", NULL) && path_is_valid(path))
      filestream_delete(path);
}

/* Set when a game goes to another app: coming back from it is not a new evening. */
void retrorama_pick_skip(void)
{
   char path[PATH_MAX_LENGTH];
   if (rr_path(path, sizeof(path), "zurueck.txt", NULL))
      rr_write(path, "1", 1);
}

bool retrorama_pick_skipped(void)
{
   char path[PATH_MAX_LENGTH];
   if (rr_played) /* the app starts itself anew with a game between some cores */
      return true;
   if (!rr_path(path, sizeof(path), "zurueck.txt", NULL) || !path_is_valid(path))
      return false;
   filestream_delete(path);
   return true;
}
