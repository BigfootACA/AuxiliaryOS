/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef KERNEL_DRIVERS_GPU_ADRENO_PLATFORM_H
#define KERNEL_DRIVERS_GPU_ADRENO_PLATFORM_H

#include"exec.h"
#include"binding.h"
#include"paint.h"
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/core/cmdline.h>
#include<kernel/core/irq.h>
#include<kernel/core/device-handoff.h>
#include<kernel/firmware/firmware.h>
#include<kernel/soc/dma.h>
#include<kernel/soc/iommu.h>
#include<kernel/soc/clock.h>
#include<kernel/soc/interconnect.h>
#include<kernel/soc/qcom/scm.h>
#include<kernel/soc/qcom/llcc.h>
#include<kernel/soc/qcom/mdt-loader.h>
#include<kernel/power/power_domain.h>
#include<kernel/power/regulator.h>
#include<kernel/remoteproc/remoteproc.h>

typedef struct adreno_allocation{
	device*dev;
	adreno_mem*memory;
	dma_addr_t original;
	size_t retired;
	unsigned prot;
	bool alias;
}adreno_allocation;
typedef struct adreno_gmu_host{device*dev;device*consumer;}adreno_gmu_host;
struct adreno_platform;
typedef struct adreno_lifecycle_ops{
	int(*stop)(struct adreno_platform*gpu);
	int(*abort)(struct adreno_platform*gpu);
	int(*start)(struct adreno_platform*gpu);
	int(*retire)(struct adreno_platform*gpu);
	int(*restore)(struct adreno_platform*gpu);
	bool(*registered)(struct adreno_platform*gpu);
	int(*unregister)(struct adreno_platform*gpu);
	int(*publish)(struct adreno_platform*gpu);
}adreno_lifecycle_ops;
enum adreno_drain_stage{ADRENO_DRAIN_NONE,ADRENO_DRAIN_STOPPING,ADRENO_DRAIN_RETIRING,ADRENO_DRAIN_DONE};
typedef struct adreno_platform{
	device*dev;
	adreno_gmu_host*gmu;
	adreno_exec exec;
	adreno_exec_config config;
	adreno_dt_binding binding;
	adreno_allocation allocations[11];
	adreno_mem shaders;
	uint32_t shader_offsets[GFX2D_OP_COUNT];
	bool paint_validated;
	unsigned allocation_count;
	const firmware*fw[4];
	clk*clocks[7];
	unsigned clocks_enabled,clock_count;
	power_domain_handle*cx,*gx;
	regulator*cx_reg,*gx_reg;
	bool cx_on,gx_on;
	icc_path*bus;
	void*cx_misc;
	size_t cx_misc_size;
	llcc_slice_desc*llc_slice,*htw_llc_slice;
	bool llc_on,htw_llc_on;
	qcom_scm_pas_context zap;
	remoteproc*zap_remote;
	void*zap_memory;
	const char*zap_name;
	uint64_t zap_relocation;
	/* A zap-shader region but no image of our own: the previous OS's zap may hold it. */
	bool zap_inherited;
	/* The PAS shutdown SCM call; a test replaces it (NULL: qcom_scm_pas_shutdown). */
	int(*pas_shutdown)(uint32_t pas_id);
	uint32_t bw_table[160];
	uint32_t boot_gmu_khz,boot_hub_khz,boot_bw;
	unsigned irq[3],irq_count;
	device_handoff_participant handoff;
	const adreno_lifecycle_ops*lifecycle;
	enum adreno_drain_stage drain_stage;
	bool initialized,was_running,was_registered;
}adreno_platform;

extern int adreno_gmu_boot_rate(const adreno_level*table,unsigned count,uint32_t*khz);
extern int adreno_resource_error(device*dev,const char*kind,const char*name,int error);
/* Firmware names must remain valid after a deferred probe. */
extern int adreno_firmware_get(adreno_platform*gpu,unsigned index,const char*name);
extern int adreno_firmware_check(device*dev,const adreno_info*info,char*missing,size_t size);
extern int adreno_firmware_unavailable(device*dev,const char*name,int error);
extern int adreno_allocate(adreno_platform*gpu,device*dev,adreno_mem*mem,size_t size,uint64_t fixed,unsigned prot);
extern int adreno_resources_put(adreno_platform*gpu);
extern int adreno_levels(adreno_level*out,unsigned capacity,unsigned*count,bool gx,bool dependencies,
	const adreno_dt_level*table,unsigned entries);
extern int adreno_gen8_bandwidths(const adreno_dt_level*table,unsigned entries,
	uint32_t*bandwidth,unsigned capacity,unsigned*count);
extern void*adreno_region_map(device*dev,const adreno_dt_region*region);
extern int adreno_zap_resources(adreno_platform*gpu);
extern int adreno_native_secure(void*context);
extern int adreno_native_aperture(void*context);
extern int adreno_native_zap(void*context,bool on);
extern void adreno_handoff_zap(adreno_platform*gpu);
/* "own (<image>)", "inherited (...)" or "none (<reason>)": what holds the GPU zap. */
extern int adreno_zap_describe(const adreno_platform*gpu,const char*none_reason,char*buffer,size_t size);
extern int adreno_native_release(void*context);
extern int adreno_aliases_retire(adreno_platform*gpu);
extern int adreno_aliases_restore(adreno_platform*gpu);
extern int adreno_gfx2d_register(adreno_exec*exec,device*dev);
extern int adreno_gfx2d_prepare(adreno_exec*exec,device*dev);
extern int adreno_gfx2d_test_batch(adreno_exec*exec,const gfx2d_op*ops,size_t count);
extern int adreno_gfx2d_unregister(adreno_exec*exec);
extern bool adreno_gfx2d_registered(adreno_exec*exec);
extern int adreno_gfx2d_test_aperture(adreno_exec*exec,uint64_t*iova,size_t*size);
extern void adreno_handoff_setup(adreno_platform*gpu);
extern void adreno_failed_probe_stopped(device*dev,device*gmu,int error,bool powered_off);
extern const char*adreno_zap_override(void);
extern int adreno_hardware_pixels(adreno_platform*gpu);
extern int adreno_hardware_gfx2d_batch(adreno_platform*gpu,bool full);
extern int adreno_hardware_paint(adreno_platform*gpu);
extern int adreno_hardware_large_paint(adreno_platform*gpu,bool full);
extern int adreno_hardware_blit2d(adreno_platform*gpu);
extern int adreno_bus_table(adreno_platform*gpu,const adreno_dt_level*table,unsigned entries);
extern int adreno_gen8_levels(adreno_platform*gpu,uint32_t speed,uint32_t soc);
extern int adreno_a6xx_reserve_iovas(adreno_platform*gpu);
extern void adreno_platform_configure(adreno_platform*gpu);

#endif
