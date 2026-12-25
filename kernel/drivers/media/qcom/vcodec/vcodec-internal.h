/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * Driver-internal objects and the interfaces between the core and its
 * parts. Functions still in stubs.c return ENOSYS; each names the design
 * section and work package that fills it.
 */
#ifndef QCOM_VCODEC_INTERNAL_H
#define QCOM_VCODEC_INTERNAL_H

#include<kernel/core/driver.h>
#include<kernel/core/of.h>
#include<kernel/core/spinlock.h>
#include<kernel/core/device-handoff.h>
#include<kernel/remoteproc/remoteproc.h>
#include<kernel/soc/dma-handoff.h>
#include<kernel/soc/qcom/scm.h>
#include<kernel/task/sync.h>
#include<kernel/task/workqueue.h>
#include"vcodec.h"
#include"hfi-queue.h"

typedef struct vcodec_inst vcodec_inst;

/* Ports of a session; the gen2 numbers. */
#define VCODEC_PORT_NONE 0U
#define VCODEC_PORT_BITSTREAM 1U
#define VCODEC_PORT_RAW 2U
#define VCODEC_PORT_RAW_SECONDARY 3U	/* gen1: OUTPUT2, where split-mode frames go */
#define VCODEC_PORT_ANY 0xffffffffU	/* a waiter that takes the answer on any port */

/* Every command that is answered gets this long (design §7.2, appendix A). */
#define VCODEC_HFI_TIMEOUT_MS 1000U
/* Commands in a row that time out before the core is taken for crashed (design §7.2). */
#define VCODEC_HFI_TIMEOUTS_MAX 3U

/* A command waiting for its answer; it lives on the sender's stack. */
typedef struct vcodec_hfi_wait{
	struct vcodec_hfi_wait*next;
	uint32_t session_id,type,port,packet_id;
	uint64_t released;	/* the buffer whose release is awaited, only that answers */
	completion done;
	int result;		/* 0, EIO when refused, ESHUTDOWN after a system error */
	void*reply;		/* optional copy of the answering packet */
	bool answered;		/* completed by the firmware's answer, not cancelled */
	size_t cap,len;
}vcodec_hfi_wait;

/* One answering packet, as the packet layer hands it to the transport. */
typedef struct vcodec_hfi_resp{
	uint32_t session_id,type,port,packet_id;
	uint64_t released;	/* the buffer a release-done answer gives back, 0 otherwise */
	int result;
	const void*pkt;
	size_t size;
}vcodec_hfi_resp;

typedef struct vcodec_hfi_stats{
	uint64_t runs;		/* worker runs: one per interrupt or kick */
	uint64_t irqs,msgs,timeouts,orphans;
	uint64_t dbg_logged,dbg_suppressed;
}vcodec_hfi_stats;

/* HFI transport state (hfi.c). */
typedef struct vcodec_hfi{
	const vcodec_queue_layout*layout;	/* from the SoC unless set before init */
	uint32_t timeout_ms;
	bool running;
	bool collapsed;				/* the VPU is power collapsed: nothing is sent (core.c, core->lock) */
	bool suspending;			/* a collapse is suspending it: nothing is sent either (send_lock) */
	int error;				/* system error: the queues are closed */
	uint32_t dead_session;			/* the last session id before the latest system error or deinit (atomic) */
	int session_fault;			/* a session message was malformed: raised once it is delivered */
	unsigned timeouts_in_row;		/* commands timed out since one was answered (atomic) */
	bool streak_off;			/* the collapse command: its timeout is not counted (core.c, core->lock) */
	uint32_t timed_out;			/* what the last unanswered command waited for; 0 once one is answered (atomic) */
	mutex send_lock;			/* the command queue and the doorbell */
	mutex session_lock;			/* sessions, and deliveries to them */
	spinlock lock;				/* waiters */
	vcodec_hfi_wait*waiters;
	vcodec_inst*sessions;
	workqueue*wq;
	work_struct work;
	uint32_t irq;				/* VCODEC_IRQ_* latched for the worker */
	uint32_t next_id;
	uint64_t dbg_window;
	unsigned dbg_lines,dbg_held;
	vcodec_hfi_stats stats;
	/* The worker's copy of the packet it parses, with room for a terminator. */
	uint32_t buf[VCODEC_PKT_MAX/4+1];
}vcodec_hfi;

