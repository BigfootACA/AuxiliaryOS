/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<image-decode.h>
#include<image-plugin.h>
#include<errno.h>
#include<stdint.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<time.h>
#include<efi-fixtures/image-codec-data.h>
#include"fixtures.h"

extern const image_backend image_backend_png;
extern const image_backend image_backend_jpeg;

static uint32_t test_seed=0x8a5cd789U;
static unsigned passed,failed;
static size_t test_allocations;

extern void*__real_malloc(size_t size);
extern void*__real_calloc(size_t count,size_t size);
extern void*__real_realloc(void*pointer,size_t size);
extern void __real_free(void*pointer);

void*__wrap_malloc(size_t size){
	void*pointer=__real_malloc(size);
	if(pointer)test_allocations++;
	return pointer;
}

void*__wrap_calloc(size_t count,size_t size){
	void*pointer=__real_calloc(count,size);
	if(pointer)test_allocations++;
	return pointer;
}

void*__wrap_realloc(void*pointer,size_t size){
	void*result=__real_realloc(pointer,size);
	if(!pointer&&result)test_allocations++;
	else if(pointer&&!result)test_allocations--;
	return result;
}

void __wrap_free(void*pointer){
	if(pointer)test_allocations--;
	__real_free(pointer);
}

static const uint8_t fixture_webp[]={
	0x52,0x49,0x46,0x46,0x1c,0x00,0x00,0x00,0x57,0x45,0x42,0x50,
	0x56,0x50,0x38,0x4c,0x0f,0x00,0x00,0x00,0x2f,0x03,0x40,0x00,
	0x00,0x07,0x10,0xfd,0x8f,0xfe,0x07,0x22,0xa2,0xff,0x01,0x00,
};

static const uint8_t fixture_anim[]={
	0x52,0x49,0x46,0x46,0xb4,0x00,0x00,0x00,0x57,0x45,0x42,0x50,
	0x56,0x50,0x38,0x58,0x0a,0x00,0x00,0x00,0x02,0x00,0x00,0x00,
	0x03,0x00,0x00,0x01,0x00,0x00,0x41,0x4e,0x49,0x4d,0x06,0x00,
	0x00,0x00,0x00,0x00,0x00,0x00,0x02,0x00,0x41,0x4e,0x4d,0x46,
	0x28,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x03,0x00,
	0x00,0x01,0x00,0x00,0x1e,0x00,0x00,0x02,0x56,0x50,0x38,0x4c,
	0x0f,0x00,0x00,0x00,0x2f,0x03,0x40,0x00,0x00,0x07,0x10,0xfd,
	0x8f,0xfe,0x07,0x22,0xa2,0xff,0x01,0x00,0x41,0x4e,0x4d,0x46,
	0x28,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x03,0x00,
	0x00,0x01,0x00,0x00,0x46,0x00,0x00,0x00,0x56,0x50,0x38,0x4c,
	0x0f,0x00,0x00,0x00,0x2f,0x03,0x40,0x00,0x00,0x07,0x10,0xd1,
	0xff,0xfe,0x07,0x22,0xa2,0xff,0x01,0x00,0x41,0x4e,0x4d,0x46,
	0x28,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x03,0x00,
	0x00,0x01,0x00,0x00,0x28,0x00,0x00,0x00,0x56,0x50,0x38,0x4c,
	0x0f,0x00,0x00,0x00,0x2f,0x03,0x40,0x00,0x00,0x07,0x10,0xfd,
	0x8f,0xfe,0x07,0x22,0xa2,0xff,0x01,0x00,
};

static_assert(sizeof(fixture_anim)<=sizeof(image_fixture_jpeg),"mutation buffer is too small");

static void check(bool ok,const char*what){
	if(ok)passed++;
	else failed++,printf("FAIL: %s\n",what);
}

static bool pixel_is(const uint8_t*pixel,unsigned red,unsigned green,
	unsigned blue,unsigned alpha){
	return pixel[0]==red&&pixel[1]==green&&pixel[2]==blue&&pixel[3]==alpha;
}

static bool pixel_near(const uint8_t*pixel,unsigned red,unsigned green,
	unsigned blue,unsigned tolerance){
	return abs((int)pixel[0]-(int)red)<=tolerance&&
		abs((int)pixel[1]-(int)green)<=tolerance&&
		abs((int)pixel[2]-(int)blue)<=tolerance;
}

static decoded_animation animation_sentinel(void){
	return(decoded_animation){
		.pixels=(uint8_t*)1,
		.bytes=17,
		.width=19,
		.height=23,
		.stride=29,
		.frame_count=31,
		.loop_count=37,
		.duration_ms=41,
		.frames=(image_frame*)1,
	};
}

static bool animation_equal(const decoded_animation*a,const decoded_animation*b){
	return a->pixels==b->pixels&&a->bytes==b->bytes&&
		a->width==b->width&&a->height==b->height&&
		a->stride==b->stride&&a->frame_count==b->frame_count&&
		a->loop_count==b->loop_count&&a->duration_ms==b->duration_ms&&
		a->frames==b->frames;
}

