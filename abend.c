/* Retrorama, "Spieleabend": see abend.h.
 *
 *   <root>/abend/runden.tsv     one round a line, see runden.py: id, kind, list, console, file, seconds, badge, name,
 *                               rule, goal, out, value, unit, start, group ("boss" or nothing)
 *   <root>/abend/<start>.state  where it starts
 *   <root>/abend/stand.tsv      the evening that is on
 *   <root>/abend/zuletzt.tsv    what was played last, those come back late
 *   <root>/abend/verlauf.tsv    date, winner, everybody with points
 *   <root>/abend/bestmarken.tsv round, its seconds, value, name, date
 *
 * Goal, out and value are conditions of rcheevos, looked at once a frame. Everybody has the whole time: who dies
 * starts over while the clock runs on. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include <compat/strl.h>
#include <encodings/utf.h>
#include <features/features_cpu.h>
#include <file/file_path.h>
#include <streams/file_stream.h>
#include <string/stdstring.h>

#include "abend.h"
#include "retrorama.h"
#include "configuration.h"
#include "playlist.h"
#include "paths.h"
#include "retroarch.h"
#include "runloop.h"
#include "verbosity.h"
#include "cheevos/cheevos.h"
#include "deps/rcheevos/include/rc_runtime_types.h"
#ifdef HAVE_GFX_WIDGETS
#include "gfx/gfx_widgets.h"
#endif
#ifdef HAVE_MENU
#include "menu/menu_driver.h"
#endif

#define AB_TRACKER 0x5AB0 /* id of the clock among the leaderboards */
#define AB_AFTER 150      /* frames the game goes on after the end of a turn */

static abend_t ab;
static char *ab_buf;                        /* runden.tsv, the strings of the pool point into it */
static abend_round_t ab_pool[ABEND_POOL];
static int ab_pool_num;
static int ab_plan[ABEND_ROUNDS];           /* of this evening, places in the pool */
static char ab_on[32];                      /* the round the loaded game was started for */
static char ab_game[PATH_MAX_LENGTH];       /* and its file */
static bool ab_go_wanted;                   /* a turn begins as soon as its game is there */
static bool ab_ordered;                     /* ... and that game is loading */
static retro_time_t ab_go_at;
static bool ab_live;                        /* the state is in, the clock runs */
static unsigned ab_frames, ab_after;
static int ab_best;
static char ab_shown[48];
static void *ab_mem[3];
static rc_trigger_t *ab_goal, *ab_out;
static rc_value_t *ab_value;

static const unsigned ab_points[] = {5, 3, 2, 1};

const abend_t *abend_get(void) { return &ab; }
bool abend_running(void)       { return ab.phase == ABEND_PLAY && (ab_live || ab_after); }
bool abend_finale(void)        { return ab.num_rounds > 2 && ab.at == ab.num_rounds - 1; }
bool abend_on(void)            { return *ab_on != '\0'; }

static char *ab_file(const char *name, char *path, size_t len)
{
   return retrorama_path(path, len, "abend", name) ? retrorama_read(path) : NULL;
}

static void ab_store(const char *name, const char *data)
{
   char path[PATH_MAX_LENGTH];
   if (retrorama_path(path, sizeof(path), "abend", name))
      retrorama_write(path, data);
}

/* The next field, tabs between them; the line ends the last one */
static char *ab_field(char **s)
{
   char *f = *s;
   char *t = f ? strchr(f, '\t') : NULL;
   if (!f)
      return (char*)"";
   if (t)
      *t++ = '\0';
   *s = t;
   return f;
}

static char *ab_line(char **next)
{
   char *l = *next, *e;
   if (!l || !*l)
      return NULL;
   if ((e = strchr(l, '\n')))
      *e++ = '\0';
   l[strcspn(l, "\r")] = '\0';
   *next = e;
   return l;
}

/* ---- the pool ---- */

static playlist_t *ab_list_open(const char *name)
{
   playlist_config_t cfg;
   char file[128];
   settings_t *settings = config_get_ptr();
   memset(&cfg, 0, sizeof(cfg));
   cfg.capacity = COLLECTION_SIZE;
   snprintf(file, sizeof(file), "%s.lpl", name);
   fill_pathname_join_special(cfg.path, settings->paths.directory_playlist, file, sizeof(cfg.path));
   return path_is_valid(cfg.path) ? playlist_init(&cfg) : NULL;
}

static const struct playlist_entry *ab_list_find(playlist_t *l, const char *file)
{
   const struct playlist_entry *e = NULL;
   size_t i, n = playlist_size(l);
   for (i = 0; i < n; i++)
   {
      const char *p;
      playlist_get_index(l, i, &e);
      if (!e || !(p = e->path))
         continue;
      if (string_is_equal(path_basename_nocompression(p), file))
         return e;
   }
   return NULL;
}

