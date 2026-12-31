/*  RetroArch - A frontend for libretro.
 *
 *  RetroArch is free software: you can redistribute it and/or modify it under the terms
 *  of the GNU General Public License as published by the Free Software Found-
 *  ation, either version 3 of the License, or (at your option) any later version. */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <compat/strl.h>
#include <encodings/utf.h>
#include <features/features_cpu.h>
#include <file/file_path.h>
#include <retro_atomic.h>
#include <streams/file_stream.h>
#include <string/stdstring.h>

#include "menu_retrorama.h"
#include "menu_klang.h"
#include "menu_abend.h"
#include "menu_wuerfel.h"
#include "menu_cbs.h"
#include "menu_game_info.h"
#include "menu_input.h"
#include "../retrorama.h"
#include "../runloop.h"
#include "../gfx/gfx_surface.h"
#include "../tasks/tasks_internal.h"
#include "../tasks/task_content.h"

#define RR_MAX_PROFILES 12
#define RR_CARDS 4
#define RR_GOALS 8
#define RR_CHALLENGES 4
#define RR_MODS 12
#define RR_ROWS 4 /* that fit into the box on the right */
#define RR_TEX 128
#define RR_TITLE_ROW 6

enum rr_page { RR_NONE = 0, RR_PICK, RR_PROFILE };

typedef struct { char badge[24]; bool done; } rr_goal_t;
typedef struct { char id[48]; char name[64]; char rule[96]; char best[16]; char record[96]; bool mine; int medal; } rr_challenge_t;

/* What the drawing thread needs, in one piece */
typedef struct
{
   int page;
   int sel;
   int num;
   retrorama_profile_t p[RR_MAX_PROFILES];
   retrorama_profile_t me;
   retrorama_rank_t rank[RETRORAMA_RANKS];
   int num_ranks;
   retrorama_title_t t[RETRORAMA_TITLES]; /* of the one whose page it is */
   int num_titles, title;
   bool party; /* there are rounds for a Spieleabend */
   bool dice;  /* there are games for "Überrasch mich" */
   bool low;   /* below the cards, on that button */
} rr_page_t;

/* Another version of the game: what is chosen, and how the lists call it */
typedef struct { char name[48]; char label[128]; char file[192]; } rr_mod_t;

#define RR_LEVELS 64
typedef struct
{
   uint8_t players;   /* see menu_goals_players() */
   int num_goals;     /* shown */
   int all, done;     /* counted */
   int num_ch;
   int focus;         /* -1: not in the list */
   /* playing with help: a row below the challenges that opens four of its own */
   char help[16];
   char level[RR_LEVELS][32];
   char option[2][32];
   int num_levels, num_options, at, opts;
   bool panel;
   /* a row above the challenges, for games of which there are mods */
   rr_mod_t m[RR_MODS];
   int num_mods, mod;  /* 0: the original */
   bool is_mod;        /* the game of the list is one itself */
   rr_goal_t g[RR_GOALS];
   rr_challenge_t c[RR_CHALLENGES];
} rr_goals_t;

static rr_page_t rr_page_slot[3];
static rr_goals_t rr_goals_slot[3];
static retro_atomic_int_t rr_page_front;
static retro_atomic_int_t rr_goals_front;
static rr_page_t rr_p;                /* the main thread's own */
static rr_goals_t rr_g;
static bool rr_tex_again = false;     /* the table was emptied: what is on the page is asked for once more */
static bool rr_abend_tex = false;     /* the same for the pages of menu_abend.c */
static bool rr_lost    = false;       /* the pictures went with the context: a game ran, or the window changed */
static bool rr_decided = false;       /* the question at the start has been put */
static bool rr_hurry   = false;       /* the title: the cards at once */
static char rr_game[4][PATH_MAX_LENGTH]; /* key, content, core, label */
static char *rr_db_buf;
static char rr_db[256];
static char *rr_mods_buf;             /* mods.tsv, read once until the menu goes */
static bool rr_mods_read = false;
static char rr_mods_last[2][PATH_MAX_LENGTH]; /* the mod started last, and the list of its console */
/* spieler.tsv: how many can play a game together, sorted, read once until the menu goes */
typedef struct { const char *stem; uint16_t db; uint8_t num; } rr_players_t;
static char *rr_players_buf;
static rr_players_t *rr_players;
static size_t rr_players_size;
static const char *rr_players_db[64];
static unsigned rr_players_dbs;
static bool rr_players_read = false;
static bool rr_enter = false;         /* the page opens by "play" */
static bool rr_at_once = false;       /* it did, and the choice was made ready: back closes it */
static size_t rr_mods_root;           /* as much of rr_game[1] is the folder with the games */

/* Pictures: asked for by the main thread, kept until the context goes */
static struct { char name[32]; gfx_surface_t *s; } rr_tex[RR_TEX];
/* On their way out: the drawing thread may still hold the last frame's handles */
static gfx_surface_t *rr_old[RR_TEX];
static retro_time_t rr_old_time;

static void rr_old_free(void)
{
   int i;
   for (i = 0; i < RR_TEX; i++)
   {
      gfx_surface_free(rr_old[i]);
      rr_old[i] = NULL;
   }
   rr_old_time = 0;
}

bool rr_tex_gone(void)
{
   bool gone    = rr_abend_tex;
   rr_abend_tex = false;
   return gone;
}

void rr_tex_want(const char *name)
{
   char path[PATH_MAX_LENGTH], file[64];
   int i;
   for (i = 0; i < RR_TEX && rr_tex[i].name[0]; i++)
      if (string_is_equal(rr_tex[i].name, name))
         return;
   if (i == RR_TEX)
   {
      /* full: the badges go, they come again when they are looked at */
      if (rr_old_time) /* twice within half a second: this one waits its turn */
         return;
      for (i = 0; i < RR_TEX; i++)
      {
         rr_old[i]         = rr_tex[i].s;
         rr_tex[i].s       = NULL;
         rr_tex[i].name[0] = '\0';
      }
      rr_old_time = cpu_features_get_time_usec();
      rr_tex_again = rr_abend_tex = true;
      i = 0;
   }
   snprintf(file, sizeof(file), "%s.png", name);
   if (!retrorama_path(path, sizeof(path), "bilder", file) || !path_is_valid(path))
      return;
   strlcpy(rr_tex[i].name, name, sizeof(rr_tex[i].name));
   gfx_surface_submit_path(gfx_surface_still(&rr_tex[i].s,
         TEXTURE_FILTER_MIPMAP_LINEAR), path, gfx_surface_wants_rgba());
}

static uintptr_t rr_tex_get(const char *name)
{
   int i;
   for (i = 0; i < RR_TEX && rr_tex[i].name[0]; i++)
      if (string_is_equal(rr_tex[i].name, name))
      {
         /* taken once: the main thread may empty the table meanwhile */
         gfx_surface_t *s = *(gfx_surface_t * volatile *)&rr_tex[i].s;
         return GFX_SURFACE_HANDLE(s);
      }
   return 0;
}

void menu_retrorama_context_destroy(void)
{
   int i;
   rr_lost = rr_abend_tex = true;
   menu_wuerfel_context_destroy();
   rr_old_free();
   for (i = 0; i < RR_TEX; i++)
   {
      gfx_surface_free(rr_tex[i].s);
      rr_tex[i].s       = NULL;
      rr_tex[i].name[0] = '\0';
   }
}

static void rr_tex_profile(const retrorama_profile_t *p)
{
   char name[32];
   snprintf(name, sizeof(name), "av%d", p->avatar);
   rr_tex_want(name);
   snprintf(name, sizeof(name), "r%d", p->level);
   rr_tex_want(name);
}

