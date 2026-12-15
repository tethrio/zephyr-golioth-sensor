/* SPDX-License-Identifier: MIT */
#include "sample_queue.h"

void sample_queue_init(struct sample_queue *q, struct sample *storage, size_t cap)
{
	q->buf = storage;
	q->cap = cap;
	q->head = 0;
	q->count = 0;
	q->next_seq = 0;
	q->dropped = 0;
}

bool sample_queue_push(struct sample_queue *q, struct sample *s)
{
	bool dropped = false;

	if (q->cap == 0) {
		q->dropped++;
		return true;
	}
	if (q->count == q->cap) {
		q->head = (q->head + 1) % q->cap;
		q->count--;
		q->dropped++;
		dropped = true;
	}
	s->seq = q->next_seq++;
	q->buf[(q->head + q->count) % q->cap] = *s;
	q->count++;
	return dropped;
}

const struct sample *sample_queue_peek(const struct sample_queue *q)
{
	return q->count ? &q->buf[q->head] : NULL;
}

void sample_queue_pop(struct sample_queue *q)
{
	if (q->count) {
		q->head = (q->head + 1) % q->cap;
		q->count--;
	}
}
