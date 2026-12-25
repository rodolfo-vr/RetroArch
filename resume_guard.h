/*  RetroArch - A frontend for libretro.
 *
 *  Resume guard: keeps the automatic state (".state.auto") from doing harm.
 *  - A state that did not survive its last load is set aside (".bad").
 *  - A state older than the game's own save is not loaded.
 *  - A state written by another build of the core is set aside (".old").
 *  - A look of a few seconds does not replace the state.  Main thread. */
#ifndef __RESUME_GUARD_H
#define __RESUME_GUARD_H
#include <boolean.h>
#include <retro_common_api.h>
RETRO_BEGIN_DECLS
/* Before a load of @state: may it be loaded? Arms the watch if so. */
bool resume_guard_may_load(const char *state);
/* Before a save to @state: did the session last long enough? */
bool resume_guard_may_save(const char *state);
/* After a save to @state that succeeded */
void resume_guard_saved(const char *state);
/* The running core takes a state only after some frames (N64): the load
 * is put off, and may go ahead once resume_guard_late_ready(). */
bool resume_guard_late_core(void);
bool resume_guard_late_ready(void);
/* A session begins / one frame of the core has run / the session ends well */
void resume_guard_begin(void);
void resume_guard_frame(void);
void resume_guard_end(void);
RETRO_END_DECLS
#endif