static void rr_publish(void)
{
   int i, slot = (retro_atomic_load_acquire_int(&rr_page_front) + 1) % 3;
   for (i = 0; i < rr_p.num; i++)
      if (string_is_equal(rr_p.p[i].id, retrorama_profile_id()))
         rr_p.me = rr_p.p[i];
   rr_tex_profile(&rr_p.me);
   if (rr_p.page == RR_PICK)
      for (i = 0; i < rr_p.num; i++)
         rr_tex_profile(&rr_p.p[i]);
   if (rr_p.page == RR_PROFILE)
      for (i = 0; i < rr_p.num_ranks; i++)
      {
         char name[32];
         snprintf(name, sizeof(name), "r%d", i);
         rr_tex_want(name);
      }
   if (rr_p.page == RR_PROFILE)
      for (i = 0; i < rr_p.num_titles; i++)
      {
         char name[32];
         snprintf(name, sizeof(name), "%s%s", rr_p.t[i].badge, rr_p.t[i].done ? "" : "_lock");
         rr_tex_want(name);
      }
   rr_page_slot[slot] = rr_p;
   retro_atomic_store_release_int(&rr_page_front, slot);
}

static void rr_open(int page)
{
   int i;
   const char *id = retrorama_profile_id();
   rr_p.page      = page;
   rr_p.num       = (int)retrorama_profile_list(rr_p.p, RR_MAX_PROFILES);
   rr_p.num_ranks = (int)retrorama_ranks(rr_p.rank, RETRORAMA_RANKS);
   rr_p.sel       = 0;
   rr_p.party     = page == RR_PICK && menu_abend_possible();
   rr_p.dice      = page == RR_PICK && menu_wuerfel_possible();
   rr_p.low       = false;
   for (i = 0; i < rr_p.num; i++)
      if (string_is_equal(rr_p.p[i].id, id))
         rr_p.sel = i;
   rr_publish();
}

bool menu_retrorama_active(void) { return rr_p.page != RR_NONE || menu_abend_active() || menu_wuerfel_active(); }

void menu_retrorama_render(void)
{
   char root[DIR_MAX_LENGTH];
   klang_frame();
   if (rr_decided)
   {
      menu_abend_render();
      menu_wuerfel_render();
   }
   menu_title_render(rr_p.page != RR_NONE || menu_abend_title(), rr_hurry || rr_p.page == RR_PROFILE || menu_abend_active());
   if (rr_old_time && cpu_features_get_time_usec() - rr_old_time > 500000)
      rr_old_free();
   if (rr_tex_again && !rr_old_time)
   {
      int i;
      rr_tex_again = false;
      for (i = 0; i < rr_g.num_goals; i++)
         rr_tex_want(rr_g.g[i].badge);
      rr_publish();
   }
   if (rr_decided)
   {
      if (rr_lost && retrorama_root(root, sizeof(root)))
      {
         int sel       = rr_p.sel;
         rr_lost       = false;
         rr_game[0][0] = '\0'; /* a game may have brought new times and badges */
         rr_open(rr_p.page);
         if (rr_p.page != RR_NONE && sel <= rr_p.num)
         {
            rr_p.sel = sel;
            rr_publish();
         }
      }
      return;
   }
   rr_lost    = false;
   rr_decided = true;
   if (!retrorama_root(root, sizeof(root)))
      return;
   /* Started into the menu: an order still lying there is from an earlier run. */
   if (!(runloop_get_flags() & RUNLOOP_FLAG_CORE_RUNNING))
      retrorama_challenge_order_cancel();
   /* Not over a game, and not when the app only comes back from one. */
   if (     !(runloop_get_flags() & RUNLOOP_FLAG_CORE_RUNNING)
         && !retrorama_pick_skipped())
   {
      menu_title_render(true, false); /* first, or a frame shows the page without it */
      rr_open(RR_PICK);
   }
   else
      rr_open(RR_NONE);
}

static void rr_named(void *userdata, const char *line)
{
   if (line && *line && rr_p.page != RR_NONE)
   {
      if (rr_p.sel < rr_p.num)
      {
         utf8cpy(rr_p.p[rr_p.sel].name, sizeof(rr_p.p[0].name), line, RETRORAMA_NAME_CHARS);
         retrorama_profile_save(&rr_p.p[rr_p.sel]);
      }
      else
      {
         char id[64];
         if (retrorama_profile_new(line, id, sizeof(id)))
            retrorama_profile_set(id);
      }
      {
         /* by its id: a new profile need not be the last one of the list */
         char id[64];
         int i;
         strlcpy(id, rr_p.sel < rr_p.num ? rr_p.p[rr_p.sel].id : retrorama_profile_id(), sizeof(id));
         rr_open(rr_p.page);
         for (i = 0; i < rr_p.num; i++)
            if (string_is_equal(rr_p.p[i].id, id))
               rr_p.sel = i;
         rr_publish();
      }
   }
   menu_input_dialog_end();
}

static void rr_ask_name(const char *title, const char *initial)
{
   menu_input_ctx_line_t line;
   memset(&line, 0, sizeof(line));
   line.label        = title;
   line.initial_text = initial;
   line.text_type    = MENU_INPUT_DIALOG_KB_TYPE_TEXT;
   line.dialog_type  = MENU_INPUT_DIALOG_TYPE_EDIT;
   line.cb           = rr_named;
   menu_input_dialog_start(&line);
}

bool menu_retrorama_action(enum menu_action action, bool on_main)
{
   retrorama_profile_t *p;
   if (menu_abend_active())
      return menu_abend_action(action);
   if (menu_wuerfel_active())
      return menu_wuerfel_action(action);
   if (rr_p.page == RR_NONE)
   {
      char root[DIR_MAX_LENGTH];
      if (     on_main && action == MENU_ACTION_START && menu_wuerfel_possible()
            && !(runloop_get_flags() & RUNLOOP_FLAG_CORE_RUNNING))
      {
         menu_wuerfel_open(NULL, 0);
         return true;
      }
      /* Not over a game: its saves would stay with one player, its achievements go to the other */
      if (     !on_main || action != MENU_ACTION_SEARCH
            || (runloop_get_flags() & RUNLOOP_FLAG_CORE_RUNNING)
            || !retrorama_root(root, sizeof(root)))
         return false;
      rr_hurry = true; /* asked for in the menu: no title first */
      menu_title_render(true, true);
      rr_open(RR_PICK);
      return true;
   }
   if (menu_input_dialog_get_display_kb())
      return false;
   p = rr_p.sel < rr_p.num ? &rr_p.p[rr_p.sel] : NULL;
   if (!menu_title_cards())
   {
      /* Over the title alone: OK starts with the one who played last, any other key brings the cards */
      rr_hurry = true;
      if (action != MENU_ACTION_OK || !p)
         return true;
   }
   if (rr_p.page == RR_PROFILE)
   {
      if (!p || action == MENU_ACTION_CANCEL || action == MENU_ACTION_OK)
         rr_p.page = RR_PICK;
      else if (action == MENU_ACTION_SEARCH) /* the next picture */
      {
         p->avatar = (p->avatar + 1) % RETRORAMA_AVATARS;
         retrorama_profile_save(p);
      }
      else if (action == MENU_ACTION_SCAN)
         rr_ask_name("Name", p->name);
      else if (action == MENU_ACTION_RIGHT && rr_p.title < rr_p.num_titles - 1)
         rr_p.title++;
      else if (action == MENU_ACTION_LEFT && rr_p.title > 0)
         rr_p.title--;
      else if (action == MENU_ACTION_DOWN && rr_p.title + RR_TITLE_ROW < rr_p.num_titles)
         rr_p.title += RR_TITLE_ROW;
      else if (action == MENU_ACTION_UP && rr_p.title >= RR_TITLE_ROW)
         rr_p.title -= RR_TITLE_ROW;
      else
         return true;
      rr_publish();
      return true;
   }
   if (rr_p.dice && p && (action == MENU_ACTION_START || (rr_p.low && action == MENU_ACTION_OK)))
   {
      retrorama_profile_set(p->id);
      rr_game[0][0] = '\0';
      rr_p.page     = RR_NONE;
      rr_publish();
      menu_wuerfel_open(NULL, 0);
      return true;
   }
   switch (action)
   {
      case MENU_ACTION_DOWN:
      case MENU_ACTION_UP:
         rr_p.low = action == MENU_ACTION_DOWN && rr_p.dice && p;
         break;
      case MENU_ACTION_LEFT:
         if (rr_p.sel > 0)
            rr_p.sel--;
         break;
      case MENU_ACTION_RIGHT:
         if (rr_p.sel < rr_p.num && rr_p.sel < RR_MAX_PROFILES - 1)
            rr_p.sel++;
         if (rr_p.sel == rr_p.num)
            rr_p.low = false;
         break;
      case MENU_ACTION_OK:
         if (!p)
         {
            char name[32];
            snprintf(name, sizeof(name), "Spieler %d", rr_p.num + 1);
            rr_ask_name("Name des neuen Profils", name);
            return true;
         }
         retrorama_profile_set(p->id);
         rr_game[0][0] = '\0';
         rr_p.page = RR_NONE;
         break;
      case MENU_ACTION_SCAN: /* all together */
         if (!menu_abend_possible())
            return true;
         rr_p.page = RR_NONE;
         menu_abend_open();
         break;
      case MENU_ACTION_CANCEL: /* stays with who played last */
         rr_p.page = RR_NONE;
         break;
      case MENU_ACTION_SEARCH:
         if (!p)
            return true;
         rr_p.page       = RR_PROFILE;
         rr_p.title      = 0;
         rr_p.num_titles = (int)retrorama_titles(p->id, rr_p.t, RETRORAMA_TITLES);
         break;
      default:
         return true;
   }
   rr_publish();
   return true;
}