static void ab_pool_read(void)
{
   char path[PATH_MAX_LENGTH];
   char *next, *line;
   int i, k;
   if (ab_buf || !(ab_buf = ab_file("runden.tsv", path, sizeof(path))))
      return;
   ab_pool_num = 0;
   next        = ab_buf;
   while ((line = ab_line(&next)) && ab_pool_num < ABEND_POOL)
   {
      abend_round_t *r = &ab_pool[ab_pool_num];
      const char *kind;
      if (*line == '#' || !*line)
         continue;
      memset(r, 0, sizeof(*r));
      strlcpy(r->id, ab_field(&line), sizeof(r->id));
      kind       = ab_field(&line);
      r->kind    = !strcmp(kind, "duell") ? ABEND_DUEL : !strcmp(kind, "max") ? ABEND_MAX
                 : !strcmp(kind, "ende") ? ABEND_END : ABEND_TIME;
      strlcpy(r->list, ab_field(&line), sizeof(r->list));
      r->console = (unsigned)strtoul(ab_field(&line), NULL, 10);
      strlcpy(r->file, ab_field(&line), sizeof(r->file));
      r->seconds = (unsigned)strtoul(ab_field(&line), NULL, 10);
      strlcpy(r->badge, ab_field(&line), sizeof(r->badge));
      strlcpy(r->name,  ab_field(&line), sizeof(r->name));
      strlcpy(r->rule,  ab_field(&line), sizeof(r->rule));
      r->goal    = ab_field(&line);
      r->out     = ab_field(&line);
      r->value   = ab_field(&line);
      strlcpy(r->unit,  ab_field(&line), sizeof(r->unit));
      strlcpy(r->start, ab_field(&line), sizeof(r->start));
      r->boss    = !strcmp(ab_field(&line), "boss");
      if (*r->start && r->seconds)
         ab_pool_num++;
   }
   /* which of them can be played: each list is opened once */
   for (i = 0; i < ab_pool_num; i++)
   {
      playlist_t *l;
      for (k = 0; k < i && strcmp(ab_pool[k].list, ab_pool[i].list); k++);
      if (k < i || !(l = ab_list_open(ab_pool[i].list)))
         continue;
      for (k = i; k < ab_pool_num; k++)
         if (!strcmp(ab_pool[k].list, ab_pool[i].list) && ab_list_find(l, ab_pool[k].file))
         {
            char state[48];
            snprintf(state, sizeof(state), "%s.state", ab_pool[k].start);
            ab_pool[k].there = retrorama_path(path, sizeof(path), "abend", state) && path_is_valid(path);
         }
      playlist_free(l);
   }
   for (i = k = 0; i < ab_pool_num; i++)
      k += ab_pool[i].there ? 1 : 0;
   RARCH_LOG("[Abend] %d rounds, %d can be played.\n", ab_pool_num, k);
}

/* Everybody fights a boss alone, two controllers change nothing there */
static bool ab_fits(const abend_round_t *r, bool duels, bool bosses)
{
   return r->there && (bosses ? r->boss && r->kind != ABEND_DUEL : duels || r->kind != ABEND_DUEL);
}

unsigned abend_available(bool duels, bool bosses)
{
   int i;
   unsigned n = 0;
   ab_pool_read();
   for (i = 0; i < ab_pool_num; i++)
      if (ab_fits(&ab_pool[i], duels, bosses))
         n++;
   return n;
}

static int ab_pool_find(const char *id)
{
   int i;
   ab_pool_read();
   for (i = 0; i < ab_pool_num; i++)
      if (!strcmp(ab_pool[i].id, id))
         return i;
   return -1;
}

/* ---- the evening ---- */

static void ab_save(void)
{
   char s[4096];
   size_t n;
   int i;
   n = snprintf(s, sizeof(s), "V\t1\t%lld\t%d\t%d\t%d\t%u\t%d\n", (long long)time(NULL), ab.at, ab.num_rounds,
         ab.duels ? 1 : 0, ab.records, ab.bosses ? 1 : 0);
   for (i = 0; i < ab.num_players && n < sizeof(s); i++)
      n += snprintf(s + n, sizeof(s) - n, "P\t%s\t%s\t%d\t%d\t%u\t%d\n",
            ab.p[i].id, ab.p[i].name, ab.p[i].avatar, ab.p[i].level, ab.p[i].points, ab.p[i].joker_gone ? 1 : 0);
   for (i = 0; i < ab.num_rounds && n < sizeof(s); i++)
      n += snprintf(s + n, sizeof(s) - n, "R\t%s\n", ab_pool[ab_plan[i]].id);
   if (n < sizeof(s))
      ab_store("stand.tsv", s);
}

static void ab_forget(void)
{
   char path[PATH_MAX_LENGTH];
   if (retrorama_path(path, sizeof(path), "abend", "stand.tsv") && path_is_valid(path))
      filestream_delete(path);
}

