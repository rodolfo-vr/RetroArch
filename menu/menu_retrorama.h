/*  RetroArch - A frontend for libretro.
 *
 *  RetroArch is free software: you can redistribute it and/or modify it under the terms
 *  of the GNU General Public License as published by the Free Software Found-
 *  ation, either version 3 of the License, or (at your option) any later version. */

#ifndef __MENU_RETRORAMA_H
#define __MENU_RETRORAMA_H

#include <boolean.h>
#include <retro_common_api.h>
#include <gfx/math/matrix_4x4.h>

#include "menu_driver.h"
#include "../gfx/font_driver.h"
#include "../gfx/gfx_display.h"

#include "../playlist.h"

RETRO_BEGIN_DECLS

/* Profiles ("who plays?", ranks) and what there is to reach in a game.
 * The main thread prepares, the thread that draws the menu copies and draws. */

typedef struct
{
   gfx_display_t *p_disp;
   void *userdata;
   math_matrix_4x4 *mymat;
   font_data_impl_t *font_title;
   font_data_impl_t *font_text;
   font_data_impl_t *font_small;
   unsigned video_dims;
} menu_retrorama_view_t;

/* Main thread, each frame the menu is up. */
void menu_retrorama_render(void);
/* Main thread. true: the page has used the action. on_main: the main menu is looked at. */
bool menu_retrorama_action(enum menu_action action, bool on_main);
/* Is a page of ours over the menu? */
bool menu_retrorama_active(void);
/* Drawing thread. The caller flushes the fonts afterwards. */
void menu_retrorama_draw(const menu_retrorama_view_t *v);
/* Drawing thread: who plays, at the right end of the header. */
void menu_retrorama_draw_chip(const menu_retrorama_view_t *v, int right, int y, int h);
void menu_retrorama_context_destroy(void);

/* ---- what menu_abend.c draws with ---- */

/* Main thread: a picture of retrorama/bilder is asked for; rr_tex_gone: they all went, once */
void rr_tex_want(const char *name);
bool rr_tex_gone(void);
/* Drawing thread. align: 0 left, 1 centre, 2 right */
float rr_s(const menu_retrorama_view_t *v);
void rr_quad(const menu_retrorama_view_t *v, int x, int y, int w, int h, uint32_t rgb, float a);
void rr_edge(const menu_retrorama_view_t *v, int x, int y, int w, int h, int t, uint32_t rgb, float a);
int  rr_width(const font_data_impl_t *f, const char *s);
void rr_text(const menu_retrorama_view_t *v, const font_data_impl_t *f,
      const char *s, int x, int y, uint32_t rgb, float a, int align);
void rr_pic(const menu_retrorama_view_t *v, const char *name, int x, int y, int size, float a);
void rr_avatar(const menu_retrorama_view_t *v, int avatar, int level, int x, int y, int size, float a);
void rr_foot(const menu_retrorama_view_t *v, const char * const *hint, int num);

/* Goals of a game: the band at the foot of the page about it. */
void menu_goals_select(const char *db_name, const char *stem, const char *path,
      const char *core_path, const char *label);
void menu_goals_reset(void);
bool menu_goals_available(void);
/* Drawing thread: there are mods of this game, the box on the right has a sign of its own. */
bool menu_goals_versions(void);
/* Main thread, before the page opens by "play": with mods the choice between them is under
 * the thumb at once, and one step back closes the page. */
void menu_goals_enter(void);
/* Drawing thread: how many mods, -1: this is one itself. */
int menu_goals_mods(void);
/* Main thread, for a new list: the number of mods of each of its first @max games. */
void menu_goals_mods_rows(playlist_t *list, uint8_t *num, size_t max);
/* spieler.tsv: how many can play it, 0: not in there, with the way they do */
#define RR_PLAYERS_MASK  0x3f
#define RR_PLAYERS_TURNS 0x40 /* one after the other */
#define RR_PLAYERS_CABLE 0x80 /* only from handheld to handheld: alone here */
/* Main thread: a game, and each of the first @max games of a new list. */
uint8_t menu_goals_players(const char *db_name, const char *path);
void menu_goals_players_rows(playlist_t *list, uint8_t *num, size_t max);
/* Drawing thread: the game of the page. */
uint8_t menu_goals_players_page(void);
/* The list of the console for a mod started from the page of its original, which is in
 * no list under this path. NULL: no such file. */
const char *menu_goals_mod_db(const char *path);
/* Main thread: the same for a game started from no list at all. */
void menu_goals_started(const char *path, const char *db_name);
bool menu_goals_action(enum menu_action action);
void menu_goals_draw(const menu_retrorama_view_t *v, float alpha, uint32_t accent);

RETRO_END_DECLS

#endif
