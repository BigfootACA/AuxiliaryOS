/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<gui/gfx2d-client.h>
#include<errno.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<time.h>

#define SCENE_WINDOWS 6U

static gui_window_client windows[SCENE_WINDOWS],queue;
static gui_gfx_bo source,targets[SCENE_WINDOWS];
static const uint32_t colors[]={0xff142438,0xffd45448,0xff4988d4,
	0xff46b080,0xffd8b448,0xffa468c8};

static uint64_t now_ns(void){
	struct timespec ts;
	if(clock_gettime(CLOCK_MONOTONIC,&ts)<0)return 0;
	return (uint64_t)ts.tv_sec*1000000000U+ts.tv_nsec;
}

static void reference(uint8_t*dest,size_t stride,unsigned w,unsigned h,unsigned index){
	for(unsigned y=0;y<h;y++)for(unsigned x=0;x<w;x++)
		memcpy(dest+y*stride+x*4,&colors[index],4);
	if(!index||w<320U||h<176U)return;
	for(unsigned y=0;y<128;y++)for(unsigned x=0;x<192;x++)
		memcpy(dest+(y+48)*stride+(x+16)*4,
			(uint8_t*)source.cpu+(y/2)*source.stride+(x/2)*4,4);
	for(unsigned y=0;y<96;y++)for(unsigned x=0;x<64;x++)
		memcpy(dest+(y+64)*stride+(x+256)*4,
			(uint8_t*)source.cpu+(63-x)*source.stride+y*4,4);
}

static int draw(unsigned index,bool cpu){
	gui_gfx_bo*dst=&targets[index];
	gui_gfx2d_list list={0};
	struct gfx2d_cmd ops[]={
		{.op=GFX2D_FILL,.dst=dst->id,.to={0,0,dst->width,dst->height},.argb=colors[index]},
		{.op=GFX2D_SCALE,.src=source.id,.dst=dst->id,.from={0,0,96,64},.to={16,48,192,128}},
		{.op=GFX2D_ROTATE,.src=source.id,.dst=dst->id,.from={0,0,96,64},
			.to={256,64,64,96},.rotation=90},
	};
	uint64_t seq;
	size_t size=(size_t)dst->stride*dst->height;
	uint8_t*expected=malloc(size);
	int r=-1;
	if(!expected)return -1;
	memset(expected,0,size);
	reference(expected,dst->stride,dst->width,dst->height,index);
	if(cpu)memcpy(dst->cpu,expected,size);
	else{
		for(unsigned i=0;i<(index&&dst->width>=320U&&dst->height>=176U?3U:1U);i++)
			if(gui_gfx2d_record(&list,&ops[i])<0)goto out;
		if(gui_gfx2d_submit(&queue,&list,NULL,0,&seq)<0){
			fprintf(stderr,"gfx2d-scene: window %u submit: %s\n",index,strerror(errno));goto out;
		}
		if(gui_gfx2d_wait(&queue,seq,5000)<0){
			fprintf(stderr,"gfx2d-scene: window %u fence %llu: %s\n",index,
				(unsigned long long)seq,strerror(errno));goto out;
		}
	}
	struct window_event event;
	while(gui_window_client_wait_event(&windows[index],&event,0)>0){}
	if(windows[index].mapping_stale){errno=EAGAIN;goto out;}
	for(unsigned y=0;y<dst->height;y++)
		if(memcmp((uint8_t*)dst->cpu+y*dst->stride,expected+y*dst->stride,dst->width*4)){
			for(unsigned x=0;x<dst->width*4U;x++){
				size_t byte=(size_t)y*dst->stride+x;
				if(((uint8_t*)dst->cpu)[byte]==expected[byte])continue;
				fprintf(stderr,"gfx2d-scene: window %u byte %zu read %#x expected %#x\n",
					index,byte,((uint8_t*)dst->cpu)[byte],expected[byte]);break;
			}
			errno=EIO;
			goto out;
		}
	r=gui_window_client_present(&windows[index],true,0,NULL);
out:
	gui_gfx2d_fini(&list);
	free(expected);
	return r;
}

