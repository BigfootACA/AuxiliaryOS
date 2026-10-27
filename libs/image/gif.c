/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<image-decode.h>
#include<image-plugin.h>
#include<errno.h>
#include<stdint.h>
#include<stdlib.h>
#include<string.h>
#include<gif_lib.h>

typedef struct gif_source gif_source;

struct gif_source{
	const uint8_t*bytes;
	size_t size;
	size_t at;
};

static int gif_read(GifFileType*gif,GifByteType*out,int count){
	gif_source*source=(gif_source*)gif->UserData;
	if(count<0||(size_t)count>source->size-source->at)return 0;
	memcpy(out,source->bytes+source->at,(size_t)count);
	source->at+=(size_t)count;
	return count;
}

static unsigned gif_le16(const uint8_t*bytes){
	return (unsigned)bytes[0]|(unsigned)bytes[1]<<8;
}

static int gif_probe(const image_input*input,const char*mime,const char*extension){
	(void)mime,(void)extension;
	return input->size>=6&&(!memcmp(input->bytes,"GIF87a",6)||
		!memcmp(input->bytes,"GIF89a",6))?100:0;
}

static int gif_subblocks(const uint8_t*bytes,size_t size,size_t*at){
	while(*at<size){
		unsigned length=bytes[(*at)++];
		if(!length)return 0;
		if(length>size-*at)return EINVAL;
		*at+=length;
	}
	return EINVAL;
}

/* Bound frame storage before giflib slurps raster data for every frame. */
static int gif_scan(const image_input*input,const image_limits*limits,
	unsigned*width,unsigned*height,uint32_t*frame_count){
	const uint8_t*bytes=input->bytes;
	size_t size=input->size,at=13;
	uint32_t frames=0;
	if(size<13||(memcmp(bytes,"GIF87a",6)&&memcmp(bytes,"GIF89a",6)))return EINVAL;
	*width=gif_le16(bytes+6);
	*height=gif_le16(bytes+8);
	if(!*width||!*height||*width>limits->max_width||*height>limits->max_height||
		(uint64_t)*width**height>limits->max_pixels)return EFBIG;
	unsigned flags=bytes[10];
	if(flags&0x80){
		size_t table=3U<<((flags&7)+1);
		if(table>size-at)return EINVAL;
		at+=table;
	}
	bool trailer=false;
	while(at<size){
		unsigned marker=bytes[at++];
		if(marker==0x3b){
			trailer=true;
			break;
		}
		if(marker==0x21){
			if(at>=size)return EINVAL;
			at++;
			int error=gif_subblocks(bytes,size,&at);
			if(error)return error;
			continue;
		}
		if(marker!=0x2c||at+9>size)return EINVAL;
		unsigned left=gif_le16(bytes+at),top=gif_le16(bytes+at+2);
		unsigned frame_width=gif_le16(bytes+at+4);
		unsigned frame_height=gif_le16(bytes+at+6);
		unsigned descriptor_flags=bytes[at+8];
		at+=9;
		if(!frame_width||!frame_height||left>=*width||top>=*height||
			frame_width>*width-left||frame_height>*height-top)return EINVAL;
		if(++frames>limits->max_frames)return EFBIG;
		if(descriptor_flags&0x80){
			size_t table=3U<<((descriptor_flags&7)+1);
			if(table>size-at)return EINVAL;
			at+=table;
		}
		if(at>=size||!bytes[at]||bytes[at]>8)return EINVAL;
		at++;
		int error=gif_subblocks(bytes,size,&at);
		if(error)return error;
	}
	if(!trailer||!frames)return EINVAL;
	*frame_count=frames;
	return 0;
}

static GifFileType*gif_open(const image_input*input,gif_source*source,int*error){
	source->bytes=input->bytes;
	source->size=input->size;
	source->at=0;
	GifFileType*gif=DGifOpen(source,gif_read,error);
	if(!gif)return NULL;
	gif->UserData=source;
	return gif;
}

