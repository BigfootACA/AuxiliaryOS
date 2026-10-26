/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<image-decode.h>
#include<image-plugin.h>
#include<errno.h>
#include<limits.h>
#include<stdlib.h>
#include<string.h>
#include<webp/decode.h>
#include<webp/demux.h>

static int webp_error(VP8StatusCode status){
	if(status==VP8_STATUS_OUT_OF_MEMORY)return ENOMEM;
	if(status==VP8_STATUS_UNSUPPORTED_FEATURE)return ENOTSUP;
	return EINVAL;
}

static int webp_probe(const image_input*input,const char*mime,const char*extension){
	(void)mime,(void)extension;
	return input->size>=12&&!memcmp(input->bytes,"RIFF",4)&&
		!memcmp(input->bytes+8,"WEBP",4)?100:0;
}

static uint32_t webp_le24(const uint8_t*bytes){
	return (uint32_t)bytes[0]|(uint32_t)bytes[1]<<8|(uint32_t)bytes[2]<<16;
}

static uint32_t webp_le32(const uint8_t*bytes){
	return webp_le24(bytes)|(uint32_t)bytes[3]<<24;
}

/* Bound the RIFF chunk walk before libwebp sees a frame rectangle. */
static int webp_animation_check(const image_input*input){
	uint64_t at=12U,end;
	uint32_t width=0,height=0;
	bool canvas=false,frame=false;
	if(input->size<12U)return EINVAL;
	end=(uint64_t)webp_le32(input->bytes+4)+8U;
	if(end<12U||end>input->size)return EINVAL;
	while(at<end){
		const uint8_t*payload;
		uint64_t padded;
		uint32_t size;
		if(end-at<8U)return EINVAL;
		payload=input->bytes+at+8U;
		size=webp_le32(input->bytes+at+4U);
		padded=(uint64_t)size+(size&1U);
		at+=8U;
		if(padded>end-at)return EINVAL;
		if(!memcmp(input->bytes+at-8U,"VP8X",4)){
			if(canvas||size<10U)return EINVAL;
			width=webp_le24(payload+4)+1U;
			height=webp_le24(payload+7)+1U;
			canvas=true;
		}else if(!memcmp(input->bytes+at-8U,"ANMF",4)){
			uint32_t x,y,frame_width,frame_height;
			if(!canvas||size<16U)return EINVAL;
			x=2U*webp_le24(payload);
			y=2U*webp_le24(payload+3);
			frame_width=webp_le24(payload+6)+1U;
			frame_height=webp_le24(payload+9)+1U;
			if((uint64_t)x+frame_width>width||
				(uint64_t)y+frame_height>height)return EINVAL;
			frame=true;
		}
		at+=padded;
	}
	return at==end&&canvas&&frame?0:EINVAL;
}

static int webp_info(
	const image_input*input,const image_limits*limits,inspected_image*out
){
	WebPBitstreamFeatures features;
	inspected_image image={0};
	VP8StatusCode status=WebPGetFeatures(input->bytes,input->size,&features);
	if(status!=VP8_STATUS_OK)return webp_error(status);
	image.width=features.width;
	image.height=features.height;
	image.alpha=features.has_alpha!=0;
	image.lossless=features.format==2;
	image.animated=features.has_animation!=0;
	image.frame_count=1;
	if(image.alpha)image.channels=4,image.depth=32;
	else image.channels=3,image.depth=24;
	if(image.animated){
		WebPData data={input->bytes,input->size};
		int error=webp_animation_check(input);
		if(error)return error;
		WebPDemuxer*demux=WebPDemux(&data);
		if(!demux)return EINVAL;
		image.width=WebPDemuxGetI(demux,WEBP_FF_CANVAS_WIDTH);
		image.height=WebPDemuxGetI(demux,WEBP_FF_CANVAS_HEIGHT);
		image.frame_count=WebPDemuxGetI(demux,WEBP_FF_FRAME_COUNT);
		image.loop_count=WebPDemuxGetI(demux,WEBP_FF_LOOP_COUNT);
		if(!image.width||!image.height||image.width>limits->max_width||
			image.height>limits->max_height||
			(uint64_t)image.width*image.height>limits->max_pixels||
			!image.frame_count||image.frame_count>limits->max_frames||
			image.loop_count>limits->max_loops){
			WebPDemuxDelete(demux);
			return EFBIG;
		}
		for(uint32_t index=1;index<=image.frame_count;index++){
			WebPIterator frame;
			uint32_t delay;
			if(!WebPDemuxGetFrame(demux,(int)index,&frame)){
				WebPDemuxDelete(demux);
				return EINVAL;
			}
			if(frame.width<=0||frame.height<=0||frame.x_offset<0||frame.y_offset<0||
				(uint64_t)frame.x_offset+frame.width>image.width||
				(uint64_t)frame.y_offset+frame.height>image.height){
				WebPDemuxReleaseIterator(&frame);
				WebPDemuxDelete(demux);
				return EINVAL;
			}
			delay=image_delay_ms(frame.duration<0?0:(uint32_t)frame.duration);
			if(frame.duration<0||delay>limits->max_delay_ms||
				image.duration_ms+delay>limits->max_duration_ms){
				WebPDemuxReleaseIterator(&frame);
				WebPDemuxDelete(demux);
				return EFBIG;
			}
			image.duration_ms+=delay;
			image.alpha|=frame.has_alpha!=0;
			WebPDemuxReleaseIterator(&frame);
		}
		WebPDemuxDelete(demux);
		image.channels=image.alpha?4:3;
		image.depth=image.alpha?32:24;
	}
	*out=image;
	return 0;
}

