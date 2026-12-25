/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * In-memory firmware for the selftests (CONFIG_FULL_SELFTEST only): it
 * takes the command queue when the doorbell rings, answers on the message
 * queue by a small script and raises the interrupt, so the transport, the
 * packet layers and the state machines run without a VPU. It speaks the HFI
 * generation of the core's SoC table; gen1 answers carry their error in the
 * answer, so REFUSE sets it, and CORRUPT cuts the answer short.
 */
#ifndef QCOM_VCODEC_FAKEFW_H
#define QCOM_VCODEC_FAKEFW_H

#include"vcodec-internal.h"

typedef enum vcodec_fakefw_action{
	VCODEC_FAKEFW_REPLY,		/* success: the default when a response is required */
	VCODEC_FAKEFW_REFUSE,		/* a response without success (session error in a session) */
	VCODEC_FAKEFW_DROP,		/* taken, never answered */
	VCODEC_FAKEFW_CORRUPT,		/* answered with a message whose packet count is wrong */
	VCODEC_FAKEFW_SYS_ERROR,	/* answered with a system error packet */
	VCODEC_FAKEFW_WATCHDOG,		/* not answered; the watchdog interrupt fires */
}vcodec_fakefw_action;

/* One command packet as the fake firmware took it. */
typedef struct vcodec_fakefw_cmd{
	uint32_t session_id;	/* from the message header, or the CMD_OPEN payload */
	uint32_t type,flags,port,payload_info,packet_id;
	uint32_t arg[2];	/* first payload words; gen1: after the session id, and for a property its id */
}vcodec_fakefw_cmd;

typedef struct vcodec_fakefw_stats{
	unsigned doorbells;
	unsigned empty_doorbells;	/* rung with nothing visible in the command queue */
	unsigned commands;		/* packets taken */
	unsigned bad_commands;		/* messages that failed the gen2 checks */
	unsigned replies;
	unsigned irqs;
	/* Decoder simulation and device mappings (vcodec_fakefw_decoder). */
	unsigned frames;		/* decoded frames handed back */
	unsigned dma_after_unmap;	/* buffers handed back after the host unmapped them */
	unsigned maps,unmaps,bad_unmaps,maps_read_only,maps_write_only;
	unsigned allocs,frees;
	/* Encoder long-term references: marks and uses taken, and those past the count the session set. */
	unsigned ltr_marks,ltr_uses,bad_ltr;
	/* Gen2: input taken while a drain ran, and RESUMEs of a drain for a port it did not pause. */
	unsigned input_mid_drain,bad_resume;
	/* Releases of internal buffers other than the DPB. */
	unsigned internal_releases;
	/* The buffer whose release was lost, freed all the same. */
	unsigned early_frees;
}vcodec_fakefw_stats;

typedef struct vcodec_fakefw vcodec_fakefw;

#define VCODEC_FAKEFW_VERSION "fakefw:IRIS.VIDEO.2.0-SELFTEST"
#define VCODEC_FAKEFW_LOG 64U

/*
 * Give core (soc set, nothing else) queue memory, fake vpu ops and the packet
 * layer; vcodec_hfi_init() and then vpu->boot() are left to the caller.
 */
extern vcodec_fakefw*vcodec_fakefw_create(vcodec_core*core);
/* Stops the transport if it runs, then frees the queue memory. */
extern void vcodec_fakefw_destroy(vcodec_fakefw*fw);
/* The next times commands of type get action instead of the default. */
extern int vcodec_fakefw_expect(vcodec_fakefw*fw,uint32_t type,vcodec_fakefw_action action,unsigned times);
/* Put a message on the message queue, with or without the interrupt. */
extern int vcodec_fakefw_push(vcodec_fakefw*fw,const void*msg,size_t bytes,bool irq);
/* Put one line on the debug queue; it is read at the next interrupt. */
extern int vcodec_fakefw_debug(vcodec_fakefw*fw,const char*text);
extern void vcodec_fakefw_irq(vcodec_fakefw*fw,uint32_t status);
/* Commands taken so far, oldest first; the log keeps the last VCODEC_FAKEFW_LOG. */
extern unsigned vcodec_fakefw_count(vcodec_fakefw*fw);
extern const vcodec_fakefw_cmd*vcodec_fakefw_cmd_at(vcodec_fakefw*fw,unsigned index);
extern void vcodec_fakefw_reset_log(vcodec_fakefw*fw);
extern vcodec_fakefw_stats vcodec_fakefw_get_stats(vcodec_fakefw*fw);
/*
 * Decode: each bitstream becomes one frame of frame_bytes at width x height,
 * the size announced as a settings change first; frames leave as output
 * buffers arrive, a drain ends with an empty last frame, a stop, flush or
 * close hands every buffer back before it is answered. Gen2: a drain's end
 * pauses the output port until RESUME with CMD_DRAIN on it, or its stop.
 */
extern void vcodec_fakefw_decoder(vcodec_fakefw*fw,uint32_t width,uint32_t height,uint32_t frame_bytes);
/* Encoder sessions: every raw frame codes to coded_bytes; gen1 asks for out_req per bitstream slot. */
extern void vcodec_fakefw_encoder(vcodec_fakefw*fw,uint32_t coded_bytes,uint32_t out_req);
/* The next coded frame overflows its slot: gen1 says so in the frame's error, gen2 with an information packet. */
extern void vcodec_fakefw_encoder_overflow(vcodec_fakefw*fw);
/* What the following bitstreams decode to: a new size is a settings change mid-stream. */
extern void vcodec_fakefw_stream(vcodec_fakefw*fw,uint32_t width,uint32_t height);
/* Keep every buffer, as a stalled firmware does; a DROP on STOP keeps them past it. */
extern void vcodec_fakefw_hold(vcodec_fakefw*fw,bool hold);
/*
 * Gen2: the next release of an internal buffer is never answered, a pending input buffer comes back instead.
 * Off again, the firmware has let go of that buffer too.
 */
extern void vcodec_fakefw_lose_release(vcodec_fakefw*fw,bool lose);
/* Gen1: the size and count of the scratch buffers it asks for, 0 for the usual. */
extern void vcodec_fakefw_scratch(vcodec_fakefw*fw,uint32_t size,uint32_t count);
/* Device mappings and internal buffers still live. */
extern unsigned vcodec_fakefw_live_maps(vcodec_fakefw*fw);

#endif