static void test_probe(void){
	image_probe_result result;
	decoded_animation image={0};
	check(!image_probe(image_fixture_png,sizeof(image_fixture_png),"image/webp","webp",&result)&&
		result.encoding==IMAGE_ENCODING_PNG&&!strcmp(result.name,"png")&&result.score==100,
		"PNG content overrides a conflicting MIME and extension");
	check(!image_probe(image_fixture_jpeg,sizeof(image_fixture_jpeg),"image/png","png",&result)&&
		result.encoding==IMAGE_ENCODING_JPEG&&!strcmp(result.name,"jpeg")&&result.score==80,
		"JPEG content overrides a conflicting MIME and extension");
	check(!image_probe(image_fixture_gif,sizeof(image_fixture_gif),"image/png","png",&result)&&
		result.encoding==IMAGE_ENCODING_GIF&&!strcmp(result.name,"gif")&&result.score==100,
		"GIF content overrides a conflicting MIME and extension");
	check(!image_probe(image_fixture_qoi,sizeof(image_fixture_qoi),NULL,NULL,&result)&&
		result.encoding==IMAGE_ENCODING_QOI&&!strcmp(result.name,"qoi")&&result.score==100,
		"QOI is found by its magic");
	check(!image_probe(fixture_webp,sizeof(fixture_webp),NULL,NULL,&result)&&
		result.encoding==IMAGE_ENCODING_WEBP&&!strcmp(result.name,"webp"),
		"WebP is found by its RIFF container magic");
	check(image_probe("not an image",12,"image/webp",NULL,&result)==ENOTSUP,
		"a MIME hint does not turn unknown content into a probe result");
	check(image_probe("not an image",12,"text/plain",NULL,&result)==ENOTSUP,
		"unknown content without a matching hint is unsupported");
	check(image_decode_auto("not an image",12,"image/pngx",NULL,false,NULL,&image)==ENOTSUP&&
		image_decode_auto("not an image",12,NULL,".pngx",false,NULL,&image)==ENOTSUP,
		"MIME and extension hints must match a whole token");
	check(image_decode_auto("not an image",12,"image/png",NULL,false,NULL,&image)==EINVAL,
		"an exact hint still lets the named backend reject its claimed content");
}

static void test_static(void){
	inspected_image info={0};
	decoded_image legacy={0};
	decoded_animation image={0};
	check(!image_inspect_auto(image_fixture_png,sizeof(image_fixture_png),NULL,NULL,NULL,&info)&&
		info.width==2&&info.height==2&&info.channels==3&&info.frame_count==1&&!info.animated,
		"auto inspect reads the PNG header");
	check(!image_decode_auto(image_fixture_png,sizeof(image_fixture_png),NULL,NULL,false,NULL,&image)&&
		image.width==2&&image.height==2&&image.frame_count==1&&
		image.pixels[0]==17&&image.pixels[1]==201&&image.pixels[2]==83&&image.pixels[3]==255,
		"auto decode returns bounded RGBA for PNG");
	image_decode_animation_release(&image);
	check(!image_inspect_auto(image_fixture_palette_png,sizeof(image_fixture_palette_png),
		NULL,NULL,NULL,&info)&&info.width==2&&info.height==2&&info.alpha,
		"a palette PNG with tRNS is inspected as alpha-bearing content");
	check(!image_decode_auto(image_fixture_palette_png,sizeof(image_fixture_palette_png),
		NULL,NULL,false,NULL,&image)&&
		pixel_is(image.pixels,17,201,83,255)&&
		pixel_is(image.pixels+4,200,10,20,128)&&
		pixel_is(image.pixels+8,0,0,255,0)&&
		pixel_is(image.pixels+12,250,240,10,255),
		"palette tRNS expands to per-pixel RGBA");
	image_decode_animation_release(&image);
	check(!image_decode(image_fixture_jpeg,sizeof(image_fixture_jpeg),IMAGE_ENCODING_JPEG,4,&legacy)&&
		legacy.width==2&&legacy.height==2&&legacy.pixels[3]==255,
		"the explicit JPEG interface keeps baseline decoding compatible");
	image_decode_release(&legacy);
	check(!image_inspect_auto(image_fixture_progressive_jpeg,
		sizeof(image_fixture_progressive_jpeg),NULL,NULL,NULL,&info)&&
		info.width==2&&info.height==2&&info.channels==3&&info.progressive,
		"progressive JPEG inspection reports its scan layout");
	check(!image_decode_auto(image_fixture_progressive_jpeg,
		sizeof(image_fixture_progressive_jpeg),NULL,NULL,false,NULL,&image)&&
		pixel_near(image.pixels,21,201,76,4)&&
		pixel_near(image.pixels+4,198,7,22,4)&&
		pixel_near(image.pixels+8,0,79,255,4)&&
		pixel_near(image.pixels+12,248,245,16,4)&&image.pixels[3]==255,
		"the libjpeg-turbo backend decodes progressive JPEG to RGBA");
	image_decode_animation_release(&image);
	check(!image_inspect_auto(image_fixture_qoi,sizeof(image_fixture_qoi),NULL,NULL,NULL,&info)&&
		info.width==2&&info.height==2&&info.channels==4&&info.depth==32&&
		info.alpha&&info.lossless&&info.frame_count==1,
		"QOI inspection reads its header without decoding pixels");
	check(!image_decode_auto(image_fixture_qoi,sizeof(image_fixture_qoi),NULL,NULL,false,NULL,&image)&&
		pixel_is(image.pixels,17,201,83,255)&&
		pixel_is(image.pixels+4,200,10,20,128)&&
		pixel_is(image.pixels+8,0,80,250,0)&&
		pixel_is(image.pixels+12,250,240,10,64),
		"QOI preserves RGBA channels and alpha");
	image_decode_animation_release(&image);
	check(!image_decode(image_fixture_qoi,sizeof(image_fixture_qoi),IMAGE_ENCODING_QOI,4,&legacy)&&
		legacy.width==2&&legacy.height==2&&legacy.pixels[3]==255,
		"the explicit QOI interface selects the QOI backend");
	image_decode_release(&legacy);
	check(!image_decode_auto(fixture_webp,sizeof(fixture_webp),"image/webp",".webp",false,NULL,&image)&&
		image.width==4&&image.height==2&&image.stride==16&&image.frame_count==1&&
		image.frames[0].offset==0&&image.pixels[0]==255&&image.pixels[1]==0&&
		image.pixels[2]==0&&image.pixels[3]==255,
		"static WebP decodes directly to the caller's first canvas");
	image_decode_animation_release(&image);
	check(!image_decode(fixture_webp,sizeof(fixture_webp),IMAGE_ENCODING_WEBP,8,&legacy)&&
		legacy.width==4&&legacy.height==2&&legacy.pixels[0]==255,
		"the explicit WebP interface handles an eight-pixel image");
	image_decode_release(&legacy);
}

