/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef _KERNEL_CORESIGHT_H
#define _KERNEL_CORESIGHT_H

#include<stddef.h>
#include<stdint.h>
#include<stdbool.h>

#ifdef __cplusplus
extern "C"{
#endif

#define CORESIGHT_UNLOCK_KEY 0xc5acce55U
#define CORESIGHT_MAX_PATH 64U
#define CORESIGHT_TPDM_DSB_EDGE_REGS 16U
#define CORESIGHT_TPDM_DSB_EDGE_MASK_REGS 8U
#define CORESIGHT_TPDM_DSB_PATTERN_REGS 8U
#define CORESIGHT_TPDM_CMB_PATTERN_REGS 2U
#define CORESIGHT_TPDM_MSR_REGS 32U

typedef struct device device;
typedef struct amba_device amba_device;
typedef struct coresight_device coresight_device;
typedef struct coresight_path coresight_path;
typedef struct coresight_desc coresight_desc;
typedef struct coresight_ops coresight_ops;
typedef struct coresight_cti coresight_cti;
typedef struct coresight_cpu_debug coresight_cpu_debug;
typedef struct cpu cpu;

typedef struct coresight_cpu_debug_sample{
	uint64_t pc;
	uint32_t status;
	uint32_t context_id;
	uint32_t virtual_id;
	bool powered;
	bool double_locked;
	bool pc_valid;
	bool context_id_valid;
	bool virtual_id_valid;
}coresight_cpu_debug_sample;

typedef struct coresight_tpda_config{
	bool trigger_async;
	bool trigger_flag_timestamp;
	bool trigger_frequency;
	bool frequency_timestamp;
	bool cmb_channel_pair;
	bool synchronize_by_packet;
	uint32_t synchronize_count;
}coresight_tpda_config;

typedef struct coresight_tpdm_dsb_config{
	uint32_t mode;
	uint32_t edge_control[CORESIGHT_TPDM_DSB_EDGE_REGS];
	uint32_t edge_mask[CORESIGHT_TPDM_DSB_EDGE_MASK_REGS];
	uint32_t pattern[CORESIGHT_TPDM_DSB_PATTERN_REGS];
	uint32_t pattern_mask[CORESIGHT_TPDM_DSB_PATTERN_REGS];
	uint32_t trigger_pattern[CORESIGHT_TPDM_DSB_PATTERN_REGS];
	uint32_t trigger_pattern_mask[CORESIGHT_TPDM_DSB_PATTERN_REGS];
	uint32_t msr[CORESIGHT_TPDM_MSR_REGS];
	bool pattern_timestamp;
	bool pattern_type;
	bool trigger_timestamp;
	bool trigger_type;
}coresight_tpdm_dsb_config;

typedef struct coresight_tpdm_cmb_config{
	uint32_t pattern[CORESIGHT_TPDM_CMB_PATTERN_REGS];
	uint32_t pattern_mask[CORESIGHT_TPDM_CMB_PATTERN_REGS];
	uint32_t trigger_pattern[CORESIGHT_TPDM_CMB_PATTERN_REGS];
	uint32_t trigger_pattern_mask[CORESIGHT_TPDM_CMB_PATTERN_REGS];
	uint32_t msr[CORESIGHT_TPDM_MSR_REGS];
	uint8_t trigger_lane;
	uint8_t lane_mask;
	bool trace_on_change;
	bool pattern_timestamp;
	bool trigger_timestamp;
	bool timestamp_all;
}coresight_tpdm_cmb_config;

typedef enum coresight_dev_type{
	CORESIGHT_DEV_SOURCE,
	CORESIGHT_DEV_LINK,
	CORESIGHT_DEV_SINK,
	CORESIGHT_DEV_LINKSINK,
}coresight_dev_type;

struct coresight_ops{
	int(*source_enable)(coresight_device*csdev);
	int(*source_disable)(coresight_device*csdev);
	int(*link_enable)(
		coresight_device*csdev,unsigned in_port,unsigned out_port
	);
	int(*link_disable)(
		coresight_device*csdev,unsigned in_port,unsigned out_port
	);
	int(*sink_enable)(coresight_device*csdev,unsigned in_port);
	int(*sink_disable)(coresight_device*csdev,unsigned in_port);
	size_t(*sink_read)(
		coresight_device*csdev,size_t offset,void*buffer,size_t length
	);
};

struct coresight_desc{
	device*dev;
	amba_device*amba;
	coresight_dev_type type;
	const coresight_ops*ops;
	void*private;
};

extern coresight_device*coresight_register(const coresight_desc*desc);
extern int coresight_unregister(coresight_device*csdev);
extern device*coresight_get_device(coresight_device*csdev);
extern amba_device*coresight_get_amba(coresight_device*csdev);
extern void*coresight_get_private(coresight_device*csdev);
extern coresight_dev_type coresight_get_type(coresight_device*csdev);
extern int coresight_find_upstream(
	coresight_device*csdev,unsigned in_port,const char*compatible,
	coresight_device**result
);

extern coresight_path*coresight_build_path(
	coresight_device*source,coresight_device*sink
);
extern int coresight_enable_path(coresight_path*path);
extern int coresight_disable_path(coresight_path*path);
extern int coresight_release_path(coresight_path*path);
extern size_t coresight_sink_read(
	coresight_path*path,size_t offset,void*buffer,size_t length
);
extern coresight_device*coresight_path_sink(coresight_path*path);

extern int coresight_trace_id_get(void);
extern void coresight_trace_id_put(unsigned trace_id);

extern void coresight_unlock(void*base);
extern void coresight_lock(void*base);
extern int coresight_claim(void*base);
extern void coresight_disclaim(void*base);
extern int coresight_claim_device(coresight_device*csdev);
extern void coresight_disclaim_device(coresight_device*csdev);
extern int coresight_wait_bits(
	void*base,unsigned offset,uint32_t mask,uint32_t value
);

/* Qualcomm Trace, Profiling and Diagnostics interfaces. */
extern int coresight_tpda_configure(
	device*dev,const coresight_tpda_config*config
);
extern int coresight_tpda_flush(device*dev);
extern int coresight_tpdm_element_bits(
	coresight_device*csdev,uint32_t*dsb_bits,uint32_t*cmb_bits
);
extern int coresight_tpdm_configure_dsb(
	device*dev,const coresight_tpdm_dsb_config*config
);
extern int coresight_tpdm_configure_cmb(
	device*dev,const coresight_tpdm_cmb_config*config
);
extern int coresight_tpdm_reset(device*dev);
extern int coresight_tpdm_integration_test(device*dev,unsigned width_bits);

/* Cross-trigger interface exported by the CTI driver. */
extern coresight_cti*coresight_cti_get(device*dev);
extern void coresight_cti_put(coresight_cti*cti);
extern int coresight_cti_enable(coresight_cti*cti);
extern int coresight_cti_disable(coresight_cti*cti);
extern int coresight_cti_map_trigger(
	coresight_cti*cti,bool output,unsigned trigger,unsigned channel
);
extern int coresight_cti_unmap_trigger(
	coresight_cti*cti,bool output,unsigned trigger,unsigned channel
);
extern int coresight_cti_gate(coresight_cti*cti,unsigned channel,bool gate);
extern int coresight_cti_set(coresight_cti*cti,unsigned channel);
extern int coresight_cti_clear(coresight_cti*cti,unsigned channel);
extern int coresight_cti_pulse(coresight_cti*cti,unsigned channel);

/* Per-CPU external debug sampler.  get()/put() pins the provider against
 * device removal while one or more samples are collected. */
extern coresight_cpu_debug*coresight_cpu_debug_get(cpu*processor);
extern void coresight_cpu_debug_put(coresight_cpu_debug*debug);
extern int coresight_cpu_debug_read(
	coresight_cpu_debug*debug,coresight_cpu_debug_sample*sample
);

/* Software stimulus write interface supplied by the STM driver. */
extern size_t coresight_stm_write(
	device*dev,unsigned channel,const void*buffer,size_t length,bool guaranteed
);

#ifdef __cplusplus
}
#endif
#endif
