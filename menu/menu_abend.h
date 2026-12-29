/* Retrorama, "Spieleabend": its pages, see abend.h */
#ifndef __MENU_ABEND_H
#define __MENU_ABEND_H

#include <boolean.h>
#include "menu_driver.h"
#include "menu_retrorama.h"

/* Main thread. From "Wer spielt?": who takes part, how long. */
void menu_abend_open(void);
bool menu_abend_possible(void);
bool menu_abend_title(void);
void menu_abend_render(void);
bool menu_abend_active(void);
bool menu_abend_action(enum menu_action action);
/* Drawing thread. true: the page is drawn, there is nothing else to see. */
bool menu_abend_drawn(void);
bool menu_abend_draw(const menu_retrorama_view_t *v);

#endif
