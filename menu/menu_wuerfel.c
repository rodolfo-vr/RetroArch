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
#include <playlists/label_sanitization.h>
#include <retro_atomic.h>
#include <retro_miscellaneous.h>
#include <streams/file_stream.h>
#include <string/stdstring.h>

#include "menu_wuerfel.h"
#include "menu_game_info.h"
#include "../configuration.h"
#include "../paths.h"
#include "../playlist.h"
#include "../retrorama.h"
#include "../runloop.h"
#include "../verbosity.h"
#include "../gfx/gfx_thumbnail.h"
#include "../tasks/task_content.h"

#define WU_REEL     12         /* names that run through */
#define WU_ROLL     1250000    /* usec until the page is there */
#define WU_SPIN     1000000    /* the names stand still */
#define WU_LAST     48         /* not the same again so soon */
#define WU_BACK     16
#define WU_TIP      5          /* one in so many is a tip */

enum wu_state { WU_OFF = 0, WU_PAGE, WU_STARTS, WU_RUNS };

/* A line of wuerfel.tsv, pointing into the file */
typedef struct
{
   const char *list, *file, *db, *label;
   uint8_t players, fits;      /* fits: 1 alone, 2 short, 4 an evening, 8 long */
   bool tip;
} wu_game_t;

/* What the drawing thread needs */
typedef struct
{
   int state, row, who, time, num, pair;
   uint8_t players;            /* see menu_goals_players() */
   bool tip, none, back;
   char label[256];
   char from[64];
   char reel[WU_REEL][96];
   retro_time_t rolled;        /* 0: no reel */
} wu_view_t;

static const char * const wu_who[]  = {"Egal", "Allein", "Zu zweit", "Ab drei"};
static const char * const wu_time[] = {"Egal", "Kurz", "Ein Abend", "Lange"};

static wu_view_t wu;           /* the main thread's own */
static wu_view_t wu_slot[3];
static retro_atomic_int_t wu_front;
static char *wu_buf;
static wu_game_t *wu_game;
static int wu_num;
static int wu_at = -1;
static int wu_last[WU_LAST], wu_lasts;
static int wu_back[WU_BACK], wu_backs;
static char wu_path[PATH_MAX_LENGTH], wu_core[PATH_MAX_LENGTH], wu_label[256];
static bool wu_shown;          /* the page has come in after the reel */
static bool wu_lost;           /* the pictures went with the context */
static retro_time_t wu_started;
static uint32_t wu_seed;
/* cover and title of this game and of the one before: the drawing thread may still hold those */
static gfx_thumbnail_t wu_thumb[2][2];
static char wu_file[2][2][PATH_MAX_LENGTH];

static void wu_publish(void)
{
   int slot = (retro_atomic_load_acquire_int(&wu_front) + 1) % 3;
   wu.back       = wu_backs > 0;
   wu_slot[slot] = wu;
   retro_atomic_store_release_int(&wu_front, slot);
}

static uint32_t wu_random(uint32_t below)
{
   if (!wu_seed)
      wu_seed = (uint32_t)cpu_features_get_time_usec() | 1;
   wu_seed ^= wu_seed << 13;
   wu_seed ^= wu_seed >> 17;
   wu_seed ^= wu_seed << 5;
   return below ? wu_seed % below : 0;
}

bool menu_wuerfel_possible(void)
{
   char path[PATH_MAX_LENGTH];
   return retrorama_path(path, sizeof(path), "wuerfel.tsv", NULL) && path_is_valid(path);
}

bool menu_wuerfel_active(void) { return wu.state == WU_PAGE || wu.state == WU_STARTS; }

static void wu_free(void)
{
   free(wu_buf);
   free(wu_game);
   wu_buf   = NULL;
   wu_game  = NULL;
   wu_num   = 0;
   wu_at    = -1;
   wu_lasts = wu_backs = 0;
}