static uint32_t gif_extensions_loops(const ExtensionBlock*blocks,int count){
	for(int index=0;index+1<count;index++){
		const ExtensionBlock*app=&blocks[index];
		if(app->Function!=APPLICATION_EXT_FUNC_CODE||app->ByteCount<11||
			(memcmp(app->Bytes,"NETSCAPE2.0",11)&&
			memcmp(app->Bytes,"ANIMEXTS1.0",11)))
			continue;
		const ExtensionBlock*data=&blocks[index+1];
		if(data->Function!=CONTINUE_EXT_FUNC_CODE||data->ByteCount<3||data->Bytes[0]!=1)
			continue;
		unsigned value=gif_le16(data->Bytes+1);
		return value?value+1U:0;
	}
	return 1;
}

static uint32_t gif_loop_count(GifFileType*gif){
	uint32_t loops=gif_extensions_loops(gif->ExtensionBlocks,gif->ExtensionBlockCount);
	for(int image=0;image<gif->ImageCount;image++){
		uint32_t found=gif_extensions_loops(gif->SavedImages[image].ExtensionBlocks,
			gif->SavedImages[image].ExtensionBlockCount);
		if(found!=1)loops=found;
	}
	return loops;
}

static uint32_t gif_delay(const GraphicsControlBlock*gcb){
	return image_delay_ms((uint32_t)gcb->DelayTime*10U);
}

static int gif_info(
	const image_input*input,const image_limits*limits,inspected_image*out
){
	gif_source source;
	unsigned width=0,height=0;
	uint32_t frames=0;
	int error=gif_scan(input,limits,&width,&height,&frames);
	if(error)return error;
	uint64_t frame_bytes=(uint64_t)width*height*4U;
	if(frame_bytes*frames>limits->max_bytes||frame_bytes*frames>IMAGE_OUTPUT_LIMIT)
		return EFBIG;
	int gif_error=0;
	GifFileType*gif=gif_open(input,&source,&gif_error);
	if(!gif)return gif_error==D_GIF_ERR_NOT_ENOUGH_MEM?ENOMEM:EINVAL;
	if(DGifSlurp(gif)!=GIF_OK){
		error=gif->Error==D_GIF_ERR_NOT_ENOUGH_MEM?ENOMEM:EINVAL;
		DGifCloseFile(gif,NULL);
		return error;
	}
	if(gif->SWidth!=width||gif->SHeight!=height||
		gif->ImageCount!=(int)frames||!gif->ImageCount){
		error=EINVAL;
		goto out;
	}
	if((uint32_t)gif->ImageCount>limits->max_frames){
		error=EFBIG;
		goto out;
	}
	inspected_image image={
		.width=width,
		.height=height,
		.channels=4,
		.depth=32,
		.frame_count=(uint32_t)gif->ImageCount,
	};
	uint64_t duration=0;
	for(int index=0;index<gif->ImageCount;index++){
		GraphicsControlBlock gcb;
		(void)DGifSavedExtensionToGCB(gif,index,&gcb);
		if(gcb.TransparentColor!=NO_TRANSPARENT_COLOR)image.alpha=true;
		if(image.frame_count>1){
			duration+=gif_delay(&gcb);
		}
	}
	image.animated=image.frame_count>1;
	if(image.animated){
		image.loop_count=gif_loop_count(gif);
		image.duration_ms=duration;
		if(image.loop_count>limits->max_loops||duration>limits->max_duration_ms){
			error=EFBIG;
			goto out;
		}
	}
	*out=image;
	error=0;
out:
	DGifCloseFile(gif,NULL);
	return error;
}

static void gif_dispose(uint8_t*work,unsigned width,unsigned height,const SavedImage*image,
	const GraphicsControlBlock*gcb,const uint8_t*saved){
	size_t stride=(size_t)width*4U;
	unsigned left=image->ImageDesc.Left,top=image->ImageDesc.Top;
	unsigned frame_width=image->ImageDesc.Width,frame_height=image->ImageDesc.Height;
	if(gcb->DisposalMode==DISPOSE_PREVIOUS){
		memcpy(work,saved,stride*height);
		return;
	}
	if(gcb->DisposalMode!=DISPOSE_BACKGROUND)return;
	for(unsigned row=0;row<frame_height;row++)
		memset(work+(size_t)(top+row)*stride+(size_t)left*4U,0,(size_t)frame_width*4U);
}

