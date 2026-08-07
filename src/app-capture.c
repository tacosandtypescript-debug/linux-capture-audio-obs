/* app-capture.c
 *
 * OBS source "App Audio Capture (PipeWire)".
 *
 * Architecture:
 *
 *   App target ──(link-factory)──▶ [virtual null-audio-sink] ──▶ pw_stream (INPUT)
 *                                                                      │
 *                                                     obs_source_output_audio
 *
 * One source captures ONE application (all of its audio ports are linked
 * into the virtual sink, mixed by PipeWire); our capture stream records
 * that sink only, so we never touch the system-wide audio. To capture
 * several applications at once, the user simply adds another instance of
 * this source and picks the other application. Links are created per
 * application port and die with them, so an app closing/reopening is
 * re-connected automatically through the registry events.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include "app-capture.h"
#include "app-enum.h"
#include "pipewire-common.h"

#include <util/darray.h>
#include <util/dstr.h>
#include <util/platform.h>

#include <spa/param/audio/raw.h>

#include <stdlib.h>
#include <string.h>

#define SETTING_TARGET "target"
#define SETTING_EXCEPT "except"
#define SETTING_MATCH_PRIORITY "match_priority"
#define SETTING_REFRESH "refresh"

enum match_priority {
	MATCH_PRIORITY_BINARY_NAME,
	MATCH_PRIORITY_APP_NAME
};

/* ------------------------------------------------------------------ */
/* Data structures                                                    */
/* ------------------------------------------------------------------ */

struct sink_port {
	uint32_t id;
	char *channel; /* "FL", "FR", ... */
};

/* A link between one app output port and the capture sink input port */
struct sink_link {
	struct app_capture *owner;
	struct pw_proxy *proxy;
	struct spa_hook proxy_listener;
};

struct app_capture {
	obs_source_t *source;

	struct pw_app_audio_instance pw;
	struct app_enum *en;
	struct spa_hook sink_registry_listener;

	struct {
		struct pw_proxy *proxy;
		struct spa_hook proxy_listener;
		uint32_t id;
		uint32_t serial;
		uint32_t channels;
		char position[64];
		bool stream_connected;
		bool finalized; /* all ports collected, ready to connect */
		DARRAY(struct sink_port) ports;
		DARRAY(struct sink_link *) links;
	} sink;

	enum match_priority match_priority;
	DARRAY(char *) selections;
	bool except;

	/* Set from the PipeWire loop thread to indicate that the app list
	 * or sink layout changed. Cleared under pw_thread_loop_lock when
	 * connect_targets() runs (from update() or show()). */
	bool reconnect_pending;
	/* True while an obs_queue_task() update is already scheduled, so we
	 * do not spam the UI thread with one task per registry event. */
	bool reconnect_queued;
};

/* ------------------------------------------------------------------ */
/* Forward declarations                                               */
/* ------------------------------------------------------------------ */

static void connect_targets(struct app_capture *pwac);
static void finalize_capture_sink(struct app_capture *pwac);
static void request_reconnect(struct app_capture *pwac);

/* ------------------------------------------------------------------ */
/* Capture sink                                                       */
/* ------------------------------------------------------------------ */

static void destroy_sink_links(struct app_capture *pwac)
{
	while (pwac->sink.links.num > 0) {
		struct sink_link *link =
			pwac->sink.links.array[pwac->sink.links.num - 1];
		if (!link || !link->proxy) {
			da_erase(pwac->sink.links, pwac->sink.links.num - 1);
			continue;
		}
		struct pw_proxy *proxy = link->proxy;
		link->proxy = NULL;
		pw_proxy_destroy(proxy);
	}
}

static void on_link_removed(void *data)
{
	struct sink_link *l = data;
	struct pw_proxy *proxy = l->proxy;
	l->proxy = NULL;
	if (proxy)
		pw_proxy_destroy(proxy);
}

static void on_link_destroyed(void *data)
{
	struct sink_link *l = data;
	struct app_capture *pwac = l->owner;
	if (!pwac)
		return;

	spa_hook_remove(&l->proxy_listener);
	for (size_t i = 0; i < pwac->sink.links.num; i++) {
		if (pwac->sink.links.array[i] == l) {
			da_erase(pwac->sink.links, i);
			break;
		}
	}
	/* The user data is owned by the PipeWire proxy and is released with
	 * it after this callback returns. */
	l->owner = NULL;
}

