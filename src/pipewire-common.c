/* pipewire-common.c
 *
 * Shared PipeWire components for the OBS app audio capture source:
 *  - a stream wrapper that pushes captured audio into OBS via
 *    obs_source_output_audio() (push API; OBS core does the resampling)
 *  - the common instance (thread loop, context, core, registry)
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include "pipewire-common.h"

#include <media-io/audio-io.h>
#include <util/platform.h>

#include <spa/utils/result.h>

/* ------------------------------------------------------------------ */
/* Format conversion helpers                                          */
/* ------------------------------------------------------------------ */

static enum audio_format spa_to_obs_format(enum spa_audio_format format)
{
	switch (format) {
	case SPA_AUDIO_FORMAT_U8:
		return AUDIO_FORMAT_U8BIT;
	case SPA_AUDIO_FORMAT_S16_LE:
		return AUDIO_FORMAT_16BIT;
	case SPA_AUDIO_FORMAT_S32_LE:
		return AUDIO_FORMAT_32BIT;
	case SPA_AUDIO_FORMAT_F32_LE:
		return AUDIO_FORMAT_FLOAT;
	case SPA_AUDIO_FORMAT_U8P:
		return AUDIO_FORMAT_U8BIT_PLANAR;
	case SPA_AUDIO_FORMAT_S16P:
		return AUDIO_FORMAT_16BIT_PLANAR;
	case SPA_AUDIO_FORMAT_S32P:
		return AUDIO_FORMAT_32BIT_PLANAR;
	case SPA_AUDIO_FORMAT_F32P:
		return AUDIO_FORMAT_FLOAT_PLANAR;
	default:
		blog(LOG_WARNING,
		     "[linux-capture-audio-obs] Unsupported stream format %u, capture disabled",
		     format);
		return AUDIO_FORMAT_UNKNOWN;
	}
}

static enum speaker_layout spa_to_obs_speakers(uint32_t channels)
{
	switch (channels) {
	case 1:
		return SPEAKERS_MONO;
	case 2:
		return SPEAKERS_STEREO;
	case 3:
		return SPEAKERS_2POINT1;
	case 4:
		return SPEAKERS_4POINT0;
	case 5:
		return SPEAKERS_4POINT1;
	case 6:
		return SPEAKERS_5POINT1;
	case 8:
		return SPEAKERS_7POINT1;
	default:
		/* No OBS layout exists for odd counts such as 7; fall back to
		 * stereo so capture keeps working instead of dropping. */
		return SPEAKERS_STEREO;
	}
}

static void obs_to_spa_position(enum spa_audio_channel *position,
				uint32_t channels)
{
	switch (channels) {
	case 1:
		position[0] = SPA_AUDIO_CHANNEL_MONO;
		break;
	case 2:
		position[0] = SPA_AUDIO_CHANNEL_FL;
		position[1] = SPA_AUDIO_CHANNEL_FR;
		break;
	case 3:
		position[0] = SPA_AUDIO_CHANNEL_FL;
		position[1] = SPA_AUDIO_CHANNEL_FR;
		position[2] = SPA_AUDIO_CHANNEL_LFE;
		break;
	case 4:
		position[0] = SPA_AUDIO_CHANNEL_FL;
		position[1] = SPA_AUDIO_CHANNEL_FR;
		position[2] = SPA_AUDIO_CHANNEL_FC;
		position[3] = SPA_AUDIO_CHANNEL_RC;
		break;
	case 5:
		position[0] = SPA_AUDIO_CHANNEL_FL;
		position[1] = SPA_AUDIO_CHANNEL_FR;
		position[2] = SPA_AUDIO_CHANNEL_FC;
		position[3] = SPA_AUDIO_CHANNEL_LFE;
		position[4] = SPA_AUDIO_CHANNEL_RC;
		break;
	case 6:
		position[0] = SPA_AUDIO_CHANNEL_FL;
		position[1] = SPA_AUDIO_CHANNEL_FR;
		position[2] = SPA_AUDIO_CHANNEL_FC;
		position[3] = SPA_AUDIO_CHANNEL_LFE;
		position[4] = SPA_AUDIO_CHANNEL_RL;
		position[5] = SPA_AUDIO_CHANNEL_RR;
		break;
	case 8:
		position[0] = SPA_AUDIO_CHANNEL_FL;
		position[1] = SPA_AUDIO_CHANNEL_FR;
		position[2] = SPA_AUDIO_CHANNEL_FC;
		position[3] = SPA_AUDIO_CHANNEL_LFE;
		position[4] = SPA_AUDIO_CHANNEL_RL;
		position[5] = SPA_AUDIO_CHANNEL_RR;
		position[6] = SPA_AUDIO_CHANNEL_SL;
		position[7] = SPA_AUDIO_CHANNEL_SR;
		break;
	default:
		for (uint32_t i = 0; i < channels; i++)
			position[i] = SPA_AUDIO_CHANNEL_UNKNOWN;
		break;
	}
}

