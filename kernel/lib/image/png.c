/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<image-decode.h>
#include<image-plugin.h>
#include<errno.h>
#include<stdint.h>
#include<stdlib.h>
#include<string.h>

#ifdef IMAGE_KERNEL
#include<limits.h>
#include<lodepng.h>

typedef enum png_error{
	PNG_ALLOCATION_FAILURE=83,
}png_error;

static bool png_dimensions(unsigned width,unsigned height,uint64_t limit){
	return width&&height&&width<=UINT16_MAX&&height<=UINT16_MAX&&
		(uint64_t)width*height<=limit;
}

static int png_decode_image(
	const void*bytes,size_t size,uint64_t limit,decoded_image*image
){
	LodePNGState state;
	lodepng_state_init(&state);
	unsigned width=0,height=0;
	unsigned error=lodepng_inspect(&width,&height,&state,bytes,size);
	if(!error&&!png_dimensions(width,height,limit)){
		lodepng_state_cleanup(&state);
		return EINVAL;
	}
	uint8_t*pixels=NULL;
	if(!error){
		/* Raw PNG scanlines can contain 16-bit RGBA plus Adam7 overhead. */
		state.decoder.zlibsettings.max_output_size=
			(size_t)width*height*8+(size_t)height*8+1024;
		error=lodepng_decode(&pixels,&width,&height,&state,bytes,size);
	}
	lodepng_state_cleanup(&state);
	if(error){
		free(pixels);
		return error==PNG_ALLOCATION_FAILURE?ENOMEM:EINVAL;
	}
	if(!png_dimensions(width,height,limit)){
		free(pixels);
		return EINVAL;
	}
	*image=(decoded_image){pixels,width,height};
	return 0;
}

static int png_probe(const image_input*input,const char*mime,const char*extension){
	static const uint8_t signature[]={0x89,'P','N','G','\r','\n',0x1a,'\n'};
	(void)mime,(void)extension;
	return input->size>=sizeof(signature)&&
		!memcmp(input->bytes,signature,sizeof(signature))?100:0;
}

static int png_backend_info(
	const image_input*input,const image_limits*limits,inspected_image*out
){
	LodePNGState state;
	inspected_image image={0};
	lodepng_state_init(&state);
	unsigned error=lodepng_inspect(
		&image.width,&image.height,&state,input->bytes,input->size
	);
	if(!error){
		image.channels=lodepng_get_channels(&state.info_png.color);
		image.depth=lodepng_get_bpp(&state.info_png.color);
		image.interlaced=state.info_png.interlace_method!=0;
		image.alpha=lodepng_can_have_alpha(&state.info_png.color)!=0;
		image.frame_count=1;
	}
	lodepng_state_cleanup(&state);
	if(error)return error==PNG_ALLOCATION_FAILURE?ENOMEM:EINVAL;
	if(!png_dimensions(image.width,image.height,limits->max_pixels))return EINVAL;
	*out=image;
	return 0;
}

static int png_decode(
	const image_input*input,const image_limits*limits,bool animate,image_output*output
){
	inspected_image info={0};
	decoded_image image={0};
	uint8_t*canvas=NULL;
	(void)animate;
	int error=png_backend_info(input,limits,&info);
	if(error)return -error;
	error=png_decode_image(input->bytes,input->size,limits->max_pixels,&image);
	if(error)return -error;
	error=output->begin(output->opaque,&info,&canvas);
	if(error<0||!canvas)goto abort;
	memcpy(canvas,image.pixels,(size_t)info.width*4U*info.height);
	error=output->frame(output->opaque,canvas,0);
	if(error<0)goto abort;
	error=output->commit(output->opaque);
	if(error<0)goto abort;
	free(image.pixels);
	return 0;
abort:
	output->abort(output->opaque);
	free(image.pixels);
	return error<0?error:-EPROTO;
}

#else
#include<setjmp.h>
#include<png.h>

typedef struct png_source{
	const uint8_t*bytes;
	size_t size;
	size_t at;
}png_source;

typedef struct png_reader{
	png_structp png;
	png_infop info;
	png_source source;
}png_reader;

typedef struct png_decode_context{
	png_reader reader;
	png_bytep*rows;
	bool begun;
}png_decode_context;

static void png_read_data(png_structp png,png_bytep out,png_size_t count){
	png_source*source=png_get_io_ptr(png);
	if(count>source->size-source->at)png_error(png,"truncated PNG");
	memcpy(out,source->bytes+source->at,count);
	source->at+=count;
}

static int png_reader_open(png_reader*reader,const image_input*input){
	reader->source=(png_source){input->bytes,input->size,0};
	reader->png=png_create_read_struct(PNG_LIBPNG_VER_STRING,NULL,NULL,NULL);
	if(!reader->png)return ENOMEM;
	reader->info=png_create_info_struct(reader->png);
	if(!reader->info){
		png_destroy_read_struct(&reader->png,NULL,NULL);
		return ENOMEM;
	}
	return 0;
}

static void png_reader_close(png_reader*reader){
	if(reader->png)png_destroy_read_struct(&reader->png,&reader->info,NULL);
	reader->png=NULL;
	reader->info=NULL;
}

