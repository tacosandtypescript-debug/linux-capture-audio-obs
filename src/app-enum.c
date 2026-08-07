/* app-enum.c
 *
 * Tracks, via the PipeWire registry:
 *  - application output nodes (media.class "Stream/Output/Audio") and their
 *    ports, so the user can pick the application to capture;
 *  - clients (to map binary names) and system sinks (to clone the
 *    default sink's channel layout for the virtual capture sink).
 *
 * Applications and clients are tracked from registry global /
 * global_remove events. Application nodes are also bound so their state and
 * late properties can be observed; clients remain lightweight registry-only
 * records.
 *
 * All state is only touched on the PipeWire loop thread.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include "app-enum.h"
#include "pipewire-common.h"

#include <util/darray.h>
#include <util/dstr.h>
#include <util/platform.h>

#include <pipewire/extensions/metadata.h>
#include <spa/debug/types.h>
#include <spa/utils/json.h>

#include <stdlib.h>
#include <string.h>

struct app_node {
	struct app_enum *owner;
	struct app_entry entry;

	/* Bound proxy: needed to learn the node state (running/idle) and the
	 * properties that are NOT present in the registry global event
	 * (application.process.binary, node.description). */
	struct pw_proxy *proxy;
	struct spa_hook node_listener;
	struct spa_hook proxy_listener;
};

struct app_client {
	struct app_enum *owner;
	uint32_t id;
	char *binary;
};

struct app_sink {
	uint32_t id;
	char *name;
};

struct app_enum {
	struct pw_app_audio_instance *pw;
	struct app_enum_callbacks cb;
	void *user;
	bool destroying;

	DARRAY(struct app_node *) nodes;
	DARRAY(struct app_client *) clients;
	DARRAY(struct app_sink) sinks;

	/* Default sink info (channels/position) */
	struct {
		char *name;
		uint32_t id;
		uint32_t pending_id;
		uint32_t channels;
		char position[64];
		bool ready;
		struct pw_proxy *proxy;
		struct spa_hook node_listener;
		struct spa_hook proxy_listener;
	} def;

	/* "default" metadata object */
	struct {
		uint32_t id;
		struct pw_proxy *proxy;
		struct spa_hook metadata_listener;
		struct spa_hook proxy_listener;
	} metadata;
};

/* ------------------------------------------------------------------ */
/* Small helpers                                                      */
/* ------------------------------------------------------------------ */

static void fire_apps_changed(struct app_enum *e)
{
	if (!e->destroying && e->cb.on_apps_changed)
		e->cb.on_apps_changed(e->user);
}

static void free_app_node(struct app_node *n)
{
	for (size_t p = 0; p < n->entry.n_ports; p++)
		bfree((void *)n->entry.ports[p].channel);
	bfree((void *)n->entry.app_name);
	bfree((void *)n->entry.node_name);
	bfree((void *)n->entry.description);
	bfree((void *)n->entry.binary);
	bfree(n);
}

static void destroy_default_sink_proxy(struct app_enum *e)
{
	if (!e->def.proxy)
		return;

	struct pw_proxy *proxy = e->def.proxy;
	e->def.proxy = NULL;
	e->def.id = SPA_ID_INVALID;
	pw_proxy_destroy(proxy);
}

static void destroy_metadata_proxy(struct app_enum *e)
{
	if (!e->metadata.proxy)
		return;

	struct pw_proxy *proxy = e->metadata.proxy;
	e->metadata.proxy = NULL;
	e->metadata.id = SPA_ID_INVALID;
	pw_proxy_destroy(proxy);
}

/* Extract "name" from a JSON object string like {"name":"alsa_output.pci-..."}
 * (this is the value format of the default.audio.sink metadata). */
static bool json_object_find(const char *obj, const char *key, char *value,
			     size_t len)
{
	struct spa_json it[2];
	const char *v;
	char k[128];

	spa_json_init(&it[0], obj, strlen(obj));
	if (spa_json_enter_object(&it[0], &it[1]) <= 0)
		return false;

	while (spa_json_get_string(&it[1], k, sizeof(k)) > 0) {
		if (spa_streq(k, key)) {
			if (spa_json_get_string(&it[1], value, len) > 0)
				return true;
		} else if (spa_json_next(&it[1], &v) <= 0) {
			break;
		}
	}
	return false;
}

