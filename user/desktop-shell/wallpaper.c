/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include "wallpaper.h"
#include <gui/live-wallpaper-client.h>
#include <errno.h>
#include <fcntl.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

typedef struct wallpaper_rgb{
	uint8_t r;
	uint8_t g;
	uint8_t b;
}wallpaper_rgb;

static uint8_t *wallpaper_pixels;
static size_t wallpaper_capacity;
static lv_image_dsc_t wallpaper_dsc;
static uint32_t wallpaper_w;
static int wallpaper_cached_kind=-1;
static uint32_t wallpaper_cached_w;
static uint32_t wallpaper_cached_h;
static uint64_t wallpaper_cached_frame;
static unsigned wallpaper_render_failures;
static live_wallpaper_client wallpaper_renderer={.bus=-1};
static bool wallpaper_renderer_open;
void shell_wallpaper_release(void);

static void shell_wallpaper_drop_pixels(void){
	free(wallpaper_pixels);
	wallpaper_pixels=NULL,wallpaper_capacity=0,wallpaper_w=0;
	wallpaper_dsc=(lv_image_dsc_t){0};
	wallpaper_cached_kind=-1,wallpaper_cached_w=0,wallpaper_cached_h=0;
	wallpaper_cached_frame=0;
	wallpaper_render_failures=0;
}

int shell_wallpaper_apply_service_state(
	shell_prefs*prefs,bool image,shell_prefs_wallpaper preset
){
	if(!prefs||preset<SHELL_PREFS_WALLPAPER_AUTO||
		preset>SHELL_PREFS_WALLPAPER_LIVE){errno=EINVAL;return -1;}
	prefs->wallpaper=image?SHELL_PREFS_WALLPAPER_AUTO:preset;
	return 0;
}

bool shell_wallpaper_power_save(
	bool battery_present,bool charging,uint32_t percent
){
	return battery_present&&!charging&&percent<=20U;
}

bool shell_wallpaper_power_save_state(
	const shell_wallpaper_power_state*state
){
	if(!state)return true;
	return shell_wallpaper_power_save(
		state->battery_present,state->charging,state->percent
	)||state->thermal_throttled||!state->display_on;
}

unsigned shell_wallpaper_runtime_step(
	shell_wallpaper_runtime*runtime,uint64_t now_ms,
	const shell_wallpaper_power_state*power
){
	if(!runtime||shell_wallpaper_power_save_state(power)){
		if(runtime)runtime->next_frame_ms=0;
		return SHELL_WALLPAPER_STEP_PAUSED;
	}
	if(runtime->next_frame_ms&&now_ms<runtime->next_frame_ms)
		return SHELL_WALLPAPER_STEP_NONE;
	runtime->next_frame_ms=now_ms+SHELL_WALLPAPER_LIVE_FRAME_MS;
	return SHELL_WALLPAPER_STEP_DRAW|SHELL_WALLPAPER_STEP_PRESENT|
		SHELL_WALLPAPER_STEP_SCHEDULE;
}

void shell_wallpaper_runtime_reset(shell_wallpaper_runtime*runtime){
	if(runtime)runtime->next_frame_ms=0;
}

typedef struct shell_wallpaper_dirent{
	uint64_t inode;
	int64_t offset;
	uint16_t record_length;
	uint8_t type;
	char name[];
}shell_wallpaper_dirent;

_Static_assert(offsetof(shell_wallpaper_dirent,name)==19,
	"Linux getdents64 record layout");

static int shell_wallpaper_read_number(const char*path,long long*number);

