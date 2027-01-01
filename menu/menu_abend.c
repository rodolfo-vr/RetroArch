/*  RetroArch - A frontend for libretro.
 *
 *  RetroArch is free software: you can redistribute it and/or modify it under the terms
 *  of the GNU General Public License as published by the Free Software Found-
 *  ation, either version 3 of the License, or (at your option) any later version. */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <compat/strl.h>
#include <file/file_path.h>
#include <retro_atomic.h>
#include <string/stdstring.h>

#include "menu_abend.h"
#include "menu_game_info.h"
#include <features/features_cpu.h>
#include <math.h>
#include "../abend.h"
#include "../retrorama.h"
#include "../retroarch.h"
#include "../runloop.h"
#include "../input/input_driver.h"
#include "../tasks/task_content.h"

#define AB_POOL 16 /* profiles and guests to choose from */
#define AB_SHOWN 5

enum ab_page { AB_OFF = 0, AB_SETUP, AB_GAME, AB_PAUSE };
enum ab_row  { AB_WHO = 0, AB_WHAT, AB_LONG, AB_PADS, AB_GO, AB_ROWS };

typedef struct
{
   int page;
   /* setup */
   abend_player_t p[AB_POOL];
   bool in[AB_POOL];
   int num, sel, row, length, pads, count;
   bool old;            /* an evening that was left can go on */
   int group;           /* mixed, bosses, the league */
   int twist;           /* of the bosses */
   unsigned rounds[ABEND_GROUPS + 1]; /* there are of each; the last one: mixed with two controllers */
   /* the evening */
   int focus;           /* what is chosen in the pause */
   bool asked;          /* the pause was asked for on a card */
   char title[128];     /* of the game */
   abend_t e;
} ab_view_t;

static const int ab_length[] = {5, 8, 12};
static const char * const ab_length_name[] = {"Kurz", "Normal", "Lang"};

static const char * const ab_group_name[ABEND_GROUPS] = {"Bunt gemischt", "Best of Bosse", "Pokémon-Liga"};

static ab_view_t ab_v;              /* the main thread's own */
static ab_view_t ab_slot[3];
static retro_atomic_int_t ab_front;
static int ab_phase_seen;
static char ab_dress[160];          /* console and game whose world is behind the pages */
static retro_time_t ab_since;       /* the page came up */

/* The world of the game's console, as while it loads */
static void ab_world(bool on)
{
   static const struct { unsigned console; const char *art; } art[] = {{1, "md"}, {2, "n64"}, {3, "snes"},
      {4, "gb"}, {5, "gba"}, {6, "gbc"}, {7, "nes"}, {8, "pce"}, {11, "ms"}, {12, "ps1"}, {15, "gg"},
      {16, "gc"}, {18, "ds"}, {25, "a26"}, {27, "arc"}, {40, "dc"}};
   const abend_round_t *r = &abend_get()->round;
   char key[160];
   unsigned i;
   if (!on)
   {
      if (*ab_dress)
         menu_dress_free();
      *ab_dress = '\0';
      return;
   }
   snprintf(key, sizeof(key), "%u %s", r->console, r->file);
   if (string_is_equal(key, ab_dress))
      return;
   strlcpy(ab_dress, key, sizeof(ab_dress));
   for (i = 0; i < ARRAY_SIZE(art); i++)
      if (art[i].console == r->console)
         menu_dress_load(art[i].art, r->file);
}

static void ab_publish(void)
{
   char name[32];
   int i, slot = (retro_atomic_load_acquire_int(&ab_front) + 1) % 3;
   ab_v.e      = *abend_get();
   if (ab_v.page == AB_SETUP)
      for (i = 0; i < ab_v.num; i++)
      {
         snprintf(name, sizeof(name), "av%d", ab_v.p[i].avatar);
         rr_tex_want(name);
         snprintf(name, sizeof(name), "r%d", ab_v.p[i].level);
         rr_tex_want(name);
      }
   else if (ab_v.page != AB_OFF)
   {
      for (i = 0; i < ab_v.e.num_players; i++)
      {
         snprintf(name, sizeof(name), "av%d", ab_v.e.p[i].avatar);
         rr_tex_want(name);
         snprintf(name, sizeof(name), "r%d", ab_v.e.p[i].level);
         rr_tex_want(name);
      }
      if (*ab_v.e.round.badge)
         rr_tex_want(ab_v.e.round.badge);
      rr_tex_want("pokal");
      /* the file without what stands in brackets */
      strlcpy(ab_v.title, ab_v.e.round.file, sizeof(ab_v.title));
      if (strpbrk(ab_v.title, "(["))
         ab_v.title[strcspn(ab_v.title, "([")] = '\0';
      else
         path_remove_extension(ab_v.title);
      for (i = (int)strlen(ab_v.title); i > 0 && ab_v.title[i - 1] == ' '; i--)
         ab_v.title[i - 1] = '\0';
   }
   ab_slot[slot] = ab_v;
   retro_atomic_store_release_int(&ab_front, slot);
}

bool menu_abend_active(void)   { return ab_v.page != AB_OFF; }
/* The skyline of the title, for the beginning and the end */
bool menu_abend_title(void)
{
   return ab_v.page == AB_SETUP || (ab_v.page == AB_GAME && abend_get()->phase == ABEND_FINAL);
}

bool menu_abend_possible(void) { return abend_available(false, ABEND_MIXED) > 0; }

static int ab_chosen(void)
{
   int i, n = 0;
   for (i = 0; i < ab_v.num; i++)
      n += ab_v.in[i] ? 1 : 0;
   return n;
}

static void ab_guest(void)
{
   abend_player_t *p = &ab_v.p[ab_v.num];
   int g = 1, i;
   if (ab_v.num >= AB_POOL)
      return;
   for (i = 0; i < ab_v.num; i++)
      g += ab_v.p[i].id[0] == '*' ? 1 : 0;
   memset(p, 0, sizeof(*p));
   snprintf(p->id,   sizeof(p->id),   "*%d", g);
   snprintf(p->name, sizeof(p->name), "Gast %d", g);
   p->avatar          = (ab_v.num + 3) % RETRORAMA_AVATARS;
   ab_v.in[ab_v.num++] = true;
}

