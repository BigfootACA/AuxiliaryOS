/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<gui/shell-prefs.h>
#include<gui/wm-protocol.h>
#include<gui/i18n.h>
#include<conf.h>
#include<errno.h>
#include<fcntl.h>
#include<limits.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<unistd.h>

void shell_prefs_init(shell_prefs*prefs){
	if(!prefs)return;
	memset(prefs,0,sizeof(*prefs));
	prefs->mode=SHELL_PREFS_MODE_AUTO;
	prefs->watch_shape=GUI_WATCH_SHAPE_SQUARE;
	prefs->watch_input=GUI_WATCH_INPUT_TOUCH;
	prefs->theme=SHELL_PREFS_THEME_DARK;
	memcpy(prefs->theme_pack,SHELL_PREFS_THEME_PACK_DEFAULT,sizeof(SHELL_PREFS_THEME_PACK_DEFAULT));
	prefs->nav=SHELL_PREFS_NAV_BUTTONS;
	prefs->gesture_sensitivity=1;
	prefs->gesture_edge_width_dp=24;
	prefs->gesture_handle_visible=true;
	prefs->gesture_immersive=false;
	prefs->wallpaper=SHELL_PREFS_WALLPAPER_AUTO;
	prefs->rotation_locked=false;
	/* 0 follows the density the output reports; see shell_prefs_resolve_dpi(). */
	prefs->dpi=SHELL_PREFS_DPI_AUTO;
	prefs->idle_lock_sec=60;
	prefs->brightness=SHELL_PREFS_BRIGHTNESS_DEFAULT;
	prefs->pointer_speed=SHELL_PREFS_POINTER_SPEED_DEFAULT;
	prefs->show_fps=false;
	memcpy(prefs->language,GUI_I18N_DEFAULT_LOCALE,strlen(GUI_I18N_DEFAULT_LOCALE)+1);
}

/* Density this process draws its fixed-size chrome at; 0 keeps the 130 dpi base sizes. */
static uint32_t shell_prefs_ui_dpi_value;

void shell_prefs_set_ui_dpi(uint32_t dpi){
	shell_prefs_ui_dpi_value=dpi;
}

uint32_t shell_prefs_ui_dpi(void){
	return shell_prefs_ui_dpi_value?:SHELL_PREFS_DPI_DEFAULT;
}

uint32_t shell_prefs_px(uint32_t base_px){
	return shell_prefs_scale(base_px,shell_prefs_ui_dpi_value);
}

uint32_t shell_prefs_resolve_dpi(uint32_t configured,uint32_t detected){
	if(configured)return configured;
	if(!detected)return SHELL_PREFS_DPI_DEFAULT;
	if(detected<SHELL_PREFS_DPI_MIN)return SHELL_PREFS_DPI_MIN;
	return detected>SHELL_PREFS_DPI_MAX?SHELL_PREFS_DPI_MAX:detected;
}

uint32_t shell_prefs_scale(uint32_t base_px,uint32_t dpi){
	uint64_t scaled;
	if(!dpi)dpi=SHELL_PREFS_DPI_DEFAULT;
	scaled=((uint64_t)base_px*dpi+SHELL_PREFS_DPI_DEFAULT/2)/SHELL_PREFS_DPI_DEFAULT;
	if(scaled<1)return 1;
	if(scaled>4096)return 4096;
	return (uint32_t)scaled;
}

bool shell_prefs_mode_is_mobile(
	shell_prefs_mode mode,uint32_t width,uint32_t height
){
	if(mode==SHELL_PREFS_MODE_MOBILE||mode==SHELL_PREFS_MODE_HANDHELD||
		mode==SHELL_PREFS_MODE_EINK||mode==SHELL_PREFS_MODE_WATCH||
		mode==SHELL_PREFS_MODE_CAR||mode==SHELL_PREFS_MODE_TV)return true;
	if(mode==SHELL_PREFS_MODE_DESKTOP)return false;
	if(mode==SHELL_PREFS_MODE_TABLET)return true;
	return width<720U||height>width;
}

shell_prefs_form_factor shell_prefs_form_factor_from_output(
	uint32_t width,uint32_t height,uint32_t width_mm,uint32_t height_mm
){
	uint64_t diagonal;
	if(!width||!height||!width_mm||!height_mm)return SHELL_FORM_FACTOR_UNKNOWN;
	diagonal=(uint64_t)width_mm*width_mm+(uint64_t)height_mm*height_mm;
	if(width>height&&diagonal<=UINT64_C(220)*220)return SHELL_FORM_FACTOR_HANDHELD;
	if(diagonal<=UINT64_C(400)*400)return SHELL_FORM_FACTOR_TABLET;
	return SHELL_FORM_FACTOR_DESKTOP;
}

bool shell_prefs_output_is_mobile(
	shell_prefs_form_factor form_factor,
	uint32_t width,uint32_t height,uint32_t width_mm,uint32_t height_mm,
	shell_prefs_mode mode
){
	if(form_factor==SHELL_FORM_FACTOR_UNKNOWN)
		form_factor=shell_prefs_form_factor_from_output(width,height,width_mm,height_mm);
	if(form_factor==SHELL_FORM_FACTOR_HANDHELD)return true;
	if(form_factor==SHELL_FORM_FACTOR_UNKNOWN&&mode==SHELL_PREFS_MODE_HANDHELD)
		return true;
	return mode!=SHELL_PREFS_MODE_HANDHELD&&shell_prefs_mode_is_mobile(mode,width,height);
}