static bool shell_wallpaper_class_any_nonzero(
	const char*root,const char*class_name,const char*prefix,
	const char*attribute,bool*found
){
	const size_t minimum=offsetof(shell_wallpaper_dirent,name)+1U;
	char directory[256];
	char*buffer;
	ssize_t length;
	int fd;
	bool active=false;
	int written;
	if(!root||!class_name||!attribute||!found)return false;
	written=snprintf(directory,sizeof(directory),"%s/class/%s",
		root,class_name);
	if(written<0||(size_t)written>=sizeof(directory))return false;
	if((fd=open(directory,O_RDONLY|O_DIRECTORY|O_CLOEXEC))<0)return false;
	buffer=malloc(2048U);
	if(!buffer){(void)close(fd);return false;}
	while((length=getdents64(fd,buffer,2048U))>0){
		for(size_t offset=0;offset+minimum<=(size_t)length;){
			shell_wallpaper_dirent*entry=(void*)(buffer+offset);
			char path[512];
			long long state;
			size_t space;
			if(entry->record_length<minimum||
				entry->record_length>(size_t)length-offset)break;
			offset+=entry->record_length;
			space=entry->record_length-
				offsetof(shell_wallpaper_dirent,name);
			if(!memchr(entry->name,'\0',space)||entry->name[0]=='.'||
				(prefix&&strncmp(entry->name,prefix,strlen(prefix))))continue;
			written=snprintf(path,sizeof(path),"%s/%s/%s",directory,
				entry->name,attribute);
			if(written<0||(size_t)written>=sizeof(path)||
				shell_wallpaper_read_number(path,&state)<0)continue;
			*found=true;
			if(state!=0)active=true;
		}
	}
	free(buffer);
	(void)close(fd);
	return active;
}

static bool shell_wallpaper_class_any_zero(
	const char*root,const char*class_name,const char*prefix,
	const char*attribute,bool*found
){
	const size_t minimum=offsetof(shell_wallpaper_dirent,name)+1U;
	char directory[256];
	char*buffer;
	ssize_t length;
	int fd;
	bool inactive=false;
	int written;
	if(!root||!class_name||!attribute||!found)return false;
	written=snprintf(directory,sizeof(directory),"%s/class/%s",root,class_name);
	if(written<0||(size_t)written>=sizeof(directory))return false;
	if((fd=open(directory,O_RDONLY|O_DIRECTORY|O_CLOEXEC))<0)return false;
	buffer=malloc(2048U);
	if(!buffer){(void)close(fd);return false;}
	while((length=getdents64(fd,buffer,2048U))>0){
		for(size_t offset=0;offset+minimum<=(size_t)length;){
			shell_wallpaper_dirent*entry=(void*)(buffer+offset);
			char path[512];
			long long state;
			size_t space;
			if(entry->record_length<minimum||entry->record_length>(size_t)length-offset)break;
			offset+=entry->record_length;
			space=entry->record_length-offsetof(shell_wallpaper_dirent,name);
			if(!memchr(entry->name,'\0',space)||entry->name[0]=='.'||
				(prefix&&strncmp(entry->name,prefix,strlen(prefix))))continue;
			written=snprintf(path,sizeof(path),"%s/%s/%s",directory,entry->name,attribute);
			if(written<0||(size_t)written>=sizeof(path)||shell_wallpaper_read_number(path,&state)<0)continue;
			*found=true;
			if(state==0)inactive=true;
		}
	}
	free(buffer);
	(void)close(fd);
	return inactive;
}

static int shell_wallpaper_read_text(
	const char*path,char*text,size_t size
){
	ssize_t length;
	int fd,saved;
	if(!path||!text||size<2){errno=EINVAL;return -1;}
	if((fd=open(path,O_RDONLY|O_CLOEXEC))<0)return -1;
	length=read(fd,text,size-1U);
	saved=errno;
	(void)close(fd);
	if(length<0){errno=saved;return -1;}
	while(length>0&&(text[length-1]=='\n'||text[length-1]=='\r'))length--;
	text[length]=0;
	return 0;
}

static int shell_wallpaper_read_number(const char*path,long long*number){
	char text[64],*end;
	if(shell_wallpaper_read_text(path,text,sizeof(text))<0)return -1;
	errno=0;
	*number=strtoll(text,&end,10);
	if(errno||end==text||*end){errno=EINVAL;return -1;}
	return 0;
}

bool shell_wallpaper_thermal_throttled(const char*root){
	bool found=false;
	if(!root)root="/sys";
	return shell_wallpaper_class_any_nonzero(
		root,"thermal","cooling_device","cur_state",&found
	);
}