static const struct pw_proxy_events link_proxy_events = {
	PW_VERSION_PROXY_EVENTS,
	.removed = on_link_removed,
	.destroy = on_link_destroyed,
};

/* The name that represents an app in the UI and the primary match key,
 * according to the match priority setting (binary first, or application
 * name first). Falls back to the other field when the preferred one is
 * not available. */
static const char *app_priority_name(struct app_capture *pwac,
				     const struct app_entry *app)
{
	const char *binary = app->binary;
	if (!binary)
		binary = app_enum_client_binary(pwac->en, app->client_id);

	if (pwac->match_priority == MATCH_PRIORITY_BINARY_NAME)
		return binary ? binary : app->app_name;
	return app->app_name ? app->app_name : binary;
}

/* Nice display name for the dropdown: node.description when present
 * (e.g. "Firefox"), otherwise the priority name. */
static const char *app_display_name(struct app_capture *pwac,
				    const struct app_entry *app)
{
	if (app->description && *app->description)
		return app->description;
	return app_priority_name(pwac, app);
}

static bool app_matches(struct app_capture *pwac, const struct app_entry *app)
{
	/* The priority field is matched first, then the other names, so
	 * manually typed selections keep working regardless of the
	 * priority. */
	const char *primary = app_priority_name(pwac, app);

	bool match = false;
	for (size_t i = 0; i < pwac->selections.num && !match; i++) {
		const char *sel = pwac->selections.array[i];
		if (!sel || !*sel)
			continue;
		match = (primary && astrcmpi(sel, primary) == 0) ||
			(app->node_name && astrcmpi(sel, app->node_name) == 0) ||
			(app->app_name && astrcmpi(sel, app->app_name) == 0) ||
			(app->description &&
			 astrcmpi(sel, app->description) == 0) ||
			(app->binary && astrcmpi(sel, app->binary) == 0);
	}

	return match ^ pwac->except;
}

static void link_port_to_sink(struct app_capture *pwac, uint32_t node_id,
			      const struct app_port *port)
{
	/* Find the capture sink input port for this channel */
	uint32_t sink_port_id = 0;
	if (pwac->sink.channels == 1 && pwac->sink.ports.num >= 1) {
		sink_port_id = pwac->sink.ports.array[0].id;
	} else {
		for (size_t i = 0; i < pwac->sink.ports.num; i++) {
			if (astrcmpi(pwac->sink.ports.array[i].channel,
				     port->channel) == 0) {
				sink_port_id = pwac->sink.ports.array[i].id;
				break;
			}
		}
	}
	if (!sink_port_id) {
		blog(LOG_WARNING,
		     "[linux-capture-audio-obs] No capture sink port for channel %s",
		     port->channel);
		return;
	}

	struct pw_properties *props =
		pw_properties_new(PW_KEY_OBJECT_LINGER, "false", NULL);
	pw_properties_setf(props, PW_KEY_LINK_OUTPUT_NODE, "%u", node_id);
	pw_properties_setf(props, PW_KEY_LINK_OUTPUT_PORT, "%u", port->id);
	pw_properties_setf(props, PW_KEY_LINK_INPUT_NODE, "%u",
			   pwac->sink.id);
	pw_properties_setf(props, PW_KEY_LINK_INPUT_PORT, "%u", sink_port_id);

	struct pw_proxy *link = pw_core_create_object(
		pwac->pw.core, "link-factory", PW_TYPE_INTERFACE_Link,
		PW_VERSION_LINK, &props->dict, sizeof(struct sink_link));
	pw_properties_free(props);
	if (!link) {
		blog(LOG_WARNING,
		     "[linux-capture-audio-obs] Failed to create link from node %u port %u",
		     node_id, port->id);
		return;
	}

	struct sink_link *l = pw_proxy_get_user_data(link);
	l->owner = pwac;
	l->proxy = link;
	pw_proxy_add_listener(link, &l->proxy_listener, &link_proxy_events, l);
	*da_push_back_new(pwac->sink.links) = l;
}