/* The cutout as shown, turned like gui_safe_area_insets() turns panel geometry. */
static bool shell_prefs_shown_cutout(
	const shell_prefs*prefs,uint32_t width,uint32_t height,uint32_t rotation,
	uint32_t*x,uint32_t*y,uint32_t*w,uint32_t*h
){
	uint32_t cx=prefs->cutout_x>0?(uint32_t)prefs->cutout_x:0;
	uint32_t cy=prefs->cutout_y>0?(uint32_t)prefs->cutout_y:0;
	uint32_t panel_w=rotation==90||rotation==270?height:width;
	uint32_t panel_h=rotation==90||rotation==270?width:height;
	if(!prefs->cutout_w||!prefs->cutout_h)return false;
	if(rotation&&((uint64_t)cx+prefs->cutout_w>panel_w||
		(uint64_t)cy+prefs->cutout_h>panel_h))return false;
	switch(rotation){
	case 90:
		*x=panel_h-cy-prefs->cutout_h,*y=cx;
		*w=prefs->cutout_h,*h=prefs->cutout_w;
		break;
	case 180:
		*x=panel_w-cx-prefs->cutout_w,*y=panel_h-cy-prefs->cutout_h;
		*w=prefs->cutout_w,*h=prefs->cutout_h;
		break;
	case 270:
		*x=cy,*y=panel_w-cx-prefs->cutout_w;
		*w=prefs->cutout_h,*h=prefs->cutout_w;
		break;
	default:
		*x=cx,*y=cy,*w=prefs->cutout_w,*h=prefs->cutout_h;
		break;
	}
	return true;
}

bool shell_prefs_cutout_left(
	const shell_prefs*prefs,uint32_t width,uint32_t height,uint32_t rotation
){
	uint32_t x,y,w,h;
	if(!prefs||!shell_prefs_shown_cutout(prefs,width,height,rotation,&x,&y,&w,&h))
		return false;
	return y<height/4U&&(uint64_t)x+w/2U<width/2U;
}

bool shell_prefs_mode_is_car(shell_prefs_mode mode){
	return mode==SHELL_PREFS_MODE_CAR;
}

void shell_prefs_safe_area(
	const shell_prefs*prefs,uint32_t width,uint32_t height,uint32_t rotation,
	uint32_t*status_h,uint32_t*nav_h
){
	uint32_t status,nav,x,y,w,h,margin;
	if(!prefs||!status_h||!nav_h)return;
	if(prefs->mode==SHELL_PREFS_MODE_WATCH||prefs->mode==SHELL_PREFS_MODE_TV){
		*status_h=0;
		*nav_h=0;
		return;
	}
	status=shell_prefs_scale(WM_MOBILE_STATUS_HEIGHT_BASE,prefs->dpi);
	nav=prefs->nav==SHELL_PREFS_NAV_GESTURES?
		shell_prefs_scale(8,prefs->dpi):
		shell_prefs_scale(WM_MOBILE_NAV_HEIGHT_BASE,prefs->dpi);
	margin=shell_prefs_scale(4,prefs->dpi);
	/* A cutout near the top pushes the status bar down, one near the bottom the navigation up. */
	if(shell_prefs_shown_cutout(prefs,width,height,rotation,&x,&y,&w,&h)){
		if(y<height/4U){
			if(y+h+margin>status)status=y+h+margin;
		}else if((uint64_t)y+h>height-height/4U&&height>y&&height-y+margin>nav)
			nav=height-y+margin;
	}
	if(status+nav>=height){
		status=height/5;
		nav=height/6;
	}
	*status_h=status;
	*nav_h=nav;
}

const char*shell_prefs_mode_name(shell_prefs_mode mode){
	switch(mode){
	case SHELL_PREFS_MODE_DESKTOP:return "desktop";
	case SHELL_PREFS_MODE_MOBILE:return "mobile";
	case SHELL_PREFS_MODE_HANDHELD:return "handheld";
	case SHELL_PREFS_MODE_EINK:return "eink";
	case SHELL_PREFS_MODE_TABLET:return "tablet";
	case SHELL_PREFS_MODE_WATCH:return "watch";
	case SHELL_PREFS_MODE_CAR:return "car";
	case SHELL_PREFS_MODE_TV:return "tv";
	default:return "auto";
	}
}

const char*shell_prefs_theme_name(shell_prefs_theme theme){
	switch(theme){
	case SHELL_PREFS_THEME_LIGHT:return "light";
	case SHELL_PREFS_THEME_HIGH_CONTRAST:return "high-contrast";
	default:return "dark";
	}
}

const char*shell_prefs_theme_pack_default(shell_prefs_theme theme){
	switch(theme){
	case SHELL_PREFS_THEME_LIGHT:return "material3-light";
	case SHELL_PREFS_THEME_HIGH_CONTRAST:return "material3-high-contrast";
	default:return SHELL_PREFS_THEME_PACK_DEFAULT;
	}
}

bool shell_prefs_theme_pack_valid(const char*id){
	size_t length;
	if(!id)return false;
	length=strlen(id);
	if(!length||length>=SHELL_PREFS_THEME_PACK_MAX)return false;
	if(!((id[0]>='a'&&id[0]<='z')||(id[0]>='0'&&id[0]<='9')))return false;
	for(size_t index=1;index<length;index++){
		char c=id[index];
		if(!((c>='a'&&c<='z')||(c>='0'&&c<='9')||c=='.'||c=='_'||c=='-'))return false;
	}
	return true;
}

