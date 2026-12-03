/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef _AUXMEDIA_GST_H
#define _AUXMEDIA_GST_H

#include<stdbool.h>
#include<stddef.h>
#include<stdint.h>
#include<auxmedia.h>
#include<kernel/media/mtcodec.h>

/*
 * This is the native media adapter contract.  It deliberately contains no
 * GStreamer types or entry points: an external element wrapper owns those.
 */
#define AUX_MEDIA_GST_ABI_MAJOR 1U
#define AUX_MEDIA_GST_ABI_MINOR 0U
#define AUX_MEDIA_GST_PLUGIN_ENTRY "aux_media_gst_plugin_entry_v1"

#define AUX_MEDIA_GST_ELEMENT_SOURCE 0x01U
#define AUX_MEDIA_GST_ELEMENT_SINK 0x02U
#define AUX_MEDIA_GST_SOURCE_CONTINUE 0x01U
#define AUX_MEDIA_GST_CAPS_INDEPENDENT_MAX 0x01U
#define AUX_MEDIA_GST_SOURCE_TOKEN_MAP 16U

typedef struct aux_media_gst_token_map{
	uint64_t token,public_user_data;
	uint8_t kind;
	bool used;
}aux_media_gst_token_map;

typedef struct aux_media_gst_caps{
	uint32_t struct_size;
	const char*media_type;
	const char*codec;
	const char*format;
	uint32_t width;
	uint32_t height;
	/* Maximum coded stream bytes, including the frame header. */
	uint32_t max_coded_size;
	/* Independent maxima still require mtcodec_stream_size_valid per mode. */
	uint32_t flags;
	uint32_t framerate_num;
	uint32_t framerate_den;
}aux_media_gst_caps;

typedef struct aux_media_gst_element{
	uint32_t struct_size;
	uint32_t flags;
	const char*name;
	const aux_media_gst_caps*input_caps;
	const aux_media_gst_caps*output_caps;
}aux_media_gst_element;

typedef struct aux_media_gst_plugin{
	uint32_t struct_size;
	uint32_t abi_major;
	uint32_t abi_minor;
	uint32_t flags;
	const char*name;
	const char*version;
	const aux_media_gst_element*source;
	const aux_media_gst_element*sink;
	int(*init)(void);
	void(*shutdown)(void);
}aux_media_gst_plugin;

typedef struct aux_media_gst_completion{
	int32_t result;
	uint32_t flags;
	uint64_t pts;
	uint64_t user_data;
	uint16_t slot;
	uint32_t bytes;
	uint32_t aux32;
}aux_media_gst_completion;

typedef struct aux_media_gst_source{
	aux_media_session session;
	uint32_t width,height;
	uint32_t generation;
	uint16_t bitstream_slot,frame_slot;
	uint16_t staging_slot;
	uint64_t bitstream_size,frame_size,bitstream_map_size;
	uint64_t frame_user_data,frame_token,decode_token,decode_user_data;
	uint32_t token_sequence;
	int bitstream_fd,staging_fd;
	void*bitstream_map,*staging_map;
	int staging_fd_alt;
	void*staging_map_alt;
	aux_media_gst_token_map tokens[AUX_MEDIA_GST_SOURCE_TOKEN_MAP];
	bool opened,configured,bitstream_registered,frame_registered,frame_armed;
	bool staging_registered,decode_armed;
	bool staging_alt_registered,decode_armed_alt;
	bool bitstream_release_pending,frame_release_pending;
	bool staging_release_pending,staging_alt_release_pending;
	uint16_t staging_slot_alt;
	uint64_t decode_token_alt;
}aux_media_gst_source;

typedef struct aux_media_gst_sink{
	aux_media_session session;
	uint32_t width,height;
	uint32_t generation;
	uint16_t frame_slot,bitstream_slot;
	uint16_t staging_slot;
	uint64_t frame_size,bitstream_size,frame_map_size;
	uint64_t encode_user_data;
	int frame_fd,staging_fd;
	void*frame_map,*staging_map;
	bool opened,configured,frame_registered,bitstream_registered,encode_armed;
	bool staging_registered,frame_release_pending,bitstream_release_pending;
	bool staging_release_pending;
}aux_media_gst_sink;

extern int aux_media_gst_caps_check(const aux_media_gst_caps*caps);
extern int aux_media_gst_plugin_check(const aux_media_gst_plugin*plugin);
extern const aux_media_gst_plugin*aux_media_gst_plugin_entry_v1(void);

extern int aux_media_gst_source_open(aux_media_gst_source*source,
	const char*device,const char*codec,uint32_t width,uint32_t height);
extern int aux_media_gst_source_configure(aux_media_gst_source*source,
	uint32_t generation);
extern int aux_media_gst_source_register(aux_media_gst_source*source,
	uint16_t slot,const char*role,int fd,uint64_t size);
extern int aux_media_gst_source_unregister(aux_media_gst_source*source,
	uint16_t slot);
/* CONTINUE appends to the armed frame; otherwise a new frame is armed. */
/* EINPROGRESS means GIVE_FRAME was accepted; retry with CONTINUE. */
extern int aux_media_gst_source_submit(aux_media_gst_source*source,
	uint16_t bitstream_slot,uint16_t frame_slot,uint32_t bytes,uint64_t pts,
	uint64_t user_data,uint32_t flags);
extern int aux_media_gst_source_pull(aux_media_gst_source*source,
	aux_media_gst_completion*completion,int timeout_ms);
extern void aux_media_gst_source_close(aux_media_gst_source*source);

extern int aux_media_gst_sink_open(aux_media_gst_sink*sink,
	const char*device,const char*codec,uint32_t width,uint32_t height);
extern int aux_media_gst_sink_configure(aux_media_gst_sink*sink,
	uint32_t generation);
extern int aux_media_gst_sink_register(aux_media_gst_sink*sink,
	uint16_t slot,const char*role,int fd,uint64_t size);
extern int aux_media_gst_sink_unregister(aux_media_gst_sink*sink,
	uint16_t slot);
extern int aux_media_gst_sink_submit(aux_media_gst_sink*sink,
	uint16_t frame_slot,uint16_t bitstream_slot,uint64_t pts,uint64_t user_data);
extern int aux_media_gst_sink_pull(aux_media_gst_sink*sink,
	aux_media_gst_completion*completion,int timeout_ms);
extern void aux_media_gst_sink_close(aux_media_gst_sink*sink);

#endif
