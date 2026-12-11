/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<errno.h>
#include<stddef.h>
#include<stdint.h>
#include<string.h>
#include<kernel/video/pixel-format.h>

#define ARRAY_SIZE(a) (sizeof(a)/sizeof((a)[0]))

/* Match each packed color_format byte order to the equivalent DRM fourcc. */
static const aux_media_format formats[]={
	{
		.fourcc=AUX_MEDIA_FOURCC_BGRA8888,.name="BGRA8888",.num_planes=1,
		.hsub={1},.vsub={1},.cpp={4},.color=FORMAT_ARGB8888,
	},{
		.fourcc=AUX_MEDIA_FOURCC_XRGB8888,.name="XRGB8888",.num_planes=1,
		.hsub={1},.vsub={1},.cpp={4},.color=FORMAT_NONE,
	},{
		.fourcc=AUX_MEDIA_FOURCC_RGBA8888,.name="RGBA8888",.num_planes=1,
		.hsub={1},.vsub={1},.cpp={4},.color=FORMAT_ABGR8888,
	},{
		.fourcc=AUX_MEDIA_FOURCC_ABGR8888,.name="ABGR8888",.num_planes=1,
		.hsub={1},.vsub={1},.cpp={4},.color=FORMAT_RGBA8888,
	},{
		.fourcc=AUX_MEDIA_FOURCC_ARGB8888,.name="ARGB8888",.num_planes=1,
		.hsub={1},.vsub={1},.cpp={4},.color=FORMAT_BGRA8888,
	},{
		.fourcc=AUX_MEDIA_FOURCC_BGR888,.name="BGR888",.num_planes=1,
		.hsub={1},.vsub={1},.cpp={3},.color=FORMAT_RGB888,
	},{
		.fourcc=AUX_MEDIA_FOURCC_RGB888,.name="RGB888",.num_planes=1,
		.hsub={1},.vsub={1},.cpp={3},.color=FORMAT_BGR888,
	},{
		.fourcc=AUX_MEDIA_FOURCC_BGR565,.name="BGR565",.num_planes=1,
		.hsub={1},.vsub={1},.cpp={2},.color=FORMAT_RGB565,
	},{
		.fourcc=AUX_MEDIA_FOURCC_RGB565,.name="RGB565",.num_planes=1,
		.hsub={1},.vsub={1},.cpp={2},.color=FORMAT_BGR565,
	},{
		.fourcc=AUX_MEDIA_FOURCC_NV12,.name="NV12",.num_planes=2,
		.hsub={1,2},.vsub={1,2},.cpp={1,2},.color=FORMAT_NONE,
	},{
		.fourcc=AUX_MEDIA_FOURCC_NV16,.name="NV16",.num_planes=2,
		.hsub={1,2},.vsub={1,1},.cpp={1,2},.color=FORMAT_NONE,
	},{
		.fourcc=AUX_MEDIA_FOURCC_P010,.name="P010",.num_planes=2,
		.hsub={1,2},.vsub={1,2},.cpp={2,4},.color=FORMAT_NONE,
	},{
		.fourcc=AUX_MEDIA_FOURCC_YUV420,.name="YUV420",.num_planes=3,
		.hsub={1,2,2},.vsub={1,2,2},.cpp={1,1,1},.color=FORMAT_NONE,
	},{
		.fourcc=AUX_MEDIA_FOURCC_YUV422,.name="YUV422",.num_planes=3,
		.hsub={1,2,2},.vsub={1,1,1},.cpp={1,1,1},.color=FORMAT_NONE,
	},
};

