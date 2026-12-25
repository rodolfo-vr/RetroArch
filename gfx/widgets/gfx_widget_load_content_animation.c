/*  RetroArch - A frontend for libretro.
 *  Copyright (C) 2014-2017 - Jean-André Santoni
 *  Copyright (C) 2015-2018 - Andre Leiradella
 *  Copyright (C) 2018-2020 - natinusala
 *  Copyright (C) 2019-2020 - James Leaver
 *
 *  RetroArch is free software: you can redistribute it and/or modify it under the terms
 *  of the GNU General Public License as published by the Free Software Found-
 *  ation, either version 3 of the License, or (at your option) any later version.
 *
 *  RetroArch is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY;
 *  without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR
 *  PURPOSE.  See the GNU General Public License for more details.
 *
 *  You should have received a copy of the GNU General Public License along with RetroArch.
 *  If not, see <http://www.gnu.org/licenses/>.
 */

#include <stdlib.h>

#include <string/stdstring.h>
#include <file/file_path.h>

#include "../gfx_widgets.h"
#include "../gfx_animation.h"
#include "../gfx_display.h"
#include "../../core_info.h"
#include "../../playlist.h"
#include "../../paths.h"

#ifdef HAVE_MENU
#include "../../menu/menu_driver.h"
#include "../../menu/menu_system_style.h"
#include "../../menu/menu_game_info.h"
#include "../../tasks/task_content.h"
#include "../../runloop.h"
#include <features/features_cpu.h>
#include <playlists/label_sanitization.h>
#include <compat/strl.h>
#include <queues/mpsc_stack.h>
#endif

#define LOAD_CONTENT_ANIMATION_FADE_IN_DURATION   466.0f
#define LOAD_CONTENT_ANIMATION_SLIDE_DURATION     666.0f
#define LOAD_CONTENT_ANIMATION_WAIT_DURATION      1000.0f
#define LOAD_CONTENT_ANIMATION_FADE_OUT_DURATION  433.0f

/* Widget state */

enum gfx_widget_load_content_animation_status
{
   GFX_WIDGET_LOAD_CONTENT_IDLE = 0,
   GFX_WIDGET_LOAD_CONTENT_BEGIN,
   GFX_WIDGET_LOAD_CONTENT_FADE_IN,
   GFX_WIDGET_LOAD_CONTENT_SLIDE,
   GFX_WIDGET_LOAD_CONTENT_WAIT,
   GFX_WIDGET_LOAD_CONTENT_FADE_OUT
};

struct gfx_widget_load_content_animation_state
{
   /* Hot fields - accessed every frame in _frame() */
   gfx_display_t *p_disp;
   gfx_surface_t *icon_texture;
   unsigned bg_shadow_height;
   unsigned margin_shadow_width;
   unsigned icon_size;
   unsigned content_name_color;
   unsigned system_name_color;
   unsigned content_name_width;
   unsigned system_name_width;

   unsigned bg_width;
   unsigned bg_height;

   float timer;      /* float alignment */
   float bg_x;
   float bg_y;
   float alpha;
   float slide_offset;
   float bg_shadow_top_y;
   float bg_shadow_bottom_y;
   float margin_shadow_left_x;
   float margin_shadow_right_x;
   float icon_x_start;
   float icon_x_end;
   float icon_y;

   float text_x_start;
   float text_x_end;
   float content_name_y;
   float system_name_y;

   float bg_alpha;
   float bg_underlay_alpha;
   float bg_shadow_alpha;

   float bg_color[16];
   float bg_underlay_color[16];
   float bg_shadow_top_color[16];
   float bg_shadow_bottom_color[16];
   float margin_shadow_left_color[16];
   float margin_shadow_right_color[16];
   float icon_color[16];

   enum gfx_widget_load_content_animation_status status;

   size_t content_name_len;
   size_t system_name_len;

   bool has_icon;

   /* Read progress as a percentage, drawn after the content name.
    * -1 means "no progress to show": the state for a load that did
    * not stream its content in ahead of time, and the state this
    * widget has always been in.  Read every frame while a load is
    * streaming, so it belongs with the hot fields rather than the
    * cold ones below. */
   int8_t progress;

   /* Cold fields - only touched at startup/layout, not per-frame.
    * Kept at end to avoid polluting cache lines used by _frame(). */
   char content_name[512];
   char system_name[512];
   char icon_directory[DIR_MAX_LENGTH];
   char icon_file[NAME_MAX_LENGTH];

   char icon_path[PATH_MAX_LENGTH];
};

typedef struct gfx_widget_load_content_animation_state gfx_widget_load_content_animation_state_t;

static gfx_widget_load_content_animation_state_t p_w_load_content_animation_st = {
   NULL,                               /* p_disp */
   NULL,                               /* icon_texture */
   0,                                  /* bg_shadow_height */
   0,                                  /* margin_shadow_width */
   0,                                  /* icon_size */
   0xE0E0E0FF,                         /* content_name_color */
   0xCFCFCFFF,                         /* system_name_color */
   0,                                  /* content_name_width */
   0,                                  /* system_name_width */

   0,                                  /* bg_width */
   0,                                  /* bg_height */

   0.0f,                               /* timer */
   0.0f,                               /* bg_x */
   0.0f,                               /* bg_y */
   0.0f,                               /* alpha */
   0.0f,                               /* slide_offset */
   0.0f,                               /* bg_shadow_top_y */
   0.0f,                               /* bg_shadow_bottom_y */
   0.0f,                               /* margin_shadow_left_x */
   0.0f,                               /* margin_shadow_right_x */
   0.0f,                               /* icon_x_start */
   0.0f,                               /* icon_x_end */
   0.0f,                               /* icon_y */

   0.0f,                               /* text_x_start */
   0.0f,                               /* text_x_end */
   0.0f,                               /* content_name_y */
   0.0f,                               /* system_name_y */

   0.95f,                              /* bg_alpha */
   0.5f,                               /* bg_underlay_alpha */
   0.4f,                               /* bg_shadow_alpha */

   COLOR_HEX_TO_FLOAT(0x000000, 1.0f), /* bg_color */
   COLOR_HEX_TO_FLOAT(0x505050, 1.0f), /* bg_underlay_color */
   COLOR_HEX_TO_FLOAT(0x000000, 0.0f), /* bg_shadow_top_color */
   COLOR_HEX_TO_FLOAT(0x000000, 0.0f), /* bg_shadow_bottom_color */
   COLOR_HEX_TO_FLOAT(0x000000, 0.0f), /* margin_shadow_left_color */
   COLOR_HEX_TO_FLOAT(0x000000, 0.0f), /* margin_shadow_right_color */
   COLOR_HEX_TO_FLOAT(0xE0E0E0, 1.0f), /* icon_color */

   GFX_WIDGET_LOAD_CONTENT_IDLE,       /* status */

   0,                                  /* content_name_len */
   0,                                  /* system_name_len */

   false,                              /* has_icon */

   -1,                                 /* progress */

   {'\0'},                             /* content_name */
   {'\0'},                             /* system_name */
   {'\0'},                             /* icon_directory */
   {'\0'},                             /* icon_file */
   {'\0'}                              /* icon_path */
};

#if defined(HAVE_MENU) && defined(HAVE_OZONE)
/* ---- the loading screen of the theme "kino" ----
 *
 * A full screen in the light of the system: cover, title, system. It
 * comes up over the menu before the old session closes (the load waits
 * for it, see gfx_widget_load_content_covering()), stays over the
 * driver reinit and goes once the game has drawn some frames. */
#define KINO_LOAD_FADE_IN_US   180000
#define KINO_LOAD_READY_US     320000
#define KINO_LOAD_FADE_OUT_US  380000
#define KINO_LOAD_AFTER_US     500000
#define KINO_LOAD_AFTER_FRAMES 12
#define KINO_LOAD_FREE_FRAMES  20
#define KINO_LAUNCH_US         480000
#define KINO_LAUNCH_HOLD_US    4000000