/* ---- goals ---- */

static void rr_goals_publish(void)
{
   int slot = (retro_atomic_load_acquire_int(&rr_goals_front) + 1) % 3;
   rr_goals_slot[slot] = rr_g;
   retro_atomic_store_release_int(&rr_goals_front, slot);
}

static void rr_time(char *s, size_t len, int frames)
{
   int c = (int)((int64_t)frames * 100 / 60);
   snprintf(s, len, "%d:%02d,%02d", c / 6000, c / 100 % 60, c % 100);
}

/* The next field of a line, tabs between them */
static char *rr_field(char **s)
{
   char *f = *s;
   char *t = f ? strchr(f, '\t') : NULL;
   if (t)
      *t++ = '\0';
   *s = t;
   return f ? f : (char*)"";
}

/* Does the path end with this file? Both files in mods.tsv start from the folder with
 * the games; the slashes may differ. */
static bool rr_mods_is(const char *path, const char *file)
{
   size_t i, n = strlen(path), m = strlen(file);
   if (!m || n <= m)
      return false;
   path += n - m;
   if (path[-1] != '/' && path[-1] != '\\')
      return false;
   for (i = 0; i < m; i++)
      if (     path[i] != file[i]
            && !(  (path[i] == '/' || path[i] == '\\')
                && (file[i] == '/' || file[i] == '\\')))
         return false;
   return true;
}

/* mods.tsv: "S file" starts a game, then "M file name label" for each of its mods */
static void rr_mods_load(void)
{
   char p[PATH_MAX_LENGTH];
   int64_t len  = 0;
   if (rr_mods_read)
      return;
   rr_mods_read = true;
   if (retrorama_path(p, sizeof(p), "mods.tsv", NULL) && path_is_valid(p))
      filestream_read_file(p, (void**)&rr_mods_buf, &len);
}

void menu_goals_mods_rows(playlist_t *list, uint8_t *num, size_t max)
{
   enum { FILES = 256 };
   static struct { const char *file; uint8_t num; } game[FILES];
   char *copy, *line, *next;
   int games = 0, k;
   size_t i, n = list ? playlist_size(list) : 0;

   memset(num, 0, max);
   /* new mods come while the menu runs */
   free(rr_mods_buf);
   rr_mods_buf  = NULL;
   rr_mods_read = false;
   rr_mods_load();
   if (!rr_mods_buf || !(copy = strdup(rr_mods_buf)))
      return;
   for (line = copy; line && *line; line = next)
   {
      char *f;
      if ((next = strchr(line, '\n')))
         *next++ = '\0';
      line[strcspn(line, "\r")] = '\0';
      f = rr_field(&line);
      if (*f == 'S')
      {
         if (games == FILES)
            break;
         game[games].file  = rr_field(&line);
         game[games++].num = 0;
      }
      else if (*f == 'M' && games && game[games - 1].num < RR_MODS)
         game[games - 1].num++;
   }
   for (i = 0; i < n && i < max; i++)
   {
      const struct playlist_entry *entry = NULL;
      playlist_get_index(list, i, &entry);
      if (!entry || !entry->path)
         continue;
      for (k = 0; k < games; k++)
         if (rr_mods_is(entry->path, game[k].file))
         {
            num[i] = game[k].num;
            break;
         }
   }
   free(copy);
}

static int rr_players_order(const void *a, const void *b)
{
   const rr_players_t *x = (const rr_players_t*)a;
   const rr_players_t *y = (const rr_players_t*)b;
   return x->db != y->db ? (int)x->db - (int)y->db : strcmp(x->stem, y->stem);
}

/* "D db" starts a console, then "G file number kind" for each game more than one can play.
 * kind: empty at the same time, w by turns, k only with a cable, which there is not here */
static void rr_players_load(void)
{
   char p[PATH_MAX_LENGTH];
   char *line, *next;
   int64_t len  = 0;
   size_t lines = 1;
   if (rr_players_read)
      return;
   rr_players_read = true;
   if (     !retrorama_path(p, sizeof(p), "spieler.tsv", NULL) || !path_is_valid(p)
         || !filestream_read_file(p, (void**)&rr_players_buf, &len) || !rr_players_buf)
      return;
   for (line = rr_players_buf; (line = strchr(line, '\n')); line++)
      lines++;
   if (!(rr_players = (rr_players_t*)malloc(lines * sizeof(*rr_players))))
      return;
   for (line = rr_players_buf; line && *line; line = next)
   {
      char *f;
      if ((next = strchr(line, '\n')))
         *next++ = '\0';
      line[strcspn(line, "\r")] = '\0';
      f = rr_field(&line);
      if (*f == 'D')
      {
         if (rr_players_dbs == ARRAY_SIZE(rr_players_db))
            break;
         rr_players_db[rr_players_dbs++] = rr_field(&line);
      }
      else if (*f == 'G' && rr_players_dbs)
      {
         rr_players_t *g = &rr_players[rr_players_size];
         const char *kind;
         int num;
         g->stem = rr_field(&line);
         num     = atoi(rr_field(&line));
         kind    = rr_field(&line);
         if (num < 1 || num > RR_PLAYERS_MASK)
            continue;
         g->db   = (uint16_t)(rr_players_dbs - 1);
         g->num  = (uint8_t)(num | (*kind == 'w' ? RR_PLAYERS_TURNS : *kind == 'k' ? RR_PLAYERS_CABLE : 0));
         rr_players_size++;
      }
   }
   qsort(rr_players, rr_players_size, sizeof(*rr_players), rr_players_order);
}

uint8_t menu_goals_players(const char *db_name, const char *path)
{
   static unsigned last = 0;
   char stem[256];
   size_t n;
   unsigned i, k;
   rr_players_t key;
   const rr_players_t *g;
   if (!db_name || !path)
      return 0;
   rr_players_load();
   n = strlen(db_name);
   if (n > 4 && string_is_equal(db_name + n - 4, ".lpl"))
      n -= 4;
   for (i = 0; i < rr_players_dbs; i++)
   {
      k = (last + i) % rr_players_dbs;
      if (!strncmp(rr_players_db[k], db_name, n) && !rr_players_db[k][n])
         break;
   }
   if (i == rr_players_dbs)
      return 0;
   last     = k;
   menu_game_info_stem(stem, sizeof(stem), path);
   key.db   = (uint16_t)k;
   key.stem = stem;
   key.num  = 0;
   g        = (const rr_players_t*)bsearch(&key, rr_players, rr_players_size, sizeof(key), rr_players_order);
   return g ? g->num : 0;
}