static int png_probe(const image_input*input,const char*mime,const char*extension){
	static const uint8_t signature[]={0x89,'P','N','G','\r','\n',0x1a,'\n'};
	(void)mime,(void)extension;
	return input->size>=sizeof(signature)&&!memcmp(input->bytes,signature,sizeof(signature))?100:0;
}

static int png_backend_info(
	const image_input*input,const image_limits*limits,inspected_image*out
){
	png_reader reader={0};
	inspected_image image={0};
	int error=png_reader_open(&reader,input);
	if(error)return error;
	if(setjmp(png_jmpbuf(reader.png))){
		png_reader_close(&reader);
		return EINVAL;
	}
	png_set_read_fn(reader.png,&reader.source,png_read_data);
	png_set_user_limits(reader.png,limits->max_width,limits->max_height);
	png_read_info(reader.png,reader.info);
	png_uint_32 width=0,height=0;
	int depth=0,color=0,interlace=0,compression=0,filter=0;
	if(!png_get_IHDR(reader.png,reader.info,&width,&height,&depth,&color,
		&interlace,&compression,&filter))goto invalid;
	image.width=width;
	image.height=height;
	image.channels=png_get_channels(reader.png,reader.info);
	image.depth=(unsigned)depth*image.channels;
	image.interlaced=interlace!=PNG_INTERLACE_NONE;
	image.alpha=(color&PNG_COLOR_MASK_ALPHA)||
		png_get_valid(reader.png,reader.info,PNG_INFO_tRNS);
	image.lossless=true;
	image.frame_count=1;
	if(!image.width||!image.height||image.width>limits->max_width||
		image.height>limits->max_height||
		(uint64_t)image.width*image.height>limits->max_pixels)goto too_big;
	png_reader_close(&reader);
	*out=image;
	return 0;
too_big:
	error=EFBIG;
	goto out;
invalid:
	error=EINVAL;
out:
	png_reader_close(&reader);
	return error;
}

static int png_decode(
	const image_input*input,const image_limits*limits,bool animate,image_output*output
){
	inspected_image info={0};
	uint8_t*canvas=NULL;
	(void)animate;
	int error=png_backend_info(input,limits,&info);
	if(error)return -error;
	png_decode_context*context=calloc(1,sizeof(*context));
	if(!context)return -ENOMEM;
	error=png_reader_open(&context->reader,input);
	if(error)goto out;
	if(setjmp(png_jmpbuf(context->reader.png))){
		error=-EINVAL;
		goto out;
	}
	png_set_read_fn(context->reader.png,&context->reader.source,png_read_data);
	png_set_user_limits(context->reader.png,limits->max_width,limits->max_height);
	png_read_info(context->reader.png,context->reader.info);
	png_uint_32 width=0,height=0;
	int color=0,depth=0,interlace=0;
	png_get_IHDR(context->reader.png,context->reader.info,&width,&height,
		&depth,&color,&interlace,NULL,NULL);
	if(width!=info.width||height!=info.height)goto invalid;
	if(depth==16)png_set_strip_16(context->reader.png);
	png_set_expand(context->reader.png);
	png_set_gray_to_rgb(context->reader.png);
	if(!(color&PNG_COLOR_MASK_ALPHA)&&
		!png_get_valid(context->reader.png,context->reader.info,PNG_INFO_tRNS))
		png_set_add_alpha(context->reader.png,0xff,PNG_FILLER_AFTER);
	(void)png_set_interlace_handling(context->reader.png);
	png_read_update_info(context->reader.png,context->reader.info);
	if(png_get_rowbytes(context->reader.png,context->reader.info)!=
		(size_t)info.width*4U)
		goto invalid;
	error=output->begin(output->opaque,&info,&canvas);
	if(error<0||!canvas){
		error=error<0?error:-EPROTO;
		goto out;
	}
	context->begun=true;
	context->rows=malloc((size_t)info.height*sizeof(*context->rows));
	if(!context->rows){
		error=-ENOMEM;
		goto out;
	}
	for(unsigned row=0;row<info.height;row++)
		context->rows[row]=canvas+(size_t)row*info.width*4U;
	png_read_image(context->reader.png,context->rows);
	png_read_end(context->reader.png,NULL);
	error=output->frame(output->opaque,canvas,0);
	if(error<0)goto out;
	error=output->commit(output->opaque);
	if(error<0)goto out;
	error=0;
	goto out;
invalid:
	error=-EINVAL;
out:
	free(context->rows);
	png_reader_close(&context->reader);
	if(context->begun&&error<0)output->abort(output->opaque);
	free(context);
	return error;
}
#endif

const image_backend image_backend_png={
	.struct_size=sizeof(image_backend),
	.abi_major=IMAGE_PLUGIN_ABI_MAJOR,
	.abi_minor=IMAGE_PLUGIN_ABI_MINOR,
	.encoding=IMAGE_ENCODING_PNG,
	.name="png",
	.mime="image/png",
	.extensions="png",
	.probe=png_probe,
	.info=png_backend_info,
	.decode=png_decode,
};

REGISTER_IMAGE_BACKEND(image_backend_png);
