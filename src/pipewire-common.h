/* pipewire-common.h
 *
 * Shared PipeWire components for the OBS app audio capture source.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#pragma once

#include <obs-module.h>
#include <pipewire/pipewire.h>
#include <spa/param/audio/format-utils.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Audio metadata negotiated with the stream, in OBS terms */
struct pw_app_audio_info {
	uint32_t sample_rate;
	enum audio_format format;
	enum speaker_layout speakers;
};

/* A PipeWire stream that pushes its audio into an OBS source
 * via obs_source_output_audio() (push API). */
struct pw_app_audio_stream {
	struct pw_stream *stream;
	struct spa_hook stream_listener;
	struct pw_app_audio_info info;
	struct spa_io_position *pos;
	obs_source_t *output;
};

/* One PipeWire connection: thread loop, context, core and registry.
 *
 * The registry listener supplied at init time is left active for the
 * lifetime of the instance; additional listeners can be added to the
 * registry proxy afterwards (multiple spa hooks are supported). */
struct pw_app_audio_instance {
	struct pw_thread_loop *loop;
	bool loop_started;
	struct pw_context *context;
	struct pw_core *core;
	struct spa_hook core_listener;
	int seq;
	struct pw_registry *registry;
	struct spa_hook registry_listener;
	struct pw_app_audio_stream audio;
};

/* Initialize the instance and create the capture stream.
 *
 * @warning On success the thread loop is LEFT LOCKED; the caller must
 *          unlock it once everything is wired up. On failure, call
 *          pw_app_audio_instance_destroy() to clean up.
 * @return true on success, false on error.
 */
bool pw_app_audio_instance_init(struct pw_app_audio_instance *pw,
				const struct pw_registry_events *registry_events,
				void *registry_data, obs_source_t *source);

/* Destroy the instance. If initialization failed after the loop started,
 * the loop remains locked and this function releases it. */
void pw_app_audio_instance_destroy(struct pw_app_audio_instance *pw);

/* Trigger a core sync (flushes pending registry events). Loop must be
 * locked. */
void pw_app_audio_instance_sync(struct pw_app_audio_instance *pw);

/* Connect the stream as an input to the given target node (a capture
 * sink), requesting the given channel count. Loop must be locked.
 * @return 0 on success, < 0 on error. */
int pw_app_audio_stream_connect(struct pw_app_audio_stream *s,
				uint32_t target_id, uint32_t target_serial,
				uint32_t channels);

#ifdef __cplusplus
}
#endif