bool shell_prefs_theme_sync(shell_prefs*prefs,const shell_prefs*current){
	char pack[SHELL_PREFS_THEME_PACK_MAX];
	bool pack_changed,theme_changed;
	if(!prefs||!current){errno=EINVAL;return false;}
	pack_changed=strcmp(prefs->theme_pack,current->theme_pack)!=0;
	theme_changed=prefs->theme!=current->theme;
	if(!pack_changed&&!theme_changed)return false;
	memcpy(pack,current->theme_pack,sizeof(pack));
	/* A legacy theme change only follows its own default pack, never a custom one. */
	if(theme_changed&&!pack_changed){
		if(!strcmp(prefs->theme_pack,shell_prefs_theme_pack_default(prefs->theme)))
			snprintf(pack,sizeof(pack),"%s",shell_prefs_theme_pack_default(current->theme));
		else memcpy(pack,prefs->theme_pack,sizeof(pack));
	}
	prefs->theme=current->theme;
	memcpy(prefs->theme_pack,pack,sizeof(prefs->theme_pack));
	return true;
}

const char*shell_prefs_nav_name(shell_prefs_nav nav){
	return nav==SHELL_PREFS_NAV_GESTURES?"gestures":"buttons";
}

const char*shell_prefs_wallpaper_name(shell_prefs_wallpaper wallpaper){
	switch(wallpaper){
	case SHELL_PREFS_WALLPAPER_AURORA:return "aurora";
	case SHELL_PREFS_WALLPAPER_DUSK:return "dusk";
	case SHELL_PREFS_WALLPAPER_MIST:return "mist";
	case SHELL_PREFS_WALLPAPER_SOLID:return "solid";
	case SHELL_PREFS_WALLPAPER_LIVE:return "live";
	default:return "auto";
	}
}

bool shell_prefs_ui_changed(const shell_prefs*old,const shell_prefs*new){
	if(!old||!new)return false;
	if(old->mode!=new->mode||old->watch_shape!=new->watch_shape||
		old->watch_input!=new->watch_input||old->theme!=new->theme||
		strcmp(old->theme_pack,new->theme_pack)||old->nav!=new->nav||
		old->wallpaper!=new->wallpaper||
		old->dpi!=new->dpi||old->gesture_sensitivity!=new->gesture_sensitivity||
		old->gesture_edge_width_dp!=new->gesture_edge_width_dp||
		old->gesture_handle_visible!=new->gesture_handle_visible||
		old->gesture_immersive!=new->gesture_immersive||
		old->cutout_x!=new->cutout_x||
		old->cutout_y!=new->cutout_y||old->cutout_w!=new->cutout_w||
		old->cutout_h!=new->cutout_h||
		old->rotation_locked!=new->rotation_locked||
		old->show_fps!=new->show_fps||
		old->overscan_left!=new->overscan_left||old->overscan_top!=new->overscan_top||
		old->overscan_right!=new->overscan_right||
		old->overscan_bottom!=new->overscan_bottom||
		old->lock_enabled!=new->lock_enabled||
		old->idle_lock_sec!=new->idle_lock_sec||
		strcmp(old->language,new->language)||
		strcmp(old->lock_pin_hash,new->lock_pin_hash))
		return true;
	return false;
}

int shell_prefs_parse_mode(const char*text,shell_prefs_mode*mode){
	if(!text||!mode){errno=EINVAL;return -1;}
	if(!strcmp(text,"auto"))*mode=SHELL_PREFS_MODE_AUTO;
	else if(!strcmp(text,"desktop"))*mode=SHELL_PREFS_MODE_DESKTOP;
	else if(!strcmp(text,"mobile"))*mode=SHELL_PREFS_MODE_MOBILE;
	else if(!strcmp(text,"handheld"))*mode=SHELL_PREFS_MODE_HANDHELD;
	else if(!strcmp(text,"eink"))*mode=SHELL_PREFS_MODE_EINK;
	else if(!strcmp(text,"tablet"))*mode=SHELL_PREFS_MODE_TABLET;
	else if(!strcmp(text,"watch"))*mode=SHELL_PREFS_MODE_WATCH;
	else if(!strcmp(text,"car"))*mode=SHELL_PREFS_MODE_CAR;
	else if(!strcmp(text,"tv"))*mode=SHELL_PREFS_MODE_TV;
	else{errno=EINVAL;return -1;}
	return 0;
}

int shell_prefs_parse_theme(const char*text,shell_prefs_theme*theme){
	if(!text||!theme){errno=EINVAL;return -1;}
	if(!strcmp(text,"dark"))*theme=SHELL_PREFS_THEME_DARK;
	else if(!strcmp(text,"light"))*theme=SHELL_PREFS_THEME_LIGHT;
	else if(!strcmp(text,"high-contrast"))*theme=SHELL_PREFS_THEME_HIGH_CONTRAST;
	else{errno=EINVAL;return -1;}
	return 0;
}

int shell_prefs_parse_nav(const char*text,shell_prefs_nav*nav){
	if(!text||!nav){errno=EINVAL;return -1;}
	if(!strcmp(text,"buttons"))*nav=SHELL_PREFS_NAV_BUTTONS;
	else if(!strcmp(text,"gestures"))*nav=SHELL_PREFS_NAV_GESTURES;
	else{errno=EINVAL;return -1;}
	return 0;
}

int shell_prefs_parse_wallpaper(const char*text,shell_prefs_wallpaper*wallpaper){
	if(!text||!wallpaper){errno=EINVAL;return -1;}
	if(!strcmp(text,"auto"))*wallpaper=SHELL_PREFS_WALLPAPER_AUTO;
	else if(!strcmp(text,"aurora"))*wallpaper=SHELL_PREFS_WALLPAPER_AURORA;
	else if(!strcmp(text,"dusk"))*wallpaper=SHELL_PREFS_WALLPAPER_DUSK;
	else if(!strcmp(text,"mist"))*wallpaper=SHELL_PREFS_WALLPAPER_MIST;
	else if(!strcmp(text,"solid"))*wallpaper=SHELL_PREFS_WALLPAPER_SOLID;
	else if(!strcmp(text,"live"))*wallpaper=SHELL_PREFS_WALLPAPER_LIVE;
	else{errno=EINVAL;return -1;}
	return 0;
}

