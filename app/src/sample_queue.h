/* SPDX-License-Identifier: MIT */
#ifndef SAMPLE_QUEUE_H
#define SAMPLE_QUEUE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

struct sample {
	uint32_t seq;       /* never reused, so the cloud can spot gaps */
	int64_t uptime_ms;  /* when the reading was taken */
	int32_t temp_mc;    /* milli-degrees Celsius */
	int32_t pressure_pa;
	uint32_t pulses;    /* running pulse count from the line */
};

/* Fixed-size store-and-forward queue. When full, the oldest reading is dropped and counted. */
struct sample_queue {
	struct sample *buf;
	size_t cap;
	size_t head;  /* oldest */
	size_t count;
	uint32_t next_seq;
	uint32_t dropped;
};

void sample_queue_init(struct sample_queue *q, struct sample *storage, size_t cap);

/* Adds a reading, assigning its sequence number. Returns true if an old reading was dropped. */
bool sample_queue_push(struct sample_queue *q, struct sample *s);

/* Oldest reading, or NULL if empty. The pointer stays valid until the next push or pop. */
const struct sample *sample_queue_peek(const struct sample_queue *q);

void sample_queue_pop(struct sample_queue *q);

static inline size_t sample_queue_count(const struct sample_queue *q)
{
	return q->count;
}

#endif