/* ------------------------------------------------------------------ */
/* Application nodes (tracked from registry globals only)             */
/* ------------------------------------------------------------------ */

static void on_app_node_info(void *data, const struct pw_node_info *info)
{
	struct app_node *n = data;
	struct app_enum *e = n->owner;
	if (!e || e->destroying)
		return;
	bool changed = false;

	if (info->state != n->entry.state) {
		n->entry.state = info->state;
		changed = true;
	}

	/* These are only available on the bound node, not in the registry
	 * global event. Capture them so the UI can show the real binary and
	 * a nice display name. */
	if (info->props) {
		const char *bin = spa_dict_lookup(info->props,
						 PW_KEY_APP_PROCESS_BINARY);
		if (bin && (!n->entry.binary ||
			    strcmp(n->entry.binary, bin) != 0)) {
			bfree((void *)n->entry.binary);
			n->entry.binary = bstrdup(bin);
			changed = true;
		}
		const char *desc = spa_dict_lookup(info->props,
						 PW_KEY_NODE_DESCRIPTION);
		if (desc && (!n->entry.description ||
			     strcmp(n->entry.description, desc) != 0)) {
			bfree((void *)n->entry.description);
			n->entry.description = bstrdup(desc);
			changed = true;
		}
	}

	if (changed)
		fire_apps_changed(e);
}

static void on_app_node_removed(void *data)
{
	struct app_node *n = data;
	if (n->proxy)
		pw_proxy_destroy(n->proxy);
}

static void on_app_node_destroyed(void *data)
{
	struct app_node *n = data;
	spa_hook_remove(&n->node_listener);
	spa_hook_remove(&n->proxy_listener);
	spa_zero(n->node_listener);
	spa_zero(n->proxy_listener);
	n->proxy = NULL;
	if (!n->owner)
		free_app_node(n);
}

static const struct pw_node_events app_node_events = {
	PW_VERSION_NODE_EVENTS,
	.info = on_app_node_info,
};

static const struct pw_proxy_events app_node_proxy_events = {
	PW_VERSION_PROXY_EVENTS,
	.removed = on_app_node_removed,
	.destroy = on_app_node_destroyed,
};

/* Bind the node so we receive state and property updates. The registry
 * global event alone does not carry the node state nor the binary name,
 * which is why apps could go undetected or mis-named before. */
static void bind_app_node(struct app_enum *e, struct app_node *n)
{
	n->proxy = pw_registry_bind(e->pw->registry, n->entry.node_id,
				    PW_TYPE_INTERFACE_Node, PW_VERSION_NODE, 0);
	if (!n->proxy)
		return;
	pw_proxy_add_object_listener(n->proxy, &n->node_listener,
				     &app_node_events, n);
	pw_proxy_add_listener(n->proxy, &n->proxy_listener,
			      &app_node_proxy_events, n);
}

static void register_app_node(struct app_enum *e, uint32_t id,
			      const struct spa_dict *props)
{
	const char *node_name = spa_dict_lookup(props, PW_KEY_NODE_NAME);
	const char *app_name = spa_dict_lookup(props, PW_KEY_APP_NAME);
	if (!app_name)
		app_name = node_name;
	if (!app_name)
		return;

	/* The server can re-emit a global for a node we already track
	 * (e.g. a stream restarting); never track the same id twice. */
	for (size_t i = 0; i < e->nodes.num; i++)
		if (e->nodes.array[i]->entry.node_id == id)
			return;

	struct app_node *n = bzalloc(sizeof(*n));
	n->owner = e;
	n->entry.node_id = id;
	n->entry.app_name = bstrdup(app_name);
	n->entry.node_name = node_name ? bstrdup(node_name) : NULL;
	n->entry.state = PW_NODE_STATE_IDLE; /* until the bound info arrives */

	const char *cid = spa_dict_lookup(props, PW_KEY_CLIENT_ID);
	if (cid)
		n->entry.client_id = strtoul(cid, NULL, 10);
	const char *pid = spa_dict_lookup(props, PW_KEY_APP_PROCESS_ID);
	if (pid)
		n->entry.pid = strtoul(pid, NULL, 10);
	const char *binary = spa_dict_lookup(props,
					     PW_KEY_APP_PROCESS_BINARY);
	if (binary)
		n->entry.binary = bstrdup(binary);
	const char *desc = spa_dict_lookup(props, PW_KEY_NODE_DESCRIPTION);
	if (desc)
		n->entry.description = bstrdup(desc);

	struct app_node **slot = da_push_back_new(e->nodes);
	*slot = n;
	bind_app_node(e, n);
	fire_apps_changed(e);
}