int shell_prefs_store_pin(const char*pin,char*out,size_t out_size){
	int bus,r,saved;
	if(!pin||!out||out_size<7){errno=EINVAL;return -1;}
	if((bus=ipcbus_create())<0)return -1;
	r=conf_secret_set(bus,"/desktop/lock-pin",CONF_SECRET_PASSWORD,pin,strlen(pin));
	saved=errno;ipcbus_destroy(bus);errno=saved;
	if(!r)strcpy(out,"stored");
	return r;
}

bool shell_prefs_pin_matches(const shell_prefs*prefs,const char*pin){
	int bus;
	bool match=false;
	if(!prefs||!prefs->lock_pin_hash[0])return true;
	if(!pin)return false;
	if((bus=ipcbus_create())<0)return false;
	(void)conf_secret_verify(bus,"/desktop/lock-pin","pin",pin,&match);
	ipcbus_destroy(bus);return match;
}

int shell_prefs_remove_pin(void){
	int bus=ipcbus_create(),r,saved;
	if(bus<0)return -1;
	r=conf_secret_delete(bus,"/desktop/lock-pin");saved=errno;
	ipcbus_destroy(bus);
	if(r<0&&saved==ENOENT)return 0;
	errno=saved;return r;
}

static int shell_prefs_parse_unsigned(
	const char*value,unsigned long maximum,unsigned long*result
){
	char*end;
	if(!value||!value[0]||value[0]=='-'){errno=EINVAL;return -1;}
	errno=0;
	*result=strtoul(value,&end,10);
	if(errno||end==value||*end||*result>maximum){errno=EINVAL;return -1;}
	return 0;
}

static int shell_prefs_parse_signed(
	const char*value,long minimum,long maximum,long*result
){
	char*end;
	if(!value||!value[0]){errno=EINVAL;return -1;}
	errno=0;
	*result=strtol(value,&end,10);
	if(errno||end==value||*end||*result<minimum||*result>maximum){errno=EINVAL;return -1;}
	return 0;
}

