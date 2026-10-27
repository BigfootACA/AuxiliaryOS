/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define QOI_NO_STDIO
#include<image-decode.h>
#include<image-plugin.h>
#include<errno.h>
#include<stdint.h>
#include<stdlib.h>
#include<string.h>
#include"qoi.h"

#define QOI_HEADER_SIZE 14U
#define QOI_END_SIZE 8U

static uint32_t qoi_be32(const uint8_t*bytes){
	return (uint32_t)bytes[0]<<24|(uint32_t)bytes[1]<<16|
		(uint32_t)bytes[2]<<8|bytes[3];
}

static bool qoi_complete(const image_input*input){
	static const uint8_t end[8]={0,0,0,0,0,0,0,1};
	return input->size>=QOI_HEADER_SIZE+QOI_END_SIZE&&
		!memcmp(input->bytes+input->size-sizeof(end),end,sizeof(end));
}

static int qoi_probe(const image_input*input,const char*mime,const char*extension){
	(void)mime,(void)extension;
	return input->size>=14&&!memcmp(input->bytes,"qoif",4)?100:0;
}

static int qoi_info(
	const image_input*input,const image_limits*limits,inspected_image*out
){
	if(input->size<14||memcmp(input->bytes,"qoif",4)||!qoi_complete(input))
		return EINVAL;
	unsigned width=qoi_be32(input->bytes+4),height=qoi_be32(input->bytes+8);
	unsigned channels=input->bytes[12],colorspace=input->bytes[13];
	if(!width||!height||(channels!=3&&channels!=4)||colorspace>1)return EINVAL;
	if(width>limits->max_width||height>limits->max_height||
		(uint64_t)width*height>limits->max_pixels)return EFBIG;
	*out=(inspected_image){
		.width=width,
		.height=height,
		.channels=channels,
		.depth=channels*8U,
		.alpha=channels==4,
		.lossless=true,
		.frame_count=1,
	};
	return 0;
}

static int qoi_decode_image(
	const image_input*input,const image_limits*limits,bool animate,image_output*output
){
	inspected_image info={0};
	uint8_t*canvas=NULL;
	(void)animate;
	int error=qoi_info(input,limits,&info);
	if(error)return -error;
	if(input->size>INT32_MAX)return -EFBIG;
	qoi_desc desc={0};
	uint8_t*pixels=qoi_decode(input->bytes,(int)input->size,&desc,4);
	if(!pixels)return -EINVAL;
	if(desc.width!=info.width||desc.height!=info.height||desc.channels!=info.channels){
		free(pixels);
		return -EINVAL;
	}
	error=output->begin(output->opaque,&info,&canvas);
	if(error<0||!canvas){
		free(pixels);
		return error<0?error:-EINVAL;
	}
	memcpy(canvas,pixels,(size_t)info.width*info.height*4U);
	error=output->frame(output->opaque,canvas,0);
	if(error<0)goto abort;
	error=output->commit(output->opaque);
	if(error<0)goto abort;
	free(pixels);
	return 0;
abort:
	output->abort(output->opaque);
	free(pixels);
	return error<0?error:-EPROTO;
}

const image_backend image_backend_qoi={
	.struct_size=sizeof(image_backend),
	.abi_major=IMAGE_PLUGIN_ABI_MAJOR,
	.abi_minor=IMAGE_PLUGIN_ABI_MINOR,
	.name="qoi",
	.mime="image/qoi",
	.extensions="qoi",
	.probe=qoi_probe,
	.info=qoi_info,
	.decode=qoi_decode_image,
};

__attribute__((constructor)) static void image_qoi_register(void){
	(void)image_backend_register(&image_backend_qoi);
}