static const struct{
	uint32_t fourcc;
	uint64_t modifier;
}modifiers[]={
	{AUX_MEDIA_FOURCC_ARGB8888,AUX_MEDIA_MODIFIER_LINEAR},
	{AUX_MEDIA_FOURCC_ARGB8888,AUX_MEDIA_MODIFIER_QCOM_COMPRESSED},
	{AUX_MEDIA_FOURCC_ARGB8888,AUX_MEDIA_MODIFIER_QCOM_TILED3},
	{AUX_MEDIA_FOURCC_XRGB8888,AUX_MEDIA_MODIFIER_LINEAR},
	{AUX_MEDIA_FOURCC_XRGB8888,AUX_MEDIA_MODIFIER_QCOM_COMPRESSED},
	{AUX_MEDIA_FOURCC_XRGB8888,AUX_MEDIA_MODIFIER_QCOM_TILED3},
	{AUX_MEDIA_FOURCC_ABGR8888,AUX_MEDIA_MODIFIER_LINEAR},
	{AUX_MEDIA_FOURCC_ABGR8888,AUX_MEDIA_MODIFIER_QCOM_COMPRESSED},
	{AUX_MEDIA_FOURCC_ABGR8888,AUX_MEDIA_MODIFIER_QCOM_TILED3},
	{AUX_MEDIA_FOURCC_RGBA8888,AUX_MEDIA_MODIFIER_LINEAR},
	{AUX_MEDIA_FOURCC_RGBA8888,AUX_MEDIA_MODIFIER_QCOM_COMPRESSED},
	{AUX_MEDIA_FOURCC_RGBA8888,AUX_MEDIA_MODIFIER_QCOM_TILED3},
	{AUX_MEDIA_FOURCC_BGRA8888,AUX_MEDIA_MODIFIER_LINEAR},
	{AUX_MEDIA_FOURCC_BGRA8888,AUX_MEDIA_MODIFIER_QCOM_COMPRESSED},
	{AUX_MEDIA_FOURCC_BGRA8888,AUX_MEDIA_MODIFIER_QCOM_TILED3},
	{AUX_MEDIA_FOURCC_RGB888,AUX_MEDIA_MODIFIER_LINEAR},
	{AUX_MEDIA_FOURCC_BGR888,AUX_MEDIA_MODIFIER_LINEAR},
	{AUX_MEDIA_FOURCC_RGB565,AUX_MEDIA_MODIFIER_LINEAR},
	{AUX_MEDIA_FOURCC_BGR565,AUX_MEDIA_MODIFIER_LINEAR},
	{AUX_MEDIA_FOURCC_NV12,AUX_MEDIA_MODIFIER_LINEAR},
	{AUX_MEDIA_FOURCC_NV12,AUX_MEDIA_MODIFIER_QCOM_COMPRESSED},
	{AUX_MEDIA_FOURCC_NV16,AUX_MEDIA_MODIFIER_LINEAR},
	{AUX_MEDIA_FOURCC_P010,AUX_MEDIA_MODIFIER_LINEAR},
	{AUX_MEDIA_FOURCC_P010,AUX_MEDIA_MODIFIER_QCOM_COMPRESSED},
	{AUX_MEDIA_FOURCC_YUV420,AUX_MEDIA_MODIFIER_LINEAR},
	{AUX_MEDIA_FOURCC_YUV422,AUX_MEDIA_MODIFIER_LINEAR},
};

static size_t div_round_up(size_t value,size_t divisor){
	return value/divisor+!!(value%divisor);
}

const aux_media_format*aux_media_format_get(uint32_t fourcc){
	for(size_t i=0;i<ARRAY_SIZE(formats);i++)
		if(formats[i].fourcc==fourcc)return &formats[i];
	return NULL;
}

bool aux_media_format_modifier_supported(uint32_t fourcc,uint64_t modifier){
	for(size_t i=0;i<ARRAY_SIZE(modifiers);i++)
		if(modifiers[i].fourcc==fourcc&&modifiers[i].modifier==modifier)return true;
	return false;
}

int aux_media_format_from_color(color_format format,uint32_t*fourcc){
	if(!fourcc)return EINVAL;
	if(format==FORMAT_NONE)return ENOTSUP;
	for(size_t i=0;i<ARRAY_SIZE(formats);i++)
		if(formats[i].color==format){
			*fourcc=formats[i].fourcc;
			return 0;
		}
	return ENOTSUP;
}

int aux_media_format_to_color(uint32_t fourcc,color_format*format){
	const aux_media_format*fmt=aux_media_format_get(fourcc);
	if(!format)return EINVAL;
	if(!fmt||fmt->color==FORMAT_NONE)return ENOTSUP;
	*format=fmt->color;
	return 0;
}