static int webp_static(
	const image_input*input,const inspected_image*info,image_output*output
){
	size_t stride=(size_t)info->width*4U;
	size_t bytes=stride*info->height;
	uint8_t*canvas=NULL;
	if(stride>INT_MAX)return -EFBIG;
	int error=output->begin(output->opaque,info,&canvas);
	if(error<0)goto abort;
	if(!canvas||!WebPDecodeRGBAInto(input->bytes,input->size,canvas,bytes,(int)stride)){
		error=-EINVAL;
		goto abort;
	}
	error=output->frame(output->opaque,canvas,0);
	if(error<0)goto abort;
	error=output->commit(output->opaque);
	if(error<0)goto abort;
	goto out;
abort:
	output->abort(output->opaque);
out:
	return error<0?error:error?-EPROTO:0;
}

static int webp_anim_first(
	const image_input*input,const inspected_image*info,image_output*output
){
	WebPData data={input->bytes,input->size};
	WebPAnimDecoderOptions options;
	if(!WebPAnimDecoderOptionsInit(&options))return -EINVAL;
	options.color_mode=MODE_RGBA;
	options.use_threads=0;
	WebPAnimDecoder*decoder=WebPAnimDecoderNew(&data,&options);
	if(!decoder)return -EINVAL;
	uint8_t*pixels=NULL;
	uint8_t*canvas=NULL;
	int timestamp=0;
	size_t frame_bytes=(size_t)info->width*4U*info->height;
	int error=output->begin(output->opaque,info,&canvas);
	if(error<0||!canvas)goto abort;
	if(!WebPAnimDecoderGetNext(decoder,&pixels,&timestamp)||!pixels){
		error=-EINVAL;
		goto abort;
	}
	memcpy(canvas,pixels,frame_bytes);
	error=output->frame(output->opaque,canvas,0);
	if(error<0)goto abort;
	error=output->commit(output->opaque);
	if(error<0)goto abort;
	goto out;
abort:
	output->abort(output->opaque);
out:
	WebPAnimDecoderDelete(decoder);
	return error<0?error:error?-EPROTO:0;
}

static int webp_animation(
	const image_input*input,const inspected_image*info,image_output*output
){
	WebPData data={input->bytes,input->size};
	WebPAnimDecoderOptions options;
	if(!WebPAnimDecoderOptionsInit(&options))return -EINVAL;
	options.color_mode=MODE_RGBA;
	options.use_threads=0;
	WebPAnimDecoder*decoder=WebPAnimDecoderNew(&data,&options);
	if(!decoder)return -EINVAL;
	WebPAnimInfo animation;
	int error=-EINVAL,previous=-1;
	if(!WebPAnimDecoderGetInfo(decoder,&animation)||
		animation.canvas_width!=info->width||animation.canvas_height!=info->height||
		animation.frame_count!=info->frame_count||
		animation.loop_count!=info->loop_count)goto out;
	const WebPDemuxer*demux=WebPAnimDecoderGetDemuxer(decoder);
	if(!demux)goto out;
	uint8_t*canvas=NULL;
	size_t frame_bytes=(size_t)info->width*4U*info->height;
	error=output->begin(output->opaque,info,&canvas);
	if(error<0||!canvas)goto abort;
	for(uint32_t index=1;index<=info->frame_count;index++){
		uint8_t*pixels=NULL;
		int timestamp=0,duration;
		WebPIterator frame;
		if(!WebPAnimDecoderGetNext(decoder,&pixels,&timestamp)||!pixels||
			timestamp<previous||!WebPDemuxGetFrame(demux,(int)index,&frame)){
			error=-EINVAL;
			goto abort;
		}
		previous=timestamp;
		duration=frame.duration<0?-1:(int)image_delay_ms((uint32_t)frame.duration);
		WebPDemuxReleaseIterator(&frame);
		if(duration<0){
			error=-EINVAL;
			goto abort;
		}
		uint8_t*destination=canvas+frame_bytes*(index-1U);
		memcpy(destination,pixels,frame_bytes);
		error=output->frame(output->opaque,destination,(uint32_t)duration);
		if(error<0)goto abort;
	}
	error=output->commit(output->opaque);
	if(error<0)goto abort;
	goto out;
abort:
	output->abort(output->opaque);
out:
	WebPAnimDecoderDelete(decoder);
	return error<0?error:error?-EPROTO:0;
}

static int webp_decode(
	const image_input*input,const image_limits*limits,bool animate,image_output*output
){
	inspected_image info={0};
	int error=webp_info(input,limits,&info);
	if(error)return -error;
	if(!info.animated)return webp_static(input,&info,output);
	return animate?webp_animation(input,&info,output):
		webp_anim_first(input,&info,output);
}

static const image_backend image_backend_webp={
	.struct_size=sizeof(image_backend),
	.abi_major=IMAGE_PLUGIN_ABI_MAJOR,
	.abi_minor=IMAGE_PLUGIN_ABI_MINOR,
	.name="webp",
	.mime="image/webp",
	.extensions="webp",
	.probe=webp_probe,
	.info=webp_info,
	.decode=webp_decode,
};

__attribute__((constructor)) static void image_webp_register(void){
	(void)image_backend_register(&image_backend_webp);
}