static void unregister_app_node(struct app_enum *e, uint32_t id)
{
	for (size_t i = 0; i < e->nodes.num; i++) {
		struct app_node *n = e->nodes.array[i];
		if (n->entry.node_id != id)
			continue;

		da_erase(e->nodes, i);
		n->owner = NULL;
		if (n->proxy) {
			struct pw_proxy *proxy = n->proxy;
			n->proxy = NULL;
			pw_proxy_destroy(proxy);
		} else {
			free_app_node(n);
		}
		fire_apps_changed(e);
		return;
	}
}

/* ------------------------------------------------------------------ */
/* Application ports                                                  */
/* ------------------------------------------------------------------ */

static void register_app_port(struct app_enum *e, uint32_t id,
			      uint32_t node_id, const char *channel)
{
	for (size_t i = 0; i < e->nodes.num; i++) {
		struct app_node *n = e->nodes.array[i];
		if (n->entry.node_id != node_id)
			continue;

		for (size_t p = 0; p < n->entry.n_ports; p++)
			if (n->entry.ports[p].id == id)
				return; /* already tracked */

		if (n->entry.n_ports >= 8)
			return;

		struct app_port *port = &n->entry.ports[n->entry.n_ports++];
		port->id = id;
		port->channel = bstrdup(channel);
		fire_apps_changed(e);
		return;
	}
}

/* ------------------------------------------------------------------ */
/* Clients (tracked from registry globals only)                       */
/* ------------------------------------------------------------------ */

static void register_client(struct app_enum *e, uint32_t id,
			    const struct spa_dict *props)
{
	const char *binary = spa_dict_lookup(props, PW_KEY_APP_PROCESS_BINARY);
	if (!binary)
		return;

	for (size_t i = 0; i < e->clients.num; i++)
		if (e->clients.array[i]->id == id)
			return;

	struct app_client *c = bzalloc(sizeof(*c));
	c->owner = e;
	c->id = id;
	c->binary = bstrdup(binary);
	*da_push_back_new(e->clients) = c;
}

/* ------------------------------------------------------------------ */
/* System sinks + default sink layout                                 */
/* ------------------------------------------------------------------ */

static void on_default_sink_param(void *data, int seq, uint32_t id,
				  uint32_t index, uint32_t next,
				  const struct spa_pod *param)
{
	UNUSED_PARAMETER(seq);
	UNUSED_PARAMETER(index);
	UNUSED_PARAMETER(next);

	struct app_enum *e = data;
	if (id != SPA_PARAM_EnumFormat || !param)
		return;

	struct spa_audio_info_raw raw;
	if (spa_format_audio_raw_parse(param, &raw) < 0 || !raw.channels) {
		/* Cannot parse the default sink layout: fall back to stereo */
		if (!e->def.ready || e->def.channels != 2 ||
		    strcmp(e->def.position, "FL,FR") != 0) {
			e->def.channels = 2;
			snprintf(e->def.position, sizeof(e->def.position),
				 "FL,FR");
			e->def.ready = true;
			if (e->cb.on_default_sink)
				e->cb.on_default_sink(e->user, 2, "FL,FR");
		}
		return;
	}

	uint32_t channels = raw.channels;
	char position[64] = {0};
	size_t pos = 0;
	uint32_t placed = 0;
	bool aux = false;

	for (uint32_t i = 0; i < channels && i < 8; i++) {
		const char *chn = spa_debug_type_find_short_name(
			spa_type_audio_channel, raw.position[i]);
		if (!chn)
			break;
		if (strstr(chn, "AUX") != NULL) {
			/* Pro Audio profile: fall back to stereo */
			aux = true;
			break;
		}
		pos += snprintf(position + pos, sizeof(position) - pos, "%s%s",
				i ? "," : "", chn);
		placed++;
	}
	if (aux || placed == 0) {
		/* Pro Audio / unparseable: fall back to stereo */
		channels = 2;
		snprintf(position, sizeof(position), "FL,FR");
	} else if (placed != channels) {
		/* Keep channels consistent with the position we actually
		 * built (e.g. sinks with more than 8 channels). */
		channels = placed;
	}

	if (!e->def.ready || e->def.channels != channels ||
	    strcmp(e->def.position, position) != 0) {
		e->def.channels = channels;
		snprintf(e->def.position, sizeof(e->def.position), "%s",
			 position);
		e->def.ready = true;
		if (e->cb.on_default_sink)
			e->cb.on_default_sink(e->user, channels, position);
	}
}