static void connect_targets(struct app_capture *pwac)
{
	if (!pwac->sink.proxy || pwac->sink.id == SPA_ID_INVALID ||
	    !pwac->sink.finalized)
		return;

	destroy_sink_links(pwac);

	/* Snapshot everything needed for linking as plain values FIRST. */
	struct target_port {
		uint32_t node_id;
		uint32_t port_id;
		char channel[16];
	} targets[64];
	size_t n_targets = 0;
	size_t n = app_enum_app_count(pwac->en);
	for (size_t i = 0; i < n && n_targets < 64; i++) {
		const struct app_entry *app = app_enum_app_get(pwac->en, i);
		if (!app_matches(pwac, app))
			continue;
		for (size_t p = 0; p < app->n_ports && n_targets < 64; p++) {
			struct target_port *t = &targets[n_targets++];
			t->node_id = app->node_id;
			t->port_id = app->ports[p].id;
			snprintf(t->channel, sizeof(t->channel), "%s",
				 app->ports[p].channel);
		}
	}

	/* Then create the links from the snapshot (plain values, immune to
	 * reentrant registry events). */
	for (size_t k = 0; k < n_targets; k++) {
		struct app_port port = {
			.id = targets[k].port_id,
			.channel = targets[k].channel,
		};
		link_port_to_sink(pwac, targets[k].node_id, &port);
	}
}

static void on_sink_bound(void *data, uint32_t global_id)
{
	struct app_capture *pwac = data;
	pwac->sink.id = global_id;
	da_init(pwac->sink.ports);
}

static void on_sink_removed(void *data)
{
	struct app_capture *pwac = data;
	struct pw_proxy *proxy = pwac->sink.proxy;
	pwac->sink.proxy = NULL;
	if (proxy)
		pw_proxy_destroy(proxy);
}

static void on_sink_destroyed(void *data)
{
	struct app_capture *pwac = data;

	spa_hook_remove(&pwac->sink.proxy_listener);
	spa_zero(pwac->sink.proxy_listener);

	for (size_t i = 0; i < pwac->sink.ports.num; i++)
		bfree((void *)pwac->sink.ports.array[i].channel);
	da_free(pwac->sink.ports);

	destroy_sink_links(pwac);

	pwac->sink.id = SPA_ID_INVALID;
	pwac->sink.serial = SPA_ID_INVALID;
	pwac->sink.stream_connected = false;
	pwac->sink.finalized = false;
	pwac->sink.proxy = NULL;
}

static const struct pw_proxy_events sink_proxy_events = {
	PW_VERSION_PROXY_EVENTS,
	.bound = on_sink_bound,
	.removed = on_sink_removed,
	.destroy = on_sink_destroyed,
};

static void make_capture_sink(struct app_capture *pwac, uint32_t channels,
			      const char *position)
{
	struct pw_properties *props = pw_properties_new(
		PW_KEY_FACTORY_NAME, "support.null-audio-sink",
		PW_KEY_MEDIA_CLASS, "Audio/Sink", PW_KEY_NODE_VIRTUAL, "true",
		PW_KEY_NODE_WANT_DRIVER, "false",
		SPA_KEY_AUDIO_POSITION, position, NULL);
	pw_properties_setf(props, PW_KEY_NODE_NAME, "OBS: %s",
			   obs_source_get_name(pwac->source));
	pw_properties_setf(props, PW_KEY_AUDIO_CHANNELS, "%u", channels);

	pwac->sink.proxy = pw_core_create_object(
		pwac->pw.core, "adapter", PW_TYPE_INTERFACE_Node,
		PW_VERSION_NODE, &props->dict, 0);
	pw_properties_free(props);
	if (!pwac->sink.proxy) {
		blog(LOG_WARNING,
		     "[linux-capture-audio-obs] Failed to create the virtual capture sink");
		return;
	}

	pwac->sink.channels = channels;
	snprintf(pwac->sink.position, sizeof(pwac->sink.position), "%s",
		 position);
	pwac->sink.id = SPA_ID_INVALID;
	pwac->sink.serial = SPA_ID_INVALID;
	pwac->sink.stream_connected = false;
	pw_proxy_add_listener(pwac->sink.proxy, &pwac->sink.proxy_listener,
			      &sink_proxy_events, pwac);

	blog(LOG_INFO,
	     "[linux-capture-audio-obs] Created virtual capture sink (%u channels, %s)",
	     channels, position);
}

static void destroy_capture_sink(struct app_capture *pwac)
{
	if (pwac->sink.stream_connected && pwac->pw.audio.stream) {
		pw_stream_disconnect(pwac->pw.audio.stream);
		pwac->sink.stream_connected = false;
	}
	if (!pwac->sink.proxy)
		return;

	struct pw_proxy *proxy = pwac->sink.proxy;
	pwac->sink.proxy = NULL;
	pwac->sink.id = SPA_ID_INVALID;
	pwac->sink.serial = SPA_ID_INVALID;
	pwac->sink.finalized = false;
	pw_proxy_destroy(proxy);
}

