/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * Qualcomm video codec (Venus HFI gen1, Iris HFI gen2): one driver core,
 * two packet generations and a data table per SoC. Design:
 * agents/codex/design-vcodec-20261217.md. The media core owns sessions,
 * rings, slots and fences; this driver implements media_device_ops.
 */
#ifndef QCOM_VCODEC_H
#define QCOM_VCODEC_H

#include<defines.h>
#include<stdbool.h>
#include<stddef.h>
#include<stdint.h>

struct media_caps;
struct media_device;
struct media_session;

typedef enum vcodec_hfi_gen{
	VCODEC_HFI_GEN1,	/* Venus HFI 4xx (SDM845) */
	VCODEC_HFI_GEN2,	/* Iris (SM8550, SM8650, SM8750) */
}vcodec_hfi_gen;

/* Interconnect path and its first vote, in kbps. */
typedef struct vcodec_icc{
	const char*name;
	uint32_t avg_kbps,peak_kbps;
}vcodec_icc;

/*
 * Fallback core clock table when the device tree has no OPP table and no
 * OPP domain either (the rails then follow the clocks, vendor style).
 */
typedef struct vcodec_freq{
	uint64_t load_mbps;	/* highest load the reference rates it for; 0 when only the cycle model picks it */
	uint64_t hz;
}vcodec_freq;

/* Bandwidth for a load, video-mem only. */
typedef struct vcodec_bw{
	uint64_t load_mbps;
	uint32_t avg_kbps,peak_kbps;
}vcodec_bw;

/* TZ content-protection layout for qcom_scm_mem_protect_video_var(). */
typedef struct vcodec_tz_cp{
	uint32_t cp_start,cp_size,nonpixel_start,nonpixel_size;
}vcodec_tz_cp;

#define VCODEC_DECODE 0
#define VCODEC_ENCODE 1

/* One (codec, direction) row; disabled rows stay in the table but are not published. */
typedef struct vcodec_caps_row{
	const char*codec;			/* "h264", "hevc", "vp9", "av1", "vp8", "mpeg2" */
	unsigned direction;			/* VCODEC_DECODE or VCODEC_ENCODE */
	const char*const*profiles;		/* NULL-terminated */
	const char*max_level;
	uint32_t width_min,width_max,height_min,height_max;
	bool enabled;
}vcodec_caps_row;

/*
 * Register sequences of one VPU generation (boot, doorbell, interrupts,
 * power). power_on and power_off also switch the domains, clocks and
 * resets in the order the hardware needs (resources.c names them).
 */
typedef struct vcodec_core vcodec_core;
typedef struct vcodec_vpu_ops{
	const char*name;
	uint32_t regs_min;			/* register window the sequences need */
	int(*power_on)(vcodec_core*core);
	void(*power_off)(vcodec_core*core);	/* NoC low-power handshake or AXI halt first */
	int(*boot)(vcodec_core*core);		/* UC region, queue table, CTRL_INIT, poll status */
	void(*raise_doorbell)(vcodec_core*core);
	uint32_t(*irq_status)(vcodec_core*core);	/* VCODEC_IRQ_* bits, already cleared */
	int(*prepare_collapse)(vcodec_core*core);	/* after the HFI collapse command: PC_READY and WFI */
}vcodec_vpu_ops;

#define VCODEC_IRQ_MSG BIT(0)
#define VCODEC_IRQ_WATCHDOG BIT(1)

#define VCODEC_Q_VPU35_SPARE BIT(0)	/* write WRAPPER_SPARE_0 before CTRL_INIT */
#define VCODEC_Q_NOC_LPI_RETRY BIT(1)	/* retry the NOC LPI handshake on power off */
#define VCODEC_Q_NOC_CORE_RESET BIT(2)	/* VPU 3.3: reset the MVP NoC with the controller resets on power off */
#define VCODEC_Q_FREERUN_CLOCKS BIT(3)	/* VPU 3.5: free-running core clocks, video-ctl NoC handshake */
#define VCODEC_Q_VPU33_BUFFERS BIT(4)	/* VPU 3.3 and later: the encoder line buffer of iris_vpu33_buf_size */

extern const vcodec_vpu_ops vcodec_vpu_iris3;
extern const vcodec_vpu_ops vcodec_vpu_venus4;

typedef struct vcodec_soc{
	const char*name;			/* log only */
	vcodec_hfi_gen hfi;
	const vcodec_vpu_ops*vpu;
	const char*firmware;
	uint32_t pas_id;
	const char*const*clocks;		/* NULL-terminated, enable order */
	const char*const*power_domains;
	const char*const*opp_domains;
	const char*const*resets;
	const char*const*controller_resets;	/* held across the VPU 3.3 NoC reset */
	const char*const*rate_clocks;		/* clocks the OPP rate is set on, first one rated by the table */
	const vcodec_icc*icc;			/* terminated by a NULL name */
	const vcodec_freq*freq;			/* terminated by hz 0 */
	const vcodec_bw*bw_dec,*bw_enc;		/* terminated by load 0 */
	/* Load model, cycles per macroblock: VPP (decode, encode), VSP; gen2 also firmware per frame. */
	uint32_t mb_cycles_vpp_dec,mb_cycles_vpp_enc,mb_cycles_vsp,mb_cycles_fw,mb_cycles_fw_vpp;
	const vcodec_caps_row*caps;
	size_t ncaps;
	uint32_t max_sessions,num_vpp;
	uint64_t max_mbps,max_mbpf;
	uint32_t fps_max;
	vcodec_tz_cp cp;
	uint32_t quirks;
}vcodec_soc;

extern const vcodec_soc vcodec_soc_sdm845;
extern const vcodec_soc vcodec_soc_sm8550;
extern const vcodec_soc vcodec_soc_sm8650;
extern const vcodec_soc vcodec_soc_sm8750;

/* Core state (design §7.1). COLLAPSED is reported as "on". */
typedef enum vcodec_core_state{
	VCODEC_CORE_OFF,
	VCODEC_CORE_BOOTING,
	VCODEC_CORE_ON,
	VCODEC_CORE_COLLAPSED,
	VCODEC_CORE_RECOVERING,
	VCODEC_CORE_FAILED,
}vcodec_core_state;

/* Instance sub-state under a media core session (design §7.2). */
typedef enum vcodec_inst_state{
	VCODEC_INST_NONE,
	VCODEC_INST_OPEN,
	VCODEC_INST_INPUT_STARTED,
	VCODEC_INST_STREAMING,
	VCODEC_INST_DRC,
	VCODEC_INST_DRAIN,
	VCODEC_INST_DRAIN_LAST,
	VCODEC_INST_ERROR,		/* sticky */
}vcodec_inst_state;

struct vcodec_platform{
	uint64_t reg,size;
	const char*firmware;
	const vcodec_soc*soc;
	/* HFI stores the command length in bytes in its first word. */
	int(*image_version)(void*buf,size_t size,uint32_t header_id,uint32_t packet_id);
};

/* Firmware names borrowed from the FDT are valid only while it is retained. */
extern int vcodec_of_parse(void*tree,int node,struct vcodec_platform*out);
extern int venus_hfi_image_version(void*buf,size_t size,uint32_t header_id,uint32_t packet_id);
extern int iris_hfi_gen2_image_version(void*buf,size_t size,uint32_t header_id,uint32_t packet_id);

/*
 * Publish the enabled rows of a SoC table as media_caps. out has room for
 * max rows; returns how many were written. Strings point into the table.
 */
extern size_t vcodec_caps_export(const vcodec_soc*soc,struct media_caps*out,size_t max);

#endif
