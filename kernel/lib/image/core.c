/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<image-decode.h>
#include<image-plugin.h>
#include<errno.h>
#include<limits.h>
#include<stddef.h>
#include<stdlib.h>
#include<string.h>

#define IMAGE_BACKEND_LIMIT 16U
#define IMAGE_PLUGIN_BACKEND_LIMIT 32U
#define IMAGE_LEGACY_INPUT_LIMIT (32U*1024U*1024U)
#define IMAGE_LEGACY_PIXEL_LIMIT (4U*1024U*1024U)

typedef struct backend_output backend_output;

struct backend_output{
	const image_limits*limits;
	inspected_image info;
	decoded_animation animation;
	uint32_t expected;
	uint32_t frames;
	uint64_t duration;
	size_t frame_bytes;
	uint8_t*canvas;
	bool animate;
	bool begun;
	bool committed;
	bool aborted;
	int error;
};

static const image_backend*backends[IMAGE_BACKEND_LIMIT];
static size_t backend_count;
static int backend_state;
static int backend_lock;

#define BACKEND_IDLE 0
#define BACKEND_DONE 1

static void backend_lock_acquire(void){
	while(__atomic_exchange_n(&backend_lock,1,__ATOMIC_ACQUIRE))
		while(__atomic_load_n(&backend_lock,__ATOMIC_RELAXED));
}

static void backend_lock_release(void){
	__atomic_store_n(&backend_lock,0,__ATOMIC_RELEASE);
}

image_limits image_limits_default(void){
	return(image_limits){
		.max_width=IMAGE_WIDTH_LIMIT,
		.max_height=IMAGE_HEIGHT_LIMIT,
		.max_frames=IMAGE_FRAME_LIMIT,
		.max_delay_ms=IMAGE_FRAME_DELAY_LIMIT,
		.max_loops=IMAGE_LOOP_LIMIT,
		.max_pixels=IMAGE_PIXEL_LIMIT,
		.max_bytes=IMAGE_OUTPUT_LIMIT,
		.max_duration_ms=IMAGE_DURATION_LIMIT,
		.max_input=IMAGE_INPUT_LIMIT,
	};
}

uint32_t image_delay_ms(uint32_t delay){
	return delay<IMAGE_FRAME_DELAY_MIN?IMAGE_FRAME_DELAY_MIN:delay;
}

static int backend_valid(const image_backend*backend){
	if(!backend||backend->struct_size<offsetof(image_backend,encoding)||
		backend->abi_major!=IMAGE_PLUGIN_ABI_MAJOR||
		backend->abi_minor>IMAGE_PLUGIN_ABI_MINOR||
		(backend->abi_minor&&backend->struct_size<sizeof(*backend))||
		!backend->name||!backend->name[0]||!backend->probe||
		!backend->info||!backend->decode)return EINVAL;
	return 0;
}

static int backend_add_locked(const image_backend*backend){
	int error=backend_valid(backend);
	if(error)return error;
	for(size_t index=0;index<backend_count;index++)
		if(!strcmp(backends[index]->name,backend->name))return EEXIST;
	if(backend_count==IMAGE_BACKEND_LIMIT)return E2BIG;
	backends[backend_count]=backend;
	backend_count++;
	return 0;
}

static int backend_ensure_locked(void){
	int r;
	r=__atomic_load_n(&backend_state,__ATOMIC_ACQUIRE);
	if(r==BACKEND_DONE||r<0)return r<0?-r:0;
	r=0;
#if defined(IMAGE_KERNEL)
	FOREACH_INITDATA(INITDATA_IMAGE_BACKEND,i){
		int error=backend_add_locked(i.data->value);
		if(error&&error!=EEXIST){r=error;break;}
	}
#endif
	__atomic_store_n(&backend_state,r?-r:BACKEND_DONE,__ATOMIC_RELEASE);
	return r;
}

static int backend_ensure(void){
	int error;
	backend_lock_acquire();
	error=backend_ensure_locked();
	backend_lock_release();
	return error;
}