static void register_sink_port(struct app_capture *pwac, uint32_t id,
			       const char *channel)
{
	for (size_t i = 0; i < pwac->sink.ports.num; i++)
		if (pwac->sink.ports.array[i].id == id)
			return;

	struct sink_port *p = da_push_back_new(pwac->sink.ports);
	p->id = id;
	p->channel = bstrdup(channel);
	finalize_capture_sink(pwac);
}

static void finalize_capture_sink(struct app_capture *pwac)
{
	if (!pwac->sink.proxy || pwac->sink.id == SPA_ID_INVALID ||
	    pwac->sink.serial == SPA_ID_INVALID ||
	    pwac->sink.ports.num != pwac->sink.channels)
		return;

	pwac->sink.finalized = true;

	if (!pwac->sink.stream_connected) {
		if (pw_app_audio_stream_connect(&pwac->pw.audio, pwac->sink.id,
						pwac->sink.serial,
						pwac->sink.channels) == 0) {
			pwac->sink.stream_connected = true;
			blog(LOG_INFO,
			     "[linux-capture-audio-obs] Stream connected to sink %u\n",
			     pwac->sink.id);
		} else {
			blog(LOG_WARNING,
			     "[linux-capture-audio-obs] Error connecting stream to capture sink %u",
			     pwac->sink.id);
		}
	}

	/* Re-create the links from the OBS thread (safe: not in a
	 * PipeWire callback). If we are already inside the loop thread
	 * (called from register_sink_port which runs on the PipeWire
	 * loop), this is deferred — reconnect_pending will be picked up
	 * by the next call to update() or create().
	 *
	 * Note: da_push_back_new() is now used everywhere, so the node
	 * array is never corrupted by reentrant registry events. */
	pwac->reconnect_pending = true;
	request_reconnect(pwac);
}

/* ------------------------------------------------------------------ */
/* Registry events for the capture sink's own ports and serial        */
/* ------------------------------------------------------------------ */

static void on_global(void *data, uint32_t id, uint32_t permissions,
		      const char *type, uint32_t version,
		      const struct spa_dict *props)
{
	UNUSED_PARAMETER(permissions);
	UNUSED_PARAMETER(version);

	struct app_capture *pwac = data;
	if (!type)
		return;

	if (strcmp(type, PW_TYPE_INTERFACE_Port) == 0) {
		const char *nid = spa_dict_lookup(props, PW_KEY_NODE_ID);
		const char *dir = spa_dict_lookup(props, PW_KEY_PORT_DIRECTION);
		const char *chn = spa_dict_lookup(props, PW_KEY_AUDIO_CHANNEL);
		if (!nid || !dir || !chn)
			return;
		if (astrcmpi(dir, "in") == 0 &&
		    strtoul(nid, NULL, 10) == pwac->sink.id)
			register_sink_port(pwac, id, chn);
	} else if (strcmp(type, PW_TYPE_INTERFACE_Node) == 0 &&
		   id == pwac->sink.id) {
		const char *ser = spa_dict_lookup(props, PW_KEY_OBJECT_SERIAL);
		if (ser)
			pwac->sink.serial = strtoul(ser, NULL, 10);
		finalize_capture_sink(pwac);
	}
}

static const struct pw_registry_events sink_registry_events = {
	PW_VERSION_REGISTRY_EVENTS,
	.global = on_global,
};

/* ------------------------------------------------------------------ */
/* Enumeration callbacks                                              */
/* ------------------------------------------------------------------ */

/* Payload for the deferred reconnect task: a strong reference to the
 * source, so the task is safe even if the source is destroyed before
 * the UI thread runs it. */
struct reconnect_task_data {
	obs_source_t *source;
};

static void reconnect_task(void *param)
{
	struct reconnect_task_data *t = param;
	obs_data_t *settings = obs_source_get_settings(t->source);
	obs_source_update(t->source, settings);
	obs_data_release(settings);
	obs_source_release(t->source);
	bfree(t);
}

/* Schedule an update() on the OBS UI thread. Called from the PipeWire
 * loop thread when apps appear/disappear so the links are re-created
 * automatically, without waiting for the user to open properties. */