void menu_goals_players_rows(playlist_t *list, uint8_t *num, size_t max)
{
   size_t i, n = list ? playlist_size(list) : 0;
   memset(num, 0, max);
   for (i = 0; i < n && i < max; i++)
   {
      const struct playlist_entry *entry = NULL;
      playlist_get_index(list, i, &entry);
      if (entry)
         num[i] = menu_goals_players(entry->db_name, entry->path);
   }
}

static void rr_mods_select(const char *path)
{
   char *copy, *line, *next;
   bool mine = false;
   rr_mods_load();
   if (!path || !rr_mods_buf || !(copy = strdup(rr_mods_buf)))
      return;
   for (line = copy; line && *line; line = next)
   {
      char *f;
      if ((next = strchr(line, '\n')))
         *next++ = '\0';
      line[strcspn(line, "\r")] = '\0';
      f = rr_field(&line);
      if (*f == 'S')
      {
         if (mine)
            break;
         f = rr_field(&line);
         if ((mine = rr_mods_is(path, f)))
            rr_mods_root = strlen(path) - strlen(f);
      }
      else if (!mine && *f == 'M' && rr_mods_is(path, line ? rr_field(&line) : ""))
         rr_g.is_mod = true;
      else if (mine && *f == 'M' && rr_g.num_mods < RR_MODS)
      {
         rr_mod_t *m = &rr_g.m[rr_g.num_mods];
         strlcpy(m->file,  rr_field(&line), sizeof(m->file));
         strlcpy(m->name,  rr_field(&line), sizeof(m->name));
         strlcpy(m->label, rr_field(&line), sizeof(m->label));
         if (*m->file && *m->name)
            rr_g.num_mods++;
      }
   }
   free(copy);
}

/* Opened by "play": the choice of the version is ready */
static void rr_enter_now(void)
{
   if (rr_enter && rr_g.num_mods)
   {
      rr_g.focus = 0;
      rr_g.mod   = 0;
      rr_g.panel = false;
      rr_at_once = true;
   }
   rr_enter = false;
}

/* ziele/<db>.tsv: "S file" starts a game, then "E id badge" and
 * "C id leaderboard gold silver bronze name rule" */
void menu_goals_select(const char *db_name, const char *stem, const char *path,
      const char *core_path, const char *label)
{
   char key[PATH_MAX_LENGTH], file[300];
   char *copy, *line, *next;
   bool mine = false;

   if (!db_name) /* a game that was not started from a list has none */
      db_name = "";
   snprintf(key, sizeof(key), "%s|%s", db_name, stem);
   if (string_is_equal(key, rr_game[0]))
   {
      if (rr_enter)
      {
         rr_enter_now();
         rr_goals_publish();
      }
      return;
   }
   rr_at_once = false;
   strlcpy(rr_game[0], key, sizeof(rr_game[0]));
   strlcpy(rr_game[1], path      ? path      : "", sizeof(rr_game[1]));
   strlcpy(rr_game[2], core_path ? core_path : "", sizeof(rr_game[2]));
   strlcpy(rr_game[3], label     ? label     : "", sizeof(rr_game[3]));
   memset(&rr_g, 0, sizeof(rr_g));
   rr_g.focus = -1;

   if (!string_is_equal(db_name, rr_db))
   {
      char p[PATH_MAX_LENGTH];
      int64_t len = 0;
      free(rr_db_buf);
      rr_db_buf = NULL;
      strlcpy(rr_db, db_name, sizeof(rr_db));
      strlcpy(file, db_name, sizeof(file) - 5);
      path_remove_extension(file);
      strlcat(file, ".tsv", sizeof(file));
      if (retrorama_path(p, sizeof(p), "ziele", file) && path_is_valid(p))
         filestream_read_file(p, (void**)&rr_db_buf, &len);
   }
   if (rr_db_buf && (copy = strdup(rr_db_buf)))
   {
      for (line = copy; line && *line; line = next)
      {
         char *f;
         if ((next = strchr(line, '\n')))
            *next++ = '\0';
         f = rr_field(&line);
         if (*f == 'S')
         {
            if (mine)
               break;
            mine = string_is_equal(rr_field(&line), stem);
         }
         else if (mine && *f == 'E')
         {
            bool done = retrorama_unlocked((unsigned)strtoul(rr_field(&line), NULL, 10));
            rr_g.all++;
            rr_g.done += done ? 1 : 0;
            if (rr_g.num_goals < RR_GOALS)
            {
               rr_goal_t *g = &rr_g.g[rr_g.num_goals++];
               g->done      = done;
               snprintf(g->badge, sizeof(g->badge), "%.18s%s", rr_field(&line), done ? "" : "_lock");
               rr_tex_want(g->badge);
            }
         }
         else if (mine && *f == 'H')
         {
            strlcpy(rr_g.help, rr_field(&line), sizeof(rr_g.help));
            rr_g.help[strcspn(rr_g.help, "\r")] = '\0';
         }
         else if (mine && *f == 'L' && rr_g.num_levels < RR_LEVELS)
         {
            char *l = rr_g.level[rr_g.num_levels++];
            strlcpy(l, rr_field(&line), sizeof(rr_g.level[0]));
            l[strcspn(l, "\r")] = '\0';
         }
         else if (mine && *f == 'O' && rr_g.num_options < 2)
         {
            char *o = rr_g.option[rr_g.num_options++];
            strlcpy(o, rr_field(&line), sizeof(rr_g.option[0]));
            o[strcspn(o, "\r")] = '\0';
         }
         else if (mine && *f == 'C' && rr_g.num_ch < RR_CHALLENGES)
         {
            rr_challenge_t *c = &rr_g.c[rr_g.num_ch++];
            int m, best       = 0, limit[3];
            unsigned lb;
            bool have;
            strlcpy(c->id, rr_field(&line), sizeof(c->id));
            lb = (unsigned)strtoul(rr_field(&line), NULL, 10);
            for (m = 0; m < 3; m++)
               limit[m] = atoi(rr_field(&line));
            strlcpy(c->name, rr_field(&line), sizeof(c->name));
            strlcpy(c->rule, rr_field(&line), sizeof(c->rule));
            c->rule[strcspn(c->rule, "\r")] = '\0';
            if ((have = retrorama_best(lb, &best)))
            {
               rr_time(c->best, sizeof(c->best), best);
               for (m = 2; m >= 0; m--)
                  if (best <= limit[m])
                     c->medal = 3 - m; /* 3 gold, 2 silver, 1 bronze */
            }
            else
               strlcpy(c->best, "offen", sizeof(c->best));
            {
               char who[64], t[16];
               c->record[0] = '\0';
               if (retrorama_record(lb, &best, who, sizeof(who), &c->mine))
               {
                  rr_time(t, sizeof(t), best);
                  if (c->mine)
                     strlcpy(c->record, "Rekord", sizeof(c->record));
                  else
                     snprintf(c->record, sizeof(c->record), "Rekord %s, %s", t, who);
               }
            }
         }
      }
      free(copy);
   }
   rr_mods_select(path);
   rr_g.players = menu_goals_players(db_name, path);
   rr_enter_now();
   rr_goals_publish();
}

void menu_goals_enter(void) { rr_enter = true; }

int menu_goals_mods(void)
{
   const rr_goals_t *g = &rr_goals_slot[retro_atomic_load_acquire_int(&rr_goals_front)];
   return g->num_mods ? g->num_mods : g->is_mod ? -1 : 0;
}

