/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef QCOM_ICC_RPM_H
#define QCOM_ICC_RPM_H

#include<defines.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/core/log.h>
#include<kernel/soc/interconnect.h>
#include<kernel/soc/qcom/smd-rpm.h>
#include<kernel/task/sync.h>

#define QCOM_ICC_RPM_KEY_BW           0x00007762U
#define QCOM_ICC_RPM_KEY_RATE         0x007a484bU
#define QCOM_ICC_RPM_BUS_MASTER_REQ   0x73616d62U
#define QCOM_ICC_RPM_BUS_SLAVE_REQ    0x766c7362U
#define QCOM_ICC_RPM_ACTIVE_TAG       BIT(0)
#define QCOM_ICC_RPM_SLEEP_TAG        BIT(1)
#define QCOM_ICC_RPM_ALWAYS_TAG       (QCOM_ICC_RPM_ACTIVE_TAG|QCOM_ICC_RPM_SLEEP_TAG)
#define QCOM_ICC_RPM_ACTIVE_STATE     0U
#define QCOM_ICC_RPM_SLEEP_STATE      1U
#define QCOM_ICC_RPM_STATES           2U
#define QCOM_ICC_RPM_MIN_BUS_RATE     19200U
#define QCOM_ICC_RPM_MAX_LINKS        64U
#define QCOM_ICC_RPM_FABRICS          6U

/* RPM clock resource types, shared with the RPM clock provider. */
#define QCOM_RPM_CLK_BUS              0x316b6c63U
#define QCOM_RPM_CLK_MEM              0x326b6c63U
#define QCOM_RPM_CLK_MISC             0x306b6c63U
#define QCOM_RPM_CLK_BUF_A            0x616b6c63U
#define QCOM_RPM_CLK_AGGR             0x72676761U
#define QCOM_RPM_CLK_IPA              0x617069U
#define QCOM_RPM_CLK_CE               0x6563U
#define QCOM_RPM_CLK_MMAXI            0x69786d6dU

typedef struct qcom_icc_rpm_clk{
	uint32_t resource_type;
	uint32_t clock_id;
	bool branch;
}qcom_icc_rpm_clk;

typedef struct qcom_icc_rpm_node{
	const char*name;
	uint16_t id;
	uint16_t channels;
	uint16_t buswidth;
	uint16_t num_links;
	const uint16_t*links;
	int16_t mas_rpm_id;
	int16_t slv_rpm_id;
	uint16_t ab_coeff;
	uint16_t ib_coeff;
}qcom_icc_rpm_node;

typedef struct qcom_icc_rpm_desc{
	const char*compatible;
	const qcom_icc_rpm_node*const*nodes;
	unsigned num_nodes;
	const qcom_icc_rpm_clk*bus_clk;
	uint16_t ab_coeff;
	uint16_t ib_coeff;
	bool keep_alive;
}qcom_icc_rpm_desc;

typedef struct qcom_icc_rpm_state{
	uint64_t sum_avg[QCOM_ICC_RPM_STATES];
	uint64_t max_peak[QCOM_ICC_RPM_STATES];
}qcom_icc_rpm_state;

typedef struct qcom_icc_rpm_request{
	const icc_path*cookie;
	const qcom_icc_rpm_node**nodes;
	size_t num_nodes;
	uint32_t average;
	uint32_t peak;
	uint32_t tag;
	struct qcom_icc_rpm_request*next;
}qcom_icc_rpm_request;

typedef struct qcom_icc_rpm_data{
	device*dev;
	struct qcom_smd_rpm*rpm;
	const qcom_icc_rpm_desc*desc;
	icc_provider provider;
	qcom_icc_rpm_state*state;
	unsigned num_nodes;
	qcom_icc_rpm_request*requests;
	uint32_t bus_clk_rate[QCOM_ICC_RPM_STATES];
	mutex lock;
	bool registered;
}qcom_icc_rpm_data;

extern const of_match qcom_icc_rpm_of_match[];
extern int qcom_icc_rpm_route(const qcom_icc_rpm_data*data,
	const qcom_icc_rpm_node*source,const qcom_icc_rpm_node*destination,
	const qcom_icc_rpm_node***route,size_t*count);
extern int qcom_icc_rpm_set(icc_provider*provider,const icc_path*cookie,
	const icc_endpoint*source,const icc_endpoint*destination,
	uint32_t average,uint32_t peak,bool releasing);
extern int qcom_icc_rpm_probe(device*dev);
extern int qcom_icc_rpm_remove(device*dev);

#endif
