/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<image-decode.h>
#include<image-plugin.h>
#include<errno.h>
#include<stdint.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include"../../../utils/efi-fixtures/image-codec-data.h"

static uint32_t test_seed=0x8a5cd789U;
static unsigned passed,failed;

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

static void test_probe(void){
	image_probe_result result;
	decoded_animation image={0};
	check(!image_probe(image_fixture_png,sizeof(image_fixture_png),"image/webp","webp",&result)&&
		result.encoding==IMAGE_ENCODING_PNG&&!strcmp(result.name,"png")&&result.score==100,
		"PNG content overrides a conflicting MIME and extension");
	check(!image_probe(image_fixture_jpeg,sizeof(image_fixture_jpeg),"image/png","png",&result)&&
		result.encoding==IMAGE_ENCODING_JPEG&&!strcmp(result.name,"jpeg")&&result.score==80,
		"JPEG content overrides a conflicting MIME and extension");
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
	uint8_t progressive[sizeof(image_fixture_jpeg)];
	bool found=false;
	check(!image_inspect_auto(image_fixture_png,sizeof(image_fixture_png),NULL,NULL,NULL,&info)&&
		info.width==2&&info.height==2&&info.channels==3&&info.frame_count==1&&!info.animated,
		"auto inspect reads the PNG header");
	check(!image_decode_auto(image_fixture_png,sizeof(image_fixture_png),NULL,NULL,false,NULL,&image)&&
		image.width==2&&image.height==2&&image.frame_count==1&&
		image.pixels[0]==17&&image.pixels[1]==201&&image.pixels[2]==83&&image.pixels[3]==255,
		"auto decode returns bounded RGBA for PNG");
	image_decode_animation_release(&image);
	check(!image_decode(image_fixture_jpeg,sizeof(image_fixture_jpeg),IMAGE_ENCODING_JPEG,4,&legacy)&&
		legacy.width==2&&legacy.height==2&&legacy.pixels[3]==255,
		"the explicit JPEG interface keeps baseline decoding compatible");
	image_decode_release(&legacy);
	memcpy(progressive,image_fixture_jpeg,sizeof(progressive));
	for(size_t index=0;index+1<sizeof(progressive);index++)
		if(progressive[index]==0xff&&progressive[index+1]==0xc0){
			progressive[index+1]=0xc2;
			found=true;
			break;
		}
	check(found&&image_decode(progressive,sizeof(progressive),IMAGE_ENCODING_JPEG,4,&legacy)==ENOTSUP,
		"the explicit JPEG interface keeps reporting unsupported features as ENOTSUP");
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

static const uint8_t test_large_magic[]={'L','A','R','G','E'};
static const uint8_t test_short_magic[]={'S','H','O','R','T'};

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
	.probe=test_bad_probe,
	.info=test_short_info,
	.decode=test_bad_decode,
};

static const image_backend test_short_backend={
	.struct_size=sizeof(image_backend),
	.abi_major=IMAGE_PLUGIN_ABI_MAJOR,
	.abi_minor=IMAGE_PLUGIN_ABI_MINOR,
	.name="test-short",
	.probe=test_short_probe,
	.info=test_short_info,
	.decode=test_short_decode,
};

static void test_backend_rules(void){
	decoded_animation image=animation_sentinel(),marker=image;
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
}

static void test_truncation(void){
	struct fixture{
		const char*name;
		const uint8_t*bytes;
		size_t size;
	}fixtures[]={
		{"PNG",image_fixture_png,sizeof(image_fixture_png)},
		{"JPEG",image_fixture_jpeg,sizeof(image_fixture_jpeg)},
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
				image_decode_animation_release(&image);
				check(false,"a truncated image decodes successfully");
			}else check(!memcmp(&image,&marker,sizeof(image)),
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
		{"JPEG",image_fixture_jpeg,sizeof(image_fixture_jpeg)},
		{"WebP",fixture_webp,sizeof(fixture_webp)},
		{"animated WebP",fixture_anim,sizeof(fixture_anim)},
	};
	for(size_t index=0;index<sizeof(fixtures)/sizeof(fixtures[0]);index++)
		for(unsigned round=0;round<64;round++){
			uint8_t bytes[sizeof(image_fixture_jpeg)];
			decoded_animation image={0};
			memcpy(bytes,fixtures[index].bytes,fixtures[index].size);
			bytes[test_random()%fixtures[index].size]^=(uint8_t)(1U<<(test_random()&7U));
			if(!image_decode_auto(bytes,fixtures[index].size,NULL,NULL,true,NULL,&image))
				image_decode_animation_release(&image);
		}
	check(true,"fixed-seed single-bit mutations stay bounded and releasable");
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

int main(void){
	test_probe();
	test_static();
	test_animation();
	test_backend_rules();
	test_plugin_check();
	test_truncation();
	test_webp_corruption();
	test_bit_flips();
	test_release();
	printf("image selftest: %u passed, %u failed\n",passed,failed);
	return failed!=0;
}