static void test_animation(void){
	inspected_image info={0};
	decoded_animation image={0};
	image_limits limits=image_limits_default();
	uint8_t loop_bytes[sizeof(fixture_anim)];
	check(!image_inspect_auto(fixture_anim,sizeof(fixture_anim),NULL,NULL,NULL,&info)&&
		info.width==4&&info.height==2&&info.animated&&info.frame_count==3&&
		info.loop_count==2&&info.duration_ms==140,
		"animated WebP inspection reports frames, loops and demuxed duration");
	check(!image_decode_auto(fixture_anim,sizeof(fixture_anim),NULL,NULL,false,NULL,&image)&&
		image.frame_count==1&&image.loop_count==0&&image.duration_ms==0&&image.pixels[0]==255,
		"a static animation request publishes only the first full canvas");
	image_decode_animation_release(&image);
	check(!image_decode_auto(fixture_anim,sizeof(fixture_anim),NULL,NULL,true,NULL,&image)&&
		image.width==4&&image.height==2&&image.stride==16&&image.frame_count==3&&
		image.loop_count==2&&image.duration_ms==140&&image.frames[0].delay_ms==30&&
		image.frames[1].delay_ms==70&&image.frames[2].delay_ms==40&&
		image.frames[0].offset==0&&image.frames[1].offset==32&&image.frames[2].offset==64,
		"animated WebP publishes three complete canvases with demuxer delays");
	check(image.pixels[0]==255&&image.pixels[1]==0&&image.pixels[2]==0&&
		image.pixels[32]==0&&image.pixels[33]==0&&image.pixels[34]==255&&
		image.pixels[64]==255&&image.pixels[65]==0&&image.pixels[66]==0,
		"every animated WebP canvas has its own composited pixels");
	image_decode_animation_release(&image);
	check(!image_inspect_auto(fixture_anim,sizeof(fixture_anim),NULL,NULL,NULL,&info)&&
		info.loop_count==2,"the animated fixture loops twice");
	for(unsigned loops=0;loops<2;loops++){
		bool found=false;
		memcpy(loop_bytes,fixture_anim,sizeof(loop_bytes));
		for(size_t at=0;at+16<sizeof(loop_bytes);at++)
			if(!memcmp(loop_bytes+at,"ANIM",4)&&loop_bytes[at+4]==6&&
				!loop_bytes[at+5]&&!loop_bytes[at+7]){
				loop_bytes[at+12]=(uint8_t)loops;
				loop_bytes[at+13]=0;
				found=true;
				break;
			}
		check(found&&!image_inspect_auto(loop_bytes,sizeof(loop_bytes),NULL,NULL,NULL,&info)&&
			info.loop_count==loops&&
			!image_decode_auto(loop_bytes,sizeof(loop_bytes),NULL,NULL,true,NULL,&image)&&
			image.loop_count==loops,
			loops?"a one-pass animation reports its single pass":"an endless animation reports loop zero");
		if(found)image_decode_animation_release(&image);
	}
	limits.max_frames=2;
	image=animation_sentinel();
	decoded_animation marker=image;
	check(image_decode_auto(fixture_anim,sizeof(fixture_anim),NULL,NULL,true,&limits,&image)==EFBIG&&
		!memcmp(&image,&marker,sizeof(image)),
		"the frame limit rejects an animation before changing caller output");
	limits=image_limits_default();
	limits.max_duration_ms=139;
	check(image_decode_auto(fixture_anim,sizeof(fixture_anim),NULL,NULL,true,&limits,&image)==EFBIG&&
		!memcmp(&image,&marker,sizeof(image)),
		"the total duration limit rejects an animation atomically");
}

