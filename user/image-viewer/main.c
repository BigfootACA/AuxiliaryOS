/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"image-viewer-private.h"
#include<gui/lvgl-app-host.h>
#include<gui/shell-prefs.h>
#include<errno.h>
#include<getopt.h>
#include<stdio.h>
#include<stdlib.h>

/* Window size at SHELL_PREFS_DPI_DEFAULT. */
#define VIEWER_WINDOW_WIDTH 960U
#define VIEWER_WINDOW_HEIGHT 640U

static void viewer_usage(const char*name){
	printf(
		"Usage: %s [OPTION]... [FILE]...\n"
		"Open BMP, PNG, JPEG, and Netpbm PBM/PGM/PPM images in a graphical viewer.\n\n"
		"  -d, --display=INDEX       use output INDEX (default: 0)\n"
		"  -f, --fit                 fit images to the window (default)\n"
		"  -1, --actual-size         show one image pixel per display pixel\n"
		"  -z, --zoom=PERCENT        set initial zoom from 1 to 3200 percent\n"
		"  -r, --rotate=DEGREES      rotate initially by 0, 90, 180, or 270\n"
		"  -h, --help                display this help and exit\n\n"
		"Keys: Left/Right previous or next, +/- zoom, 0 fit, 1 actual size,\n"
		"      R rotate, Ctrl+O open, Ctrl+arrows pan, Home/End first or last, Q quit.\n",
		name
	);
}

static int viewer_parse_unsigned(const char*text,unsigned maximum,unsigned*value){
	char*end;
	unsigned long parsed;
	if(!text||!text[0]||text[0]=='-'){errno=EINVAL;return -1;}
	errno=0;
	parsed=strtoul(text,&end,10);
	if(errno||end==text||*end||parsed>maximum){errno=EINVAL;return -1;}
	*value=(unsigned)parsed;
	return 0;
}

int main(int argc,char**argv){
	static const struct option options[]={
		{"display",required_argument,NULL,'d'},
		{"fit",no_argument,NULL,'f'},
		{"actual-size",no_argument,NULL,'1'},
		{"zoom",required_argument,NULL,'z'},
		{"rotate",required_argument,NULL,'r'},
		{"help",no_argument,NULL,'h'},
		{NULL,0,NULL,0},
	};
	struct aux_lv_app_host host={
		.domain="image-viewer",
		.title=N_("Image Viewer"),
		.application="image-viewer",
		.build=viewer_build,
		.event=viewer_event,
	};
	gui_image_viewer*viewer;
	gui_image_viewer_zoom_mode zoom_mode=GUI_IMAGE_VIEWER_ZOOM_FIT;
	unsigned value,zoom_milli=1000U,rotation=0;
	size_t file_count;
	shell_prefs prefs;
	int option,rc;
	while((option=getopt_long(argc,argv,"d:f1z:r:h",options,NULL))!=-1)switch(option){
	case 'd':
		if(viewer_parse_unsigned(optarg,WINDOW_OUTPUT_INDEX_MAX,&host.output)<0){viewer_usage(argv[0]);return 2;}
		break;
	case 'f':zoom_mode=GUI_IMAGE_VIEWER_ZOOM_FIT;break;
	case '1':zoom_mode=GUI_IMAGE_VIEWER_ZOOM_ACTUAL;break;
	case 'z':
		if(viewer_parse_unsigned(optarg,3200,&value)<0||!value){viewer_usage(argv[0]);return 2;}
		zoom_mode=GUI_IMAGE_VIEWER_ZOOM_CUSTOM;
		zoom_milli=value*10U;
		break;
	case 'r':
		if(viewer_parse_unsigned(optarg,270,&value)<0||value%90U){viewer_usage(argv[0]);return 2;}
		rotation=value;
		break;
	case 'h':viewer_usage(argv[0]);return 0;
	default:viewer_usage(argv[0]);return 2;
	}
	if(viewer_ui_init(gui_image_viewer_posix_backend(),NULL,host.output)<0){
		perror("image-viewer");
		return 1;
	}
	viewer=viewer_model();
	file_count=(size_t)(argc-optind);
	if(gui_image_viewer_set_files(viewer,(const char*const*)(argv+optind),file_count,0)<0){
		perror("image-viewer: files");
		viewer_ui_destroy();
		return 1;
	}
	viewer->zoom_mode=zoom_mode,viewer->zoom_milli=zoom_milli,viewer->rotation=rotation;
	if(file_count)(void)gui_image_viewer_load_current(viewer);
	shell_prefs_init(&prefs);
	(void)shell_prefs_load(&prefs,NULL);
	host.dpi=prefs.dpi;
	{
		/* The base size grows with the density, within the output, and the window opens centred. */
		gui_window_caps caps;
		uint32_t dpi=aux_lv_app_output_dpi(host.output,host.dpi,&caps);
		host.width=shell_prefs_scale(VIEWER_WINDOW_WIDTH,dpi);
		host.height=shell_prefs_scale(VIEWER_WINDOW_HEIGHT,dpi);
		if(caps.width&&host.width>caps.width)host.width=caps.width;
		if(caps.height&&host.height>caps.height)host.height=caps.height;
		host.x=caps.width?(int64_t)(caps.width-host.width)/2:0;
		host.y=caps.height?(int64_t)(caps.height-host.height)/2:0;
	}
	rc=aux_lv_app_run(&host);
	if(rc<0)perror("image-viewer");
	viewer_ui_destroy();
	return rc<0?1:rc;
}
