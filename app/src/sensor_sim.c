/* SPDX-License-Identifier: MIT */
#include "sensor_sim.h"

static uint32_t next_rand(struct sensor_sim *s)
{
	/* xorshift32 */
	uint32_t x = s->rng;

	x ^= x << 13;
	x ^= x >> 17;
	x ^= x << 5;
	s->rng = x;
	return x;
}

/* Uniform integer in [-span, span]. */
static int32_t noise(struct sensor_sim *s, int32_t span)
{
	return (int32_t)(next_rand(s) % (uint32_t)(2 * span + 1)) - span;
}

static int32_t clamp(int32_t v, int32_t lo, int32_t hi)
{
	return v < lo ? lo : (v > hi ? hi : v);
}

void sensor_sim_init(struct sensor_sim *s, uint32_t seed)
{
	s->rng = seed ? seed : 0x2545F491u;
	s->temp_mc = 25000;
	s->pressure_pa = 101325;
	s->pulses = 0;
	s->pulses_per_s = 120;
}

void sensor_sim_read(struct sensor_sim *s, uint32_t dt_ms, struct sample *out)
{
	s->temp_mc = clamp(s->temp_mc + noise(s, 150), SENSOR_SIM_TEMP_MIN_MC,
			   SENSOR_SIM_TEMP_MAX_MC);
	s->pressure_pa = clamp(s->pressure_pa + noise(s, 40), SENSOR_SIM_PRESSURE_MIN_PA,
			       SENSOR_SIM_PRESSURE_MAX_PA);
	s->pulses += (uint32_t)(((uint64_t)s->pulses_per_s * dt_ms) / 1000u);

	out->temp_mc = s->temp_mc;
	out->pressure_pa = s->pressure_pa;
	out->pulses = s->pulses;
}

void sensor_sim_reset_pulses(struct sensor_sim *s)
{
	s->pulses = 0;
}
