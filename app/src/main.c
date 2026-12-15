/* SPDX-License-Identifier: MIT */
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
LOG_MODULE_REGISTER(line_sensor, LOG_LEVEL_INF);

#include <golioth/client.h>
#include <golioth/rpc.h>
#include <golioth/settings.h>
#include <golioth/stream.h>
#include <samples/common/net_connect.h>
#include <samples/common/sample_credentials.h>
#include <zcbor_encode.h>
#include <zephyr/random/random.h>

#include "record.h"
#include "sample_queue.h"
#include "sensor_sim.h"

#define SAMPLE_INTERVAL_S_MIN 1
#define SAMPLE_INTERVAL_S_MAX 3600
#define SEND_TIMEOUT_MS 10000

static struct golioth_client *client;
static struct sensor_sim sensor;
static struct sample queue_buf[CONFIG_APP_QUEUE_DEPTH];
static struct sample_queue queue;
static K_MUTEX_DEFINE(state_lock);

static atomic_t sample_interval_s = ATOMIC_INIT(CONFIG_APP_SAMPLE_INTERVAL_S);
static atomic_t reset_requested;
static K_SEM_DEFINE(send_done, 0, 1);
static K_SEM_DEFINE(send_wake, 0, 1);
static K_SEM_DEFINE(app_ready, 0, 1);
static enum golioth_status send_status;
/* ID of the send currently waited for. A completion with any other ID is a late reply to an
 * earlier send that already timed out, and is ignored. The ID check and the semaphore give in
 * on_sent() are not one atomic step; this relies on the Golioth client thread (priority 5)
 * outranking the sender thread (priority 8) on a single core, so the sender cannot start the
 * next send between them. Revisit this on SMP or if the priorities change. */
static atomic_t send_gen;
static uint32_t boot_id;

static void on_client_event(struct golioth_client *c, enum golioth_client_event event, void *arg)
{
	bool connected = event == GOLIOTH_CLIENT_EVENT_CONNECTED;

	LOG_INF("Golioth client %s", connected ? "connected" : "disconnected");
	if (connected) {
		k_sem_give(&send_wake);
	}
}

static enum golioth_settings_status on_sample_interval(int32_t value, void *arg)
{
	LOG_INF("Sample interval set to %d s", value);
	atomic_set(&sample_interval_s, value);
	return GOLIOTH_SETTINGS_SUCCESS;
}

static enum golioth_rpc_status on_reset_pulses(zcbor_state_t *params, zcbor_state_t *detail,
					       void *arg)
{
	atomic_set(&reset_requested, 1);
	LOG_INF("Pulse counter reset requested");
	return GOLIOTH_RPC_OK;
}

static enum golioth_rpc_status on_status(zcbor_state_t *params, zcbor_state_t *detail, void *arg)
{
	/* Runs on the Golioth client thread: never wait long for the sender. */
	if (k_mutex_lock(&state_lock, K_MSEC(100)) != 0) {
		return GOLIOTH_RPC_UNAVAILABLE;
	}
	uint32_t queued = sample_queue_count(&queue);
	uint32_t dropped = queue.dropped;
	uint32_t next_seq = queue.next_seq;
	k_mutex_unlock(&state_lock);

	bool ok = zcbor_tstr_put_lit(detail, "queued") && zcbor_uint32_put(detail, queued) &&
		  zcbor_tstr_put_lit(detail, "dropped") && zcbor_uint32_put(detail, dropped) &&
		  zcbor_tstr_put_lit(detail, "next_seq") && zcbor_uint32_put(detail, next_seq) &&
		  zcbor_tstr_put_lit(detail, "interval_s") &&
		  zcbor_uint32_put(detail, (uint32_t)atomic_get(&sample_interval_s));

	return ok ? GOLIOTH_RPC_OK : GOLIOTH_RPC_RESOURCE_EXHAUSTED;
}

static void on_sent(struct golioth_client *c, enum golioth_status status,
		    const struct golioth_coap_rsp_code *rsp, const char *path, void *arg)
{
	if ((uint32_t)(uintptr_t)arg != (uint32_t)atomic_get(&send_gen)) {
		LOG_WRN("Ignoring a late reply to an earlier send");
		return;
	}
	send_status = status;
	k_sem_give(&send_done);
}

/* Removes the head only if it is still the reading with this seq. The head changes when the
 * queue overflows while the lock is not held. */
static void pop_if_head(uint32_t seq)
{
	k_mutex_lock(&state_lock, K_FOREVER);
	const struct sample *head = sample_queue_peek(&queue);

	if (head && head->seq == seq) {
		sample_queue_pop(&queue);
	}
	k_mutex_unlock(&state_lock);
}

/* Sends queued readings oldest first. A reading leaves the queue here only when the cloud
 * acknowledges it or its record cannot be encoded (the sampler also drops the oldest on
 * overflow), so a disconnect mid-send keeps it for the next attempt.
 */