static unsigned ab_random(unsigned n)
{
   static uint32_t x;
   if (!x)
      x = (uint32_t)time(NULL) * 2654435761u | 1u;
   x ^= x << 13; x ^= x >> 17; x ^= x << 5;
   return n ? x % n : 0;
}

/* ---- the best marks ---- */

/* Is that better than the mark there is? In a race against the clock only who got there counts. */
static bool ab_better(bool reached, int value)
{
   if (ab.round.kind == ABEND_DUEL)
      return false;
   if (ab.round.kind == ABEND_TIME)
      return reached && (!ab.best || value < ab.best_value);
   return value > 0 && (!ab.best || value > ab.best_value);
}

static void ab_best_read(void)
{
   char path[PATH_MAX_LENGTH];
   char *buf = NULL, *next, *line;
   ab.best       = false;
   ab.best_value = 0;
   *ab.best_name = '\0';
   if (ab.round.kind == ABEND_DUEL || !(buf = ab_file("bestmarken.tsv", path, sizeof(path))))
      return;
   next = buf;
   while ((line = ab_line(&next)))
   {
      if (!string_is_equal(ab_field(&line), ab.round.id))
         continue;
      /* a round with another time is another round */
      if (strtoul(ab_field(&line), NULL, 10) != ab.round.seconds)
         continue;
      ab.best_value = atoi(ab_field(&line));
      ab.best       = ab.best_value > 0;
      strlcpy(ab.best_name, ab_field(&line), sizeof(ab.best_name));
   }
   free(buf);
}

static void ab_best_write(void)
{
   char path[PATH_MAX_LENGTH], add[192];
   char *buf  = ab_file("bestmarken.tsv", path, sizeof(path)), *next = buf, *line, *out;
   size_t size;
   if (!buf && path_is_valid(path)) /* there, but not to be read: the others are not lost */
      return;
   snprintf(add, sizeof(add), "%s\t%u\t%d\t%s\t%lld\n", ab.round.id, ab.round.seconds, ab.best_value,
         ab.best_name, (long long)time(NULL));
   size = (buf ? strlen(buf) : 0) + strlen(add) + 2;
   if ((out = (char*)malloc(size)))
   {
      size_t n = strlen(ab.round.id);
      *out     = '\0';
      while ((line = ab_line(&next)))
         if (*line && !(!strncmp(line, ab.round.id, n) && line[n] == '\t'))
         {
            strlcat(out, line, size);
            strlcat(out, "\n", size);
         }
      strlcat(out, add, size);
      retrorama_write(path, out);
      free(out);
   }
   free(buf);
}

/* ---- the joker ---- */

/* Not in duels, where two sit there, and not in the last round, which counts twice anyway */
bool abend_joker_possible(const abend_t *e)
{
   return e->phase == ABEND_CARD && e->round.kind != ABEND_DUEL && e->num_players > 1
      && !(e->num_rounds > 2 && e->at == e->num_rounds - 1) && !e->p[e->who[e->turn][0]].joker_gone;
}

bool abend_joker(void)
{
   abend_player_t *p = &ab.p[ab.who[ab.turn][0]];
   if (!abend_joker_possible(&ab))
      return false;
   p->joker = !p->joker;
   return true;
}

/* Who plays when. Alone: everybody once, those who are behind first. Duels: pairs; with an odd number a ring,
 * everybody plays twice. */
static void ab_round_begin(void)
{
   int i, k, order[ABEND_PLAYERS];
   ab.round = ab_pool[ab_plan[ab.at]];
   for (i = 0; i < ab.num_players; i++)
   {
      ab.p[i].played = ab.p[i].reached = false;
      ab.p[i].value  = 0;
      ab.p[i].got    = 0;
      ab.p[i].place  = 0;
      ab.p[i].record = ab.p[i].joker = false;
      order[i]       = i;
   }
   for (i = ab.num_players - 1; i > 0; i--)
   {
      int t;
      k        = (int)ab_random(i + 1);
      t        = order[i];
      order[i] = order[k];
      order[k] = t;
   }
   memset(ab.winner, -1, sizeof(ab.winner));
   if (ab.round.kind == ABEND_DUEL)
   {
      bool ring    = (ab.num_players & 1) != 0;
      ab.num_turns = ring ? ab.num_players : ab.num_players / 2;
      for (i = 0; i < ab.num_turns; i++)
      {
         ab.who[i][0] = (signed char)order[ring ? i : i * 2];
         ab.who[i][1] = (signed char)order[ring ? (i + 1) % ab.num_players : i * 2 + 1];
      }
   }
   else
   {
      ab.num_turns = ab.num_players;
      for (i = 0; i < ab.num_turns; i++)
      {
         ab.who[i][0] = (signed char)order[i];
         ab.who[i][1] = -1;
      }
   }
   ab.turn   = 0;
   ab.done   = ab.broken = ab.failed = false;
   ab.phase  = ABEND_CARD;
   ab_best_read();
   ab.best_before = ab.best;
   ab_save();
}