void menu_abend_open(void)
{
   static retrorama_profile_t p[12];
   int i, n = (int)retrorama_profile_list(p, ARRAY_SIZE(p));
   unsigned pads = 0;
   memset(&ab_v, 0, sizeof(ab_v));
   ab_v.page = AB_SETUP;
   for (i = 0; i < n; i++)
   {
      abend_player_t *q = &ab_v.p[ab_v.num];
      strlcpy(q->id,   p[i].id,   sizeof(q->id));
      strlcpy(q->name, p[i].name, sizeof(q->name));
      q->avatar            = p[i].avatar;
      q->level             = p[i].level;
      q->won               = abend_won(q->id);
      ab_v.in[ab_v.num++]  = i < ABEND_PLAYERS;
   }
   while (ab_v.num < 2)
      ab_guest();
   for (i = 0; i < 4; i++)
   {
      const char *name = input_config_get_device_name(i);
      pads            += name && *name ? 1 : 0;
   }
   ab_v.pads      = pads > 1 ? 1 : 0;
   ab_v.length    = 1;
   ab_v.twist     = ABEND_TWIST_NONE;
   for (i = 0; i < ABEND_GROUPS; i++)
      ab_v.rounds[i] = abend_available(false, i);
   ab_v.rounds[ABEND_GROUPS] = abend_available(true, ABEND_MIXED);
   ab_v.old       = abend_unfinished();
   ab_v.row       = AB_WHO;
   ab_phase_seen  = -1;
   ab_publish();
}

/* The menu came up: over a game of ours it shows what is on */
void menu_abend_render(void)
{
   const abend_t *e = abend_get();
   if (ab_v.page == AB_SETUP)
   {
      if (rr_tex_gone())
         ab_publish();
      return;
   }
   if (e->phase == ABEND_NONE)
   {
      if (ab_v.page != AB_OFF)
      {
         ab_v.page = AB_OFF;
         ab_publish();
      }
      return;
   }
   if (e->phase == ABEND_PLAY && !abend_running())
   {
      /* the game is still loading, or it never came */
      if (!abend_overdue() || (runloop_get_flags() & RUNLOOP_FLAG_CORE_RUNNING))
         return;
      abend_not_started();
   }
   {
      int page  = e->phase == ABEND_PLAY || ab_v.asked ? AB_PAUSE : AB_GAME;
      int stamp = e->phase * 10000 + e->at * 100 + e->turn * 2 + (e->broken ? 1 : 0);
      if (page != ab_v.page)
      {
         ab_v.page  = page;
         ab_v.focus = 0;
         ab_phase_seen = -1;
      }
      bool gone = rr_tex_gone();
      if (gone) /* the picture of the console went with the others */
         *ab_dress = '\0';
      if (stamp != ab_phase_seen || gone)
      {
         if (e->phase == ABEND_PLAY)
            abend_clock_hide();
         if (stamp != ab_phase_seen)
            ab_since = cpu_features_get_time_usec();
         ab_world(e->phase != ABEND_FINAL);
         ab_phase_seen = stamp;
         ab_publish();
      }
   }
}

static void ab_start_turn(void)
{
   content_ctx_info_t info;
   static char path[PATH_MAX_LENGTH], core[PATH_MAX_LENGTH], label[256];
   bool load = abend_game(path, sizeof(path), core, sizeof(core), label, sizeof(label));
   if (load && !*path)
   {
      abend_not_started();
      return;
   }
   if (!abend_go())
      return;
   if (!load)
   {
      ab_v.page = AB_OFF;
      ab_publish();
      ab_world(false);
      command_event(CMD_EVENT_RESUME, NULL);
      return;
   }
   *ab_dress = '\0'; /* the picture while it loads takes over */
   memset(&info, 0, sizeof(info));
   if (!task_push_load_content_from_playlist_from_menu(core, path, *label ? label : NULL, &info, NULL, NULL))
   {
      retrorama_challenge_order_cancel();
      abend_not_started();
   }
   /* the card stays until the game is there */
}

static void ab_leave(bool keep)
{
   bool loaded = (runloop_get_flags() & RUNLOOP_FLAG_CORE_RUNNING) && abend_on();
   abend_leave(keep);
   ab_v.page  = AB_OFF;
   ab_v.asked = false;
   ab_publish();
   ab_world(false);
   if (loaded)
      command_event(CMD_EVENT_CLOSE_CONTENT, NULL);
}

/* There is something to choose from */
static bool ab_choice(const ab_view_t *p) { return p->rounds[ABEND_BOSSES] || p->rounds[ABEND_LEAGUE]; }

static int ab_group_next(const ab_view_t *p, int step)
{
   int g = p->group + step;
   while (g >= 0 && g < ABEND_GROUPS && !p->rounds[g])
      g += step;
   return g >= 0 && g < ABEND_GROUPS ? g : p->group;
}

/* Through them: as it is, by chance, each one */
static int ab_twist_next(int t, int step)
{
   int at = t == ABEND_TWIST_NONE ? 0 : t == ABEND_TWIST_RANDOM ? 1 : t + 2;
   at    += step;
   if (at < 0 || at >= ABEND_TWISTS + 2)
      return t;
   return at == 0 ? ABEND_TWIST_NONE : at == 1 ? ABEND_TWIST_RANDOM : at - 2;
}

