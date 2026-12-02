/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifdef PIXEL_FORMAT_HOST_TEST
#include<errno.h>
#include<defines.h>
#include<stdbool.h>
#include<stddef.h>
#include<stdint.h>
#include<string.h>
#include<stdio.h>
#else
#include<defines.h>
#include<errno.h>
#include<stdbool.h>
#include<stddef.h>
#include<stdint.h>
#include<string.h>
#include<kernel/core/log.h>
#include<kernel/tests/selftest.h>
#endif
#include<kernel/video/pixel-format.h>
#include<kernel/video/color.h>

static unsigned passed,failed;

/* Expected bytes in little-endian memory order from the DRM fourcc comments. */
static const struct{
	color_format format;
	uint32_t fourcc;
	const char*name;
	uint8_t bytes[4];
	size_t length;
}rgb_formats[]={
	{FORMAT_ARGB8888,AUX_MEDIA_FOURCC_BGRA8888,"ARGB8888",{0x11,0x22,0x33,0x44},4},
	{FORMAT_ABGR8888,AUX_MEDIA_FOURCC_RGBA8888,"ABGR8888",{0x11,0x44,0x33,0x22},4},
	{FORMAT_RGBA8888,AUX_MEDIA_FOURCC_ABGR8888,"RGBA8888",{0x22,0x33,0x44,0x11},4},
	{FORMAT_BGRA8888,AUX_MEDIA_FOURCC_ARGB8888,"BGRA8888",{0x44,0x33,0x22,0x11},4},
	{FORMAT_RGB888,AUX_MEDIA_FOURCC_BGR888,"RGB888",{0x22,0x33,0x44},3},
	{FORMAT_BGR888,AUX_MEDIA_FOURCC_RGB888,"BGR888",{0x44,0x33,0x22},3},
	{FORMAT_RGB565,AUX_MEDIA_FOURCC_BGR565,"RGB565",{0xa4,0x41},2},
	{FORMAT_BGR565,AUX_MEDIA_FOURCC_RGB565,"BGR565",{0xa8,0x21},2},
};

static void check(bool good,const char*message){
	if(good){
		passed++;
		return;
	}
	failed++;
#ifdef PIXEL_FORMAT_HOST_TEST
	fprintf(stderr,"FAIL: %s\n",message);
#else
	log_error("FAIL: %s",message);
#endif
}

static void check_named(bool good,const char*name,const char*message){
	if(good){
		passed++;
		return;
	}
	failed++;
#ifdef PIXEL_FORMAT_HOST_TEST
	fprintf(stderr,"FAIL: %s: %s\n",name,message);
#else
	log_error("FAIL: %s: %s",name,message);
#endif
}