/* Buffer kinds a session hands the firmware (design §9). */
typedef enum vcodec_buf_kind{
	VCODEC_BUF_BITSTREAM,
	VCODEC_BUF_RAW,
	VCODEC_BUF_DPB,
	VCODEC_BUF_BIN,
	VCODEC_BUF_LINE,
	VCODEC_BUF_ARP,
	VCODEC_BUF_COMV,
	VCODEC_BUF_NON_COMV,
	VCODEC_BUF_PERSIST,
	VCODEC_BUF_VPSS,
	VCODEC_BUF_PARTIAL,
	/* Gen1: the second decoder output, and the internal buffers HFI 4xx names. */
	VCODEC_BUF_RAW_SECONDARY,
	VCODEC_BUF_SCRATCH,
	VCODEC_BUF_SCRATCH_1,
	VCODEC_BUF_SCRATCH_2,
	VCODEC_BUF_PERSIST_1,
}vcodec_buf_kind;

#define VCODEC_BUF_F_RELEASE BIT(0)
#define VCODEC_BUF_F_READONLY BIT(1)
#define VCODEC_BUF_F_CODEC_CONFIG BIT(2)
#define VCODEC_BUF_F_EOS BIT(3)		/* gen1: the last input; gen2 drains instead */

typedef struct vcodec_hfi_buf{
	vcodec_buf_kind type;
	uint32_t index;
	uint64_t iova;
	uint32_t size,data_offset,data_size;
	uint32_t flags;		/* VCODEC_BUF_F_* */
	uint64_t timestamp;	/* ns */
}vcodec_hfi_buf;

/*
 * Session properties of the decode and encode paths; each generation maps
 * them to its own ids and returns ENOTSUP for one it has no equivalent of.
 * Values are generation neutral unless noted; profile and level are the
 * firmware's own numbers.
 */
typedef enum vcodec_prop{
	VCODEC_PROP_COLOR_FORMAT,	/* VCODEC_COLOR_* */
	VCODEC_PROP_RESOLUTION,		/* width << 16 | height */
	VCODEC_PROP_STRIDE_SCANLINE,	/* two words */
	VCODEC_PROP_CROP,		/* two words: left << 16 | top, right << 16 | bottom */
	VCODEC_PROP_PROFILE,
	VCODEC_PROP_LEVEL,
	VCODEC_PROP_TIER,
	VCODEC_PROP_STAGE,
	VCODEC_PROP_PIPE,
	VCODEC_PROP_FRAME_RATE,		/* Q16 */
	VCODEC_PROP_BIT_DEPTH,
	VCODEC_PROP_CODED_FRAMES,
	VCODEC_PROP_MIN_OUTPUT_COUNT,
	VCODEC_PROP_POC,
	VCODEC_PROP_COLOR_INFO,
	VCODEC_PROP_DECODE_ORDER,
	VCODEC_PROP_DEFAULT_HEADER,
	VCODEC_PROP_OPB_ENABLE,
	VCODEC_PROP_COMV_COUNT,
	VCODEC_PROP_HOST_MAX_COUNT,
	VCODEC_PROP_PICTURE_TYPE,
	VCODEC_PROP_NO_OUTPUT,
	VCODEC_PROP_PROFILE_LEVEL,	/* two words */
	VCODEC_PROP_BUFFER_COUNT,	/* buffers on the port */
	VCODEC_PROP_BUFFER_SIZE,	/* bytes per buffer on the port */
	VCODEC_PROP_STREAM_ENABLE,	/* gen1: output (0) or output2 (1), on or off */
	VCODEC_PROP_CONTINUE_DATA,	/* gen1: keep taking input across a sequence change */
	VCODEC_PROP_CONCEAL_COLOR,	/* gen1: 10-bit Y, Cb, Cr packed by 10 bits */
	VCODEC_PROP_BITRATE,		/* bits per second */
	VCODEC_PROP_RATE_CONTROL,	/* VCODEC_RC_* */
	VCODEC_PROP_GOP,		/* frames from one key frame to the next */
	VCODEC_PROP_REQUEST_KEYFRAME,	/* no value */
	VCODEC_PROP_RAW_RESOLUTION,	/* encoder input: width << 16 | height */
	VCODEC_PROP_HEADER_MODE,	/* VCODEC_HEADER_*; gen1: parameter sets with sync frames or not */
	VCODEC_PROP_CORE_USAGE,		/* gen1: VCODEC_CORE_* the session runs on */
	VCODEC_PROP_IDR_PERIOD,		/* gen1: every n-th intra frame is IDR, 0 only the first */
	VCODEC_PROP_VUI_TIMING,		/* gen1 H.264: VUI timing info, fixed frame rate, on or off */
	VCODEC_PROP_QP_RANGE,		/* two words: min, max, for every frame type */
	VCODEC_PROP_FRAME_QP,		/* three words: I, P, B; gen1 the initial QPs */
	VCODEC_PROP_LTR_COUNT,		/* long-term references the session keeps (manual marking) */
	VCODEC_PROP_LTR_MARK,		/* the next frame becomes long-term reference n */
	VCODEC_PROP_LTR_USE,		/* the next frame refers only to the references of this mask */
	VCODEC_PROP_COUNT,
}vcodec_prop;