static bool ab_setup_action(enum menu_action action)
{
   int step = action == MENU_ACTION_LEFT ? -1 : action == MENU_ACTION_RIGHT ? 1 : 0;
   switch (action)
   {
      case MENU_ACTION_CANCEL:
         ab_v.page = AB_OFF;
         break;
      case MENU_ACTION_UP:
         if (ab_v.row > 0)
            ab_v.row--;
         if (ab_v.row == AB_WHAT && !ab_choice(&ab_v))
            ab_v.row--;
         break;
      case MENU_ACTION_DOWN:
         if (ab_v.row < AB_GO)
            ab_v.row++;
         if (ab_v.row == AB_WHAT && !ab_choice(&ab_v))
            ab_v.row++;
         break;
      case MENU_ACTION_LEFT:
      case MENU_ACTION_RIGHT:
         if (ab_v.row == AB_WHO)
         {
            if (ab_v.sel + step >= 0 && ab_v.sel + step <= ab_v.num && ab_v.sel + step < AB_POOL)
               ab_v.sel += step;
         }
         else if (ab_v.row == AB_WHAT)
            ab_v.group = ab_group_next(&ab_v, step);
         else if (ab_v.row == AB_LONG)
         {
            if (ab_v.length + step >= 0 && ab_v.length + step < (int)ARRAY_SIZE(ab_length))
               ab_v.length += step;
         }
         else if (ab_v.row == AB_PADS && ab_v.group == ABEND_BOSSES)
            ab_v.twist = ab_twist_next(ab_v.twist, step);
         else if (ab_v.row == AB_PADS && !ab_v.group)
            ab_v.pads = step > 0 ? 1 : 0;
         break;
      case MENU_ACTION_SEARCH:
         if (ab_v.old && abend_continue())
         {
            ab_v.page     = AB_GAME;
            ab_phase_seen = -1;
         }
         break;
      case MENU_ACTION_OK:
         if (ab_v.row == AB_WHO)
         {
            if (ab_v.sel == ab_v.num)
            {
               if (ab_chosen() < ABEND_PLAYERS)
                  ab_guest();
            }
            else if (ab_v.in[ab_v.sel] || ab_chosen() < ABEND_PLAYERS)
               ab_v.in[ab_v.sel] = !ab_v.in[ab_v.sel];
         }
         else if (ab_v.row == AB_WHAT)
         {
            int g = ab_group_next(&ab_v, 1);
            ab_v.group = g == ab_v.group ? ABEND_MIXED : g;
         }
         else if (ab_v.row == AB_LONG)
            ab_v.length = (ab_v.length + 1) % (int)ARRAY_SIZE(ab_length);
         else if (ab_v.row == AB_PADS)
         {
            if (ab_v.group == ABEND_BOSSES)
            {
               int t = ab_twist_next(ab_v.twist, 1);
               ab_v.twist = t == ab_v.twist ? ABEND_TWIST_NONE : t;
            }
            else if (!ab_v.group)
               ab_v.pads = !ab_v.pads;
         }
         else if (ab_chosen() > 0)
         {
            abend_player_t p[ABEND_PLAYERS];
            int i, n = 0;
            for (i = 0; i < ab_v.num && n < ABEND_PLAYERS; i++)
               if (ab_v.in[i])
                  p[n++] = ab_v.p[i];
            if (abend_begin(p, n, ab_length[ab_v.length], ab_v.pads == 1, ab_v.group, ab_v.twist))
            {
               ab_v.page     = AB_GAME;
               ab_phase_seen = -1;
            }
         }
         break;
      default:
         return true;
   }
   ab_publish();
   return true;
}

bool menu_abend_action(enum menu_action action)
{
   const abend_t *e = abend_get();
   if (ab_v.page == AB_OFF)
      return false;
   if (ab_v.page == AB_SETUP)
      return ab_setup_action(action);
   if (e->phase == ABEND_PLAY && !abend_running())
      return true; /* on its way */
   if (ab_v.page == AB_PAUSE)
   {
      /* on, leave the round out, stop for today */
      switch (action)
      {
         case MENU_ACTION_UP:
            if (ab_v.focus > 0)
               ab_v.focus--;
            break;
         case MENU_ACTION_DOWN:
            if (ab_v.focus < 2)
               ab_v.focus++;
            break;
         case MENU_ACTION_CANCEL:
            if (e->phase != ABEND_PLAY) /* from the card */
            {
               ab_v.asked = false;
               ab_v.page = AB_GAME;
               break;
            }
            ab_v.page = AB_OFF;
            ab_publish();
            ab_world(false);
            command_event(CMD_EVENT_RESUME, NULL);
            return true;
         case MENU_ACTION_OK:
            if (ab_v.focus == 2)
            {
               ab_leave(true);
               return true;
            }
            if (ab_v.focus == 1)
            {
               abend_skip();
               ab_v.asked    = false;
               ab_v.page     = AB_GAME;
               ab_phase_seen = -1;
               break;
            }
            if (e->phase != ABEND_PLAY)
            {
               ab_v.asked = false;
               ab_v.page  = AB_GAME;
               break;
            }
            ab_v.page = AB_OFF;
            ab_publish();
            ab_world(false);
            command_event(CMD_EVENT_RESUME, NULL);
            return true;
         default:
            return true;
      }
      ab_publish();
      return true;
   }
   if (action == MENU_ACTION_CANCEL)
   {
      if (e->phase == ABEND_FINAL)
      {
         ab_leave(false);
         return true;
      }
      ab_v.page  = AB_PAUSE;
      ab_v.asked = true;
      ab_v.focus = 0;
   }
   else if (action == MENU_ACTION_OK)
   {
      if (e->phase == ABEND_CARD)
         ab_start_turn();
      else if (e->phase == ABEND_STAND)
         abend_next();
      else if (e->phase == ABEND_FINAL)
      {
         ab_leave(false);
         return true;
      }
   }
   else if (action == MENU_ACTION_SEARCH)
   {
      if (e->phase == ABEND_CARD)
      {
         /* the card stays as it is, only the joker is new */
         if (abend_joker())
            ab_publish();
         return true;
      }
      if (e->phase != ABEND_FINAL || !abend_again())
         return true;
   }
   else
      return true;
   ab_phase_seen = -1;
   ab_publish();
   return true;
}

/* ---- drawing ---- */

#define AB_WHITE  0xFFFFFF
#define AB_GREY   0xB9B4C8
#define AB_LILAC  0xD9C9FF
#define AB_ACCENT 0xC3AEF0
#define AB_GOLD   0xFFD34D
#define AB_PANEL  0x120D22

static void ab_box(const menu_retrorama_view_t *v, int x, int y, int w, int h, bool on)
{
   float s = rr_s(v);
   rr_quad(v, x, y, w, h, on ? 0x2A2148 : AB_PANEL, on ? 0.94f : 0.84f);
   if (on)
      rr_edge(v, x, y, w, h, (int)(4 * s), AB_ACCENT, 1.0f);
}

/* Cut to the width, the last letters become dots */
static void ab_fit(const menu_retrorama_view_t *v, const font_data_impl_t *f, const char *in, char *s, size_t len, int w)
{
   size_t n;
   strlcpy(s, in, len);
   n = strlen(s);
   while (n > 3 && rr_width(f, s) > w)
   {
      do n--; while (n > 0 && ((unsigned char)s[n] & 0xC0) == 0x80);
      strlcpy(s + n, "…", len - n);
   }
}

