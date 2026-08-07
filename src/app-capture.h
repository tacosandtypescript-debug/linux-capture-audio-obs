/* app-capture.h
 *
 * OBS source "App Audio Capture (PipeWire)".
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#pragma once

#ifdef __cplusplus
extern "C" {
#endif

/* Register the obs_source_info with libobs. Called from obs_module_load(). */
void app_capture_register(void);

#ifdef __cplusplus
}
#endif