static void flush_queue(void)
{
	uint8_t buf[RECORD_MAX_LEN];

	while (golioth_client_is_connected(client)) {
		/* Copy the head and the counters under the lock, encode outside it. */
		struct sample s;
		uint32_t dropped, queued;
		bool have;

		k_mutex_lock(&state_lock, K_FOREVER);
		const struct sample *head = sample_queue_peek(&queue);
		have = head != NULL;
		if (have) {
			s = *head;
			dropped = queue.dropped;
			queued = sample_queue_count(&queue);
		}
		k_mutex_unlock(&state_lock);

		if (!have) {
			return;
		}

		size_t len = record_encode(&s, boot_id, k_uptime_get(), dropped, queued, buf,
					   sizeof(buf));
		if (len == 0) {
			LOG_ERR("Encoding failed for seq %u, dropping it", s.seq);
			pop_if_head(s.seq);
			continue;
		}

		/* Unsigned arithmetic: the ID wraps after 2^32 sends instead of overflowing. */
		uint32_t gen = (uint32_t)atomic_inc(&send_gen) + 1u;

		k_sem_reset(&send_done);
		enum golioth_status err = golioth_stream_set(client, "sensor",
							      GOLIOTH_CONTENT_TYPE_CBOR, buf, len,
							      on_sent, (void *)(uintptr_t)gen);
		if (err != GOLIOTH_OK ||
		    k_sem_take(&send_done, K_MSEC(SEND_TIMEOUT_MS)) != 0 ||
		    send_status != GOLIOTH_OK) {
			/* Retire this ID so a reply that comes after giving up is logged as late. */
			atomic_inc(&send_gen);
			LOG_WRN("Send of seq %u failed, keeping it queued", s.seq);
			return;
		}

		pop_if_head(s.seq);
	}
}

/* Sending runs in its own thread so a slow or dead link never delays sampling. */
static void sender_thread(void *a, void *b, void *c)
{
	/* main() gives app_ready after the client and the queue are set up, which also makes
	 * those writes visible to this thread. */
	k_sem_take(&app_ready, K_FOREVER);
	while (true) {
		k_sem_take(&send_wake, K_SECONDS(1));
		flush_queue();
	}
}

K_THREAD_DEFINE(sender, 4096, sender_thread, NULL, NULL, NULL, K_PRIO_PREEMPT(8), 0, 0);

int main(void)
{
	LOG_INF("Line sensor starting, queue depth %d", CONFIG_APP_QUEUE_DEPTH);

	boot_id = sys_rand32_get();
	LOG_INF("Boot ID %08x", boot_id);
	sensor_sim_init(&sensor, CONFIG_APP_SIM_SEED);
	sample_queue_init(&queue, queue_buf, ARRAY_SIZE(queue_buf));

	net_connect();

	client = golioth_client_create(golioth_sample_credentials_get());
	if (!client) {
		LOG_ERR("Could not create the Golioth client");
		return -ENOMEM;
	}
	golioth_client_register_event_callback(client, on_client_event, NULL);

	struct golioth_settings *settings = golioth_settings_init(client);
	if (!settings ||
	    golioth_settings_register_int_with_range(settings, "SAMPLE_INTERVAL_S",
						     SAMPLE_INTERVAL_S_MIN, SAMPLE_INTERVAL_S_MAX,
						     on_sample_interval, NULL) != GOLIOTH_OK) {
		LOG_ERR("Could not register the SAMPLE_INTERVAL_S setting");
	}

	struct golioth_rpc *rpc = golioth_rpc_init(client);
	if (!rpc || golioth_rpc_register(rpc, "reset_pulses", on_reset_pulses, NULL) != GOLIOTH_OK ||
	    golioth_rpc_register(rpc, "status", on_status, NULL) != GOLIOTH_OK) {
		LOG_ERR("Could not register the RPC handlers");
	}

	k_sem_give(&app_ready);

	int64_t last_ms = k_uptime_get();
	int64_t next_ms = last_ms;

	while (true) {
		int64_t now = k_uptime_get();
		struct sample s = {.uptime_ms = now};

		if (atomic_cas(&reset_requested, 1, 0)) {
			sensor_sim_reset_pulses(&sensor);
		}
		sensor_sim_read(&sensor, (uint32_t)(now - last_ms), &s);
		last_ms = now;

		k_mutex_lock(&state_lock, K_FOREVER);
		bool dropped = sample_queue_push(&queue, &s);
		size_t queued = sample_queue_count(&queue);
		k_mutex_unlock(&state_lock);

		LOG_INF("seq %u temp %d.%03d C pressure %d Pa pulses %u queued %u%s", s.seq,
			s.temp_mc / 1000, s.temp_mc % 1000, s.pressure_pa, s.pulses,
			(unsigned)queued, dropped ? " (oldest dropped)" : "");

		k_sem_give(&send_wake);

		/* Fixed schedule: the next reading is due one interval after the previous one was
		 * due, not one interval after this loop finished. */
		next_ms += (int64_t)atomic_get(&sample_interval_s) * 1000;
		if (next_ms < k_uptime_get()) {
			next_ms = k_uptime_get();
		}
		k_sleep(K_TIMEOUT_ABS_MS(next_ms));
	}
	return 0;
}