static bool wu_read(void)
{
   char path[PATH_MAX_LENGTH];
   int64_t len = 0;
   char *line, *next;
   int lines   = 0;
   wu_free();
   if (     !retrorama_path(path, sizeof(path), "wuerfel.tsv", NULL) || !path_is_valid(path)
         || !filestream_read_file(path, (void**)&wu_buf, &len) || !wu_buf)
      return false;
   for (line = wu_buf; (line = strchr(line, '\n')); line++)
      lines++;
   if (!(wu_game = (wu_game_t*)calloc((size_t)lines + 1, sizeof(*wu_game))))
      return false;
   for (line = wu_buf; line && *line; line = next)
   {
      char *f[7];
      size_t i;
      if ((next = strchr(line, '\n')))
         *next++ = '\0';
      line[strcspn(line, "\r")] = '\0';
      for (f[0] = line, i = 1; i < ARRAY_SIZE(f) && (f[i] = strchr(f[i - 1], '\t')); i++)
         *f[i]++ = '\0';
      if (i < ARRAY_SIZE(f) || wu_num > lines)
         continue;
      wu_game[wu_num].tip     = *f[0] == 'T';
      wu_game[wu_num].list    = f[1];
      wu_game[wu_num].file    = f[2];
      wu_game[wu_num].db      = f[3];
      wu_game[wu_num].label   = f[4];
      wu_game[wu_num].players = (uint8_t)atoi(f[5]);
      wu_game[wu_num].fits    = (uint8_t)atoi(f[6]);
      wu_num++;
   }
   return wu_num > 0;
}

static bool wu_fits(const wu_game_t *g)
{
   if (wu.who == 1 ? !(g->fits & 1) : wu.who && g->players < wu.who)
      return false;
   return !wu.time || (g->fits & (1 << wu.time));
}

/* The same file, whichever way the slashes lean */
static bool wu_is(const char *path, const char *file)
{
   size_t n = strlen(path), m = strlen(file);
   if (!m || n <= m || (path[n - m - 1] != '/' && path[n - m - 1] != '\\'))
      return false;
   for (path += n - m; *path; path++, file++)
      if (*path != *file && !((*path == '/' || *path == '\\') && (*file == '/' || *file == '\\')))
         return false;
   return true;
}

/* Is it still in its list? Then where it lies and what plays it. */
static bool wu_find(const wu_game_t *g)
{
   playlist_config_t cfg;
   char file[128];
   playlist_t *list;
   size_t i, n;
   bool found = false;
   memset(&cfg, 0, sizeof(cfg));
   cfg.capacity = COLLECTION_SIZE;
   snprintf(file, sizeof(file), "%s.lpl", g->list);
   fill_pathname_join_special(cfg.path, config_get_ptr()->paths.directory_playlist, file, sizeof(cfg.path));
   if (!path_is_valid(cfg.path) || !(list = playlist_init(&cfg)))
      return false;
   for (i = 0, n = playlist_size(list); i < n && !found; i++)
   {
      const struct playlist_entry *e = NULL;
      playlist_get_index(list, i, &e);
      if (!e || !e->path || !e->core_path || !wu_is(e->path, g->file))
         continue;
      strlcpy(wu_path,  e->path, sizeof(wu_path));
      strlcpy(wu_core,  e->core_path, sizeof(wu_core));
      strlcpy(wu_label, e->label && *e->label ? e->label : g->label, sizeof(wu_label));
      found = path_is_valid(e->path);
   }
   playlist_free(list);
   return found;
}

static void wu_picture(int pair, int which, const char *db, const char *kind, const char *kind2)
{
   char dir[PATH_MAX_LENGTH], img[NAME_MAX_LENGTH], sub[PATH_MAX_LENGTH];
   const char *root = config_get_ptr()->paths.directory_thumbnails;
   char *s          = wu_file[pair][which];
   size_t len       = sizeof(wu_file[pair][which]);
   gfx_thumbnail_fill_content_img(img, sizeof(img), wu_label, false);
   fill_pathname_join_special(sub, root, db, sizeof(sub));
   fill_pathname_join_special(dir, sub, kind, sizeof(dir));
   fill_pathname_join_special(s, dir, img, len);
   if (!path_is_valid(s) && kind2)
   {
      fill_pathname_join_special(dir, sub, kind2, sizeof(dir));
      fill_pathname_join_special(s, dir, img, len);
   }
   if (!path_is_valid(s))
      *s = '\0';
}

static void wu_ask(void)
{
   int i;
   for (i = 0; i < 2; i++)
   {
      gfx_thumbnail_t *t = &wu_thumb[wu.pair][i];
      gfx_thumbnail_reset_if_orphaned(t);
      if (retro_atomic_load_acquire_int(&t->status) == GFX_THUMBNAIL_STATUS_UNKNOWN && *wu_file[wu.pair][i])
         gfx_thumbnail_request_file(wu_file[wu.pair][i], t,
               config_get_ptr()->uints.gfx_thumbnail_upscale_threshold);
   }
   gfx_thumbnail_flush_requests();
}