static void test_gif(void){
	image_probe_result probe;
	inspected_image info={0};
	decoded_animation image={0};
	image_limits limits=image_limits_default();
	uint8_t bad[sizeof(image_fixture_gif)];
	bool found=false;
	check(!image_probe(image_fixture_gif,sizeof(image_fixture_gif),NULL,NULL,&probe)&&
		probe.encoding==IMAGE_ENCODING_GIF&&probe.score==100,
		"GIF89a content is identified as GIF");
	check(!image_inspect_auto(image_fixture_gif,sizeof(image_fixture_gif),NULL,NULL,NULL,&info)&&
		info.width==3&&info.height==2&&info.channels==4&&info.depth==32&&
		info.animated&&info.alpha&&info.frame_count==2&&
		info.loop_count==3&&info.duration_ms==100,
		"GIF inspection reports two delayed frames and total passes");
	check(!image_decode_auto(image_fixture_gif,sizeof(image_fixture_gif),NULL,NULL,false,NULL,&image)&&
		image.width==3&&image.height==2&&image.stride==12&&image.frame_count==1&&
		image.loop_count==0&&image.duration_ms==0&&image.frames[0].delay_ms==0&&
		pixel_is(image.pixels,255,0,0,255)&&
		pixel_is(image.pixels+4,0,0,0,0)&&
		pixel_is(image.pixels+8,255,0,0,255)&&
		pixel_is(image.pixels+12,255,0,0,255)&&
		pixel_is(image.pixels+16,255,0,0,255)&&
		pixel_is(image.pixels+20,0,255,0,255),
		"a static GIF request publishes one transparent first canvas");
	image_decode_animation_release(&image);
	check(!image_decode_auto(image_fixture_gif,sizeof(image_fixture_gif),NULL,NULL,true,NULL,&image)&&
		image.frame_count==2&&image.loop_count==3&&image.duration_ms==100&&
		image.frames[0].offset==0&&image.frames[1].offset==24&&
		image.frames[0].delay_ms==30&&image.frames[1].delay_ms==70,
		"animated GIF publishes full canvases with centisecond delays");
	check(pixel_is(image.pixels+24,0,0,255,255)&&
		pixel_is(image.pixels+28,0,0,255,255)&&
		pixel_is(image.pixels+32,255,0,0,255)&&
		pixel_is(image.pixels+36,250,240,10,255)&&
		pixel_is(image.pixels+40,0,0,255,255)&&
		pixel_is(image.pixels+44,0,0,255,255),
		"GIF transparency composes against the preceding canvas");
	image_decode_animation_release(&image);
	limits.max_frames=1;
	image=animation_sentinel();
	decoded_animation marker=image;
	check(image_decode_auto(image_fixture_gif,sizeof(image_fixture_gif),NULL,NULL,true,&limits,&image)==EFBIG&&
		!memcmp(&image,&marker,sizeof(image)),
		"the GIF frame limit rejects the animation atomically");
	limits=image_limits_default();
	limits.max_duration_ms=99;
	check(image_decode_auto(image_fixture_gif,sizeof(image_fixture_gif),NULL,NULL,true,&limits,&image)==EFBIG&&
		!memcmp(&image,&marker,sizeof(image)),
		"the GIF duration limit rejects the animation atomically");
	limits=image_limits_default();
	limits.max_loops=2;
	check(image_inspect_auto(image_fixture_gif,sizeof(image_fixture_gif),NULL,NULL,&limits,&info)==EFBIG,
		"the GIF loop limit counts the initial pass");
	memcpy(bad,image_fixture_gif,sizeof(bad));
	for(size_t at=13;at+10<sizeof(bad);at++)
		if(bad[at]==0x2c&&bad[at+5]==3&&bad[at+6]==0&&
			bad[at+7]==2&&bad[at+8]==0){
			bad[at+5]=4;
			found=true;
			break;
		}
	check(found&&image_inspect_auto(bad,sizeof(bad),NULL,NULL,NULL,&info)==EINVAL,
		"a GIF frame beyond the logical screen is rejected before decoding");
}

static const uint8_t test_large_magic[]={'L','A','R','G','E'};
static const uint8_t test_short_magic[]={'S','H','O','R','T'};
static const uint8_t test_legacy_magic[]={'A','B','I','0'};

static int test_large_probe(const image_input*input,const char*mime,const char*extension){
	(void)mime,(void)extension;
	return input->size>=sizeof(test_large_magic)&&
		!memcmp(input->bytes,test_large_magic,sizeof(test_large_magic))?90:0;
}

static int test_large_info(
	const image_input*input,const image_limits*limits,inspected_image*out
){
	(void)input,(void)limits;
	*out=(inspected_image){.width=UINT32_MAX,.height=UINT32_MAX,.channels=4,.frame_count=1};
	return 0;
}

static int test_unused_decode(
	const image_input*input,const image_limits*limits,bool animate,image_output*output
){
	(void)input,(void)limits,(void)animate,(void)output;
	return 0;
}

static const image_backend test_large_backend={
	.struct_size=sizeof(image_backend),
	.abi_major=IMAGE_PLUGIN_ABI_MAJOR,
	.abi_minor=IMAGE_PLUGIN_ABI_MINOR,
	.name="test-large",
	.encoding=IMAGE_ENCODING_UNKNOWN,
	.probe=test_large_probe,
	.info=test_large_info,
	.decode=test_unused_decode,
};

static int test_short_probe(const image_input*input,const char*mime,const char*extension){
	(void)mime,(void)extension;
	return input->size>=sizeof(test_short_magic)&&
		!memcmp(input->bytes,test_short_magic,sizeof(test_short_magic))?90:0;
}

static int test_short_info(
	const image_input*input,const image_limits*limits,inspected_image*out
){
	(void)input,(void)limits;
	*out=(inspected_image){
		.width=2,.height=2,.channels=4,.animated=true,
		.frame_count=2,.duration_ms=40,
	};
	return 0;
}