static bool ab_in_text(const char *text, const char *id)
{
   size_t n = strlen(id);
   const char *p;
   for (p = text; p && (p = strstr(p, id)); p++)
      if ((p == text || p[-1] == '\n') && (p[n] == '\n' || p[n] == '\0'))
         return true;
   return false;
}

bool abend_begin(const abend_player_t *p, int num, int rounds, bool duels, bool bosses)
{
   int cand[ABEND_POOL], n = 0, i, k;
   char path[PATH_MAX_LENGTH], *old;
   ab_pool_read();
   if (num < 1 || num > ABEND_PLAYERS)
      return false;
   if (num < 2)
      duels = false;
   for (i = 0; i < ab_pool_num; i++)
      if (ab_fits(&ab_pool[i], duels, bosses))
         cand[n++] = i;
   if (!n)
      return false;
   for (i = n - 1; i > 0; i--)
   {
      int t   = cand[i];
      k       = (int)ab_random(i + 1);
      cand[i] = cand[k];
      cand[k] = t;
   }
   /* what came last time goes to the end */
   if ((old = ab_file("zuletzt.tsv", path, sizeof(path))))
   {
      int sorted[ABEND_POOL], m = 0;
      for (k = 0; k < 2; k++)
         for (i = 0; i < n; i++)
            if (ab_in_text(old, ab_pool[cand[i]].id) == (k == 1))
               sorted[m++] = cand[i];
      memcpy(cand, sorted, sizeof(int) * n);
      free(old);
   }
   if (rounds > ABEND_ROUNDS)
      rounds = ABEND_ROUNDS;
   if (rounds > n)
      rounds = n;
   memset(&ab, 0, sizeof(ab));
   ab.duels  = duels;
   ab.bosses = bosses;
   /* never the same game twice in a row, and no two duels, as long as there is something else */
   for (ab.num_rounds = 0; ab.num_rounds < rounds; ab.num_rounds++)
   {
      const abend_round_t *last = ab.num_rounds ? &ab_pool[ab_plan[ab.num_rounds - 1]] : NULL;
      int pick = -1, pass;
      for (pass = 0; pass < 3 && pick < 0; pass++)
         for (i = 0; i < n && pick < 0; i++)
         {
            const abend_round_t *r = cand[i] < 0 ? NULL : &ab_pool[cand[i]];
            if (     r && (!last || pass == 2
                     || (strcmp(r->file, last->file)
                        && (pass == 1 || r->kind != ABEND_DUEL || last->kind != ABEND_DUEL))))
               pick = i;
         }
      ab_plan[ab.num_rounds] = cand[pick];
      cand[pick]             = -1;
   }
   ab.num_players = num;
   memcpy(ab.p, p, sizeof(*p) * num);
   for (i = 0; i < num; i++)
   {
      ab.p[i].points     = 0;
      ab.p[i].joker_gone = false;
   }
   {
      char s[ABEND_ROUNDS * 34];
      s[0] = '\0';
      for (i = 0; i < ab.num_rounds; i++)
      {
         strlcat(s, ab_pool[ab_plan[i]].id, sizeof(s));
         strlcat(s, "\n", sizeof(s));
      }
      ab_store("zuletzt.tsv", s);
   }
   ab_round_begin();
   RARCH_LOG("[Abend] begins: %d players, %d rounds.\n", num, ab.num_rounds);
   return true;
}

bool abend_again(void)
{
   abend_player_t p[ABEND_PLAYERS];
   int num = ab.num_players, rounds = ab.num_rounds;
   bool duels = ab.duels, bosses = ab.bosses;
   if (ab.phase != ABEND_FINAL)
      return false;
   memcpy(p, ab.p, sizeof(p));
   return abend_begin(p, num, rounds, duels, bosses);
}