static int shell_prefs_set_kv(
	shell_prefs*prefs,const char*key,const char*value,unsigned*seen
){
	unsigned long number;
	long signed_number;
	unsigned field;
	if(!prefs||!key||!value||!seen){errno=EINVAL;return -1;}
	if(!strcmp(key,"version")){
		field=1U<<0;
		if(*seen&field){errno=EEXIST;return -1;}
		if(shell_prefs_parse_unsigned(value,SHELL_PREFS_FORMAT_VERSION,&number)<0||
			number!=SHELL_PREFS_FORMAT_VERSION){errno=EINVAL;return -1;}
		*seen|=field;
		return 0;
	}
	field=0;
	if(!strcmp(key,"mode"))field=1U<<1;
	else if(!strcmp(key,"theme"))field=1U<<2;
	else if(!strcmp(key,"nav"))field=1U<<3;
	else if(!strcmp(key,"wallpaper"))field=1U<<4;
	else if(!strcmp(key,"dpi"))field=1U<<5;
	else if(!strcmp(key,"cutout_x"))field=1U<<6;
	else if(!strcmp(key,"cutout_y"))field=1U<<7;
	else if(!strcmp(key,"cutout_w"))field=1U<<8;
	else if(!strcmp(key,"cutout_h"))field=1U<<9;
	else if(!strcmp(key,"lock_enabled"))field=1U<<10;
	else if(!strcmp(key,"lock_pin_hash"))field=1U<<11;
	else if(!strcmp(key,"idle_lock_sec"))field=1U<<12;
	else if(!strcmp(key,"language"))field=1U<<13;
	else if(!strcmp(key,"theme_pack"))field=1U<<14;
	else if(!strcmp(key,"gesture_sensitivity"))field=1U<<15;
	else if(!strcmp(key,"gesture_edge_width_dp"))field=1U<<16;
	else if(!strcmp(key,"gesture_handle_visible"))field=1U<<17;
	else if(!strcmp(key,"gesture_immersive"))field=1U<<18;
	else if(!strcmp(key,"rotation_locked"))field=1U<<19;
	else if(!strcmp(key,"brightness"))field=1U<<20;
	else if(!strcmp(key,"pointer_speed"))field=1U<<21;
	else if(!strcmp(key,"show_fps"))field=1U<<22;
	else if(!strcmp(key,"overscan_left"))field=1U<<23;
	else if(!strcmp(key,"overscan_top"))field=1U<<24;
	else if(!strcmp(key,"overscan_right"))field=1U<<25;
	else if(!strcmp(key,"overscan_bottom"))field=1U<<26;
	else return 0;
	if(*seen&field){errno=EEXIST;return -1;}
	*seen|=field;
	if(!strcmp(key,"mode"))return shell_prefs_parse_mode(value,&prefs->mode);
	if(!strcmp(key,"watch_shape")){
		if(!strcmp(value,"square"))prefs->watch_shape=GUI_WATCH_SHAPE_SQUARE;
		else if(!strcmp(value,"round"))prefs->watch_shape=GUI_WATCH_SHAPE_ROUND;
		else{errno=EINVAL;return -1;}
		return 0;
	}
	if(!strcmp(key,"watch_input")){
		if(!strcmp(value,"touch"))prefs->watch_input=GUI_WATCH_INPUT_TOUCH;
		else if(!strcmp(value,"buttons"))prefs->watch_input=GUI_WATCH_INPUT_BUTTONS;
		else if(!strcmp(value,"mixed"))prefs->watch_input=GUI_WATCH_INPUT_MIXED;
		else{errno=EINVAL;return -1;}
		return 0;
	}
	if(!strcmp(key,"theme"))return shell_prefs_parse_theme(value,&prefs->theme);
	if(!strcmp(key,"theme_pack")){
		if(!shell_prefs_theme_pack_valid(value)){errno=EINVAL;return -1;}
		memcpy(prefs->theme_pack,value,strlen(value)+1);
		return 0;
	}
	if(!strcmp(key,"nav"))return shell_prefs_parse_nav(value,&prefs->nav);
	if(!strcmp(key,"gesture_sensitivity")){
		if(shell_prefs_parse_unsigned(value,2,&number)<0)return -1;
		prefs->gesture_sensitivity=(uint32_t)number;return 0;
	}
	if(!strcmp(key,"gesture_edge_width_dp")){
		if(shell_prefs_parse_unsigned(value,SHELL_PREFS_GESTURE_EDGE_MAX,&number)<0||
			number<SHELL_PREFS_GESTURE_EDGE_MIN){errno=EINVAL;return -1;}
		prefs->gesture_edge_width_dp=(uint32_t)number;return 0;
	}
	if(!strcmp(key,"gesture_handle_visible")||!strcmp(key,"gesture_immersive")){
		bool*target=!strcmp(key,"gesture_handle_visible")?
			&prefs->gesture_handle_visible:&prefs->gesture_immersive;
		if(!strcmp(value,"1")||!strcmp(value,"true"))*target=true;
		else if(!strcmp(value,"0")||!strcmp(value,"false"))*target=false;
		else{errno=EINVAL;return -1;}
		return 0;
	}
	if(!strcmp(key,"wallpaper"))return shell_prefs_parse_wallpaper(value,&prefs->wallpaper);
	if(!strcmp(key,"dpi")){
		if(shell_prefs_parse_unsigned(value,SHELL_PREFS_DPI_MAX,&number)<0||
			(number!=SHELL_PREFS_DPI_AUTO&&number<SHELL_PREFS_DPI_MIN)){errno=EINVAL;return -1;}
		prefs->dpi=(uint32_t)number;
		return 0;
	}
	if(!strcmp(key,"cutout_x")||!strcmp(key,"cutout_y")){
		if(shell_prefs_parse_signed(value,INT32_MIN,INT32_MAX,&signed_number)<0)return -1;
		if(!strcmp(key,"cutout_x"))prefs->cutout_x=(int32_t)signed_number;
		else prefs->cutout_y=(int32_t)signed_number;
		return 0;
	}
	if(!strcmp(key,"cutout_w")||!strcmp(key,"cutout_h")||!strcmp(key,"idle_lock_sec")){
		if(shell_prefs_parse_unsigned(value,100000,&number)<0)return -1;
		if(!strcmp(key,"cutout_w"))prefs->cutout_w=(uint32_t)number;
		else if(!strcmp(key,"cutout_h"))prefs->cutout_h=(uint32_t)number;
		else prefs->idle_lock_sec=(uint32_t)number;
		return 0;
	}
	if(!strcmp(key,"lock_enabled")){
		if(!strcmp(value,"1")||!strcmp(value,"true"))prefs->lock_enabled=true;
		else if(!strcmp(value,"0")||!strcmp(value,"false"))prefs->lock_enabled=false;
		else{errno=EINVAL;return -1;}
		return 0;
	}
	if(!strcmp(key,"rotation_locked")){
		if(!strcmp(value,"1")||!strcmp(value,"true"))prefs->rotation_locked=true;
		else if(!strcmp(value,"0")||!strcmp(value,"false"))prefs->rotation_locked=false;
		else{errno=EINVAL;return -1;}
		return 0;
	}
	if(!strcmp(key,"lock_pin_hash")){
		if(strlen(value)>=sizeof(prefs->lock_pin_hash)){errno=ENAMETOOLONG;return -1;}
		memcpy(prefs->lock_pin_hash,value,strlen(value)+1);
		return 0;
	}
	if(!strcmp(key,"language")){
		if(strlen(value)>=sizeof(prefs->language)){errno=ENAMETOOLONG;return -1;}
		memcpy(prefs->language,value,strlen(value)+1);
		return 0;
	}
	if(!strncmp(key,"overscan_",9)){
		if(shell_prefs_parse_unsigned(value,SHELL_PREFS_OVERSCAN_MAX,&number)<0)return -1;
		if(!strcmp(key,"overscan_left"))prefs->overscan_left=(uint32_t)number;
		else if(!strcmp(key,"overscan_top"))prefs->overscan_top=(uint32_t)number;
		else if(!strcmp(key,"overscan_right"))prefs->overscan_right=(uint32_t)number;
		else prefs->overscan_bottom=(uint32_t)number;
		return 0;
	}
	if(!strcmp(key,"brightness")){
		if(shell_prefs_parse_unsigned(value,SHELL_PREFS_BRIGHTNESS_MAX,&number)<0||
			number<SHELL_PREFS_BRIGHTNESS_MIN){errno=EINVAL;return -1;}
		prefs->brightness=(uint32_t)number;
		return 0;
	}
	if(!strcmp(key,"pointer_speed")){
		if(shell_prefs_parse_unsigned(value,SHELL_PREFS_POINTER_SPEED_MAX,&number)<0||
			number<SHELL_PREFS_POINTER_SPEED_MIN){errno=EINVAL;return -1;}
		prefs->pointer_speed=(uint32_t)number;
		return 0;
	}
	if(!strcmp(key,"show_fps")){
		if(!strcmp(value,"1")||!strcmp(value,"true"))prefs->show_fps=true;
		else if(!strcmp(value,"0")||!strcmp(value,"false"))prefs->show_fps=false;
		else{errno=EINVAL;return -1;}
		return 0;
	}
	return 0;
}