/* ------------------------------------------------------------------ */
/* Stream events                                                      */
/* ------------------------------------------------------------------ */

static void on_process(void *data)
{
	struct pw_app_audio_stream *s = data;
	uint64_t now = os_gettime_ns();
	struct pw_buffer *b = pw_stream_dequeue_buffer(s->stream);
	if (!b)
		return;

	struct spa_buffer *buf = b->buffer;
	if (!buf || buf->n_datas == 0 || !buf->datas[0].chunk ||
	    buf->datas[0].chunk->stride == 0 ||
	    buf->datas[0].type != SPA_DATA_MemPtr ||
	    !s->info.sample_rate)
		goto queue;


	struct obs_source_audio out = {0};
	out.frames = buf->datas[0].chunk->size / buf->datas[0].chunk->stride;
	out.speakers = s->info.speakers;
	out.format = s->info.format;
	out.samples_per_sec = s->info.sample_rate;
	for (size_t i = 0; i < buf->n_datas && i < MAX_AV_PLANES; i++)
		out.data[i] = buf->datas[i].data;

	if (s->pos && s->pos->clock.rate_diff) {
		/* Clock-based timestamp, correcting for the driver rate
		 * difference (same approach as the linux-jack plugin). */
		double period_nsecs =
			s->pos->clock.duration * (double)SPA_NSEC_PER_SEC /
			(s->info.sample_rate * s->pos->clock.rate_diff);
		out.timestamp = now - (uint64_t)period_nsecs;
	} else {
		out.timestamp = now -
				audio_frames_to_ns(s->info.sample_rate,
						   out.frames);
	}

	obs_source_output_audio(s->output, &out);

queue:
	pw_stream_queue_buffer(s->stream, b);
}

static void on_state_changed(void *data, enum pw_stream_state old,
			     enum pw_stream_state state, const char *error)
{
	UNUSED_PARAMETER(old);
	struct pw_app_audio_stream *s = data;
	blog(LOG_DEBUG,
	     "[linux-capture-audio-obs] Stream %p state changed to \"%s\" (error: %s)",
	     s->stream, pw_stream_state_as_string(state),
	     error ? error : "none");
}

static void on_param_changed(void *data, uint32_t id,
			     const struct spa_pod *param)
{
	if (!param || id != SPA_PARAM_Format)
		return;

	struct pw_app_audio_stream *s = data;
	struct spa_audio_info_raw raw;
	if (spa_format_audio_raw_parse(param, &raw) < 0) {
		s->info.sample_rate = 0;
		s->info.format = AUDIO_FORMAT_UNKNOWN;
		s->info.speakers = SPEAKERS_UNKNOWN;
		blog(LOG_WARNING,
		     "[linux-capture-audio-obs] Stream %p failed to parse audio format",
		     s->stream);
		return;
	}

	s->info.sample_rate = raw.rate;
	s->info.format = spa_to_obs_format(raw.format);
	s->info.speakers = spa_to_obs_speakers(raw.channels);
	blog(LOG_INFO,
	     "[linux-capture-audio-obs] Stream %p got format: rate %u - channels %u - format %u",
	     s->stream, raw.rate, raw.channels, raw.format);
}

static void on_io_changed(void *data, uint32_t id, void *area, uint32_t size)
{
	UNUSED_PARAMETER(size);
	struct pw_app_audio_stream *s = data;
	if (id == SPA_IO_Position)
		s->pos = area;
}

static const struct pw_stream_events stream_events = {
	PW_VERSION_STREAM_EVENTS,
	.process = on_process,
	.state_changed = on_state_changed,
	.param_changed = on_param_changed,
	.io_changed = on_io_changed,
};

/* ------------------------------------------------------------------ */
/* Stream connection                                                  */
/* ------------------------------------------------------------------ */