int image_backend_register(const image_backend*backend){
	int error;
	backend_lock_acquire();
	error=backend_ensure_locked();
	if(!error)error=backend_add_locked(backend);
	backend_lock_release();
	return error;
}

#if defined(IMAGE_KERNEL)
void image_backend_test_reset(void){
	backend_lock_acquire();
	__atomic_store_n(&backend_state,BACKEND_IDLE,__ATOMIC_RELEASE);
	backend_lock_release();
}
#endif

int image_plugin_check(const image_plugin*plugin){
	if(!plugin||plugin->struct_size<sizeof(*plugin)||!plugin->name||
		!plugin->name[0]||!plugin->backends||!plugin->backend_count)return EINVAL;
	if(plugin->abi_major!=IMAGE_PLUGIN_ABI_MAJOR||
		plugin->abi_minor>IMAGE_PLUGIN_ABI_MINOR)return ENOTSUP;
	if(plugin->flags||plugin->backend_count>IMAGE_PLUGIN_BACKEND_LIMIT)return EINVAL;
	for(uint32_t index=0;index<plugin->backend_count;index++){
		int error=backend_valid(plugin->backends[index]);
		if(error)return error;
		for(uint32_t other=0;other<index;other++)
			if(!strcmp(plugin->backends[other]->name,plugin->backends[index]->name))
				return EEXIST;
	}
	return 0;
}

static bool limits_valid(const image_limits*limits){
	return limits->max_width&&limits->max_width<=IMAGE_WIDTH_LIMIT&&
		limits->max_height&&limits->max_height<=IMAGE_HEIGHT_LIMIT&&
		limits->max_frames&&limits->max_frames<=IMAGE_FRAME_LIMIT&&
		limits->max_delay_ms&&limits->max_delay_ms<=IMAGE_FRAME_DELAY_LIMIT&&
		limits->max_loops&&limits->max_loops<=IMAGE_LOOP_LIMIT&&
		limits->max_pixels&&limits->max_pixels<=IMAGE_PIXEL_LIMIT&&
		limits->max_bytes&&limits->max_bytes<=IMAGE_OUTPUT_LIMIT&&
		limits->max_duration_ms&&limits->max_duration_ms<=IMAGE_DURATION_LIMIT&&
		limits->max_input&&limits->max_input<=IMAGE_INPUT_LIMIT;
}

static int image_info_check(const inspected_image*image,const image_limits*limits){
	if(!image->width||!image->height||image->width>limits->max_width||
		image->height>limits->max_height||!image->channels||image->channels>4||
		(uint64_t)image->width*image->height>limits->max_pixels||
		!image->frame_count||image->frame_count>limits->max_frames||
		image->loop_count>limits->max_loops||
		image->duration_ms>limits->max_duration_ms)return EFBIG;
	if(!image->animated&&(image->frame_count!=1||image->loop_count||image->duration_ms))
		return EINVAL;
	if(image->animated&&image->duration_ms<(uint64_t)image->frame_count*IMAGE_FRAME_DELAY_MIN)
		return EINVAL;
	uint64_t frame_bytes=(uint64_t)image->width*image->height*4U;
	uint64_t total=frame_bytes*image->frame_count;
	if(total>limits->max_bytes||total>IMAGE_OUTPUT_LIMIT||total>UINT32_MAX)return EFBIG;
	return 0;
}

static bool info_equal(const inspected_image*a,const inspected_image*b){
	return a->width==b->width&&a->height==b->height&&a->channels==b->channels&&
		a->depth==b->depth&&a->progressive==b->progressive&&
		a->interlaced==b->interlaced&&a->animated==b->animated&&
		a->alpha==b->alpha&&a->lossless==b->lossless&&
		a->frame_count==b->frame_count&&a->loop_count==b->loop_count&&
		a->duration_ms==b->duration_ms;
}