int aux_media_layout_init(
	aux_media_layout*layout,uint32_t fourcc,uint64_t modifier,
	uint32_t width,uint32_t height
){
	const aux_media_format*fmt;
	aux_media_layout result={0};
	size_t total=0;
	if(!layout||!width||!height)return EINVAL;
	if(!(fmt=aux_media_format_get(fourcc)))return EINVAL;
	if(!aux_media_format_modifier_supported(fourcc,modifier))return ENOTSUP;
	if(modifier!=AUX_MEDIA_MODIFIER_LINEAR)return ENOTSUP;
	result.fourcc=fourcc;
	result.modifier=modifier;
	result.width=width;
	result.height=height;
	for(size_t i=0;i<fmt->num_planes;i++){
		size_t plane_width,plane_height,pitch,plane_size;
		if(!fmt->hsub[i]||!fmt->vsub[i]||!fmt->cpp[i])return EINVAL;
		plane_width=div_round_up(width,fmt->hsub[i]);
		plane_height=div_round_up(height,fmt->vsub[i]);
		if(plane_width>SIZE_MAX/fmt->cpp[i])return EOVERFLOW;
		pitch=plane_width*fmt->cpp[i];
		if(plane_height>SIZE_MAX/pitch)return EOVERFLOW;
		plane_size=pitch*plane_height;
		if(total>SIZE_MAX-plane_size)return EOVERFLOW;
		result.planes[i].offset=total;
		result.planes[i].pitch=pitch;
		total+=plane_size;
	}
	result.size=total;
	*layout=result;
	return 0;
}

static int layout_validate(const aux_media_layout*layout,const size_t*lengths,size_t buffer_size){
	const aux_media_format*fmt;
	size_t end=0;
	if(!layout||!layout->width||!layout->height)return EINVAL;
	if(!(fmt=aux_media_format_get(layout->fourcc)))return EINVAL;
	if(!fmt->num_planes||fmt->num_planes>AUX_MEDIA_MAX_PLANES)return EINVAL;
	if(!aux_media_format_modifier_supported(layout->fourcc,layout->modifier))
		return ENOTSUP;
	if(layout->modifier!=AUX_MEDIA_MODIFIER_LINEAR)return ENOTSUP;
	for(size_t i=0;i<fmt->num_planes;i++){
		const aux_media_plane*plane=&layout->planes[i];
		size_t plane_width,plane_height,min_pitch,plane_size,plane_end;
		if(!fmt->hsub[i]||!fmt->vsub[i]||!fmt->cpp[i]||!plane->pitch)
			return EINVAL;
		plane_width=1+(layout->width-1)/fmt->hsub[i];
		plane_height=1+(layout->height-1)/fmt->vsub[i];
		if(plane_width>SIZE_MAX/fmt->cpp[i])return EINVAL;
		min_pitch=plane_width*fmt->cpp[i];
		if(plane->pitch<min_pitch)return EINVAL;
		if(lengths){
			if(plane_height-1>(SIZE_MAX-min_pitch)/plane->pitch)return EINVAL;
			plane_size=plane->pitch*(plane_height-1)+min_pitch;
			if(plane_size>lengths[i])return EINVAL;
			plane_size=lengths[i];
		}else{
			if(plane_height>SIZE_MAX/plane->pitch)return EINVAL;
			plane_size=plane->pitch*plane_height;
		}
		if(plane->offset>SIZE_MAX-plane_size)return EINVAL;
		plane_end=plane->offset+plane_size;
		if(lengths)for(size_t j=0;j<i;j++)
			if(plane->offset<layout->planes[j].offset+lengths[j]&&
				layout->planes[j].offset<plane_end)return EINVAL;
		if(plane_end>end)end=plane_end;
	}
	for(size_t i=fmt->num_planes;i<AUX_MEDIA_MAX_PLANES;i++)
		if(layout->planes[i].offset||layout->planes[i].pitch||(lengths&&lengths[i]))return EINVAL;
	if(!end||end>layout->size)return EINVAL;
	if(layout->size>buffer_size)return ENOSPC;
	return 0;
}

int aux_media_layout_validate(const aux_media_layout*layout,size_t buffer_size){
	return layout_validate(layout,NULL,buffer_size);
}

int aux_media_layout_validate_extents(const aux_media_layout*layout,
	const size_t lengths[AUX_MEDIA_MAX_PLANES],size_t buffer_size){
	return lengths?layout_validate(layout,lengths,buffer_size):EINVAL;
}
