/* SPDX-License-Identifier: MIT */
#ifndef SENSOR_SIM_H
#define SENSOR_SIM_H

#include <stdint.h>

#include "sample_queue.h"

/* A simulated line sensor: temperature and pressure that drift slowly with a little noise,
 * and a pulse counter that advances with line speed. Deterministic for a given seed, so tests
 * can check exact values. Replace sensor_sim_read() with real drivers on hardware.
 */
struct sensor_sim {
	uint32_t rng;
	int32_t temp_mc;
	int32_t pressure_pa;
	uint32_t pulses;
	uint32_t pulses_per_s;
};

void sensor_sim_init(struct sensor_sim *s, uint32_t seed);

/* Advances the model by dt_ms and fills the measurement fields of out. */
void sensor_sim_read(struct sensor_sim *s, uint32_t dt_ms, struct sample *out);

void sensor_sim_reset_pulses(struct sensor_sim *s);

#define SENSOR_SIM_TEMP_MIN_MC 15000
#define SENSOR_SIM_TEMP_MAX_MC 45000
#define SENSOR_SIM_PRESSURE_MIN_PA 95000
#define SENSOR_SIM_PRESSURE_MAX_PA 105000

#endif