static int test_short_decode(
	const image_input*input,const image_limits*limits,bool animate,image_output*output
){
	uint8_t pixels[16]={0};
	uint8_t*canvas=NULL;
	inspected_image info={0};
	(void)limits,(void)animate;
	int error=test_short_info(input,NULL,&info);
	if(error)return -error;
	error=output->begin(output->opaque,&info,&canvas);
	if(error<0)return error;
	if(!canvas)return -EINVAL;
	memcpy(canvas,pixels,sizeof(pixels));
	error=output->frame(output->opaque,canvas,20);
	if(error<0)return error;
	return output->commit(output->opaque);
}

static int test_bad_decode(
	const image_input*input,const image_limits*limits,bool animate,image_output*output
){
	uint8_t*canvas=NULL;
	inspected_image info={0};
	(void)input,(void)limits,(void)animate;
	int error=test_short_info(input,NULL,&info);
	if(error)return -error;
	error=output->begin(output->opaque,&info,&canvas);
	if(error<0)return error;
	if(!canvas)return -EINVAL;
	error=output->frame(output->opaque,canvas+4U,0);
	output->abort(output->opaque);
	return error<0?error:-EPROTO;
}

static int test_bad_probe(const image_input*input,const char*mime,const char*extension){
	(void)mime,(void)extension;
	return input->size>=4&&!memcmp(input->bytes,"BADF",4)?100:0;
}

static const image_backend test_bad_backend={
	.struct_size=sizeof(image_backend),
	.abi_major=IMAGE_PLUGIN_ABI_MAJOR,
	.abi_minor=IMAGE_PLUGIN_ABI_MINOR,
	.name="test-bad",
	.encoding=IMAGE_ENCODING_UNKNOWN,
	.probe=test_bad_probe,
	.info=test_short_info,
	.decode=test_bad_decode,
};

static const image_backend test_short_backend={
	.struct_size=sizeof(image_backend),
	.abi_major=IMAGE_PLUGIN_ABI_MAJOR,
	.abi_minor=IMAGE_PLUGIN_ABI_MINOR,
	.name="test-short",
	.encoding=IMAGE_ENCODING_UNKNOWN,
	.probe=test_short_probe,
	.info=test_short_info,
	.decode=test_short_decode,
};

typedef struct legacy_image_backend{
	uint32_t struct_size;
	uint32_t abi_major;
	uint32_t abi_minor;
	const char*name;
	const char*mime;
	const char*extensions;
	int(*probe)(const image_input*,const char*mime,const char*extension);
	int(*info)(const image_input*,const image_limits*,inspected_image*);
	int(*decode)(const image_input*,const image_limits*,bool animate,image_output*);
}legacy_image_backend;

static_assert(sizeof(legacy_image_backend)==offsetof(image_backend,encoding),
	"legacy image backend layout no longer matches ABI 1.0");

static int test_legacy_probe(const image_input*input,const char*mime,const char*extension){
	(void)mime,(void)extension;
	return input->size>=sizeof(test_legacy_magic)&&
		!memcmp(input->bytes,test_legacy_magic,sizeof(test_legacy_magic))?80:0;
}

static const legacy_image_backend test_legacy_backend={
	.struct_size=sizeof(legacy_image_backend),
	.abi_major=IMAGE_PLUGIN_ABI_MAJOR,
	.abi_minor=0,
	.name="test-legacy",
	.probe=test_legacy_probe,
	.info=test_short_info,
	.decode=test_unused_decode,
};

static void test_backend_rules(void){
	decoded_animation image=animation_sentinel(),marker=image;
	image_probe_result probe;
	check(image_backend_register(&test_large_backend)==0&&
		image_decode_auto(test_large_magic,sizeof(test_large_magic),NULL,NULL,false,NULL,&image)==EFBIG&&
		!memcmp(&image,&marker,sizeof(image)),
		"a backend cannot claim dimensions beyond the host limits");
	check(image_backend_register(&test_short_backend)==0&&
		image_decode_auto(test_short_magic,sizeof(test_short_magic),NULL,NULL,true,NULL,&image)==EPROTO&&
		!memcmp(&image,&marker,sizeof(image)),
		"a backend that commits a short frame sequence publishes nothing");
	check(image_backend_register(&test_short_backend)==EEXIST,
		"duplicate backend names are refused");
	check(image_backend_register(&test_bad_backend)==0&&
		image_decode_auto("BADF",4,NULL,NULL,false,NULL,&image)==EPROTO&&
		!memcmp(&image,&marker,sizeof(image)),
		"a frame outside its canvas is refused without publishing");
	image_backend small=test_short_backend;
	small.struct_size=1;
	check(image_backend_register(&small)==EINVAL,"an undersized backend table is refused");
	check(image_backend_register((const image_backend*)&test_legacy_backend)==0&&
		image_probe(test_legacy_magic,sizeof(test_legacy_magic),NULL,NULL,&probe)==0&&
		probe.encoding==IMAGE_ENCODING_UNKNOWN&&!strcmp(probe.name,"test-legacy"),
		"an ABI 1.0-sized backend keeps its prefix layout");
}

