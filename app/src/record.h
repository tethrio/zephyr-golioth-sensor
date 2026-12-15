/* SPDX-License-Identifier: MIT */
#ifndef RECORD_H
#define RECORD_H

#include <stddef.h>
#include <stdint.h>

#include "sample_queue.h"

#define RECORD_MAX_LEN 96

/* Encodes one reading as a CBOR map:
 * {"seq", "age_ms", "temp", "pressure", "pulses", "dropped", "queued"}
 * age_ms is how old the reading is at send time, so readings sent after an outage keep their
 * real time. Returns the encoded length, or 0 if buf is too small.
 */
size_t record_encode(const struct sample *s, int64_t now_ms, uint32_t dropped, uint32_t queued,
		     uint8_t *buf, size_t len);

#endif
