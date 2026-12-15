/* SPDX-License-Identifier: MIT */
#include <zephyr/ztest.h>
#include <zcbor_decode.h>

#include "record.h"
#include "sample_queue.h"
#include "sensor_sim.h"

/* ---- store-and-forward queue ---- */

ZTEST(queue, test_fifo_order_and_seq)
{
	struct sample buf[4];
	struct sample_queue q;

	sample_queue_init(&q, buf, 4);
	zassert_is_null(sample_queue_peek(&q));

	for (int i = 0; i < 3; i++) {
		struct sample s = {.pulses = 100 + i};
		zassert_false(sample_queue_push(&q, &s));
		zassert_equal(s.seq, i);
	}
	zassert_equal(sample_queue_count(&q), 3);
	for (int i = 0; i < 3; i++) {
		const struct sample *s = sample_queue_peek(&q);
		zassert_not_null(s);
		zassert_equal(s->seq, i);
		zassert_equal(s->pulses, 100 + i);
		sample_queue_pop(&q);
	}
	zassert_is_null(sample_queue_peek(&q));
	sample_queue_pop(&q); /* pop on empty is harmless */
	zassert_equal(sample_queue_count(&q), 0);
}

ZTEST(queue, test_overflow_drops_oldest)
{
	struct sample buf[3];
	struct sample_queue q;

	sample_queue_init(&q, buf, 3);
	for (int i = 0; i < 10; i++) {
		struct sample s = {0};
		bool dropped = sample_queue_push(&q, &s);
		zassert_equal(dropped, i >= 3, "push %d", i);
	}
	zassert_equal(q.dropped, 7);
	zassert_equal(sample_queue_count(&q), 3);
	zassert_equal(sample_queue_peek(&q)->seq, 7);
	zassert_equal(q.next_seq, 10);
}

ZTEST(queue, test_seq_not_reused_after_drain)
{
	struct sample buf[2];
	struct sample_queue q;
	struct sample s = {0};

	sample_queue_init(&q, buf, 2);
	sample_queue_push(&q, &s);
	sample_queue_push(&q, &s);
	sample_queue_pop(&q);
	sample_queue_pop(&q);
	sample_queue_push(&q, &s);
	zassert_equal(s.seq, 2);
}

ZTEST(queue, test_wraparound_long_run)
{
	struct sample buf[5];
	struct sample_queue q;
	uint32_t popped = 0;
	int64_t last = -1;

	sample_queue_init(&q, buf, 5);
	for (int i = 0; i < 1000; i++) {
		struct sample s = {0};
		sample_queue_push(&q, &s);
		if (i % 3 == 0) {
			const struct sample *h = sample_queue_peek(&q);
			zassert_true((int64_t)h->seq > last, "sequence went backwards");
			last = h->seq;
			sample_queue_pop(&q);
			popped++;
		}
	}
	/* every reading is either sent, dropped and counted, or still queued */
	zassert_equal(q.next_seq, 1000);
	zassert_equal(popped + q.dropped + sample_queue_count(&q), 1000);
}

ZTEST_SUITE(queue, NULL, NULL, NULL, NULL, NULL);

/* ---- simulated sensor ---- */

ZTEST(sensor, test_deterministic_and_bounded)
{
	struct sensor_sim a, b;
	struct sample sa, sb;

	sensor_sim_init(&a, 42);
	sensor_sim_init(&b, 42);
	for (int i = 0; i < 20000; i++) {
		sensor_sim_read(&a, 1000, &sa);
		sensor_sim_read(&b, 1000, &sb);
		zassert_equal(sa.temp_mc, sb.temp_mc);
		zassert_equal(sa.pressure_pa, sb.pressure_pa);
		zassert_true(sa.temp_mc >= SENSOR_SIM_TEMP_MIN_MC && sa.temp_mc <= SENSOR_SIM_TEMP_MAX_MC);
		zassert_true(sa.pressure_pa >= SENSOR_SIM_PRESSURE_MIN_PA &&
			     sa.pressure_pa <= SENSOR_SIM_PRESSURE_MAX_PA);
	}
	zassert_equal(sa.pulses, 20000u * 120u);
}