static void test_plugin_check(void){
	const image_backend*backends[]={&test_short_backend};
	image_plugin plugin={
		.struct_size=sizeof(image_plugin),
		.abi_major=IMAGE_PLUGIN_ABI_MAJOR,
		.abi_minor=IMAGE_PLUGIN_ABI_MINOR,
		.name="selftest",
		.backends=backends,
		.backend_count=1,
	};
	check(image_plugin_check(&plugin)==0,"a current plugin ABI description is accepted");
	plugin.abi_major++;
	check(image_plugin_check(&plugin)==ENOTSUP,"a plugin ABI major mismatch is refused");
	plugin.abi_major=IMAGE_PLUGIN_ABI_MAJOR;
	plugin.abi_minor=IMAGE_PLUGIN_ABI_MINOR+1;
	check(image_plugin_check(&plugin)==ENOTSUP,"a plugin minor newer than the host is refused");
	plugin.abi_minor=IMAGE_PLUGIN_ABI_MINOR;
	plugin.backend_count=2;
	const image_backend*duplicates[]={&test_short_backend,&test_short_backend};
	plugin.backends=duplicates;
	check(image_plugin_check(&plugin)==EEXIST,"duplicate plugin backend names are refused");
	const image_backend*legacy[]={(const image_backend*)&test_legacy_backend};
	plugin.backends=legacy;
	plugin.backend_count=1;
	check(image_plugin_check(&plugin)==0,"an ABI 1.0-sized plugin backend is accepted");
}

static void test_truncation(void){
	struct fixture{
		const char*name;
		const uint8_t*bytes;
		size_t size;
	}fixtures[]={
		{"PNG",image_fixture_png,sizeof(image_fixture_png)},
		{"palette PNG",image_fixture_palette_png,sizeof(image_fixture_palette_png)},
		{"JPEG",image_fixture_jpeg,sizeof(image_fixture_jpeg)},
		{"progressive JPEG",image_fixture_progressive_jpeg,
			sizeof(image_fixture_progressive_jpeg)},
		{"GIF",image_fixture_gif,sizeof(image_fixture_gif)},
		{"QOI",image_fixture_qoi,sizeof(image_fixture_qoi)},
		{"WebP",fixture_webp,sizeof(fixture_webp)},
		{"animated WebP",fixture_anim,sizeof(fixture_anim)},
	};
	unsigned reached=0;
	for(size_t index=0;index<sizeof(fixtures)/sizeof(fixtures[0]);index++)
		for(size_t length=0;length<fixtures[index].size;length++){
			image_probe_result probe;
			inspected_image info={0};
			decoded_animation image=animation_sentinel(),marker=image;
			int error=image_decode_auto(
				fixtures[index].bytes,length,NULL,NULL,true,NULL,&image
			);
			if(!image_probe(fixtures[index].bytes,length,NULL,NULL,&probe))reached++;
			(void)image_inspect_auto(fixtures[index].bytes,length,NULL,NULL,NULL,&info);
			if(!error){
				printf("truncation accepted: %s at %zu/%zu bytes\n",
					fixtures[index].name,length,fixtures[index].size);
				image_decode_animation_release(&image);
				check(false,"a truncated image decodes successfully");
			}else check(animation_equal(&image,&marker),
				"a truncated image leaves caller output unchanged");
		}
	check(reached>200,"truncated magic reaches the content decoders, not only probe failure");
	check(image_probe(image_fixture_png,8,NULL,NULL,&(image_probe_result){0})==0&&
		image_inspect_auto(image_fixture_png,8,NULL,NULL,NULL,&(inspected_image){0})==EINVAL,
		"a PNG truncated inside its header is identified by magic and rejected as EINVAL");
	check(image_probe(image_fixture_jpeg,2,NULL,NULL,&(image_probe_result){0})==0&&
		image_inspect_auto(image_fixture_jpeg,2,NULL,NULL,NULL,&(inspected_image){0})==EINVAL,
		"a two-byte JPEG is identified by magic and rejected as EINVAL");
	check(image_probe(fixture_webp,12,NULL,NULL,&(image_probe_result){0})==0&&
		image_inspect_auto(fixture_webp,12,NULL,NULL,NULL,&(inspected_image){0})==EINVAL,
		"a RIFF WebP signature without chunks is rejected as EINVAL");
}

static void test_webp_corruption(void){
	uint8_t bytes[sizeof(fixture_anim)+18];
	image_probe_result probe;
	inspected_image info={0};
	decoded_animation image={0};
	size_t anmf=0;
	for(size_t at=0;at+8<sizeof(fixture_anim);at++)
		if(!memcmp(fixture_anim+at,"ANMF",4)){anmf=at;break;}
	memcpy(bytes,fixture_anim,sizeof(fixture_anim));
	bytes[4]=0xff,bytes[5]=0xff,bytes[6]=0xff,bytes[7]=0x7f;
	check(anmf&&!image_probe(bytes,sizeof(fixture_anim),NULL,NULL,&probe)&&
		probe.encoding==IMAGE_ENCODING_WEBP&&
		image_inspect_auto(bytes,sizeof(fixture_anim),NULL,NULL,NULL,&info)==EINVAL,
		"a forged RIFF length is still WebP content and is rejected as EINVAL");
	memcpy(bytes,fixture_anim,sizeof(fixture_anim));
	bytes[anmf+4]=0xff,bytes[anmf+5]=0xff,bytes[anmf+6]=0xff,bytes[anmf+7]=0x7f;
	check(image_inspect_auto(bytes,sizeof(fixture_anim),NULL,NULL,NULL,&info)==EINVAL,
		"an ANMF chunk beyond the RIFF payload is rejected as EINVAL");
	memcpy(bytes,fixture_anim,sizeof(fixture_anim));
	bytes[anmf+14]=0xff,bytes[anmf+15]=0xff,bytes[anmf+16]=0;
	check(image_inspect_auto(bytes,sizeof(fixture_anim),NULL,NULL,NULL,&info)!=0&&
		image_decode_auto(bytes,sizeof(fixture_anim),NULL,NULL,true,NULL,&image)!=0,
		"an ANMF larger than its canvas is refused");
	memcpy(bytes,fixture_anim,30);
	memcpy(bytes+30,fixture_anim+12,18);
	memcpy(bytes+48,fixture_anim+30,sizeof(fixture_anim)-30);
	bytes[4]=(uint8_t)(sizeof(fixture_anim)+18-8),bytes[5]=0,bytes[6]=0,bytes[7]=0;
	check(image_inspect_auto(bytes,sizeof(fixture_anim)+18,NULL,NULL,NULL,&info)==EINVAL,
		"a duplicate VP8X chunk is rejected as EINVAL");
}

