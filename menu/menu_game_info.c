/*  RetroArch - A frontend for libretro.
 *
 *  RetroArch is free software: you can redistribute it and/or modify it under the terms
 *  of the GNU General Public License as published by the Free Software Found-
 *  ation, either version 3 of the License, or (at your option) any later version. */

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <compat/strl.h>
#include <features/features_cpu.h>
#include <file/file_path.h>
#include <retro_atomic.h>
#include <streams/file_stream.h>
#include <string/stdstring.h>

#include "menu_game_info.h"
#include "menu_system_style.h"
#include "../configuration.h"
#include "../gfx/gfx_surface.h"

#define GI_LINES 8
#define GI_LINE  224
#define GI_LEVELS 5

typedef struct
{
   unsigned serial;      /* 0: no record */
   int level;            /* 1..5, 0 unknown */
   char id[96];          /* snes/super-mario-world */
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

/* The dress of a console: retrorama/stil/<name>.png holds everything small in
 * one picture, <name>.tsv says where, <name>-grund.png is the backdrop. Loaded
 * with the page, gone with it, so a game never pays for it. */
enum gi_piece
{
   GI_FRAME = 0, GI_FULL, GI_FULL_LAST = GI_FULL + 4, GI_EMPTY, GI_SPARK,
   GI_FACE, GI_FACE_LAST = GI_FACE + 4, GI_NAME, GI_NAME_LAST = GI_NAME + 4,
   GI_S_YEAR, GI_S_GENRE, GI_S_PLAYERS, GI_S_MODES, GI_S_MAKER,
   GI_S_LEVEL, GI_S_RATING, GI_S_WHY, GI_S_TEXT, GI_S_GOALS, GI_S_CHALLENGES,
   GI_PIECES
};
static const char *gi_piece_names[GI_PIECES] = {
   "rahmen", "voll1", "voll2", "voll3", "voll4", "voll5", "leer", "funkel",
   "stufe1", "stufe2", "stufe3", "stufe4", "stufe5",
   "name1", "name2", "name3", "name4", "name5",
   "s_jahr", "s_genre", "s_spieler", "s_modi", "s_von",
   "s_nerd", "s_wertung", "s_warum", "s_text", "s_erfolge", "s_challenges"
};
typedef struct { short x, y, w, h; } gi_rect_t;

typedef struct
{
   char skin[32];                  /* loaded, empty: plain */
   char runner[32];
   gi_rect_t rect[GI_PIECES];
   uint32_t accent;
   gfx_surface_t *tex;
   gfx_surface_t *back;
   gfx_surface_t *run;
} gi_dress_t;

static gi_dress_t gi_page;         /* the page about a game */
static gi_dress_t gi_game;         /* the game that loads */
static gi_dress_t gi_rest;         /* the game that rests under the menu */
static const gi_dress_t *gi_d = &gi_page; /* drawing thread: the one in use */
static unsigned gi_opened;         /* counts the openings of the page */

/* The thread that draws may be in the middle of a frame with a picture the
 * page gives up: it goes a while later, menu_game_info_tick() */
#define GI_OLD      40
#define GI_OLD_USEC 500000
static struct { gfx_surface_t *surface; retro_time_t since; } gi_old[GI_OLD];

static void gi_retire(gfx_surface_t **slot)
{
   int i;
   int k              = 0;
   gfx_surface_t *old = *slot;
   *slot              = NULL;
   if (!old)
      return;
   for (i = 0; i < GI_OLD; i++)
   {
      if (!gi_old[i].surface)
      {
         k = i;
         break;
      }
      if (gi_old[i].since < gi_old[k].since)
         k = i;
   }
   gfx_surface_free(gi_old[k].surface);
   gi_old[k].surface = old;
   gi_old[k].since   = cpu_features_get_time_usec();
}

void menu_game_info_retire(gfx_surface_t **slot)
{
   gi_retire(slot);
}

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
static bool gi_find(const char *stem, char *id, size_t id_len,
      int64_t *offset, int64_t *length)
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
         if ((size_t)(p - (line + n + 1)) < id_len)
         {
            memcpy(id, line + n + 1, (size_t)(p - (line + n + 1)));
            id[p - (line + n + 1)] = '\0';
         }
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
         || !gi_find(stem, g->id, sizeof(g->id), &offset, &length)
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
   if (!path)
      path = base = "";
   for (p = path; *p && strncmp(p, ".zip#", 5) && strncmp(p, ".7z#", 4); p++)
      if (*p == '/' || *p == '\\')
         base = p + 1;
   strlcpy(s, base, len);
   if ((inner = strstr(s, ".zip#")) || (inner = strstr(s, ".7z#")))
      *strchr(inner, '#') = '\0';
   path_remove_extension(s);
}

static void gi_unload_skin(gi_dress_t *d)
{
   gi_retire(&d->tex);
   gi_retire(&d->back);
   gi_retire(&d->run);
   d->skin[0]   = '\0';
   d->runner[0] = '\0';
}

/* The value of the first row in retrorama/stil/@file whose key fits:
 * "=text" is the whole of @a or @b, anything else how @a begins */
static bool gi_lookup(const char *file, const char *a, const char *b,
      char *out, size_t len)
{
   /* Both files are small and asked for with every game: read once */
   static struct { char file[32]; char *text; } kept[2];
   char *buf   = NULL;
   bool found  = false;
   char *line;
   int i;
   for (i = 0; i < 2 && kept[i].text && !string_is_equal(kept[i].file, file); i++);
   if (i == 2)
      return false;
   if (!kept[i].text)
   {
      char path[PATH_MAX_LENGTH];
      char sub[64];
      int64_t n = 0;
      snprintf(sub, sizeof(sub), "stil/%s", file);
      gi_dir(path, sizeof(path), sub);
      if (!path_is_valid(path) || !filestream_read_file(path, (void**)&kept[i].text, &n))
         return false;
      strlcpy(kept[i].file, file, sizeof(kept[i].file));
   }
   if (!(buf = strdup(kept[i].text)))
      return false;
   for (line = buf; line && *line && !found; )
   {
      char *next = strchr(line, '\n');
      char *tab;
      if (next)
         *next++ = '\0';
      if (*line != '#' && (tab = strchr(line, '\t')))
      {
         char *end = strpbrk(tab + 1, "\t\r");
         *tab      = '\0';
         if (end)
            *end   = '\0';
         if (*line == '=')
            found  = string_is_equal(line + 1, a) || string_is_equal(line + 1, b);
         else
            found  = !strncmp(a, line, strlen(line));
         if (found)
            strlcpy(out, tab + 1, len);
      }
      line = next;
   }
   free(buf);
   return found;
}

static void gi_submit(gfx_surface_t **slot, const char *sub)
{
   char path[PATH_MAX_LENGTH];
   gi_dir(path, sizeof(path), sub);
   gfx_surface_submit_path(gfx_surface_still(slot, TEXTURE_FILTER_LINEAR),
         path, gfx_surface_wants_rgba());
}

static void gi_load_skin_name(gi_dress_t *d, const char *name)
{
   char path[PATH_MAX_LENGTH];
   char sub[80];
   void *buf   = NULL;
   int64_t len = 0;
   char *line;

   if (string_is_equal(name, d->skin))
      return;
   gi_unload_skin(d);
   if (!*name)
      return;
   snprintf(sub, sizeof(sub), "stil/%s.tsv", name);
   gi_dir(path, sizeof(path), sub);
   if (!path_is_valid(path) || !filestream_read_file(path, &buf, &len))
      return;
   memset(d->rect, 0, sizeof(d->rect));
   d->accent = 0xFFFFFF;
   for (line = (char*)buf; line && *line; )
   {
      char *next = strchr(line, '\n');
      char *tab  = strchr(line, '\t');
      if (next)
         *next++ = '\0';
      if (tab && (!next || tab < next))
      {
         int i, x, y, w, h;
         *tab = '\0';
         if (sscanf(tab + 1, "%d\t%d\t%d\t%d", &x, &y, &w, &h) == 4)
         {
            if (string_is_equal(line, "farbe"))
               d->accent = ((uint32_t)x << 16) | ((uint32_t)y << 8) | (uint32_t)w;
            for (i = 0; i < GI_PIECES; i++)
               if (string_is_equal(gi_piece_names[i], line))
               {
                  d->rect[i].x = (short)x;
                  d->rect[i].y = (short)y;
                  d->rect[i].w = (short)w;
                  d->rect[i].h = (short)h;
               }
         }
      }
      line = next;
   }
   free(buf);
   strlcpy(d->skin, name, sizeof(d->skin));
   snprintf(sub, sizeof(sub), "stil/%s.png", name);
   gi_submit(&d->tex, sub);
   snprintf(sub, sizeof(sub), "stil/%s-grund.png", name);
   gi_submit(&d->back, sub);
}

