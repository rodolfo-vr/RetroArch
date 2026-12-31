/* Retrorama: profiles, achievements and challenges that live in files next to the saves, no account, no network. */
#ifndef __RETRORAMA_H
#define __RETRORAMA_H

#include <stddef.h>
#include <stdint.h>
#include <boolean.h>
#include <retro_miscellaneous.h>

#include "deps/rcheevos/include/rc_client.h"

/* <folder of the saves>/../retrorama; false when it is not there, then everything behaves as before. */
bool retrorama_root(char *s, size_t len);

/* The profile in use. The first one keeps the old save folders, its id is empty. */
const char *retrorama_profile_id(void);
const char *retrorama_profile_name(void);
bool retrorama_profile_set(const char *id);

/* Folder of the profile: <root>/profile/<id>, for the first one <root>/profile/_erstes. */
bool retrorama_profile_dir(char *s, size_t len);

/* Points of all achievements the profile has unlocked. */
unsigned retrorama_xp(void);

/* A challenge replaces the game's achievements with its own rule and starts from its own state.
 * NULL or "" ends it. */
void retrorama_challenge_set(const char *id);
const char *retrorama_challenge(void);

/* Starts the challenge with the next game that is loaded. */
bool retrorama_challenge_order(const char *id);
void retrorama_challenge_restart(void);

/* The row of the list a game is started from. Between some cores the app starts itself anew, and then its
 * menu has no list to come back to: _save writes the row down for that start, _load reads it there, once.
 * _name: what the list calls the game with this path, which that start has no other way to know. */
typedef struct
{
   char list[256];               /* file name of the list, "" for none */
   char game[PATH_MAX_LENGTH];
   char db[256];
   size_t row;
} retrorama_place_t;
void retrorama_place_set(const char *list, size_t row, const char *game, const char *db);
void retrorama_place_save(const char *content, const char *label);
bool retrorama_place_load(retrorama_place_t *place);
bool retrorama_place_name(const char *content, const char **label, const char **db);

/* The attempt has ended: start over in a moment. */
void retrorama_challenge_over(bool reached);

void retrorama_challenge_started(const char *name, const char *rule);

/* Is this unlock to be shown? */
bool retrorama_popup_wanted(void);

/* Once a frame while a game with achievements runs. */
void retrorama_frame(void);

/* "Mit Hilfe spielen": from a chosen level and with bytes held, without achievements and with saves of
 * its own. The order is good for the next game that is loaded. level 0: from the beginning. */
bool retrorama_help_order(const char *game, unsigned level, unsigned options);
bool retrorama_help(void);

/* The first time a game is played with help it gets a copy of the normal save. srm: the redirected one */
void retrorama_help_save(const char *srm);

void retrorama_content_closed(void);

/* Called by runloop_path_set_redirect with the folders from the settings. */
void retrorama_redirect(char *savefile_dir, size_t savefile_len, char *savestate_dir, size_t savestate_len);

/* The definitions are in: loads the start state of a running challenge. */
void retrorama_game_ready(void);

/* Answers what rcheevos would ask the server. false: not ours. */
bool retrorama_server_call(const rc_api_request_t *request,
      rc_client_server_callback_t callback, void *callback_data, rc_client_t *client);

/* ---- cheats and coins ---- */

/* A game starts. false: no cheats here (challenge, Spieleabend). */
bool retrorama_cheats_begin(const char *core);
/* A cheat has been switched on: no achievements until the game is started again. */
void retrorama_cheat_used(void);
bool retrorama_cheated(void);
/* Arcade: Start puts a coin in first. on: is that so for this game? buttons: what the port presses. */
bool retrorama_coin_on(void);
int16_t retrorama_coin(unsigned port, int16_t buttons);

/* ---- for abend.c ---- */

bool retrorama_abend_order(const char *id);
/* The start state once more, with the next frame */
void retrorama_state_again(void);
void retrorama_say(const char *msg, unsigned ms);
char *retrorama_read(const char *path);
bool retrorama_write(const char *path, const char *text);

/* ---- for the menu ---- */

#define RETRORAMA_AVATARS 9
#define RETRORAMA_NAME_CHARS 16 /* wider ones would leave their card */
#define RETRORAMA_RANKS 12
#define RETRORAMA_RANK_ALL 0xffffffffu

typedef struct { char name[48]; unsigned from; } retrorama_rank_t;

typedef struct
{
   char id[64];         /* "" is the first one, with the old save folders */
   char name[64];
   char rank[48];
   int avatar;
   int level;
   unsigned xp, count;
   unsigned from, next; /* XP of this level and the next, 0: there is none */
} retrorama_profile_t;

/* Titles: what somebody has done across several games */
#define RETRORAMA_TITLES 12
typedef struct { char badge[24]; char name[48]; char text[96]; unsigned xp; bool done; } retrorama_title_t;
unsigned retrorama_titles(const char *profile, retrorama_title_t *t, unsigned max);

bool retrorama_path(char *s, size_t len, const char *dir, const char *file);
unsigned retrorama_ranks(retrorama_rank_t *r, unsigned max);
unsigned retrorama_profile_list(retrorama_profile_t *p, unsigned max);
bool retrorama_profile_save(const retrorama_profile_t *p);
bool retrorama_profile_new(const char *name, char *id, size_t len);
bool retrorama_unlocked(unsigned id);
bool retrorama_best(unsigned id, int *value);
bool retrorama_record(unsigned id, int *value, char *name, size_t len, bool *mine);
void retrorama_challenge_order_cancel(void);
void retrorama_pick_skip(void);
bool retrorama_pick_skipped(void);

#endif