static uint32_t test_random(void){
	test_seed^=test_seed<<13;
	test_seed^=test_seed>>17;
	test_seed^=test_seed<<5;
	return test_seed;
}

static void test_bit_flips(void){
	struct fixture{
		const char*name;
		const uint8_t*bytes;
		size_t size;
	}fixtures[]={
		{"PNG",image_fixture_png,sizeof(image_fixture_png)},
		{"palette PNG",image_fixture_palette_png,sizeof(image_fixture_palette_png)},
		{"JPEG",image_fixture_jpeg,sizeof(image_fixture_jpeg)},
		{"progressive JPEG",image_fixture_progressive_jpeg,
			sizeof(image_fixture_progressive_jpeg)},
		{"GIF",image_fixture_gif,sizeof(image_fixture_gif)},
		{"QOI",image_fixture_qoi,sizeof(image_fixture_qoi)},
		{"WebP",fixture_webp,sizeof(fixture_webp)},
		{"animated WebP",fixture_anim,sizeof(fixture_anim)},
	};
	for(size_t index=0;index<sizeof(fixtures)/sizeof(fixtures[0]);index++)
		for(unsigned round=0;round<64;round++){
			uint8_t bytes[1024];
			decoded_animation image=animation_sentinel(),marker=image;
			memcpy(bytes,fixtures[index].bytes,fixtures[index].size);
			bytes[test_random()%fixtures[index].size]^=(uint8_t)(1U<<(test_random()&7U));
			int error=image_decode_auto(bytes,fixtures[index].size,NULL,NULL,
				true,NULL,&image);
			bool ok=error?animation_equal(&image,&marker):
				image.pixels&&image.frames&&image.bytes&&image.width&&
				image.height&&image.stride==image.width*4U&&image.frame_count;
			if(!error)
				image_decode_animation_release(&image);
			check(ok,"a single-bit mutation either publishes a complete image or changes nothing");
		}
}

typedef struct test_output_state{
	uint8_t*canvas;
	bool begun,aborted,committed;
}test_output_state;

static int test_output_begin(void*opaque,const inspected_image*info,uint8_t**canvas){
	test_output_state*state=opaque;
	if(state->begun)return -EPROTO;
	state->canvas=malloc((size_t)info->width*info->height*4U);
	if(!state->canvas)return -ENOMEM;
	*canvas=state->canvas;
	state->begun=true;
	return 0;
}

static int test_output_frame(void*opaque,const uint8_t*pixels,uint32_t delay_ms){
	(void)opaque,(void)pixels,(void)delay_ms;
	return -EPROTO;
}

static int test_output_commit(void*opaque){
	test_output_state*state=opaque;
	state->committed=true;
	return 0;
}

static void test_output_abort(void*opaque){
	test_output_state*state=opaque;
	state->aborted=true;
	free(state->canvas);
	state->canvas=NULL;
}

static void test_longjmp_cleanup(void){
	uint8_t png[sizeof(image_fixture_png)];
	uint8_t jpeg[sizeof(image_fixture_jpeg)];
	memcpy(png,image_fixture_png,sizeof(png));
	memcpy(jpeg,image_fixture_jpeg,sizeof(jpeg));
	const struct{
		const char*name;
		const image_backend*backend;
		const uint8_t*bytes;
		size_t size;
	}cases[]={
		{"PNG",(const image_backend*)&image_backend_png,png,50},
		{"JPEG",(const image_backend*)&image_backend_jpeg,jpeg,sizeof(jpeg)-4},
	};
	for(size_t index=0;index<sizeof(cases)/sizeof(cases[0]);index++){
		image_limits limits=image_limits_default();
		image_input input={cases[index].bytes,cases[index].size};
		inspected_image info={0};
		test_output_state state={0};
		image_output output={
			.opaque=&state,
			.begin=test_output_begin,
			.frame=test_output_frame,
			.commit=test_output_commit,
			.abort=test_output_abort,
		};
		int info_error=cases[index].backend->info(&input,&limits,&info);
		size_t before=test_allocations;
		int result=info_error?info_error:
			cases[index].backend->decode(&input,&limits,false,&output);
		check(!info_error&&result<0&&state.begun&&state.aborted&&
			!state.committed&&!state.canvas&&test_allocations==before,
			"a corrupt decode unwinds its jump context exactly once");
	}
}

