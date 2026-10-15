/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef _QCOM_MDSS_PERF_H
#define _QCOM_MDSS_PERF_H

#include <stdint.h>
#include <stdbool.h>

struct device;
struct qcom_mdss_bus;
struct qcom_mdss_vote;
struct clk;

extern int qcom_mdss_bus_create(struct device *dev, uint32_t register_peak,
				uint32_t bootstrap_memory_peak, struct qcom_mdss_bus **out);
extern int qcom_mdss_bus_destroy(struct qcom_mdss_bus **owner);
extern int qcom_mdss_bus_register_vote(struct qcom_mdss_bus *bus, bool enabled);
extern int qcom_mdss_bus_vote_get(struct qcom_mdss_bus *bus,
				  struct qcom_mdss_vote **out);
/* Reserve never reduces a live consumer. Retirement requires stopped DMA. */
extern int qcom_mdss_bus_reserve(struct qcom_mdss_vote *vote,
				 uint64_t average, uint32_t peak);
extern int qcom_mdss_bus_vote_put(struct qcom_mdss_vote **owner);
extern int qcom_mdss_handoff_clock(struct clk *claim, struct clk *const *parents,
				   bool *held, unsigned int count, bool quiesced, bool *attempted);

#endif
