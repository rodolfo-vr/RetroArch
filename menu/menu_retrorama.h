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

/* Goals of a game: the band at the foot of the page about it. */
void menu_goals_select(const char *db_name, const char *stem, const char *path,
      const char *core_path, const char *label);
void menu_goals_reset(void);
bool menu_goals_available(void);
/* Drawing thread: there are mods of this game, the box on the right has a sign of its own. */
bool menu_goals_versions(void);
/* The list of the console for a mod started from the page of its original, which is in
 * no list under this path. NULL: no such file. */
const char *menu_goals_mod_db(const char *path);
bool menu_goals_action(enum menu_action action);
void menu_goals_draw(const menu_retrorama_view_t *v, float alpha, uint32_t accent);

RETRO_END_DECLS

#endif
