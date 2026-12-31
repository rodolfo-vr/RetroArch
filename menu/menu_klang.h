/*  RetroArch - A frontend for libretro.
 *
 *  RetroArch is free software: you can redistribute it and/or modify it under the terms
 *  of the GNU General Public License as published by the Free Software Found-
 *  ation, either version 3 of the License, or (at your option) any later version. */

#ifndef __MENU_KLANG_H
#define __MENU_KLANG_H

#include <boolean.h>
#include <retro_common_api.h>

RETRO_BEGIN_DECLS

/* Music and tones of the menu, from retrorama/klang/1, 2 and so on: a piece (bgm.ogg) and the tones
 * that go with it (up, down, ok, cancel, notice, start as .wav). Which one is on is chance, never the
 * same twice running; the next comes after two rounds and after each game. They have a way out of their own: nothing goes through the audio driver a game
 * plays with, its restarts are not heard, and over a game the whole of it stands still. Loading,
 * decoding and fading is done by a thread of its own. Everything here is for the main thread, and
 * returns at once.
 * The settings are RetroArch's own ones for menu sounds and the volume of its mixer. */

enum klang_tone
{
   KLANG_UP = 0,
   KLANG_DOWN,
   KLANG_OK,
   KLANG_CANCEL,
   KLANG_NOTICE,
   KLANG_START,
   KLANG_TONES
};

/* Is there such a folder? Then RetroArch's own menu sounds keep still. */
bool klang_there(void);
/* Each frame the menu is up. */
void klang_frame(void);
/* Somebody is at the controller: the music comes back if it had gone for want of company. */
void klang_touched(void);
void klang_tone(enum klang_tone tone);
/* A game is being loaded: the music goes, its own tone plays into the loading. */
void klang_start(void);
void klang_deinit(void);

RETRO_END_DECLS

#endif
