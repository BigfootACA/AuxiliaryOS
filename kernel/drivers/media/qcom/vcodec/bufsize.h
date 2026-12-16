/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * Buffer sizes the firmware expects (design §9.2). Gen2 computes its
 * internal decoder buffers on the host from the Linux iris formulas
 * (iris/iris_vpu_buffer.c, iris/iris_buffer.c); the decoder part is the
 * same for VPU 3.0 and 3.3, whose formulas differ for the encoder only.
 * Gen1 asks the firmware for its internal buffers and only needs the
 * frame and bitstream sizes of venus/helpers.c. All arithmetic stays in
 * 32 bits, as in Linux, so the numbers match bit for bit.
 */
#ifndef QCOM_VCODEC_BUFSIZE_H
#define QCOM_VCODEC_BUFSIZE_H

#include<stdbool.h>
#include<stdint.h>
#include"vcodec-internal.h"

typedef enum vcodec_codec{
	VCODEC_CODEC_NONE,
	VCODEC_CODEC_H264,
	VCODEC_CODEC_HEVC,
	VCODEC_CODEC_VP9,
	VCODEC_CODEC_VP8,
	VCODEC_CODEC_MPEG2,
	VCODEC_CODEC_AV1,
}vcodec_codec;

/* What the decoder buffer sizes depend on. */
typedef struct vcodec_dec_geom{
	vcodec_codec codec;
	uint32_t width,height;		/* of the stream */
	uint32_t num_vpp;		/* the SoC's video pipes */
	uint32_t fw_min_count;		/* the firmware's minimum output count, 0 before it said */
	bool ten_bit;
	bool split;			/* DPB internal, the user frames written as OPB */
}vcodec_dec_geom;

extern vcodec_codec vcodec_codec_of(const char*name);

/* Gen2: internal decoder buffers (BIN, COMV, NON_COMV, LINE, PERSIST, DPB); 0 for one the codec has none of. */
extern uint32_t vcodec_gen2_dec_size(const vcodec_dec_geom*g,vcodec_buf_kind kind);
extern uint32_t vcodec_gen2_dec_count(const vcodec_dec_geom*g,vcodec_buf_kind kind);
/* Gen2: output frames the decoder needs (output_min_count). */
extern uint32_t vcodec_gen2_output_min(const vcodec_dec_geom*g);
/* Gen2: an input bitstream buffer (iris_dec_bitstream_buffer_size); max_mbpf from the SoC table. */
extern uint32_t vcodec_gen2_bitstream_size(const vcodec_dec_geom*g,uint64_t max_mbpf);
/* Gen2: a linear NV12 or P010 frame (VCODEC_COLOR_*), and the UBWC DPB frame. */
extern uint32_t vcodec_gen2_frame_size(uint32_t color,uint32_t width,uint32_t height);
extern uint32_t vcodec_gen2_dpb_size(bool ten_bit,uint32_t width,uint32_t height);

/* Gen1: a linear frame, the UBWC DPB frame (NV12 or TP10), and an input bitstream buffer. */
extern uint32_t vcodec_gen1_frame_size(uint32_t color,uint32_t width,uint32_t height);
extern uint32_t vcodec_gen1_dpb_size(bool ten_bit,uint32_t width,uint32_t height);
extern uint32_t vcodec_gen1_bitstream_size(uint32_t width,uint32_t height);

/* Linear frame layout: plane 0 stride and scanlines, plane 1 offset (both generations). */
typedef struct vcodec_frame_layout{
	uint32_t stride,scanlines,uv_offset,size;
}vcodec_frame_layout;
extern vcodec_frame_layout vcodec_frame_layout_of(vcodec_hfi_gen gen,uint32_t color,uint32_t width,uint32_t height);

#endif