/* A name without what stands in brackets */
static void wu_name(char *s, size_t len, const char *label)
{
   /* "5585 - Pokemon": the number of a collection */
   char *other;
   size_t n = strspn(label, "0123456789");
   if (n == 4 && !strncmp(label + n, " - ", 3))
      label += n + 3;
   strlcpy(s, label, len);
   label_remove_parens_and_brackets(s);
   if ((other = strstr(s, " / "))) /* and what it is called elsewhere */
      *other = '\0';
   if (!*s)
      strlcpy(s, label, len);
}

/* @at: a line of the file, its list has been read. */
static void wu_take(int at, bool reel)
{
   int i;
   const wu_game_t *g = &wu_game[at];
   wu_at     = at;
   wu.pair   = !wu.pair;
   wu.tip    = g->tip;
   wu.none   = false;
   wu.players = menu_goals_players(g->db, wu_path);
   wu_shown  = false;
   for (i = 0; i < 2; i++)
      gfx_thumbnail_reset(&wu_thumb[wu.pair][i]);
   wu_picture(wu.pair, 0, g->db, "Named_Boxarts", NULL);
   wu_picture(wu.pair, 1, g->db, "Named_Titles", "Named_Snaps");
   wu_name(wu.label, sizeof(wu.label), wu_label);
   strlcpy(wu.from, g->list, sizeof(wu.from));
   for (i = 0; i < WU_REEL - 1; i++)
      wu_name(wu.reel[i], sizeof(wu.reel[i]), wu_game[wu_random((uint32_t)wu_num)].label);
   strlcpy(wu.reel[i], wu.label, sizeof(wu.reel[i]));
   wu.rolled = reel ? cpu_features_get_time_usec() : 0;
   wu_last[wu_lasts++ % WU_LAST] = at;
   wu_ask();
   RARCH_LOG("[Wuerfel] \"%s\" from \"%s\", one of %d.\n", wu_label, g->list, wu.num);
}

static bool wu_lately(int at)
{
   int i;
   for (i = 0; i < WU_LAST && i < wu_lasts; i++)
      if (wu_last[i] == at)
         return true;
   return false;
}

static void wu_count(void)
{
   int i;
   wu.num = 0;
   for (i = 0; i < wu_num; i++)
      wu.num += wu_fits(&wu_game[i]) ? 1 : 0;
}

/* Mostly out of the lists chosen by hand, now and then a tip. What is gone from its list is
 * passed over; when all that fit have been shown lately, they come again. */
static void wu_roll(void)
{
   int before = wu_at, tries;
   for (tries = 0; tries < 12; tries++)
   {
      bool tip = wu_random(WU_TIP) == 0;
      int pass, i, n = 0, pick;
      for (pass = 0; pass < 3 && !n; pass++)
         for (i = 0; i < wu_num; i++)
            n += wu_fits(&wu_game[i]) && (pass || wu_game[i].tip == tip)
                  && (pass == 2 || !wu_lately(i)) && (i != wu_at || wu.num < 2) ? 1 : 0;
      if (!n)
         break;
      pick = (int)wu_random((uint32_t)n);
      for (i = 0; i < wu_num; i++)
         if (     wu_fits(&wu_game[i]) && (pass > 1 || wu_game[i].tip == tip)
               && (pass == 3 || !wu_lately(i)) && (i != wu_at || wu.num < 2) && !pick--)
            break;
      if (i == wu_num)
         break;
      if (!wu_find(&wu_game[i]))
      {
         RARCH_WARN("[Wuerfel] \"%s\" is not in \"%s\" any more.\n", wu_game[i].file, wu_game[i].list);
         wu_game[i].fits    = 0; /* never again */
         wu_game[i].players = 0;
         wu_game[i].label   = "Retrorama";
         wu_count();
         continue;
      }
      if (before >= 0 && before != i)
         wu_back[wu_backs++ % WU_BACK] = before;
      wu_take(i, true);
      return;
   }
   wu.none   = true;
   wu.rolled = 0;
}