bool shell_wallpaper_display_on(const char*root){
	bool found=false,off;
	if(!root)root="/sys";
	off=shell_wallpaper_class_any_nonzero(
		root,"graphics","fb","blank",&found
	);
	off|=shell_wallpaper_class_any_nonzero(
		root,"backlight",NULL,"bl_power",&found
	);
	off|=shell_wallpaper_class_any_zero(
		root,"backlight",NULL,"brightness",&found
	);
	off|=shell_wallpaper_class_any_zero(
		root,"backlight",NULL,"actual_brightness",&found
	);
	return !found||!off;
}

/* The number the display has under /kernel/display, which is not that of the window output. */
int64_t shell_wallpaper_display_id_view(ipcbus_view value,unsigned output){
	ipcbus_view outputs=ipcbus_view_get(value,"outputs");
	size_t count=ipcbus_view_type(outputs)==IPCBUS_TYPE_ARRAY?ipcbus_view_count(outputs):0;
	int64_t index,id;
	for(size_t i=0;i<count;i++){
		ipcbus_view item=ipcbus_view_at(outputs,i);
		if(ipcbus_view_int(ipcbus_view_get(item,"index"),&index)&&index==(int64_t)output&&
			ipcbus_view_int(ipcbus_view_get(item,"endpoint"),&id)&&id>0)return id;
	}
	return -1;
}

/* A display that does not tell is taken to be on. */
bool shell_wallpaper_display_power_view(ipcbus_view value){
	bool on;
	return !ipcbus_view_bool(value,&on)||on;
}

bool shell_wallpaper_display_on_bus(int bus,unsigned output){
	ipcbus_result result={.timeout_ms=50};
	char path[96];
	int64_t id;
	bool on;
	if(bus<0||ipcbus_call_method(bus,"/kernel/window","Outputs",NULL,&result)<0)return true;
	id=result.status<0?-1:shell_wallpaper_display_id_view(result.value,output);
	ipcbus_result_release(bus,&result);
	if(id<0)return true;
	snprintf(path,sizeof(path),"/kernel/display/output%lld",(long long)id);
	result=(ipcbus_result){.timeout_ms=50};
	if(ipcbus_read_property(bus,path,"Power",&result)<0)return true;
	on=result.status<0||shell_wallpaper_display_power_view(result.value);
	ipcbus_result_release(bus,&result);
	return on;
}

void shell_wallpaper_event_handle(
	int*state_watch,int*events_watch,bool*wallpaper_due,
	const ipcbus_message*message
){
	if(!message)return;
	if(message->type==IPCBUS_MSG_EVENT||message->type==IPCBUS_MSG_CHANGED||
		message->type==IPCBUS_MSG_UP||message->type==IPCBUS_MSG_LOST||
		message->type==IPCBUS_MSG_HANGUP){
		if(wallpaper_due)*wallpaper_due=true;
	}
	if(message->type==IPCBUS_MSG_HANGUP){
		if(state_watch&&*state_watch>=0)(void)ipcbus_close(*state_watch);
		if(events_watch&&*events_watch>=0)(void)ipcbus_close(*events_watch);
		if(state_watch)*state_watch=-1;
		if(events_watch)*events_watch=-1;
	}
}

static wallpaper_rgb wallpaper_lerp(
	wallpaper_rgb a,wallpaper_rgb b,uint32_t t
){
	wallpaper_rgb out;
	uint32_t u=256U-t;
	out.r=(uint8_t)((a.r*u+b.r*t)>>8);
	out.g=(uint8_t)((a.g*u+b.g*t)>>8);
	out.b=(uint8_t)((a.b*u+b.b*t)>>8);
	return out;
}

static uint32_t wallpaper_blob(
	uint32_t x,uint32_t y,uint32_t cx,uint32_t cy,uint32_t radius
){
	int64_t dx=(int64_t)x-cx;
	int64_t dy=(int64_t)y-cy;
	uint64_t distance=(uint64_t)(dx*dx+dy*dy);
	uint64_t radius_squared=(uint64_t)radius*radius;
	if(!radius||distance>=radius_squared)return 0;
	return (uint32_t)(((radius_squared-distance)<<8)/radius_squared);
}