static void ab_draw_setup(const menu_retrorama_view_t *v, const ab_view_t *p)
{
   const char *hint[8];
   char b[128];
   float s   = rr_s(v);
   int W     = (int)VIDEO_SCALE_W(v->video_dims), i, n = 0, chosen = 0;
   int all   = p->num + (p->num < AB_POOL ? 1 : 0);
   int shown = all < AB_SHOWN ? all : AB_SHOWN;
   int cw    = (int)(300 * s), ch = (int)(300 * s), gap = (int)(30 * s), top = (int)(262 * s);
   int first = p->sel < shown ? 0 : p->sel - shown + 1;
   int x     = (W - shown * cw - (shown - 1) * gap) / 2;

   for (i = 0; i < p->num; i++)
      chosen += p->in[i] ? 1 : 0;
   rr_text(v, v->font_title, "Wer spielt heute mit?", W / 2, (int)(196 * s), AB_WHITE, 1.0f, 1);
   for (i = first; i < first + shown; i++, x += cw + gap)
   {
      int mid = x + cw / 2, a = (int)(170 * s);
      ab_box(v, x, top, cw, ch, p->row == AB_WHO && i == p->sel);
      if (i == p->num)
      {
         int t = (int)(6 * s), l = (int)(80 * s);
         rr_quad(v, mid - l / 2, top + (int)(104 * s), l, t, 0x9F8FD0, 1.0f);
         rr_quad(v, mid - t / 2, top + (int)(104 * s) - (l - t) / 2, t, l, 0x9F8FD0, 1.0f);
         rr_text(v, v->font_text, "Gast dazu", mid, top + (int)(196 * s), AB_WHITE, 1.0f, 1);
         continue;
      }
      rr_avatar(v, p->p[i].avatar, p->p[i].level, mid - a / 2, top + (int)(14 * s), a, p->in[i] ? 1.0f : 0.3f);
      ab_fit(v, v->font_text, p->p[i].name, b, sizeof(b), cw - (int)(24 * s));
      rr_text(v, v->font_text, b, mid, top + (int)(188 * s), AB_WHITE, p->in[i] ? 1.0f : 0.45f, 1);
      if (!p->in[i])
         strlcpy(b, "schaut zu", sizeof(b));
      else if (p->p[i].won)
         snprintf(b, sizeof(b), "dabei · %u %s", p->p[i].won, p->p[i].won == 1 ? "Abend gewonnen" : "Abende gewonnen");
      else
         strlcpy(b, "dabei", sizeof(b));
      rr_text(v, v->font_small, b, mid, top + (int)(188 * s) + v->font_text->line_height + (int)(6 * s),
            p->in[i] ? 0x9BE8A8 : AB_GREY, 1.0f, 1);
   }
   {
      int w = (int)(1100 * s), h = (int)((ab_choice(p) ? 74 : 86) * s), y = (int)(592 * s), left = (W - w) / 2, k;
      int step = h + (int)((ab_choice(p) ? 12 : 18) * s);
      int ty = (h - v->font_text->line_height) / 2;
      for (k = ab_choice(p) ? AB_WHAT : AB_LONG; k <= AB_PADS; k++, y += step)
      {
         bool l, r;
         ab_box(v, left, y, w, h, p->row == k);
         rr_text(v, v->font_text, k == AB_WHAT ? "Was wird gespielt?" : k == AB_LONG ? "Wie lange?"
               : p->group == ABEND_BOSSES ? "Boss-Modus" : "Controller", left + (int)(32 * s), y + ty, AB_LILAC, 1.0f, 0);
         if (k == AB_WHAT)
         {
            strlcpy(b, ab_group_name[p->group], sizeof(b));
            l = ab_group_next(p, -1) != p->group;
            r = ab_group_next(p, 1) != p->group;
         }
         else if (k == AB_LONG)
         {
            unsigned want = (unsigned)ab_length[p->length], have = p->rounds[p->group ? p->group : p->pads && chosen > 1 ? ABEND_GROUPS : 0];
            snprintf(b, sizeof(b), "%s · %u Runden", ab_length_name[p->length], want < have ? want : have);
            l = p->length > 0;
            r = p->length < (int)ARRAY_SIZE(ab_length) - 1;
         }
         else if (p->group == ABEND_BOSSES)
         {
            l = ab_twist_next(p->twist, -1) != p->twist;
            r = ab_twist_next(p->twist, 1) != p->twist;
            strlcpy(b, abend_twist_name(p->twist), sizeof(b));
         }
         else
         {
            l = !p->group && p->pads > 0;
            r = !p->group && p->pads == 0;
            strlcpy(b, p->group ? "Einer, jeder kämpft für sich" : chosen == 1 ? "Einer, allein gibt es keine Duelle"
                  : p->pads ? "Zwei, auch Duelle gegeneinander" : "Einer, reihum weitergeben", sizeof(b));
         }
         rr_text(v, v->font_text, b, left + w - (int)(72 * s), y + ty, AB_WHITE, 1.0f, 2);
         if (p->row == k)
         {
            rr_text(v, v->font_text, "‹", left + w - (int)(92 * s) - rr_width(v->font_text, b), y + ty, AB_ACCENT, l ? 1.0f : 0.25f, 2);
            rr_text(v, v->font_text, "›", left + w - (int)(52 * s), y + ty, AB_ACCENT, r ? 1.0f : 0.25f, 0);
         }
      }
      w = (int)(620 * s);
      rr_quad(v, (W - w) / 2, y + (int)(10 * s), w, h, chosen ? 0x6D4FC4 : 0x3A3350, 1.0f);
      if (p->row == AB_GO)
         rr_edge(v, (W - w) / 2, y + (int)(10 * s), w, h, (int)(4 * s), AB_WHITE, 1.0f);
      if (chosen > 1)
         snprintf(b, sizeof(b), "Los geht's zu %s!", chosen == 2 ? "zweit" : chosen == 3 ? "dritt" : chosen == 4 ? "viert"
               : chosen == 5 ? "fünft" : chosen == 6 ? "sechst" : chosen == 7 ? "siebt" : "acht");
      else
         strlcpy(b, chosen ? "Allein gegen die Bestmarken" : "Es fehlt noch jemand", sizeof(b));
      rr_text(v, v->font_text, b, W / 2, y + (int)(10 * s) + ty, AB_WHITE, 1.0f, 1);
   }
   hint[n++] = "A";
   hint[n++] = p->row == AB_GO ? "Los geht's" : p->row != AB_WHO ? "Ändern" : p->sel == p->num ? "Dazu" : p->in[p->sel] ? "Schaut zu" : "Spielt mit";
   if (p->old)
   {
      hint[n++] = "Y";
      hint[n++] = "Letzten Abend fortsetzen";
   }
   hint[n++] = "B";
   hint[n++] = "Zurück";
   rr_foot(v, hint, n / 2);
}