void menu_wuerfel_open(const char *game, unsigned filter)
{
   int i;
   memset(&wu, 0, sizeof(wu));
   if (!wu_read())
   {
      wu_free();
      return;
   }
   wu.who   = (int)(filter / 10 % 10) % (int)ARRAY_SIZE(wu_who);
   wu.time  = (int)(filter % 10) % (int)ARRAY_SIZE(wu_time);
   wu.state = WU_PAGE;
   wu_count();
   for (i = 0; game && i < wu_num; i++)
      if (wu_is(game, wu_game[i].file) && wu_find(&wu_game[i]))
      {
         wu_take(i, false);
         break;
      }
   if (wu_at < 0)
      wu_roll();
   wu_publish();
}

static void wu_close(void)
{
   wu.state = WU_OFF;
   wu_publish();
   wu_free();
   menu_game_info_reset();
}

static void wu_start(void)
{
   content_ctx_info_t info;
   if (wu.none || wu_at < 0)
      return;
   memset(&info, 0, sizeof(info));
   menu_goals_started(wu_path, wu_game[wu_at].db);
   retrorama_place_set(WUERFEL_LIST, (size_t)(wu.who * 10 + wu.time), wu_path, menu_goals_mod_db(wu_path));
   wu.state   = WU_STARTS;
   wu_started = cpu_features_get_time_usec();
   wu_publish();
   if (!task_push_load_content_from_playlist_from_menu(wu_core, wu_path, wu_label, &info, NULL, NULL))
   {
      wu.state = WU_PAGE;
      wu_publish();
   }
}

/* Main thread, each frame the menu is up */
void menu_wuerfel_render(void)
{
   bool running = (runloop_get_flags() & RUNLOOP_FLAG_CORE_RUNNING) != 0;
   if (wu.state == WU_OFF)
      return;
   if (wu.state == WU_STARTS)
   {
      if (running)
      {
         wu.state = WU_RUNS;
         wu_publish();
         menu_game_info_reset();
      }
      else if (     cpu_features_get_time_usec() - wu_started > 3000000 /* it did not come */
            && !runloop_state_get_ptr()->content_switching && !task_content_load_pending())
      {
         wu.state = WU_PAGE;
         wu_publish();
      }
      return;
   }
   if (wu.state == WU_RUNS)
   {
      const char *content = path_get(RARCH_PATH_CONTENT);
      if (running)
      {
         /* something else has been started from its menu: the lists have it now */
         if (content && *content && !string_is_equal(content, wu_path))
         {
            wu.state = WU_OFF;
            wu_publish();
            wu_free();
         }
         return;
      }
      if (runloop_state_get_ptr()->content_switching)
         return;
      wu.state  = WU_PAGE;
      wu.rolled = 0;
      wu_shown  = false;
      wu_lost   = true;
   }
   if (wu_lost)
   {
      wu_lost = false;
      if (wu_at >= 0)
         wu_ask();
      wu_publish();
   }
   if (wu_at < 0 || wu.none)
      return;
   wu_ask();
   menu_game_info_select(wu_game[wu_at].db, wu_path);
   if (!wu_shown && (!wu.rolled || cpu_features_get_time_usec() - wu.rolled >= WU_ROLL))
   {
      wu_shown  = true;
      wu.rolled = 0;
      menu_game_info_again();
      wu_publish();
   }
}

bool menu_wuerfel_action(enum menu_action action)
{
   int step = action == MENU_ACTION_LEFT ? -1 : action == MENU_ACTION_RIGHT ? 1 : 0;
   int *at  = wu.row ? &wu.time : &wu.who;
   if (wu.state == WU_STARTS)
      return true;
   switch (action)
   {
      case MENU_ACTION_CANCEL:
         wu_close();
         return true;
      case MENU_ACTION_OK:
         if (wu.rolled) /* cannot wait */
            wu.rolled = 1;
         else
         {
            wu_start();
            return true;
         }
         break;
      case MENU_ACTION_SCAN:
         if (wu.rolled && cpu_features_get_time_usec() - wu.rolled < 600000)
            return true; /* the pictures before last are still on their way out */
         wu_roll();
         break;
      case MENU_ACTION_SEARCH: /* the one before */
         if (!wu_backs || wu.rolled)
            return true;
         wu_backs--;
         if (wu_find(&wu_game[wu_back[wu_backs % WU_BACK]]))
            wu_take(wu_back[wu_backs % WU_BACK], false);
         break;
      case MENU_ACTION_UP:
      case MENU_ACTION_DOWN:
         wu.row = action == MENU_ACTION_DOWN;
         break;
      case MENU_ACTION_LEFT:
      case MENU_ACTION_RIGHT:
         if (*at + step < 0 || *at + step >= (int)ARRAY_SIZE(wu_who))
            return true;
         *at += step;
         wu_count();
         if (wu.none || wu_at < 0 || !wu_fits(&wu_game[wu_at]))
            wu_roll();
         break;
      default:
         return true;
   }
   wu_publish();
   return true;
}