uint8_t menu_goals_players_page(void)
{
   return rr_goals_slot[retro_atomic_load_acquire_int(&rr_goals_front)].players;
}

void menu_goals_reset(void)
{
   free(rr_players_buf);
   free(rr_players);
   rr_players_buf  = NULL;
   rr_players      = NULL;
   rr_players_size = 0;
   rr_players_dbs  = 0;
   rr_players_read = false;
   free(rr_db_buf);
   free(rr_mods_buf);
   rr_db_buf     = NULL;
   rr_mods_buf   = NULL;
   rr_mods_read  = false;
   rr_db[0]      = '\0';
   rr_game[0][0] = '\0';
   memset(&rr_g, 0, sizeof(rr_g));
   rr_g.focus    = -1;
   rr_enter      = false;
   rr_at_once    = false;
   rr_goals_publish();
}

bool menu_goals_available(void)
{
   const rr_goals_t *g = &rr_goals_slot[retro_atomic_load_acquire_int(&rr_goals_front)];
   return g->all || g->num_ch || *g->help || g->num_mods;
}

bool menu_goals_versions(void)
{
   return rr_goals_slot[retro_atomic_load_acquire_int(&rr_goals_front)].num_mods > 0;
}

/* As a start from the list does: the history takes the name of the console from this row */
static void rr_mark_row(const char *path)
{
   const struct playlist_entry *entry = NULL;
   struct menu_state *menu_st         = menu_state_get_ptr();
   playlist_t *list                   = playlist_get_cached();
   size_t i, n                        = playlist_size(list);

   if (!menu_st->driver_data)
      return;
   for (i = 0; i < n; i++)
   {
      playlist_get_index(list, i, &entry);
      if (entry && entry->path && string_is_equal(entry->path, path))
      {
         menu_st->driver_data->rpl_entry_selection_ptr = (unsigned)i;
         return;
      }
   }
}

void menu_goals_started(const char *path, const char *db_name)
{
   strlcpy(rr_mods_last[0], path, sizeof(rr_mods_last[0]));
   snprintf(rr_mods_last[1], sizeof(rr_mods_last[1]), "%s.lpl", db_name);
}

const char *menu_goals_mod_db(const char *path)
{
   return path && *rr_mods_last[1] && string_is_equal(path, rr_mods_last[0]) ? rr_mods_last[1] : NULL;
}

/* mod: 0 for the game of the list itself */
static void rr_launch(bool ordered, int mod)
{
   content_ctx_info_t info;
   char path[PATH_MAX_LENGTH], core[PATH_MAX_LENGTH], label[256];
   if (!ordered)
      return;
   memset(&info, 0, sizeof(info));
   rr_mark_row(rr_game[1]);
   /* the list these came from goes while the game loads */
   strlcpy(path,  rr_game[1], sizeof(path));
   strlcpy(core,  rr_game[2], sizeof(core));
   strlcpy(label, rr_game[3], sizeof(label));
   if (mod)
   {
      /* the same core, another file: with a name of its own it has saves of its own */
      const rr_mod_t *m = &rr_g.m[mod - 1];
      char slash        = path[rr_mods_root - 1];
      char *s           = path + rr_mods_root;
      strlcpy(s, m->file, sizeof(path) - rr_mods_root);
      for (; *s; s++)
         if (*s == '/' || *s == '\\')
            *s = slash;
      strlcpy(label, *m->label ? m->label : m->name, sizeof(label));
      strlcpy(rr_mods_last[0], path,  sizeof(rr_mods_last[0]));
      strlcpy(rr_mods_last[1], rr_db, sizeof(rr_mods_last[1]));
   }
   /* as from the entry's own menu, else the list would stand where the game rests */
   menu_playlist_entry_open(menu_state_get_ptr()->selection_ptr);
   if (menu_state_get_ptr()->driver_data) /* and it knows a mod as the game it stands over */
      strlcpy(menu_state_get_ptr()->driver_data->deferred_path, path,
            sizeof(menu_state_get_ptr()->driver_data->deferred_path));
   if (!task_push_load_content_from_playlist_from_menu(core, path,
         *label ? label : NULL, &info, NULL, NULL))
      retrorama_challenge_order_cancel();
   rr_game[0][0] = '\0'; /* read again afterwards: there may be a new best time */
}

/* Rows: from where, the options, go */
static void rr_panel_action(enum menu_action action)
{
   int last = rr_g.num_options + 1, step = action == MENU_ACTION_LEFT ? -1 : 1;
   switch (action)
   {
      case MENU_ACTION_UP:
         if (rr_g.focus > 0)
            rr_g.focus--;
         break;
      case MENU_ACTION_DOWN:
         if (rr_g.focus < last)
            rr_g.focus++;
         break;
      case MENU_ACTION_CANCEL:
         rr_g.panel = false;
         rr_g.focus = rr_g.num_ch + (rr_g.num_mods ? 1 : 0);
         break;
      case MENU_ACTION_LEFT:
      case MENU_ACTION_RIGHT:
      case MENU_ACTION_OK:
         if (rr_g.focus == 0)
            rr_g.at = (rr_g.at + step + rr_g.num_levels + 1) % (rr_g.num_levels + 1);
         else if (rr_g.focus < last)
            rr_g.opts ^= 1 << (rr_g.focus - 1);
         else if (action == MENU_ACTION_OK)
            rr_launch(retrorama_help_order(rr_g.help, (unsigned)rr_g.at, (unsigned)rr_g.opts), 0);
         break;
      default:
         break;
   }
}

bool menu_goals_action(enum menu_action action)
{
   int above = rr_g.num_mods ? 1 : 0; /* rows before the challenges */
   int rows  = above + (rr_g.mod ? 1 : rr_g.num_ch + (*rr_g.help ? 1 : 0));
   if (!rows)
      return false;
   if (rr_g.focus < 0)
   {
      if (action != MENU_ACTION_RIGHT)
         return false;
      rr_g.focus = 0;
      rr_goals_publish();
      return true;
   }
   if (rr_g.panel)
   {
      rr_panel_action(action);
      rr_goals_publish();
      return true;
   }
   switch (action)
   {
      case MENU_ACTION_UP:
         if (rr_g.focus > 0)
            rr_g.focus--;
         break;
      case MENU_ACTION_DOWN:
         if (rr_g.focus < rows - 1)
            rr_g.focus++;
         break;
      case MENU_ACTION_RIGHT:
         if (above && rr_g.focus == 0 && rr_g.mod < rr_g.num_mods)
            rr_g.mod++;
         break;
      case MENU_ACTION_LEFT:
         /* from the original on to the left it goes out, as from the other rows */
         if (above && rr_g.focus == 0 && rr_g.mod)
            rr_g.mod--;
         else
            rr_g.focus = -1;
         break;
      case MENU_ACTION_CANCEL:
         rr_g.focus = -1;
         if (rr_at_once) /* never went in, so it does not have to come out first */
         {
            rr_goals_publish();
            return false;
         }
         break;
      case MENU_ACTION_OK:
         if (rr_g.mod || rr_g.focus < above)
            rr_launch(true, rr_g.mod);
         else if (rr_g.focus - above < rr_g.num_ch)
            rr_launch(retrorama_challenge_order(rr_g.c[rr_g.focus - above].id), 0);
         else
         {
            rr_g.panel = true;
            rr_g.focus = 0;
         }
         break;
      default:
         break;
   }
   rr_goals_publish();
   return true;
}

/* ---- drawing ---- */

float rr_s(const menu_retrorama_view_t *v) { return (float)VIDEO_SCALE_H(v->video_dims) / 1080.0f; }

