/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<gui/image.h>
#include<errno.h>
#include<fcntl.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<time.h>
#include<unistd.h>
#include<sys/stat.h>
#include"nanosvg.h"
#include"nanosvgrast.h"
#include"image-raster.h"

#define GUI_IMAGE_CACHE_ENTRIES 48U
#define GUI_IMAGE_CACHE_IDLE_MS 5000U
#define GUI_IMAGE_FILE_MAX (32U*1024U*1024U)

static gui_image*gui_image_cache[GUI_IMAGE_CACHE_ENTRIES];
static unsigned long gui_image_hits,gui_image_misses,gui_image_failures;

static uint64_t gui_image_now_ms(void){
	struct timespec now;
	if(clock_gettime(CLOCK_MONOTONIC,&now)<0)return 0;
	return (uint64_t)now.tv_sec*1000U+(uint64_t)(now.tv_nsec/1000000);
}

void gui_image_destroy(gui_image*image){
	if(!image)return;
	free(image->pixels);
	image->pixels=NULL;
	image->size=0;
	image->width=image->height=0;
	image->stride=0;
}

void gui_image_animation_destroy(gui_image_animation*image){
	if(!image)return;
	free(image->frames);
	free(image->pixels);
	memset(image,0,sizeof(*image));
}

static int gui_image_animation_static(gui_image*decoded,gui_image_animation*image){
	image_frame*frames=calloc(1,sizeof(*frames));
	if(!frames)return -1;
	*image=(gui_image_animation){
		.width=decoded->width,
		.height=decoded->height,
		.stride=decoded->stride,
		.pixels=decoded->pixels,
		.size=decoded->size,
		.frame_count=1,
		.frames=frames,
	};
	decoded->pixels=NULL;
	decoded->size=0;
	return 0;
}

/*
 * NanoSVG rasterises straight into RGBA bytes; the toolkit and LVGL both read
 * ARGB8888 words, so the red and blue channels are swapped in place.
 */
static void gui_image_rgba_to_argb(uint8_t*pixels,size_t count){
	for(size_t index=0;index<count;index++){
		uint8_t*pixel=pixels+index*4U;
		uint8_t red=pixel[0];
		pixel[0]=pixel[2];
		pixel[2]=red;
	}
}

static int gui_image_decode_svg(
	const void*data,size_t length,uint32_t size,gui_image*image
){
	NSVGimage*parsed=NULL;
	NSVGrasterizer*raster=NULL;
	char*text=NULL;
	float scale;
	uint32_t width,height;
	int result=-1;
	if(!size)size=24U;
	if(size>GUI_IMAGE_MAX_SIZE)size=GUI_IMAGE_MAX_SIZE;
	/* nsvgParse edits the buffer it is given, so it gets a copy. */
	if(!(text=malloc(length+1U))){errno=ENOMEM;return -1;}
	memcpy(text,data,length);
	text[length]='\0';
	if(!(parsed=nsvgParse(text,"px",96.0f))){errno=EINVAL;goto out;}
	if(!(parsed->width>0.0f)||!(parsed->height>0.0f)){errno=EINVAL;goto out;}
	scale=(float)size/(parsed->width>parsed->height?parsed->width:parsed->height);
	width=(uint32_t)(parsed->width*scale+0.5f);
	height=(uint32_t)(parsed->height*scale+0.5f);
	if(!width)width=1;
	if(!height)height=1;
	if(!(raster=nsvgCreateRasterizer())){errno=ENOMEM;goto out;}
	image->width=width;
	image->height=height;
	image->stride=(size_t)width*4U;
	image->size=image->stride*height;
	if(!(image->pixels=calloc(1,image->size))){errno=ENOMEM;goto out;}
	nsvgRasterize(
		raster,parsed,0.0f,0.0f,scale,(unsigned char*)image->pixels,
		(int)width,(int)height,(int)image->stride
	);
	gui_image_rgba_to_argb((uint8_t*)image->pixels,(size_t)width*height);
	result=0;
out:
	if(raster)nsvgDeleteRasterizer(raster);
	if(parsed)nsvgDelete(parsed);
	free(text);
	if(result<0)gui_image_destroy(image);
	return result;
}