static void gi_load_skin(gi_dress_t *d, const char *db)
{
   char name[32];
   char file[300];
   strlcpy(file, db, sizeof(file));
   path_remove_extension(file);
   name[0] = '\0';
   gi_lookup("stil.tsv", file, "", name, sizeof(name));
   gi_load_skin_name(d, name);
}

/* Who runs through the picture: by game, by genre, by console */
static void gi_load_runner(gi_dress_t *d, const game_info_t *g)
{
   char name[32];
   char sub[80];
   name[0] = '\0';
   if (*d->skin && !gi_lookup("laeufer.tsv", *g->id ? g->id : "-", g->genre,
         name, sizeof(name)))
      gi_lookup("laeufer.tsv", d->skin, d->skin, name, sizeof(name));
   if (string_is_equal(name, d->runner))
      return;
   gi_retire(&d->run);
   strlcpy(d->runner, name, sizeof(d->runner));
   if (!*name || string_is_equal(name, "-"))
      return;
   snprintf(sub, sizeof(sub), "stil/laeufer/%s.png", name);
   gi_submit(&d->run, sub);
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
   if (!*gi_key)
      gi_opened++;
   strlcpy(gi_key, key, sizeof(gi_key));

   slot = (retro_atomic_load_acquire_int(&gi_front) + 1) % 3;
   g    = &gi_slot[slot];
   memset(g, 0, sizeof(*g));
   if (*db_name)
   {
      gi_load_levels();
      gi_load_index(db_name);
      /* A game without a record has its page too: the pictures, the console, a line */
      gi_read(g, stem);
      if (!*g->why && !*g->text)
      {
         const menu_system_style_t *style = menu_system_style_find(db_name);
         snprintf(g->text, sizeof(g->text), "%s%s", style && *style->name
               ? style->name : "", style && *style->name ? ": " : "");
         strlcat(g->text, "Zu diesem Spiel gibt es noch keine Beschreibung. "
               "Probier es einfach aus.", sizeof(g->text));
      }
      g->serial = ++gi_serial;
      gi_load_skin(&gi_page, db_name);
      gi_load_runner(&gi_page, g);
   }
   retro_atomic_store_release_int(&gi_front, slot);
}

void menu_game_info_reset(void)
{
   gi_unload_skin(&gi_page);
   free(gi_idx);
   free(gi_txt);
   gi_idx          = NULL;
   gi_txt          = NULL;
   gi_txt_len      = 0;
   gi_db[0]        = '\0';
   gi_key[0]       = '\0';
   gi_levels[0][0] = '\0';
}

void menu_game_info_again(void) { gi_opened++; }

void menu_game_info_tick(void)
{
   int i;
   retro_time_t now = 0;
   for (i = 0; i < GI_OLD; i++)
   {
      if (!gi_old[i].surface)
         continue;
      if (!now)
         now = cpu_features_get_time_usec();
      if (now - gi_old[i].since < GI_OLD_USEC)
         continue;
      gfx_surface_free(gi_old[i].surface);
      gi_old[i].surface = NULL;
   }
}

static void ti_end(void);
void menu_dress_free(void);
static void gi_rest_end(void);