/* Where the encoder puts its parameter sets: before every key frame (gen2 SEQ_HEADER_MODE). */
#define VCODEC_HEADER_WITH_KEYFRAME 4U
/* Gen1 video cores (HFI 4xx VIDEOCORES_USAGE). */
#define VCODEC_CORE_1 1U
#define VCODEC_CORE_2 2U
/* 8-bit QPs both generations take (Linux venus and iris: 1 to 51). */
#define VCODEC_QP_MIN 1U
#define VCODEC_QP_MAX 51U
/* Long-term references (Linux iris MAX_LTR_FRAME_COUNT_GEN1, _GEN2; venus MAX_LTR_FRAME_COUNT). */
#define VCODEC_LTR_MAX_GEN1 4U
#define VCODEC_LTR_MAX_GEN2 2U

/* Neutral values: the gen2 numbers, so gen2 passes them through. */
#define VCODEC_COLOR_NV12 1U
#define VCODEC_COLOR_NV12_UBWC 2U
#define VCODEC_COLOR_P010 3U
#define VCODEC_COLOR_TP10_UBWC 4U
#define VCODEC_RC_VBR 0U
#define VCODEC_RC_CBR 1U
#define VCODEC_RC_CQ 2U
#define VCODEC_RC_OFF 3U

typedef enum vcodec_codec{
	VCODEC_CODEC_NONE,
	VCODEC_CODEC_H264,
	VCODEC_CODEC_HEVC,
	VCODEC_CODEC_VP9,
	VCODEC_CODEC_VP8,
	VCODEC_CODEC_MPEG2,
	VCODEC_CODEC_AV1,
}vcodec_codec;

/* What the encoder buffer sizes depend on (bufsize.h): no scaling, rotation, B frames or layers. */
typedef struct vcodec_enc_geom{
	vcodec_codec codec;
	uint32_t width,height;		/* of the coded stream */
	uint32_t num_vpp;
	uint32_t rc;			/* VCODEC_RC_* */
	uint32_t ltr_count;		/* long-term references, kept besides the one a P frame uses */
	bool vpu33;			/* VPU 3.3 and later: their own line buffer */
}vcodec_enc_geom;

/* What the decoder buffer sizes depend on (bufsize.h). */
typedef struct vcodec_dec_geom{
	vcodec_codec codec;
	uint32_t width,height;		/* of the stream */
	uint32_t num_vpp;		/* the SoC's video pipes */
	uint32_t fw_min_count;		/* the firmware's minimum output count, 0 before it said */
	bool ten_bit;
	bool split;			/* DPB internal, the user frames written as OPB */
}vcodec_dec_geom;

/* What a session message means for the instance, in either generation's words. */
typedef enum vcodec_event_kind{
	VCODEC_EV_BUFFER,		/* a buffer came back */
	VCODEC_EV_SETTINGS,		/* the stream's settings, at its start or changed */
	VCODEC_EV_DRAIN_DONE,		/* the drain ended without a buffer marking it */
	VCODEC_EV_ERROR,		/* the firmware failed the session */
	VCODEC_EV_RELEASE,		/* gen1: a returned buffer is no longer referenced */
}vcodec_event_kind;

#define VCODEC_EVF_KEY BIT(0)
#define VCODEC_EVF_EOS BIT(1)		/* the last frame of a drain */
#define VCODEC_EVF_CORRUPT BIT(2)
#define VCODEC_EVF_SEQ_LAST BIT(3)	/* the last frame before a settings change */
#define VCODEC_EVF_RELEASED BIT(4)	/* an internal buffer released */
#define VCODEC_EVF_NOSHOW BIT(5)	/* decoded, not to be shown */

typedef struct vcodec_event{
	vcodec_event_kind kind;
	vcodec_buf_kind buf;
	uint32_t index;			/* the index the buffer was queued with */
	uint64_t iova;
	uint32_t data_offset,data_size;
	uint32_t flags;			/* VCODEC_EVF_* */
	uint64_t timestamp;		/* as queued */
	uint32_t width,height,min_buffers,bit_depth;
	bool sufficient;		/* gen1: the buffers in place still fit */
	int error;
}vcodec_event;

/* Gen1: one buffer type's requirements as the firmware states them. */
typedef struct vcodec_buf_req{
	vcodec_buf_kind kind;
	uint32_t size,count_min,count_actual,hold_count;
}vcodec_buf_req;

