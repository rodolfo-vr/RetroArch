/* Retrorama, "Spieleabend": short rounds out of many games for several people, points and a winner.
 * What there is to play lies in <root>/abend: runden.tsv and a start state for each round. */
#ifndef __RETRORAMA_ABEND_H
#define __RETRORAMA_ABEND_H

#include <stddef.h>
#include <stdint.h>
#include <boolean.h>

#define ABEND_PLAYERS 8
#define ABEND_ROUNDS 16 /* of one evening */
#define ABEND_POOL 128  /* in runden.tsv */

/* What an evening is made of */
enum abend_group { ABEND_MIXED = 0, ABEND_BOSSES, ABEND_LEAGUE, ABEND_GROUPS };

/* The twists of a fight against a boss. In this order they are saved, new ones go to the end. */
enum abend_twist
{
   ABEND_MIRROR = 0, /* picture and controller the other way round */
   ABEND_SWAPPED,    /* left is right, the picture stays */
   ABEND_HEADSTAND,  /* the picture stands on its head */
   ABEND_SPOT,       /* dark, but for a light that wanders */
   ABEND_BLINK,      /* now and then there is no picture */
   ABEND_HURRY,      /* one and a half times as fast */
   ABEND_HICCUP,     /* the controller presses by itself */
   ABEND_LAG,        /* every button a quarter of a second late */
   ABEND_ONCE,       /* who dies is out */
   ABEND_GLASS,      /* one hit is too much */
   ABEND_NOON,       /* the first hit decides, for both */
   ABEND_REVIVAL,    /* the boss gets up once more */
   ABEND_TWISTS
};
#define ABEND_TWIST_NONE   -1
#define ABEND_TWIST_RANDOM -2

enum abend_phase
{
   ABEND_NONE = 0,
   ABEND_CARD,    /* what comes now and whose turn it is; over a game after the first turn */
   ABEND_PLAY,
   ABEND_STAND,   /* the round is over: its result and the table */
   ABEND_FINAL
};

enum abend_kind { ABEND_TIME = 0, ABEND_MAX, ABEND_END, ABEND_DUEL };

typedef struct
{
   char id[32];
   char list[48];
   char file[128];
   char badge[24];
   char name[64];
   char rule[128];
   char unit[24];
   char start[32];
   unsigned seconds, console;
   int kind;
   bool there;      /* the game is in the list */
   int group;       /* bosses and the league can be an evening of their own; the league is nothing else */
   const char *twist;  /* where the energy lies, see ab_twist_read() */
   uint32_t twists; /* the ones that go with this fight */
   const char *goal, *out, *value;
} abend_round_t;

typedef struct
{
   char id[64];     /* of the profile; "" the first one, "*1" a guest */
   char name[64];
   int avatar, level;
   unsigned points;
   unsigned won;    /* evenings before this one */
   /* this round */
   int value;       /* frames if the goal was reached, else what was counted */
   bool played, reached;
   unsigned got, place;
   bool record;     /* has set the best mark of this round */
   bool joker;      /* laid for this round: points count twice */
   bool joker_gone; /* one for each evening */
} abend_player_t;

typedef struct
{
   int phase;
   int num_players, num_rounds, at;   /* at: the round, from 0 */
   int turn, num_turns;
   signed char who[ABEND_PLAYERS][2]; /* of each turn; second one -1 */
   signed char winner[ABEND_PLAYERS]; /* of each duel: 0, 1, 2 a draw */
   bool done;                         /* somebody has just played: last and lastv */
   bool broken;                       /* the last turn was stopped, it is put again */
   bool failed;                       /* the game did not start */
   bool duels;                        /* two controllers */
   int group;                         /* enum abend_group */
   int twist;                         /* wanted: one of them, none or by chance */
   uint32_t twists;                   /* of this round, a bit for each */
   bool best;                         /* there is a best mark of this round */
   bool best_before;                  /* and there was when the round began */
   int best_value;                    /* frames or what was counted */
   char best_name[64];
   unsigned records;                  /* best marks beaten this evening */
   abend_player_t p[ABEND_PLAYERS];
   abend_round_t round;               /* the one that is on */
} abend_t;

/* How many rounds could be played; reads the list the first time. duels: with two controllers; group: what from */
unsigned abend_available(bool duels, int group);
const char *abend_twist_name(int twist);
const char *abend_twist_rule(int twist);
/* An evening that was left and is not older than a day */
bool abend_unfinished(void);
bool abend_continue(void);
/* One player alone plays against the best marks */
bool abend_begin(const abend_player_t *p, int num, int rounds, bool duels, int group, int twist);
/* The same people once more, with other rounds */
bool abend_again(void);
/* Lays or takes back the joker of whose turn it is; false if that is not possible */
bool abend_joker(void);
bool abend_joker_possible(const abend_t *e);

const abend_t *abend_get(void);
bool abend_finale(void);

/* The game of the next turn: loaded already (then false), or path, core and label to start it with */
bool abend_game(char *path, size_t path_len, char *core, size_t core_len, char *label, size_t label_len);
/* Go: the state is loaded with the next frame, or once the game is there */
bool abend_go(void);
void abend_not_started(void);
/* The game should have been there long ago */
bool abend_overdue(void);
/* On from the table: the next round or the end */
void abend_next(void);
/* This round is left out, nobody gets points */
void abend_skip(void);
/* keep: it can be continued later */
void abend_leave(bool keep);

/* The menu is over the game */
void abend_clock_hide(void);

/* How many evenings somebody has won */
unsigned abend_won(const char *id);

/* "0:42,50" or "12 Münzen" */
void abend_result(char *s, size_t len, const abend_round_t *r, const abend_player_t *p);

/* ---- from retrorama.c ---- */
bool abend_order(const char *id);        /* start.txt says so */
bool abend_running(void);                /* a turn is on, the state is in */
bool abend_on(void);                     /* this game belongs to an evening */
bool abend_twisted(void);                /* and it is not as it should be */
bool abend_state(char *path, size_t len);
void abend_state_loaded(bool ok);
void abend_frame(void);
void abend_closed(void);
size_t abend_empty_game(char *s, size_t len);

/* ---- twists ---- */
uint16_t abend_buttons(unsigned port, uint16_t held);   /* what the game gets of it */
/* The picture of the core on its way out; NULL if it is not to be shown */
const void *abend_picture(const void *data, unsigned width, unsigned height, size_t pitch, unsigned bytes);
void abend_hurry_begin(void);
bool abend_hurry_more(void);                            /* once more, before this frame is shown */
bool abend_hurry(void);

#endif