static bool ab_stand_read(bool take)
{
   char path[PATH_MAX_LENGTH];
   char *buf = ab_file("stand.tsv", path, sizeof(path)), *next = buf, *line;
   abend_t t;
   int plan[ABEND_ROUNDS], n = 0, want = 0;
   bool ok = false;
   memset(&t, 0, sizeof(t));
   while ((line = ab_line(&next)))
   {
      char *f = ab_field(&line);
      if (*f == 'V')
      {
         long long when;
         ab_field(&line);
         when = strtoll(ab_field(&line), NULL, 10);
         t.at = atoi(ab_field(&line));
         want = atoi(ab_field(&line));
         t.duels   = atoi(ab_field(&line)) != 0;
         t.records = (unsigned)strtoul(ab_field(&line), NULL, 10);
         t.bosses  = atoi(ab_field(&line)) != 0;
         ok   = (long long)time(NULL) - when < 86400;
      }
      else if (*f == 'P' && t.num_players < ABEND_PLAYERS)
      {
         abend_player_t *p = &t.p[t.num_players++];
         strlcpy(p->id,   ab_field(&line), sizeof(p->id));
         strlcpy(p->name, ab_field(&line), sizeof(p->name));
         p->avatar = atoi(ab_field(&line));
         p->level  = atoi(ab_field(&line));
         p->points = (unsigned)strtoul(ab_field(&line), NULL, 10);
         p->joker_gone = atoi(ab_field(&line)) != 0;
      }
      else if (*f == 'R' && n < ABEND_ROUNDS)
      {
         int k = ab_pool_find(ab_field(&line));
         if (k < 0 || !ab_pool[k].there)
            break;
         plan[n++] = k;
      }
   }
   free(buf);
   ok = ok && t.num_players > 0 && n && n == want && t.at >= 0 && t.at < n;
   if (ok && take)
   {
      t.num_rounds = n;
      ab           = t;
      memcpy(ab_plan, plan, sizeof(plan));
      ab_round_begin();
   }
   return ok;
}

bool abend_unfinished(void) { return ab_stand_read(false); }
bool abend_continue(void)   { return ab_stand_read(true); }

unsigned abend_won(const char *id)
{
   char path[PATH_MAX_LENGTH];
   char *buf = ab_file("verlauf.tsv", path, sizeof(path)), *next = buf, *line;
   unsigned n = 0;
   while ((line = ab_line(&next)))
   {
      char *who;
      ab_field(&line);
      /* several winners with ", " between their ids; the first profile stands there as "_erstes" */
      who = ab_field(&line);
      while (who && *who)
      {
         char *c = strchr(who, ',');
         if (c)
            *c++ = '\0';
         if (string_is_equal(who, *id ? id : "_erstes"))
            n++;
         who = c;
      }
   }
   free(buf);
   return n;
}

static void ab_history(void)
{
   char path[PATH_MAX_LENGTH], add[1024];
   char *buf, *out;
   size_t n, size;
   int i;
   bool first = true;
   n = snprintf(add, sizeof(add), "%lld\t", (long long)time(NULL));
   for (i = 0; i < ab.num_players; i++)
      if (ab.p[i].place == 1)
      {
         n    += snprintf(add + n, sizeof(add) - n, "%s%s", first ? "" : ",", *ab.p[i].id ? ab.p[i].id : "_erstes");
         first = false;
      }
   for (i = 0; i < ab.num_players && n < sizeof(add); i++)
      n += snprintf(add + n, sizeof(add) - n, "\t%s=%u", ab.p[i].name, ab.p[i].points);
   if (n < sizeof(add) - 1)
      strlcat(add, "\n", sizeof(add));
   buf = ab_file("verlauf.tsv", path, sizeof(path));
   if (!buf && path_is_valid(path)) /* there, but not to be read: nothing is lost by not writing */
      return;
   size = (buf ? strlen(buf) : 0) + strlen(add) + 1;
   if ((out = (char*)malloc(size)))
   {
      strlcpy(out, buf ? buf : "", size);
      strlcat(out, add, size);
      retrorama_write(path, out);
      free(out);
   }
   free(buf);
}

/* a before b? */
static int ab_cmp(const abend_player_t *a, const abend_player_t *b)
{
   if (ab.round.kind == ABEND_TIME)
   {
      if (a->reached != b->reached)
         return a->reached ? -1 : 1;
      if (a->reached)
         return a->value < b->value ? -1 : a->value > b->value;
   }
   return a->value > b->value ? -1 : a->value < b->value;
}

static void ab_places_table(void)
{
   int i, k;
   for (i = 0; i < ab.num_players; i++)
      for (ab.p[i].place = 1, k = 0; k < ab.num_players; k++)
         if (ab.p[k].points > ab.p[i].points)
            ab.p[i].place++;
}