static struct
{
   gfx_surface_t *base;
   gfx_surface_t *cover;
   gfx_surface_t *art;
   retro_time_t start;     /* card came up */
   retro_time_t loaded;    /* load seen through; 0 before */
   retro_time_t out;       /* fade out began; 0 before */
   unsigned frames;        /* since loaded */
   unsigned free_in;       /* main steps until the textures go */
   bool has_cover;
   bool dressed;           /* the picture of the console is ours to free */
   retro_time_t world;     /* it is there since; drawing thread */
   float color[3];
   bool active;
   void (*launch)(void);   /* another app is started once the card is up */
   char title[256];
   char system[64];
   char art_file[24];
   char cover_path[PATH_MAX_LENGTH];
   char content[PATH_MAX_LENGTH];
} kino_load;

static void kino_load_free_textures(void)
{
   gfx_surface_free(kino_load.base);
   gfx_surface_free(kino_load.cover);
   gfx_surface_free(kino_load.art);
   kino_load.base  = NULL;
   kino_load.cover = NULL;
   kino_load.art   = NULL;
   if (kino_load.dressed)
      menu_dress_free();
   kino_load.dressed = false;
}

static void kino_load_textures(void)
{
   char path[PATH_MAX_LENGTH];
   char file[64];
   bool rgba = gfx_surface_wants_rgba();

   kino_load.world   = 0;
   kino_load.dressed = menu_dress_load(kino_load.art_file, kino_load.content);
   /* the console's world comes instead of the light, one picture less to read */
   if (!kino_load.dressed)
   {
      menu_system_style_path(path, sizeof(path), "base.png");
      gfx_surface_submit_file(gfx_surface_still(&kino_load.base,
            TEXTURE_FILTER_LINEAR), path, rgba);
   }
   snprintf(file, sizeof(file), "art/%s.png",
         *kino_load.art_file ? kino_load.art_file : "app");
   menu_system_style_path(path, sizeof(path), file);
   gfx_surface_submit_file(gfx_surface_still(&kino_load.art,
         TEXTURE_FILTER_LINEAR), path, rgba);
   kino_load.has_cover = *kino_load.cover_path && path_is_valid(kino_load.cover_path);
   if (kino_load.has_cover)
      gfx_surface_submit_file(gfx_surface_still(&kino_load.cover,
            TEXTURE_FILTER_MIPMAP_LINEAR), kino_load.cover_path, rgba);
}

/* The video thread may still draw a frame of the card: its textures go
 * some frames later, in the main step. */
static void kino_load_stop(void)
{
   kino_load.active  = false;
   kino_load.launch  = NULL;
   kino_load.free_in = KINO_LOAD_FREE_FRAMES;
}

/* The card is up but not yet to be seen in full: the load waits. */
bool gfx_widget_load_content_covering(void)
{
   return kino_load.active && !kino_load.loaded
      && cpu_features_get_time_usec() - kino_load.start < KINO_LOAD_READY_US;
}

/* Main thread, once per frame, also when the video thread draws and
 * iterates the widgets: starting another app and freeing are its own. */
void gfx_widget_load_content_main_step(void)
{
   retro_time_t now;
   /* The menu is gone: so is what it drew over the game */
   menu_game_info_tick();
   if (!(menu_state_get_ptr()->flags & MENU_ST_FLAG_ALIVE))
      menu_rest_render(false, NULL, NULL);
   if (!kino_load.active)
   {
      if (kino_load.free_in && !--kino_load.free_in)
         kino_load_free_textures();
      return;
   }
   now = cpu_features_get_time_usec();
   if (kino_load.launch)
   {
      /* The other app comes up over this one: keep the card until then */
      if (now - kino_load.start >= KINO_LAUNCH_US)
      {
         void (*launch)(void) = kino_load.launch;
         kino_load.launch     = NULL;
         kino_load.loaded     = now + KINO_LAUNCH_HOLD_US;
         launch();
      }
      return;
   }
   if (!kino_load.loaded)
   {
      if (!task_content_is_loading())
      {
         kino_load.loaded = now;
         kino_load.frames = 0;
      }
      return;
   }
   kino_load.frames++;
   if (!kino_load.out)
   {
      if (     kino_load.frames >= KINO_LOAD_AFTER_FRAMES
            && now - kino_load.loaded >= KINO_LOAD_AFTER_US)
         kino_load.out = now;
   }
   else if (now - kino_load.out >= KINO_LOAD_FADE_OUT_US)
      kino_load_stop();
}

/* Splits @s where it gets wider than @room; returns the second line or NULL */
static char *kino_load_split(gfx_widget_font_data_t *font, char *s, float room)
{
   size_t cut = strlen(s);
   if (font_driver_get_message_width(font->font, s, cut, 1.0f) <= room)
      return NULL;
   /* a subtitle goes on the second line */
   {
      char *sub = strstr(s, " - ");
      if (sub && font_driver_get_message_width(font->font, s, sub - s, 1.0f) <= room)
      {
         *sub = '\0';
         return sub + 3;
      }
   }
   while (cut > 0)
   {
      do { cut--; } while (cut > 0 && s[cut] != ' ');
      if (cut && font_driver_get_message_width(font->font, s, cut, 1.0f) <= room)
      {
         s[cut] = '\0';
         return s + cut + 1;
      }
   }
   return NULL;
}

static float kino_load_text_width(gfx_widget_font_data_t *font_title,
      gfx_widget_font_data_t *font_text, float room)
{
   char line[300];
   char *second;
   float a, b = 0.0f, c;
   strlcpy(line, kino_load.title, sizeof(line));
   second = kino_load_split(font_title, line, room);
   a      = font_driver_get_message_width(font_title->font, line, strlen(line), 1.0f);
   if (second)
      b   = font_driver_get_message_width(font_title->font, second, strlen(second), 1.0f);
   c      = font_driver_get_message_width(font_text->font, kino_load.system,
         strlen(kino_load.system), 1.0f);
   if (b > a) a = b;
   if (c > a) a = c;
   return a > room ? room : a;
}

