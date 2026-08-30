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

static void terminal_build(lv_obj_t*screen,void*opaque){
	lv_obj_t*title=lv_label_create(screen);
	lv_obj_t*line1=lv_label_create(screen);
	lv_obj_t*line2=lv_label_create(screen);
	(void)opaque;
	lv_obj_set_pos(title,20,12);
	lv_obj_set_pos(line1,20,56);
	lv_obj_set_pos(line2,20,84);
	lv_obj_set_style_text_color(title,lv_color_hex(0xffffff),0);
	aux_lv_label_setup_ttf(title,aux_lv_font_normal(),620,gui_i18n_tr("Terminal"));
	lv_obj_set_style_text_color(line1,lv_color_hex(0xffffff),0);
	aux_lv_label_setup_ttf(
		line1,aux_lv_font_normal(),620,gui_i18n_tr("AuxiliaryOS terminal (LVGL)")
	);
	lv_obj_set_style_text_color(line2,lv_color_hex(0xffffff),0);
	aux_lv_label_setup_ttf(
		line2,aux_lv_font_normal(),620,
		gui_i18n_tr("Full PTY session remains available via /bin/sh.")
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
		.width=660,.height=480,.x=50,.y=56,.title="Terminal",
		.build=terminal_build,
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
	if(rc<0){fprintf(stderr,"terminal: %s\n",strerror(errno));return 1;}
	return rc;
}