static void request_reconnect(struct app_capture *pwac)
{
	if (pwac->reconnect_queued)
		return;
	pwac->reconnect_queued = true;

	struct reconnect_task_data *t = bzalloc(sizeof(*t));
	t->source = obs_source_get_ref(pwac->source);
	if (!t->source) {
		/* Source is being destroyed; nothing to reconnect. */
		bfree(t);
		pwac->reconnect_queued = false;
		return;
	}
	obs_queue_task(OBS_TASK_UI, reconnect_task, t, false);
}

static void on_apps_changed(void *user)
{
	struct app_capture *pwac = user;
	pwac->reconnect_pending = true;
	request_reconnect(pwac);
}

static void on_default_sink(void *user, uint32_t channels,
			    const char *position)
{
	struct app_capture *pwac = user;

	if (!pwac->sink.proxy || pwac->sink.channels != channels ||
	    strcmp(pwac->sink.position, position) != 0) {
		destroy_capture_sink(pwac);
		make_capture_sink(pwac, channels, position);
		pwac->reconnect_pending = true;
		request_reconnect(pwac);
	}
}

static const struct app_enum_callbacks enum_callbacks = {
	.on_apps_changed = on_apps_changed,
	.on_default_sink = on_default_sink,
};

/* ------------------------------------------------------------------ */
/* Properties UI                                                      */
/* ------------------------------------------------------------------ */

/* Fill the dropdown with the apps that are CURRENTLY producing audio
 * (state == running) listed first and marked, then the rest. Dedupes by
 * display name so multi-port apps appear once. */
static void populate_apps_list(obs_property_t *list, struct app_capture *pwac)
{
	pw_thread_loop_lock(pwac->pw.loop);
	size_t n = app_enum_app_count(pwac->en);

	/* Two passes: running apps first, then the rest. */
	for (int pass = 0; pass < 2; pass++) {
		for (size_t i = 0; i < n; i++) {
			const struct app_entry *app = app_enum_app_get(pwac->en, i);
			bool running = app->state == PW_NODE_STATE_RUNNING;
			if ((pass == 0) != running)
				continue;

			const char *name = app_display_name(pwac, app);
			if (!name)
				continue;

			bool duplicate = false;
			size_t count = obs_property_list_item_count(list);
			for (size_t j = 0; j < count; j++) {
				const char *existing =
					obs_property_list_item_string(list, j);
				if (existing && astrcmpi(existing, name) == 0) {
					duplicate = true;
					break;
				}
			}
			if (duplicate)
				continue;

			/* Show a marker for apps that are producing audio
			 * right now so the user can tell them apart. */
			struct dstr label = {0};
			dstr_copy(&label, name);
			if (running)
				dstr_cat(&label, obs_module_text("NowPlaying"));
			obs_property_list_add_string(list, label.array, name);
			dstr_free(&label);
		}
	}

	pw_thread_loop_unlock(pwac->pw.loop);
}

static bool refresh_clicked(obs_properties_t *props, obs_property_t *property,
			    void *data)
{
	UNUSED_PARAMETER(props);
	UNUSED_PARAMETER(property);
	struct app_capture *pwac = data;

	/* Trigger update() which re-runs connect_targets() under the loop
	 * lock (safe), rebuilding links for the current selections. */
	obs_data_t *settings = obs_source_get_settings(pwac->source);
	obs_source_update(pwac->source, settings);
	obs_data_release(settings);
	return true;
}

/* Repopulate the target list when the match priority changes, so the
 * displayed names reflect the new preference immediately. */
static bool match_priority_modified(void *data, obs_properties_t *props,
				    obs_property_t *property,
				    obs_data_t *settings)
{
	UNUSED_PARAMETER(property);
	struct app_capture *pwac = data;

	/* Apply the new priority right away so the repopulation below uses
	 * it (update() will set the same value afterwards). The write must
	 * hold the loop lock: the loop thread reads match_priority in
	 * app_matches(). */
	pw_thread_loop_lock(pwac->pw.loop);
	pwac->match_priority =
		obs_data_get_int(settings, SETTING_MATCH_PRIORITY);
	pw_thread_loop_unlock(pwac->pw.loop);

	obs_property_t *list = obs_properties_get(props, SETTING_TARGET);
	if (list) {
		obs_property_list_clear(list);
		populate_apps_list(list, pwac);
	}
	return true;
}

