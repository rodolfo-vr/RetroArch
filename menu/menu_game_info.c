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
#include <streams/file_stream.h>
#include <string/stdstring.h>

#include "menu_game_info.h"
#include "../configuration.h"

#define GI_LINES 8
#define GI_LINE  224
#define GI_LEVELS 5

typedef struct
{
   unsigned serial;      /* 0: no record */
   int level;            /* 1..5, 0 unknown */
   char year[16];
   char maker[64];
   char genre[64];
   char players[48];
   char modes[96];
   char level_name[48];
   char level_text[128];
   char rating[2][24];
   char rating_by[2][64];
   char why[640];
   char text[1024];
} game_info_t;

/* The main thread fills a slot nobody looks at, then names it. The drawing
 * thread copies what it needs when the serial changes, so three are enough. */
static game_info_t gi_slot[3];
static retro_atomic_int_t gi_front;
static unsigned gi_serial;

/* Both files of gi_db stay in memory while the page is up, so that going from
 * game to game never waits for the disk. A few MB at most, freed with the page. */
static char *gi_idx;
static char *gi_txt;
static int64_t gi_txt_len;
static char gi_db[256];
static char gi_key[512];
static char gi_levels[GI_LEVELS][48];

static void gi_dir(char *s, size_t len, const char *sub)
{
   char base[PATH_MAX_LENGTH];
   settings_t *settings = config_get_ptr();
   strlcpy(base, settings->paths.directory_assets, sizeof(base));
   path_parent_dir(base, strlen(base));
   fill_pathname_join_special(s, base, "retrorama", len);
   strlcpy(base, s, sizeof(base));
   fill_pathname_join_special(s, base, sub, len);
}

static void gi_load_levels(void)
{
   char path[PATH_MAX_LENGTH];
   void *buf   = NULL;
   int64_t len = 0;
   char *line;

   if (*gi_levels[0])
      return;
   gi_dir(path, sizeof(path), "raenge.tsv");
   if (!path_is_valid(path) || !filestream_read_file(path, &buf, &len))
      return;
   for (line = (char*)buf; line && *line; )
   {
      char *next = strchr(line, '\n');
      int n      = atoi(line);
      char *tab;
      if (next)
         *next++ = '\0';
      if ((tab = strchr(line, '\t')) && n >= 1 && n <= GI_LEVELS)
      {
         char *end = strpbrk(++tab, "\t\r");
         if (end)
            *end = '\0';
         strlcpy(gi_levels[n - 1], tab, sizeof(gi_levels[0]));
      }
      line = next;
   }
   free(buf);
}

static void gi_load_index(const char *db)
{
   char path[PATH_MAX_LENGTH];
   char file[300];
   char sub[320];
   int64_t len = 0;

   if (string_is_equal(db, gi_db))
      return;
   free(gi_idx);
   free(gi_txt);
   gi_idx     = NULL;
   gi_txt     = NULL;
   gi_txt_len = 0;
   strlcpy(gi_db, db, sizeof(gi_db));
   strlcpy(file, db, sizeof(file));
   path_remove_extension(file);
   snprintf(sub, sizeof(sub), "info/%s.idx", file);
   gi_dir(path, sizeof(path), sub);
   if (path_is_valid(path))
      filestream_read_file(path, (void**)&gi_idx, &len);
   snprintf(sub, sizeof(sub), "info/%s.txt", file);
   gi_dir(path, sizeof(path), sub);
   if (gi_idx && path_is_valid(path))
      filestream_read_file(path, (void**)&gi_txt, &gi_txt_len);
}

/* file<TAB>game<TAB>offset<TAB>length */
static bool gi_find(const char *stem, int64_t *offset, int64_t *length)
{
   size_t n   = strlen(stem);
   char *line = gi_idx;
   while (line && *line)
   {
      if (!strncmp(line, stem, n) && line[n] == '\t')
      {
         char *p = strchr(line + n + 1, '\t');
         if (!p)
            return false;
         *offset = strtoll(p + 1, &p, 10);
         *length = strtoll(p, NULL, 10);
         return *offset >= 0 && *length > 0 && *length < 16384;
      }
      if ((line = strchr(line, '\n')))
         line++;
   }
   return false;
}