/* Packet layer of one HFI generation (design §6). */
typedef struct vcodec_hfi_ops{
	int(*sys_init)(vcodec_core*core);
	int(*sys_image_version)(vcodec_core*core);
	int(*sys_power_collapse)(vcodec_core*core);
	/*
	 * Session commands. Those the firmware answers at once wait for it
	 * (VCODEC_HFI_TIMEOUT_MS); a drain is answered after the last frame and a
	 * queued buffer when it comes back, both in messages to the session.
	 */
	int(*session_open)(vcodec_inst*inst);
	int(*session_close)(vcodec_inst*inst);
	int(*session_start)(vcodec_inst*inst,unsigned port);
	int(*session_stop)(vcodec_inst*inst,unsigned port);
	int(*session_drain)(vcodec_inst*inst);
	int(*session_resume)(vcodec_inst*inst,unsigned port);	/* after a settings change */
	int(*session_queue)(vcodec_inst*inst,const vcodec_hfi_buf*buf);
	int(*session_set_prop)(vcodec_inst*inst,unsigned port,vcodec_prop prop,const uint32_t*value,unsigned n);
	int(*session_subscribe)(vcodec_inst*inst,unsigned port,bool settings_change,
		const vcodec_prop*props,unsigned n);
	/* Every buffer back from both ports before it answers; gen2 stops the ports, which start again. */
	int(*session_flush)(vcodec_inst*inst);
	/* Gen2: resume the output port a finished drain paused, before more input. */
	int(*session_continue)(vcodec_inst*inst);
	/* Gen1: the buffers the firmware wants for the current settings; ENOTSUP on gen2. */
	int(*session_requirements)(vcodec_inst*inst,vcodec_buf_req*req,unsigned max,unsigned*count);
	/* A session's message as events, in order; from the HFI worker. */
	void(*session_events)(vcodec_inst*inst,const void*msg,size_t size,
		void(*emit)(vcodec_inst*inst,const vcodec_event*ev));
	/* A copied message: 0, EPROTO when malformed, EIO for a firmware system error. */
	int(*parse_msg)(vcodec_core*core,const void*msg,size_t size);
	/* The text of a copied debug packet, terminated in place; NULL for none. */
	const char*(*debug_text)(void*pkt,size_t size);
	/* The command a waiter of this type sent, for the system error line; NULL when unknown. */
	const char*(*cmd_name)(uint32_t waited);
}vcodec_hfi_ops;

extern const vcodec_hfi_ops vcodec_hfi_gen1_ops;
extern const vcodec_hfi_ops vcodec_hfi_gen2_ops;

/* What the firmware said it supports at boot (gen1 sys init done); design §10. */
typedef struct vcodec_fw_caps{
	bool valid;
	uint32_t dec_codecs,enc_codecs;		/* the generation's codec masks */
	uint32_t max_sessions;
}vcodec_fw_caps;

struct clk;
struct regulator;
struct reset_control;
struct icc_path;
struct power_domain_handle;

#define VCODEC_MAX_CLOCKS 8U
#define VCODEC_MAX_DOMAINS 4U
#define VCODEC_MAX_RESETS 4U
#define VCODEC_MAX_ICC 4U
#define VCODEC_MAX_OPPS 12U

/*
 * What the device tree calls each resource the SoC table lists, in table
 * order (resources.c). An upstream binding uses the table's names. A vendor
 * binding has its own names and no OPP domains: qcom,msm-vidc powers the
 * cores through GDSC supplies and votes msm-bus ids, qcom,sm8750-vidc-v2
 * names power domains and interconnect paths of its own.
 */
typedef struct vcodec_res_names{
	bool downstream;				/* a vendor binding */
	bool supplies;					/* domains are GDSC supplies */
	bool msm_bus;					/* paths are msm-bus ids */
	unsigned nclocks,ndomains,nopp,nresets,ncontroller_resets,nicc;
	const char*clock[VCODEC_MAX_CLOCKS];
	const char*domain[VCODEC_MAX_DOMAINS];		/* power-domain-names, or supply names */
	const char*opp[VCODEC_MAX_DOMAINS];
	const char*reset[VCODEC_MAX_RESETS];
	const char*controller_reset[VCODEC_MAX_RESETS];
	struct{
		const char*name;			/* the table's name, also the legacy route name */
		const char*tree;			/* interconnect-names entry, without msm-bus */
		uint32_t master,slave;			/* msm-bus only */
	}icc[VCODEC_MAX_ICC];
}vcodec_res_names;

/* One rate and the performance level it needs on each OPP domain (resources.c). */
typedef struct vcodec_opp{
	uint64_t hz;
	uint32_t level[VCODEC_MAX_DOMAINS];
}vcodec_opp;

typedef struct vcodec_opp_table{
	vcodec_opp opp[VCODEC_MAX_OPPS];		/* ascending */
	unsigned count,levels;				/* levels: OPP domains each entry votes */
}vcodec_opp_table;