static obs_properties_t *app_capture_properties(void *data)
{
	struct app_capture *pwac = data;

	obs_properties_t *props = obs_properties_create();

	/* One source = one application. To capture more, add another
	 * instance of this source and pick the other application. */
	obs_property_t *target = obs_properties_add_list(
		props, SETTING_TARGET, obs_module_text("Application"),
		OBS_COMBO_TYPE_EDITABLE, OBS_COMBO_FORMAT_STRING);
	obs_property_set_long_description(target,
					  obs_module_text("ApplicationTip"));
	populate_apps_list(target, pwac);

	obs_property_t *match_priority = obs_properties_add_list(
		props, SETTING_MATCH_PRIORITY,
		obs_module_text("MatchPriority"), OBS_COMBO_TYPE_LIST,
		OBS_COMBO_FORMAT_INT);
	obs_property_list_add_int(match_priority,
				  obs_module_text("MatchBinaryFirst"),
				  MATCH_PRIORITY_BINARY_NAME);
	obs_property_list_add_int(match_priority,
				  obs_module_text("MatchAppNameFirst"),
				  MATCH_PRIORITY_APP_NAME);
	obs_property_set_modified_callback2(match_priority,
					    match_priority_modified, pwac);

	obs_properties_add_bool(props, SETTING_EXCEPT,
				obs_module_text("Except"));
	obs_properties_add_button2(props, SETTING_REFRESH,
				   obs_module_text("Refresh"), refresh_clicked,
				   pwac);

	return props;
}

static void clear_selections(struct app_capture *pwac)
{
	for (size_t i = 0; i < pwac->selections.num; i++)
		bfree(pwac->selections.array[i]);
	pwac->selections.num = 0;
}

/* The editable combo saves the *visible* dropdown text, which for apps
 * currently producing audio includes the localized "(now playing)"
 * marker (e.g. "firefox-bin (sonando)"). Strip it here so the stored
 * target matches the clean app names again. We also try the en-US
 * marker so targets saved under another locale keep working after OBS
 * switches language. */
static void strip_now_playing_marker(char *sel)
{
	static const char *const known_markers[] = {
		" (sonando)", /* es-ES */
		" (playing)", /* en-US */
	};

	const char *current = obs_module_text("NowPlaying");
	if (current && *current) {
		size_t ml = strlen(current);
		size_t sl = strlen(sel);
		if (sl >= ml && astrcmpi(sel + sl - ml, current) == 0) {
			sel[sl - ml] = '\0';
			return;
		}
	}

	for (size_t k = 0; k < sizeof(known_markers) / sizeof(*known_markers);
	     k++) {
		size_t ml = strlen(known_markers[k]);
		size_t sl = strlen(sel);
		if (sl >= ml && astrcmpi(sel + sl - ml, known_markers[k]) == 0) {
			sel[sl - ml] = '\0';
			return;
		}
	}
}

static void build_selections(struct app_capture *pwac, obs_data_t *settings)
{
	char *sel = bstrdup(obs_data_get_string(settings, SETTING_TARGET));
	if (!sel)
		return;
	strip_now_playing_marker(sel);
	if (*sel)
		*da_push_back_new(pwac->selections) = sel;
	else
		bfree(sel);
}

static void app_capture_defaults(obs_data_t *settings)
{
	obs_data_set_default_int(settings, SETTING_MATCH_PRIORITY,
				 MATCH_PRIORITY_BINARY_NAME);
	obs_data_set_default_string(settings, SETTING_TARGET, "");
	obs_data_set_default_bool(settings, SETTING_EXCEPT, false);
}

/* ------------------------------------------------------------------ */
/* Source lifecycle                                                   */
/* ------------------------------------------------------------------ */

static const char *app_capture_get_name(void *data)
{
	UNUSED_PARAMETER(data);
	return obs_module_text("SourceName");
}