/* Everybody with points, the best first */
static int ab_order(const abend_t *e, int *o)
{
   int i, k;
   for (i = 0; i < e->num_players; i++)
   {
      for (k = i; k > 0 && e->p[o[k - 1]].points < e->p[i].points; k--)
         o[k] = o[k - 1];
      o[k] = i;
   }
   return e->num_players;
}

/* How it stands, small, on the right */
static void ab_draw_table(const menu_retrorama_view_t *v, const abend_t *e, int x, int y, int w)
{
   char b[80];
   float s = rr_s(v);
   int o[ABEND_PLAYERS], i, n = ab_order(e, o), h = (int)(78 * s);
   rr_text(v, v->font_small, "GESAMTSTAND", x, y, AB_LILAC, 1.0f, 0);
   y += v->font_small->line_height + (int)(12 * s);
   for (i = 0; i < n; i++, y += h + (int)(8 * s))
   {
      const abend_player_t *q = &e->p[o[i]];
      rr_quad(v, x, y, w, h, AB_PANEL, 0.84f);
      rr_avatar(v, q->avatar, q->level, x + (int)(6 * s), y + (int)(3 * s), h - (int)(6 * s), 1.0f);
      ab_fit(v, v->font_text, q->name, b, sizeof(b), w - (int)(210 * s));
      rr_text(v, v->font_text, b, x + h + (int)(16 * s), y + (h - v->font_text->line_height) / 2, AB_WHITE, 1.0f, 0);
      snprintf(b, sizeof(b), "%u", q->points);
      rr_text(v, v->font_text, b, x + w - (int)(24 * s), y + (h - v->font_text->line_height) / 2, i ? AB_WHITE : AB_GOLD, 1.0f, 2);
   }
}