int gui_image_decode(
	const void*data,size_t length,const char*type,uint32_t size,gui_image*image
){
	if(!data||!length||!image){errno=EINVAL;return -1;}
	memset(image,0,sizeof(*image));
	if(type&&!strcasecmp(type,"svg"))
		return gui_image_decode_svg(data,length,size,image);
	/* Raster formats are recognised by their content, whatever the name says. */
	return gui_image_decode_raster(data,length,size,image);
}

int gui_image_animation_decode(
	const void*data,size_t length,const char*type,uint32_t size,bool animate,
	gui_image_animation*image
){
	gui_image decoded={0};
	if(!data||!length||!image){errno=EINVAL;return -1;}
	memset(image,0,sizeof(*image));
	if(type&&!strcasecmp(type,"svg")){
		if(gui_image_decode_svg(data,length,size,&decoded)<0)return -1;
		if(gui_image_animation_static(&decoded,image)<0){
			gui_image_destroy(&decoded);
			errno=ENOMEM;
			return -1;
		}
		gui_image_destroy(&decoded);
		return 0;
	}
	return gui_image_decode_raster_animation(data,length,size,animate,image);
}

static int gui_image_read_file(const char*path,void**data,size_t*length){
	struct stat info;
	uint8_t*buffer;
	size_t total=0;
	int fd;
	if((fd=open(path,O_RDONLY|O_CLOEXEC))<0)return -1;
	if(fstat(fd,&info)<0||info.st_size<=0||
		(size_t)info.st_size>GUI_IMAGE_FILE_MAX){
		if(errno==0)errno=EINVAL;
		close(fd);
		return -1;
	}
	if(!(buffer=malloc((size_t)info.st_size))){
		close(fd);
		errno=ENOMEM;
		return -1;
	}
	while(total<(size_t)info.st_size){
		ssize_t got=read(fd,buffer+total,(size_t)info.st_size-total);
		if(got<0&&errno==EINTR)continue;
		if(got<=0)break;
		total+=(size_t)got;
	}
	close(fd);
	if(total!=(size_t)info.st_size){
		free(buffer);
		errno=EIO;
		return -1;
	}
	*data=buffer;
	*length=total;
	return 0;
}

int gui_image_load(const char*path,uint32_t size,gui_image*image){
	const char*type;
	void*data=NULL;
	size_t length=0;
	int result;
	if(!path||!image){errno=EINVAL;return -1;}
	/* Without an extension the content decides; raster formats carry magic bytes. */
	if((type=strrchr(path,'.'))&&!strchr(type,'/'))type++;
	else type=NULL;
	if(gui_image_read_file(path,&data,&length)<0)return -1;
	result=gui_image_decode(data,length,type,size,image);
	free(data);
	return result;
}

int gui_image_animation_load(
	const char*path,uint32_t size,bool animate,gui_image_animation*image
){
	const char*type;
	void*data=NULL;
	size_t length=0;
	int result;
	if(!path||!image){errno=EINVAL;return -1;}
	if((type=strrchr(path,'.'))&&!strchr(type,'/'))type++;
	else type=NULL;
	if(gui_image_read_file(path,&data,&length)<0)return -1;
	result=gui_image_animation_decode(data,length,type,size,animate,image);
	free(data);
	return result;
}

static void gui_image_key(char*key,size_t length,const char*path,uint32_t size){
	(void)snprintf(key,length,"%u@%s",size,path);
}

static void gui_image_free_entry(size_t index){
	gui_image*image=gui_image_cache[index];
	if(!image)return;
	gui_image_cache[index]=NULL;
	gui_image_destroy(image);
	free(image);
}

int gui_image_cache_gc(void){
	uint64_t now=gui_image_now_ms();
	int freed=0;
	for(size_t index=0;index<GUI_IMAGE_CACHE_ENTRIES;index++){
		gui_image*image=gui_image_cache[index];
		if(!image||image->references)continue;
		if(now-image->used_ms<GUI_IMAGE_CACHE_IDLE_MS)continue;
		gui_image_free_entry(index);
		freed++;
	}
	return freed;
}

void gui_image_cache_clear(void){
	for(size_t index=0;index<GUI_IMAGE_CACHE_ENTRIES;index++){
		gui_image*image=gui_image_cache[index];
		if(!image||image->references)continue;
		gui_image_free_entry(index);
	}
}