/* All turns are over: points. The last round counts twice. */
static void ab_round_end(void)
{
   int i, k;
   unsigned twice = abend_finale() ? 2 : 1;
   if (ab.round.kind == ABEND_DUEL)
   {
      bool ring = (ab.num_players & 1) != 0; /* two duels each: a win counts less */
      for (i = 0; i < ab.num_turns; i++)
      {
         abend_player_t *a = &ab.p[ab.who[i][0]], *b = &ab.p[ab.who[i][1]];
         if (ab.winner[i] == 2)
         {
            a->got += ring ? 1 : 2;
            b->got += ring ? 1 : 2;
         }
         else if (ab.winner[i] >= 0)
            (ab.winner[i] ? b : a)->got += ring ? 3 : 5;
      }
   }
   else
      for (i = 0; i < ab.num_players; i++)
      {
         unsigned place = 0;
         abend_player_t *p = &ab.p[i];
         for (k = 0; k < ab.num_players; k++)
            if (ab_cmp(&ab.p[k], p) < 0)
               place++;
         if (ab.num_players == 1) /* alone: against the best mark, ab_turn_end has looked */
            continue;
         p->got = !p->reached && p->value <= 0 ? 0
                : ab_points[place < ARRAY_SIZE(ab_points) ? place : ARRAY_SIZE(ab_points) - 1];
      }
   for (i = 0; i < ab.num_players; i++)
   {
      ab.p[i].got    *= twice * (ab.p[i].joker ? 2 : 1);
      if (ab.p[i].record && ab.num_players > 1) /* the best mark beaten: one more */
         ab.p[i].got++;
      if (ab.p[i].joker)
         ab.p[i].joker_gone = true;
      ab.p[i].points += ab.p[i].got;
   }
   ab_places_table();
   ab.phase = ABEND_STAND;
   for (i = 0; i < ab.num_players; i++)
      RARCH_LOG("[Abend] round %d \"%s\": %s %d%s, %u points, %u in all.\n", ab.at + 1, ab.round.id, ab.p[i].name,
            ab.p[i].value, ab.p[i].reached ? " (goal)" : "", ab.p[i].got, ab.p[i].points);
}

void abend_next(void)
{
   if (ab.phase != ABEND_STAND)
      return;
   if (++ab.at < ab.num_rounds)
   {
      ab_round_begin();
      return;
   }
   ab.at    = ab.num_rounds - 1;
   ab.phase = ABEND_FINAL;
   ab_places_table();
   if (ab.num_players > 1) /* alone nobody has won an evening */
      ab_history();
   ab_forget();
}

static void ab_parse_free(void)
{
   int i;
   for (i = 0; i < 3; i++)
   {
      free(ab_mem[i]);
      ab_mem[i] = NULL;
   }
   ab_goal  = ab_out = NULL;
   ab_value = NULL;
}

static void ab_clock(const char *s)
{
#ifdef HAVE_GFX_WIDGETS
   if (dispwidget_get_ptr()->active && !string_is_equal(s ? s : "", ab_shown))
      gfx_widgets_set_leaderboard_display(AB_TRACKER, s);
#endif
   strlcpy(ab_shown, s ? s : "", sizeof(ab_shown));
}

void abend_clock_hide(void) { ab_clock(NULL); }

static void ab_stop(void)
{
   ab_live = ab_go_wanted = ab_ordered = false;
   ab_after = 0;
   ab_clock(NULL);
}

void abend_skip(void)
{
   if (ab.phase != ABEND_CARD && ab.phase != ABEND_PLAY)
      return;
   ab_stop();
   ab.phase = ABEND_STAND;
   abend_next();
}

void abend_leave(bool keep)
{
   ab_stop();
   ab_parse_free();
   if (!keep)
      ab_forget();
   if (!(runloop_get_flags() & RUNLOOP_FLAG_CORE_RUNNING))
      abend_closed();
   memset(&ab, 0, sizeof(ab));
}

/* Is the game of this round the one that is loaded? */
static bool ab_here(void)
{
   return *ab_on && string_is_equal(path_basename_nocompression(ab_game), ab.round.file);
}

bool abend_game(char *path, size_t path_len, char *core, size_t core_len, char *label, size_t label_len)
{
   playlist_t *l;
   const struct playlist_entry *e;
   bool ok = false;
   if (ab_here())
      return false;
   *path = *core = *label = '\0';
   if ((l = ab_list_open(ab.round.list)))
   {
      if ((e = ab_list_find(l, ab.round.file)))
      {
         strlcpy(path,  e->path, path_len);
         strlcpy(core,  e->core_path ? e->core_path : "", core_len);
         strlcpy(label, e->label ? e->label : "", label_len);
         ok = *path && *core && path_is_valid(path);
      }
      playlist_free(l);
   }
   if (!ok)
      *path = '\0';
   return true;
}

static void *ab_alloc(int i, int size, const char *what)
{
   if (size <= 0)
   {
      RARCH_ERR("[Abend] \"%s\": %s cannot be read (%d).\n", ab.round.id, what, size);
      return NULL;
   }
   return (ab_mem[i] = calloc(1, (size_t)size + 16));
}

static bool ab_parse(void)
{
   void *m;
   ab_parse_free();
   if (*ab.round.goal && (m = ab_alloc(0, rc_trigger_size(ab.round.goal), "goal")))
      ab_goal  = rc_parse_trigger(m, ab.round.goal, NULL, 0);
   if (*ab.round.out && (m = ab_alloc(1, rc_trigger_size(ab.round.out), "out")))
      ab_out   = rc_parse_trigger(m, ab.round.out, NULL, 0);
   if (*ab.round.value && (m = ab_alloc(2, rc_value_size(ab.round.value), "value")))
      ab_value = rc_parse_value(m, ab.round.value, NULL, 0);
   return (!*ab.round.goal || ab_goal) && (!*ab.round.out || ab_out) && (!*ab.round.value || ab_value);
}