int pw_app_audio_stream_connect(struct pw_app_audio_stream *s,
				uint32_t target_id, uint32_t target_serial,
				uint32_t channels)
{
	if (channels > 8) {
		blog(LOG_WARNING,
		     "[linux-capture-audio-obs] Stream %p: %u channels (> 8, likely Pro Audio). Falling back to stereo.",
		     s->stream, channels);
		channels = 2;
	}

	enum spa_audio_channel pos[8];
	uint8_t buffer[2048];
	struct spa_pod_builder b = SPA_POD_BUILDER_INIT(buffer, sizeof(buffer));
	const struct spa_pod *params[1];

	if (channels) {
		obs_to_spa_position(pos, channels);
		params[0] = spa_pod_builder_add_object(
			&b, SPA_TYPE_OBJECT_Format, SPA_PARAM_EnumFormat,
			SPA_FORMAT_mediaType, SPA_POD_Id(SPA_MEDIA_TYPE_audio),
			SPA_FORMAT_mediaSubtype,
			SPA_POD_Id(SPA_MEDIA_SUBTYPE_raw),
			SPA_FORMAT_AUDIO_channels, SPA_POD_Int(channels),
			SPA_FORMAT_AUDIO_position,
			SPA_POD_Array(sizeof(enum spa_audio_channel),
				      SPA_TYPE_Id, channels, pos),
			SPA_FORMAT_AUDIO_format,
			SPA_POD_CHOICE_ENUM_Id(
				9, SPA_AUDIO_FORMAT_F32P, SPA_AUDIO_FORMAT_U8,
				SPA_AUDIO_FORMAT_S16_LE,
				SPA_AUDIO_FORMAT_S32_LE,
				SPA_AUDIO_FORMAT_F32_LE, SPA_AUDIO_FORMAT_U8P,
				SPA_AUDIO_FORMAT_S16P, SPA_AUDIO_FORMAT_S32P,
				SPA_AUDIO_FORMAT_F32P));
	} else {
		params[0] = spa_pod_builder_add_object(
			&b, SPA_TYPE_OBJECT_Format, SPA_PARAM_EnumFormat,
			SPA_FORMAT_mediaType, SPA_POD_Id(SPA_MEDIA_TYPE_audio),
			SPA_FORMAT_mediaSubtype,
			SPA_POD_Id(SPA_MEDIA_SUBTYPE_raw),
			SPA_FORMAT_AUDIO_format,
			SPA_POD_CHOICE_ENUM_Id(
				9, SPA_AUDIO_FORMAT_F32P, SPA_AUDIO_FORMAT_U8,
				SPA_AUDIO_FORMAT_S16_LE,
				SPA_AUDIO_FORMAT_S32_LE,
				SPA_AUDIO_FORMAT_F32_LE, SPA_AUDIO_FORMAT_U8P,
				SPA_AUDIO_FORMAT_S16P, SPA_AUDIO_FORMAT_S32P,
				SPA_AUDIO_FORMAT_F32P));
	}

	if (!params[0]) {
		blog(LOG_WARNING,
		     "[linux-capture-audio-obs] Failed to build the stream format parameters");
		return -1;
	}

	/* Bind the stream to the target node (the capture sink) */
	struct pw_properties *stream_props = pw_properties_new(NULL, NULL);
	pw_properties_setf(stream_props, PW_KEY_TARGET_OBJECT, "%u",
			   target_serial);
	pw_stream_update_properties(s->stream, &stream_props->dict);
	pw_properties_free(stream_props);

	return pw_stream_connect(s->stream, PW_DIRECTION_INPUT, target_id,
				 PW_STREAM_FLAG_AUTOCONNECT |
					 PW_STREAM_FLAG_MAP_BUFFERS |
					 PW_STREAM_FLAG_DONT_RECONNECT,
				 params, 1);
}

/* ------------------------------------------------------------------ */
/* Core events                                                        */
/* ------------------------------------------------------------------ */

static void on_core_done(void *data, uint32_t id, int seq)
{
	struct pw_app_audio_instance *pw = data;
	if (id == PW_ID_CORE && pw->seq == seq)
		pw_thread_loop_signal(pw->loop, false);
}

static void on_core_error(void *data, uint32_t id, int seq, int res,
			  const char *message)
{
	struct pw_app_audio_instance *pw = data;
	blog(LOG_ERROR,
	     "[linux-capture-audio-obs] PipeWire error: id:%u seq:%d res:%d (%s): %s",
	     id, seq, res, spa_strerror(res), message ? message : "");
	pw_thread_loop_signal(pw->loop, false);
}

static const struct pw_core_events core_events = {
	PW_VERSION_CORE_EVENTS,
	.done = on_core_done,
	.error = on_core_error,
};

/* ------------------------------------------------------------------ */
/* Instance                                                           */
/* ------------------------------------------------------------------ */

