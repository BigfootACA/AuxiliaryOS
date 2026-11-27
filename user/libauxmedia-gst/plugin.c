/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<errno.h>
#include<string.h>
#include<auxmedia-gst.h>

static const aux_media_gst_caps source_caps={
	.struct_size=sizeof(source_caps),.media_type="video/x-raw",
	.codec="fwht",.format="FWHT",.width=MTCODEC_MAX_DIMENSION,
	.height=MTCODEC_MAX_DIMENSION,
	.max_coded_size=MTCODEC_MAX_STREAM,
	.flags=AUX_MEDIA_GST_CAPS_INDEPENDENT_MAX,
	.framerate_num=0,.framerate_den=1,
};
static const aux_media_gst_caps sink_caps={
	.struct_size=sizeof(sink_caps),.media_type="video/x-raw",
	.codec="fwht",.format="FWHT",.width=MTCODEC_MAX_DIMENSION,
	.height=MTCODEC_MAX_DIMENSION,
	.max_coded_size=MTCODEC_MAX_STREAM,
	.flags=AUX_MEDIA_GST_CAPS_INDEPENDENT_MAX,
	.framerate_num=0,.framerate_den=1,
};
static const aux_media_gst_element source_element={
	.struct_size=sizeof(source_element),.flags=AUX_MEDIA_GST_ELEMENT_SOURCE,
	.name="auxfwhtsrc",.output_caps=&source_caps,
};
static const aux_media_gst_element sink_element={
	.struct_size=sizeof(sink_element),.flags=AUX_MEDIA_GST_ELEMENT_SINK,
	.name="auxfwhtsink",.input_caps=&sink_caps,
};
static const aux_media_gst_plugin plugin={
	.struct_size=sizeof(plugin),.abi_major=AUX_MEDIA_GST_ABI_MAJOR,
	.abi_minor=AUX_MEDIA_GST_ABI_MINOR,.name="auxmedia-gst",
	.version="1.0",.source=&source_element,.sink=&sink_element,
};

static bool text_valid(const char*text,size_t limit){
	return text&&*text&&strlen(text)<limit;
}

static uint64_t caps_min_coded_size(const aux_media_gst_caps*caps){
	uint32_t width=caps->width,height=caps->height;
	if(caps->flags&AUX_MEDIA_GST_CAPS_INDEPENDENT_MAX)
		width=height=16;
	return MTCODEC_HEADER_SIZE+(uint64_t)width*height*sizeof(int16_t);
}

int aux_media_gst_caps_check(const aux_media_gst_caps*caps){
	if(!caps||caps->struct_size<sizeof(*caps)||
		!text_valid(caps->media_type,64)||!text_valid(caps->codec,32)||
		!text_valid(caps->format,32)||!caps->width||caps->width>4096||
		!caps->height||caps->height>4096||(caps->width&7U)||
		(caps->height&7U)||
		caps->width<16||caps->height<16||
		(caps->flags&~AUX_MEDIA_GST_CAPS_INDEPENDENT_MAX)||
		!caps->max_coded_size||caps->max_coded_size<caps_min_coded_size(caps)||
		caps->max_coded_size>MTCODEC_MAX_STREAM||
		(!(caps->flags&AUX_MEDIA_GST_CAPS_INDEPENDENT_MAX)&&
			!mtcodec_stream_size_valid(caps->width,caps->height))||
		(!caps->framerate_den&&caps->framerate_num))return EINVAL;
	return 0;
}

static bool caps_match(const aux_media_gst_caps*output,
	const aux_media_gst_caps*input){
	return !strcmp(output->media_type,input->media_type)&&
		!strcmp(output->codec,input->codec)&&
		!strcmp(output->format,input->format)&&
		output->width==input->width&&output->height==input->height&&
		output->max_coded_size==input->max_coded_size&&
		output->flags==input->flags&&
		output->framerate_num==input->framerate_num&&
		output->framerate_den==input->framerate_den;
}

int aux_media_gst_plugin_check(const aux_media_gst_plugin*value){
	if(!value||value->struct_size<sizeof(*value)||value->flags||
		!text_valid(value->name,64)||!text_valid(value->version,32)||
		!value->source||!value->sink)
		return EINVAL;
	if(value->abi_major!=AUX_MEDIA_GST_ABI_MAJOR||
		value->abi_minor>AUX_MEDIA_GST_ABI_MINOR)return ENOTSUP;
	if(value->source->struct_size<sizeof(*value->source)||
		value->source->flags!=AUX_MEDIA_GST_ELEMENT_SOURCE||
		!text_valid(value->source->name,64)||!value->source->output_caps||
		value->source->input_caps||aux_media_gst_caps_check(
		value->source->output_caps))return EINVAL;
	if(value->sink->struct_size<sizeof(*value->sink)||
		value->sink->flags!=AUX_MEDIA_GST_ELEMENT_SINK||
		!text_valid(value->sink->name,64)||!value->sink->input_caps||
		value->sink->output_caps||aux_media_gst_caps_check(
		value->sink->input_caps))return EINVAL;
	if(!caps_match(value->source->output_caps,value->sink->input_caps))
		return EINVAL;
	if(!strcmp(value->source->name,value->sink->name))return EEXIST;
	return 0;
}

const aux_media_gst_plugin*aux_media_gst_plugin_entry_v1(void){
	return &plugin;
}
