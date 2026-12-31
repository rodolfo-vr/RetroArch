/* Retrorama, "Überrasch mich": a good game by chance, for so many people and so much time */
#ifndef __MENU_WUERFEL_H
#define __MENU_WUERFEL_H

#include <boolean.h>
#include "menu_driver.h"
#include "menu_retrorama.h"

/* The name the page has where a list is meant, see retrorama_place_set() */
#define WUERFEL_LIST "@wuerfel"

/* Main thread. retrorama/wuerfel.tsv is there */
bool menu_wuerfel_possible(void);
/* @game: its file, to begin with, NULL: the dice decide. @filter: as from the place, 0: for all */
void menu_wuerfel_open(const char *game, unsigned filter);
bool menu_wuerfel_active(void);
void menu_wuerfel_render(void);
bool menu_wuerfel_action(enum menu_action action);
void menu_wuerfel_context_destroy(void);
/* Drawing thread. true: the page is drawn, there is nothing else to see. */
bool menu_wuerfel_drawn(void);
bool menu_wuerfel_draw(const menu_retrorama_view_t *v);
void menu_wuerfel_die(const menu_retrorama_view_t *v, int x, int y, int size, int pips, float a);

#endif
