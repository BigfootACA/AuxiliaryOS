/* SPDX-License-Identifier: LGPL-3.0-or-later */

/*
 * screenshot [-s SOCKET] [FILE]: save what the screen shows, as the window
 * manager composes it, to a PNG file (default /tmp/screenshot.png).
 */

#include<gui/wm-client.h>
#include<errno.h>
#include<fcntl.h>
#include<getopt.h>
#include<stdint.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<unistd.h>
#include<libs/lodepng/lodepng.h>

#define SCREENSHOT_DEFAULT_PATH "/tmp/screenshot.png"

static void screenshot_usage(const char*name){
	printf(
		"Usage: %s [OPTION]... [FILE]\n"
		"Save the screen as the window manager shows it to a PNG file\n"
		"(default " SCREENSHOT_DEFAULT_PATH ").\n\n"
		"  -s, --socket=PATH  window manager socket (default " WM_SOCKET_DEFAULT ")\n"
		"  -h, --help         show this help\n",
		name
	);
}

static int screenshot_write(const char*path,const unsigned char*data,size_t size){
	int fd=open(path,O_WRONLY|O_CREAT|O_TRUNC|O_CLOEXEC,0644);
	size_t done=0;
	if(fd<0)return -1;
	while(done<size){
		ssize_t written=write(fd,data+done,size-done);
		if(written<0){
			int saved=errno;
			if(saved==EINTR)continue;
			(void)close(fd);
			errno=saved;
			return -1;
		}
		done+=(size_t)written;
	}
	return close(fd);
}

/* BGRA rows of any stride into packed RGBA, opaque: the screen has nothing behind it. */
static unsigned char*screenshot_rgba(const void*pixels,const struct wm_snapshot_info*info){
	unsigned char*rgba=malloc((size_t)info->width*info->height*4U);
	if(!rgba)return NULL;
	for(uint32_t y=0;y<info->height;y++){
		const unsigned char*row=(const unsigned char*)pixels+(size_t)y*info->stride;
		unsigned char*out=rgba+(size_t)y*info->width*4U;
		for(uint32_t x=0;x<info->width;x++){
			out[x*4U+0U]=row[x*4U+2U];
			out[x*4U+1U]=row[x*4U+1U];
			out[x*4U+2U]=row[x*4U+0U];
			out[x*4U+3U]=0xffU;
		}
	}
	return rgba;
}

int main(int argc,char**argv){
	static const struct option options[]={
		{"socket",required_argument,NULL,'s'},
		{"help",no_argument,NULL,'h'},
		{NULL,0,NULL,0},
	};
	const char*socket_path=WM_SOCKET_DEFAULT;
	const char*path=SCREENSHOT_DEFAULT_PATH;
	struct wm_snapshot_info info;
	unsigned char*rgba,*png=NULL;
	size_t png_size=0;
	void*pixels;
	unsigned error;
	int option;
	while((option=getopt_long(argc,argv,"s:h",options,NULL))!=-1){
		switch(option){
			case 's':socket_path=optarg;break;
			case 'h':screenshot_usage(argv[0]);return 0;
			default:screenshot_usage(argv[0]);return 2;
		}
	}
	if(optind<argc)path=argv[optind++];
	if(optind<argc){
		screenshot_usage(argv[0]);
		return 2;
	}
	if(gui_wm_client_screenshot(socket_path,&pixels,&info)<0){
		fprintf(stderr,"screenshot: capture failed: %s\n",strerror(errno));
		return 1;
	}
	rgba=screenshot_rgba(pixels,&info);
	free(pixels);
	if(!rgba){
		fprintf(stderr,"screenshot: %s\n",strerror(errno));
		return 1;
	}
	error=lodepng_encode32(&png,&png_size,rgba,info.width,info.height);
	free(rgba);
	if(error){
		fprintf(stderr,"screenshot: encode failed: %s\n",lodepng_error_text(error));
		free(png);
		return 1;
	}
	if(screenshot_write(path,png,png_size)<0){
		fprintf(stderr,"screenshot: %s: %s\n",path,strerror(errno));
		free(png);
		return 1;
	}
	free(png);
	printf("%ux%u %s\n",info.width,info.height,path);
	return 0;
}