typedef struct vcodec_resources{
	vcodec_res_names names;
	vcodec_opp_table opps;
	struct clk*clock[VCODEC_MAX_CLOCKS];
	struct power_domain_handle*domain[VCODEC_MAX_DOMAINS];
	struct regulator*supply[VCODEC_MAX_DOMAINS];
	struct power_domain_handle*opp_domain[VCODEC_MAX_DOMAINS];
	struct reset_control*reset[VCODEC_MAX_RESETS];
	struct reset_control*controller_reset[VCODEC_MAX_RESETS];
	struct icc_path*icc[VCODEC_MAX_ICC];
	bool clock_on[VCODEC_MAX_CLOCKS];
	bool domain_on[VCODEC_MAX_DOMAINS];
	uint64_t rate_hz;				/* rate set on the rate clocks, 0: levels dropped */
}vcodec_resources;

/* Firmware image and its secure boot (firmware.c, design §4). */
typedef struct vcodec_firmware{
	remoteproc lookup;		/* only for remoteproc_request_firmware(): paths and partitions */
	remoteproc*remote;		/* downstream: the PAS remote processor of the qcom,pil-tz-generic node */
	qcom_scm_pas_context pas;
	uint64_t mem_phys;
	size_t mem_size;
	bool running;
}vcodec_firmware;

/*
 * Register and resource access for the VPU sequences. Hardware leaves it
 * NULL; a selftest installs one to serve reads, record writes and resource
 * switches, and skip delays.
 */
typedef enum vcodec_res_kind{
	VCODEC_RES_CLOCK,
	VCODEC_RES_DOMAIN,
	VCODEC_RES_RESET,		/* on: assert */
	VCODEC_RES_CONTROLLER_RESET,
}vcodec_res_kind;

typedef struct vcodec_io{
	void*context;
	uint32_t(*read)(void*context,uint32_t offset);
	void(*write)(void*context,uint32_t offset,uint32_t value);
	void(*delay)(void*context,unsigned microseconds);
	int(*resource)(void*context,vcodec_res_kind kind,const char*name,bool on);
}vcodec_io;

/*
 * The steps vcodec_core_start() drives. NULL means the hardware path;
 * selftests substitute steps to drive the state machine without hardware.
 */
typedef struct vcodec_core_steps{
	int(*power_on)(vcodec_core*core);
	void(*power_off)(vcodec_core*core);
	int(*firmware_load)(vcodec_core*core);
	void(*firmware_unload)(vcodec_core*core);
	int(*hfi_open)(vcodec_core*core);	/* queue memory and the transport */
	void(*hfi_close)(vcodec_core*core);
	int(*boot)(vcodec_core*core);
	int(*sys_init)(vcodec_core*core);	/* SYS_INIT and the image version */
	void(*irq_quiesce)(vcodec_core*core);	/* in place of unregistering the handler */
	void(*hfi_free)(vcodec_core*core);	/* in place of freeing the queue memory, once the VPU is halted */
	uint64_t(*now_ms)(void);
	uint64_t(*recover_delay)(vcodec_core*core,uint64_t ms);	/* sees a recovery attempt's delay, returns the one used */
	uint64_t(*idle_delay)(vcodec_core*core,uint64_t ms);	/* the same for the idle power collapse */
	int(*set_state)(vcodec_core*core,bool resume,uint32_t id);	/* in place of TrustZone's set_remote_state */
}vcodec_core_steps;

/* Aggregate clock and bandwidth vote of all sessions (power.c). */
typedef struct vcodec_vote{
	uint64_t hz;			/* summed cycle demand; 0 picks the lowest rate */
	uint32_t avg_kbps,peak_kbps;	/* video-mem */
}vcodec_vote;

/* Device mappings: the IOMMU on hardware, a recorder in the selftests (buffers.c). */
struct dma_sg;
typedef struct vcodec_map_ops{
	void*context;
	int(*map)(void*context,const struct dma_sg*sg,unsigned count,size_t span,unsigned prot,uint64_t*iova);
	void(*unmap)(void*context,uint64_t iova,size_t span);
	int(*alloc)(void*context,size_t size,uint64_t*iova,void**handle);
	void(*free)(void*context,void*handle,size_t size,uint64_t iova);
}vcodec_map_ops;

/* A user slot mapped for the VPU for one job. */
typedef struct vcodec_slot_map{
	uint64_t iova,size;		/* size: the slot's bytes */
	size_t span;			/* mapped: whole pages */
	void*kva;			/* the job's kernel mapping, held by the media core */
	bool write,mapped;
}vcodec_slot_map;

/* A buffer the driver owns for the firmware. */
typedef struct vcodec_ibuf{
	vcodec_buf_kind kind;
	uint32_t size;
	uint64_t iova;
	void*handle;
	bool queued;
}vcodec_ibuf;