static bool equal_nocase(const char*first,size_t first_length,const char*second,size_t second_length){
	if(first_length!=second_length)return false;
	for(size_t index=0;index<first_length;index++){
		unsigned a=(unsigned char)first[index],b=(unsigned char)second[index];
		if(a>='A'&&a<='Z')a+='a'-'A';
		if(b>='A'&&b<='Z')b+='a'-'A';
		if(a!=b)return false;
	}
	return true;
}

static bool mime_match(const char*declared,const char*mime){
	if(!declared||!mime)return false;
	size_t length=0;
	while(mime[length]&&mime[length]!=';'&&mime[length]!=' '&&mime[length]!='\t')length++;
	return (mime[length]=='\0'||mime[length]==';'||mime[length]==' '||mime[length]=='\t')&&
		equal_nocase(declared,strlen(declared),mime,length);
}

static bool extension_match(const char*declared,const char*extension){
	if(!declared||!extension)return false;
	const char*name=strrchr(declared,'/');
	name=name?name+1:declared;
	while(*name=='.')name++;
	size_t length=strlen(name);
	if(!length)return false;
	for(const char*word=extension;*word;){
		while(*word==' '||*word==',')word++;
		const char*begin=word;
		while(*word&&*word!=' '&&*word!=',')word++;
		if(equal_nocase(name,length,begin,(size_t)(word-begin)))return true;
	}
	return false;
}

static unsigned hint_score(const image_backend*backend,const char*mime,const char*extension){
	if(mime_match(backend->mime,mime))return 2;
	if(extension_match(extension,backend->extensions))return 1;
	return 0;
}

static const image_backend*backend_probe(
	const image_input*input,const char*mime,const char*extension,
	bool hints,image_encoding*encoding,unsigned*result_score
){
	if(backend_ensure())return NULL;
	const image_backend*best=NULL;
	unsigned best_score=0;
	for(size_t index=0;index<backend_count;index++){
		int score=backends[index]->probe(input,mime,extension);
		if(score<0||score>100)continue;
		if((unsigned)score>best_score){
			best=backends[index];
			best_score=(unsigned)score;
		}
	}
	if(!best&&hints)for(size_t index=0;index<backend_count;index++){
		unsigned score=hint_score(backends[index],mime,extension);
		if(score>best_score){
			best=backends[index];
			best_score=score;
		}
	}
	if(encoding&&best)*encoding=image_backend_encoding(best);
	if(result_score)*result_score=best_score;
	return best;
}

static const image_backend*backend_find(image_encoding encoding){
	if(backend_ensure())return NULL;
	for(size_t index=0;index<backend_count;index++)
		if(image_backend_encoding(backends[index])==encoding)return backends[index];
	return NULL;
}

int image_probe(
	const void*bytes,size_t size,const char*mime,const char*extension,image_probe_result*result
){
	if(!bytes||!size||!result||size>IMAGE_INPUT_LIMIT)return EINVAL;
	image_input input={bytes,size};
	image_encoding encoding=IMAGE_ENCODING_UNKNOWN;
	unsigned score=0;
	const image_backend*backend=backend_probe(&input,mime,extension,false,&encoding,&score);
	if(!backend)return ENOTSUP;
	*result=(image_probe_result){encoding,backend->name,score};
	return 0;
}

int image_inspect_auto(
	const void*bytes,size_t size,const char*mime,const char*extension,
	const image_limits*limits,inspected_image*image
){
	if(!bytes||!size||!image)return EINVAL;
	image_limits defaults=image_limits_default();
	if(!limits)limits=&defaults;
	if(!limits_valid(limits))return EINVAL;
	if(size>limits->max_input)return EFBIG;
	image_input input={bytes,size};
	const image_backend*backend=backend_probe(&input,mime,extension,true,NULL,NULL);
	if(!backend)return ENOTSUP;
	inspected_image found={0};
	int error=backend->info(&input,limits,&found);
	if(error<0)error=-error;
	if(error)return error;
	error=image_info_check(&found,limits);
	if(error)return error;
	*image=found;
	return 0;
}

