/* app-enum.h
 *
 * Enumeration of applications currently emitting audio (PipeWire nodes
 * with media.class "Stream/Output/Audio"), plus discovery of the system
 * default sink channel layout.
 *
 * All functions that read the internal state must be called with the
 * PipeWire thread loop locked (the registry callbacks already run on the
 * loop thread).
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#pragma once

#include <obs-module.h>
#include <pipewire/pipewire.h>

#ifdef __cplusplus
extern "C" {
#endif

struct pw_app_audio_instance;

/* One output port of an application node */
struct app_port {
	uint32_t id;
	char *channel; /* "FL", "FR", ... */
};

/* One application currently emitting audio */
struct app_entry {
	uint32_t node_id;
	uint32_t client_id;
	uint32_t pid; /* application.process.id, 0 if unknown */
	char *app_name;
	char *node_name;
	char *description; /* node.description, nice display name, may be NULL */
	char *binary;      /* application.process.binary, may be NULL */
	enum pw_node_state state; /* running = producing audio right now */
	struct app_port ports[8];
	size_t n_ports;
};

struct app_enum_callbacks {
	/* Fired whenever an app (or its ports) appears/disappears. Runs on
	 * the PipeWire loop thread. */
	void (*on_apps_changed)(void *user);
	/* Fired when the default sink's channel layout is (re)negotiated.
	 * `position` is a comma separated list, e.g. "FL,FR". */
	void (*on_default_sink)(void *user, uint32_t channels,
				const char *position);
};

struct app_enum;

/* Allocate and initialize (does not start anything; the registry events
 * are wired to the instance's registry listener).
 * @return true on success, false on error (*out is NULL then). */
bool app_enum_init(struct app_enum **out, struct pw_app_audio_instance *pw,
		   const struct app_enum_callbacks *callbacks, void *user);

/* Destroy all tracked objects and free the enum. Call with the thread
 * loop locked. */
void app_enum_destroy(struct app_enum *e);

/* Registry events vtable to hand to pw_app_audio_instance_init(). */
const struct pw_registry_events *app_enum_registry_events(void);

/* Accessors (call with the thread loop locked) */
size_t app_enum_app_count(struct app_enum *e);
const struct app_entry *app_enum_app_get(struct app_enum *e, size_t index);

/* Binary name of a client (may be NULL). Call with the loop locked. */
const char *app_enum_client_binary(struct app_enum *e, uint32_t client_id);

#ifdef __cplusplus
}
#endif
