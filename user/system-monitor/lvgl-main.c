/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<gui/lvgl-app-host.h>
#include<gui/i18n.h>
#include<gui/lvgl-fonts.h>
#include<errno.h>
#include<getopt.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<unistd.h>

static void monitor_build(lv_obj_t*screen,void*opaque){
	(void)opaque;
	lv_obj_set_style_bg_color(screen,lv_color_hex(0x1e2430),0);
	lv_obj_set_style_bg_opa(screen,LV_OPA_COVER,0);
	lv_obj_clear_flag(screen,LV_OBJ_FLAG_SCROLLABLE);
}

static void monitor_blit(uint32_t*fb,uint32_t width,uint32_t height,void*opaque){
	size_t index,count;
	lv_color_t white=lv_color_hex(0xffffff);
	lv_color_t muted=lv_color_hex(0xd0d7e2);
	(void)opaque;
	if(!fb||!width||!height||width>2048U||height>2048U)return;
	(void)aux_lv_fonts_init();
	count=(size_t)width*(size_t)height;
	for(index=0;index<count;index++)fb[index]=0xFF1E2430U;
	aux_lv_blit_ttf_text(
		fb,width,height,20,12,aux_lv_font_normal(),gui_i18n_tr("System Monitor"),white
	);
	aux_lv_blit_ttf_text(
		fb,width,height,20,56,aux_lv_font_normal(),
		gui_i18n_tr("CPU / memory charts use /proc when available."),muted
	);
	aux_lv_blit_ttf_text(
		fb,width,height,20,84,aux_lv_font_normal(),
		gui_i18n_tr("LVGL host is active."),muted
	);
}

static void usage(const char*name){
	printf("Usage: %s [--display INDEX] [--once] [--help]\n",name);
}

static int parse_u(const char*text,unsigned max,unsigned*out){
	char*end;unsigned long v;
	if(!text||!*text||*text=='-')return -1;
	errno=0;v=strtoul(text,&end,10);
	if(errno||end==text||*end||v>max)return -1;
	*out=(unsigned)v;return 0;
}

int main(int argc,char**argv){
	enum{OPT_ONCE=256};
	static const struct option opts[]={
		{"display",required_argument,NULL,'d'},
		{"once",no_argument,NULL,OPT_ONCE},
		{"help",no_argument,NULL,'h'},
		{NULL,0,NULL,0},
	};
	struct aux_lv_app_host host={
		.width=520,.height=360,.x=100,.y=100,.title="System Monitor",
		.build=monitor_build,
		.blit=monitor_blit,
	};
	int opt,rc;
	while((opt=getopt_long(argc,argv,"d:h",opts,NULL))!=-1)switch(opt){
	case 'd':if(parse_u(optarg,WINDOW_DEVICE_MAX-1,&host.output)<0){usage(argv[0]);return 2;}break;
	case OPT_ONCE:host.once=true;break;
	case 'h':usage(argv[0]);return 0;
	default:usage(argv[0]);return 2;
	}
	if(optind!=argc){usage(argv[0]);return 2;}
	rc=aux_lv_app_run(&host);
	if(rc<0){fprintf(stderr,"system-monitor: %s\n",strerror(errno));return 1;}
	return rc;
}