void rr_quad(const menu_retrorama_view_t *v, int x, int y, int w, int h, uint32_t rgb, float a)
{
   float c[16];
   int i;
   for (i = 0; i < 4; i++)
   {
      c[i * 4 + 0] = (float)((rgb >> 16) & 255) / 255.0f;
      c[i * 4 + 1] = (float)((rgb >>  8) & 255) / 255.0f;
      c[i * 4 + 2] = (float)( rgb        & 255) / 255.0f;
      c[i * 4 + 3] = a;
   }
   if (w > 0 && h > 0)
      gfx_display_draw_quad(v->p_disp, v->userdata, v->video_dims, x, y,
            VIDEO_SCALE_PACK((unsigned)w, (unsigned)h), v->video_dims, c, NULL);
}

void rr_edge(const menu_retrorama_view_t *v, int x, int y, int w, int h, int t, uint32_t rgb, float a)
{
   rr_quad(v, x - t, y - t, w + 2 * t, t, rgb, a);
   rr_quad(v, x - t, y + h, w + 2 * t, t, rgb, a);
   rr_quad(v, x - t, y,     t, h, rgb, a);
   rr_quad(v, x + w, y,     t, h, rgb, a);
}

int rr_width(const font_data_impl_t *f, const char *s)
{
   int w = font_driver_get_message_width(f->font, s, strlen(s), 1.0f);
   return w < 0 ? (int)(strlen(s) * f->glyph_width) : w;
}

/* align: 0 left, 1 centre, 2 right */
void rr_text(const menu_retrorama_view_t *v, const font_data_impl_t *f,
      const char *s, int x, int y, uint32_t rgb, float a, int align)
{
   if (align)
      x -= rr_width(f, s) / (align == 1 ? 2 : 1);
   if (*s)
      gfx_display_draw_text(f->font, s, (float)x, (float)(y + f->line_ascender),
            v->video_dims, (rgb << 8) | (uint32_t)(a * 255.0f),
            TEXT_ALIGN_LEFT, 1.0f, false, 1.0f, false);
}

void rr_pic(const menu_retrorama_view_t *v, const char *name, int x, int y, int size, float a)
{
   gfx_display_ctx_draw_t draw;
   struct video_coords coords;
   float c[16];
   int i;
   uintptr_t t = rr_tex_get(name);
   if (!t || size < 1)
      return;
   for (i = 0; i < 16; i++)
      c[i] = (i & 3) == 3 ? a : 1.0f;
   memset(&draw, 0, sizeof(draw));
   coords.vertices      = 4;
   coords.vertex        = NULL;
   coords.tex_coord     = NULL;
   coords.lut_tex_coord = NULL;
   coords.color         = c;
   draw.pos             = VIDEO_POS_PACK(VIDEO_PX(x),
         VIDEO_PX((float)VIDEO_SCALE_H(v->video_dims) - y - size));
   draw.dims            = VIDEO_SCALE_PACK(size, size);
   draw.scale_factor    = 1.0f;
   draw.coords          = &coords;
   draw.matrix_data     = v->mymat;
   draw.texture         = t;
   gfx_display_blend_begin(v->p_disp->dispctx, v->userdata);
   gfx_display_draw(v->p_disp->dispctx, &draw, v->userdata, v->video_dims);
   gfx_display_blend_end(v->p_disp->dispctx, v->userdata);
}

void rr_avatar(const menu_retrorama_view_t *v, int avatar, int level, int x, int y, int size, float a)
{
   char name[32];
   int k = size * 58 / 100;
   snprintf(name, sizeof(name), "av%d", avatar);
   rr_pic(v, name, x + (size - k) / 2, y + (size - k) / 2, k, a);
   snprintf(name, sizeof(name), "r%d", level);
   rr_pic(v, name, x, y, size, a);
}

static void rr_bar(const menu_retrorama_view_t *v, const retrorama_profile_t *p, int x, int y, int w, int h)
{
   rr_quad(v, x, y, w, h, 0x3A3350, 1.0f);
   if (p->next > p->from)
      rr_quad(v, x, y, (int)((float)w * (float)(p->xp - p->from) / (float)(p->next - p->from)), h, 0xB794FF, 1.0f);
   else
      rr_quad(v, x, y, w, h, 0xFFD34D, 1.0f);
}

/* "A Los geht's   Y Profil ansehen", right-aligned */
void rr_foot(const menu_retrorama_view_t *v, const char * const *hint, int num)
{
   float s = rr_s(v);
   int W   = (int)VIDEO_SCALE_W(v->video_dims), H = (int)VIDEO_SCALE_H(v->video_dims);
   int h   = (int)(82 * s), x = W - (int)(56 * s), i;
   int y   = H - h + (h - v->font_small->line_height) / 2;
   rr_quad(v, 0, H - h, W, h, 0x231A3B, 1.0f);
   for (i = num - 1; i >= 0; i--)
   {
      int b = (int)(32 * s);
      rr_text(v, v->font_small, hint[i * 2 + 1], x, y, 0xFFFFFF, 1.0f, 2);
      x -= rr_width(v->font_small, hint[i * 2 + 1]) + (int)(12 * s) + b;
      if (strlen(hint[i * 2]) == 1)
         rr_quad(v, x, H - h + (h - b) / 2, b, b, 0x4A3F75, 1.0f);
      rr_text(v, v->font_small, hint[i * 2], x + b / 2, y, 0xE8DEFF, 1.0f, 1);
      x -= (int)(44 * s);
   }
}

static void rr_draw_pick(const menu_retrorama_view_t *v, const rr_page_t *p, bool title, float in)
{
   static const char * const hint[]  = {"A", "Los geht's", "Y", "Profil ansehen", "X", "Spieleabend"};
   static const char * const hint2[] = {"A", "Anlegen", "B", "Zurück"};
   static const char * const hint3[] = {"A", "Ein Spiel würfeln", "B", "Zurück"};
   float s   = rr_s(v);
   int W     = (int)VIDEO_SCALE_W(v->video_dims);
   int num   = p->num + (p->num < RR_MAX_PROFILES ? 1 : 0);
   int shown = num < RR_CARDS ? num : RR_CARDS;
   int cw    = (int)(375 * s), gap = (int)(40 * s), ch = (int)(560 * s), top = (int)(290 * s);
   int question = (int)((title ? 212 : 165) * s);
   int x     = (W - shown * cw - (shown - 1) * gap) / 2;
   int first = p->sel < shown ? 0 : p->sel - shown + 1, i;

   if (title)
   {
      /* the cards come up from below and stop with a little spring */
      float u = in / 0.45f - 1.0f;
      if (u < 0.0f)
         top += (int)(-(2.4f * u * u * u + 1.4f * u * u) * 900.0f * s);
      question += top - (int)(290 * s);
      rr_text(v, v->font_title, "Wer spielt?", W / 2 + (int)(3 * s), question + (int)(3 * s), 0x000000, 0.85f, 1);
   }
   rr_text(v, v->font_title, "Wer spielt?", W / 2, question, 0xFFFFFF, 1.0f, 1);
   for (i = first; i < first + shown; i++, x += cw + gap)
   {
      int mid = x + cw / 2, y = top;
      bool on = i == p->sel && !p->low;
      if (title)
         rr_quad(v, x, top, cw, ch, on ? 0x2A2148 : 0x120D22, on ? 0.90f : 0.80f);
      else
         rr_quad(v, x, top, cw, ch, 0xFFFFFF, on ? 0.12f : 0.06f);
      if (on)
         rr_edge(v, x, top, cw, ch, (int)(4 * s), 0xC3AEF0, 1.0f);
      if (i == p->num)
      {
         int t = (int)(6 * s), l = (int)(90 * s);
         rr_quad(v, mid - l / 2, y + (int)(230 * s), l, t, 0x9F8FD0, 1.0f);
         rr_quad(v, mid - t / 2, y + (int)(230 * s) - (l - t) / 2, t, l, 0x9F8FD0, 1.0f);
         rr_text(v, v->font_text, "Neues Profil", mid, y + (int)(330 * s), 0xFFFFFF, 1.0f, 1);
         continue;
      }
      {
         const retrorama_profile_t *q = &p->p[i];
         char b[96];
         int a = (int)(300 * s);
         rr_avatar(v, q->avatar, q->level, mid - a / 2, y + (int)(24 * s), a, 1.0f);
         y += (int)(346 * s);
         rr_text(v, v->font_title, q->name, mid, y, 0xFFFFFF, 1.0f, 1);
         y += v->font_title->line_height + (int)(8 * s);
         snprintf(b, sizeof(b), "Level %d · %s", q->level, q->rank);
         rr_text(v, v->font_small, b, mid, y, 0xD9C9FF, 1.0f, 1);
         y += v->font_small->line_height + (int)(18 * s);
         rr_bar(v, q, x + (int)(42 * s), y, cw - (int)(84 * s), (int)(14 * s));
         y += (int)(30 * s);
         snprintf(b, sizeof(b), "%u XP · %u %s", q->xp, q->count, q->count == 1 ? "Erfolg" : "Erfolge");
         rr_text(v, v->font_small, b, mid, y, 0xB9B4C8, 1.0f, 1);
      }
   }
   if (p->dice && p->sel < p->num)
   {
      /* the button below the cards, for whoever is chosen */
      int w = (int)(470 * s), h = (int)(84 * s), y = top + ch + (int)(28 * s), d = (int)(48 * s);
      x = (W - w) / 2;
      rr_quad(v, x, y, w, h, p->low ? 0x6D4FC4 : 0x120D22, p->low ? 1.0f : 0.84f);
      if (p->low)
         rr_edge(v, x, y, w, h, (int)(4 * s), 0xFFFFFF, 1.0f);
      menu_wuerfel_die(v, x + (int)(44 * s), y + (h - d) / 2, d, 5, 1.0f);
      rr_text(v, v->font_text, "Überrasch mich", x + (int)(120 * s), y + (h - v->font_text->line_height) / 2, 0xFFFFFF, 1.0f, 0);
   }
   if (p->sel == p->num)
      rr_foot(v, hint2, 2);
   else if (p->low)
      rr_foot(v, hint3, 2);
   else
      rr_foot(v, hint, p->party ? 3 : 2);
}