/* Larger slots than the media core accounts for globally are refused. */
#define VCODEC_SLOT_MAX (256ULL*1024U*1024U)
#define VCODEC_MAX_IBUFS 32U

struct media_caps;
struct media_device_info;
struct vcodec_dec;

struct vcodec_core{
	device*dev;
	const vcodec_soc*soc;
	struct vcodec_platform platform;
	const vcodec_vpu_ops*vpu;	/* soc->vpu, or a fake one in the selftests */
	void*vpu_data;
	const vcodec_hfi_ops*hfi_ops;
	uint8_t*regs;
	size_t regs_size;
	mutex lock;			/* serialises start, stop and the system error teardown */
	spinlock state_lock;		/* state, error, backoff: read and written by callers and the HFI worker */
	vcodec_core_state state;
	int error;			/* errno behind VCODEC_CORE_FAILED */
	int boot_error;			/* a system error while BOOTING, for the start to report */
	uint64_t retry_at_ms;		/* FAILED: no new attempt before this */
	uint32_t backoff_ms;
	bool live;			/* started: power, firmware, transport and interrupt are up */
	bool offline;			/* the machine is being handed over: no start (core->lock) */
	device_handoff_offline handoff_offline;
	device_dma_handoff handoff;
	work_struct fail_work;		/* a runtime system error takes the core down here */
	delayed_work recover_work;	/* then brings it up again (design §8) */
	unsigned recover_tries;		/* attempts that failed since the system error (core->lock) */
	unsigned crash_gen;		/* runtime system errors that started a recovery (state_lock) */
	unsigned crash_streak;		/* crashes, each soon after the bring-up before it (core->lock) */
	uint64_t up_at_ms;		/* the last bring-up (core->lock) */
	bool given_up;			/* FAILED for good: it crashed too often (state_lock) */
	mutex pub_lock;			/* the media device's State and Events: after core->lock, before dev->lock */
	unsigned pub_gen;		/* the crash the media device last showed as recovering (pub_lock) */
	unsigned users;			/* sessions holding the core up (atomic; taken under core->lock) */
	delayed_work collapse_work;	/* power collapse once none holds it (design §11) */
	unsigned sys_errors;
	const char*fail_step;		/* what failed, for the system error line, if no command timed out (atomic) */
	char fw_version[128];
	vcodec_fw_caps fw_caps;
	vcodec_queue queues[VCODEC_QUEUES];
	void*queue_mem;
	size_t queue_size;
	uint64_t queue_iova;		/* queue table, start of the firmware's UC region */
	uint64_t sfr_iova;		/* 4 KiB subsystem failure reason buffer, 0 if none */
	void*sfr_mem;			/* the same, as the CPU reads it after a failure */
	size_t shared_bytes;		/* the whole allocation: the UC region the VPU is told */
	bool queue_owned;		/* hfi-memory.c allocated queue_mem */
	unsigned irq;
	unsigned irq_flow;		/* its irq_type */
	bool irq_valid;			/* the device has one */
	bool irq_active;		/* its handler is registered (while started) */
	vcodec_hfi hfi;
	struct media_device*media;
	vcodec_resources*res;
	vcodec_firmware fw;
	vcodec_vote vote;
	bool powered;
	const vcodec_io*io;
	const vcodec_core_steps*steps;
	/* Sessions (inst.c, buffers.c). */
	const vcodec_map_ops*map;	/* NULL: the device's IOMMU */
	mutex map_lock;
	mutex inst_lock;
	unsigned mapped_slots;
	uint32_t next_session;
	struct vcodec_dec*zombies;	/* closed with buffers the VPU may still touch (inst_lock) */
	unsigned halts;			/* VPU halts the sessions were told of (inst_lock) */
	uint64_t core_load[2];		/* gen1: macroblocks per second encoders put on each video core (inst_lock) */
	char media_name[16];
	struct media_caps*caps;
	size_t ncaps;
	struct media_device_info*info;
};

struct vcodec_inst{
	vcodec_core*core;
	struct media_session*session;
	vcodec_inst_state state;
	uint32_t session_id;
	const char*codec;		/* "h264", "hevc", "vp9", "av1" */
	unsigned direction;		/* VCODEC_DECODE or VCODEC_ENCODE */
	/* Every firmware message for this session, from the HFI worker. */
	void(*hfi_msg)(vcodec_inst*inst,const void*msg,size_t size);
	vcodec_inst*hfi_next;
	vcodec_dec_geom geom;
	vcodec_enc_geom enc;		/* an encoder's */
	vcodec_ibuf ibuf[VCODEC_MAX_IBUFS];
	unsigned nibuf;
	vcodec_buf_req req[11];
	unsigned nreq;
};

