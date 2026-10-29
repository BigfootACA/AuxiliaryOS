/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef KERNEL_DRIVERS_SOC_INTERCONNECT_QCOM_ICC_RPMH_ICC_RPMH_H
#define KERNEL_DRIVERS_SOC_INTERCONNECT_QCOM_ICC_RPMH_ICC_RPMH_H

#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<list.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/log.h>
#include<kernel/core/spinlock.h>
#include<kernel/task/task.h>
#include<kernel/task/sync.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/soc/clock.h>
#include<kernel/soc/interconnect.h>
#include<kernel/core/regmap.h>
#include<kernel/soc/qcom/rpmh.h>
#include<kernel/soc/qcom/icc-rpmh.h>

typedef struct qcom_icc_request{
	const icc_path*cookie;
	qcom_icc_node**nodes;
	size_t num_nodes;
	uint32_t average;
	uint32_t peak;
	uint32_t tag;
	struct qcom_icc_request*next;
}qcom_icc_request;

extern mutex qcom_icc_lock;
extern qcom_icc_provider*qcom_providers;
extern qcom_icc_request*qcom_requests;
extern int qcom_icc_xlate(icc_provider*provider,const uint32_t*args,unsigned count,icc_endpoint*endpoint);
extern int qcom_bcm_calculate(qcom_icc_bcm*bcm);
extern uint32_t qcom_bcm_command_data(qcom_icc_bcm*bcm,unsigned bucket,bool commit);
extern int qcom_bcm_init(qcom_icc_bcm*bcm,bcm_voter*voter);
extern void qcom_bcm_put(qcom_icc_bcm*bcm);
extern int qcom_icc_bcm_acquire(qcom_icc_provider*qp,size_t index);
extern void qcom_icc_bcms_put(qcom_icc_provider*qp);
extern int qcom_icc_voters_get(device*dev,const qcom_icc_desc*desc,bcm_voter**voters,bool*present);
extern void qcom_qos_release(qcom_icc_provider*provider);
extern int qcom_qos_configure(qcom_icc_provider*provider);
extern int qcom_commit_bcms(qcom_icc_bcm**bcms,size_t count);
extern void qcom_aggregate(qcom_icc_provider*providers,qcom_icc_request*requests);
extern void qcom_aggregate_all(void);
extern int qcom_icc_xlate(icc_provider*provider,const uint32_t*args,unsigned count,icc_endpoint*endpoint);
extern bool qcom_icc_tag_valid(uint32_t tag);
extern int qcom_icc_bcm_calculate(qcom_icc_bcm*bcm);
extern int qcom_provider_set(
	icc_provider*provider,const icc_path*cookie,
	const icc_endpoint*source,const icc_endpoint*destination,
	uint32_t average,uint32_t peak,bool releasing
);

#endif
