/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * Native stateless parameter block envelope. The payload layouts are the
 * Linux V4L2 stateless control payloads, unchanged; the constants below
 * are checked at build time so the V4L2 compatibility layer cannot drift
 * from the native ABI. The encoder's frame block is native.
 */
#ifndef _KERNEL_MEDIA_PARAMS_H
#define _KERNEL_MEDIA_PARAMS_H

#include<stdint.h>

#define AUX_MEDIA_PARAM_VERSION 1U

typedef struct aux_media_param{
	uint16_t type,size;
	uint16_t version,flags;
	uint8_t payload[];
}aux_media_param;

enum aux_media_param_type{
	AUX_MEDIA_PARAM_H264_SPS=0x0100,
	AUX_MEDIA_PARAM_H264_PPS,
	AUX_MEDIA_PARAM_H264_SCALING_MATRIX,
	AUX_MEDIA_PARAM_H264_PRED_WEIGHTS,
	AUX_MEDIA_PARAM_H264_SLICE_PARAMS,
	AUX_MEDIA_PARAM_H264_DECODE_PARAMS,
	AUX_MEDIA_PARAM_HEVC_SPS=0x0200,
	AUX_MEDIA_PARAM_HEVC_PPS,
	AUX_MEDIA_PARAM_HEVC_SLICE_PARAMS,
	AUX_MEDIA_PARAM_HEVC_DECODE_PARAMS,
	AUX_MEDIA_PARAM_HEVC_SCALING_MATRIX,
	AUX_MEDIA_PARAM_VP9_COMPRESSED_HDR=0x0300,
	AUX_MEDIA_PARAM_VP9_FRAME,
	AUX_MEDIA_PARAM_AV1_SEQUENCE=0x0400,
	AUX_MEDIA_PARAM_AV1_TILE_GROUP_ENTRY,
	AUX_MEDIA_PARAM_AV1_FRAME,
	AUX_MEDIA_PARAM_AV1_FILM_GRAIN,
	AUX_MEDIA_PARAM_ENC_FRAME=0x1000,
};

/*
 * An encoder's dynamic parameters (media design §6.9.7), the payload of an
 * AUX_MEDIA_PARAM_ENC_FRAME block on SET_PARAMS or with an ENCODE: flags
 * say which fields count; what the others stand for keeps its value. A
 * field whose flag is clear must be zero, and a bitrate whose flag is set
 * must not be: either is EINVAL. 0 never means "keep".
 */
#define AUX_MEDIA_ENC_BITRATE 0x1U	/* bitrate, bits per second, from this frame on */
#define AUX_MEDIA_ENC_KEYFRAME 0x2U	/* the next frame coded is a key frame */
typedef struct aux_media_enc_frame{
	uint32_t flags;
	uint32_t bitrate;
}aux_media_enc_frame;

/* sizeof() of the corresponding struct v4l2_ctrl_* in Linux UAPI. */
#define AUX_MEDIA_LINUX_H264_SPS_SIZE 1048U
#define AUX_MEDIA_LINUX_H264_PPS_SIZE 12U
#define AUX_MEDIA_LINUX_H264_SCALING_MATRIX_SIZE 480U
#define AUX_MEDIA_LINUX_H264_PRED_WEIGHTS_SIZE 772U
#define AUX_MEDIA_LINUX_H264_SLICE_PARAMS_SIZE 152U
#define AUX_MEDIA_LINUX_H264_DECODE_PARAMS_SIZE 560U
#define AUX_MEDIA_LINUX_HEVC_SPS_SIZE 40U
#define AUX_MEDIA_LINUX_HEVC_PPS_SIZE 64U
#define AUX_MEDIA_LINUX_HEVC_SLICE_PARAMS_SIZE 280U
#define AUX_MEDIA_LINUX_HEVC_DECODE_PARAMS_SIZE 328U
#define AUX_MEDIA_LINUX_HEVC_SCALING_MATRIX_SIZE 1000U
#define AUX_MEDIA_LINUX_VP9_COMPRESSED_HDR_SIZE 2040U
#define AUX_MEDIA_LINUX_VP9_FRAME_SIZE 168U
#define AUX_MEDIA_LINUX_AV1_SEQUENCE_SIZE 12U
#define AUX_MEDIA_LINUX_AV1_TILE_GROUP_ENTRY_SIZE 16U
#define AUX_MEDIA_LINUX_AV1_FRAME_SIZE 1784U
#define AUX_MEDIA_LINUX_AV1_FILM_GRAIN_SIZE 194U