/* What one session asks of the hardware (power.c). */
typedef struct vcodec_load{
	uint32_t width,height,fps;
	uint64_t bitrate;		/* bits per second of the coded stream, 0 when unknown */
	unsigned direction;		/* VCODEC_DECODE or VCODEC_ENCODE */
}vcodec_load;

/* Register access for the VPU sequences, through core->io when a selftest installed one. */
extern uint32_t vcodec_readl(vcodec_core*core,uint32_t offset);
extern void vcodec_writel(vcodec_core*core,uint32_t offset,uint32_t value);
extern void vcodec_delay_us(vcodec_core*core,unsigned microseconds);
/* Read offset until (value&mask)==want; ETIMEDOUT after timeout_us, *value holds the last read. */
extern int vcodec_poll(
	vcodec_core*core,uint32_t offset,uint32_t mask,uint32_t want,unsigned interval_us,unsigned timeout_us,uint32_t*value
);
/* Bytes from the queue table on that the firmware may touch (UC_REGION_SIZE). */
extern uint32_t vcodec_uc_region_size(const vcodec_soc*soc);

/* resources.c (design §3, §11; work package C) */
extern int vcodec_resources_names(const void*tree,int node,const vcodec_soc*soc,vcodec_res_names*out,const char**missing);
extern int vcodec_opp_parse(const void*tree,int node,const vcodec_soc*soc,const vcodec_res_names*names,vcodec_opp_table*out);
extern int vcodec_resources_get(vcodec_core*core);
extern void vcodec_resources_put(vcodec_core*core);
extern int vcodec_res_clock(vcodec_core*core,const char*name,bool on);
extern int vcodec_res_domain(vcodec_core*core,const char*name,bool on);
extern int vcodec_res_resets(vcodec_core*core,bool assert);
extern int vcodec_res_controller_resets(vcodec_core*core,bool assert);
extern int vcodec_iommu_sources(device*dev,of_node*nodes,unsigned capacity,unsigned*count);
/* firmware.c (design §4; work package C) */
extern int vcodec_firmware_get(vcodec_core*core);
extern void vcodec_firmware_put(vcodec_core*core);
extern int vcodec_firmware_load(vcodec_core*core);
extern void vcodec_firmware_unload(vcodec_core*core);
/* TrustZone's state of the VPU it booted (SCM set_remote_state). */
extern int vcodec_firmware_set_state(bool resume,uint32_t id);
extern int vcodec_firmware_protect(const vcodec_soc*soc);
/* power.c (design §11; work packages C and F) */
extern uint64_t vcodec_load_mbps(const vcodec_load*load);
extern uint64_t vcodec_load_hz(const vcodec_soc*soc,const vcodec_load*load);
extern uint64_t vcodec_pick_rate(const vcodec_opp_table*table,uint64_t hz);
extern void vcodec_pick_bw(const vcodec_soc*soc,unsigned direction,uint64_t mbps,uint32_t*avg_kbps,uint32_t*peak_kbps);
extern int vcodec_power_on(vcodec_core*core);
extern void vcodec_power_off(vcodec_core*core);
extern int vcodec_power_set_load(vcodec_core*core,const vcodec_load*loads,size_t count);
extern int vcodec_power_scale(vcodec_core*core);
/* buffers.c (design §9; work package D) */
struct media_job;
/* The highest device address the codec may be given. */
extern uint64_t vcodec_iova_limit(const vcodec_soc*soc);
/* The most the firmware may ask for in one internal buffer, from the largest frame the SoC publishes (caps.c). */
extern uint32_t vcodec_fw_buffer_limit(const vcodec_soc*soc);
extern int vcodec_buffers_alloc_internal(vcodec_inst*inst);
extern void vcodec_buffers_free_internal(vcodec_inst*inst);
extern int vcodec_buffers_alloc_dpb(vcodec_inst*inst,uint32_t count,uint32_t size);
/* Free one kind of internal buffer (all with -1) once the firmware let go of them. */
extern void vcodec_buffers_free_kind(vcodec_inst*inst,int kind);
/* Map a job's slot for the VPU: EINVAL when it is smaller than need. */
extern int vcodec_buffers_map_slot(vcodec_inst*inst,struct media_job*job,uint16_t slot,bool device_writes,
	uint64_t need,vcodec_slot_map*out);