static void backend_output_release(backend_output*output){
	free(output->animation.pixels);
	free(output->animation.frames);
	memzero(&output->animation,sizeof(output->animation));
	output->canvas=NULL;
}

static int backend_output_fail(backend_output*output,int error){
	output->error=error;
	return -error;
}

static int backend_begin(void*opaque,const inspected_image*info,uint8_t**canvas){
	backend_output*output=opaque;
	if(!info||output->begun||output->committed)return backend_output_fail(output,EPROTO);
	if(!info_equal(info,&output->info)||!output->info.frame_count)
		return backend_output_fail(output,EINVAL);
	output->expected=output->animate?output->info.frame_count:1U;
	if(!output->expected||output->info.frame_count<output->expected)
		return backend_output_fail(output,EINVAL);
	output->frame_bytes=(size_t)info->width*4U*info->height;
	uint64_t total=(uint64_t)output->frame_bytes*output->expected;
	if(total>output->limits->max_bytes||total>IMAGE_OUTPUT_LIMIT||
		total>UINT32_MAX||total>SIZE_MAX)
		return backend_output_fail(output,EFBIG);
	uint8_t*pixels=malloc((size_t)total);
	if(!pixels)
		return backend_output_fail(output,ENOMEM);
	image_frame*frames=calloc(output->expected,sizeof(image_frame));
	if(!frames){
		free(pixels);
		return backend_output_fail(output,ENOMEM);
	}
	output->animation=(decoded_animation){
		.pixels=pixels,
		.bytes=(size_t)total,
		.width=info->width,
		.height=info->height,
		.stride=info->width*4U,
		.frame_count=output->expected,
		.frames=frames,
	};
	output->canvas=pixels;
	if(canvas)*canvas=pixels;
	output->begun=true;
	return 0;
}

static int backend_frame(void*opaque,const uint8_t*pixels,uint32_t delay_ms){
	backend_output*output=opaque;
	if(!pixels||!output->begun||output->committed||output->aborted||
		output->frames>=output->expected)return backend_output_fail(output,EPROTO);
	if(output->animate&&output->info.animated&&delay_ms<IMAGE_FRAME_DELAY_MIN)
		return backend_output_fail(output,EINVAL);
	if(delay_ms>output->limits->max_delay_ms)return backend_output_fail(output,EFBIG);
	if(output->duration+delay_ms>output->limits->max_duration_ms)
		return backend_output_fail(output,EFBIG);
	size_t offset=output->frame_bytes*output->frames;
	if(offset>UINT32_MAX)return backend_output_fail(output,EFBIG);
	uint8_t*destination=output->canvas+offset;
	if(destination!=pixels)return backend_output_fail(output,EPROTO);
	output->animation.frames[output->frames]=(image_frame){(uint32_t)offset,delay_ms};
	output->duration+=delay_ms;
	output->frames++;
	return 0;
}

static int backend_commit(void*opaque){
	backend_output*output=opaque;
	if(!output->begun||output->committed||output->aborted||
		output->frames!=output->expected)return backend_output_fail(output,EPROTO);
	if(output->animate&&output->duration!=output->info.duration_ms)
		return backend_output_fail(output,EPROTO);
	output->animation.loop_count=output->animate?output->info.loop_count:0;
	output->animation.duration_ms=output->animate?output->duration:0;
	output->committed=true;
	return 0;
}

static void backend_abort(void*opaque){
	backend_output*output=opaque;
	output->aborted=true;
	output->committed=false;
	backend_output_release(output);
}

