/*  RetroArch - A frontend for libretro.
 *
 *  RetroArch is free software: you can redistribute it and/or modify it under the terms
 *  of the GNU General Public License as published by the Free Software Found-
 *  ation, either version 3 of the License, or (at your option) any later version. */

#ifndef __MENU_GAME_INFO_H
#define __MENU_GAME_INFO_H

#include <boolean.h>
#include <retro_common_api.h>

#include "../gfx/font_driver.h"
#include "../gfx/gfx_display.h"
#include "../gfx/gfx_surface.h"
#include "../gfx/gfx_thumbnail.h"

RETRO_BEGIN_DECLS

/* The page about one game (theme "kino"): facts, two short texts, level, ratings.
 * Data: retrorama/info/<db_name>.idx and .txt next to the assets directory. */

typedef struct
{
   gfx_display_t *p_disp;
   void *userdata;
   unsigned video_dims;
   font_data_impl_t *font_big;     /* values */
   font_data_impl_t *font_text;    /* texts */
   font_data_impl_t *font_small;   /* captions */
   gfx_thumbnail_t *cover;
   gfx_thumbnail_t *title;
   const float *color;             /* the system's colour, rgb */
   math_matrix_4x4 *matrix;        /* unturned, NULL: the driver's own */
   int top;                        /* below the header */
   int bottom;                     /* above the footer */
   float alpha;
   bool band;                      /* the foot of the page belongs to the goals */
   bool sign;                      /* the goals bring the sign of the box on the right */
   bool foot;                      /* the foot of the page belongs to the dice, in one frame */
   bool bare;                      /* nothing but the world of the console */
   int mods;                       /* how many there are, -1: it is one itself, -2: not said */
   int players;                    /* how many can play at the same time, 0: no tag */
   int turns;                      /* 1: they take turns, 2: only with a cable, so alone here */
} menu_game_info_view_t;

/* Main thread. Reads the record of a game when it is not the one shown already. */
void menu_game_info_select(const char *db_name, const char *content_path);
/* Main thread. Forget everything, the files are read again. */
void menu_game_info_reset(void);
/* Main thread. The page comes in once more. */
void menu_game_info_again(void);
/* The name a game has in our files: that of its file, without extension. */
void menu_game_info_stem(char *s, size_t len, const char *path);
/* Main thread, each frame, page or not: frees what is no longer drawn. */
void menu_game_info_tick(void);
/* Main thread. Gives up a picture the drawing thread may still hold: it goes half a second later. */
void menu_game_info_retire(gfx_surface_t **slot);
/* The video driver goes: its textures go with it, at once. */
void menu_game_info_context_destroy(void);
/* Is there a record for the selected game? */
bool menu_game_info_available(void);
/* The thread that draws the menu. Texts are not flushed here. */
void menu_game_info_draw(const menu_game_info_view_t *v);
/* The band for the goals, after the page has been drawn with v->band: true when
 * the console's dress has put frames and signs there. Then only the count goes
 * behind the sign "ERFOLGE", @sign pixels wide, @accent is the colour of the
 * dress and @clock the seconds since the page came to this game. */
bool menu_game_info_band(int *sign, uint32_t *accent, float *clock);

/* The title, behind "who plays?". Main thread, each frame: is it up, and shall the
 * cards come at once (a key was pressed)? */
void menu_title_render(bool shown, bool hurry);
/* Main thread. Are the cards on the screen (or is there no title)? */
bool menu_title_cards(void);
/* Drawing thread. false: nothing to show yet. @cards: seconds since they came, below 0: not yet, 0: there is no title */
bool menu_title_draw(const menu_game_info_view_t *v, float *cards);

/* The dress of a console around a game that loads or rests. @art as in systems.tsv, @content its
 * file or NULL. Main thread; false: there is none for this system. */
bool menu_dress_load(const char *art, const char *content);
void menu_dress_free(void);
/* Drawing thread. Of the view only the display, the size and the matrix are used. false: not there (yet) */
bool menu_dress_backdrop(const menu_game_info_view_t *v, float alpha);
void menu_dress_runner(const menu_game_info_view_t *v, float t, float cross, float up, float alpha);
bool menu_dress_frame(const menu_game_info_view_t *v, float x, float y, float w, float h, float alpha);
uint32_t menu_dress_accent(void);

/* The menu over a game. Main thread, each frame: is it up over @content? Off frees everything. */
void menu_rest_render(bool on, const char *core, const char *content);
/* Main thread. The picture name of the console it runs on, "" when there is no such page. */
const char *menu_rest_art(void);
/* Drawing thread. */
bool menu_rest_ready(void);
/* The world, a frame around the list at @x .. @h, and @side: what stands beside it. */
void menu_rest_draw(const menu_game_info_view_t *v, float x, float y, float w, float h,
      bool side);

/* The tiles of that menu: main thread, are there any? Drawing thread: a symbol, a frame. */
bool menu_rest_tiles(void);
retro_time_t menu_rest_opened(void);
void menu_rest_icon(const menu_game_info_view_t *v, unsigned cell, float x, float y, float size);
void menu_rest_frame(const menu_game_info_view_t *v, float x, float y, float w, float h, float scale);

RETRO_END_DECLS

#endif
