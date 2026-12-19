/*  RetroArch - A frontend for libretro.
 *  Copyright (C) 2018 - Krzysztof Haładyn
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

#ifndef _UWP_FUNC_H
#define _UWP_FUNC_H

#include <retro_miscellaneous.h>

#ifdef __cplusplus
extern "C" {
#endif

void uwp_open_broadfilesystemaccess_settings(void);

void* uwp_get_corewindow(void);

bool is_running_on_xbox(void);

int uwp_get_height(void);
int uwp_get_width(void);
float uwp_get_refresh_rate(void);
float uwp_get_dpi(void);

void uwp_input_next_frame(void *data);
bool uwp_keyboard_pressed(unsigned key);
int16_t uwp_mouse_state(unsigned port, unsigned id, bool screen);
int16_t uwp_pointer_state(unsigned idx, unsigned id, bool screen);
const char* uwp_get_cpu_model_name(void);
enum retro_language uwp_get_language(void);

void uwp_fill_installed_core_packages(struct string_list *list);

/* Xbox: a playlist entry whose core is "dolphin_standalone_libretro.dll"
 * or "flycast_standalone_libretro.dll" starts the game in the standalone
 * Dolphin or Flycast app (protocol launch, back to RetroArch on exit).
 * Returns false for every other core. */
bool uwp_launch_standalone(const char *core_path, const char *content_path);

/* Pump the UI thread's CoreDispatcher; false when not on the UI thread. */
bool uwp_pump_ui_events(void);

/* Restart the app with the given command line (CoreApplication::RequestRestartAsync).
 * Returns false when the request could not be made. */
bool uwp_request_restart(const char *args);

/* Rumble through Windows.Gaming.Input (Gamepad.Vibration), the path that
 * reaches the controller on Xbox; XInputSetState does not there.
 * left/right 0..1. Returns false when there is no such gamepad. */
bool uwp_gamepad_vibrate(unsigned index, float left, float right);

extern const struct rarch_key_map rarch_key_map_uwp[];

extern char uwp_dir_install[DIR_MAX_LENGTH];
extern char uwp_dir_data[DIR_MAX_LENGTH];
extern char uwp_device_family[128];


#ifdef __cplusplus
}
#endif

#endif _UWP_FUNC_H
