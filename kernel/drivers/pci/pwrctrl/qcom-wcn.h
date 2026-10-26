/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef QCOM_WCN_PWRCTRL_H
#define QCOM_WCN_PWRCTRL_H

#include <kernel/core/of.h>

int qcom_wcn_pmu_for_target(const of_node *target, of_node *pmu);
int qcom_wcn_pmu_target(const of_node *pmu, of_node *target);

#endif
