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
#include <streams/file_stream.h>
#include <string/stdstring.h>

#include "menu_system_style.h"
#include "../configuration.h"

#define MENU_SYSTEM_STYLE_MAX 96

static menu_system_style_t menu_system_styles[MENU_SYSTEM_STYLE_MAX];
static unsigned menu_system_styles_num = 0;
static bool menu_system_styles_loaded  = false;

bool menu_system_style_active(void)
{
   settings_t *settings = config_get_ptr();
   return settings
      && string_is_equal(settings->arrays.menu_driver, "ozone")
      && string_is_equal(settings->arrays.menu_ozone_color_theme,
            MENU_SYSTEM_STYLE_THEME);
}

void menu_system_style_path(char *s, size_t len, const char *file)
{
   char dir[PATH_MAX_LENGTH];
   char sub[PATH_MAX_LENGTH];
   settings_t *settings = config_get_ptr();
   fill_pathname_join_special(dir, settings->paths.directory_assets,
         "ozone", sizeof(dir));
   fill_pathname_join_special(sub, dir, "kino", sizeof(sub));
   fill_pathname_join_special(s, sub, file, len);
}

static char *menu_system_style_field(char **line)
{
   char *start = *line;
   char *tab   = start ? strchr(start, '\t') : NULL;
   if (tab)
   {
      *tab  = '\0';
      *line = tab + 1;
   }
   else
      *line = NULL;
   return start;
}

void menu_system_style_load(void)
{
   char path[PATH_MAX_LENGTH];
   void *buf   = NULL;
   int64_t len = 0;
   char *line  = NULL;

   if (menu_system_styles_loaded)
      return;
   menu_system_style_path(path, sizeof(path), "systems.tsv");
   if (!path_is_valid(path) || !filestream_read_file(path, &buf, &len))
      return;
   menu_system_styles_loaded = true;
   line                      = (char*)buf; /* NUL-terminated by the reader */

   while (line && *line && menu_system_styles_num < MENU_SYSTEM_STYLE_MAX)
   {
      menu_system_style_t *st = &menu_system_styles[menu_system_styles_num];
      char *next              = strchr(line, '\n');
      char *rest              = line;
      char *f[5];
      unsigned i;
      unsigned long rgb;

      if (next)
      {
         if (next > line && next[-1] == '\r')
            next[-1] = '\0';
         *next++     = '\0';
      }
      if (*line != '#')
      {
         for (i = 0; i < 5; i++)
            f[i] = menu_system_style_field(&rest);
         if (f[0] && *f[0] && f[4])
         {
            strlcpy(st->playlist, f[0], sizeof(st->playlist));
            strlcpy(st->name,     f[1], sizeof(st->name));
            strlcpy(st->art,      f[3], sizeof(st->art));
            rgb          = strtoul(f[2], NULL, 16);
            st->color[0] = (float)((rgb >> 16) & 0xFF) / 255.0f;
            st->color[1] = (float)((rgb >>  8) & 0xFF) / 255.0f;
            st->color[2] = (float)( rgb        & 0xFF) / 255.0f;
            st->order    = atoi(f[4]);
            menu_system_styles_num++;
         }
      }
      line = next;
   }
   free(buf);
}

const menu_system_style_t *menu_system_style_by_art(const char *art)
{
   unsigned i;
   for (i = 0; i < menu_system_styles_num; i++)
      if (*art && string_is_equal(menu_system_styles[i].art, art))
         return &menu_system_styles[i];
   return NULL;
}

const menu_system_style_t *menu_system_style_find(const char *playlist)
{
   char name[NAME_MAX_LENGTH];
   unsigned i;
   size_t _len;

   if (!playlist || !*playlist)
      return NULL;
   _len = strlcpy(name, path_basename_nocompression(playlist), sizeof(name));
   if (_len > 4 && _len < sizeof(name) && string_is_equal(name + _len - 4, ".lpl"))
      name[_len - 4] = '\0';
   for (i = 0; i < menu_system_styles_num; i++)
      if (string_is_equal(menu_system_styles[i].playlist, name))
         return &menu_system_styles[i];
   return NULL;
}