static void gi_parse(game_info_t *g, char *s)
{
   while (s && *s)
   {
      char *next = strchr(s, '\n');
      char *val  = strchr(s, '\t');
      if (next)
         *next++ = '\0';
      if (val && (!next || val < next))
      {
         char *sep;
         size_t l;
         *val++ = '\0';
         l      = strlen(val);
         if (l && val[l - 1] == '\r')
            val[l - 1] = '\0';
         sep    = strchr(val, '|');
         if (string_is_equal(s, "jahr"))
            strlcpy(g->year, val, sizeof(g->year));
         else if (string_is_equal(s, "von"))
            strlcpy(g->maker, val, sizeof(g->maker));
         else if (string_is_equal(s, "genre"))
            strlcpy(g->genre, val, sizeof(g->genre));
         else if (string_is_equal(s, "spieler"))
            strlcpy(g->players, val, sizeof(g->players));
         else if (string_is_equal(s, "modi"))
            strlcpy(g->modes, val, sizeof(g->modes));
         else if (string_is_equal(s, "warum"))
            strlcpy(g->why, val, sizeof(g->why));
         else if (string_is_equal(s, "text"))
            strlcpy(g->text, val, sizeof(g->text));
         else if (string_is_equal(s, "level"))
         {
            int n = atoi(val);
            if (n >= 1 && n <= GI_LEVELS)
            {
               g->level = n;
               strlcpy(g->level_name, gi_levels[n - 1], sizeof(g->level_name));
               if (sep)
                  strlcpy(g->level_text, sep + 1, sizeof(g->level_text));
            }
         }
         else if (string_is_equal(s, "wertung") && sep)
         {
            int i = *g->rating[0] ? 1 : 0;
            *sep  = '\0';
            strlcpy(g->rating[i], val, sizeof(g->rating[i]));
            strlcpy(g->rating_by[i], sep + 1, sizeof(g->rating_by[i]));
         }
      }
      s = next;
   }
}

static bool gi_read(game_info_t *g, const char *stem)
{
   int64_t offset = 0;
   int64_t length = 0;
   char *buf;

   if (     !gi_txt
         || !gi_find(stem, &offset, &length)
         || offset + length > gi_txt_len
         || !(buf = (char*)malloc((size_t)length + 1)))
      return false;
   memcpy(buf, gi_txt + offset, (size_t)length);
   buf[length] = '\0';
   gi_parse(g, buf);
   free(buf);
   return true;
}

/* The file's name without extension; of "set.zip#game.sfc" that is "set" */
void menu_game_info_stem(char *s, size_t len, const char *path)
{
   const char *p;
   const char *base = path;
   char *inner;
   for (p = path; *p && strncmp(p, ".zip#", 5) && strncmp(p, ".7z#", 4); p++)
      if (*p == '/' || *p == '\\')
         base = p + 1;
   strlcpy(s, base, len);
   if ((inner = strstr(s, ".zip#")) || (inner = strstr(s, ".7z#")))
      *strchr(inner, '#') = '\0';
   path_remove_extension(s);
}

void menu_game_info_select(const char *db_name, const char *content_path)
{
   char key[512];
   char stem[256];
   int slot;
   game_info_t *g;

   if (!db_name || !*db_name || !content_path || !*content_path)
   {
      db_name      = "";
      content_path = "";
   }
   menu_game_info_stem(stem, sizeof(stem), content_path);
   snprintf(key, sizeof(key), "%s|%s", db_name, stem);
   if (string_is_equal(key, gi_key))
      return;
   strlcpy(gi_key, key, sizeof(gi_key));

   slot = (retro_atomic_load_acquire_int(&gi_front) + 1) % 3;
   g    = &gi_slot[slot];
   memset(g, 0, sizeof(*g));
   if (*db_name)
   {
      gi_load_levels();
      gi_load_index(db_name);
      if (gi_read(g, stem))
         g->serial = ++gi_serial;
   }
   retro_atomic_store_release_int(&gi_front, slot);
}