static int backend_decode(
	const image_backend*backend,const void*bytes,size_t size,
	const image_limits*limits,bool animate,decoded_animation*animation
){
	image_input input={bytes,size};
	backend_output output={
		.limits=limits,
		.animate=animate,
	};
	int error=backend->info(&input,limits,&output.info);
	if(error<0)error=-error;
	if(error)return error;
	error=image_info_check(&output.info,limits);
	if(error)return error;
	image_output callbacks={
		.opaque=&output,
		.begin=backend_begin,
		.frame=backend_frame,
		.commit=backend_commit,
		.abort=backend_abort,
	};
	int result=backend->decode(&input,limits,animate,&callbacks);
	if(output.error){
		if(output.begun&&!output.aborted)backend_output_release(&output);
		return output.error;
	}
	if(result<0){
		if(output.begun&&!output.aborted)backend_output_release(&output);
		return -result;
	}
	if(result||!output.committed||!output.begun){
		if(output.begun&&!output.aborted)backend_output_release(&output);
		return EPROTO;
	}
	*animation=output.animation;
	return 0;
}

int image_decode_auto(
	const void*bytes,size_t size,const char*mime,const char*extension,bool animate,
	const image_limits*limits,decoded_animation*animation
){
	if(!bytes||!size||!animation)return EINVAL;
	image_limits defaults=image_limits_default();
	if(!limits)limits=&defaults;
	if(!limits_valid(limits))return EINVAL;
	if(size>limits->max_input)return EFBIG;
	image_input input={bytes,size};
	const image_backend*backend=backend_probe(&input,mime,extension,true,NULL,NULL);
	if(!backend)return ENOTSUP;
	decoded_animation decoded={0};
	int error=backend_decode(backend,bytes,size,limits,animate,&decoded);
	if(error)return error;
	*animation=decoded;
	return 0;
}

void image_decode_release(decoded_image*image){
	if(!image)return;
	free(image->pixels);
	memzero(image,sizeof(*image));
}

void image_decode_animation_release(decoded_animation*image){
	if(!image)return;
	free(image->frames);
	free(image->pixels);
	memzero(image,sizeof(*image));
}

static image_limits legacy_limits(size_t pixel_limit){
	image_limits limits=image_limits_default();
	limits.max_width=UINT16_MAX;
	limits.max_height=UINT16_MAX;
	limits.max_pixels=pixel_limit;
	limits.max_bytes=IMAGE_OUTPUT_LIMIT;
	limits.max_input=IMAGE_LEGACY_INPUT_LIMIT;
	return limits;
}

static int legacy_error(int error){
	return error==EFBIG?EINVAL:error;
}

int image_decode(
	const void*bytes,size_t size,image_encoding encoding,size_t pixel_limit,decoded_image*image
){
	if(!bytes||!size||size>IMAGE_LEGACY_INPUT_LIMIT||!image||!pixel_limit||
		pixel_limit>IMAGE_LEGACY_PIXEL_LIMIT)return EINVAL;
	const image_backend*backend=backend_find(encoding);
	if(!backend)return ENOTSUP;
	image_limits limits=legacy_limits(pixel_limit);
	decoded_animation decoded={0};
	int error=backend_decode(backend,bytes,size,&limits,false,&decoded);
	if(error)return legacy_error(error);
	*image=(decoded_image){decoded.pixels,decoded.width,decoded.height};
	free(decoded.frames);
	memzero(&decoded,sizeof(decoded));
	return 0;
}

int image_inspect(
	const void*bytes,size_t size,image_encoding encoding,size_t pixel_limit,inspected_image*out
){
	if(!bytes||!size||size>IMAGE_LEGACY_INPUT_LIMIT||!out||!pixel_limit||
		pixel_limit>IMAGE_LEGACY_PIXEL_LIMIT)return EINVAL;
	const image_backend*backend=backend_find(encoding);
	if(!backend)return ENOTSUP;
	image_limits limits=legacy_limits(pixel_limit);
	image_input input={bytes,size};
	inspected_image image={0};
	int error=backend->info(&input,&limits,&image);
	if(error<0)error=-error;
	if(!error)error=image_info_check(&image,&limits);
	if(error)return legacy_error(error);
	*out=image;
	return 0;
}