#define AUX_MEDIA_PARAM_BLOB(_name,_size) \
	typedef struct _name{uint8_t bytes[_size];} _name

AUX_MEDIA_PARAM_BLOB(aux_media_h264_sps,AUX_MEDIA_LINUX_H264_SPS_SIZE);
AUX_MEDIA_PARAM_BLOB(aux_media_h264_pps,AUX_MEDIA_LINUX_H264_PPS_SIZE);
AUX_MEDIA_PARAM_BLOB(aux_media_h264_scaling_matrix,
	AUX_MEDIA_LINUX_H264_SCALING_MATRIX_SIZE);
AUX_MEDIA_PARAM_BLOB(aux_media_h264_pred_weights,
	AUX_MEDIA_LINUX_H264_PRED_WEIGHTS_SIZE);
AUX_MEDIA_PARAM_BLOB(aux_media_h264_slice_params,
	AUX_MEDIA_LINUX_H264_SLICE_PARAMS_SIZE);
AUX_MEDIA_PARAM_BLOB(aux_media_h264_decode_params,
	AUX_MEDIA_LINUX_H264_DECODE_PARAMS_SIZE);
AUX_MEDIA_PARAM_BLOB(aux_media_hevc_sps,AUX_MEDIA_LINUX_HEVC_SPS_SIZE);
AUX_MEDIA_PARAM_BLOB(aux_media_hevc_pps,AUX_MEDIA_LINUX_HEVC_PPS_SIZE);
AUX_MEDIA_PARAM_BLOB(aux_media_hevc_slice_params,
	AUX_MEDIA_LINUX_HEVC_SLICE_PARAMS_SIZE);
AUX_MEDIA_PARAM_BLOB(aux_media_hevc_decode_params,
	AUX_MEDIA_LINUX_HEVC_DECODE_PARAMS_SIZE);
AUX_MEDIA_PARAM_BLOB(aux_media_hevc_scaling_matrix,
	AUX_MEDIA_LINUX_HEVC_SCALING_MATRIX_SIZE);
AUX_MEDIA_PARAM_BLOB(aux_media_vp9_compressed_hdr,
	AUX_MEDIA_LINUX_VP9_COMPRESSED_HDR_SIZE);
AUX_MEDIA_PARAM_BLOB(aux_media_vp9_frame,AUX_MEDIA_LINUX_VP9_FRAME_SIZE);
AUX_MEDIA_PARAM_BLOB(aux_media_av1_sequence,
	AUX_MEDIA_LINUX_AV1_SEQUENCE_SIZE);
AUX_MEDIA_PARAM_BLOB(aux_media_av1_tile_group_entry,
	AUX_MEDIA_LINUX_AV1_TILE_GROUP_ENTRY_SIZE);
AUX_MEDIA_PARAM_BLOB(aux_media_av1_frame,AUX_MEDIA_LINUX_AV1_FRAME_SIZE);
AUX_MEDIA_PARAM_BLOB(aux_media_av1_film_grain,
	AUX_MEDIA_LINUX_AV1_FILM_GRAIN_SIZE);

_Static_assert(AUX_MEDIA_LINUX_H264_SPS_SIZE==1048,
	"H.264 SPS layout changed");
_Static_assert(AUX_MEDIA_LINUX_HEVC_SPS_SIZE==40,
	"HEVC SPS layout changed");
_Static_assert(AUX_MEDIA_LINUX_VP9_FRAME_SIZE==168,
	"VP9 frame layout changed");
_Static_assert(AUX_MEDIA_LINUX_AV1_FRAME_SIZE==1784,
	"AV1 frame layout changed");
_Static_assert(sizeof(aux_media_enc_frame)==8,
	"the encoder frame block has an ABI-fixed size");

#endif