static int shell_prefs_load_config(shell_prefs*prefs){
	ipcbus_value*value=NULL;
	shell_prefs parsed;
	unsigned seen=0;
	int bus,r=-1,saved;
	if((bus=ipcbus_create())<0)return -1;
	if(conf_get(bus,CONF_NAMESPACE_SYSTEM,SHELL_PREFS_CONFIG_PATH,&value)<0){
		if(errno==ENOENT){shell_prefs_init(prefs);r=0;}
		goto done;
	}
	if(ipcbus_value_type(value)!=IPCBUS_TYPE_MAP){errno=EINVAL;goto done;}
	shell_prefs_init(&parsed);
	for(size_t i=0;i<ipcbus_value_count(value);i++){
		const char*key=ipcbus_value_key_at(value,i),*text;
		ipcbus_value*field=ipcbus_value_get(value,key);
		char number[32];
		size_t n;
		int64_t integer;
		bool boolean;
		text=ipcbus_value_as_string(field,&n);
		if(text){
			if(memchr(text,0,n)){errno=EINVAL;goto done;}
		}else if(ipcbus_value_as_int(field,&integer)){
			snprintf(number,sizeof(number),"%lld",(long long)integer);text=number;
		}else if(ipcbus_value_as_bool(field,&boolean))text=boolean?"true":"false";
		else{errno=EINVAL;goto done;}
		if(shell_prefs_set_kv(&parsed,key,text,&seen)<0)goto done;
	}
	if(!(seen&(1U<<14)))
		strcpy(parsed.theme_pack,shell_prefs_theme_pack_default(parsed.theme));
	bool pending = false;
	if (conf_secret_migration_pending(bus, &pending) < 0 &&
	    errno != EACCES && errno != EPERM)
		goto done;
	if (pending) {
		parsed.lock_enabled = true;
		strcpy(parsed.lock_pin_hash, "stored");
	}
	*prefs=parsed;
	r=0;
done:
	saved=errno;
	ipcbus_value_free(value);
	ipcbus_destroy(bus);
	if(r<0)errno=saved;
	return r;
}

int shell_prefs_load(shell_prefs*prefs,const char*path){
	FILE*file;
	shell_prefs parsed;
	char line[512];
	unsigned seen=0;
	const char*source=path&&path[0]?path:SHELL_PREFS_PATH_DEFAULT;
	if(!prefs){errno=EINVAL;return -1;}
	if(!path||!path[0])return shell_prefs_load_config(prefs);
	if(!source[0]){errno=EINVAL;return -1;}
	shell_prefs_init(&parsed);
	file=fopen(source,"r");
	if(!file){
		if(errno==ENOENT){
			*prefs=parsed;
			return 0;
		}
		return -1;
	}
	while(fgets(line,sizeof(line),file)){
		char*eq,*value,*newline;
		if(!strchr(line,'\n')&&!feof(file)){
			(void)fclose(file);
			errno=EOVERFLOW;
			goto fail;
		}
		newline=strchr(line,'\n');
		if(newline)*newline=0;
		newline=strchr(line,'\r');
		if(newline)*newline=0;
		if(!line[0]||line[0]=='#')continue;
		eq=strchr(line,'=');
		if(!eq||eq==line){
			(void)fclose(file);
			errno=EINVAL;
			goto fail;
		}
		*eq=0;
		value=eq+1;
		if(shell_prefs_set_kv(&parsed,line,value,&seen)<0){
			int saved=errno;
			(void)fclose(file);
			errno=saved;
			goto fail;
		}
	}
	if(ferror(file)){
		int saved=errno?errno:EIO;
		(void)fclose(file);
		errno=saved;
		goto fail;
	}
	if(fclose(file)<0)goto fail;
	if(!(seen&(1U<<14)))
		strcpy(parsed.theme_pack,shell_prefs_theme_pack_default(parsed.theme));
	if(parsed.lock_pin_hash[0]&&strcmp(parsed.lock_pin_hash,"stored")){
		int bus=ipcbus_create(),r,saved;
		if(bus<0)goto fail;
		r=conf_secret_import_pin(bus,parsed.lock_pin_hash);saved=errno;
		ipcbus_destroy(bus);
		if(r<0){errno=saved;goto fail;}
		explicit_bzero(parsed.lock_pin_hash,sizeof(parsed.lock_pin_hash));
		strcpy(parsed.lock_pin_hash,"stored");
		if(shell_prefs_save(&parsed,source)<0)goto fail;
	}
	*prefs=parsed;
	explicit_bzero(line,sizeof(line));
	return 0;
fail:
	explicit_bzero(&parsed,sizeof(parsed));explicit_bzero(line,sizeof(line));return -1;
}

