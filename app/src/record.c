/* SPDX-License-Identifier: MIT */
#include "record.h"

#include <zcbor_encode.h>

size_t record_encode(const struct sample *s, uint32_t boot_id, int64_t now_ms, uint32_t dropped,
		     uint32_t queued, uint8_t *buf, size_t len)
{
	ZCBOR_STATE_E(zse, 1, buf, len, 1);
	int64_t age = now_ms - s->uptime_ms;

	bool ok = zcbor_map_start_encode(zse, 8) &&
		  zcbor_tstr_put_lit(zse, "boot") && zcbor_uint32_put(zse, boot_id) &&
		  zcbor_tstr_put_lit(zse, "seq") && zcbor_uint32_put(zse, s->seq) &&
		  zcbor_tstr_put_lit(zse, "age_ms") && zcbor_int64_put(zse, age < 0 ? 0 : age) &&
		  zcbor_tstr_put_lit(zse, "temp") &&
		  zcbor_float32_put(zse, (float)s->temp_mc / 1000.0f) &&
		  zcbor_tstr_put_lit(zse, "pressure") && zcbor_int32_put(zse, s->pressure_pa) &&
		  zcbor_tstr_put_lit(zse, "pulses") && zcbor_uint32_put(zse, s->pulses) &&
		  zcbor_tstr_put_lit(zse, "dropped") && zcbor_uint32_put(zse, dropped) &&
		  zcbor_tstr_put_lit(zse, "queued") && zcbor_uint32_put(zse, queued) &&
		  zcbor_map_end_encode(zse, 8);

	return ok ? (size_t)(zse->payload - buf) : 0;
}