static void ab_draw_card(const menu_retrorama_view_t *v, const ab_view_t *p)
{
   const char *hint[6];
   int hints              = 0;
   const abend_t *e       = &p->e;
   const abend_round_t *r = &e->round;
   const abend_player_t *a = &e->p[e->who[e->turn][0]];
   const abend_player_t *z = e->who[e->turn][1] >= 0 ? &e->p[e->who[e->turn][1]] : NULL;
   char b[256], res[64];
   float s = rr_s(v);
   int x = (int)(70 * s), y = (int)(140 * s), w = (int)(1180 * s), k = (int)(230 * s);

   /* the round */
   rr_quad(v, x, y, w, (int)(310 * s), AB_PANEL, 0.86f);
   rr_pic(v, r->badge, x + (int)(40 * s), y + (int)(40 * s), k, 1.0f);
   {
      int tx = x + k + (int)(84 * s), ty = y + (int)(40 * s), tw = w - k - (int)(110 * s);
      snprintf(b, sizeof(b), "%s · %u Sekunden", p->title, r->seconds);
      rr_text(v, v->font_small, b, tx, ty, AB_LILAC, 1.0f, 0);
      ty += v->font_small->line_height + (int)(14 * s);
      ab_fit(v, v->font_title, r->name, b, sizeof(b), tw);
      rr_text(v, v->font_title, b, tx, ty, AB_WHITE, 1.0f, 0);
      ty += v->font_title->line_height + (int)(18 * s);
      rr_text(v, rr_width(v->font_text, r->rule) > tw ? v->font_small : v->font_text, r->rule, tx, ty, AB_WHITE, 0.9f, 0);
      ty += v->font_text->line_height + (int)(10 * s);
      rr_text(v, v->font_small, r->kind == ABEND_DUEL ? "Duell: beide zugleich, jeder mit einem Controller"
            : r->group == ABEND_LEAGUE ? "Liegt dein Team am Boden, geht es von vorn los. Die Uhr läuft weiter"
            : (e->twists & (1u << ABEND_ONCE)) ? "Du hast nur diesen einen Versuch"
            : "Die Uhr läuft immer weiter, auch wenn du stirbst", tx, ty, AB_GREY, 1.0f, 0);
      if (r->kind != ABEND_DUEL)
      {
         if (e->best)
         {
            abend_player_t m;
            memset(&m, 0, sizeof(m));
            m.value   = e->best_value;
            m.reached = true;
            abend_result(res, sizeof(res), r, &m);
            snprintf(b, sizeof(b), "Bestmarke: %s von %s", res, e->best_name);
         }
         else
            strlcpy(b, "Hier gibt es noch keine Bestmarke", sizeof(b));
         ty += v->font_small->line_height + (int)(8 * s);
         rr_text(v, v->font_small, b, tx, ty, AB_GOLD, 1.0f, 0);
      }
   }
   y += (int)(340 * s);
   /* what is not as it should be, one or two */
   if (e->twists)
   {
      int i, n = 0, all = 0, th = (int)(96 * s), ty;
      for (i = 0; i < ABEND_TWISTS; i++)
         all += (e->twists >> i) & 1;
      y -= (int)(14 * s);
      rr_quad(v, x, y, w, th, 0xC2347A, 0.95f);
      for (i = 0; i < ABEND_TWISTS; i++)
         if ((e->twists >> i) & 1)
         {
            int tx = x + (int)(40 * s) + n++ * (w / 2), tw = (all > 1 ? w / 2 : w) - (int)(60 * s);
            ty     = y + (th - v->font_text->line_height - v->font_small->line_height) / 2;
            rr_text(v, v->font_text, abend_twist_name(i), tx, ty, AB_WHITE, 1.0f, 0);
            ab_fit(v, v->font_small, abend_twist_rule(i), b, sizeof(b), tw);
            rr_text(v, v->font_small, b, tx, ty + v->font_text->line_height, 0xFFE3F0, 1.0f, 0);
         }
      y += th + (int)(14 * s);
   }
   /* whose turn it is */
   rr_quad(v, x, y, w, (int)(400 * s), 0x2A2148, 0.92f);
   if (!z)
   {
      int as = (int)(300 * s);
      rr_avatar(v, a->avatar, a->level, x + (int)(40 * s), y + (int)(50 * s), as, 1.0f);
      ab_fit(v, v->font_title, a->name, b, sizeof(b) - 20, w - as - (int)(320 * s));
      strlcat(b, ", du bist dran!", sizeof(b));
      rr_text(v, v->font_title, b, x + as + (int)(84 * s), y + (int)(120 * s), AB_WHITE, 1.0f, 0);
      strlcpy(b, e->turn ? "Nimm dir den Controller." : "Du fängst an.", sizeof(b));
      if (e->turn + 1 < e->num_turns)
      {
         strlcat(b, " Danach: ", sizeof(b));
         strlcat(b, e->p[e->who[e->turn + 1][0]].name, sizeof(b));
      }
      if (e->num_players == 1)
         strlcpy(b, "Neue Bestmarke 5 Punkte, knapp dran 3, sonst 1.", sizeof(b));
      rr_text(v, v->font_text, b, x + as + (int)(84 * s), y + (int)(136 * s) + v->font_title->line_height, AB_LILAC, 1.0f, 0);
      if (a->joker)
      {
         int jx = x + as + (int)(84 * s), jy = y + (int)(270 * s), jh = v->font_text->line_height + (int)(28 * s);
         strlcpy(b, "Joker! Diese Runde zählt für dich doppelt", sizeof(b));
         rr_quad(v, jx, jy, rr_width(v->font_text, b) + (int)(48 * s), jh, AB_GOLD, 1.0f);
         rr_text(v, v->font_text, b, jx + (int)(24 * s), jy + (int)(14 * s), 0x1A1330, 1.0f, 0);
      }
      else if (abend_joker_possible(e))
         rr_text(v, v->font_small, "Dein Joker ist noch da: einmal am Abend zählt eine Runde doppelt",
               x + as + (int)(84 * s), y + (int)(290 * s), AB_GREY, 1.0f, 0);
   }
   else
   {
      int as = (int)(230 * s), i;
      for (i = 0; i < 2; i++)
      {
         const abend_player_t *q = i ? z : a;
         int mid = x + w * (i ? 3 : 1) / 4;
         rr_avatar(v, q->avatar, q->level, mid - as / 2, y + (int)(22 * s), as, 1.0f);
         ab_fit(v, v->font_title, q->name, b, sizeof(b), w / 2 - (int)(80 * s));
         rr_text(v, v->font_title, b, mid, y + (int)(262 * s), AB_WHITE, 1.0f, 1);
         rr_text(v, v->font_small, i ? "Controller 2" : "Controller 1", mid,
               y + (int)(268 * s) + v->font_title->line_height, AB_LILAC, 1.0f, 1);
      }
      rr_text(v, v->font_title, "gegen", x + w / 2, y + (int)(130 * s), AB_ACCENT, 1.0f, 1);
   }
   /* what has just happened */
   *b = '\0';
   if (e->failed)
      strlcpy(b, "Das Spiel ist nicht gestartet. A versucht es noch einmal.", sizeof(b));
   else if (e->broken)
      strlcpy(b, "Der Versuch wurde abgebrochen und zählt nicht.", sizeof(b));
   else if (e->done && e->turn > 0)
   {
      const signed char *who = e->who[e->turn - 1];
      if (r->kind == ABEND_DUEL)
      {
         if (e->winner[e->turn - 1] == 2)
            strlcpy(b, "Unentschieden!", sizeof(b));
         else
            snprintf(b, sizeof(b), "%s hat das Duell gewonnen!", e->p[who[e->winner[e->turn - 1] == 1 ? 1 : 0]].name);
      }
      else
      {
         abend_result(res, sizeof(res), r, &e->p[who[0]]);
         snprintf(b, sizeof(b), "%s: %s", e->p[who[0]].name, res);
      }
   }
   ab_draw_table(v, e, (int)(1310 * s), (int)(140 * s), (int)(540 * s));
   hint[hints++] = "A";
   hint[hints++] = "Ich bin bereit";
   if (abend_joker_possible(e))
   {
      hint[hints++] = "Y";
      hint[hints++] = a->joker ? "Joker zurück" : "Joker setzen";
   }
   hint[hints++] = "B";
   hint[hints++] = "Pause";
   rr_foot(v, hint, hints / 2);
   if (*b)
      rr_text(v, v->font_text, b, x, (int)VIDEO_SCALE_H(v->video_dims) - (int)(82 * s)
            + ((int)(82 * s) - v->font_text->line_height) / 2, AB_GOLD, 1.0f, 0);
}

