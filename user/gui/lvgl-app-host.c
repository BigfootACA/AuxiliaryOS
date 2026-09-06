/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<gui/lvgl-app-host.h>
#include<gui/i18n.h>
#include<gui/lvgl-fonts.h>
#include<gui/shell-prefs.h>
#include<errno.h>
#include<signal.h>
#include<stdio.h>
#include<string.h>

static volatile int aux_lv_app_stopping;

typedef struct aux_lv_app_observer_state aux_lv_app_observer_state;

struct aux_lv_app_observer_state{
	const struct aux_lv_app_host*host;
	int error;
	bool redraw;
	bool quit;
};

static void aux_lv_app_signal(int signal_number){
	(void)signal_number;
	aux_lv_app_stopping=1;
}

static void aux_lv_app_observe(
	void*opaque,aux_lv_window*window,const struct window_event*event
){
	aux_lv_app_observer_state*state=opaque;
	int result;
	(void)window;
	if(!state||!state->host||!state->host->event||state->error||state->quit)
		return;
	result=state->host->event(event,state->host->opaque);
	if(result<0)state->error=errno?:EIO;
	else if(result==AUX_LV_APP_EVENT_REDRAW)state->redraw=true;
	else if(result==AUX_LV_APP_EVENT_QUIT)state->quit=true;
}

static void aux_lv_app_quiet_textareas(lv_obj_t*obj){
	uint32_t index,count;
	if(!obj)return;
#if LV_USE_TEXTAREA
	if(lv_obj_check_type(obj,&lv_textarea_class)){
		lv_obj_set_style_anim_duration(obj,0,LV_PART_CURSOR);
		return;
	}
#endif
	count=lv_obj_get_child_count(obj);
	for(index=0;index<count;index++)
		aux_lv_app_quiet_textareas(lv_obj_get_child(obj,index));
}

static int aux_lv_app_present_now(
	const struct aux_lv_app_host*host,aux_lv_window*window,lv_obj_t*screen
){
	gui_window_client*client;
	lv_display_t*display;
	uint32_t*fb;
	uint32_t width,height;
	if(!host||!window||!screen){
		errno=EINVAL;
		return -1;
	}
	client=aux_lv_window_client(window);
	if(!client||!client->info_valid){
		errno=EINVAL;
		return -1;
	}
	display=lv_obj_get_display(screen);
	lv_anim_delete_all();
	aux_lv_app_quiet_textareas(screen);
	aux_lv_tick(16);
	if(display){
		lv_display_delete_refr_timer(display);
		if(!host->blit)lv_obj_update_layout(screen);
	}
	fb=(uint32_t*)gui_window_client_pixels(client);
	width=client->info.width;
	height=client->info.height;
	if(!width||!height||width>2048U||height>2048U){
		errno=EINVAL;
		return -1;
	}
	fprintf(stderr,"lvgl-app: blit %ux%u\n",width,height);
	if(fb){
		if(host->blit)host->blit(fb,width,height,host->opaque);
		else aux_lv_blit_ttf_obj_tree(fb,width,height,screen);
	}
	fprintf(stderr,"lvgl-app: blit done\n");
	return aux_lv_window_present_full(window);
}

static void aux_lv_app_rebuild(
	const struct aux_lv_app_host*host,aux_lv_window*window,lv_obj_t*screen
){
	(void)aux_lv_fonts_init();
	lv_obj_clean(screen);
	lv_obj_set_style_bg_color(screen,lv_color_hex(0x1e2430),0);
	lv_obj_set_style_bg_opa(screen,LV_OPA_COVER,0);
	{
		lv_display_t*display=lv_obj_get_display(screen);
		if(display)lv_display_enable_invalidation(display,false);
		host->build(screen,host->opaque);
		if(display)lv_display_enable_invalidation(display,false);
	}
	(void)aux_lv_app_present_now(host,window,screen);
}