static void kino_load_frame(video_frame_info_t *video_info,
      dispgfx_widget_t *p_dispwidget, gfx_display_t *p_disp)
{
   int i;
   float col[16];
   float white[16];
   char line[300];
   retro_time_t now  = cpu_features_get_time_usec();
   unsigned dims     = video_info->dims;
   unsigned width    = VIDEO_SCALE_W(dims);
   unsigned height   = VIDEO_SCALE_H(dims);
   void *userdata    = video_info->userdata;
   uintptr_t base    = GFX_SURFACE_HANDLE(kino_load.base);
   uintptr_t cover   = kino_load.has_cover ? GFX_SURFACE_HANDLE(kino_load.cover) : 0;
   uintptr_t art     = GFX_SURFACE_HANDLE(kino_load.art);
   float unit        = (float)height / 1080.0f;
   float alpha       = kino_load.out
         ? 1.0f - (float)(now - kino_load.out) / KINO_LOAD_FADE_OUT_US
         : (float)(now - kino_load.start)      / KINO_LOAD_FADE_IN_US;
   float text_x      = (float)width * 0.5f;
   gfx_widget_font_data_t *font_title = &p_dispwidget->gfx_widget_fonts.title;
   gfx_widget_font_data_t *font_text  = &p_dispwidget->gfx_widget_fonts.regular;
   enum text_alignment align          = TEXT_ALIGN_CENTER;
   uint32_t text_alpha;
   float text_y;
   menu_game_info_view_t gv;
   bool dress = false;

   if (alpha > 1.0f)
      alpha = 1.0f;
   if (alpha <= 0.0f)
      return;
   text_alpha = (uint32_t)(alpha * 255.0f);

   for (i = 0; i < 4; i++)
   {
      col[i * 4 + 0] = 0.018f + kino_load.color[0] * 0.10f;
      col[i * 4 + 1] = 0.020f + kino_load.color[1] * 0.10f;
      col[i * 4 + 2] = 0.040f + kino_load.color[2] * 0.10f;
      col[i * 4 + 3] = alpha;
   }
   gfx_display_draw_quad(p_disp, userdata, dims, 0, 0, dims, dims, col, NULL);

   for (i = 0; i < 16; i++)
      white[i] = 1.0f;
   if (base)
   {
      for (i = 0; i < 4; i++)
      {
         col[i * 4 + 0] = kino_load.color[0] * 0.95f + 0.035f;
         col[i * 4 + 1] = kino_load.color[1] * 0.95f + 0.045f;
         col[i * 4 + 2] = kino_load.color[2] * 0.95f + 0.110f;
         col[i * 4 + 3] = alpha;
      }
      gfx_display_blend_begin(p_disp->dispctx, userdata);
      gfx_widgets_draw_icon(userdata, p_disp, dims, dims, base,
            0, 0, 0.0f, 1.0f, 0.0f, col);
      gfx_display_blend_end(p_disp->dispctx, userdata);
   }

   /* The world of the console over the plain light, as soon as it is there */
   memset(&gv, 0, sizeof(gv));
   gv.p_disp     = p_disp;
   gv.userdata   = userdata;
   gv.video_dims = dims;
   gv.alpha      = 1.0f;
   if (kino_load.dressed)
   {
      float t = (float)(now - kino_load.start) / 1000000.0f;
      float w = kino_load.world ? (float)(now - kino_load.world) / 120000.0f : 0.0f;
      if (w > 1.0f)
         w = 1.0f;
      if (w > alpha)
         w = alpha;
      if (menu_dress_backdrop(&gv, w))
      {
         if (!kino_load.world)
            kino_load.world = now;
         dress = true;
         menu_dress_runner(&gv, t - 0.15f, 3.4f, 26.0f, w);
      }
   }

   if (cover)
   {
      /* The cover left of the middle, the text beside it */
      unsigned tex_w = VIDEO_SCALE_W(kino_load.cover->dims);
      unsigned tex_h = VIDEO_SCALE_H(kino_load.cover->dims);
      float max_w    = 620.0f * unit;
      float max_h    = 640.0f * unit;
      float scale    = (tex_w && tex_h) ? max_h / (float)tex_h : 1.0f;
      float w, h, x, y;
      if ((float)tex_w * scale > max_w)
         scale       = max_w / (float)tex_w;
      w              = (float)tex_w * scale;
      h              = (float)tex_h * scale;
      x              = ((float)width - (w + 72.0f * unit + kino_load_text_width(
            font_title, font_text, (float)width - w - 312.0f * unit))) * 0.5f;
      y              = ((float)height - h) * 0.5f;

      if (dress)
      {
         float tw = kino_load_text_width(font_title, font_text, (float)width - w - 312.0f * unit);
         /* the runner needs the ground */
         y -= 60.0f * unit;
         menu_dress_frame(&gv, x - 22.0f * unit, y - 22.0f * unit, w + 44.0f * unit, h + 44.0f * unit, alpha);
         if (tw < 360.0f * unit)
            tw = 360.0f * unit;
         menu_dress_frame(&gv, x + w + 28.0f * unit, (float)height * 0.5f - 210.0f * unit,
               tw + 88.0f * unit, 300.0f * unit, alpha);
      }
      for (i = 0; i < 4; i++)
      {
         col[i * 4 + 0] = col[i * 4 + 1] = col[i * 4 + 2] = 0.0f;
         col[i * 4 + 3] = dress ? 0.0f : alpha * 0.40f;
      }
      gfx_display_draw_quad(p_disp, userdata, dims,
            (int)(x + 10.0f * unit), (int)(y + 14.0f * unit),
            VIDEO_SCALE_PACK((unsigned)w, (unsigned)h), dims, col, NULL);
      gfx_display_set_alpha(white, alpha);
      gfx_display_blend_begin(p_disp->dispctx, userdata);
      gfx_widgets_draw_icon(userdata, p_disp, dims,
            VIDEO_SCALE_PACK((unsigned)w, (unsigned)h), cover,
            x, y, 0.0f, 1.0f, 0.0f, white);
      gfx_display_blend_end(p_disp->dispctx, userdata);
      text_x         = x + w + 72.0f * unit;
      text_y         = (float)height * 0.5f - (dress ? 82.0f * unit : 0.0f);
      align          = TEXT_ALIGN_LEFT;
   }
   else
   {
      /* No cover: the system's controller in its place, above the text */
      float size     = (dress ? 250.0f : 340.0f) * unit;
      text_y         = (float)height * (dress ? 0.47f : 0.66f);
      if (dress)
      {
         float tw    = kino_load_text_width(font_title, font_text, (float)width - 360.0f * unit);
         if (tw < 420.0f * unit)
            tw       = 420.0f * unit;
         menu_dress_frame(&gv, ((float)width - tw) * 0.5f - 60.0f * unit, 120.0f * unit,
               tw + 120.0f * unit, 540.0f * unit, alpha);
      }
      if (art)
      {
         gfx_display_set_alpha(white, alpha * 0.92f);
         gfx_display_blend_begin(p_disp->dispctx, userdata);
         gfx_widgets_draw_icon(userdata, p_disp, dims,
               VIDEO_SCALE_PACK((unsigned)size, (unsigned)size), art,
               ((float)width - size) * 0.5f, (float)height * (dress ? 0.15f : 0.22f),
               0.0f, 1.0f, 0.0f, white);
         gfx_display_blend_end(p_disp->dispctx, userdata);
      }
   }

   /* Title, on two lines when it is too long for one */
   {
      char *second;
      float room     = (align == TEXT_ALIGN_LEFT)
            ? (float)width - text_x - 80.0f * unit
            : (float)width - 160.0f * unit;
      float step     = font_title->line_height;
      strlcpy(line, kino_load.title, sizeof(line));
      if ((second = kino_load_split(font_title, line, room)))
         text_y     -= step * 0.5f;
      gfx_widgets_draw_text(font_title, line, text_x,
            text_y + font_title->line_centre_offset - step * 0.35f, dims,
            COLOR_TEXT_ALPHA(0xFFFFFFFF, text_alpha), align, true);
      if (second)
      {
         text_y     += step;
         gfx_widgets_draw_text(font_title, second, text_x,
               text_y + font_title->line_centre_offset - step * 0.35f, dims,
               COLOR_TEXT_ALPHA(0xFFFFFFFF, text_alpha), align, true);
      }
      text_y        += step * 0.55f;
   }
   gfx_widgets_draw_text(font_text, kino_load.system, text_x,
         text_y + font_text->line_centre_offset, dims,
         COLOR_TEXT_ALPHA(0xD9DEEEFF, text_alpha), align, true);

   /* A line of light under the text, as long as the load has come */
   {
      float len      = 360.0f * unit;
      float bar_x    = (align == TEXT_ALIGN_LEFT) ? text_x : text_x - len * 0.5f;
      float bar_y    = text_y + 62.0f * unit;
      float done     = kino_load.loaded ? 1.0f
            : 0.12f + 0.58f * (float)(now - kino_load.start) / 700000.0f;
      if (done > 0.70f && !kino_load.loaded)
         done        = 0.70f;
      for (i = 0; i < 16; i++)
         col[i]      = ((i & 3) == 3) ? alpha * 0.22f : 1.0f;
      gfx_display_draw_quad(p_disp, userdata, dims, (int)bar_x, (int)bar_y,
            VIDEO_SCALE_PACK((unsigned)len, (unsigned)(6.0f * unit)), dims, col, NULL);
      for (i = 0; i < 4; i++)
      {
         col[i * 4 + 0] = kino_load.color[0] * 0.45f + 0.55f;
         col[i * 4 + 1] = kino_load.color[1] * 0.45f + 0.55f;
         col[i * 4 + 2] = kino_load.color[2] * 0.45f + 0.55f;
         col[i * 4 + 3] = alpha;
      }
      gfx_display_draw_quad(p_disp, userdata, dims, (int)bar_x, (int)bar_y,
            VIDEO_SCALE_PACK((unsigned)(len * done), (unsigned)(6.0f * unit)), dims, col, NULL);
   }
   gfx_widgets_flush_text(dims, font_title);
   gfx_widgets_flush_text(dims, font_text);
}

/* "Legend of Zelda, The - A Link to the Past" reads
 * "The Legend of Zelda - A Link to the Past" */
static void kino_load_tidy_title(char *s, size_t len)
{
   static const char *articles[] = { ", The", ", A", ", An" };
   unsigned i;
   for (i = 0; i < 3; i++)
   {
      char tidy[256];
      size_t alen = strlen(articles[i]);
      char *at    = strstr(s, articles[i]);
      if (!at || (at[alen] && strncmp(at + alen, " - ", 3)))
         continue;
      snprintf(tidy, sizeof(tidy), "%s %.*s%s", articles[i] + 2,
            (int)(at - s), s, at + alen);
      strlcpy(s, tidy, len);
      return;
   }
}

