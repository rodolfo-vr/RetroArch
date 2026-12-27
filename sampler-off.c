/* Release builds link this instead of sampler.c: no thread, no exception handler. A handler that stays in the process list after the
 * core is gone runs whatever the next core has at that address (25.12.2026: Dreamcast after N64 and the other way round). */
void sampler_start(void) {}
void sampler_stop(void) {}
