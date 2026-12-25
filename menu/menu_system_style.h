/*  RetroArch - A frontend for libretro.
 *
 *  Per-system look of the "kino" theme: for each playlist a shown name, a
 *  colour, a picture and a place in the sidebar, read once from
 *  assets/ozone/kino/systems.tsv.  Shared by Ozone and the loading screen. */
#ifndef __MENU_SYSTEM_STYLE_H
#define __MENU_SYSTEM_STYLE_H

#include <boolean.h>
#include <retro_common_api.h>

RETRO_BEGIN_DECLS

typedef struct menu_system_style
{
   char playlist[80];
   char name[64];
   char art[24];
   float color[3];
   int order;
} menu_system_style_t;

#define MENU_SYSTEM_STYLE_THEME "kino"
/* Night blue, for everything without a system */
#define MENU_SYSTEM_STYLE_DEFAULT_R 0.255f
#define MENU_SYSTEM_STYLE_DEFAULT_G 0.360f
#define MENU_SYSTEM_STYLE_DEFAULT_B 0.880f

/* The theme is chosen (and Ozone is the menu). Main thread. */
bool menu_system_style_active(void);
/* Read the table once. Main thread. */
void menu_system_style_load(void);
/* @playlist: a playlist's file name or path, with or without ".lpl".
 * NULL when the table has no such row. Main thread. */
const menu_system_style_t *menu_system_style_find(const char *playlist);
/* The first row with this picture. Main thread. */
const menu_system_style_t *menu_system_style_by_art(const char *art);
/* assets/ozone/kino/@file */
void menu_system_style_path(char *s, size_t len, const char *file);

RETRO_END_DECLS

#endif