static void ab_draw_stand(const menu_retrorama_view_t *v, const ab_view_t *p)
{
   static const char * const hint[]  = {"A", "Nächste Runde", "B", "Pause"};
   static const char * const hint2[] = {"A", "Zur Siegerehrung", "B", "Pause"};
   const abend_t *e       = &p->e;
   const abend_round_t *r = &e->round;
   char b[160];
   float s = rr_s(v);
   int o[ABEND_PLAYERS], i, k, n = e->num_players;
   int x = (int)(70 * s), y = (int)(120 * s), w = (int)(1180 * s), h = (int)(86 * s);

   /* by the points of this round, then by what was reached */
   for (i = 0; i < n; i++)
   {
      for (k = i; k > 0; k--)
      {
         const abend_player_t *l = &e->p[o[k - 1]], *q = &e->p[i];
         if (l->got >= q->got)
            break;
         o[k] = o[k - 1];
      }
      o[k] = i;
   }
   rr_pic(v, r->badge, x, y, (int)(110 * s), 1.0f);
   rr_text(v, v->font_title, r->name, x + (int)(136 * s), y + (int)(4 * s), AB_WHITE, 1.0f, 0);
   rr_text(v, v->font_small, p->title, x + (int)(136 * s), y + (int)(8 * s) + v->font_title->line_height, AB_LILAC, 1.0f, 0);
   y += (int)(136 * s);
   for (i = 0; i < n; i++, y += h + (int)(8 * s))
   {
      const abend_player_t *q = &e->p[o[i]];
      int ty = y + (h - v->font_text->line_height) / 2;
      rr_quad(v, x, y, w, h, i || !q->got ? AB_PANEL : 0x4A3A12, i || !q->got ? 0.84f : 0.94f);
      rr_avatar(v, q->avatar, q->level, x + (int)(14 * s), y + (int)(3 * s), h - (int)(6 * s), 1.0f);
      ab_fit(v, v->font_text, q->name, b, sizeof(b), (int)(400 * s));
      rr_text(v, v->font_text, b, x + (int)(122 * s), ty, AB_WHITE, 1.0f, 0);
      if (r->kind == ABEND_DUEL)
      {
         int won = 0, lost = 0, draw = 0, t;
         for (t = 0; t < e->num_turns; t++)
            for (k = 0; k < 2; k++)
               if (e->who[t][k] == o[i])
               {
                  if (e->winner[t] == 2)
                     draw++;
                  else if (e->winner[t] == k)
                     won++;
                  else
                     lost++;
               }
         if (won + lost + draw < 2)
            strlcpy(b, won ? "gewonnen" : lost ? "verloren" : "unentschieden", sizeof(b));
         else
            snprintf(b, sizeof(b), "%d von 2 gewonnen", won);
      }
      else
         abend_result(b, sizeof(b), r, q);
      rr_text(v, v->font_text, b, x + (int)(900 * s), ty, q->record ? AB_GOLD : AB_WHITE, 1.0f, 2);
      if (q->record || q->joker)
         rr_text(v, v->font_small, q->record && q->joker ? "Joker, Rekord" : q->record ? "Bestmarke!" : "Joker",
               x + (int)(916 * s), y + (h - v->font_small->line_height) / 2, AB_GOLD, 1.0f, 0);
      snprintf(b, sizeof(b), "+%u", q->got);
      rr_text(v, v->font_text, b, x + w - (int)(40 * s), ty, q->got ? AB_GOLD : AB_GREY, 1.0f, 2);
   }
   ab_draw_table(v, e, (int)(1310 * s), (int)(140 * s), (int)(540 * s));
   rr_foot(v, e->at + 1 < e->num_rounds ? hint : hint2, 2);
}

static void ab_draw_final(const menu_retrorama_view_t *v, const ab_view_t *p)
{
   static const char * const hint[] = {"A", "Fertig", "Y", "Revanche"};
   static const char * const hint1[] = {"A", "Fertig", "Y", "Noch einmal"};
   static const uint32_t step[]     = {0xFFD34D, 0xC9CED8, 0xD08B52};
   const abend_t *e = &p->e;
   char b[200];
   float s = rr_s(v);
   int W   = (int)VIDEO_SCALE_W(v->video_dims);
   int o[ABEND_PLAYERS], i, n = ab_order(e, o), first = 0;
   int bw  = (int)(380 * s), foot = (int)((n > 3 ? 850 : 960) * s);

   *b = '\0';
   for (i = 0; i < n; i++)
      if (e->p[o[i]].place == 1)
      {
         if (first++)
            strlcat(b, " und ", sizeof(b));
         strlcat(b, e->p[o[i]].name, sizeof(b));
      }
   if (n == 1)
      snprintf(b, sizeof(b), "Geschafft, %s!", e->p[0].name);
   else
      strlcat(b, first > 1 ? " gewinnen den Abend!" : " gewinnt den Abend!", sizeof(b));
   rr_text(v, v->font_title, b, W / 2, (int)(196 * s), AB_GOLD, 1.0f, 1);
   for (i = 0; i < n && i < 3; i++)
   {
      const abend_player_t *q = &e->p[o[i]];
      int place = (int)q->place > 3 ? 3 : (int)q->place;
      int mid   = W / 2 + (i == 0 ? 0 : i == 1 ? -1 : 1) * (bw + (int)(20 * s));
      int h     = (int)((place == 1 ? 240 : place == 2 ? 175 : 130) * s), a = (int)((place == 1 ? 240 : 190) * s);
      rr_quad(v, mid - bw / 2, foot - h, bw, h, step[place - 1], 0.9f);
      snprintf(b, sizeof(b), "%d", place);
      rr_text(v, v->font_title, b, mid, foot - h + (int)(14 * s), 0x1A1330, 1.0f, 1);
      snprintf(b, sizeof(b), "%u Punkte", q->points);
      rr_text(v, v->font_text, b, mid, foot - h + (int)(18 * s) + v->font_title->line_height, 0x1A1330, 1.0f, 1);
      ab_fit(v, v->font_title, q->name, b, sizeof(b), bw);
      rr_text(v, v->font_title, b, mid, foot - h - v->font_title->line_height - (int)(10 * s), AB_WHITE, 1.0f, 1);
      rr_avatar(v, q->avatar, q->level, mid - a / 2, foot - h - v->font_title->line_height - (int)(16 * s) - a, a, 1.0f);
      if (place == 1)
         rr_pic(v, "pokal", mid + a / 2 - (int)(50 * s), foot - h - v->font_title->line_height - (int)(16 * s) - a, (int)(100 * s), 1.0f);
   }
   if (n > 3)
   {
      int w = (int)(330 * s), x = (W - (n - 3) * w - (n - 4) * (int)(16 * s)) / 2, y = (int)(868 * s), h = (int)(110 * s);
      for (; i < n; i++, x += w + (int)(16 * s))
      {
         const abend_player_t *q = &e->p[o[i]];
         rr_quad(v, x, y, w, h, AB_PANEL, 0.84f);
         rr_avatar(v, q->avatar, q->level, x + (int)(8 * s), y + (int)(10 * s), h - (int)(20 * s), 1.0f);
         ab_fit(v, v->font_text, q->name, b, sizeof(b), w - h - (int)(20 * s));
         rr_text(v, v->font_text, b, x + h, y + (int)(16 * s), AB_WHITE, 1.0f, 0);
         snprintf(b, sizeof(b), "%u. Platz · %u Punkte", q->place, q->points);
         rr_text(v, v->font_small, b, x + h, y + (int)(20 * s) + v->font_text->line_height, AB_GREY, 1.0f, 0);
      }
   }
   if (e->records)
   {
      snprintf(b, sizeof(b), "%u neue %s an diesem Abend", e->records, e->records == 1 ? "Bestmarke" : "Bestmarken");
      rr_text(v, v->font_text, b, W / 2, (int)(206 * s) + v->font_title->line_height, AB_WHITE, 1.0f, 1);
   }
   rr_foot(v, n == 1 ? hint1 : hint, 2);
}