/* Main thread: takes over a start whose names are resolved */
static void kino_load_start(const char *content_name, const char *system_name, const char *content)
{
   const menu_system_style_t *style      = NULL;
   struct menu_state *menu_st            = menu_state_get_ptr();
   gfx_thumbnail_path_data_t *path_data  = menu_st->thumbnail_path_data;

   menu_system_style_load();
   kino_load_stop();
   strlcpy(kino_load.title, content_name, sizeof(kino_load.title));
   label_remove_parens_and_brackets(kino_load.title);
   if (!*kino_load.title)
      strlcpy(kino_load.title, content_name, sizeof(kino_load.title));

   kino_load_tidy_title(kino_load.title, sizeof(kino_load.title));

   style = menu_system_style_find(system_name);
   strlcpy(kino_load.system, style ? style->name : system_name,
         sizeof(kino_load.system));
   strlcpy(kino_load.art_file, style ? style->art : "app",
         sizeof(kino_load.art_file));
   kino_load.color[0] = style ? style->color[0] : MENU_SYSTEM_STYLE_DEFAULT_R;
   kino_load.color[1] = style ? style->color[1] : MENU_SYSTEM_STYLE_DEFAULT_G;
   kino_load.color[2] = style ? style->color[2] : MENU_SYSTEM_STYLE_DEFAULT_B;

   /* The cover the menu shows for this entry */
   kino_load.cover_path[0] = '\0';
   if (path_data)
      strlcpy(kino_load.cover_path, path_is_valid(path_data->right_path)
            ? path_data->right_path : path_data->left_path,
            sizeof(kino_load.cover_path));

   strlcpy(kino_load.content, content ? content : "", sizeof(kino_load.content));
   kino_load.loaded = 0;
   kino_load.out    = 0;
   kino_load.frames = 0;
   kino_load_textures();
   kino_load.start  = cpu_features_get_time_usec();
   kino_load.active = true;
}

bool gfx_widget_start_launch_card(const char *label, const char *db_name, const char *content,
      void (*launch)(void))
{
   settings_t *settings = config_get_ptr();
   char system[NAME_MAX_LENGTH];
   if (     !menu_system_style_active()
         || !gfx_widgets_ready()
         || !settings->bools.menu_show_load_content_animation)
      return false;
   if (kino_load.active && kino_load.launch)
      return true;   /* a second press */
   fill_pathname(system, db_name ? db_name : "", "", sizeof(system));
   kino_load_start(label ? label : "", system, content);
   kino_load.launch = launch;
   return true;
}
#else
void gfx_widget_load_content_main_step(void) { }
bool gfx_widget_load_content_covering(void) { return false; }
bool gfx_widget_start_launch_card(const char *label, const char *db_name, const char *content,
      void (*launch)(void)) { return false; }
#endif

/* Utilities */

static void gfx_widget_load_content_animation_reset(void)
{
   gfx_widget_load_content_animation_state_t *state = &p_w_load_content_animation_st;
   uintptr_t alpha_tag                              = (uintptr_t)&state->alpha;
   uintptr_t slide_offset_tag                       = (uintptr_t)&state->slide_offset;
   uintptr_t timer_tag                              = (uintptr_t)&state->timer;

   /* Kill any existing timers/animations */
   gfx_animation_kill_widget_by_tag(&timer_tag);
   gfx_animation_kill_widget_by_tag(&alpha_tag);
   gfx_animation_kill_widget_by_tag(&slide_offset_tag);

   /* Reset pertinent state parameters */
   state->status             = GFX_WIDGET_LOAD_CONTENT_IDLE;
   state->alpha              = 0.0f;
   state->slide_offset       = 0.0f;
   state->content_name[0]    = '\0';
   state->system_name[0]     = '\0';
   state->progress           = -1;
   state->icon_file[0]       = '\0';
   state->has_icon           = false;
   state->content_name_width = 0;
   state->system_name_width  = 0;
   state->content_name_len   = 0;
   state->system_name_len    = 0;

   gfx_surface_free(state->icon_texture);
   state->icon_texture = NULL;
}

static void gfx_widget_load_content_animation_load_icon(void)
{
   gfx_widget_load_content_animation_state_t *state = &p_w_load_content_animation_st;

   /* In all cases, unload any existing icon texture */
   gfx_surface_free(state->icon_texture);
   state->icon_texture = NULL;

   /* If widget has a valid icon set, load it */
   if (state->has_icon)
   {
      char path[PATH_MAX_LENGTH];
      fill_pathname_join_special(path, state->icon_directory,
            state->icon_file, sizeof(path));
      state->icon_texture = gfx_surface_new_still(
            gfx_display_texture_filter());
      gfx_surface_submit_file(state->icon_texture, path,
            gfx_surface_wants_rgba());
   }
}

/* Callbacks */

static void gfx_widget_load_content_animation_fade_out_cb(void *userdata)
{
   /* Animation is complete - reset widget */
   gfx_widget_load_content_animation_reset();
}

static void gfx_widget_load_content_animation_wait_cb(void *userdata)
{
   gfx_widget_load_content_animation_state_t *state = (gfx_widget_load_content_animation_state_t*)userdata;
   uintptr_t alpha_tag                              = (uintptr_t)&state->alpha;
   gfx_animation_ctx_entry_t animation_entry;

   /* Trigger fade out animation */
   state->alpha                 = 1.0f;

   animation_entry.easing_enum  = EASING_OUT_QUAD;
   animation_entry.tag          = alpha_tag;
   animation_entry.duration     = LOAD_CONTENT_ANIMATION_FADE_OUT_DURATION;
   animation_entry.target_value = 0.0f;
   animation_entry.subject      = &state->alpha;
   animation_entry.cb           = gfx_widget_load_content_animation_fade_out_cb;
   animation_entry.userdata     = NULL;

   gfx_animation_push_widget(&animation_entry);
   state->status = GFX_WIDGET_LOAD_CONTENT_FADE_OUT;
}

static void gfx_widget_load_content_animation_slide_cb(void *userdata)
{
   gfx_widget_load_content_animation_state_t *state = (gfx_widget_load_content_animation_state_t*)userdata;
   gfx_timer_ctx_entry_t timer;

   /* Start wait timer */
   timer.duration = LOAD_CONTENT_ANIMATION_WAIT_DURATION;
   timer.cb       = gfx_widget_load_content_animation_wait_cb;
   timer.userdata = state;

   gfx_animation_timer_start_widget(&state->timer, &timer);
   state->status = GFX_WIDGET_LOAD_CONTENT_WAIT;
}

static void gfx_widget_load_content_animation_fade_in_cb(void *userdata)
{
   gfx_widget_load_content_animation_state_t *state = (gfx_widget_load_content_animation_state_t*)userdata;
   uintptr_t slide_offset_tag                       = (uintptr_t)&state->slide_offset;
   gfx_animation_ctx_entry_t animation_entry;

   /* Trigger slide animation */
   state->slide_offset          = 0.0f;

   animation_entry.easing_enum  = EASING_IN_OUT_QUAD;
   animation_entry.tag          = slide_offset_tag;
   animation_entry.duration     = LOAD_CONTENT_ANIMATION_SLIDE_DURATION;
   animation_entry.target_value = 1.0f;
   animation_entry.subject      = &state->slide_offset;
   animation_entry.cb           = gfx_widget_load_content_animation_slide_cb;
   animation_entry.userdata     = state;

   gfx_animation_push_widget(&animation_entry);
   state->status = GFX_WIDGET_LOAD_CONTENT_SLIDE;
}

/* Widget interface */

/* Set the read percentage shown after the content name, or -1 to
 * show none.  Safe to call whether or not the animation is running:
 * a value set while idle is simply what the next animation starts
 * with, and the reset on start clears it. */
static void gfx_widget_set_load_content_progress_state(int8_t progress)
{
   p_w_load_content_animation_st.progress =
         (progress > 100) ? 100 : progress;
}

/* A start or a progress update from any thread, applied by the
 * widgets' owner in iterate(). A start carries what was resolved for
 * it on the producer's thread, under the names the widget keeps. */