bool abend_go(void)
{
   if (ab.phase != ABEND_CARD || !ab_parse())
   {
      ab.failed = true;
      return false;
   }
   ab.failed    = ab.broken = false;
   ab.done      = false;
   ab.phase     = ABEND_PLAY;
   ab_go_wanted = true;
   ab_ordered   = false;
   ab_go_at     = cpu_features_get_time_usec();
   ab_live      = false;
   ab_frames    = 0;
   ab_after     = 0;
   ab_best      = 0;
   if (ab_here())
   {
      strlcpy(ab_on, ab.round.id, sizeof(ab_on));
      retrorama_state_again();
      return true;
   }
   return retrorama_abend_order(ab.round.id);
}

void abend_not_started(void)
{
   ab_stop();
   if (!(runloop_get_flags() & RUNLOOP_FLAG_CORE_RUNNING))
      abend_closed();
   ab.phase  = ABEND_CARD;
   ab.failed = true;
}

bool abend_overdue(void)
{
   return ab_go_wanted && cpu_features_get_time_usec() - ab_go_at > 12000000;
}

bool abend_order(const char *id)
{
   strlcpy(ab_on, id, sizeof(ab_on));
   strlcpy(ab_game, path_get(RARCH_PATH_CONTENT), sizeof(ab_game));
   ab_ordered = true;
   return true;
}

bool abend_state(char *path, size_t len)
{
   char name[48];
   snprintf(name, sizeof(name), "%s.state", ab.round.start);
   return retrorama_path(path, len, "abend", name);
}

void abend_state_loaded(bool ok)
{
   if (!ab_go_wanted && !ab_live)
      return;
   ab_go_wanted = ab_ordered = false;
   if (!ok)
   {
      abend_not_started();
#ifdef HAVE_MENU
      if (!(menu_state_get_ptr()->flags & MENU_ST_FLAG_ALIVE))
         command_event(CMD_EVENT_MENU_TOGGLE, NULL);
#endif
      return;
   }
   if (ab_goal)
      rc_reset_trigger(ab_goal);
   if (ab_out)
      rc_reset_trigger(ab_out);
   if (!ab_live)
      strlcpy(ab_game, path_get(RARCH_PATH_CONTENT), sizeof(ab_game));
   ab_live = true;
}

static uint32_t RC_CCONV ab_peek(uint32_t address, uint32_t num, void *ud)
{
   uint32_t v = 0, i;
   (void)ud;
   for (i = 0; i < num && i < 4; i++)
   {
      const uint8_t *p = rcheevos_patch_address(address + i);
      if (p)
         v |= (uint32_t)*p << (8 * i);
   }
   return v;
}

void abend_result(char *s, size_t len, const abend_round_t *r, const abend_player_t *p)
{
   if (r->kind == ABEND_TIME)
   {
      int c = (int)((int64_t)p->value * 100 / 60);
      if (p->reached)
         snprintf(s, len, "%d:%02d,%02d", c / 6000, c / 100 % 60, c % 100);
      else
         strlcpy(s, "nicht im Ziel", len);
   }
   else
      snprintf(s, len, "%d %s", p->value, r->unit);
}

/* Alone, before the mark is written: 5 for a new one, 3 for nearly or the first one, 1 for anything else */
static unsigned ab_alone(const abend_player_t *a)
{
   bool there = ab.round.kind == ABEND_TIME ? a->reached : a->value > 0;
   if (!there)
      return a->value > 0 ? 1 : 0;
   if (!ab.best)
      return 3;
   if (ab_better(a->reached, a->value))
      return 5;
   if (ab.round.kind == ABEND_TIME)
      return (int64_t)a->value * 10 <= (int64_t)ab.best_value * 11 ? 3 : 1;
   return (int64_t)a->value * 10 >= (int64_t)ab.best_value * 9 ? 3 : 1;
}