void menu_game_info_reset(void)
{
   free(gi_idx);
   free(gi_txt);
   gi_idx          = NULL;
   gi_txt          = NULL;
   gi_txt_len      = 0;
   gi_db[0]        = '\0';
   gi_key[0]       = '\0';
   gi_levels[0][0] = '\0';
}

bool menu_game_info_available(void)
{
   return gi_slot[retro_atomic_load_acquire_int(&gi_front)].serial != 0;
}

/* Drawing. Everything below belongs to the thread that draws the menu. */

typedef struct
{
   char line[GI_LINES][GI_LINE];
   int num;
} gi_block_t;

static struct
{
   game_info_t g;
   gi_block_t why;
   gi_block_t text;
   gi_block_t level;
   gi_block_t modes;
   uint32_t font_gen;
   int width;
   int narrow;
} gi_draw;

static int gi_width(const font_data_impl_t *f, const char *s, size_t len)
{
   int w = font_driver_get_message_width(f->font, s, len, 1.0f);
   return w < 0 ? (int)(len * f->glyph_width) : w;
}

/* Breaks at spaces by the real width of the letters */
static void gi_wrap(gi_block_t *b, const font_data_impl_t *f,
      const char *s, int width, int max)
{
   b->num = 0;
   while (*s && b->num < max)
   {
      const char *cut = NULL;
      const char *p   = s;
      size_t n;
      for (;;)
      {
         const char *e = strchr(p, ' ');
         size_t l      = e ? (size_t)(e - s) : strlen(s);
         if (l >= GI_LINE || gi_width(f, s, l) > width)
            break;
         cut = s + l;
         if (!e)
            break;
         p = e + 1;
      }
      if (!cut) /* one word wider than the line: leave it, it is cut off */
      {
         cut = strchr(s, ' ');
         if (!cut)
            cut = s + strlen(s);
      }
      n = (size_t)(cut - s);
      if (n >= GI_LINE)
         n = GI_LINE - 1;
      memcpy(b->line[b->num], s, n);
      b->line[b->num][n] = '\0';
      b->num++;
      s = cut;
      while (*s == ' ')
         s++;
   }
}

static void gi_text(const menu_game_info_view_t *v, const font_data_impl_t *f,
      const char *s, int x, int y, uint32_t rgb)
{
   if (*s)
      gfx_display_draw_text(f->font, s, (float)x, (float)(y + f->line_ascender),
            v->video_dims, (rgb << 8) | (uint32_t)(v->alpha * 255.0f),
            TEXT_ALIGN_LEFT, 1.0f, false, 1.0f, false);
}

static void gi_quad(const menu_game_info_view_t *v, int x, int y,
      int w, int h, float r, float g, float b, float a)
{
   float c[16];
   int i;
   for (i = 0; i < 4; i++)
   {
      c[i * 4 + 0] = r;
      c[i * 4 + 1] = g;
      c[i * 4 + 2] = b;
      c[i * 4 + 3] = a * v->alpha;
   }
   gfx_display_draw_quad(v->p_disp, v->userdata, v->video_dims, x, y,
         VIDEO_SCALE_PACK((unsigned)w, (unsigned)h), v->video_dims, c, NULL);
}

static int gi_section(const menu_game_info_view_t *v, const char *head,
      const gi_block_t *b, int x, int y, uint32_t accent, float s)
{
   int i;
   if (!b->num)
      return y;
   gi_text(v, v->font_small, head, x, y, accent);
   y += v->font_small->line_height + (int)(6 * s);
   for (i = 0; i < b->num; i++, y += (int)(v->font_text->line_height * 1.16f))
      gi_text(v, v->font_text, b->line[i], x, y, 0xF2F3F8);
   return y + (int)(24 * s);
}