static shell_prefs_wallpaper wallpaper_resolve(
	shell_prefs_wallpaper wallpaper,shell_prefs_theme theme
){
	if(wallpaper!=SHELL_PREFS_WALLPAPER_AUTO)return wallpaper;
	if(theme==SHELL_PREFS_THEME_LIGHT)return SHELL_PREFS_WALLPAPER_MIST;
	if(theme==SHELL_PREFS_THEME_HIGH_CONTRAST)return SHELL_PREFS_WALLPAPER_SOLID;
	/* Keep chrome readable while giving the desktop a restrained depth cue. */
	return SHELL_PREFS_WALLPAPER_AURORA;
}

static void wallpaper_palette(
	shell_prefs_wallpaper kind,wallpaper_rgb*top,wallpaper_rgb*bottom,
	wallpaper_rgb*glow_a,wallpaper_rgb*glow_b
){
	if(kind==SHELL_PREFS_WALLPAPER_MIST){
		*top=(wallpaper_rgb){238,244,249};
		*bottom=(wallpaper_rgb){198,216,232};
		*glow_a=(wallpaper_rgb){255,255,255};
		*glow_b=(wallpaper_rgb){150,198,222};
		return;
	}
	if(kind==SHELL_PREFS_WALLPAPER_DUSK){
		*top=(wallpaper_rgb){25,24,32};
		*bottom=(wallpaper_rgb){47,42,51};
		*glow_a=(wallpaper_rgb){82,58,68};
		*glow_b=(wallpaper_rgb){57,57,83};
		return;
	}
	*top=(wallpaper_rgb){18,24,33};
	*bottom=(wallpaper_rgb){29,40,56};
	*glow_a=(wallpaper_rgb){24,100,125};
	*glow_b=(wallpaper_rgb){65,53,126};
}

static void wallpaper_put(uint32_t x,uint32_t y,wallpaper_rgb color){
	uint8_t *p;
	p=wallpaper_pixels+((size_t)y*wallpaper_w+x)*4U;
	p[0]=color.b;
	p[1]=color.g;
	p[2]=color.r;
	p[3]=UINT8_MAX;
}

static int wallpaper_render(
	shell_prefs_wallpaper kind,uint32_t width,uint32_t height
){
	wallpaper_rgb top,bottom,glow_a,glow_b;
	size_t stride,bytes;
	uint32_t x,y;
	if(!width||!height)return -1;
	/* Live pixels are produced by live-wallpaperd, never on the shell thread. */
	if(kind==SHELL_PREFS_WALLPAPER_LIVE)return -1;
	if(width>UINT16_MAX||height>UINT16_MAX)return -1;
	stride=(size_t)width*4U;
	if(stride>UINT16_MAX||stride>UINT32_MAX/height||stride>SIZE_MAX/height)return -1;
	bytes=stride*height;
	if(bytes>wallpaper_capacity){
		uint8_t *next=realloc(wallpaper_pixels,bytes);
		if(!next)return -1;
		wallpaper_pixels=next;
		wallpaper_capacity=bytes;
	}
	wallpaper_w=width;
	wallpaper_palette(kind,&top,&bottom,&glow_a,&glow_b);
	for(y=0;y<height;y++){
		uint32_t vt=height>1?(y<<8)/(height-1):0;
		wallpaper_rgb row=wallpaper_lerp(top,bottom,vt);
		for(x=0;x<width;x++){
			uint32_t ht=width>1?(x<<8)/(width-1):0;
			uint32_t radius=width>height?width/2U:height/2U;
			uint32_t first_x=width/5U,first_y=height/3U;
			uint32_t second_x=width*4U/5U,second_y=height*2U/3U;
			uint32_t first=wallpaper_blob(x,y,first_x,first_y,radius);
			uint32_t second=wallpaper_blob(x,y,second_x,second_y,radius);
			wallpaper_rgb color=wallpaper_lerp(row,glow_b,
					ht/12U
			);
			color=wallpaper_lerp(color,glow_a,first/3U);
			color=wallpaper_lerp(color,glow_b,second/4U);
			wallpaper_put(x,y,color);
		}
	}
	wallpaper_dsc.header.magic=LV_IMAGE_HEADER_MAGIC;
	/* Opaque, so LVGL copies its rows instead of blending every pixel each time the screen behind redraws. */
	wallpaper_dsc.header.cf=LV_COLOR_FORMAT_XRGB8888;
	wallpaper_dsc.header.flags=LV_IMAGE_FLAGS_USER1;
	wallpaper_dsc.header.w=(uint32_t)width;
	wallpaper_dsc.header.h=(uint32_t)height;
	wallpaper_dsc.header.stride=(uint16_t)stride;
	wallpaper_dsc.header.reserved_2=0;
	wallpaper_dsc.data_size=(uint32_t)bytes;
	wallpaper_dsc.data=wallpaper_pixels;
	return 0;
}