extern void vcodec_buffers_unmap_slot(vcodec_inst*inst,vcodec_slot_map*m);
/* inst.c (design §1, §7.2; work packages D and E) */
/* Whether the encoder sets up this profile (the SoC tables publish no other). */
extern bool vcodec_enc_profile_supported(const char*codec,const char*profile);
extern const struct media_device_ops vcodec_media_ops;
/* inst.c: sessions on a system error, and after the VPU is halted. */
extern void vcodec_inst_sys_error(vcodec_core*core,int error);
extern void vcodec_inst_vpu_halted(vcodec_core*core);
/* The media device: registered when the core first comes up, unregistered on remove. */
extern int vcodec_media_up(vcodec_core*core);
extern void vcodec_media_down(vcodec_core*core);
/* caps.c: the table, less what the firmware said it lacks (design §10). */
extern size_t vcodec_caps_export_core(vcodec_core*core,struct media_caps*out,size_t max);
/* core.c (design §4.3, §7.1, §8) */
/* Locks and the failure work of a zeroed core, before anything else touches it. */
extern void vcodec_core_init(vcodec_core*core);
extern int vcodec_core_start(vcodec_core*core);
/* A session's hold: the core started, or woken from a collapse, and kept up until released (design §11). */
extern int vcodec_core_use(vcodec_core*core,bool*held);
extern void vcodec_core_release(vcodec_core*core,bool*held);
extern void vcodec_core_stop(vcodec_core*core);
/* Before a machine handoff: every session fails, the VPU halts and gives its memory back, and no
 * session starts it until online, which is only for a handoff that was abandoned. */
extern void vcodec_core_offline(vcodec_core*core);
extern void vcodec_core_online(vcodec_core*core);
extern void vcodec_core_fail(vcodec_core*core,int error);
/*
 * A system error the transport found. While BOOTING the start reports it;
 * a started core goes RECOVERING while fail_work takes the interrupt, the
 * transport, the firmware and power down, then FAILED. Recovery is F.
 */
extern void vcodec_core_sys_error(vcodec_core*core,int error);

/*
 * hfi-memory.c: DMA memory for the queues and the SFR, unless queue_mem is
 * already set (the selftests' fake firmware brings its own).
 */
extern int vcodec_hfi_memory_get(vcodec_core*core);
extern void vcodec_hfi_memory_put(vcodec_core*core);
/* Bytes to allocate: the whole UC region, whose start holds the queues (*queues bytes), then the SFR. */
extern size_t vcodec_hfi_memory_size(const vcodec_soc*soc,size_t*queues);
/* Lay out a zeroed SFR: its first word is its own size, as the firmware expects. */
extern void vcodec_sfr_init(void*sfr);

/*
 * hfi.c (design §5). init lays out queue_mem (queue_size bytes at
 * queue_iova, provided by the caller) and starts the worker; deinit stops it
 * and fails whoever still waits.
 */
extern int vcodec_hfi_init(vcodec_core*core);
extern void vcodec_hfi_deinit(vcodec_core*core);
extern uint32_t vcodec_hfi_next_id(vcodec_core*core);
/* Put one message on the command queue and ring the doorbell when due. */
extern int vcodec_hfi_send(vcodec_core*core,const void*pkt,size_t bytes);
/* The same for a session's message: ESHUTDOWN once a system error has ended it. */
extern int vcodec_hfi_session_send(vcodec_core*core,uint32_t session_id,const void*pkt,size_t bytes);
extern void vcodec_hfi_wait_init(vcodec_hfi_wait*w,uint32_t session_id,uint32_t type,uint32_t port,uint32_t packet_id);
/* Send, then wait for w's answer: its result, ETIMEDOUT or ESHUTDOWN. */
extern int vcodec_hfi_call(vcodec_core*core,vcodec_hfi_wait*w,const void*pkt,size_t bytes);
/* From the packet layer: hand an answer to its waiter; false when nobody waits. */
extern bool vcodec_hfi_complete(vcodec_core*core,const vcodec_hfi_resp*resp);
extern void vcodec_hfi_fail_session(vcodec_core*core,uint32_t session_id,int error);
extern bool vcodec_hfi_session_msg(vcodec_core*core,uint32_t session_id,const void*msg,size_t size);
extern void vcodec_hfi_attach(vcodec_core*core,vcodec_inst*inst);
extern void vcodec_hfi_detach(vcodec_core*core,vcodec_inst*inst);
/* Close the queues for good (until a reset) and report error to the core. */
extern void vcodec_hfi_sys_error(vcodec_core*core,int error);
/*
 * A session's message is malformed (review M5): from its delivery, which
 * holds the session lock a system error takes, so it is raised right after.
 */
extern void vcodec_hfi_session_fault(vcodec_core*core,int error);
/* The interrupt handler's half; it may run in interrupt context. */
extern void vcodec_hfi_irq(vcodec_core*core);
/* A submitter's request to look at the queues. */
extern void vcodec_hfi_kick(vcodec_core*core);
/* Until a worker run already queued has finished. */
extern void vcodec_hfi_flush(vcodec_core*core);
/* For the packet layers: keep a firmware version string, and tidy a debug line in place. */
extern void vcodec_hfi_store_version(vcodec_core*core,const void*text,size_t bytes);
extern const char*vcodec_hfi_clean_text(char*text);

#endif