static void *app_capture_create(obs_data_t *settings, obs_source_t *source)
{
	struct app_capture *pwac = bzalloc(sizeof(struct app_capture));
	pwac->source = source;

	if (!app_enum_init(&pwac->en, &pwac->pw, &enum_callbacks, pwac))
		goto fail;
	if (!pw_app_audio_instance_init(&pwac->pw,
					app_enum_registry_events(), pwac->en,
					source))
		goto fail;

	/* The instance init left the thread loop locked; wire up the
	 * remaining listener and the initial settings before unlocking. */
	pw_registry_add_listener(pwac->pw.registry,
				 &pwac->sink_registry_listener,
				 &sink_registry_events, pwac);

	pwac->match_priority =
		obs_data_get_int(settings, SETTING_MATCH_PRIORITY);
	pwac->except = obs_data_get_bool(settings, SETTING_EXCEPT);
	build_selections(pwac, settings);

	pw_app_audio_instance_sync(&pwac->pw);
	pw_thread_loop_unlock(pwac->pw.loop);

	/* Cycle the loop once to let the sink ports be enumerated and
	 * finalize_capture_sink() mark the sink as finalized. */
	pw_thread_loop_lock(pwac->pw.loop);
	pw_app_audio_instance_sync(&pwac->pw);
	pw_thread_loop_unlock(pwac->pw.loop);

	/* Now the sink is finalized; connect the initial targets. */
	pw_thread_loop_lock(pwac->pw.loop);
	connect_targets(pwac);
	pwac->reconnect_pending = false;
	pwac->reconnect_queued = false;
	pw_thread_loop_unlock(pwac->pw.loop);

	return pwac;

fail:
	if (pwac->pw.loop) {
		/* A failed init may have returned with the loop stopped and
		 * unlocked (for example, thread-loop start failure). */
		pw_thread_loop_lock(pwac->pw.loop);
		app_enum_destroy(pwac->en);
		pw_app_audio_instance_destroy(&pwac->pw);
	} else if (pwac->en) {
		app_enum_destroy(pwac->en);
	}
	clear_selections(pwac);
	da_free(pwac->selections);
	bfree(pwac);
	return NULL;
}

static void app_capture_destroy(void *data)
{
	struct app_capture *pwac = data;

	pw_thread_loop_lock(pwac->pw.loop);
	spa_hook_remove(&pwac->sink_registry_listener);
	destroy_capture_sink(pwac);
	app_enum_destroy(pwac->en);
	pw_app_audio_instance_destroy(&pwac->pw); /* unlocks the loop */
	clear_selections(pwac);
	da_free(pwac->selections);
	bfree(pwac);
}

static void app_capture_update(void *data, obs_data_t *settings)
{
	struct app_capture *pwac = data;

	/* connect_targets() is called from here (settings changed) and from
	 * create() (initial setup). The PipeWire callbacks only set
	 * reconnect_pending and finalize_capture_sink sets it too;
	 * the actual linking always runs from the OBS thread under the
	 * loop lock. */
	pw_thread_loop_lock(pwac->pw.loop);
	pwac->match_priority =
		obs_data_get_int(settings, SETTING_MATCH_PRIORITY);
	pwac->except = obs_data_get_bool(settings, SETTING_EXCEPT);
	clear_selections(pwac);
	build_selections(pwac, settings);
	connect_targets(pwac);
	pwac->reconnect_pending = false;
	pwac->reconnect_queued = false;
	pw_thread_loop_unlock(pwac->pw.loop);
}

static void app_capture_show(void *data)
{
	struct app_capture *pwac = data;

	pw_thread_loop_lock(pwac->pw.loop);
	pw_stream_set_active(pwac->pw.audio.stream, true);
	pw_thread_loop_unlock(pwac->pw.loop);
}

static void app_capture_hide(void *data)
{
	struct app_capture *pwac = data;

	pw_thread_loop_lock(pwac->pw.loop);
	pw_stream_set_active(pwac->pw.audio.stream, false);
	pw_thread_loop_unlock(pwac->pw.loop);
}

/* ------------------------------------------------------------------ */
/* Registration                                                       */
/* ------------------------------------------------------------------ */

void app_capture_register(void)
{
	static const struct obs_source_info app_capture_source_info = {
		.id = "app_audio_capture_pipewire",
		.type = OBS_SOURCE_TYPE_INPUT,
		.output_flags = OBS_SOURCE_AUDIO,
		.get_name = app_capture_get_name,
		.create = app_capture_create,
		.destroy = app_capture_destroy,
		.get_defaults = app_capture_defaults,
		.get_properties = app_capture_properties,
		.update = app_capture_update,
		.show = app_capture_show,
		.hide = app_capture_hide,
		.icon_type = OBS_ICON_TYPE_PROCESS_AUDIO_OUTPUT,
	};

	obs_register_source(&app_capture_source_info);
}
