/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef _KERNEL_POWER_OPP_H
#define _KERNEL_POWER_OPP_H

#include <stdbool.h>
#include <stdint.h>

struct device;
typedef struct device_opp device_opp;

#ifdef __cplusplus
extern "C" {
#endif

/* Owns a rate handle and independent domain votes, never clock gate counts.
 * The caller serializes clock gating and routes all rate changes through OPP.
 * Keep domains powered; prove clock quiescence before the first set.
 * Shared clocks, regulators and hardware-filtered tables are not supported.
 */
extern int device_opp_get(struct device *dev, const char *clock_name,
			  struct device_opp **out);
extern int device_opp_find_ceil(device_opp *opp, uint64_t rate, uint64_t *opp_hz);
extern int device_opp_get_max_rate(device_opp *opp, uint64_t *rate);
/* The ceil OPP supplies performance levels; the clock uses the requested rate,
 * rounded by its provider when supported. Zero drops votes after a provider
 * proves the clock is gated or safely parked without live references.
 */
extern int device_opp_set_rate(device_opp *opp, uint64_t rate);
extern int device_opp_adopt(device_opp *opp, uint64_t *rate);
extern bool device_opp_needs_retry(device_opp *opp);
extern int device_opp_retry(device_opp *opp);
/* Failed teardown retains *opp. Successful teardown clears it. */
extern int device_opp_put(device_opp **opp);

#ifdef __cplusplus
}
#endif
#endif