static void test_jpeg_memory(void){
	uint8_t bytes[sizeof(image_fixture_progressive_jpeg)];
	decoded_animation image=animation_sentinel(),marker=image;
	size_t sof=0;
	memcpy(bytes,image_fixture_progressive_jpeg,sizeof(bytes));
	for(size_t at=0;at+9<sizeof(bytes);at++)
		if(bytes[at]==0xff&&bytes[at+1]==0xc2&&bytes[at+2]==0&&
			bytes[at+3]==0x11&&bytes[at+4]==8){
			sof=at;
			break;
		}
	if(sof){
		bytes[sof+5]=0x10;
		bytes[sof+6]=0;
		bytes[sof+7]=0x10;
		bytes[sof+8]=0;
	}
	int error=sof?image_decode_auto(bytes,sizeof(bytes),NULL,NULL,false,NULL,&image):
		EINVAL;
	check(sof&&(error==EFBIG||error==ENOMEM)&&!memcmp(&image,&marker,sizeof(image)),
		"progressive JPEG coefficient memory is bounded by max_bytes");
}

static void test_jpeg_sof_mismatch(void){
	static const uint8_t bytes[]={
		0xff,0xd8,
		0xff,0xc0,0x00,0x11,0x08,0x00,0x01,0x00,0x01,0x03,
		0x01,0x11,0x00,0x02,0x11,0x01,0x03,0x11,0x01,
		0xff,0xc0,0x00,0x11,0x08,0x00,0x02,0x00,0x02,0x03,
		0x01,0x11,0x00,0x02,0x11,0x01,0x03,0x11,0x01
	};
	size_t at=0;
	for(;at+11<=sizeof(bytes);at++)
		if(bytes[at]==0xff&&bytes[at+1]==0xc0&&bytes[at+2]==0&&
			bytes[at+3]==0x11&&bytes[at+4]==8)break;
	if(at+11>sizeof(bytes)){
		check(false,"baseline JPEG fixture has a complete SOF0 marker");
		return;
	}
	inspected_image info={0};
	int error=image_inspect(bytes,sizeof(bytes),IMAGE_ENCODING_JPEG,16,&info);
	check(error==EINVAL&&!info.width&&!info.height,
		"a duplicate SOF0 geometry is rejected before decoding");
}

static void test_release(void){
	decoded_image image={.pixels=malloc(4),.width=2,.height=3};
	decoded_animation animation=animation_sentinel();
	image_decode_release(&image);
	animation.pixels=NULL;
	animation.frames=NULL;
	image_decode_animation_release(&animation);
	check(!image.pixels&&!image.width&&!animation.bytes,
		"release clears both static and animated descriptors");
}

static uint64_t now_ns(void){
	struct timespec time;
	if(clock_gettime(CLOCK_MONOTONIC,&time))return 0;
	return (uint64_t)time.tv_sec*1000000000U+(uint64_t)time.tv_nsec;
}

static void test_timing(void){
	struct benchmark{
		const char*name;
		const uint8_t*bytes;
		size_t size;
		bool animate;
	}benchmarks[]={
		{"PNG",image_fixture_png,sizeof(image_fixture_png),false},
		{"palette PNG",image_fixture_palette_png,sizeof(image_fixture_palette_png),false},
		{"JPEG",image_fixture_jpeg,sizeof(image_fixture_jpeg),false},
		{"progressive JPEG",image_fixture_progressive_jpeg,
			sizeof(image_fixture_progressive_jpeg),false},
		{"GIF",image_fixture_gif,sizeof(image_fixture_gif),true},
		{"QOI",image_fixture_qoi,sizeof(image_fixture_qoi),false},
		{"WebP",fixture_webp,sizeof(fixture_webp),false},
		{"animated WebP",fixture_anim,sizeof(fixture_anim),true},
	};
	const unsigned iterations=1000;
	for(size_t index=0;index<sizeof(benchmarks)/sizeof(benchmarks[0]);index++){
		decoded_animation image={0};
		unsigned width=0,height=0,frames=0;
		int error=0;
		uint64_t start=now_ns();
		for(unsigned iteration=0;iteration<iterations;iteration++){
			error=image_decode_auto(benchmarks[index].bytes,benchmarks[index].size,
				NULL,NULL,benchmarks[index].animate,NULL,&image);
			if(error)break;
			width=image.width;
			height=image.height;
			frames=image.frame_count;
			image_decode_animation_release(&image);
		}
		uint64_t elapsed=now_ns()-start;
		unsigned long total_frames=(unsigned long)frames*iterations;
		if(!error&&elapsed&&frames)
			printf("image bench: %-16s %4zu bytes %ux%u %u frames x %u = %lu, "
				"%lu us total, %lu ns/frame\n",benchmarks[index].name,
				benchmarks[index].size,width,height,frames,iterations,
				total_frames,(unsigned long)(elapsed/1000U),
				(unsigned long)(elapsed/total_frames));
		check(!error&&elapsed,"every format decodes repeatedly within the timing run");
	}
}

int main(void){
	test_probe();
	test_static();
	test_animation();
	test_gif();
	test_backend_rules();
	test_plugin_check();
	test_truncation();
	test_webp_corruption();
	test_bit_flips();
	test_longjmp_cleanup();
	test_jpeg_memory();
	test_jpeg_sof_mismatch();
	test_release();
	test_timing();
	check(!test_allocations,"the image test leaves no allocations behind");
	printf("image selftest: %u passed, %u failed\n",passed,failed);
	return failed!=0;
}
