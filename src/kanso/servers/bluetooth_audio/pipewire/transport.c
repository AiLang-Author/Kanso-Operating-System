#include "transport.h"

#include <errno.h>

#include <spa/utils/defs.h>

#define emit(t,method,...) \
	spa_hook_list_call(&(t)->listener_list, struct spa_bt_transport_events, \
			method, 0, ##__VA_ARGS__)

int spa_bt_transport_acquire(struct spa_bt_transport *t, bool optional)
{
	(void)optional;
	if (t->fd < 0)
		return -EIO;
	if (t->state == SPA_BT_TRANSPORT_STATE_ERROR)
		t->state = SPA_BT_TRANSPORT_STATE_IDLE;
	spa_bt_transport_set_state(t, SPA_BT_TRANSPORT_STATE_PENDING);
	t->play(t->data, true);
	return 0;
}

int spa_bt_transport_release(struct spa_bt_transport *t)
{
	spa_bt_transport_set_state(t, SPA_BT_TRANSPORT_STATE_IDLE);
	t->play(t->data, false);
	return 0;
}

void spa_bt_transport_set_state(struct spa_bt_transport *t,
		enum spa_bt_transport_state state)
{
	enum spa_bt_transport_state old = t->state;

	if (old == state)
		return;
	t->state = state;
	emit(t, state_changed, old, state);
}

void spa_bt_transport_set_delay(struct spa_bt_transport *t, uint32_t delay_us)
{
	if (t->delay_us == delay_us)
		return;
	t->delay_us = delay_us;
	emit(t, delay_changed);
}

int64_t spa_bt_transport_get_delay_nsec(struct spa_bt_transport *t)
{
	/* PipeWire's guess for SBC, when the device does not say. */
	if (t->delay_us == 0)
		return 200 * SPA_NSEC_PER_MSEC;
	return (int64_t)t->delay_us * SPA_NSEC_PER_USEC;
}