/* winner: of a duel; 2 is a draw */
static void ab_turn_end(bool reached, int winner)
{
   char msg[160], res[48];
   abend_player_t *a = &ab.p[ab.who[ab.turn][0]];
   if (ab.round.kind == ABEND_DUEL)
   {
      ab.winner[ab.turn] = (signed char)winner;
      a->played          = ab.p[ab.who[ab.turn][1]].played = true;
      if (winner == 2)
         strlcpy(msg, "Unentschieden!", sizeof(msg));
      else
         snprintf(msg, sizeof(msg), "%s gewinnt!", ab.p[ab.who[ab.turn][winner]].name);
   }
   else
   {
      a->played  = true;
      a->reached = reached;
      a->value   = ab.round.kind == ABEND_TIME && reached ? (int)ab_frames : ab_best;
      abend_result(res, sizeof(res), &ab.round, a);
      snprintf(msg, sizeof(msg), "%s: %s", reached ? "Geschafft" : "Zeit ist um", res);
      if (ab.num_players == 1)
         a->got = ab_alone(a);
      if (ab_better(a->reached, a->value))
      {
         int i;
         ab.best       = true;
         ab.best_value = a->value;
         strlcpy(ab.best_name, a->name, sizeof(ab.best_name));
         ab_best_write();
         if (ab.best_before) /* the first ones of a round have nothing to beat */
         {
            /* only who holds it in the end gets the point */
            for (i = 0; i < ab.num_players; i++)
            {
               ab.records       -= ab.p[i].record ? 1 : 0;
               ab.p[i].record    = false;
            }
            a->record = true;
            ab.records++;
            snprintf(msg, sizeof(msg), "Neue Bestmarke: %s", res);
         }
      }
   }
   retrorama_say(msg, 1300);
   RARCH_LOG("[Abend] turn %d of \"%s\" after %u frames: %s\n", ab.turn + 1, ab.round.id, ab_frames, msg);
   ab_live  = false;
   ab_after = AB_AFTER;
   ab_clock(NULL);
}

void abend_frame(void)
{
   bool goal, out;
   int value;
   unsigned limit = ab.round.seconds * 60;
   if (!*ab_on || ab.phase != ABEND_PLAY)
      return;
   if (ab_after)
   {
      if (--ab_after)
         return;
      ab.done = true;
      if (++ab.turn >= ab.num_turns)
         ab_round_end();
      else
         ab.phase = ABEND_CARD;
#ifdef HAVE_MENU
      if (!(menu_state_get_ptr()->flags & MENU_ST_FLAG_ALIVE))
         command_event(CMD_EVENT_MENU_TOGGLE, NULL);
#endif
      return;
   }
   if (!ab_live)
      return;
   ab_frames++;
   /* all of them in every frame, or the values of the frame before would be old ones */
   goal  = ab_goal  && rc_test_trigger(ab_goal, ab_peek, NULL, NULL) != 0;
   out   = ab_out   && rc_test_trigger(ab_out,  ab_peek, NULL, NULL) != 0;
   value = ab_value ? rc_evaluate_value(ab_value, ab_peek, NULL, NULL) : 0;
   if (ab.round.kind == ABEND_DUEL || ab.round.kind == ABEND_END || value > ab_best)
      ab_best = value;
   if (ab.round.kind == ABEND_DUEL)
   {
      if (goal || out)
         ab_turn_end(true, goal && out ? 2 : goal ? 0 : 1);
      else if (ab_frames >= limit)
         ab_turn_end(false, value > 0 ? 0 : value < 0 ? 1 : 2);
   }
   else if (goal)
      ab_turn_end(true, 0);
   else if (ab_frames >= limit)
      ab_turn_end(false, 0);
   else if (out)
      retrorama_state_again(); /* over, the clock runs on */
   if (ab_live && (ab_frames % 6 == 1))
   {
      char s[48];
      size_t n;
      unsigned left = (limit - ab_frames + 59) / 60;
      n = snprintf(s, sizeof(s), "%u:%02u", left / 60, left % 60);
      if (ab.round.kind == ABEND_MAX || ab.round.kind == ABEND_END)
         snprintf(s + n, sizeof(s) - n, "   %d", ab_best);
      ab_clock(s);
   }
}

/* The game went, by the menu or because the next one comes */
void abend_closed(void)
{
   /* the one before goes while the next one is on its way */
   if (ab_go_wanted && ab_ordered)
      return;
   ab_on[0]   = '\0';
   ab_game[0] = '\0';
   if (ab.phase == ABEND_PLAY && (ab_live || ab_after))
   {
      ab.phase  = ABEND_CARD;
      ab.broken = true;
   }
   if (ab_live || ab_after)
      ab_stop();
}

/* What rcheevos gets as the set of achievements: none, but it knows the console and so the memory */
size_t abend_empty_game(char *s, size_t len)
{
   return snprintf(s, len, "{\"Success\":true,\"GameId\":9900000,\"Title\":\"Spieleabend\",\"ConsoleId\":%u,\"ImageIconUrl\":\"\","
         "\"RichPresenceGameId\":9900000,\"RichPresencePatch\":\"\",\"Sets\":[{\"AchievementSetId\":9900000,\"GameId\":9900000,"
         "\"Title\":\"Spieleabend\",\"Type\":\"core\",\"ImageIconUrl\":\"\",\"Achievements\":[],\"Leaderboards\":[]}]}",
         ab.round.console);
}
