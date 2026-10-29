/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Qualcomm RPMh interconnect and Bus Clock Manager definitions.
 */

#ifndef INCLUDE_KERNEL_SOC_QCOM_ICC_RPMH_H
#define INCLUDE_KERNEL_SOC_QCOM_ICC_RPMH_H
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<list.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/spinlock.h>
#include<kernel/task/task.h>
#include<kernel/task/sync.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/soc/clock.h>
#include<kernel/soc/interconnect.h>
#include<kernel/core/regmap.h>

#define QCOM_ICC_BUCKET_AMC 0U
#define QCOM_ICC_BUCKET_WAKE 1U
#define QCOM_ICC_BUCKET_SLEEP 2U
#define QCOM_ICC_NUM_BUCKETS 3U
/* Boot-time vote in kBps, matching the INT_MAX initial bandwidth used by Linux. */
#define QCOM_ICC_BOOT_BW 0x7fffffffULL

#define QCOM_ICC_TAG_AMC BIT(QCOM_ICC_BUCKET_AMC)
#define QCOM_ICC_TAG_WAKE BIT(QCOM_ICC_BUCKET_WAKE)
#define QCOM_ICC_TAG_SLEEP BIT(QCOM_ICC_BUCKET_SLEEP)
#define QCOM_ICC_TAG_ACTIVE_ONLY (QCOM_ICC_TAG_AMC|QCOM_ICC_TAG_WAKE)
#define QCOM_ICC_TAG_ALWAYS \
	(QCOM_ICC_TAG_AMC|QCOM_ICC_TAG_WAKE|QCOM_ICC_TAG_SLEEP)
#define QCOM_ICC_TAG_PERF_MODE BIT(3)

#define QCOM_ICC_MAX_PORTS 4U
#define QCOM_ICC_MAX_LINKS 128U
#define QCOM_ICC_MAX_BCMS 64U
#define QCOM_ICC_MAX_BCM_PER_NODE 3U
#define QCOM_ICC_MAX_VOTERS 8U

typedef struct bcm_voter bcm_voter;
typedef struct qcom_icc_bcm qcom_icc_bcm;
typedef struct qcom_icc_node qcom_icc_node;
typedef struct qcom_icc_provider qcom_icc_provider;

typedef struct bcm_db{
	uint32_t unit;
	uint16_t width;
	uint8_t vcd;
	uint8_t reserved;
}bcm_db;

typedef struct qcom_icc_qosbox{
	const uint32_t prio;
	const bool urg_fwd;
	const bool prio_fwd_disable;
	const uint32_t num_ports;
	const uint32_t port_offsets[QCOM_ICC_MAX_PORTS];
}qcom_icc_qosbox;

struct qcom_icc_node{
	const char*name;
	uint16_t num_links;
	uint16_t channels;
	uint16_t buswidth;
	uint64_t sum_avg[QCOM_ICC_NUM_BUCKETS];
	uint64_t max_peak[QCOM_ICC_NUM_BUCKETS];
	bool perf_mode[QCOM_ICC_NUM_BUCKETS];
	qcom_icc_bcm*bcms[QCOM_ICC_MAX_BCM_PER_NODE];
	size_t num_bcms;
	const qcom_icc_qosbox*qosbox;
	/* Bandwidth stays at the maximum until a consumer requests this node, as with Linux sync_state. */
	bool boot_hold;
	qcom_icc_node*link_nodes[];
};

struct qcom_icc_bcm{
	const char*name;
	uint32_t crm_node;
	uint32_t type;
	uint32_t addr;
	uint64_t vote_x[QCOM_ICC_NUM_BUCKETS];
	uint64_t vote_y[QCOM_ICC_NUM_BUCKETS];
	uint64_t vote_scale;
	uint32_t enable_mask;
	uint32_t perf_mode_mask;
	bool dirty;
	bool keepalive;
	bool initialized;
	unsigned users;
	bcm_db aux_data;
	bcm_voter*voter;
	uint8_t voter_idx;
	size_t num_nodes;
	qcom_icc_node*nodes[];
};

typedef struct qcom_icc_id_map{
	uint16_t id;
	uint16_t node;
}qcom_icc_id_map;

typedef struct qcom_icc_legacy_path{
	uint32_t master,slave,source,destination;
	const char*name;
}qcom_icc_legacy_path;

typedef struct qcom_icc_desc{
	const qcom_icc_legacy_path*legacy_paths;
	size_t num_legacy_paths;
	/* Downstream one-cell node numbers, sorted, for providers bound that way. */
	const qcom_icc_id_map*downstream_ids;
	size_t num_downstream_ids;
	/* Virtual voter or CRM IDs that need a separate topology, not an HLOS alias. */
	const uint16_t*unsupported_ids;
	size_t num_unsupported_ids;
	const qcom_icc_id_map*extra_downstream_ids;
	size_t num_extra_downstream_ids;
	const regmap_config*config;
	qcom_icc_node*const*nodes;
	size_t num_nodes;
	qcom_icc_bcm*const*bcms;
	size_t num_bcms;
	const char*const*voters;
	size_t num_voters;
	bool qos_requires_clocks;
}qcom_icc_desc;

struct qcom_icc_provider{
	icc_provider provider;
	device*dev;
	const qcom_icc_desc*desc;
	bcm_voter*voter;
	bcm_voter*voters[QCOM_ICC_MAX_VOTERS];
	bool bcm_acquired[QCOM_ICC_MAX_BCMS];
	size_t num_voters;
	regmap*regmap;
	clk**clocks;
	size_t num_clocks;
	qcom_icc_provider*next;
	bool registered;
	bool regmap_owned;
};

extern bcm_voter*qcom_icc_bcm_voter_get(device*dev,const char*name);
extern bcm_voter*qcom_icc_bcm_voter_get_active(device*dev,const char*name);
extern void qcom_icc_bcm_voter_put(bcm_voter*voter);
extern bool qcom_icc_trace_enabled(void);
extern int qcom_icc_bcm_voter_commit(bcm_voter*voter,qcom_icc_bcm*const*bcms,size_t count);

extern int qcom_icc_rpmh_probe(device*dev);
extern int qcom_icc_rpmh_probe_desc(device*dev,const qcom_icc_desc*desc);
extern int qcom_icc_rpmh_remove(device*dev);
extern icc_path*qcom_icc_get_legacy(device*dev,uint32_t master,uint32_t slave,const char*name);

#endif
