/* The connection to one Bluetooth speaker, as media-sink.c sees it.
 *
 * In PipeWire these types also describe BlueZ's D-Bus objects. Kanso has
 * neither, so this keeps only what the sink uses. Every function here is for
 * the main loop.
 */
#ifndef KANSO_BLUETOOTH_TRANSPORT_H
#define KANSO_BLUETOOTH_TRANSPORT_H

#include <stdbool.h>
#include <stdint.h>

#include <spa/support/plugin.h>
#include <spa/utils/hook.h>

#include "media-codecs.h"

#ifdef __cplusplus
extern "C" {
#endif

enum spa_bt_transport_state {
	SPA_BT_TRANSPORT_STATE_ERROR = -1,
	SPA_BT_TRANSPORT_STATE_IDLE = 0,
	SPA_BT_TRANSPORT_STATE_PENDING = 1,
	SPA_BT_TRANSPORT_STATE_ACTIVE = 2,
};

struct spa_bt_transport_events {
#define SPA_VERSION_BT_TRANSPORT_EVENTS	0
	uint32_t version;

	void (*destroy) (void *data);
	void (*delay_changed) (void *data);
	void (*state_changed) (void *data, enum spa_bt_transport_state old,
			enum spa_bt_transport_state state);
};

struct spa_bt_device {
	const char *name;
	const struct spa_dict *settings;
};

struct spa_bt_transport {
	struct spa_bt_device *device;
	const struct media_codec *media_codec;
	void *configuration;
	int configuration_len;
	int fd;
	uint16_t write_mtu;
	/* 0 when the device did not say. */
	uint32_t delay_us;
	enum spa_bt_transport_state state;
	struct spa_hook_list listener_list;

	/* Asks the device to listen, or to rest. The answer arrives later,
	 * through spa_bt_transport_set_state(). */
	void (*play) (void *data, bool on);
	void *data;
};

#define spa_bt_transport_add_listener(t,listener,events,data) \
	spa_hook_list_append(&(t)->listener_list, listener, events, data)

int spa_bt_transport_acquire(struct spa_bt_transport *t, bool optional);
int spa_bt_transport_release(struct spa_bt_transport *t);
void spa_bt_transport_set_state(struct spa_bt_transport *t,
		enum spa_bt_transport_state state);
void spa_bt_transport_set_delay(struct spa_bt_transport *t, uint32_t delay_us);
int64_t spa_bt_transport_get_delay_nsec(struct spa_bt_transport *t);

extern const struct media_codec a2dp_codec_sbc;
extern const struct spa_handle_factory spa_media_sink_factory;

#ifdef __cplusplus
}
#endif

#endif