static void rr_draw_profile(const menu_retrorama_view_t *v, const rr_page_t *p)
{
   static const char * const hint[] = {"Y", "Bild wechseln", "X", "Name ändern", "B", "Zurück"};
   const retrorama_profile_t *q = &p->p[p->sel];
   float s = rr_s(v);
   char b[128];
   int i, x = (int)(330 * s), y = (int)(140 * s);

   rr_avatar(v, q->avatar, q->level, (int)(70 * s), (int)(120 * s), (int)(230 * s), 1.0f);
   rr_text(v, v->font_title, q->name, x, y, 0xFFFFFF, 1.0f, 0);
   y += v->font_title->line_height + (int)(8 * s);
   snprintf(b, sizeof(b), "Level %d · %s", q->level, q->rank);
   rr_text(v, v->font_text, b, x, y, 0xD9C9FF, 1.0f, 0);
   y += v->font_text->line_height + (int)(20 * s);
   rr_bar(v, q, x, y, (int)(760 * s), (int)(14 * s));
   y += (int)(28 * s);
   snprintf(b, sizeof(b), "%u XP · %u %s", q->xp, q->count, q->count == 1 ? "Erfolg" : "Erfolge");
   rr_text(v, v->font_small, b, x, y, 0xB9B4C8, 1.0f, 0);
   if (q->next > q->from)
   {
      snprintf(b, sizeof(b), "noch %u bis %s", q->next - q->xp, p->rank[q->level + 1].name);
      rr_text(v, v->font_small, b, x + (int)(760 * s), y, 0xB9B4C8, 1.0f, 2);
   }
   if (p->num_titles)
   {
      int tx = (int)(1190 * s), got = 0;
      const retrorama_title_t *t = &p->t[p->title];
      for (i = 0; i < p->num_titles; i++)
      {
         int a  = (int)(84 * s);
         int cx = tx + (int)((i % RR_TITLE_ROW) * 114 * s), cy = (int)((146 + (i / RR_TITLE_ROW) * 94) * s);
         got   += p->t[i].done ? 1 : 0;
         if (i == p->title)
         {
            rr_quad(v, cx - (int)(4 * s), cy - (int)(4 * s), a + (int)(8 * s), a + (int)(8 * s), 0xFFFFFF, 0.14f);
            rr_edge(v, cx - (int)(4 * s), cy - (int)(4 * s), a + (int)(8 * s), a + (int)(8 * s), (int)(3 * s), 0xC3AEF0, 1.0f);
         }
         snprintf(b, sizeof(b), "%s%s", p->t[i].badge, p->t[i].done ? "" : "_lock");
         rr_pic(v, b, cx, cy, a, 1.0f);
      }
      snprintf(b, sizeof(b), "TITEL  %d / %d", got, p->num_titles);
      rr_text(v, v->font_small, b, tx, (int)(112 * s), 0xD9C9FF, 1.0f, 0);
      snprintf(b, sizeof(b), "%s, %u XP", t->name, t->xp);
      rr_text(v, v->font_small, b, tx, (int)(336 * s), 0xFFFFFF, t->done ? 1.0f : 0.8f, 0);
      rr_text(v, v->font_small, t->text, tx, (int)(336 * s) + v->font_small->line_height, 0xB9B4C8, 1.0f, 0);
   }
   for (i = 0; i < p->num_ranks; i++)
   {
      int w = (int)(285 * s), h = (int)(280 * s), a = (int)(180 * s);
      int cx = (int)((60 + (i % 6) * 303) * s), cy = (int)((400 + (i / 6) * 298) * s);
      bool on = i == q->level, got = i <= q->level;
      rr_quad(v, cx, cy, w, h, 0xFFFFFF, on ? 0.12f : 0.06f);
      if (on)
         rr_edge(v, cx, cy, w, h, (int)(4 * s), 0xC3AEF0, 1.0f);
      snprintf(b, sizeof(b), "r%d", i);
      if (on)
         rr_avatar(v, q->avatar, i, cx + (w - a) / 2, cy + (int)(12 * s), a, 1.0f);
      else
         rr_pic(v, b, cx + (w - a) / 2, cy + (int)(12 * s), a, got ? 1.0f : 0.45f);
      rr_text(v, v->font_small, p->rank[i].name, cx + w / 2, cy + (int)(202 * s), 0xFFFFFF, got ? 1.0f : 0.7f, 1);
      if (p->rank[i].from == RETRORAMA_RANK_ALL)
         strlcpy(b, "alle Erfolge", sizeof(b));
      else
         snprintf(b, sizeof(b), "Level %d · ab %u XP", i, p->rank[i].from);
      rr_text(v, v->font_small, b, cx + w / 2, cy + (int)(202 * s) + v->font_small->line_height + (int)(4 * s), 0xB9B4C8, got ? 1.0f : 0.7f, 1);
   }
   rr_foot(v, hint, 3);
}