struct load_content_cmd
{
   mpsc_stack_node_t link;  /* first: the stack's, from push to drain */
   size_t content_name_len;
   size_t system_name_len;
   bool   start;
   bool   resolved;         /* a start with something to show */
   bool   has_icon;
   int8_t progress;         /* not a start */
   char   content_name[512];
   char   system_name[512];
   char   icon_directory[DIR_MAX_LENGTH];
   char   icon_file[NAME_MAX_LENGTH];
   char   icon_path[PATH_MAX_LENGTH];
};

static mpsc_stack_t load_content_pending;

void gfx_widget_set_load_content_progress(int8_t progress)
{
   struct load_content_cmd *cmd = (struct load_content_cmd*)
      malloc(sizeof(*cmd));
   if (!cmd)
      return;
   cmd->start    = false;
   cmd->progress = progress;
   mpsc_stack_push(&load_content_pending, &cmd->link);
}

static bool gfx_widget_start_load_content_animation_resolve(
      struct load_content_cmd *state)
{

   const char *content_path                         = path_get(RARCH_PATH_CONTENT);
   const char *core_path                            = path_get(RARCH_PATH_CORE);
   playlist_t *playlist                             = playlist_get_cached();
   core_info_t *core_info                           = NULL;

   bool playlist_entry_found                        = false;
   bool has_content                                 = false;
   bool has_system                                  = false;
   bool has_db_name                                 = false;

   state->content_name[0]   = '\0';
   state->system_name[0]    = '\0';
   /* The directory the widgets set at init, before any start */
   strlcpy(state->icon_directory, dispwidget_get_ptr()->monochrome_png_path,
         sizeof(state->icon_directory));
   state->icon_file[0]      = '\0';
   state->icon_path[0]      = '\0';
   state->content_name_len  = 0;
   state->system_name_len   = 0;
   state->has_icon          = false;

   /* Sanity check - we require a valid core path,
    * and must reject the dummy/builtin core.
    * Content-less cores are allowed: the absence of
    * content alone is not a reason to skip the animation,
    * only the builtin dummy core must be filtered out. */
   if (   (!core_path || !*core_path)
       || memcmp(core_path, "builtin", 7) == 0)
      return false;

   /* Check core validity */
   if (!core_info_find(core_path, &core_info))
      return false;

   core_path = core_info->path;

   /* Parse content path
    * > If we have a cached playlist, attempt to find
    *   the entry label for the current content
    * > Skip playlist lookup for content-less cores */
   if (playlist && content_path && *content_path)
   {
      const struct playlist_entry *entry = NULL;
#ifdef HAVE_MENU
      menu_handle_t *menu                = menu_state_get_ptr()->driver_data;

      /* If we have an active menu, playlist entry
       * index can be obtained directly */
      if (menu)
      {
         if (playlist_index_is_valid(
               playlist, menu->rpl_entry_selection_ptr,
               content_path, core_path))
            playlist_get_index(
                  playlist, menu->rpl_entry_selection_ptr,
                  &entry);
      }
      else
#endif
      {
         /* No menu - have to search playlist... */
         playlist_get_index_by_path(playlist, content_path,
               &entry);

         if (   entry
             && entry->core_path && *entry->core_path)
         {
            const char *entry_core_file = path_basename_nocompression(
                  entry->core_path);

            /* Check whether core matches... */
            if (    (!entry_core_file || !*entry_core_file)
                || !string_starts_with(entry_core_file,
                     core_info->core_file_id.str))
               entry = NULL;
         }
      }

      /* If playlist entry is valid, extract all
       * available information */
      if (entry)
      {
         playlist_entry_found = true;

         /* Get entry label */
         if (entry->label && *entry->label)
         {
            state->content_name_len = strlcpy(state->content_name,
                  entry->label, sizeof(state->content_name));
            has_content = true;
         }

         /* Get entry db_name, */
         if (entry->db_name && *entry->db_name)
         {
            state->system_name_len = fill_pathname(
                  state->system_name, entry->db_name, "",
                  sizeof(state->system_name));

            has_system  = true;
            has_db_name = true;
         }
      }

      /* If content was found in playlist but the entry
       * did not have a db_name, use playlist name itself
       * as the system name */
      if (      playlist_entry_found
            && !has_system)
      {
         const char *playlist_path = playlist_get_conf_path(playlist);

         if (playlist_path && *playlist_path)
         {
            size_t system_name_len;
            char new_system_name[512];

            fill_pathname(new_system_name, playlist_path, "", sizeof(new_system_name));
            system_name_len = fill_pathname_base(
                  state->system_name, new_system_name,
                  sizeof(state->system_name));

            /* Exclude history and favourites playlists */
            if (   string_ends_with_size(state->system_name, "_history",
                     system_name_len, STRLEN_CONST("_history"))
                || string_ends_with_size(state->system_name, "_favorites",
                     system_name_len, STRLEN_CONST("_favorites")))
               state->system_name[0] = '\0';

            /* Check whether a valid system name was found */
            if (*state->system_name)
            {
               state->system_name_len = system_name_len;
               has_system  = true;
               has_db_name = true;
            }
         }
      }
   }

   /* If we haven't yet set the content name,
    * use content file name as a fallback, or
    * the core display name for content-less cores */
   if (!has_content)
   {
      if (content_path && *content_path)
         state->content_name_len = fill_pathname(
               state->content_name, path_basename(content_path),
               "", sizeof(state->content_name));
      else if (core_info->display_name && *core_info->display_name)
         state->content_name_len = strlcpy(state->content_name,
               core_info->display_name, sizeof(state->content_name));
      else
         state->content_name_len = strlcpy_lit(state->content_name,
               "RetroArch", sizeof(state->content_name));
   }

   /* Check whether system name has been set or if the name
    * is a copy of info file database with multiple entries */
   if (!has_system || memchr(state->system_name, '|', state->system_name_len))
   {
      /* Use core display name, if available */
      if (core_info->display_name && *core_info->display_name)
         state->system_name_len = strlcpy(state->system_name,
               core_info->display_name, sizeof(state->system_name));
      /* Otherwise, just use 'RetroArch' as a fallback */
      else
         state->system_name_len = strlcpy_lit(state->system_name,
               "RetroArch", sizeof(state->system_name));
   }

   /* > Content name has been determined
    * > System name has been determined
    * All that remains is the icon */

   /* Skip all icon filesystem checks if no icon directory
    * is set */
   if (!*state->icon_directory)
      goto icon_done;

   /* Get icon filename
    * > Use db_name, if available */
   if (has_db_name)
   {
      fill_pathname(state->icon_file,
            state->system_name,
            ".png",
            sizeof(state->icon_file));

      fill_pathname_join_special(state->icon_path,
            state->icon_directory, state->icon_file,
            sizeof(state->icon_path));

      state->has_icon = path_is_valid(state->icon_path);
   }

   /* > If db_name is unavailable (or was extracted
    *   from a playlist with non-standard naming),
    *   try to extract a valid system from the core
    *   itself */
   if (!state->has_icon)
   {
      const char *core_db_name           = NULL;
      struct string_list *databases_list =
            core_info->databases_list;

      /* We can only use the core db_name if the
       * core is associated with exactly one database */
      if (    databases_list
          && (databases_list->size == 1))
         core_db_name = databases_list->elems[0].data;

      if (   (core_db_name && *core_db_name)
          && !string_is_equal(core_db_name, state->system_name))
      {
         fill_pathname(state->icon_file,
               core_db_name,
               ".png",
               sizeof(state->icon_file));

         fill_pathname_join_special(state->icon_path,
               state->icon_directory, state->icon_file,
               sizeof(state->icon_path));

         state->has_icon = path_is_valid(state->icon_path);
      }
   }

   /* > If no system-specific icon is available,
    *   use default 'retroarch' icon as a fallback */
   if (!state->has_icon)
   {
      strlcpy_lit(state->icon_file, "retroarch.png", sizeof(state->icon_file));
      fill_pathname_join_special(state->icon_path,
            state->icon_directory, state->icon_file,
            sizeof(state->icon_path));

      state->has_icon = path_is_valid(state->icon_path);
   }

icon_done:

   /* Truncate long system names */
   if (state->system_name_len > 54)
   {
      state->system_name[51]  = '.';
      state->system_name[52]  = '.';
      state->system_name[53]  = '.';
      state->system_name[54]  = '\0';
      state->system_name_len  = 54;
   }

   return true;
}

