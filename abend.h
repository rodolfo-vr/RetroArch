/* Retrorama, "Spieleabend": short rounds out of many games for several people, points and a winner.
 * What there is to play lies in <root>/abend: runden.tsv and a start state for each round. */
#ifndef __RETRORAMA_ABEND_H
#define __RETRORAMA_ABEND_H

#include <stddef.h>
#include <stdint.h>
#include <boolean.h>

#define ABEND_PLAYERS 8
#define ABEND_ROUNDS 16 /* of one evening */
#define ABEND_POOL 96   /* in runden.tsv */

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
   bool boss;       /* a fight against a boss: these can be an evening of their own */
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
   bool bosses;                       /* "Best of Bosse": nothing but bosses */
   bool best;                         /* there is a best mark of this round */
   bool best_before;                  /* and there was when the round began */
   int best_value;                    /* frames or what was counted */
   char best_name[64];
   unsigned records;                  /* best marks beaten this evening */
   abend_player_t p[ABEND_PLAYERS];
   abend_round_t round;               /* the one that is on */
} abend_t;

/* How many rounds could be played; reads the list the first time. duels: with two controllers; bosses: only those */
unsigned abend_available(bool duels, bool bosses);
/* An evening that was left and is not older than a day */
bool abend_unfinished(void);
bool abend_continue(void);
/* One player alone plays against the best marks */
bool abend_begin(const abend_player_t *p, int num, int rounds, bool duels, bool bosses);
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
bool abend_state(char *path, size_t len);
void abend_state_loaded(bool ok);
void abend_frame(void);
void abend_closed(void);
size_t abend_empty_game(char *s, size_t len);

#endif