void menu_wuerfel_context_destroy(void)
{
   int i;
   for (i = 0; i < 4; i++)
      gfx_thumbnail_reset(&wu_thumb[i / 2][i % 2]);
   wu_lost = true;
}

/* ---- drawing thread ---- */

bool menu_wuerfel_drawn(void)
{
   int state = wu_slot[retro_atomic_load_acquire_int(&wu_front)].state;
   return state == WU_PAGE || state == WU_STARTS;
}

void menu_wuerfel_die(const menu_retrorama_view_t *v, int x, int y, int size, int pips, float a)
{
   static const uint16_t dots[] = {0, 0x010, 0x101, 0x111, 0x145, 0x155, 0x16D};
   int i, d = size / 6;
   rr_quad(v, x, y, size, size, 0xF4EEFF, a);
   rr_quad(v, x, y + size - size / 12, size, size / 12, 0xB9A9E6, a);
   for (i = 0; i < 9; i++)
      if (dots[pips] & (1 << i))
         rr_quad(v, x + size * (2 + i % 3 * 3) / 10 - d / 2 , y + size * (2 + i / 3 * 3) / 10 - d / 2, d, d, 0x3B2A78, a);
}

/* Cut to the width, the last letters become dots */
static const char *wu_cut(const font_data_impl_t *f, const char *in, char *s, size_t len, int w)
{
   size_t n;
   strlcpy(s, in, len);
   n = strlen(s);
   while (n > 3 && rr_width(f, s) > w)
   {
      do n--; while (n > 0 && ((unsigned char)s[n] & 0xC0) == 0x80);
      strlcpy(s + n, "…", len - n);
   }
   return s;
}

static void wu_draw_reel(const menu_retrorama_view_t *v, const wu_view_t *p, float t)
{
   float s = rr_s(v);
   int W   = (int)VIDEO_SCALE_W(v->video_dims), i;
   int w   = (int)(1100 * s), h = (int)(108 * s), mid = (int)(560 * s), x = (W - w) / 2;
   float u = t / (WU_SPIN / 1000000.0f);
   float at;
   char b[128];
   if (u > 1.0f)
      u = 1.0f;
   at = (float)(WU_REEL - 1) * (1.0f - (1.0f - u) * (1.0f - u) * (1.0f - u));
   rr_quad(v, x, mid - h * 5 / 2, w, h * 5, 0x0C0818, 0.86f);
   for (i = 0; i < WU_REEL; i++)
   {
      float off = (float)i - at;
      float dist = off < 0.0f ? -off : off;
      if (dist < 2.0f)
         rr_text(v, v->font_title, wu_cut(v->font_title, p->reel[i], b, sizeof(b), w - (int)(60 * s)), W / 2, mid + (int)(off * h) - v->font_title->line_height / 2,
               dist < 0.5f ? 0xFFFFFF : 0x8C7FB5, 1.0f - dist * 0.45f, 1);
   }
   rr_edge(v, x, mid - h * 5 / 2, w, h * 5, (int)(4 * s), 0x5B4A94, 1.0f);
   rr_edge(v, x, mid - h / 2, w, h, (int)(5 * s), u >= 1.0f && (int)(t * 12.0f) & 1 ? 0xFFFFFF : 0xFFD34D, 1.0f);
   i = (int)(140 * s);
   menu_wuerfel_die(v, (W - i) / 2, (int)(124 * s), i, u >= 1.0f ? 6 : 1 + (int)(t * 14.0f) % 6, 1.0f);
}