static const struct pw_node_events default_sink_node_events = {
	PW_VERSION_NODE_EVENTS,
	.param = on_default_sink_param,
};

static void bind_default_sink_node(struct app_enum *e, uint32_t id);

static void on_default_sink_removed(void *data)
{
	struct app_enum *e = data;
	destroy_default_sink_proxy(e);
}

static void on_default_sink_destroyed(void *data)
{
	struct app_enum *e = data;
	spa_hook_remove(&e->def.node_listener);
	spa_hook_remove(&e->def.proxy_listener);
	spa_zero(e->def.node_listener);
	spa_zero(e->def.proxy_listener);
	e->def.proxy = NULL;
	e->def.id = SPA_ID_INVALID;

	if (!e->destroying && e->def.pending_id != SPA_ID_INVALID) {
		uint32_t id = e->def.pending_id;
		e->def.pending_id = SPA_ID_INVALID;
		bind_default_sink_node(e, id);
	} else {
		e->def.pending_id = SPA_ID_INVALID;
	}
}

static const struct pw_proxy_events default_sink_proxy_events = {
	PW_VERSION_PROXY_EVENTS,
	.removed = on_default_sink_removed,
	.destroy = on_default_sink_destroyed,
};

static void bind_default_sink_node(struct app_enum *e, uint32_t id)
{
	if (e->destroying || id == SPA_ID_INVALID || e->def.proxy)
		return;

	e->def.proxy = pw_registry_bind(e->pw->registry, id,
					PW_TYPE_INTERFACE_Node,
					PW_VERSION_NODE, 0);
	if (!e->def.proxy)
		return;
	e->def.id = id;

	pw_proxy_add_object_listener(e->def.proxy, &e->def.node_listener,
				     &default_sink_node_events, e);
	pw_proxy_add_listener(e->def.proxy, &e->def.proxy_listener,
			      &default_sink_proxy_events, e);
	pw_node_subscribe_params((struct pw_node *)e->def.proxy,
				 (uint32_t[]){SPA_PARAM_EnumFormat}, 1);
}

static void app_enum_set_default_sink(struct app_enum *e, const char *name)
{
	if (e->def.name && strcmp(e->def.name, name) == 0)
		return;

	bfree(e->def.name);
	e->def.name = bstrdup(name);
	e->def.ready = false;

	uint32_t sink_id = SPA_ID_INVALID;
	for (size_t i = 0; i < e->sinks.num; i++) {
		if (strcmp(e->sinks.array[i].name, name) == 0) {
			sink_id = e->sinks.array[i].id;
			break;
		}
	}

	if (e->def.proxy) {
		e->def.pending_id = sink_id;
		destroy_default_sink_proxy(e);
	} else if (sink_id != SPA_ID_INVALID) {
		bind_default_sink_node(e, sink_id);
	}
}

static void register_system_sink(struct app_enum *e, uint32_t id,
				 const struct spa_dict *props)
{
	const char *name = spa_dict_lookup(props, PW_KEY_NODE_NAME);
	if (!name)
		return;

	for (size_t i = 0; i < e->sinks.num; i++)
		if (e->sinks.array[i].id == id)
			return;

	struct app_sink *s = da_push_back_new(e->sinks);
	s->id = id;
	s->name = bstrdup(name);
	(void)s;

	/* If this is the current default sink, bind it to learn its layout */
	if (e->def.name && strcmp(e->def.name, name) == 0)
		bind_default_sink_node(e, id);
}