static int gif_decode(
	const image_input*input,const image_limits*limits,bool animate,image_output*output
){
	inspected_image info={0};
	gif_source source;
	uint8_t*work=NULL,*saved=NULL,*canvas=NULL;
	bool begun=false;
	int error=gif_info(input,limits,&info);
	if(error)return -error;
	int gif_error=0;
	GifFileType*gif=gif_open(input,&source,&gif_error);
	if(!gif)return -(gif_error==D_GIF_ERR_NOT_ENOUGH_MEM?ENOMEM:EINVAL);
	if(DGifSlurp(gif)!=GIF_OK){
		error=-(gif->Error==D_GIF_ERR_NOT_ENOUGH_MEM?ENOMEM:EINVAL);
		goto out;
	}
	if((uint32_t)gif->ImageCount!=info.frame_count){
		error=-EINVAL;
		goto out;
	}
	size_t stride=(size_t)info.width*4U;
	size_t frame_bytes=stride*info.height;
	work=calloc(1,frame_bytes);
	saved=malloc(frame_bytes);
	if(!work||!saved){
		error=-ENOMEM;
		goto out;
	}
	error=output->begin(output->opaque,&info,&canvas);
	if(error<0||!canvas)goto out;
	begun=true;
	unsigned frames=animate?info.frame_count:1U;
	for(unsigned index=0;index<frames;index++){
		SavedImage*image=&gif->SavedImages[index];
		GraphicsControlBlock gcb;
		(void)DGifSavedExtensionToGCB(gif,index,&gcb);
		unsigned left=image->ImageDesc.Left,top=image->ImageDesc.Top;
		unsigned image_width=image->ImageDesc.Width,image_height=image->ImageDesc.Height;
		if(left>info.width||top>info.height||image_width>info.width-left||
			image_height>info.height-top||!image->RasterBits)goto invalid;
		ColorMapObject*colors=image->ImageDesc.ColorMap?image->ImageDesc.ColorMap:gif->SColorMap;
		if(!colors||!colors->Colors)goto invalid;
		if(gcb.DisposalMode==DISPOSE_PREVIOUS)memcpy(saved,work,frame_bytes);
		for(unsigned row=0;row<image_height;row++)for(unsigned column=0;column<image_width;column++){
			unsigned pixel=(unsigned)image->RasterBits[(size_t)row*image_width+column];
			if((int)pixel==gcb.TransparentColor)continue;
			if(pixel>=colors->ColorCount)goto invalid;
			GifColorType color=colors->Colors[pixel];
			uint8_t*destination=work+((size_t)(top+row)*info.width+left+column)*4U;
			destination[0]=color.Red;
			destination[1]=color.Green;
			destination[2]=color.Blue;
			destination[3]=255;
		}
		uint32_t delay=animate?gif_delay(&gcb):0;
		uint8_t*destination=canvas+(size_t)index*frame_bytes;
		memcpy(destination,work,frame_bytes);
		error=output->frame(output->opaque,destination,delay);
		if(error<0)goto out;
		gif_dispose(work,info.width,info.height,image,&gcb,saved);
	}
	error=output->commit(output->opaque);
	if(error<0)goto out;
	free(work);
	free(saved);
	DGifCloseFile(gif,NULL);
	return 0;
invalid:
	error=-EINVAL;
out:
	free(work);
	free(saved);
	if(begun)output->abort(output->opaque);
	DGifCloseFile(gif,NULL);
	return error<0?error:-EPROTO;
}

const image_backend image_backend_gif={
	.struct_size=sizeof(image_backend),
	.abi_major=IMAGE_PLUGIN_ABI_MAJOR,
	.abi_minor=IMAGE_PLUGIN_ABI_MINOR,
	.name="gif",
	.mime="image/gif",
	.extensions="gif",
	.probe=gif_probe,
	.info=gif_info,
	.decode=gif_decode,
};

__attribute__((constructor)) static void image_gif_register(void){
	(void)image_backend_register(&image_backend_gif);
}