void menu_retrorama_draw(const menu_retrorama_view_t *v)
{
   static rr_page_t p; /* the drawing thread's copy */
   float s = rr_s(v);
   int W   = (int)VIDEO_SCALE_W(v->video_dims), H = (int)VIDEO_SCALE_H(v->video_dims);
   if (menu_abend_draw(v) || menu_wuerfel_draw(v))
      return;
   p       = rr_page_slot[retro_atomic_load_acquire_int(&rr_page_front)];
   if (p.page == RR_NONE || W < 640)
      return;
   if (p.page == RR_PICK)
   {
      menu_game_info_view_t g;
      float in = -1.0f;
      memset(&g, 0, sizeof(g));
      g.p_disp     = v->p_disp;
      g.userdata   = v->userdata;
      g.video_dims = v->video_dims;
      g.matrix     = v->mymat;
      g.alpha      = 1.0f;
      if (!menu_title_draw(&g, &in))
         rr_quad(v, 0, 0, W, H, 0x130F20, 1.0f);
      if (in > 0.0f)
         rr_draw_pick(v, &p, true, in);
      if (in != 0.0f)
         return;
   }
   else
      rr_quad(v, 0, 0, W, H, 0x130F20, 1.0f);
   rr_quad(v, 0, 0, W, (int)(92 * s), 0x231A3B, 1.0f);
   rr_text(v, v->font_title, p.page == RR_PICK ? "Retrorama" : "Profil", (int)(40 * s),
         ((int)(92 * s) - v->font_title->line_height) / 2, 0xFFFFFF, 1.0f, 0);
   if (p.page == RR_PICK)
      rr_draw_pick(v, &p, false, 0.0f);
   else
      rr_draw_profile(v, &p);
}

void menu_retrorama_draw_chip(const menu_retrorama_view_t *v, int right, int y, int h)
{
   const rr_page_t *p = &rr_page_slot[retro_atomic_load_acquire_int(&rr_page_front)];
   if (!*p->me.name || p->page != RR_NONE || menu_abend_drawn() || menu_wuerfel_drawn())
      return;
   rr_text(v, v->font_text, p->me.name, right, y + (h - v->font_text->line_height) / 2, 0xE8DEFF, 1.0f, 2);
   rr_avatar(v, p->me.avatar, p->me.level, right - rr_width(v->font_text, p->me.name) - h - h / 6, y, h, 1.0f);
}

void menu_goals_draw(const menu_retrorama_view_t *v, float alpha, uint32_t accent)
{
   static const uint32_t medal[] = {0x5B5470, 0xD08A4E, 0xCFD6E6, 0xFFD34D};
   static rr_goals_t g;
   char b[32];
   float s = rr_s(v);
   int i;
   int sign      = 0;
   float clock   = 0.0f;
   bool dress    = menu_game_info_band(&sign, &accent, &clock);
   g       = rr_goals_slot[retro_atomic_load_acquire_int(&rr_goals_front)];
   if (g.all)
   {
      int x = (int)(590 * s), y = (int)(712 * s);
      if (!dress)
      {
         rr_text(v, v->font_small, "ERFOLGE", x, y, accent, alpha, 0);
         sign = (int)(rr_width(v->font_small, "ERFOLGE") / s);
      }
      snprintf(b, sizeof(b), "%d / %d", g.done, g.all);
      rr_text(v, v->font_small, b, x + (int)((sign + 16) * s), y, 0xFFFFFF, alpha, 0);
      for (i = 0; i < g.num_goals; i++)
         rr_pic(v, g.g[i].badge, x + (int)((i % 4) * 112 * s), (int)((750 + (i / 4) * 112) * s), (int)(96 * s), alpha);
   }
   else if (g.num_mods && dress)
      rr_text(v, v->font_small, "Noch keine für dieses Spiel.", (int)(590 * s),
            (int)(770 * s), 0xA9A4BA, alpha, 0);
   if (g.num_ch || *g.help || g.num_mods)
   {
      int x = (int)(1080 * s), w = (int)(770 * s);
      int h = (int)(54 * s), l = v->font_small->line_height;
      int above = !g.panel && g.num_mods ? 1 : 0;
      int help  = above + g.num_ch; /* the row that opens the help */
      int rows  = g.panel ? g.num_options + 2
                : g.mod   ? above + 1
                          : help + (*g.help ? 1 : 0);
      int first = g.focus >= RR_ROWS ? g.focus - RR_ROWS + 1 : 0;
      int right = w - (int)((rows > RR_ROWS ? 44 : 30) * s); /* where the values end */
      if (g.num_mods)
         rr_text(v, v->font_small, g.num_ch || *g.help ? "FASSUNG UND CHALLENGES" : "FASSUNG",
               x, (int)(712 * s), accent, alpha, 0);
      else if (!dress)
         rr_text(v, v->font_small, "CHALLENGES", x, (int)(712 * s), accent, alpha, 0);
      if (rows > RR_ROWS) /* there is more than fits */
      {
         int bh = (int)((RR_ROWS * 58 - 4) * s);
         rr_quad(v, x + w - (int)(6 * s), (int)(748 * s), (int)(4 * s), bh, 0xFFFFFF, 0.14f * alpha);
         rr_quad(v, x + w - (int)(6 * s), (int)(748 * s) + bh * first / rows, (int)(4 * s),
               bh * RR_ROWS / rows, 0xFFFFFF, 0.6f * alpha);
      }
      for (i = first; i < rows && i < first + RR_ROWS; i++)
      {
         int y = (int)((748 + (i - first) * 58) * s);
         const char *name = "Mit Hilfe spielen", *value = "ohne Erfolge";
         char from[64];
         bool bright = false;
         if (i == g.focus)
         {
            int fw = right + (int)(30 * s);
            rr_quad(v, x - (int)(12 * s), y, fw, h, 0xFFFFFF, 0.14f * alpha);
            rr_edge(v, x - (int)(12 * s), y, fw, h, (int)(3 * s), dress ? accent : 0xC3AEF0, alpha);
         }
         if (!g.panel && !g.mod && i >= above && i < help)
         {
            const rr_challenge_t *c = &g.c[i - above];
            int d = (int)(18 * s);
            rr_quad(v, x, y + (h - d) / 2, d, d, medal[c->medal], alpha);
            rr_text(v, v->font_small, c->name, x + (int)(36 * s), y + h / 2 - l, 0xFFFFFF, alpha, 0);
            rr_text(v, v->font_small, c->rule, x + (int)(36 * s), y + h / 2, 0xA9A4BA, alpha, 0);
            /* with more than one player, whose time is to beat stands below the own one */
            rr_text(v, v->font_small, c->best, x + right,
                  *c->record ? y + h / 2 - l : y + (h - l) / 2, 0xFFFFFF, alpha, 2);
            if (*c->record)
               rr_text(v, v->font_small, c->record, x + right, y + h / 2,
                     c->mine ? 0xFFD166 : 0xA9A4BA, alpha, 2);
            continue;
         }
         if (above && i == 0)
         {
            name   = "Fassung";
            snprintf(from, sizeof(from), "%s%s%s", g.mod ? "\xE2\x80\xB9  " : "",
                  g.mod ? g.m[g.mod - 1].name : "Original",
                  g.mod < g.num_mods ? "  \xE2\x80\xBA" : "");
            value  = from;
            bright = true;
         }
         else if (g.mod && !g.panel)
         {
            name  = "Los geht's";
            value = "Mod, eigener Spielstand, ohne Erfolge";
         }
         else if (g.panel && i == 0)
         {
            name  = "Start";
            snprintf(from, sizeof(from), "\xE2\x80\xB9  %s  \xE2\x80\xBA", g.at ? g.level[g.at - 1] : "Spielanfang");
            value  = g.num_levels ? from : "Spielanfang";
            bright = true;
         }
         else if (g.panel && i <= g.num_options)
         {
            name   = g.option[i - 1];
            value  = g.opts & (1 << (i - 1)) ? "an" : "aus";
            bright = true;
         }
         else if (g.panel)
            name  = "Los geht's";
         rr_text(v, v->font_small, name, x + (int)(36 * s), y + (h - l) / 2, 0xFFFFFF, alpha, 0);
         rr_text(v, v->font_small, value, x + right, y + (h - l) / 2,
               bright ? 0xFFFFFF : 0xA9A4BA, alpha, 2);
      }
   }
   else if (g.all)
      rr_text(v, v->font_small, "Für dieses Spiel gibt es noch keine.", (int)(1080 * s),
            (int)(770 * s), 0xA9A4BA, alpha, 0);
}