static int pixel_format_selftest(void){
	const aux_media_format*format;
	aux_media_layout layout,bad;
	uint32_t fourcc;
	color_format mapped_color;
	color value=color_gen_argb(0x11,0x22,0x33,0x44);

	passed=failed=0;
	format=aux_media_format_get(AUX_MEDIA_FOURCC_NV12);
	check(format&&format->num_planes==2&&format->hsub[1]==2&&
		format->vsub[1]==2&&format->cpp[0]==1&&format->cpp[1]==2,
		"NV12 has two planes with 2x2 subsampled chroma");
	check(aux_media_format_modifier_supported(AUX_MEDIA_FOURCC_NV12,
		AUX_MEDIA_MODIFIER_LINEAR),"NV12 supports linear storage");
	check(aux_media_format_modifier_supported(AUX_MEDIA_FOURCC_NV12,
		AUX_MEDIA_MODIFIER_QCOM_COMPRESSED),
		"NV12 supports compressed storage");
	check(!aux_media_format_modifier_supported(AUX_MEDIA_FOURCC_NV12,
		AUX_MEDIA_MODIFIER_QCOM_TILED3),
		"NV12 rejects an undeclared modifier");
	check(!aux_media_format_modifier_supported(AUX_MEDIA_FOURCC_NV12,
		UINT64_C(0xdeadbeef)),"unknown modifiers are rejected");
	check(!aux_media_format_get(AUX_MEDIA_FOURCC_INVALID),
		"the invalid fourcc has no format");
	check(AUX_MEDIA_MODIFIER_QCOM_COMPRESSED==
		UINT64_C(0x0500000000000001),"compressed matches the DRM modifier");
	check(AUX_MEDIA_MODIFIER_QCOM_TILED3==
		UINT64_C(0x0500000000000003),"tiled3 matches the DRM modifier");
	check(AUX_MEDIA_FOURCC_NV12==UINT32_C(0x3231564e),
		"NV12 matches the DRM fourcc");

	check(aux_media_layout_init(NULL,AUX_MEDIA_FOURCC_NV12,
		AUX_MEDIA_MODIFIER_LINEAR,3840,2160)==EINVAL,
		"a missing layout is rejected");
	check(aux_media_layout_init(&layout,AUX_MEDIA_FOURCC_NV12,
		AUX_MEDIA_MODIFIER_LINEAR,3840,2160)==0,
		"NV12 4K linear layout initializes");
	check(layout.width==3840&&layout.height==2160&&
		layout.planes[0].offset==0&&layout.planes[0].pitch==3840&&
		layout.planes[1].offset==8294400&&layout.planes[1].pitch==3840&&
		layout.size==12441600,"NV12 4K has the expected planes and size");
	check(aux_media_layout_validate(&layout,layout.size)==0,
		"the initialized NV12 4K layout is valid");
	check(aux_media_layout_validate(&layout,layout.size-1)==ENOSPC,
		"a buffer smaller than the layout is rejected");

	bad=layout;
	bad.planes[1].offset=bad.size-1;
	check(aux_media_layout_validate(&bad,layout.size)==EINVAL,
		"a plane extending past the layout is rejected");
	bad=layout;
	bad.planes[0].offset=SIZE_MAX;
	bad.size=SIZE_MAX;
	check(aux_media_layout_validate(&bad,bad.size)==EINVAL,
		"plane offset overflow is rejected");
	bad=layout;
	bad.planes[1].pitch=3839;
	check(aux_media_layout_validate(&bad,layout.size)==EINVAL,
		"a pitch below the plane width is rejected");
	bad=layout;
	bad.planes[2].pitch=1;
	check(aux_media_layout_validate(&bad,layout.size)==EINVAL,
		"an unused plane entry is rejected");
	bad=layout;
	bad.planes[1].pitch=SIZE_MAX;
	bad.size=SIZE_MAX;
	check(aux_media_layout_validate(&bad,bad.size)==EINVAL,
		"pitch and height multiplication overflow is rejected");
	bad=layout;
	bad.size++;
	check(aux_media_layout_validate(&bad,layout.size)==ENOSPC,
		"a layout larger than the buffer is rejected");
	bad=layout;
	bad.modifier=UINT64_C(0xdeadbeef);
	check(aux_media_layout_validate(&bad,layout.size)==ENOTSUP,
		"an undeclared modifier is rejected");
	bad=layout;
	bad.modifier=AUX_MEDIA_MODIFIER_QCOM_COMPRESSED;
	check(aux_media_layout_validate(&bad,bad.size)==ENOTSUP,
		"compressed layouts are not validated with the linear model");
	check(aux_media_layout_init(&bad,AUX_MEDIA_FOURCC_ARGB8888,
		AUX_MEDIA_MODIFIER_LINEAR,64,64)==0,
		"ARGB8888 linear layout initializes for the modifier check");
	bad.modifier=AUX_MEDIA_MODIFIER_QCOM_TILED3;
	check(aux_media_layout_validate(&bad,bad.size)==ENOTSUP,
		"tiled layouts are not validated with the linear model");
	bad=layout;
	bad.width=0;
	check(aux_media_layout_validate(&bad,layout.size)==EINVAL,
		"zero dimensions are rejected");
	bad=layout;
	bad.fourcc=AUX_MEDIA_FOURCC_INVALID;
	check(aux_media_layout_validate(&bad,layout.size)==EINVAL,
		"an unknown format is rejected");

	check(aux_media_layout_init(&layout,AUX_MEDIA_FOURCC_NV12,
		AUX_MEDIA_MODIFIER_LINEAR,3,3)==0,
		"odd NV12 dimensions initialize");
	check(layout.planes[0].pitch==3&&layout.planes[1].offset==9&&
		layout.planes[1].pitch==4&&layout.size==17,
		"odd NV12 dimensions round up each plane");
	check(aux_media_layout_init(&layout,AUX_MEDIA_FOURCC_NV12,
		AUX_MEDIA_MODIFIER_QCOM_COMPRESSED,3840,2160)==ENOTSUP,
		"compressed layouts require the producer's tile description");
	check(aux_media_layout_init(&layout,AUX_MEDIA_FOURCC_NV12,
		AUX_MEDIA_MODIFIER_LINEAR,0,2160)==EINVAL,
		"zero layout dimensions are rejected");
	check(aux_media_layout_init(&layout,AUX_MEDIA_FOURCC_P010,
		AUX_MEDIA_MODIFIER_LINEAR,UINT32_MAX,UINT32_MAX)==EOVERFLOW,
		"layout geometry overflow is rejected");

	check(aux_media_layout_init(&layout,AUX_MEDIA_FOURCC_P010,
		AUX_MEDIA_MODIFIER_LINEAR,3840,2160)==0,
		"P010 4K linear layout initializes");
	check(layout.planes[0].pitch==7680&&layout.planes[1].offset==16588800&&
		layout.planes[1].pitch==7680&&layout.size==24883200,
		"P010 4K has the expected 16-bit planes");
	check(aux_media_layout_init(&layout,AUX_MEDIA_FOURCC_YUV420,
		AUX_MEDIA_MODIFIER_LINEAR,3840,2160)==0,
		"YUV420 4K linear layout initializes");
	check(layout.planes[0].offset==0&&layout.planes[1].offset==8294400&&
		layout.planes[2].offset==10368000&&layout.planes[1].pitch==1920&&
		layout.planes[2].pitch==1920&&layout.size==12441600,
		"YUV420 4K has three correctly placed planes");

	for(size_t i=0;i<sizeof(rgb_formats)/sizeof(rgb_formats[0]);i++){
		uint8_t source[4],output[4];
		const void*source_buffer=&value;
		color_format source_format=FORMAT_ARGB8888;
		if(rgb_formats[i].format==FORMAT_ARGB8888){
			source_format=FORMAT_RGBA8888;
			check_named(!color_convert(1,1,FORMAT_ARGB8888,&value,
				source_format,source,NULL),rgb_formats[i].name,
				"source pixel conversion succeeds");
			source_buffer=source;
		}
		check_named(aux_media_format_from_color(rgb_formats[i].format,
			&fourcc)==0&&fourcc==rgb_formats[i].fourcc,
			rgb_formats[i].name,"maps to the DRM fourcc for its byte order");
		check_named(aux_media_format_to_color(rgb_formats[i].fourcc,
			&mapped_color)==0&&mapped_color==rgb_formats[i].format,
			rgb_formats[i].name,"the DRM fourcc maps back to its color format");
		check_named(!color_convert(1,1,source_format,source_buffer,
			rgb_formats[i].format,output,NULL)&&
			!memcmp(output,rgb_formats[i].bytes,rgb_formats[i].length),
			rgb_formats[i].name,"memory bytes match the DRM fourcc layout");
	}
	check(aux_media_format_from_color(FORMAT_NONE,&fourcc)==ENOTSUP,
		"a format without a DRM identity is rejected");
	check(aux_media_format_from_color(FORMAT_ARGB8888,NULL)==EINVAL,
		"a missing fourcc output is rejected");
	check(aux_media_format_to_color(AUX_MEDIA_FOURCC_INVALID,&mapped_color)==ENOTSUP,
		"an unknown fourcc has no color format");
	check(aux_media_format_to_color(AUX_MEDIA_FOURCC_ARGB8888,NULL)==EINVAL,
		"a missing color output is rejected");

#ifdef PIXEL_FORMAT_HOST_TEST
	if(failed)fprintf(stderr,"pixel-format-selftest: %u passed, %u failed\n",
		passed,failed);
	else printf("pixel-format-selftest: %u passed, 0 failed\n",passed);
#else
	log_info("pixel format self test done: %u passed, %u failed",passed,failed);
#endif
	return failed?EIO:0;
}

#ifdef PIXEL_FORMAT_HOST_TEST
int main(void){return pixel_format_selftest();}
#else
REGISTER_DRIVER_SELFTEST(pixel_format,"pixel-format",
	"DRM fourcc/modifier table and media layout validation",
	pixel_format_selftest,SELFTEST_DEFAULT);
#endif