static void wu_draw_row(const menu_retrorama_view_t *v, const wu_view_t *p, int row, int y)
{
   const char * const *name = row ? wu_time : wu_who;
   float s   = rr_s(v);
   int at    = row ? p->time : p->who, i;
   int x     = (int)(900 * s), w = (int)(218 * s), h = (int)(66 * s);
   bool here = p->row == row;
   rr_text(v, v->font_text, row ? "Wie viel Zeit?" : "Wer spielt mit?", (int)(606 * s),
         y + (h - v->font_text->line_height) / 2, here ? 0xFFFFFF : 0xB9B4CB, 1.0f, 0);
   for (i = 0; i < (int)ARRAY_SIZE(wu_who); i++, x += w + (int)(14 * s))
   {
      bool on = i == at;
      rr_quad(v, x, y, w, h, on ? 0x6D4FC4 : 0x2A2148, on ? 1.0f : 0.92f);
      if (on && here)
         rr_edge(v, x, y, w, h, (int)(4 * s), 0xFFFFFF, 1.0f);
      rr_text(v, v->font_text, name[i], x + w / 2, y + (h - v->font_text->line_height) / 2,
            on ? 0xFFFFFF : 0xCFC8E6, 1.0f, 1);
   }
}

bool menu_wuerfel_draw(const menu_retrorama_view_t *v)
{
   static wu_view_t p; /* the drawing thread's copy */
   const char *hint[8];
   char b[288];
   float s = rr_s(v);
   int W   = (int)VIDEO_SCALE_W(v->video_dims), H = (int)VIDEO_SCALE_H(v->video_dims), n = 0;
   menu_game_info_view_t g;
   p = wu_slot[retro_atomic_load_acquire_int(&wu_front)];
   if ((p.state != WU_PAGE && p.state != WU_STARTS) || W < 640)
      return false;
   rr_quad(v, 0, 0, W, H, 0x130F20, 1.0f);
   memset(&g, 0, sizeof(g));
   g.p_disp     = v->p_disp;
   g.userdata   = v->userdata;
   g.video_dims = v->video_dims;
   g.font_big   = v->font_text;
   g.font_text  = v->font_text;
   g.font_small = v->font_small;
   g.cover      = &wu_thumb[p.pair][0];
   g.title      = &wu_thumb[p.pair][1];
   g.top        = (int)(92 * s);
   g.bottom     = H - (int)(82 * s);
   g.alpha      = 1.0f;
   g.matrix     = v->mymat;
   g.color      = NULL;
   g.foot       = true;
   g.bare       = p.rolled != 0;
   g.mods       = -2;
   g.players    = p.players & RR_PLAYERS_MASK;
   g.turns      = p.players >> 6;
   if (!p.none)
      menu_game_info_draw(&g);
   rr_quad(v, 0, 0, W, (int)(92 * s), 0x231A3B, 1.0f);
   menu_wuerfel_die(v, (int)(40 * s), (int)(20 * s), (int)(52 * s), 5, 1.0f);
   if (p.rolled)
      wu_draw_reel(v, &p, (float)(cpu_features_get_time_usec() - p.rolled) / 1000000.0f);
   rr_text(v, v->font_title, p.rolled || p.none ? "Überrasch mich" : wu_cut(v->font_title, p.label, b, sizeof(b), W - (int)(620 * s)), (int)(116 * s),
         ((int)(92 * s) - v->font_title->line_height) / 2, 0xFFFFFF, 1.0f, 0);
   if (!p.rolled)
   {
      if (!p.none)
         rr_text(v, v->font_text, p.tip ? "Geheimtipp" : p.from, W - (int)(56 * s),
               ((int)(92 * s) - v->font_text->line_height) / 2, p.tip ? 0xFFD34D : 0xC3AEF0, 1.0f, 2);
      else
         rr_text(v, v->font_title, "Dazu passt gerade nichts.", W / 2, (int)(420 * s), 0xFFFFFF, 1.0f, 1);
      wu_draw_row(v, &p, 0, (int)(720 * s));
      wu_draw_row(v, &p, 1, (int)(808 * s));
      if (p.num == 1)
         strlcpy(b, "Nur dieses eine Spiel passt dazu.", sizeof(b));
      else
         snprintf(b, sizeof(b), "%d Spiele passen dazu.", p.num);
      rr_text(v, v->font_small, b, (int)(606 * s), (int)(906 * s), 0xB9B4CB, 1.0f, 0);
   }
   hint[n++] = "A";
   hint[n++] = p.rolled ? "Sofort zeigen" : p.state == WU_STARTS ? "Startet" : "Spielen";
   hint[n++] = "X";
   hint[n++] = "Nochmal würfeln";
   if (p.back && !p.rolled)
   {
      hint[n++] = "Y";
      hint[n++] = "Voriges";
   }
   hint[n++] = "B";
   hint[n++] = "Zurück";
   rr_foot(v, hint, n / 2);
   return true;
}
