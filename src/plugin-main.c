/* plugin-main.c
 *
 * OBS module entry point for the "App Audio Capture (PipeWire)" plugin.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include <obs-module.h>
#include <pipewire/pipewire.h>

#include "app-capture.h"

OBS_DECLARE_MODULE()
OBS_MODULE_USE_DEFAULT_LOCALE("linux-capture-audio-obs", "en-US")

MODULE_EXPORT const char *obs_module_description(void)
{
	return "Audio capture for specific applications using PipeWire";
}

bool obs_module_load(void)
{
	/* pw_init() returns void since PipeWire 1.x (it never fails on
	 * missing daemon; connections fail later in the source create). */
	pw_init(NULL, NULL);
	app_capture_register();
	return true;
}

void obs_module_unload(void)
{
#if PW_CHECK_VERSION(0, 3, 49)
	pw_deinit();
#endif
}