static int shell_prefs_validate(const shell_prefs*prefs){
	if(!prefs||prefs->mode>SHELL_PREFS_MODE_TV||
		prefs->overscan_left>SHELL_PREFS_OVERSCAN_MAX||
		prefs->overscan_top>SHELL_PREFS_OVERSCAN_MAX||
		prefs->overscan_right>SHELL_PREFS_OVERSCAN_MAX||
		prefs->overscan_bottom>SHELL_PREFS_OVERSCAN_MAX||
		prefs->theme>SHELL_PREFS_THEME_HIGH_CONTRAST||
		!shell_prefs_theme_pack_valid(prefs->theme_pack)||
		prefs->nav>SHELL_PREFS_NAV_GESTURES||
		prefs->wallpaper>SHELL_PREFS_WALLPAPER_LIVE||
		prefs->wallpaper>SHELL_PREFS_WALLPAPER_SOLID||
		prefs->gesture_sensitivity>2||
		prefs->gesture_edge_width_dp<SHELL_PREFS_GESTURE_EDGE_MIN||
		prefs->gesture_edge_width_dp>SHELL_PREFS_GESTURE_EDGE_MAX||
		(prefs->dpi!=SHELL_PREFS_DPI_AUTO&&(prefs->dpi<SHELL_PREFS_DPI_MIN||prefs->dpi>SHELL_PREFS_DPI_MAX))||
		prefs->brightness<SHELL_PREFS_BRIGHTNESS_MIN||
		prefs->brightness>SHELL_PREFS_BRIGHTNESS_MAX||
		prefs->pointer_speed<SHELL_PREFS_POINTER_SPEED_MIN||
		prefs->pointer_speed>SHELL_PREFS_POINTER_SPEED_MAX||
		strnlen(prefs->lock_pin_hash,sizeof(prefs->lock_pin_hash))>=sizeof(prefs->lock_pin_hash)||
		strnlen(prefs->language,sizeof(prefs->language))>=sizeof(prefs->language)){
		errno=EINVAL;
		return -1;
	}
	if(prefs->lock_pin_hash[0]&&strcmp(prefs->lock_pin_hash,"stored")){errno=EINVAL;return -1;}
	return 0;
}

bool shell_prefs_gesture_handle_shown(
	const shell_prefs*prefs,bool navigation_handle_visible
){
	return prefs&&prefs->nav==SHELL_PREFS_NAV_GESTURES&&
		prefs->gesture_handle_visible&&navigation_handle_visible;
}

static int shell_prefs_save_config(const shell_prefs*prefs){
	ipcbus_value*value;
	char path[CONF_PATH_MAX];
	int bus,r=-1,saved;
	if(shell_prefs_validate(prefs)<0)return -1;
	if(!(value=ipcbus_value_map()))return -1;
	if(ipcbus_value_set(value,"mode",ipcbus_value_string(shell_prefs_mode_name(prefs->mode)))<0||
		ipcbus_value_set(value,"watch_shape",ipcbus_value_string(gui_watch_shape_name(prefs->watch_shape)))<0||
		ipcbus_value_set(value,"watch_input",ipcbus_value_string(gui_watch_input_name(prefs->watch_input)))<0||
		ipcbus_value_set(value,"theme",ipcbus_value_string(shell_prefs_theme_name(prefs->theme)))<0||
		ipcbus_value_set(value,"theme_pack",ipcbus_value_string(prefs->theme_pack))<0||
		ipcbus_value_set(value,"nav",ipcbus_value_string(shell_prefs_nav_name(prefs->nav)))<0||
		ipcbus_value_set(value,"gesture_sensitivity",ipcbus_value_int(prefs->gesture_sensitivity))<0||
		ipcbus_value_set(value,"gesture_edge_width_dp",ipcbus_value_int(prefs->gesture_edge_width_dp))<0||
		ipcbus_value_set(value,"gesture_handle_visible",ipcbus_value_bool(prefs->gesture_handle_visible))<0||
		ipcbus_value_set(value,"gesture_immersive",ipcbus_value_bool(prefs->gesture_immersive))<0||
		ipcbus_value_set(value,"wallpaper",ipcbus_value_string(shell_prefs_wallpaper_name(prefs->wallpaper)))<0||
		ipcbus_value_set(value,"dpi",ipcbus_value_int(prefs->dpi))<0||
		ipcbus_value_set(value,"cutout_x",ipcbus_value_int(prefs->cutout_x))<0||
		ipcbus_value_set(value,"cutout_y",ipcbus_value_int(prefs->cutout_y))<0||
		ipcbus_value_set(value,"cutout_w",ipcbus_value_int(prefs->cutout_w))<0||
		ipcbus_value_set(value,"cutout_h",ipcbus_value_int(prefs->cutout_h))<0||
		ipcbus_value_set(value,"rotation_locked",ipcbus_value_bool(prefs->rotation_locked))<0||
		ipcbus_value_set(value,"lock_enabled",ipcbus_value_bool(prefs->lock_enabled))<0||
		ipcbus_value_set(value,"lock_pin_hash",ipcbus_value_string(prefs->lock_pin_hash))<0||
		ipcbus_value_set(value,"idle_lock_sec",ipcbus_value_int(prefs->idle_lock_sec))<0||
		ipcbus_value_set(value,"language",ipcbus_value_string(prefs->language[0]?prefs->language:GUI_I18N_DEFAULT_LOCALE))<0||
		ipcbus_value_set(value,"brightness",ipcbus_value_int(prefs->brightness))<0||
		ipcbus_value_set(value,"pointer_speed",ipcbus_value_int(prefs->pointer_speed))<0||
		ipcbus_value_set(value,"show_fps",ipcbus_value_bool(prefs->show_fps))<0||
		ipcbus_value_set(value,"overscan_left",ipcbus_value_int(prefs->overscan_left))<0||
		ipcbus_value_set(value,"overscan_top",ipcbus_value_int(prefs->overscan_top))<0||
		ipcbus_value_set(value,"overscan_right",ipcbus_value_int(prefs->overscan_right))<0||
		ipcbus_value_set(value,"overscan_bottom",ipcbus_value_int(prefs->overscan_bottom))<0)
		goto done;
	if((bus=ipcbus_create())<0)goto done;
	r=0;
	for(size_t index=0;index<ipcbus_value_count(value);index++){
		const char*key=ipcbus_value_key_at(value,index);
		int length;
		if(!key){errno=EPROTO;r=-1;break;}
		length=snprintf(path,sizeof(path),"%s/%s",SHELL_PREFS_CONFIG_PATH,key);
		if(length<0||(size_t)length>=sizeof(path)){errno=ENAMETOOLONG;r=-1;break;}
		if(conf_set(bus,CONF_NAMESPACE_SYSTEM,path,ipcbus_value_get(value,key))<0){r=-1;break;}
	}
	saved=errno;
	ipcbus_destroy(bus);
	errno=saved;
done:
	saved=errno;
	ipcbus_value_free(value);
	if(r<0)errno=saved;
	return r;
}