/* The oldest unreferenced entry makes room when the cache is full. */
static size_t gui_image_reclaim(void){
	size_t victim=GUI_IMAGE_CACHE_ENTRIES;
	uint64_t oldest=UINT64_MAX;
	for(size_t index=0;index<GUI_IMAGE_CACHE_ENTRIES;index++){
		gui_image*image=gui_image_cache[index];
		if(!image)return index;
		if(image->references)continue;
		if(image->used_ms>oldest)continue;
		oldest=image->used_ms;
		victim=index;
	}
	if(victim<GUI_IMAGE_CACHE_ENTRIES)gui_image_free_entry(victim);
	return victim;
}

gui_image*gui_image_get(const char*path,uint32_t size){
	char key[GUI_IMAGE_KEY_MAX];
	gui_image*image;
	size_t slot;
	if(!path){errno=EINVAL;return NULL;}
	gui_image_key(key,sizeof(key),path,size);
	for(size_t index=0;index<GUI_IMAGE_CACHE_ENTRIES;index++){
		image=gui_image_cache[index];
		if(!image||strcmp(image->key,key))continue;
		image->references++;
		image->used_ms=gui_image_now_ms();
		gui_image_hits++;
		return image;
	}
	if(!(image=calloc(1,sizeof(*image)))){errno=ENOMEM;return NULL;}
	if(gui_image_load(path,size,image)<0){
		int saved=errno;
		free(image);
		gui_image_failures++;
		errno=saved;
		return NULL;
	}
	strlcpy(image->key,key,sizeof(image->key));
	image->references=1;
	image->used_ms=gui_image_now_ms();
	gui_image_misses++;
	if((slot=gui_image_reclaim())<GUI_IMAGE_CACHE_ENTRIES){
		gui_image_cache[slot]=image;
		image->cached=true;
	}
	return image;
}

void gui_image_put(gui_image*image){
	if(!image)return;
	if(image->references)image->references--;
	image->used_ms=gui_image_now_ms();
	if(image->cached||image->references)return;
	gui_image_destroy(image);
	free(image);
}

void gui_image_cache_stats(
	unsigned long*hits,unsigned long*misses,unsigned long*failures
){
	if(hits)*hits=gui_image_hits;
	if(misses)*misses=gui_image_misses;
	if(failures)*failures=gui_image_failures;
}

int gui_icon_path(const char*name,char*path,size_t length){
	int written;
	if(!name||!name[0]||!path||strchr(name,'/')){errno=EINVAL;return -1;}
	written=snprintf(path,length,"%s/%s.svg",GUI_ICON_THEME_ROOT,name);
	if(written<0||(size_t)written>=length){errno=ENAMETOOLONG;return -1;}
	return 0;
}

static const char*gui_icon_known_names[]={
	"terminal","file-manager","settings","system-monitor","text-editor",
	"calculator","image-viewer","bootmenu","calendar","log-viewer","touch-test",
	"screen-test","emulated-input","application",NULL,
};

const char*gui_icon_name_for_program(const char*program){
	const char*name;
	if(!program||!program[0])return "application";
	name=strrchr(program,'/');
	name=name&&name[1]?name+1:program;
	for(size_t index=0;gui_icon_known_names[index];index++)
		if(!strcmp(name,gui_icon_known_names[index]))
			return gui_icon_known_names[index];
	return "application";
}

const char*gui_icon_name_for_pid(int32_t pid,char*buffer,size_t length){
	char path[64],command[256];
	const char*name;
	ssize_t got;
	int fd;
	if(pid<=0)return "application";
	(void)snprintf(path,sizeof(path),"/proc/%d/cmdline",(int)pid);
	if((fd=open(path,O_RDONLY|O_CLOEXEC))<0)return "application";
	got=read(fd,command,sizeof(command)-1U);
	(void)close(fd);
	if(got<=0)return "application";
	command[got]='\0';
	name=gui_icon_name_for_program(command);
	if(!buffer||!length)return name;
	strlcpy(buffer,name,length);
	return buffer;
}

gui_image*gui_icon_get(const char*name,uint32_t size){
	char path[GUI_IMAGE_KEY_MAX];
	if(gui_icon_path(name,path,sizeof(path))<0)return NULL;
	return gui_image_get(path,size);
}