void menu_game_info_draw(const menu_game_info_view_t *v)
{
   const game_info_t *front = &gi_slot[retro_atomic_load_acquire_int(&gi_front)];
   unsigned vw   = VIDEO_SCALE_W(v->video_dims);
   unsigned vh   = VIDEO_SCALE_H(v->video_dims);
   float s       = (float)vh / 1080.0f;
   int margin    = (int)(90 * s);
   int cover     = (int)(440 * s);
   int x         = margin + cover + (int)(60 * s);
   int width     = (int)vw - x - margin;
   int y         = v->top + (int)(40 * s);
   int i, col, cx;
   uint32_t accent;
   const game_info_t *g;

   if (vw < 640 || width < 200)
      return;

   if (     front->serial != gi_draw.g.serial
         || gi_draw.font_gen != font_driver_get_generation()
         || gi_draw.width    != width)
   {
      gi_draw.g        = *front;
      gi_draw.width    = width;
      gi_draw.narrow   = width / 2 - (int)(30 * s);
      gi_draw.font_gen = font_driver_get_generation();
      gi_wrap(&gi_draw.why,   v->font_text,  gi_draw.g.why,        width, 4);
      gi_wrap(&gi_draw.text,  v->font_text,  gi_draw.g.text,       width, GI_LINES);
      gi_wrap(&gi_draw.level, v->font_small, gi_draw.g.level_text,
            *gi_draw.g.rating[0] ? gi_draw.narrow : width, 2);
   }
   g = &gi_draw.g;

   /* Night, with the light of the system on the left */
   {
      float c[16];
      for (i = 0; i < 4; i++)
      {
         float k      = (i & 1) ? 0.03f : 0.16f;
         c[i * 4 + 0] = 0.028f + v->color[0] * k;
         c[i * 4 + 1] = 0.032f + v->color[1] * k;
         c[i * 4 + 2] = 0.066f + v->color[2] * k;
         c[i * 4 + 3] = v->alpha;
      }
      gfx_display_draw_quad(v->p_disp, v->userdata, v->video_dims, 0, v->top,
            VIDEO_SCALE_PACK(vw, (unsigned)(v->bottom - v->top)),
            v->video_dims, c, NULL);
   }

   {
      uint32_t r = (uint32_t)((v->color[0] * 0.45f + 0.55f) * 255.0f);
      uint32_t e = (uint32_t)((v->color[1] * 0.45f + 0.55f) * 255.0f);
      uint32_t b = (uint32_t)((v->color[2] * 0.45f + 0.55f) * 255.0f);
      accent     = (r << 16) | (e << 8) | b;
   }

   /* Pictures */
   if (v->cover->status == GFX_THUMBNAIL_STATUS_AVAILABLE)
      gfx_thumbnail_draw(v->userdata, v->video_dims, v->cover,
            (float)margin, (float)y,
            VIDEO_SCALE_PACK((unsigned)cover, (unsigned)cover),
            GFX_THUMBNAIL_ALIGN_TOP, v->alpha, 1.0f, NULL);
   if (v->title->status == GFX_THUMBNAIL_STATUS_AVAILABLE)
   {
      float w = 0.0f;
      float h = 0.0f;
      int ty  = y;
      int th;
      if (v->cover->status == GFX_THUMBNAIL_STATUS_AVAILABLE)
      {
         gfx_thumbnail_get_draw_dimensions(v->cover,
               VIDEO_SCALE_PACK((unsigned)cover, (unsigned)cover), 1.0f, &w, &h);
         ty += (int)h + (int)(24 * s);
      }
      /* The lower band belongs to the achievements of the game */
      th = v->bottom - (int)(40 * s) - ty;
      if (th > (int)(330 * s))
         th = (int)(330 * s);
      if (th > (int)(100 * s))
         gfx_thumbnail_draw(v->userdata, v->video_dims, v->title,
               (float)margin, (float)ty,
               VIDEO_SCALE_PACK((unsigned)cover, (unsigned)th),
               GFX_THUMBNAIL_ALIGN_TOP, v->alpha, 1.0f, NULL);
   }

   if (!g->serial)
   {
      gi_text(v, v->font_text, "Zu diesem Spiel gibt es noch keine Angaben.",
            x, y, 0xB8BCCB);
      return;
   }

   /* Facts: a caption with its value below, side by side */
   {
      const char *head[5];
      const char *val[5];
      int n = 0;
      if (*g->year)    { head[n] = "JAHR";     val[n++] = g->year; }
      if (*g->genre)   { head[n] = "GENRE";    val[n++] = g->genre; }
      if (*g->players) { head[n] = "SPIELER";  val[n++] = g->players; }
      if (*g->modes)   { head[n] = "SPIELMODI"; val[n++] = g->modes; }
      if (*g->maker)   { head[n] = "VON";      val[n++] = g->maker; }
      for (i = 0, cx = x; i < n; i++)
      {
         int w  = gi_width(v->font_big,   val[i],  strlen(val[i]));
         int w2 = gi_width(v->font_small, head[i], strlen(head[i]));
         if (w2 > w)
            w = w2;
         if (cx > x && cx + w > x + width)
         {
            cx = x;
            y += v->font_small->line_height + v->font_big->line_height + (int)(20 * s);
         }
         gi_text(v, v->font_small, head[i], cx, y, accent);
         gi_text(v, v->font_big, val[i], cx,
               y + v->font_small->line_height + (int)(2 * s), 0xFFFFFF);
         cx += w + (int)(56 * s);
      }
      if (n)
         y += v->font_small->line_height + v->font_big->line_height + (int)(26 * s);
   }

   /* Level on the left, ratings on the right */
   if (g->level || *g->rating[0])
   {
      int box  = v->font_small->line_height * (gi_draw.level.num > 1 ? 3 : 2)
            + v->font_big->line_height + (int)(36 * s);
      int pad  = (int)(20 * s);
      int half = gi_draw.narrow + pad;
      gi_quad(v, x - pad, y, width + pad * 2, box, 1.0f, 1.0f, 1.0f, 0.05f);
      col = x;
      if (g->level)
      {
         int d  = (int)(18 * s);
         int ty = y + (int)(14 * s);
         gi_text(v, v->font_small, "NERD-LEVEL", col, ty, accent);
         ty += v->font_small->line_height + (int)(4 * s);
         for (i = 0; i < GI_LEVELS; i++)
         {
            bool on = i < g->level;
            gi_quad(v, col + i * (d + (int)(7 * s)),
                  ty + (v->font_big->line_height - d) / 2, d, d,
                  on ? v->color[0] * 0.6f + 0.4f : 1.0f,
                  on ? v->color[1] * 0.6f + 0.4f : 1.0f,
                  on ? v->color[2] * 0.6f + 0.4f : 1.0f, on ? 1.0f : 0.16f);
         }
         gi_text(v, v->font_big, g->level_name,
               col + GI_LEVELS * (d + (int)(7 * s)) + (int)(12 * s), ty, 0xFFFFFF);
         ty += v->font_big->line_height + (int)(4 * s);
         for (i = 0; i < gi_draw.level.num; i++, ty += v->font_small->line_height)
            gi_text(v, v->font_small, gi_draw.level.line[i], col, ty, 0xC9CCD9);
         col += half + (int)(20 * s);
      }
      if (*g->rating[0])
      {
         int ty = y + (int)(14 * s);
         gi_text(v, v->font_small, "WERTUNG", col, ty, accent);
         ty += v->font_small->line_height + (int)(4 * s);
         for (i = 0; i < 2 && *g->rating[i]; i++)
         {
            int w  = gi_width(v->font_big, g->rating[i], strlen(g->rating[i]));
            int w2 = gi_width(v->font_small, g->rating_by[i], strlen(g->rating_by[i]));
            gi_text(v, v->font_big, g->rating[i], col, ty, 0xFFFFFF);
            gi_text(v, v->font_small, g->rating_by[i], col,
                  ty + v->font_big->line_height + (int)(4 * s), 0xC9CCD9);
            col += (w > w2 ? w : w2) + (int)(48 * s);
         }
      }
      y += box + (int)(26 * s);
   }

   y = gi_section(v, "DARUM BEST OF", &gi_draw.why,  x, y, accent, s);
   gi_section(v,     "DAS SPIEL",     &gi_draw.text, x, y, accent, s);
}