/* ------------------------------------------------------------------ */
/* Metadata ("default" object)                                        */
/* ------------------------------------------------------------------ */

static int on_metadata_property(void *data, uint32_t id, const char *key,
				const char *type, const char *value)
{
	UNUSED_PARAMETER(type);
	struct app_enum *e = data;
	if (e->destroying)
		return 0;
	if (id == PW_ID_CORE && key && value &&
	    strcmp(key, "default.audio.sink") == 0) {
		char name[256];
		if (json_object_find(value, "name", name, sizeof(name)) &&
		    *name)
			app_enum_set_default_sink(e, name);
	}
	return 0;
}

static const struct pw_metadata_events metadata_events = {
	PW_VERSION_METADATA_EVENTS,
	.property = on_metadata_property,
};

static void on_metadata_removed(void *data)
{
	struct app_enum *e = data;
	destroy_metadata_proxy(e);
}

static void on_metadata_destroyed(void *data)
{
	struct app_enum *e = data;
	spa_hook_remove(&e->metadata.metadata_listener);
	spa_hook_remove(&e->metadata.proxy_listener);
	spa_zero(e->metadata.metadata_listener);
	spa_zero(e->metadata.proxy_listener);
	e->metadata.proxy = NULL;
	e->metadata.id = SPA_ID_INVALID;
}

static const struct pw_proxy_events metadata_proxy_events = {
	PW_VERSION_PROXY_EVENTS,
	.removed = on_metadata_removed,
	.destroy = on_metadata_destroyed,
};

static void bind_default_metadata(struct app_enum *e, uint32_t id)
{
	if (e->destroying || e->metadata.proxy)
		return;

	e->metadata.proxy = pw_registry_bind(
		e->pw->registry, id, PW_TYPE_INTERFACE_Metadata,
		PW_VERSION_METADATA, 0);
	if (!e->metadata.proxy)
		return;

	e->metadata.id = id;
	pw_proxy_add_object_listener(e->metadata.proxy,
				     &e->metadata.metadata_listener,
				     &metadata_events, e);
	pw_proxy_add_listener(e->metadata.proxy, &e->metadata.proxy_listener,
			      &metadata_proxy_events, e);
}

/* ------------------------------------------------------------------ */
/* Registry                                                           */
/* ------------------------------------------------------------------ */

static void on_global(void *data, uint32_t id, uint32_t permissions,
		      const char *type, uint32_t version,
		      const struct spa_dict *props)
{
	UNUSED_PARAMETER(permissions);
	UNUSED_PARAMETER(version);

	struct app_enum *e = data;
	if (!type || !props)
		return;

	if (strcmp(type, PW_TYPE_INTERFACE_Node) == 0) {
		const char *mc = spa_dict_lookup(props, PW_KEY_MEDIA_CLASS);
		if (!mc)
			return;
		if (strcmp(mc, "Stream/Output/Audio") == 0)
			register_app_node(e, id, props);
		else if (strcmp(mc, "Audio/Sink") == 0)
			register_system_sink(e, id, props);
	} else if (strcmp(type, PW_TYPE_INTERFACE_Port) == 0) {
		const char *nid = spa_dict_lookup(props, PW_KEY_NODE_ID);
		const char *dir = spa_dict_lookup(props, PW_KEY_PORT_DIRECTION);
		const char *chn = spa_dict_lookup(props, PW_KEY_AUDIO_CHANNEL);
		if (!nid || !dir || !chn)
			return;
		if (astrcmpi(dir, "out") == 0)
			register_app_port(e, id, strtoul(nid, NULL, 10), chn);
	} else if (strcmp(type, PW_TYPE_INTERFACE_Client) == 0) {
		register_client(e, id, props);
	} else if (strcmp(type, PW_TYPE_INTERFACE_Metadata) == 0) {
		const char *name = spa_dict_lookup(props, PW_KEY_METADATA_NAME);
		if (name && strcmp(name, "default") == 0)
			bind_default_metadata(e, id);
	}
}