ZTEST(sensor, test_pulse_rate_and_reset)
{
	struct sensor_sim s;
	struct sample out;

	sensor_sim_init(&s, 1);
	sensor_sim_read(&s, 500, &out);
	zassert_equal(out.pulses, 60);
	sensor_sim_reset_pulses(&s);
	sensor_sim_read(&s, 2000, &out);
	zassert_equal(out.pulses, 240);
}

ZTEST_SUITE(sensor, NULL, NULL, NULL, NULL, NULL);

/* ---- CBOR record ---- */

ZTEST(record, test_round_trip)
{
	struct sample s = {
		.seq = 1234,
		.uptime_ms = 10000,
		.temp_mc = 23456,
		.pressure_pa = 100987,
		.pulses = 4000000000u,
	};
	uint8_t buf[RECORD_MAX_LEN];
	size_t len = record_encode(&s, 0xCAFE0001u, 70000, 3, 9, buf, sizeof(buf));

	zassert_true(len > 0 && len <= sizeof(buf));

	ZCBOR_STATE_D(zsd, 1, buf, len, 1, 0);
	struct zcbor_string key;
	uint32_t u32;
	int64_t i64;
	int32_t i32;
	float f;

	zassert_true(zcbor_map_start_decode(zsd));
	zassert_true(zcbor_tstr_decode(zsd, &key) && zcbor_uint32_decode(zsd, &u32));
	zassert_mem_equal(key.value, "boot", 4);
	zassert_equal(u32, 0xCAFE0001u);
	zassert_true(zcbor_tstr_decode(zsd, &key) && zcbor_uint32_decode(zsd, &u32));
	zassert_mem_equal(key.value, "seq", 3);
	zassert_equal(u32, 1234);
	zassert_true(zcbor_tstr_decode(zsd, &key) && zcbor_int64_decode(zsd, &i64));
	zassert_mem_equal(key.value, "age_ms", 6);
	zassert_equal(i64, 60000);
	zassert_true(zcbor_tstr_decode(zsd, &key) && zcbor_float32_decode(zsd, &f));
	zassert_mem_equal(key.value, "temp", 4);
	zassert_within(f, 23.456f, 0.0005f);
	zassert_true(zcbor_tstr_decode(zsd, &key) && zcbor_int32_decode(zsd, &i32));
	zassert_equal(i32, 100987);
	zassert_true(zcbor_tstr_decode(zsd, &key) && zcbor_uint32_decode(zsd, &u32));
	zassert_equal(u32, 4000000000u);
	zassert_true(zcbor_tstr_decode(zsd, &key) && zcbor_uint32_decode(zsd, &u32));
	zassert_mem_equal(key.value, "dropped", 7);
	zassert_equal(u32, 3);
	zassert_true(zcbor_tstr_decode(zsd, &key) && zcbor_uint32_decode(zsd, &u32));
	zassert_mem_equal(key.value, "queued", 6);
	zassert_equal(u32, 9);
	zassert_true(zcbor_map_end_decode(zsd));
}

ZTEST(record, test_small_buffer_and_clock)
{
	struct sample s = {.uptime_ms = 5000};
	uint8_t buf[RECORD_MAX_LEN];

	zassert_equal(record_encode(&s, 1, 6000, 0, 0, buf, 10), 0);
	/* a reading stamped after "now" reports age 0, not a negative age */
	size_t len = record_encode(&s, 1, 1000, 0, 0, buf, sizeof(buf));
	zassert_true(len > 0);
}

ZTEST(record, test_worst_case_fits)
{
	/* Largest CBOR encoding of every field must fit RECORD_MAX_LEN. */
	struct sample s = {
		.seq = UINT32_MAX,
		.uptime_ms = INT64_MIN / 2,
		.temp_mc = INT32_MIN,
		.pressure_pa = INT32_MIN,
		.pulses = UINT32_MAX,
	};
	uint8_t buf[RECORD_MAX_LEN];
	size_t len = record_encode(&s, UINT32_MAX, INT64_MAX / 2, UINT32_MAX, UINT32_MAX, buf,
				   sizeof(buf));

	zassert_true(len > 0, "worst case does not fit %d bytes", RECORD_MAX_LEN);
	TC_PRINT("worst-case record: %zu of %d bytes\n", len, RECORD_MAX_LEN);
}

ZTEST_SUITE(record, NULL, NULL, NULL, NULL, NULL);