bool gfx_widget_start_load_content_animation(void)
{
   bool resolved;
   struct load_content_cmd *cmd = (struct load_content_cmd*)
      malloc(sizeof(*cmd));
   if (!cmd)
      return false;
   resolved      = gfx_widget_start_load_content_animation_resolve(cmd);
#if defined(HAVE_MENU) && defined(HAVE_OZONE)
   if (resolved && menu_system_style_active())
   {
      /* From the menu only: a start from outside has the app's splash */
      bool from_menu = (menu_state_get_ptr()->flags & MENU_ST_FLAG_ALIVE)
         && task_content_is_loading();
      if (from_menu)
         kino_load_start(cmd->content_name, cmd->system_name, path_get(RARCH_PATH_CONTENT));
      free(cmd);
      return true;
   }
#endif
   cmd->start    = true;
   cmd->resolved = resolved;
   /* The owner may free it from here on */
   mpsc_stack_push(&load_content_pending, &cmd->link);
   return resolved;
}

/* The owner's side: a start resets the widget and takes what was
 * resolved for it; a progress update only takes the value. */
static void gfx_widget_load_content_animation_apply_pending(void)
{
   gfx_widget_load_content_animation_state_t *state =
         &p_w_load_content_animation_st;
   mpsc_stack_node_t *link =
         mpsc_stack_reverse(mpsc_stack_drain(&load_content_pending));

   while (link)
   {
      struct load_content_cmd *cmd = (struct load_content_cmd*)link;
      link                         = link->next;
      if (!cmd->start)
         gfx_widget_set_load_content_progress_state(cmd->progress);
      else
      {
         gfx_widget_load_content_animation_reset();
         if (cmd->resolved)
         {
            strlcpy(state->content_name, cmd->content_name,
                  sizeof(state->content_name));
            strlcpy(state->system_name, cmd->system_name,
                  sizeof(state->system_name));
            strlcpy(state->icon_directory, cmd->icon_directory,
                  sizeof(state->icon_directory));
            strlcpy(state->icon_file, cmd->icon_file,
                  sizeof(state->icon_file));
            strlcpy(state->icon_path, cmd->icon_path,
                  sizeof(state->icon_path));
            state->content_name_len = cmd->content_name_len;
            state->system_name_len  = cmd->system_name_len;
            state->has_icon         = cmd->has_icon;
            state->status           = GFX_WIDGET_LOAD_CONTENT_BEGIN;
         }
      }
      free(cmd);
   }
}

/* Widget layout() */

static void gfx_widget_load_content_animation_calculate(
      dispgfx_widget_t *p_dispwidget,
      gfx_widget_load_content_animation_state_t *state)
{
   int content_name_width;
   int system_name_width;
   int text_width;

   unsigned last_video_width            = VIDEO_SCALE_W(p_dispwidget->last_video_dims);
   unsigned widget_padding              = p_dispwidget->simple_widget_padding;

   gfx_widget_font_data_t *font_regular = &p_dispwidget->gfx_widget_fonts.regular;
   gfx_widget_font_data_t *font_bold    = &p_dispwidget->gfx_widget_fonts.bold;

   /* Get overall text width
    * > Uses cached string lengths to avoid per-call strlen() */
   content_name_width = font_driver_get_message_width(
         font_bold->font, state->content_name,
         state->content_name_len, 1.0f);
   system_name_width = font_driver_get_message_width(
         font_regular->font, state->system_name,
         state->system_name_len, 1.0f);

   state->content_name_width = (content_name_width > 0) ?
         (unsigned)content_name_width : 0;
   state->system_name_width  = (system_name_width > 0) ?
         (unsigned)system_name_width : 0;

   text_width = (state->content_name_width > state->system_name_width)
         ? (int)state->content_name_width
         : (int)state->system_name_width;

   /* Now we have the text width, can determine
    * final icon/text x draw positions */
   state->icon_x_end = ((int)last_video_width - text_width -
         (int)state->icon_size - (3 * (int)widget_padding)) >> 1;
   if (state->icon_x_end < (int)widget_padding)
      state->icon_x_end = widget_padding;

   state->text_x_end = state->icon_x_end +
         (float)(state->icon_size + widget_padding);
}

static void gfx_widget_load_content_animation_layout(
      void *data,
      bool is_threaded, const char *dir_assets, char *font_path)
{
   dispgfx_widget_t *p_dispwidget                   = (dispgfx_widget_t*)data;
   gfx_widget_load_content_animation_state_t *state = &p_w_load_content_animation_st;

   unsigned last_video_width                        = VIDEO_SCALE_W(p_dispwidget->last_video_dims);
   unsigned last_video_height                       = VIDEO_SCALE_H(p_dispwidget->last_video_dims);
   unsigned widget_padding                          = p_dispwidget->simple_widget_padding;

   gfx_widget_font_data_t *font_regular             = &p_dispwidget->gfx_widget_fonts.regular;
   gfx_widget_font_data_t *font_bold                = &p_dispwidget->gfx_widget_fonts.bold;

   /* Icon layout */
   state->icon_size = (unsigned)((((float)font_regular->line_height +
         (float)font_bold->line_height) * 1.6f) + 0.5f);
   state->icon_x_start = (float)(last_video_width  - state->icon_size) * 0.5f;
   state->icon_y       = (float)(last_video_height - state->icon_size) * 0.5f;
   /* > Note: cannot determine state->icon_x_end
    *   until text strings are set */

   /* Background layout */
   state->bg_width  = last_video_width;
   state->bg_height = state->icon_size + (widget_padding * 2);
   state->bg_x      = 0.0f;
   state->bg_y      = (float)(last_video_height - state->bg_height) * 0.5f;

   /* Background shadow layout */
   state->bg_shadow_height   = (unsigned)((float)state->bg_height * 0.3f);
   state->bg_shadow_top_y    = state->bg_y - (float)state->bg_shadow_height;
   state->bg_shadow_bottom_y = state->bg_y + (float)state->bg_height;

   /* Margin shadow layout */
   state->margin_shadow_width   = widget_padding;
   state->margin_shadow_left_x  = 0.0f;
   state->margin_shadow_right_x = (float)(last_video_width - widget_padding);

   /* Text layout */
   state->text_x_start   = state->icon_x_start +
         (float)(state->icon_size + widget_padding);
   state->content_name_y = state->icon_y +
         ((float)state->icon_size * 0.3f) +
         (float)font_bold->line_centre_offset;
   state->system_name_y  = state->icon_y +
         ((float)state->icon_size * 0.7f) +
         (float)font_regular->line_centre_offset;
   /* > Note: cannot determine state->text_x_end
    *   until text strings are set */

   /* Recalculate end positions if layout changes after start */
   if (state->status > GFX_WIDGET_LOAD_CONTENT_BEGIN)
      gfx_widget_load_content_animation_calculate(p_dispwidget, state);
}

/* Widget iterate() */

static void gfx_widget_load_content_animation_iterate(void *user_data,
      unsigned dims, bool fullscreen,
      const char *dir_assets, char *font_path,
      bool is_threaded)
{
   gfx_widget_load_content_animation_state_t *state = &p_w_load_content_animation_st;

   gfx_widget_load_content_animation_apply_pending();

   if (state->status == GFX_WIDGET_LOAD_CONTENT_BEGIN)
   {
      dispgfx_widget_t *p_dispwidget       = (dispgfx_widget_t*)user_data;
      uintptr_t alpha_tag                  = (uintptr_t)&state->alpha;

      gfx_animation_ctx_entry_t animation_entry;

      /* Load icon texture */
      gfx_widget_load_content_animation_load_icon();

      /* Calculate positions */
      gfx_widget_load_content_animation_calculate(p_dispwidget, state);

      /* Pre-set color alpha values for the bg_alpha == 1.0
       * case (FADE_IN, SLIDE, WAIT states). The _frame() function
       * will only recalculate these when bg_alpha < 1.0 (FADE_OUT). */
      state->bg_shadow_top_color[3]     = state->bg_shadow_alpha;
      state->bg_shadow_top_color[7]     = state->bg_shadow_alpha;
      state->bg_shadow_bottom_color[11] = state->bg_shadow_alpha;
      state->bg_shadow_bottom_color[15] = state->bg_shadow_alpha;
      gfx_display_set_alpha(state->bg_color, state->bg_alpha);
      gfx_display_set_alpha(state->bg_underlay_color, state->bg_underlay_alpha);

      /* Trigger fade in animation */
      state->alpha                 = 0.0f;

      animation_entry.easing_enum  = EASING_OUT_QUAD;
      animation_entry.tag          = alpha_tag;
      animation_entry.duration     = LOAD_CONTENT_ANIMATION_FADE_IN_DURATION;
      animation_entry.target_value = 1.0f;
      animation_entry.subject      = &state->alpha;
      animation_entry.cb           = gfx_widget_load_content_animation_fade_in_cb;
      animation_entry.userdata     = state;

      gfx_animation_push_widget(&animation_entry);
      state->status = GFX_WIDGET_LOAD_CONTENT_FADE_IN;
   }
}