static void ab_draw_pause(const menu_retrorama_view_t *v, const ab_view_t *p)
{
   static const char * const row[]  = {"Weiter", "Diese Runde auslassen", "Aufhören für heute"};
   static const char * const text[] = {"Es geht genau da weiter.", "Niemand bekommt Punkte, gleich kommt das nächste Spiel.",
      "Der Stand bleibt bis morgen, mit Y geht es dann weiter."};
   static const char * const hint[] = {"A", "Auswählen", "B", "Weiter"};
   float s = rr_s(v);
   int i, x = (int)(70 * s), y = (int)(250 * s), w = (int)(1180 * s), h = (int)(130 * s);
   rr_text(v, v->font_title, "Kurze Pause", x, (int)(150 * s), AB_WHITE, 1.0f, 0);
   for (i = 0; i < 3; i++, y += h + (int)(20 * s))
   {
      ab_box(v, x, y, w, h, i == p->focus);
      rr_text(v, v->font_text, row[i], x + (int)(36 * s), y + (int)(26 * s), AB_WHITE, 1.0f, 0);
      rr_text(v, v->font_small, text[i], x + (int)(36 * s), y + (int)(32 * s) + v->font_text->line_height, AB_GREY, 1.0f, 0);
   }
   ab_draw_table(v, &p->e, (int)(1310 * s), (int)(140 * s), (int)(540 * s));
   rr_foot(v, hint, 2);
}

bool menu_abend_drawn(void) { return ab_slot[retro_atomic_load_acquire_int(&ab_front)].page != AB_OFF; }

/* It rains paper on the winner */
static void ab_confetti(const menu_retrorama_view_t *v, float t)
{
   static const uint32_t rgb[] = {0xFFD34D, 0xFF5E7E, 0x5AD1FF, 0x9BE8A8, 0xC3AEF0, 0xFF9B4A};
   float s = rr_s(v), W = (float)VIDEO_SCALE_W(v->video_dims), H = (float)VIDEO_SCALE_H(v->video_dims);
   int i;
   for (i = 0; i < 90; i++)
   {
      float a = (float)((i * 7919) % 997) / 997.0f, b = (float)((i * 104729) % 991) / 991.0f;
      float y = (t * (0.13f + 0.10f * b) - a) * H, w = (10.0f + 10.0f * b) * s;
      float x = a * W + sinf(t * (1.0f + b) + (float)i) * 34.0f * s;
      y      -= floorf(y / (H * 1.1f)) * H * 1.1f * (y > 0.0f ? 1.0f : 0.0f);
      if (y < 0.0f)
         continue;
      rr_quad(v, (int)(b * W * 0.5f + x * 0.5f), (int)y, (int)(w * (0.35f + 0.65f * fabsf(sinf(t * 3.0f + (float)i)))),
            (int)(w * 0.7f), rgb[i % ARRAY_SIZE(rgb)], 0.9f);
   }
}

bool menu_abend_draw(const menu_retrorama_view_t *v)
{
   static ab_view_t p; /* the drawing thread's copy */
   char b[96];
   float s = rr_s(v);
   int W   = (int)VIDEO_SCALE_W(v->video_dims), H = (int)VIDEO_SCALE_H(v->video_dims);
   if (ab_slot[retro_atomic_load_acquire_int(&ab_front)].page == AB_OFF || W < 640)
      return false;
   p = ab_slot[retro_atomic_load_acquire_int(&ab_front)];
   {
      menu_game_info_view_t g;
      float in = 0.0f, t = (float)((cpu_features_get_time_usec() - ab_since) / 1000) / 1000.0f;
      memset(&g, 0, sizeof(g));
      g.p_disp     = v->p_disp;
      g.userdata   = v->userdata;
      g.video_dims = v->video_dims;
      g.matrix     = v->mymat;
      g.alpha      = 1.0f;
      if (p.page == AB_SETUP || (p.page == AB_GAME && p.e.phase == ABEND_FINAL))
      {
         if (!menu_title_draw(&g, &in))
            rr_quad(v, 0, 0, W, H, 0x130F20, 1.0f);
         if (p.page == AB_SETUP)
            ab_draw_setup(v, &p);
         else
         {
            ab_draw_final(v, &p);
            ab_confetti(v, t);
         }
         return true;
      }
      if (menu_dress_backdrop(&g, 1.0f))
      {
         rr_quad(v, 0, 0, W, H, 0x0A0716, 0.35f);
         menu_dress_runner(&g, t - 0.4f, 6.0f, 82.0f, 1.0f);
      }
      else
         rr_quad(v, 0, 0, W, H, 0x130F20, 1.0f);
   }
   rr_quad(v, 0, 0, W, (int)(92 * s), 0x231A3B, 1.0f);
   rr_text(v, v->font_title, p.e.group ? ab_group_name[p.e.group] : "Spieleabend", (int)(40 * s), ((int)(92 * s) - v->font_title->line_height) / 2, AB_WHITE, 1.0f, 0);
   {
      bool last = p.e.num_rounds > 2 && p.e.at == p.e.num_rounds - 1;
      if (last)
         strlcpy(b, "Finale: Alles zählt doppelt!", sizeof(b));
      else
         snprintf(b, sizeof(b), "Runde %d von %d", p.e.at + 1, p.e.num_rounds);
      rr_text(v, v->font_text, b, W - (int)(56 * s), ((int)(92 * s) - v->font_text->line_height) / 2, last ? AB_GOLD : 0xE8DEFF, 1.0f, 2);
   }
   if (p.page == AB_PAUSE)
      ab_draw_pause(v, &p);
   else if (p.e.phase == ABEND_STAND)
      ab_draw_stand(v, &p);
   else
      ab_draw_card(v, &p);
   return true;
}