static void on_global_remove(void *data, uint32_t id)
{
	struct app_enum *e = data;
	bool changed = false;

	/* App ports are not bound, so clean them here */
	for (size_t i = 0; i < e->nodes.num; i++) {
		struct app_node *n = e->nodes.array[i];
		if (!n)
			continue;
		size_t p = 0;
		while (p < n->entry.n_ports) {
			if (n->entry.ports[p].id == id) {
				bfree((void *)n->entry.ports[p].channel);
				for (size_t q = p + 1; q < n->entry.n_ports;
				     q++)
					n->entry.ports[q - 1] =
						n->entry.ports[q];
				n->entry.n_ports--;
				changed = true;
			} else {
				p++;
			}
		}
	}

	/* App nodes and clients are tracked from globals: remove them here */
	unregister_app_node(e, id);

	for (size_t i = 0; i < e->clients.num; i++) {
		if (e->clients.array[i]->id == id) {
			bfree((void *)e->clients.array[i]->binary);
			da_erase(e->clients, i);
			bfree(e->clients.array[i]);
			break;
		}
	}

	/* Unbound system sinks */
	for (size_t i = 0; i < e->sinks.num; i++) {
		if (e->sinks.array[i].id == id) {
			bfree(e->sinks.array[i].name);
			da_erase(e->sinks, i);
			break;
		}
	}

	if (e->metadata.proxy && e->metadata.id == id)
		destroy_metadata_proxy(e);
	if (e->def.proxy && e->def.id == id)
		destroy_default_sink_proxy(e);

	if (changed)
		fire_apps_changed(e);
}

static const struct pw_registry_events registry_events = {
	PW_VERSION_REGISTRY_EVENTS,
	.global = on_global,
	.global_remove = on_global_remove,
};

/* ------------------------------------------------------------------ */
/* Public API                                                         */
/* ------------------------------------------------------------------ */

bool app_enum_init(struct app_enum **out, struct pw_app_audio_instance *pw,
		   const struct app_enum_callbacks *callbacks, void *user)
{
	struct app_enum *e = bzalloc(sizeof(struct app_enum));
	if (!e)
		return false;

	*out = e;
	e->pw = pw;
	if (callbacks)
		e->cb = *callbacks;
	e->user = user;
	e->def.id = SPA_ID_INVALID;
	e->def.pending_id = SPA_ID_INVALID;
	e->metadata.id = SPA_ID_INVALID;
	da_init(e->nodes);
	da_init(e->clients);
	da_init(e->sinks);
	return true;
}

void app_enum_destroy(struct app_enum *e)
{
	if (!e)
		return;
	e->destroying = true;
	e->cb.on_apps_changed = NULL;
	e->cb.on_default_sink = NULL;
	e->def.pending_id = SPA_ID_INVALID;

	while (e->nodes.num > 0) {
		struct app_node *n = e->nodes.array[e->nodes.num - 1];
		da_erase(e->nodes, e->nodes.num - 1);
		n->owner = NULL;
		if (n->proxy) {
			struct pw_proxy *proxy = n->proxy;
			n->proxy = NULL;
			pw_proxy_destroy(proxy);
		} else {
			free_app_node(n);
		}
	}
	da_free(e->nodes);

	for (size_t i = 0; i < e->clients.num; i++)
		bfree((void *)e->clients.array[i]->binary);
	for (size_t i = 0; i < e->clients.num; i++)
		bfree(e->clients.array[i]);
	da_free(e->clients);

	for (size_t i = 0; i < e->sinks.num; i++)
		bfree(e->sinks.array[i].name);
	da_free(e->sinks);

	destroy_default_sink_proxy(e);
	bfree(e->def.name);

	destroy_metadata_proxy(e);

	bfree(e);
}

const struct pw_registry_events *app_enum_registry_events(void)
{
	return &registry_events;
}

size_t app_enum_app_count(struct app_enum *e)
{
	return e->nodes.num;
}

const struct app_entry *app_enum_app_get(struct app_enum *e, size_t index)
{
	if (index >= e->nodes.num)
		return NULL;
	return &e->nodes.array[index]->entry;
}

const char *app_enum_client_binary(struct app_enum *e, uint32_t client_id)
{
	for (size_t i = 0; i < e->clients.num; i++)
		if (e->clients.array[i]->id == client_id)
			return e->clients.array[i]->binary;
	return NULL;
}