/* Widget frame() */

static void gfx_widget_load_content_animation_frame(void *data, void *user_data)
{
   gfx_widget_load_content_animation_state_t *state = &p_w_load_content_animation_st;

#if defined(HAVE_MENU) && defined(HAVE_OZONE)
   if (kino_load.active)
      kino_load_frame((video_frame_info_t*)data,
            (dispgfx_widget_t*)user_data, state->p_disp);
#endif
   if (state->status != GFX_WIDGET_LOAD_CONTENT_IDLE)
   {
      float bg_alpha;
      float icon_alpha;
      float text_alpha;

      float icon_x;
      float text_x;
      video_frame_info_t *video_info       = (video_frame_info_t*)data;
      dispgfx_widget_t *p_dispwidget       = (dispgfx_widget_t*)user_data;

      unsigned video_width                 = VIDEO_SCALE_W(video_info->dims);
      unsigned video_height                = VIDEO_SCALE_H(video_info->dims);
      void *userdata                       = video_info->userdata;

      gfx_widget_font_data_t *font_regular = &p_dispwidget->gfx_widget_fonts.regular;
      gfx_widget_font_data_t *font_bold    = &p_dispwidget->gfx_widget_fonts.bold;
      size_t msg_queue_size                = p_dispwidget->current_msgs_size;
      gfx_display_t            *p_disp     = state->p_disp;
      gfx_display_ctx_driver_t *dispctx    = p_disp->dispctx;

      /* Frame-local copies of the tintable colours.  This function runs
       * on the video thread, while gfx_widgets_iterate() and the
       * gfx_animation_update() callbacks own
       * p_w_load_content_animation_st on the main thread.  Tinting in
       * place made the video thread a second writer to that struct. */
      float bg_color[16];
      float bg_underlay_color[16];
      float bg_shadow_top_color[16];
      float bg_shadow_bottom_color[16];
      float icon_color[16];
      float margin_shadow_left_color[16];
      float margin_shadow_right_color[16];
      unsigned content_name_color          = state->content_name_color;
      unsigned system_name_color           = state->system_name_color;

      memcpy(bg_color, state->bg_color, sizeof(bg_color));
      memcpy(bg_underlay_color, state->bg_underlay_color,
            sizeof(bg_underlay_color));
      memcpy(bg_shadow_top_color, state->bg_shadow_top_color,
            sizeof(bg_shadow_top_color));
      memcpy(bg_shadow_bottom_color, state->bg_shadow_bottom_color,
            sizeof(bg_shadow_bottom_color));
      memcpy(icon_color, state->icon_color, sizeof(icon_color));
      memcpy(margin_shadow_left_color, state->margin_shadow_left_color,
            sizeof(margin_shadow_left_color));
      memcpy(margin_shadow_right_color, state->margin_shadow_right_color,
            sizeof(margin_shadow_right_color));

#ifdef HAVE_MENU
      /* Draw nothing if menu is currently active */
      if (menu_state_get_ptr()->flags & MENU_ST_FLAG_ALIVE)
         return;
#endif

      /* Determine status-dependent opacity/position
       * values */
      switch (state->status)
      {
         case GFX_WIDGET_LOAD_CONTENT_FADE_IN:
            bg_alpha   = 1.0f;
            icon_alpha = state->alpha;
            text_alpha = 0.0f;
            icon_x     = state->icon_x_start;
            text_x     = state->text_x_start;
            break;
         case GFX_WIDGET_LOAD_CONTENT_SLIDE:
            bg_alpha   = 1.0f;
            icon_alpha = 1.0f;
            /* Use 'slide_offset' as the alpha value
             * > Saves having to trigger two animations
             * NOTE: This couples text opacity to the slide position
             * (EASING_IN_OUT_QUAD curve). If a different fade-in curve
             * for text is ever needed, a separate animation must be
             * added with its own float target. */
            text_alpha = state->slide_offset;
            icon_x     = state->icon_x_start + (state->slide_offset *
                  (state->icon_x_end - state->icon_x_start));
            text_x     = state->text_x_start + (state->slide_offset *
                  (state->text_x_end - state->text_x_start));
            break;
         case GFX_WIDGET_LOAD_CONTENT_WAIT:
            bg_alpha   = 1.0f;
            icon_alpha = 1.0f;
            text_alpha = 1.0f;
            icon_x     = state->icon_x_end;
            text_x     = state->text_x_end;
            break;
         case GFX_WIDGET_LOAD_CONTENT_FADE_OUT:
            bg_alpha   = state->alpha;
            icon_alpha = state->alpha;
            text_alpha = state->alpha;
            icon_x     = state->icon_x_end;
            text_x     = state->text_x_end;
            break;
         case GFX_WIDGET_LOAD_CONTENT_BEGIN:
         default:
            bg_alpha   = 1.0f;
            icon_alpha = 0.0f;
            text_alpha = 0.0f;
            icon_x     = state->icon_x_start;
            text_x     = state->text_x_start;
            break;
      }

      /* Draw background */
      if (bg_alpha > 0.0f)
      {
         /* > Set opacity
          * Only recompute alpha values when bg_alpha < 1.0
          * (FADE_OUT state). During FADE_IN, SLIDE, WAIT and BEGIN,
          * bg_alpha is 1.0 and the default color values already
          * have the correct opacity from layout/init. */
         if (bg_alpha < 1.0f)
         {
            float shadow_a = bg_alpha * state->bg_shadow_alpha;
            bg_shadow_top_color[3]     = shadow_a;
            bg_shadow_top_color[7]     = shadow_a;
            bg_shadow_bottom_color[11] = shadow_a;
            bg_shadow_bottom_color[15] = shadow_a;

            gfx_display_set_alpha(bg_color, bg_alpha * state->bg_alpha);
            gfx_display_set_alpha(bg_underlay_color,
                  bg_alpha * state->bg_underlay_alpha);
         }

         /* > Background underlay */
         gfx_display_draw_quad(
               p_disp,
               userdata,
               VIDEO_SCALE_PACK(video_width, video_height),
               0,
               0,
               VIDEO_SCALE_PACK(video_width, video_height),
               VIDEO_SCALE_PACK(video_width, video_height),
               bg_underlay_color,
               NULL);

         /* > Background shadow */
         gfx_display_draw_quad(
               p_disp,
               userdata,
               VIDEO_SCALE_PACK(video_width, video_height),
               state->bg_x,
               state->bg_shadow_top_y,
               VIDEO_SCALE_PACK(state->bg_width, state->bg_shadow_height),
               VIDEO_SCALE_PACK(video_width, video_height),
               bg_shadow_top_color,
               NULL);

         gfx_display_draw_quad(
               p_disp,
               userdata,
               VIDEO_SCALE_PACK(video_width, video_height),
               state->bg_x,
               state->bg_shadow_bottom_y,
               VIDEO_SCALE_PACK(state->bg_width, state->bg_shadow_height),
               VIDEO_SCALE_PACK(video_width, video_height),
               bg_shadow_bottom_color,
               NULL);

         /* > Background */
         gfx_display_draw_quad(
               p_disp,
               userdata,
               VIDEO_SCALE_PACK(video_width, video_height),
               state->bg_x,
               state->bg_y,
               VIDEO_SCALE_PACK(state->bg_width, state->bg_height),
               VIDEO_SCALE_PACK(video_width, video_height),
               bg_color,
               NULL);
      }

      /* Draw icon */
      if (icon_alpha > 0.0f)
      {
         gfx_display_set_alpha(icon_color, icon_alpha);

         if (GFX_SURFACE_HANDLE(state->icon_texture))
         {
            gfx_display_blend_begin(dispctx, userdata);

            gfx_widgets_draw_icon(
                  userdata,
                  p_disp,
                  VIDEO_SCALE_PACK(video_width, video_height),
                  VIDEO_SCALE_PACK(state->icon_size, state->icon_size),
                  GFX_SURFACE_HANDLE(state->icon_texture),
                  icon_x,
                  state->icon_y,
                  0.0f, /* rad */
                  1.0f, /* cos(rad)   = cos(0)  = 1.0f */
                  0.0f, /* sine(rad)  = sine(0) = 0.0f */
                  icon_color);

            gfx_display_blend_end(dispctx, userdata);
         }
         /* If there is no icon, draw a placeholder
          * (otherwise layout will look terrible...) */
         else
            gfx_display_draw_quad(
                  p_disp,
                  userdata,
                  VIDEO_SCALE_PACK(video_width, video_height),
                  icon_x,
                  state->icon_y,
                  VIDEO_SCALE_PACK(state->icon_size, state->icon_size),
                  VIDEO_SCALE_PACK(video_width, video_height),
                  icon_color,
		  NULL);
      }

      /* Draw text */
      /* Use a minimum threshold that maps to at least 1/255
       * alpha. Values below this produce text_alpha_int == 0,
       * meaning fully transparent text - skip the draw entirely. */
      if (text_alpha > (1.0f / 255.0f))
      {
         unsigned text_alpha_int = (unsigned)(text_alpha * 255.0f);
         bool text_drawn         = false;

         /* > Set opacity */
         content_name_color = COLOR_TEXT_ALPHA(content_name_color,
               text_alpha_int);
         system_name_color  = COLOR_TEXT_ALPHA(system_name_color,
               text_alpha_int);

         /* > Content name, with the read percentage after it while
          *   the content is still streaming in */
         if (state->content_name_len > 0)
         {
            if (state->progress >= 0)
            {
               char with_progress[540];
               size_t _len = strlcpy(with_progress, state->content_name,
                     sizeof(with_progress));
               snprintf(with_progress + _len,
                     sizeof(with_progress) - _len, "  %d%%",
                     (int)state->progress);
               gfx_widgets_draw_text(
                     font_bold,
                     with_progress,
                     text_x,
                     state->content_name_y,
                     VIDEO_SCALE_PACK(video_width, video_height),
                     content_name_color,
                     TEXT_ALIGN_LEFT,
                     true);
            }
            else
               gfx_widgets_draw_text(
                     font_bold,
                     state->content_name,
                     text_x,
                     state->content_name_y,
                     VIDEO_SCALE_PACK(video_width, video_height),
                     content_name_color,
                     TEXT_ALIGN_LEFT,
                     true);
            text_drawn = true;
         }

         /* > System name */
         if (state->system_name_len > 0)
         {
            gfx_widgets_draw_text(
                  font_regular,
                  state->system_name,
                  text_x,
                  state->system_name_y,
                  VIDEO_SCALE_PACK(video_width, video_height),
                  system_name_color,
                  TEXT_ALIGN_LEFT,
                  true);
            text_drawn = true;
         }

         /* Only flush text if we actually drew something */
         if (text_drawn)
         {
            /* If the message queue is active, must flush the
             * text here to avoid overlaps */
            if (msg_queue_size > 0)
            {
               gfx_widgets_flush_text(VIDEO_SCALE_PACK(video_width,
                     video_height), font_regular);
               gfx_widgets_flush_text(VIDEO_SCALE_PACK(video_width,
                     video_height), font_bold);
            }
            /* Must also flush text if it overlaps the edge of
             * the screen (otherwise it will bleed through the
             * 'margin' shadows) */
            else
            {
               if (state->system_name_width > video_width -
                     (unsigned)text_x - state->margin_shadow_width)
                  gfx_widgets_flush_text(VIDEO_SCALE_PACK(video_width,
                        video_height), font_regular);

               if (state->content_name_width > video_width -
                     (unsigned)text_x - state->margin_shadow_width)
                  gfx_widgets_flush_text(VIDEO_SCALE_PACK(video_width,
                        video_height), font_bold);
            }
         }
      }

      /* Draw 'margin' shadows
       * > This ensures rendered text is cleanly
       *   truncated when it exceeds the width of
       *   the screen */
      if (bg_alpha > 0.0f)
      {
         /* > Set opacity */
         margin_shadow_left_color[3]   = bg_alpha;
         margin_shadow_left_color[11]  = bg_alpha;
         margin_shadow_right_color[7]  = bg_alpha;
         margin_shadow_right_color[15] = bg_alpha;

         /* > Left */
         gfx_display_draw_quad(
               p_disp,
               userdata,
               VIDEO_SCALE_PACK(video_width, video_height),
               state->margin_shadow_left_x,
               state->bg_y,
               VIDEO_SCALE_PACK(state->margin_shadow_width, state->bg_height),
               VIDEO_SCALE_PACK(video_width, video_height),
               margin_shadow_left_color,
	       NULL);

         /* > Right */
         gfx_display_draw_quad(
               p_disp,
               userdata,
               VIDEO_SCALE_PACK(video_width, video_height),
               state->margin_shadow_right_x,
               state->bg_y,
               VIDEO_SCALE_PACK(state->margin_shadow_width, state->bg_height),
               VIDEO_SCALE_PACK(video_width, video_height),
               margin_shadow_right_color,
	       NULL);
      }
   }
}