bool pw_app_audio_instance_init(struct pw_app_audio_instance *pw,
				const struct pw_registry_events *registry_events,
				void *registry_data, obs_source_t *source)
{
	memset(pw, 0, sizeof(*pw));

	pw->loop = pw_thread_loop_new("OBS app audio capture", NULL);
	if (!pw->loop)
		return false;

	pw->context = pw_context_new(pw_thread_loop_get_loop(pw->loop), NULL, 0);
	if (!pw->context) {
		pw_thread_loop_destroy(pw->loop);
		pw->loop = NULL;
		return false;
	}

	pw_thread_loop_lock(pw->loop);
	if (pw_thread_loop_start(pw->loop) < 0) {
		blog(LOG_WARNING,
		     "[linux-capture-audio-obs] Error starting the PipeWire thread loop");
		pw_thread_loop_unlock(pw->loop);
		pw_context_destroy(pw->context);
		pw->context = NULL;
		pw_thread_loop_destroy(pw->loop);
		pw->loop = NULL;
		return false;
	}
	pw->loop_started = true;

	pw->core = pw_context_connect(pw->context, NULL, 0);
	if (!pw->core) {
		blog(LOG_WARNING,
		     "[linux-capture-audio-obs] Error creating the PipeWire core");
		pw_app_audio_instance_destroy(pw);
		return false;
	}
	pw_core_add_listener(pw->core, &pw->core_listener, &core_events, pw);

	pw->registry = pw_core_get_registry(pw->core, PW_VERSION_REGISTRY, 0);
	if (!pw->registry) {
		pw_app_audio_instance_destroy(pw);
		return false;
	}
	pw_registry_add_listener(pw->registry, &pw->registry_listener,
				 registry_events, registry_data);

	/* Create the capture stream. PW_KEY_STREAM_CAPTURE_SINK makes it
	 * record a sink (like a monitor source); PW_KEY_NODE_ALWAYS_PROCESS
	 * keeps it processing even if the target is temporarily silent. */
	const char *source_name = obs_source_get_name(source);
	struct pw_properties *stream_props = pw_properties_new(
		PW_KEY_MEDIA_NAME, source_name, PW_KEY_MEDIA_TYPE, "Audio",
		PW_KEY_MEDIA_CATEGORY, "Capture", PW_KEY_MEDIA_ROLE,
		"Production", PW_KEY_NODE_WANT_DRIVER, "false",
		PW_KEY_STREAM_CAPTURE_SINK, "true",
		PW_KEY_NODE_ALWAYS_PROCESS, "true", NULL);
	pw_properties_setf(stream_props, PW_KEY_NODE_NAME, "OBS: %s",
			   source_name);

	pw->audio.output = source;
	/* pw_stream_new() takes ownership of the properties, so do NOT
	 * free stream_props here (a double free corrupts the stream's
	 * properties and crashes libpipewire later, e.g. in
	 * pw_stream_update_properties()). */
	pw->audio.stream = pw_stream_new(pw->core, source_name, stream_props);
	if (!pw->audio.stream) {
		blog(LOG_WARNING,
		     "[linux-capture-audio-obs] Failed to create the PipeWire stream");
		pw_app_audio_instance_destroy(pw);
		return false;
	}
	pw_stream_add_listener(pw->audio.stream, &pw->audio.stream_listener,
			       &stream_events, &pw->audio);

	return true;
}

void pw_app_audio_instance_destroy(struct pw_app_audio_instance *pw)
{
	if (!pw || !pw->loop)
		return;

	if (pw->audio.stream) {
		spa_hook_remove(&pw->audio.stream_listener);
		if (pw_stream_get_state(pw->audio.stream, NULL) !=
		    PW_STREAM_STATE_UNCONNECTED)
			pw_stream_disconnect(pw->audio.stream);
		pw_stream_destroy(pw->audio.stream);
		pw->audio.stream = NULL;
	}
	if (pw->registry) {
		spa_hook_remove(&pw->registry_listener);
		spa_zero(pw->registry_listener);
		pw_proxy_destroy((struct pw_proxy *)pw->registry);
		pw->registry = NULL;
	}
	/* The caller normally holds the loop lock. Initialization failures
	 * also use this path, so release it exactly once before stopping. */
	pw_thread_loop_unlock(pw->loop);
	if (pw->loop_started) {
		pw_thread_loop_stop(pw->loop);
		pw->loop_started = false;
	}

	if (pw->core) {
		spa_hook_remove(&pw->core_listener);
		spa_zero(pw->core_listener);
		pw_core_disconnect(pw->core);
		pw->core = NULL;
	}
	if (pw->context) {
		pw_context_destroy(pw->context);
		pw->context = NULL;
	}
	pw_thread_loop_destroy(pw->loop);
	pw->loop = NULL;
}

void pw_app_audio_instance_sync(struct pw_app_audio_instance *pw)
{
	pw->seq = pw_core_sync(pw->core, PW_ID_CORE, pw->seq);
}