int aux_lv_app_run(const struct aux_lv_app_host*host){
	struct aux_lv_window_create create;
	aux_lv_app_observer_state observer={.host=host};
	shell_prefs prefs;
	aux_lv_window*window;
	gui_window_client*client;
	lv_obj_t*screen;
	uint64_t rendered_generation;
	int result=1;
	if(!host||!host->title||!host->width||!host->height||!host->build){
		errno=EINVAL;
		return -1;
	}
	aux_lv_app_stopping=0;
	if(signal(SIGINT,aux_lv_app_signal)==SIG_ERR||
		signal(SIGTERM,aux_lv_app_signal)==SIG_ERR)return -1;
	shell_prefs_init(&prefs);
	(void)shell_prefs_load(&prefs,NULL);
	gui_i18n_init_from_prefs(&prefs);
	create=(struct aux_lv_window_create){
		.output=host->output,
		.x=host->x,
		.y=host->y,
		.width=host->width,
		.height=host->height,
		.dpi=host->dpi?host->dpi:prefs.dpi,
		.title=gui_i18n_tr(host->title),
		.decorated=true,
		.disable_cursor=true,
		.partial_flush=true,
		.start_hidden=true,
		.event_observer=aux_lv_app_observe,
		.event_opaque=&observer,
	};
	window=aux_lv_window_create(&create);
	if(!window)return -1;
	setvbuf(stderr,NULL,_IONBF,0);
	fprintf(stderr,"lvgl-app: created %s id=%u\n",host->title,aux_lv_window_id(window));
	screen=(lv_obj_t*)aux_lv_window_screen(window);
	if(!screen){
		aux_lv_window_destroy(window);
		errno=EINVAL;
		return -1;
	}
	aux_lv_window_set_refresh(window,false);
	(void)aux_lv_fonts_init();
	lv_obj_set_style_bg_color(screen,lv_color_hex(0x1e2430),0);
	lv_obj_set_style_bg_opa(screen,LV_OPA_COVER,0);
	{
		lv_display_t*display=lv_obj_get_display(screen);
		if(display)lv_display_enable_invalidation(display,false);
		host->build(screen,host->opaque);
		if(display)lv_display_enable_invalidation(display,false);
	}
	fprintf(stderr,"lvgl-app: built %s\n",host->title);
	if(aux_lv_app_present_now(host,window,screen)<0){
		int saved=errno;
		aux_lv_window_destroy(window);
		errno=saved;
		return -1;
	}
	client=aux_lv_window_client(window);
	rendered_generation=client->mapped_info.generation;
	(void)gui_window_client_set_visible(aux_lv_window_client(window),true,1);
	fprintf(stderr,"lvgl-app: first present %s\n",host->title);
	if(host->once){
		result=0;
	}else{
		int32_t click_x=0,click_y=0;
		while(!aux_lv_app_stopping){
			if(aux_lv_window_idle(window,50)<0){result=-1;break;}
			client=aux_lv_window_client(window);
			if(client->mapped_info.generation!=rendered_generation)
				observer.redraw=true;
			if(observer.error){errno=observer.error;result=-1;break;}
			if(observer.quit){result=0;break;}
			if(observer.redraw){
				observer.redraw=false;
				if(aux_lv_app_present_now(host,window,screen)<0){result=-1;break;}
				rendered_generation=client->mapped_info.generation;
			}
			if(host->click&&aux_lv_window_take_click(window,&click_x,&click_y)){
				if(host->click(click_x,click_y,host->opaque))
					(void)aux_lv_app_present_now(host,window,screen);
			}
			if(gui_i18n_sync_prefs(NULL)){
				if(gui_window_client_set_title(
					aux_lv_window_client(window),gui_i18n_tr(host->title)
				)<0)break;
				aux_lv_app_rebuild(host,window,screen);
			}
			result=0;
		}
	}
	{
		int saved=errno;
		aux_lv_window_destroy(window);
		if(result<0)errno=saved;
	}
	return result;
}