/* Widget context_reset() */

static void gfx_widget_load_content_animation_context_reset(
      bool is_threaded,
      unsigned dims, bool fullscreen,
      const char *dir_assets, char *font_path,
      char* menu_png_path,
      char* widgets_png_path)
{
   gfx_widget_load_content_animation_state_t *state = &p_w_load_content_animation_st;

   /* Cache icon directory */
   if (!menu_png_path || !*menu_png_path)
      state->icon_directory[0] = '\0';
   else
      strlcpy(state->icon_directory, menu_png_path,
            sizeof(state->icon_directory));

   /* Reload icon texture */
   gfx_widget_load_content_animation_load_icon();
#if defined(HAVE_MENU) && defined(HAVE_OZONE)
   if (kino_load.active)
      kino_load_textures();
#endif
}

/* Widget context_destroy() */

static void gfx_widget_load_content_animation_context_destroy(void)
{
   gfx_widget_load_content_animation_state_t *state = &p_w_load_content_animation_st;

   gfx_surface_free(state->icon_texture);
   state->icon_texture = NULL;
#if defined(HAVE_MENU) && defined(HAVE_OZONE)
   kino_load_free_textures();
#endif
}

/* Widget free() */

static void gfx_widget_load_content_animation_free(void)
{
   mpsc_stack_node_t *link = mpsc_stack_drain(&load_content_pending);
   while (link)
   {
      mpsc_stack_node_t *next = link->next;
      free(link);
      link                    = next;
   }
   gfx_widget_load_content_animation_reset();
#if defined(HAVE_MENU) && defined(HAVE_OZONE)
   kino_load_stop();
   kino_load.free_in = 0;
   kino_load_free_textures();
#endif
}

static bool gfx_widget_load_content_animation_init(
      gfx_display_t *p_disp,
      gfx_animation_t *p_anim,
      bool video_is_threaded, bool fullscreen)
{
   gfx_widget_load_content_animation_state_t *state =
      &p_w_load_content_animation_st;

   state->p_disp = p_disp;

   return false;
}
/* Widget definition */

static bool gfx_widget_load_content_animation_visible(void)
{
   gfx_widget_load_content_animation_state_t *state =
      &p_w_load_content_animation_st;
#if defined(HAVE_MENU) && defined(HAVE_OZONE)
   if (kino_load.active)
      return true;
#endif
   return state->status != GFX_WIDGET_LOAD_CONTENT_IDLE;
}

const gfx_widget_t gfx_widget_load_content_animation = {
   gfx_widget_load_content_animation_init,
   gfx_widget_load_content_animation_free,
   gfx_widget_load_content_animation_context_reset,
   gfx_widget_load_content_animation_context_destroy,
   gfx_widget_load_content_animation_layout,
   gfx_widget_load_content_animation_iterate,
   gfx_widget_load_content_animation_frame,
   gfx_widget_load_content_animation_visible
};