void menu_game_info_context_destroy(void)
{
   int i;
   menu_game_info_reset();
   ti_end();
   menu_dress_free();
   gi_rest_end();
   for (i = 0; i < GI_OLD; i++)
   {
      gfx_surface_free(gi_old[i].surface);
      gi_old[i].surface = NULL;
   }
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
   unsigned opened;
   retro_time_t t_open;
   retro_time_t t_game;
   float cover_w, cover_h;     /* kept while the next picture is on its way */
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

/* Many pieces of one picture in one strip, which every driver takes in a
 * single draw: gl reads the vertices, d3d11 too (one quad without them would
 * always show the whole picture there). Origin of the vertices: bottom left. */
#define GI_STRIP 1536
static struct
{
   float vert[GI_STRIP * 2];
   float tex[GI_STRIP * 2];
   float col[GI_STRIP * 4];
   unsigned num;
   gfx_surface_t *surface;
   float tw, th;
} gi_strip;

static void gi_flush(const menu_game_info_view_t *v)
{
   gfx_display_ctx_draw_t draw;
   struct video_coords coords;
   gfx_display_ctx_driver_t *dispctx = v->p_disp->dispctx;
   uintptr_t texture = GFX_SURFACE_HANDLE(gi_strip.surface);

   if (gi_strip.num && texture && dispctx && dispctx->draw)
   {
      gfx_display_flush_batch(v->p_disp);
      coords.vertices      = gi_strip.num;
      coords.vertex        = gi_strip.vert;
      coords.tex_coord     = gi_strip.tex;
      coords.lut_tex_coord = NULL;
      coords.color         = gi_strip.col;
      draw.pos             = VIDEO_POS_PACK(0, 0);
      draw.dims            = v->video_dims;
      draw.coords          = &coords;
      draw.matrix_data     = v->matrix;
      draw.texture         = texture;
      draw.pipeline_id     = 0;
      draw.scale_factor    = 1.0f;
      draw.rotation        = 0.0f;
      gfx_display_blend_begin(dispctx, v->userdata);
      dispctx->draw(&draw, v->userdata, v->video_dims);
      gfx_display_blend_end(dispctx, v->userdata);
   }
   gi_strip.num = 0;
}

static void gi_begin(gfx_surface_t *s, float tw, float th)
{
   gi_strip.surface = s;
   gi_strip.num     = 0;
   gi_strip.tw      = tw;
   gi_strip.th      = th;
}

/* @sx .. @sh: in the picture; @x .. @h: on the screen, turned by @rot */
static void gi_put(const menu_game_info_view_t *v, float sx, float sy,
      float sw, float sh, float x, float y, float w, float h,
      float rot, bool mirror, float alpha)
{
   int i, c;
   float vw   = (float)VIDEO_SCALE_W(v->video_dims);
   float vh   = (float)VIDEO_SCALE_H(v->video_dims);
   float co   = 1.0f;
   float si   = 0.0f;
   float cx   = x + w * 0.5f;
   float cy   = y + h * 0.5f;
   float px[4], py[4], tu[4], tv[4];
   unsigned n = gi_strip.num;

   if (n + 6 > GI_STRIP || w <= 0.0f || h <= 0.0f || gi_strip.tw <= 0.0f)
      return;
   if (rot != 0.0f)
   {
      co = cosf(rot);
      si = sinf(rot);
   }
   for (i = 0; i < 4; i++) /* bottom left, bottom right, top left, top right */
   {
      float dx = (i & 1) ? w * 0.5f : w * -0.5f;
      float dy = (i & 2) ? h * -0.5f : h * 0.5f;
      bool r   = ((i & 1) != 0) != mirror;
      px[i]    = (cx + dx * co - dy * si) / vw;
      py[i]    = 1.0f - (cy + dx * si + dy * co) / vh;
      tu[i]    = (sx + (r ? sw : 0.0f)) / gi_strip.tw;
      tv[i]    = (sy + ((i & 2) ? 0.0f : sh)) / gi_strip.th;
   }
   for (i = n ? -2 : 0; i < 4; i++)
   {
      /* two vertices without area lead over from the piece before */
      if (i == -2)
      {
         gi_strip.vert[n * 2]     = gi_strip.vert[n * 2 - 2];
         gi_strip.vert[n * 2 + 1] = gi_strip.vert[n * 2 - 1];
         gi_strip.tex[n * 2]      = 0.0f;
         gi_strip.tex[n * 2 + 1]  = 0.0f;
      }
      else
      {
         int k = i < 0 ? 0 : i;
         gi_strip.vert[n * 2]     = px[k];
         gi_strip.vert[n * 2 + 1] = py[k];
         gi_strip.tex[n * 2]      = tu[k];
         gi_strip.tex[n * 2 + 1]  = tv[k];
      }
      for (c = 0; c < 3; c++)
         gi_strip.col[n * 4 + c]  = 1.0f;
      gi_strip.col[n * 4 + 3]     = alpha * v->alpha;
      n++;
   }
   gi_strip.num = n;
}

static void gi_piece(const menu_game_info_view_t *v, enum gi_piece p,
      float x, float y, float s, float alpha)
{
   const gi_rect_t *r = &gi_d->rect[p];
   gi_put(v, r->x, r->y, r->w, r->h, x, y, r->w * s, r->h * s, 0.0f, false, alpha);
}

/* The frame in nine pieces, corners in their own size */
static void gi_frame(const menu_game_info_view_t *v, float x, float y,
      float w, float h, float s, bool filled)
{
   const gi_rect_t *r = &gi_d->rect[GI_FRAME];
   float e            = r->w * 0.36f;
   float m            = r->w - e * 2.0f;
   float d            = e * s;
   int i, j;
   for (j = 0; j < 3; j++)
      for (i = 0; i < 3; i++)
      {
         if (!filled && i == 1 && j == 1)
            continue;
         gi_put(v, r->x + (i == 0 ? 0.0f : i == 1 ? e : e + m),
               r->y + (j == 0 ? 0.0f : j == 1 ? e : e + m),
               i == 1 ? m : e, j == 1 ? m : e,
               x + (i == 0 ? 0.0f : i == 1 ? d : w - d),
               y + (j == 0 ? 0.0f : j == 1 ? d : h - d),
               i == 1 ? w - d * 2.0f : d, j == 1 ? h - d * 2.0f : d,
               0.0f, false, 1.0f);
      }
}

/* 0 to 1 with a little too much in between */
static float gi_bounce(float t)
{
   if (t <= 0.0f)
      return 0.0f;
   if (t >= 1.0f)
      return 1.0f;
   t -= 1.0f;
   return 1.0f + 2.4f * t * t * t + 1.4f * t * t;
}

static float gi_fact(const menu_game_info_view_t *v, enum gi_piece p,
      const char *val, float x, float y, float s, bool text)
{
   float w  = gi_d->rect[p].w * s;
   float w2;
   if (!*val)
      return x;
   w2 = (float)gi_width(v->font_big, val, strlen(val));
   if (text)
      gi_text(v, v->font_big, val, (int)(x + 3.0f * s), (int)(y + 30.0f * s), 0xFFFFFF);
   else
      gi_piece(v, p, x, y, s, 1.0f);
   return x + (w > w2 ? w : w2) + 44.0f * s;
}

static void gi_picture(const menu_game_info_view_t *v, gfx_thumbnail_t *t,
      float cx, float y, float mw, float mh, float *w, float *h, bool draw)
{
   *w = *h = 0.0f;
   if (t->status != GFX_THUMBNAIL_STATUS_AVAILABLE)
      return;
   gfx_thumbnail_get_draw_dimensions(t,
         VIDEO_SCALE_PACK((unsigned)mw, (unsigned)mh), 1.0f, w, h);
   if (draw)
      gfx_thumbnail_draw(v->userdata, v->video_dims, t, cx - *w * 0.5f, y,
            VIDEO_SCALE_PACK((unsigned)*w, (unsigned)*h),
            GFX_THUMBNAIL_ALIGN_CENTRE, v->alpha, 1.0f, NULL);
}

/* The pictures of this frame, taken once: the main thread may give one up
 * meanwhile, which leaves the picture itself alone until the frame is over */
#define GI_TAKE(slot) (*(gfx_surface_t * volatile *)&(slot))

/* The page in the dress of its console */
/* A tag on the edge of a frame, its middle at @mid, @y */
static void gi_tag(const menu_game_info_view_t *v, const char *b, float mid, float y, float s,
      uint32_t back, uint32_t ink)
{
   int w = gi_width(v->font_small, b, strlen(b)) + (int)(36 * s);
   int h = v->font_small->line_height + (int)(12 * s);
   gi_quad(v, (int)mid - w / 2 - (int)(3 * s), (int)y - h / 2 - (int)(3 * s),
         w + (int)(6 * s), h + (int)(6 * s), 0.05f, 0.04f, 0.10f, 1.0f);
   gi_quad(v, (int)mid - w / 2, (int)y - h / 2, w, h, ((back >> 16) & 0xff) / 255.0f,
         ((back >> 8) & 0xff) / 255.0f, (back & 0xff) / 255.0f, 1.0f);
   gi_text(v, v->font_small, b, (int)mid - w / 2 + (int)(18 * s),
         (int)y - h / 2 + (int)(6 * s), ink);
}

/* Are there mods of this game? */
static void gi_draw_mods(const menu_game_info_view_t *v, float mid, float y, float s)
{
   char b[32];
   if (v->mods < -1) /* nobody has looked */
      return;
   if (v->mods < 0)
      strlcpy(b, "MOD", sizeof(b));
   else if (!v->mods)
      strlcpy(b, "NOCH KEINE MODS", sizeof(b));
   else
      snprintf(b, sizeof(b), v->mods == 1 ? "1 MOD" : "%d MODS", v->mods);
   gi_tag(v, b, mid, y, s, v->mods ? 0xFFD14D : 0x332E4A, v->mods ? 0x231A05 : 0xB9B4CB);
}

/* The number of players among the facts: ours, which has been looked at, before the record's */
static const char *gi_players(const menu_game_info_view_t *v, const char *record, char *s, size_t len)
{
   if (v->players < 1 || v->turns == 2)
      return record;
   snprintf(s, len, v->players == 1 ? "1" : "1 bis %d", v->players);
   return s;
}

/* Can more than one play it? */
static void gi_draw_players(const menu_game_info_view_t *v, float mid, float y, float s)
{
   char b[48];
   if (v->players < 2)
      return;
   if (v->turns == 2)
      strlcpy(b, "HIER NUR ALLEIN", sizeof(b));
   else if (v->turns)
      snprintf(b, sizeof(b), "%d SPIELER, ABWECHSELND", v->players);
   else
      snprintf(b, sizeof(b), v->players == 2 ? "%d SPIELER" : "BIS %d SPIELER", v->players);
   gi_tag(v, b, mid, y, s, v->turns ? 0x24424E : 0x4FE0D0, v->turns ? 0x9FEFE6 : 0x04211E);
}

static void gi_draw_skin(const menu_game_info_view_t *v, gfx_surface_t *tex)
{
   gfx_surface_t *back = GI_TAKE(gi_page.back);
   gfx_surface_t *run  = GI_TAKE(gi_page.run);
   const game_info_t *g = &gi_draw.g;
   float vw   = (float)VIDEO_SCALE_W(v->video_dims);
   float s    = (float)VIDEO_SCALE_H(v->video_dims) / 1080.0f;
   float top  = (float)v->top;
   float bot  = (float)v->bottom;
   retro_time_t now = cpu_features_get_time_usec();
   float t    = (float)(now - gi_draw.t_open) / 1000000.0f; /* since opened */
   float tg   = (float)(now - gi_draw.t_game) / 1000000.0f; /* since this game */
   float left = 50.0f * s;
   float lw   = 460.0f * s;
   float rx   = left + lw + 40.0f * s;
   float rw   = vw - rx - 50.0f * s;
   float in1  = (1.0f - gi_bounce(t / 0.45f)) * -(left + lw + 40.0f * s);
   float in2  = (1.0f - gi_bounce((t - 0.08f) / 0.45f)) * (rw + 80.0f * s);
   float y, cw, ch, sw, sh, ty, h, x;
   float ly, lh;
   uint32_t accent = 0xFFE27A;
   bool band  = v->band || v->foot;
   int i, pass;
   bool rated = *g->rating[0] != '\0' && !band;
   char who[16];
   bool facts = *g->year || *g->genre || *gi_players(v, g->players, who, sizeof(who)) || *g->modes || *g->maker
         || (band && *g->rating[0]);
   int level  = g->level ? g->level : 2; /* who waits where nobody has judged */
   float lh_t = v->font_text->line_height * 1.16f;

   if (GFX_SURFACE_HANDLE(back))
   {
      gi_begin(back, 1.0f, 1.0f);
      gi_put(v, 0.0f, 0.0f, 1.0f, 1.0f, 0.0f, top, vw, bot - top, 0.0f, false, 1.0f);
      gi_flush(v);
   }

   /* Sparks in the sky */
   gi_begin(tex, (float)VIDEO_SCALE_W(tex->dims), (float)VIDEO_SCALE_H(tex->dims));
   for (i = 0; i < 14; i++)
   {
      float a = sinf(t * (1.1f + (i % 5) * 0.23f) + i * 1.9f);
      if (a > 0.15f)
         gi_piece(v, GI_SPARK, vw * (float)((i * 379 + 83) % 1000) / 1000.0f,
               top + (bot - top) * (0.02f + (float)((i * 217 + 40) % 1000) / 1000.0f * 0.6f),
               s * (0.6f + 0.5f * a), a);
   }
   gi_flush(v);

   /* The runner, behind the panels, over the ground */
   if (GFX_SURFACE_HANDLE(run))
   {
      float tw   = (float)VIDEO_SCALE_W(run->dims);
      float th   = (float)VIDEO_SCALE_H(run->dims);
      float fw   = tw / 6.0f;
      float tr   = tg - 0.9f;
      float lap  = tr >= 0.0f ? floorf(tr / 11.0f) : 0.0f;
      float at   = (tr - lap * 11.0f) / 3.6f;
      bool back  = ((int)lap & 1) != 0;
      if (tr >= 0.0f && at < 1.0f)
      {
         float span  = vw + fw * s * 2.0f;
         float px    = back ? vw + fw * s - at * span : at * span - fw * s;
         int frame   = (int)(tr * 13.0f) % 6;
         float up    = 14.0f * s;
         if (!strncmp(gi_page.runner, "flug-", 5))
            up      += (90.0f + 26.0f * sinf(tr * 2.7f)) * s;
         gi_begin(run, tw, th);
         gi_put(v, fw * frame, 0.0f, fw, th, px, bot - th * s - up,
               fw * s, th * s, 0.0f, back, 1.0f);
         gi_flush(v);
      }
   }

   if (v->bare)
      return;
   gi_begin(tex, (float)VIDEO_SCALE_W(tex->dims), (float)VIDEO_SCALE_H(tex->dims));

   /* Sizes first: frames go into one draw, letters and pictures on top */
   gi_picture(v, v->cover, 0.0f, 0.0f, lw - 60.0f * s, 300.0f * s, &cw, &ch, false);
   if (v->cover->status == GFX_THUMBNAIL_STATUS_PENDING)
   {
      cw = gi_draw.cover_w;
      ch = gi_draw.cover_h;
   }
   gi_draw.cover_w = cw;
   gi_draw.cover_h = ch;
   y  = top + 34.0f * s;
   if (ch > 0.0f)
      gi_frame(v, left + in1 + (lw - cw) * 0.5f - 22.0f * s, y,
            cw + 44.0f * s, ch + 44.0f * s, s, true);
   ly = ch > 0.0f ? y + ch + 44.0f * s + 20.0f * s : y;
   lh = bot - 18.0f * s - ly;
   if (lh > 480.0f * s)
   {
      if (!(ch > 0.0f))
         ly += (lh - 480.0f * s) * 0.5f;
      lh  = 480.0f * s;
   }
   gi_frame(v, left + in1, ly, lw, lh, s, true);

   if (facts)
      gi_frame(v, rx + in2, y, rw, 114.0f * s, s, true);
   ty = facts ? y + 126.0f * s : y;
   if (rated)
   {
      gi_frame(v, rx + in2, ty, rw, 104.0f * s, s, true);
      ty += 116.0f * s;
   }
   h  = 50.0f * s;
   if (gi_draw.why.num)
      h += 34.0f * s + gi_draw.why.num * lh_t + (gi_draw.text.num ? 16.0f * s : 0.0f);
   if (gi_draw.text.num)
      h += 34.0f * s + gi_draw.text.num * lh_t;
   if (band)
   {
      /* long texts move together above the band */
      float most = 682.0f * s - ty;
      int lines  = gi_draw.why.num + gi_draw.text.num;
      if (h > most && lines)
      {
         lh_t -= (h - most) / lines;
         h     = most;
      }
      if (v->foot)
         gi_frame(v, 560.0f * s + in2, 690.0f * s, vw - 610.0f * s, 300.0f * s, s, true);
      else
      {
      gi_frame(v, 560.0f * s + in2, 690.0f * s, 488.0f * s, 300.0f * s, s, true);
      gi_frame(v, 1054.0f * s + in2, 690.0f * s, vw - 1104.0f * s, 300.0f * s, s, true);
      }
   }
   if (gi_draw.why.num || gi_draw.text.num)
      gi_frame(v, rx + in2, ty, rw, h, s, true);

   /* A picture of the game where nothing else is */
   sw = sh = 0.0f;
   {
      float room = bot - 18.0f * s - (ty + h + 18.0f * s) - 44.0f * s;
      if (room > 150.0f * s && !band)
      {
         if (room > 270.0f * s)
            room = 270.0f * s;
         gi_picture(v, v->title, 0.0f, 0.0f, 420.0f * s, room, &sw, &sh, false);
         if (sh > 0.0f)
            gi_frame(v, rx + in2 + rw - sw - 44.0f * s, bot - 18.0f * s - sh - 44.0f * s,
                  sw + 44.0f * s, sh + 44.0f * s, s, true);
      }
   }

   /* Signs, then the letters over them */
   for (pass = 0; pass < 2; pass++)
   {
      bool text = pass == 1;
      float tx  = rx + in2 + 40.0f * s;
      float yy;

      if (text)
         gi_flush(v);
      x = gi_fact(v, GI_S_YEAR,    g->year,    tx, y + 26.0f * s, s, text);
      x = gi_fact(v, GI_S_GENRE,   g->genre,   x,  y + 26.0f * s, s, text);
      x = gi_fact(v, GI_S_PLAYERS, gi_players(v, g->players, who, sizeof(who)), x,  y + 26.0f * s, s, text);
      if (band && *g->rating[0])
         x = gi_fact(v, GI_S_RATING, g->rating[0], x, y + 26.0f * s, s, text);
      if (v->band && !text)
      {
         gi_piece(v, GI_S_GOALS, 588.0f * s + in2, 712.0f * s, s, 1.0f);
         if (!v->sign)
            gi_piece(v, GI_S_CHALLENGES, 1078.0f * s + in2, 712.0f * s, s, 1.0f);
      }
      if (*g->modes)
      {
         float w = (float)gi_width(v->font_big, g->modes, strlen(g->modes));
         if (x + w < rx + in2 + rw - 20.0f * s)
            x = gi_fact(v, GI_S_MODES, g->modes, x, y + 26.0f * s, s, text);
      }
      if (*g->maker)
      {
         float w = (float)gi_width(v->font_big, g->maker, strlen(g->maker));
         if (x + w < rx + in2 + rw - 20.0f * s)
            gi_fact(v, GI_S_MAKER, g->maker, x, y + 26.0f * s, s, text);
      }
      if (rated)
      {
         float ry = y + 126.0f * s;
         if (!text)
            gi_piece(v, GI_S_RATING, tx, ry + 40.0f * s, s, 1.0f);
         x = tx + gi_d->rect[GI_S_RATING].w * s + 50.0f * s;
         for (i = 0; text && i < 2 && *g->rating[i]; i++)
         {
            int w  = gi_width(v->font_big, g->rating[i], strlen(g->rating[i]));
            int w2 = gi_width(v->font_small, g->rating_by[i], strlen(g->rating_by[i]));
            gi_text(v, v->font_big, g->rating[i], (int)x, (int)(ry + 24.0f * s), accent);
            gi_text(v, v->font_small, g->rating_by[i], (int)x,
                  (int)(ry + 54.0f * s), 0xD9DBE6);
            x += (w > w2 ? w : w2) + 56.0f * s;
         }
      }
      yy = ty + 26.0f * s;
      if (gi_draw.why.num)
      {
         if (!text)
            gi_piece(v, GI_S_WHY, tx, yy, s, 1.0f);
         yy += 32.0f * s;
         for (i = 0; i < gi_draw.why.num; i++, yy += lh_t)
            if (text)
               gi_text(v, v->font_text, gi_draw.why.line[i], (int)tx, (int)yy, 0xFFFFFF);
         yy += 16.0f * s;
      }
      if (gi_draw.text.num)
      {
         if (!text)
            gi_piece(v, GI_S_TEXT, tx, yy, s, 1.0f);
         yy += 32.0f * s;
         for (i = 0; i < gi_draw.text.num; i++, yy += lh_t)
            if (text)
               gi_text(v, v->font_text, gi_draw.text.line[i], (int)tx, (int)yy, 0xFFFFFF);
      }
      if (text)
         for (i = 0; i < gi_draw.level.num; i++)
         {
            const char *l = gi_draw.level.line[i];
            gi_text(v, v->font_small, l,
                  (int)(left + in1 + (lw - gi_width(v->font_small, l, strlen(l))) * 0.5f),
                  (int)(ly + lh - 76.0f * s + i * v->font_small->line_height * 1.1f), 0xE4E6F0);
         }
      if (!text)
      {
         const gi_rect_t *f = &gi_d->rect[GI_FACE + level - 1];
         const gi_rect_t *n = &gi_d->rect[GI_NAME + level - 1];
         float room = lh - 236.0f * s;  /* sign, lamps, name, two lines */
         float fs   = room / (float)(f->h ? f->h : 1);
         float pop  = gi_bounce((tg - 0.1f) / 0.4f);
         float beat = sinf(tg * (2.6f + level * 0.9f));
         float fx, fy, k;
         if (fs > s)
            fs = s;
         if (fs < 0.0f)
            fs = 0.0f;
         k  = fs * (0.25f + 0.75f * pop);
         fx = left + in1 + lw * 0.5f;
         fy = ly + 58.0f * s + room;      /* the feet */
         gi_piece(v, GI_S_LEVEL, fx - gi_d->rect[GI_S_LEVEL].w * s * 0.5f,
               ly + 24.0f * s, s, 1.0f);
         {
            float w = f->w * k * (1.0f - beat * 0.018f);
            float o = f->h * k * (1.0f + beat * 0.025f);
            /* the end boss cannot stand still, the veteran can */
            float q = g->level == 5 ? sinf(t * 31.0f) * 1.6f * s
                    : g->level == 4 ? sinf(t * 43.0f) * 2.2f * s : 0.0f;
            gi_put(v, f->x, f->y, f->w, f->h, fx - w * 0.5f + q, fy - o, w, o,
                  level == 2 ? beat * 0.03f : 0.0f, false, pop > 1.0f ? 1.0f : pop);
         }
         for (i = 0; i < GI_LEVELS; i++)
         {
            const gi_rect_t *b = &gi_d->rect[i < g->level ? GI_FULL + i : GI_EMPTY];
            float p  = gi_bounce((tg - 0.35f - i * 0.09f) / 0.3f);
            float bx = fx + (i - 2) * 48.0f * s;
            if (i >= g->level)
               p = 1.0f;
            gi_put(v, b->x, b->y, b->w, b->h, bx - b->w * s * p * 0.5f,
                  fy + 30.0f * s - b->h * s * p * 0.5f, b->w * s * p, b->h * s * p,
                  0.0f, false, 1.0f);
         }
         if (g->level)
            gi_put(v, n->x, n->y, n->w, n->h, fx - n->w * s * 0.5f, fy + 56.0f * s,
               n->w * s, n->h * s, 0.0f, false, 1.0f);
      }
   }
   if (ch > 0.0f)
      gi_picture(v, v->cover, left + in1 + lw * 0.5f, y + 22.0f * s,
            lw - 60.0f * s, 300.0f * s, &cw, &ch, true);
   if (sh > 0.0f)
      gi_picture(v, v->title, rx + in2 + rw - 22.0f * s - sw * 0.5f,
            bot - 40.0f * s - sh, 420.0f * s, sh, &sw, &sh, true);
   gi_draw_players(v, left + in1 + lw * 0.5f, ch > 0.0f ? y + 4.0f * s : ly + lh - 4.0f * s, s);
   gi_draw_mods(v, left + in1 + lw * 0.5f, ch > 0.0f ? y + ch + 44.0f * s : ly + 4.0f * s, s);
}

bool menu_game_info_band(int *sign, uint32_t *accent, float *clock)
{
   gi_d = &gi_page;
   gfx_surface_t *tex = GI_TAKE(gi_page.tex);
   if (!GFX_SURFACE_HANDLE(tex) || !gi_draw.g.serial)
      return false;
   *sign   = gi_d->rect[GI_S_GOALS].w;
   *accent = gi_page.accent;
   *clock  = (float)(cpu_features_get_time_usec() - gi_draw.t_game) / 1000000.0f;
   return true;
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
   gfx_surface_t *tex = GI_TAKE(gi_page.tex);
   bool skin     = GFX_SURFACE_HANDLE(tex) != 0;

   if (vw < 640 || width < 200)
      return;
   gi_d = &gi_page;
   if (skin)
      width      = (int)((float)vw - 688.0f * s);

   if (     front->serial != gi_draw.g.serial
         || gi_draw.font_gen != font_driver_get_generation()
         || gi_draw.width    != width)
   {
      if (front->serial != gi_draw.g.serial || gi_draw.opened != gi_opened)
         gi_draw.t_game = cpu_features_get_time_usec();
      gi_draw.g        = *front;
      gi_draw.width    = width;
      gi_draw.narrow   = width / 2 - (int)(30 * s);
      gi_draw.font_gen = font_driver_get_generation();
      gi_wrap(&gi_draw.why,   v->font_text,  gi_draw.g.why,        width, 4);
      gi_wrap(&gi_draw.text,  v->font_text,  gi_draw.g.text,       width, GI_LINES);
      gi_wrap(&gi_draw.level, v->font_small, skin && !gi_draw.g.level
            ? "Noch nicht eingestuft" : gi_draw.g.level_text,
            skin ? (int)(390.0f * s) : *gi_draw.g.rating[0] ? gi_draw.narrow : width, 2);
   }
   if (gi_draw.opened != gi_opened)
   {
      gi_draw.opened = gi_opened;
      gi_draw.t_open = cpu_features_get_time_usec();
      gi_draw.t_game = gi_draw.t_open;
   }
   g = &gi_draw.g;
   if (skin && g->serial)
   {
      gi_draw_skin(v, tex);
      return;
   }
   if (v->bare || !v->color)
      return;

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
      char who[16];
      int n = 0;
      if (*g->year)    { head[n] = "JAHR";     val[n++] = g->year; }
      if (*g->genre)   { head[n] = "GENRE";    val[n++] = g->genre; }
      if (*gi_players(v, g->players, who, sizeof(who)))
                       { head[n] = "SPIELER";  val[n++] = gi_players(v, g->players, who, sizeof(who)); }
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

/* ---- the title ----
 *
 * The first picture of the evening, behind "who plays?": the whole screen is
 * the world of one console, every few seconds the next one comes in blocks,
 * the figures of all of them run past, and the name stands above, each letter
 * from another machine. Pictures: retrorama/stil, retrorama/titel/name.png. */
#define TI_LETTERS    9
#define TI_STAY       6500000   /* a world */
#define TI_WIPE       900000    /* the next one comes */
#define TI_CARDS      2600000   /* the scene alone, at most */
#define TI_COLS       24
#define TI_ROWS       13

static const char * const ti_worlds[] = {
   "snes", "md", "n64", "nes", "arc", "gb", "gba", "dc", "atari", "ps1", "gc", "sms", "ds"};
static const char * const ti_runs[] = {
   "held", "roboter", "flug-geist", "katze", "ritter", "pinguin", "soldat",
   "kart", "block", "agent", "flug-raumschiff", "kaempfer", "ball"};
#define TI_WORLDS ((int)ARRAY_SIZE(ti_worlds))
#define TI_RUNS   ((int)ARRAY_SIZE(ti_runs))

typedef struct
{
   gfx_surface_t *now, *next;
   retro_time_t since;          /* up since */
   retro_time_t wipe;           /* the next one comes since, 0: not yet */
   retro_time_t start;
   retro_time_t cards;          /* who plays: on the screen since */
} ti_scene_t;

static ti_scene_t ti_m;                /* the main thread's own */
static ti_scene_t ti_slot[3];
static retro_atomic_int_t ti_front;
static gfx_surface_t *ti_name;
static gfx_surface_t *ti_run[ARRAY_SIZE(ti_runs)];
static int ti_world;

static void ti_publish(void)
{
   int slot      = (retro_atomic_load_acquire_int(&ti_front) + 1) % 3;
   ti_slot[slot] = ti_m;
   retro_atomic_store_release_int(&ti_front, slot);
}

static void ti_load_world(gfx_surface_t **slot)
{
   char sub[64];
   snprintf(sub, sizeof(sub), "stil/%s-grund.png", ti_worlds[ti_world]);
   gi_submit(slot, sub);
}

static void ti_end(void)
{
   int i;
   gfx_surface_t *now = ti_m.now, *next = ti_m.next;
   memset(&ti_m, 0, sizeof(ti_m));
   ti_publish();
   gi_retire(&now);
   gi_retire(&next);
   gi_retire(&ti_name);
   for (i = 0; i < TI_RUNS; i++)
      gi_retire(&ti_run[i]);
}

void menu_title_render(bool shown, bool hurry)
{
   char path[PATH_MAX_LENGTH];
   retro_time_t t = cpu_features_get_time_usec();
   if (!shown)
   {
      if (ti_m.start)
         ti_end();
      return;
   }
   if (!ti_m.start)
   {
      int i;
      gi_dir(path, sizeof(path), "titel/name.png");
      if (!path_is_valid(path))
         return;
      ti_m.start = t;
      ti_world   = (int)((t / 1000) % TI_WORLDS);
      ti_load_world(&ti_m.now);
      gi_submit(&ti_name, "titel/name.png");
      for (i = 0; i < TI_RUNS; i++)
      {
         char sub[64];
         snprintf(sub, sizeof(sub), "stil/laeufer/%s.png", ti_runs[i]);
         gi_submit(&ti_run[i], sub);
      }
   }
   if (!ti_m.since)
   {
      /* the clock starts with the first picture, not with the wish for it */
      if (!GFX_SURFACE_HANDLE(ti_m.now) && t - ti_m.start < 3000000)
      {
         ti_publish(); /* there is a title, only not yet */
         return;
      }
      ti_m.since = t;
      ti_m.start = t;
   }
   if (!ti_m.cards && (hurry || t - ti_m.start > TI_CARDS))
      ti_m.cards = t;
   if (!ti_m.next)
   {
      if (t - ti_m.since > TI_STAY / 2)
      {
         ti_world = (ti_world + 1) % TI_WORLDS;
         ti_load_world(&ti_m.next);
      }
   }
   else if (!ti_m.wipe)
   {
      if (t - ti_m.since > TI_STAY && GFX_SURFACE_HANDLE(ti_m.next))
         ti_m.wipe = t;
   }
   else if (t - ti_m.wipe > TI_WIPE + 100000)
   {
      gfx_surface_t *old = ti_m.now;
      ti_m.now   = ti_m.next;
      ti_m.next  = NULL;
      ti_m.wipe  = 0;
      ti_m.since = t;
      ti_publish();
      gi_retire(&old);
   }
   ti_publish();
}

bool menu_title_cards(void)
{
   return !ti_m.start || ti_m.cards;
}

/* The picture fills the screen and drifts a little to the side */
static void ti_view(const menu_game_info_view_t *v, gfx_surface_t *w, float t,
      float *sx, float *sw, float *th)
{
   float tw = (float)VIDEO_SCALE_W(w->dims);
   float vw = (float)VIDEO_SCALE_W(v->video_dims);
   float vh = (float)VIDEO_SCALE_H(v->video_dims);
   *th      = (float)VIDEO_SCALE_H(w->dims);
   *sw      = *th * vw / vh;
   if (*sw > tw)
      *sw   = tw;
   *sx      = (tw - *sw) * (0.5f - 0.5f * cosf(t * 0.22f));
}

bool menu_title_draw(const menu_game_info_view_t *v, float *cards)
{
   ti_scene_t c       = ti_slot[retro_atomic_load_acquire_int(&ti_front)];
   gfx_surface_t *nam = GI_TAKE(ti_name);
   retro_time_t now   = cpu_features_get_time_usec();
   float vw           = (float)VIDEO_SCALE_W(v->video_dims);
   float vh           = (float)VIDEO_SCALE_H(v->video_dims);
   float s            = vh / 1080.0f;
   float t            = (float)(now - c.start) / 1000000.0f;
   float sx, sw, th;
   int i;

   /* 0: there is no title */
   *cards = !c.start ? 0.0f : c.cards ? (float)(now - c.cards) / 1000000.0f + 0.001f : -1.0f;
   if (!c.since || !GFX_SURFACE_HANDLE(c.now))
      return false;

   ti_view(v, c.now, t, &sx, &sw, &th);
   gi_begin(c.now, (float)VIDEO_SCALE_W(c.now->dims), th);
   gi_put(v, sx, 0.0f, sw, th, 0.0f, 0.0f, vw, vh, 0.0f, false, 1.0f);
   gi_flush(v);

   if (c.wipe && c.next && GFX_SURFACE_HANDLE(c.next))
   {
      /* blocks, from the lower left to the upper right, some of them early */
      float w = (float)(now - c.wipe) / (float)TI_WIPE;
      ti_view(v, c.next, t, &sx, &sw, &th);
      gi_begin(c.next, (float)VIDEO_SCALE_W(c.next->dims), th);
      for (i = 0; i < TI_COLS * TI_ROWS; i++)
      {
         int x    = i % TI_COLS, y = i / TI_COLS;
         float at = ((float)x / TI_COLS * 0.7f + (float)(TI_ROWS - 1 - y) / TI_ROWS * 0.3f) * 0.75f
                  + (float)((x * 37 + y * 91) % 17) / 17.0f * 0.25f;
         if (w < at)
            continue;
         if (gi_strip.num + 6 > GI_STRIP)
            gi_flush(v);
         gi_put(v, sx + sw * x / TI_COLS, th * y / TI_ROWS, sw / TI_COLS, th / TI_ROWS,
               vw * x / TI_COLS, vh * y / TI_ROWS, vw / TI_COLS, vh / TI_ROWS, 0.0f, false, 1.0f);
      }
      gi_flush(v);
   }

   /* The parade: all of them, one behind the other, again and again */
   {
      float gap = 330.0f * s;
      float len = gap * TI_RUNS;
      for (i = 0; i < TI_RUNS; i++)
      {
         gfx_surface_t *r = GI_TAKE(ti_run[i]);
         float x, tw, fw, up = 96.0f * s;
         if (!GFX_SURFACE_HANDLE(r))
            continue;
         tw = (float)VIDEO_SCALE_W(r->dims);
         th = (float)VIDEO_SCALE_H(r->dims);
         fw = tw / 6.0f;
         x  = fmodf(t * 250.0f * s - (float)i * gap + len * 8.0f, len) - 300.0f * s;
         if (x > vw)
            continue;
         if (!strncmp(ti_runs[i], "flug-", 5))
            up += (84.0f + 24.0f * sinf(t * 2.7f + i)) * s;
         gi_begin(r, tw, th);
         gi_put(v, fw * ((int)(t * 12.0f + i) % 6), 0.0f, fw, th, x, vh - up - th * s,
               fw * s, th * s, 0.0f, false, 1.0f);
         gi_flush(v);
      }
   }

   /* The name: the letters fall in one after the other, then a wave goes through */
   if (GFX_SURFACE_HANDLE(nam))
   {
      float tw = (float)VIDEO_SCALE_W(nam->dims) / TI_LETTERS;
      /* it makes room for the cards */
      float k  = *cards < 0.0f ? 0.0f : gi_bounce(*cards / 0.5f);
      float z  = s * (1.0f - 0.38f * k);
      float y0 = (190.0f - 172.0f * k) * s;
      th = (float)VIDEO_SCALE_H(nam->dims);
      gi_begin(nam, tw * TI_LETTERS, th);
      for (i = 0; i < TI_LETTERS; i++)
      {
         float in = gi_bounce((t - 0.12f - i * 0.09f) / 0.5f);
         float wv = fmodf(t, 4.0f) - 2.0f - i * 0.07f;
         float up = wv > 0.0f && wv < 0.4f ? sinf(wv / 0.4f * 3.14159f) : 0.0f;
         gi_put(v, tw * i, 0.0f, tw, th, vw * 0.5f + ((float)i - TI_LETTERS * 0.5f) * tw * z,
               y0 - (1.0f - in) * 560.0f * s - up * 34.0f * z, tw * z, th * z,
               up * 0.06f, false, 1.0f);
      }
      gi_flush(v);
   }
   return true;
}

/* ---- the dress around a game that loads or rests ---- */

static bool gi_dress_load(gi_dress_t *d, const char *art, const char *content, int *level)
{
   static const struct { const char *art, *skin, *db; } console[] = {
      {"snes", "snes",  "Nintendo - Super Nintendo Entertainment System"},
      {"nes",  "nes",   "Nintendo - Nintendo Entertainment System"},
      {"n64",  "n64",   "Nintendo - Nintendo 64"},
      {"gc",   "gc",    "Nintendo - GameCube"},
      {"gba",  "gba",   "Nintendo - Game Boy Advance"},
      {"gb",   "gb",    "Nintendo - Game Boy"},
      {"gbc",  "gb",    "Nintendo - Game Boy Color"},
      {"ds",   "ds",    "Nintendo - Nintendo DS"},
      {"md",   "md",    "Sega - Mega Drive - Genesis"},
      {"32x",  "md",    "Sega - 32X"},
      {"ms",   "sms",   "Sega - Master System - Mark III"},
      {"gg",   "gg",    "Sega - Game Gear"},
      {"pce",  "pce",   "NEC - PC Engine - TurboGrafx 16"},
      {"ngp",  "ngp",   "SNK - Neo Geo Pocket Color"},
      {"vb",   "vb",    "Nintendo - Virtual Boy"},
      {"dc",   "dc",    "Sega - Dreamcast"},
      {"ps1",  "ps1",   "Sony - PlayStation"},
      {"psp",  "ps1",   "Sony - PlayStation Portable"},
      {"arc",  "arc",   "FBNeo - Arcade Games"},
      {"a26",  "atari", "Atari - 2600"},
      {"a78",  "atari", "Atari - 7800"},
      {"lynx", "atari", "Atari - Lynx"}};
   /* The game that loads is the one that rests under the menu later: its record is read once */
   static game_info_t g;
   static char g_key[384];
   unsigned i;
   for (i = 0; i < ARRAY_SIZE(console); i++)
      if (string_is_equal(console[i].art, art))
         break;
   if (i == ARRAY_SIZE(console))
   {
      gi_unload_skin(d);
      return false;
   }
   gi_load_skin_name(d, console[i].skin);
   if (!*d->skin)
      return false;
   if (!content || !*content)
   {
      memset(&g, 0, sizeof(g));
      g_key[0] = '\0';
   }
   else
   {
      char stem[256];
      char key[384];
      menu_game_info_stem(stem, sizeof(stem), content);
      snprintf(key, sizeof(key), "%s|%s", console[i].db, stem);
      if (string_is_equal(key, g_key))
      {
         gi_load_runner(d, &g);
         if (level)
            *level = g.level;
         return true;
      }
      strlcpy(g_key, key, sizeof(g_key));
      memset(&g, 0, sizeof(g));
      gi_load_index(console[i].db);
      gi_read(&g, stem);
      if (!*gi_key) /* the page is not up: nobody else needs the file */
      {
         free(gi_idx);
         free(gi_txt);
         gi_idx     = NULL;
         gi_txt     = NULL;
         gi_txt_len = 0;
         gi_db[0]   = '\0';
      }
   }
   gi_load_runner(d, &g);
   if (level)
      *level = g.level;
   return true;
}

bool menu_dress_load(const char *art, const char *content)
{
   return gi_dress_load(&gi_game, art, content, NULL);
}

void menu_dress_free(void)
{
   gi_unload_skin(&gi_game);
}

static bool gi_dress_backdrop(const gi_dress_t *d, const menu_game_info_view_t *v, float alpha)
{
   gfx_surface_t *back = GI_TAKE(((gi_dress_t*)d)->back);
   float vw = (float)VIDEO_SCALE_W(v->video_dims);
   float vh = (float)VIDEO_SCALE_H(v->video_dims);
   float tw, th, sw;
   if (!GFX_SURFACE_HANDLE(back))
      return false;
   tw = (float)VIDEO_SCALE_W(back->dims);
   th = (float)VIDEO_SCALE_H(back->dims);
   sw = th * vw / vh;
   if (sw > tw)
      sw = tw;
   gi_begin(back, tw, th);
   gi_put(v, (tw - sw) * 0.5f, 0.0f, sw, th, 0.0f, 0.0f, vw, vh, 0.0f, false, alpha);
   gi_flush(v);
   return true;
}

/* Through the picture in @cross seconds, @every so often, the feet @up above the lower edge */
static void gi_dress_runner(const gi_dress_t *d, const menu_game_info_view_t *v, float t, float cross, float every, float up, float alpha)
{
   gfx_surface_t *run = GI_TAKE(((gi_dress_t*)d)->run);
   float vw = (float)VIDEO_SCALE_W(v->video_dims);
   float vh = (float)VIDEO_SCALE_H(v->video_dims);
   float s  = vh / 1080.0f;
   float tw, th, fw, at;
   if (!GFX_SURFACE_HANDLE(run) || t < 0.0f)
      return;
   tw = (float)VIDEO_SCALE_W(run->dims);
   th = (float)VIDEO_SCALE_H(run->dims);
   fw = tw / 6.0f;
   at = (t - floorf(t / every) * every) / cross;
   if (at >= 1.0f)
      return;
   up = up * s;
   if (!strncmp(d->runner, "flug-", 5))
      up += (70.0f + 24.0f * sinf(t * 2.7f)) * s;
   gi_begin(run, tw, th);
   gi_put(v, fw * ((int)(t * 13.0f) % 6), 0.0f, fw, th, at * (vw + fw * s * 2.0f) - fw * s,
         vh - up - th * s, fw * s, th * s, 0.0f, false, alpha);
   gi_flush(v);
}

static bool gi_dress_frame(const gi_dress_t *d, const menu_game_info_view_t *v, float x, float y, float w, float h, float alpha)
{
   gfx_surface_t *tex = GI_TAKE(((gi_dress_t*)d)->tex);
   menu_game_info_view_t f = *v;
   if (!GFX_SURFACE_HANDLE(tex))
      return false;
   f.alpha = alpha;
   gi_d    = d;
   gi_begin(tex, (float)VIDEO_SCALE_W(tex->dims), (float)VIDEO_SCALE_H(tex->dims));
   gi_frame(&f, x, y, w, h, (float)VIDEO_SCALE_H(v->video_dims) / 1080.0f, true);
   gi_flush(&f);
   return true;
}

uint32_t menu_dress_accent(void)
{
   return gi_game.accent;
}

bool menu_dress_backdrop(const menu_game_info_view_t *v, float alpha)
{
   return gi_dress_backdrop(&gi_game, v, alpha);
}

void menu_dress_runner(const menu_game_info_view_t *v, float t, float cross, float up, float alpha)
{
   gi_dress_runner(&gi_game, v, t, cross, cross, up, alpha);
}

bool menu_dress_frame(const menu_game_info_view_t *v, float x, float y, float w, float h, float alpha)
{
   return gi_dress_frame(&gi_game, v, x, y, w, h, alpha);
}

/* ---- the menu over a game: it rests in the world of its console ---- */

static char gi_rest_key[PATH_MAX_LENGTH];
static gfx_surface_t *gi_rest_sign;
static gfx_surface_t *gi_rest_icons;   /* the tiles' symbols, a row of squares; no file: no tiles */
static int gi_rest_level;
static retro_time_t gi_rest_since;

/* The console by the core that runs; some cores are several machines */
static const char *gi_core_art(const char *core, const char *content)
{
   static const char * const cores[][2] = {
      {"snes9x", "snes"}, {"nestopia", "nes"}, {"mupen64plus", "n64"}, {"gambatte", "gb"},
      {"mgba", "gba"}, {"desmume", "ds"}, {"melonds", "ds"}, {"swanstation", "ps1"},
      {"ppsspp", "psp"}, {"genesis_plus_gx", "md"}, {"picodrive", "32x"}, {"flycast", "dc"},
      {"fbneo", "arc"}, {"fbalpha", "arc"}, {"mame", "arc"}, {"stella", "a26"},
      {"prosystem", "a78"}, {"handy", "lynx"}, {"dolphin", "gc"},
      {"mednafen_pce", "pce"}, {"mednafen_ngp", "ngp"}, {"mednafen_vb", "vb"}};
   const char *base = path_basename(core);
   const char *ext  = path_get_extension(content);
   unsigned i;
   for (i = 0; i < ARRAY_SIZE(cores); i++)
      if (!strncmp(base, cores[i][0], strlen(cores[i][0])))
      {
         if (string_is_equal(cores[i][1], "md") && (string_is_equal_noncase(ext, "sms")
                  || strstr(content, "MasterSystem")))
            return "ms";
         if (string_is_equal(cores[i][1], "md") && string_is_equal_noncase(ext, "gg"))
            return "gg";
         return cores[i][1];
      }
   return "";
}

static const char *gi_rest_art = "";

const char *menu_rest_art(void)
{
   return gi_rest_art;
}

static void gi_rest_end(void)
{
   gi_rest_art    = "";
   gi_unload_skin(&gi_rest);
   gi_retire(&gi_rest_sign);
   gi_retire(&gi_rest_icons);
   gi_rest_key[0] = '\0';
}

void menu_rest_render(bool on, const char *core, const char *content)
{
   char sub[64];
   if (!on || !core || !*core || !content)
   {
      if (*gi_rest_key)
         gi_rest_end();
      return;
   }
   if (string_is_equal(gi_rest_key, content) || (!*content && *gi_rest_key))
      return;
   strlcpy(gi_rest_key, *content ? content : "-", sizeof(gi_rest_key));
   gi_rest_level = 0;
   gi_rest_since = cpu_features_get_time_usec();
   if (!gi_dress_load(&gi_rest, gi_core_art(core, content), content, &gi_rest_level))
      return;
   gi_rest_art = gi_core_art(core, content);
   snprintf(sub, sizeof(sub), "titel/pause-%s.png", gi_rest.skin);
   gi_submit(&gi_rest_sign, sub);
   {
      char path[PATH_MAX_LENGTH];
      gi_dir(path, sizeof(path), "titel/kacheln.png");
      if (path_is_valid(path))
         gi_submit(&gi_rest_icons, "titel/kacheln.png");
   }
}

/* Main thread. Another one each time the menu comes up over a game */
retro_time_t menu_rest_opened(void)
{
   return gi_rest_since;
}

/* Main thread */
bool menu_rest_tiles(void)
{
   return gi_rest_icons != NULL;
}

/* Drawing thread. The symbol @cell of the row; @frame: the console's frame around @x .. @h */
void menu_rest_icon(const menu_game_info_view_t *v, unsigned cell, float x, float y, float size)
{
   gfx_surface_t *icons = GI_TAKE(gi_rest_icons);
   float c;
   if (!GFX_SURFACE_HANDLE(icons))
      return;
   c = (float)VIDEO_SCALE_H(icons->dims);
   gi_begin(icons, (float)VIDEO_SCALE_W(icons->dims), c);
   gi_put(v, c * cell + 1.0f, 1.0f, c - 2.0f, c - 2.0f, x, y, size, size, 0.0f, false, 1.0f); /* nothing of the neighbour */
   gi_flush(v);
}

void menu_rest_frame(const menu_game_info_view_t *v, float x, float y, float w, float h, float scale)
{
   gfx_surface_t *tex = GI_TAKE(gi_rest.tex);
   if (!GFX_SURFACE_HANDLE(tex))
      return;
   gi_d = &gi_rest;
   gi_begin(tex, (float)VIDEO_SCALE_W(tex->dims), (float)VIDEO_SCALE_H(tex->dims));
   gi_frame(v, x, y, w, h, scale * (float)VIDEO_SCALE_H(v->video_dims) / 1080.0f, false);
   gi_flush(v);
}

bool menu_rest_ready(void)
{
   gfx_surface_t *back = GI_TAKE(gi_rest.back);
   gfx_surface_t *tex  = GI_TAKE(gi_rest.tex);
   return GFX_SURFACE_HANDLE(back) && GFX_SURFACE_HANDLE(tex);
}

void menu_rest_draw(const menu_game_info_view_t *v, float x, float y, float w, float h,
      bool side)
{
   gfx_surface_t *sign = GI_TAKE(gi_rest_sign);
   gfx_surface_t *tex  = GI_TAKE(gi_rest.tex);
   float vw   = (float)VIDEO_SCALE_W(v->video_dims);
   float vh   = (float)VIDEO_SCALE_H(v->video_dims);
   float s    = vh / 1080.0f;
   float t    = (float)(cpu_features_get_time_usec() - gi_rest_since) / 1000000.0f;
   float left = x + w + 24.0f * s;
   float room = vw - left - 24.0f * s;
   float mid  = left + room * 0.5f;
   int i;

   gi_dress_backdrop(&gi_rest, v, v->alpha);
   gi_dress_runner(&gi_rest, v, t - 1.2f, 4.5f, 14.0f, 96.0f, v->alpha);
   gi_dress_frame(&gi_rest, v, x, y, w, h, v->alpha);
   if (!side)
      return;
   if (GFX_SURFACE_HANDLE(tex))
   {
      /* who has reached this level of the game waits */
      const gi_rect_t *f = &gi_rest.rect[GI_FACE + (gi_rest_level ? gi_rest_level : 2) - 1];
      float beat = sinf(t * 2.4f);
      float k    = 1.25f * s * (0.3f + 0.7f * gi_bounce((t - 0.15f) / 0.4f));
      float fw   = f->w * k * (1.0f - beat * 0.018f);
      float fh   = f->h * k * (1.0f + beat * 0.025f);
      gi_begin(tex, (float)VIDEO_SCALE_W(tex->dims), (float)VIDEO_SCALE_H(tex->dims));
      gi_put(v, f->x, f->y, f->w, f->h, mid - fw * 0.5f, vh - 112.0f * s - fh, fw, fh, 0.0f, false, 1.0f);
      gi_flush(v);
   }
   if (GFX_SURFACE_HANDLE(sign))
   {
      float tw = (float)VIDEO_SCALE_W(sign->dims) / 5.0f;
      float th = (float)VIDEO_SCALE_H(sign->dims);
      float z  = room / (tw * 5.0f);
      if (z > 0.72f * s)
         z = 0.72f * s;
      gi_begin(sign, tw * 5.0f, th);
      for (i = 0; i < 5; i++)
      {
         float in = gi_bounce((t - i * 0.05f) / 0.35f);
         gi_put(v, tw * i, 0.0f, tw, th, mid + ((float)i - 2.5f) * tw * z,
               150.0f * s + sinf(t * 2.0f - i * 0.6f) * 9.0f * s - (1.0f - in) * 420.0f * s,
               tw * z, th * z, 0.0f, false, 1.0f);
      }
      gi_flush(v);
   }
}