static int sync_target(unsigned index){
	gui_window_client*w=&windows[index];
	gui_window_info info;
	if(gui_window_client_get_info(w,&info)<0)return -1;
	if(targets[index].id&&!w->mapping_stale&&
		info.width==w->mapped_info.width&&info.height==w->mapped_info.height&&
		info.stride==w->mapped_info.stride&&info.map_size==w->mapped_info.map_size)return 0;
	if(targets[index].id&&gui_gfx2d_bo_release(&queue,&targets[index])<0)return -1;
	if(gui_window_client_sync_mapping(w)<0)return -1;
	if(gui_gfx2d_bo_import(&queue,&w->mapped,w->mapped_info.width,w->mapped_info.height,
		w->mapped_info.stride,FORMAT_BGRA8888,&targets[index])<0)return -1;
	return 1;
}
static int draw_current(unsigned index,bool cpu,bool force){
	for(unsigned attempt=0;attempt<4U;attempt++){
		int changed=sync_target(index);
		if(changed<0)return -1;
		if((!changed&&!force)||draw(index,cpu)==0)return 0;
		if(errno!=EAGAIN||!windows[index].mapping_stale)return -1;
		force=true;
	}
	errno=EAGAIN;
	return -1;
}

static int capture(const char*path){
	unsigned width=targets[0].width,height=targets[0].height;
	size_t stride=(size_t)width*3;
	uint8_t*data=calloc(height,stride);
	FILE*f=NULL;
	int r=-1;
	if(!data)return -1;
	for(unsigned i=0;i<SCENE_WINDOWS;i++){
		gui_gfx_bo*src=&targets[i];
		unsigned ox=i?80+(i-1)*100:0,oy=i?100+(i-1)*70:0;
		unsigned opacity=i?287-i*32:255;
		for(unsigned y=0;y<src->height&&y+oy<height;y++)for(unsigned x=0;x<src->width&&x+ox<width;x++){
			const uint8_t*s=(const uint8_t*)src->cpu+y*src->stride+x*4;
			uint8_t*d=data+(y+oy)*stride+(x+ox)*3;
			unsigned a=(s[3]*opacity+127)/255;
			for(unsigned c=0;c<3;c++)d[c]=(s[2-c]*a+d[c]*(255-a)+127)/255;
		}
	}
	if(!(f=fopen(path,"wb")))goto out;
	if(fprintf(f,"P6\n%u %u\n255\n",width,height)<0)goto out;
	if(fwrite(data,stride,height,f)!=height)goto out;
	r=0;
out:
	if(f&&fclose(f))r=-1;
	free(data);
	return r;
}