const lv_image_dsc_t *shell_wallpaper_image(
	shell_prefs_wallpaper wallpaper,shell_prefs_theme theme,
	uint32_t width,uint32_t height
){
	return shell_wallpaper_image_at(wallpaper,theme,width,height,0,false);
}

bool shell_wallpaper_is_light(
	shell_prefs_wallpaper wallpaper, shell_prefs_theme theme
)
{
	shell_prefs_wallpaper kind = wallpaper_resolve(wallpaper, theme);

	if (kind == SHELL_PREFS_WALLPAPER_MIST)
		return true;
	if (kind == SHELL_PREFS_WALLPAPER_SOLID)
		return theme == SHELL_PREFS_THEME_LIGHT;
	return false;
}

const lv_image_dsc_t *shell_wallpaper_image_at(
	shell_prefs_wallpaper wallpaper,shell_prefs_theme theme,
	uint32_t width,uint32_t height,uint64_t now_ms,bool power_save
){
	shell_prefs_wallpaper kind=wallpaper_resolve(wallpaper,theme);
	uint64_t frame=0;
	if(kind==SHELL_PREFS_WALLPAPER_SOLID)return NULL;
	if(kind==SHELL_PREFS_WALLPAPER_LIVE){
		size_t bytes=0;
		if(power_save){
			shell_wallpaper_release();
			return NULL;
		}
		if(!wallpaper_renderer_open){
			if(live_wallpaper_client_open(&wallpaper_renderer)<0)return NULL;
			wallpaper_renderer_open=true;
		}
		if(width>UINT16_MAX||height>UINT16_MAX||
			(size_t)width>SIZE_MAX/(size_t)height/4U)return NULL;
		bytes=(size_t)width*height*4U;
		if(bytes>wallpaper_capacity){
			uint8_t*next=realloc(wallpaper_pixels,bytes);
			if(!next)return NULL;
			wallpaper_pixels=next,wallpaper_capacity=bytes;
		}
		if(live_wallpaper_client_render(&wallpaper_renderer,width,height,
			now_ms/SHELL_WALLPAPER_LIVE_FRAME_MS,wallpaper_pixels,
			wallpaper_capacity,&bytes)<0){
			wallpaper_renderer_open=wallpaper_renderer.available;
			wallpaper_render_failures++;
			if(wallpaper_render_failures>=3&&
				!wallpaper_render(SHELL_PREFS_WALLPAPER_AURORA,width,height))
				return &wallpaper_dsc;
			if(wallpaper_dsc.data&&wallpaper_w==width&&
				wallpaper_dsc.header.h==height)
				return &wallpaper_dsc;
			free(wallpaper_pixels);
			wallpaper_pixels=NULL,wallpaper_capacity=0,wallpaper_w=0;
			wallpaper_dsc=(lv_image_dsc_t){0};
			return NULL;
		}
		wallpaper_renderer.timeouts=0;
		wallpaper_render_failures=0;
		wallpaper_w=width;
		wallpaper_dsc.header.magic=LV_IMAGE_HEADER_MAGIC;
		wallpaper_dsc.header.cf=LV_COLOR_FORMAT_XRGB8888;
		wallpaper_dsc.header.flags=0;
		wallpaper_dsc.header.w=width,wallpaper_dsc.header.h=height;
		wallpaper_dsc.header.stride=(uint16_t)(width*4U);
		wallpaper_dsc.header.reserved_2=0;
		wallpaper_dsc.data_size=(uint32_t)bytes;
		wallpaper_dsc.data=wallpaper_pixels;
		return &wallpaper_dsc;
	}
	if(kind==SHELL_PREFS_WALLPAPER_LIVE&&!power_save)
		frame=now_ms/SHELL_WALLPAPER_LIVE_FRAME_MS;
	if(wallpaper_cached_kind==(int)kind&&
		wallpaper_cached_w==width&&wallpaper_cached_h==height&&
		wallpaper_cached_frame==frame&&
		wallpaper_dsc.data)
		return &wallpaper_dsc;
	if(wallpaper_render(kind,width,height)<0)return NULL;
	wallpaper_cached_kind=(int)kind;
	wallpaper_cached_w=width;
	wallpaper_cached_h=height;
	wallpaper_cached_frame=frame;
	return &wallpaper_dsc;
}