int shell_prefs_watch(int bus,ipcbus_event_cb callback,void*userdata){
	return conf_watch(bus,CONF_NAMESPACE_SYSTEM,callback,userdata);
}

bool shell_prefs_changed(const ipcbus_message*message){
	return conf_changed(message,SHELL_PREFS_CONFIG_PATH);
}

int shell_prefs_save(const shell_prefs*prefs,const char*path){
	FILE*file;
	char*temporary;
	const char*destination=path&&path[0]?path:SHELL_PREFS_PATH_DEFAULT;
	size_t destination_length,temporary_size;
	int fd,saved;
	ssize_t written;
	if(!prefs){errno=EINVAL;return -1;}
	if(!path||!path[0])return shell_prefs_save_config(prefs);
	if(!destination[0]||shell_prefs_validate(prefs)<0)return -1;
	destination_length=strlen(destination);
	if(destination_length>SHELL_PREFS_PATH_MAX-sizeof(".tmp.XXXXXX")){
		errno=ENAMETOOLONG;
		return -1;
	}
	temporary_size=destination_length+sizeof(".tmp.XXXXXX");
	temporary=malloc(temporary_size);
	if(!temporary){
		errno=ENOMEM;
		return -1;
	}
	if(snprintf(temporary,temporary_size,"%s.tmp.XXXXXX",destination)<0){
		free(temporary);
		errno=EOVERFLOW;
		return -1;
	}
	fd=mkstemp(temporary);
	if(fd<0){
		saved=errno;
		free(temporary);
		errno=saved;
		return -1;
	}
	file=fdopen(fd,"w");
	if(!file){
		saved=errno;
		(void)close(fd);
		(void)unlink(temporary);
		free(temporary);
		errno=saved;
		return -1;
	}
	written=fprintf(
		file,
		"version=%u\n"
		"mode=%s\n"
		"watch_shape=%s\n"
		"watch_input=%s\n"
		"theme=%s\n"
		"theme_pack=%s\n"
		"nav=%s\n"
		"gesture_sensitivity=%u\n"
		"gesture_edge_width_dp=%u\n"
		"gesture_handle_visible=%u\n"
		"gesture_immersive=%u\n"
		"wallpaper=%s\n"
		"dpi=%u\n"
		"cutout_x=%d\n"
		"cutout_y=%d\n"
		"cutout_w=%u\n"
		"cutout_h=%u\n"
		"rotation_locked=%u\n"
		"lock_enabled=%u\n"
		"lock_pin_hash=%s\n"
		"idle_lock_sec=%u\n"
		"language=%s\n"
		"brightness=%u\n"
		"pointer_speed=%u\n"
		"show_fps=%u\n"
		"overscan_left=%u\n"
		"overscan_top=%u\n"
		"overscan_right=%u\n"
		"overscan_bottom=%u\n",
		(unsigned)SHELL_PREFS_FORMAT_VERSION,
		shell_prefs_mode_name(prefs->mode),
		gui_watch_shape_name(prefs->watch_shape),
		gui_watch_input_name(prefs->watch_input),
		shell_prefs_theme_name(prefs->theme),
		prefs->theme_pack,
		shell_prefs_nav_name(prefs->nav),
		(unsigned)prefs->gesture_sensitivity,
		(unsigned)prefs->gesture_edge_width_dp,
		prefs->gesture_handle_visible?1U:0U,
		prefs->gesture_immersive?1U:0U,
		shell_prefs_wallpaper_name(prefs->wallpaper),
		(unsigned)prefs->dpi,
		(int)prefs->cutout_x,
		(int)prefs->cutout_y,
		(unsigned)prefs->cutout_w,
		(unsigned)prefs->cutout_h,
		prefs->rotation_locked?1U:0U,
		prefs->lock_enabled?1U:0U,
		prefs->lock_pin_hash,
		(unsigned)prefs->idle_lock_sec,
		prefs->language[0]?prefs->language:GUI_I18N_DEFAULT_LOCALE,
		(unsigned)prefs->brightness,
		(unsigned)prefs->pointer_speed,
		prefs->show_fps?1U:0U,
		(unsigned)prefs->overscan_left,
		(unsigned)prefs->overscan_top,
		(unsigned)prefs->overscan_right,
		(unsigned)prefs->overscan_bottom
	);
	if(written<0||fflush(file)<0||fsync(fileno(file))<0){
		saved=errno?errno:EIO;
		(void)fclose(file);
		(void)unlink(temporary);
		free(temporary);
		errno=saved;
		return -1;
	}
	if(fclose(file)<0){
		saved=errno?errno:EIO;
		(void)unlink(temporary);
		free(temporary);
		errno=saved;
		return -1;
	}
	if(rename(temporary,destination)<0){
		saved=errno;
		(void)unlink(temporary);
		free(temporary);
		errno=saved;
		return -1;
	}
	free(temporary);
	return 0;
}