int main(int argc,char**argv){
	unsigned output=0,frames=120;
	bool cpu=false,hold=false,trace=false;
	const char*path=NULL;
	gui_window_caps caps;
	uint64_t total=0,maximum=0;
	int r=1;
	for(int i=1;i<argc;i++){
		if(!strcmp(argv[i],"--cpu"))cpu=true;
		else if(!strcmp(argv[i],"--hold"))hold=true;
		else if(!strcmp(argv[i],"--trace"))trace=true;
		else if(!strcmp(argv[i],"--reference")&&i+1<argc)path=argv[++i];
		else if((!strcmp(argv[i],"--display")||!strcmp(argv[i],"--frames"))&&i+1<argc){
			bool display=!strcmp(argv[i],"--display");
			char*end;
			errno=0;
			unsigned long n=strtoul(argv[++i],&end,10);
			if(errno||!*argv[i]||*end||n>(display?WINDOW_OUTPUT_INDEX_MAX:10000U))return 2;
			if(display)output=n;else frames=n;
		}else{
			fprintf(stderr,"Usage: %s [--cpu] [--hold] [--trace] [--frames N] [--display N] [--reference FILE.ppm]\n",argv[0]);
			return 2;
		}
	}
	gui_window_client_init(&queue);
	for(unsigned i=0;i<SCENE_WINDOWS;i++)gui_window_client_init(&windows[i]);
	if(gui_window_client_open(&queue,output)<0||gui_window_client_get_caps(&queue,&caps)<0)goto out;
	if(caps.width<960||caps.height<640){errno=ERANGE;goto out;}
	if(gui_gfx2d_bo_create(&queue,96,64,0,FORMAT_BGRA8888,&source)<0)goto out;
	for(unsigned y=0;y<64;y++)for(unsigned x=0;x<96;x++){
		uint32_t pixel=0xff000000U|((x*255/95)<<16)|((y*255/63)<<8)|(((x/8+y/8)&1)?255:32);
		memcpy((uint8_t*)source.cpu+y*source.stride+x*4,&pixel,4);
	}
	for(unsigned i=0;i<SCENE_WINDOWS;i++){
		gui_window_client*w=&windows[i];
		gui_window_create_options opts={
			.id=WINDOW_UAPI_ID_AUTO,.desktop_id=WINDOW_UAPI_DESKTOP_ACTIVE,
			.flags=WINDOW_CREATE_NO_INPUT|WINDOW_CREATE_NO_KEYBOARD_FOCUS,
			.x=i?80+(i-1)*100:0,.y=i?100+(i-1)*70:0,
			.width=i?384:caps.width,.height=i?224:caps.height,
			.format=WINDOW_FORMAT_BGRA8888,.opacity=i?287-i*32:255,
		};
		if(gui_window_client_open(w,output)<0||gui_window_client_create(w,&opts,NULL)<0||
			gui_window_client_map(w)<0)goto out;
		if(draw_current(i,cpu,true)<0||gui_window_client_set_visible(w,true,0)<0)goto out;
		if(trace)fprintf(stderr,"gfx2d-scene: window %u ready\n",i);
		struct window_event event;
		while(gui_window_client_wait_event(w,&event,0)>0){}
	}
	for(unsigned i=0;i<frames;i++){
		unsigned index=1+i%(SCENE_WINDOWS-1);
		uint64_t start=now_ns();
		for(unsigned j=0;j<SCENE_WINDOWS;j++)
			if((j==index||windows[j].mapping_stale)&&draw_current(j,cpu,false)<0)goto out;
		gui_rect dirty={0,0,targets[index].width,targets[index].height};
		if(trace)fprintf(stderr,"gfx2d-scene: frame %u damage\n",i);
		if(gui_window_client_damage(&windows[index],&dirty,0)<0)goto out;
		if(trace)fprintf(stderr,"gfx2d-scene: frame %u present\n",i);
		if(gui_window_client_present(&windows[index],false,0,NULL)<0)goto out;
		uint64_t elapsed=now_ns()-start;
		total+=elapsed;
		if(elapsed>maximum)maximum=elapsed;
		if(trace)fprintf(stderr,"gfx2d-scene: frame %u done\n",i);
		struct window_event event;
		for(unsigned j=0;j<SCENE_WINDOWS;j++)
			while(gui_window_client_wait_event(&windows[j],&event,0)>0){}
	}
	printf("gfx2d-scene: %ux%u windows=%u frames=%u mean_us=%llu max_us=%llu pixels=pass path=%s\n",
		caps.width,caps.height,SCENE_WINDOWS,frames,
		(unsigned long long)(frames?total/frames/1000:0),
		(unsigned long long)(maximum/1000),cpu?"cpu":"gfx2d");
	if(path&&capture(path)<0)goto out;
	fflush(stdout);
	if(hold){
		struct window_event event;
		while(gui_window_client_wait_event(&windows[0],&event,-1)>=0)
			if(event.type==WINDOW_EVENT_DESTROYED)break;
	}
	r=0;
out:
	if(r)fprintf(stderr,"gfx2d-scene: %s\n",strerror(errno));
	for(unsigned i=0;i<SCENE_WINDOWS;i++){
		if(targets[i].id)(void)gui_gfx2d_bo_release(&queue,&targets[i]);
		(void)gui_window_client_close(&windows[i]);
	}
	if(source.id)(void)gui_gfx2d_bo_release(&queue,&source);
	(void)gui_window_client_close(&queue);
	return r;
}