void shell_wallpaper_release(void){
	if(wallpaper_renderer_open){
		live_wallpaper_client_close(&wallpaper_renderer);
		wallpaper_renderer_open=false;
	}
	shell_wallpaper_drop_pixels();
}

/* Perceived brightness of a BGRX pixel, of 255. */
static uint32_t wallpaper_luma(const uint8_t*pixel){
	return (pixel[2]*77U+pixel[1]*150U+pixel[0]*29U)>>8;
}

lv_image_dsc_t*shell_wallpaper_backdrop(const lv_image_dsc_t*source){
	lv_image_dsc_t*backdrop;
	uint8_t*pixels;
	uint32_t width,height,peak=0,level;
	size_t bytes;
	if(!source||!source->data||!source->header.w||!source->header.h||
		(source->header.cf!=LV_COLOR_FORMAT_XRGB8888&&source->header.cf!=LV_COLOR_FORMAT_ARGB8888)||
		source->header.stride<source->header.w*4U){errno=EINVAL;return NULL;}
	width=(source->header.w+SHELL_WALLPAPER_BACKDROP_STEP-1U)/SHELL_WALLPAPER_BACKDROP_STEP;
	height=(source->header.h+SHELL_WALLPAPER_BACKDROP_STEP-1U)/SHELL_WALLPAPER_BACKDROP_STEP;
	bytes=(size_t)width*height*4U;
	if(!(backdrop=malloc(sizeof(*backdrop)+bytes)))return NULL;
	*backdrop=(lv_image_dsc_t){0};
	pixels=(uint8_t*)(backdrop+1);
	for(uint32_t y=0;y<height;y++){
		const uint8_t*row=source->data+(size_t)y*SHELL_WALLPAPER_BACKDROP_STEP*source->header.stride;
		for(uint32_t x=0;x<width;x++){
			uint8_t*pixel=pixels+((size_t)y*width+x)*4U;
			uint32_t luma;
			memcpy(pixel,row+(size_t)x*SHELL_WALLPAPER_BACKDROP_STEP*4U,3U);
			pixel[3]=UINT8_MAX;
			if((luma=wallpaper_luma(pixel))>peak)peak=luma;
		}
	}
	/* A dark picture stays one, a bright one goes down until light text reads anywhere on it. */
	level=SHELL_WALLPAPER_BACKDROP_LEVEL;
	if(peak*level>SHELL_WALLPAPER_BACKDROP_PEAK*256U)level=SHELL_WALLPAPER_BACKDROP_PEAK*256U/peak;
	for(size_t offset=0;offset<bytes;offset+=4U)for(unsigned channel=0;channel<3U;channel++)
		pixels[offset+channel]=(uint8_t)((pixels[offset+channel]*level)>>8);
	backdrop->header.magic=LV_IMAGE_HEADER_MAGIC;
	backdrop->header.cf=LV_COLOR_FORMAT_XRGB8888;
	backdrop->header.flags=LV_IMAGE_FLAGS_USER1;
	backdrop->header.w=width;
	backdrop->header.h=height;
	backdrop->header.stride=width*4U;
	backdrop->data_size=(uint32_t)bytes;
	backdrop->data=pixels;
	return backdrop;
}

size_t shell_wallpaper_resource_bytes(void){return wallpaper_capacity;}
