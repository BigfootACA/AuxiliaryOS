/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<gui/lvgl-app-host.h>
#include<gui/i18n.h>
#include<gui/lvgl-fonts.h>
#include<gui/lvgl-material.h>
#include<gui/lvgl-nav.h>
#include<gui/saved-state.h>
#include<gui/session.h>
#include<gui/shell-prefs.h>
#include<gui/theme-pack.h>
#include<gui/tv-shell.h>
#include<gui/bus.h>
#include<gui/wm-client.h>
#include<display/lv_display_private.h>
#include<errno.h>
#include<unistd.h>
#include<linux/input-event-codes.h>
#include<signal.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>

static volatile int aux_lv_app_stopping;
static volatile int aux_lv_app_redrawing;

typedef struct aux_lv_app_observer_state aux_lv_app_observer_state;

#define AUX_LV_APP_TURN_MS 1000U

struct aux_lv_app_observer_state{
	const struct aux_lv_app_host*host;
	int error;
	bool redraw;
	bool redraw_full;
	bool quit;
	bool back;
	bool close_request;
	bool presented;
	uint64_t presented_generation;
	bool back_commit;
	uint64_t back_gesture;
	uint64_t back_revision;
	bool save_due;
};

static void aux_lv_app_signal(int signal_number){
	(void)signal_number;
	aux_lv_app_stopping=1;
	gui_window_interrupt();
}

void aux_lv_app_request_quit(void){
	aux_lv_app_stopping=1;
	gui_window_interrupt();
}

void aux_lv_app_request_redraw(void){
	aux_lv_app_redrawing=1;
	gui_window_interrupt();
}

/* The loop sleeps until something happens; this timer is for what cannot tell it. */
static void aux_lv_app_turn(lv_timer_t*timer){
	(void)timer;
}

static void aux_lv_app_observe(
	void*opaque,aux_lv_window*window,const struct window_event*event
){
	aux_lv_app_observer_state*state=opaque;
	int result;
	(void)window;
	if(!state||!state->host)return;
	if (event->type == WINDOW_EVENT_ACTIVITY) {
		if (state->host->activity_changed)
			state->host->activity_changed(event->activity.state,
						      state->host->opaque);
		if (event->activity.state == WINDOW_ACTIVITY_PAUSED ||
		    event->activity.state == WINDOW_ACTIVITY_STOPPED)
			state->save_due = true,gui_window_interrupt();
	}
	if(event->type!=WINDOW_EVENT_ACTIVITY&&(state->error||state->quit))return;
	if(event->type==WINDOW_EVENT_CLOSE_REQUEST){
		state->close_request=true,gui_window_interrupt();
		return;
	}
	/* Back is the host's to answer, after the input that came with it. */
	if(event->type==WINDOW_EVENT_KEYBOARD_KEY&&event->input.input_type==EV_KEY&&
		event->input.input_code==KEY_BACK){
		if(event->input.input_value==1)state->back=true,gui_window_interrupt();
		return;
	}
	if(event->type==WINDOW_EVENT_GESTURE&&
		event->gesture.action==WINDOW_GESTURE_ACTION_BACK_COMMIT){
		state->back_commit=true;
		state->back_gesture=event->gesture.gesture;
		state->back_revision=event->gesture.revision;
		gui_window_interrupt();
	}
	if(!state->host->event)return;
	result=state->host->event(event,state->host->opaque);
	/* Handlers that only know pointer input get a pen stroke as one too. */
	struct window_event pen;
	if(result>=0&&result!=AUX_LV_APP_EVENT_QUIT&&gui_window_event_stylus_input(
		event,WINDOW_EVENT_POINTER_BUTTON,WINDOW_EVENT_POINTER_MOTION,
		WINDOW_EVENT_POINTER_BUTTON,WINDOW_EVENT_POINTER_CANCEL,&pen
	)){
		pen.flags|=WINDOW_EVENT_SYNTHETIC;
		int second=state->host->event(&pen,state->host->opaque);
		if(second!=AUX_LV_APP_EVENT_NONE)result=second;
	}
	if(result!=AUX_LV_APP_EVENT_NONE)gui_window_interrupt();
	if(result<0)state->error=errno?:EIO;
	else if (result == AUX_LV_APP_EVENT_REDRAW) {
		state->redraw = true;
		aux_lv_window_consume_input(window);
	} else if (result == AUX_LV_APP_EVENT_CONSUMED)
		aux_lv_window_consume_input(window);
	else if (result == AUX_LV_APP_EVENT_QUIT)
		state->quit = true;
}

static void aux_lv_app_presented(
	void*opaque,aux_lv_window*window,uint64_t frame
){
	aux_lv_app_observer_state*state=opaque;
	gui_window_client *client;

	if(!state||!state->host)return;
	client = window ? aux_lv_window_client(window) : NULL;
	if (client && client->mapping)
		state->presented_generation = client->mapped_info.generation;
	if(!state->presented){
		state->presented=true;
		gui_window_interrupt();
		fprintf(stdout,"lvgl-app: first present %s\n",state->host->title);
	}
	if(state->host->present)state->host->present(frame,state->host->opaque);
}

/*
 * Back the app had no step for: on a phone the window goes to the background
 * and stays in recents. True when the app asked to quit instead.
 */
static enum aux_lv_app_back_result aux_lv_app_back(
	const struct aux_lv_app_host*host,aux_lv_window*window,const shell_prefs*prefs
){
	const gui_window_caps*caps=&aux_lv_window_client(window)->caps;
	lv_display_t *display = aux_lv_window_display(window);
	char path[GUI_WINDOW_PATH_MAX];
	if (aux_m3_handle_back(display))
		return AUX_LV_APP_BACK_HANDLED;
	if (aux_m3_nav_handle_back(display))
		return AUX_LV_APP_BACK_HANDLED;
	switch(host->back?host->back(host->opaque):AUX_LV_APP_BACK_UNHANDLED){
	case AUX_LV_APP_BACK_HANDLED:return AUX_LV_APP_BACK_HANDLED;
	case AUX_LV_APP_BACK_QUIT:return AUX_LV_APP_BACK_QUIT;
	default:break;
	}
	if(!shell_prefs_mode_is_mobile(prefs->mode,caps->width,caps->height))
		return AUX_LV_APP_BACK_UNHANDLED;
	if(gui_wm_client_path(host->output,path,sizeof(path))==0)
		(void)gui_wm_client_minimize(path,aux_lv_window_id(window),0);
	/* The host's default background action is itself a consumed Back. */
	return AUX_LV_APP_BACK_HANDLED;
}

/*
 * The manager shows the window with its frame, or over the whole output; without one, the window shows itself.
 * The kernel refuses that to an App under a manager: what the manager answered is then the error to tell.
 */
static int aux_lv_app_show(const struct aux_lv_app_host*host,aux_lv_window*window){
	char path[GUI_WINDOW_PATH_MAX];
	gui_window_client*client=aux_lv_window_client(window);
	gui_window_info info;
	uint32_t id=aux_lv_window_id(window);
	int r;
	if(host->window_ops)r=gui_window_client_set_visible(client,true,1);
	else{
		if(gui_wm_client_path(host->output,path,sizeof(path))<0)return -1;
		if(host->fullscreen&&!geteuid())r=gui_wm_client_show_fullscreen(path,id);
		else{
			r=gui_wm_client_show(path,id);
			if(!r&&host->fullscreen)r=gui_wm_client_show_fullscreen(path,id);
		}
		if(r<0){
			int saved=errno;
			r=gui_window_client_set_visible(client,true,1);
			if(r<0)errno=saved;
		}
	}
	if(r==0&&gui_window_client_get_info(client,&info)==0)
		(void)gui_window_client_set_navigation(client,host->fullscreen,
			info.navigation_handle_visible,
			host->back != NULL ||
			aux_m3_nav_active(aux_lv_window_display(window)),
			info.navigation_epoch,info.navigation_revision);
	return r;
}

static int aux_lv_app_present_now(aux_lv_window *window, lv_obj_t *screen,
				  bool force_full)
{
	gui_window_client *client;
	lv_display_t *display;

	if (!window || !screen) {
		errno = EINVAL;
		return -1;
	}
	client = aux_lv_window_client(window);
	if (!client || !client->mapping) {
		errno = EINVAL;
		return -1;
	}
	display = lv_obj_get_display(screen);
	if (display) {
		if (force_full)
			lv_obj_invalidate(screen);
		else if (!display->inv_p)
			return aux_lv_window_present(window);
		lv_refr_now(display);
	}
	return aux_lv_window_present(window);
}

/*
 * Follow the saved shell theme so a light or high-contrast desktop does not
 * leave every LVGL application painted dark.
 */
static aux_theme_pack*aux_lv_app_load_pack(const shell_prefs*prefs){
	aux_theme_pack*pack=aux_theme_pack_load(prefs->theme_pack);
	if(pack)return pack;
	int saved=errno;
	const char*fallback=shell_prefs_theme_pack_default(prefs->theme);
	fprintf(stderr,"theme: %s: %s\n",prefs->theme_pack,strerror(saved));
	if(strcmp(fallback,prefs->theme_pack)&&(pack=aux_theme_pack_load(fallback)))return pack;
	errno=saved;
	return NULL;
}

static void aux_lv_app_apply_theme(
	lv_obj_t*screen,const aux_theme_pack*pack,shell_prefs_theme kind
){
	lv_display_t*display=screen?lv_obj_get_display(screen):NULL;
	if(!display)return;
	if(!(pack?aux_m3_theme_init_pack(display,pack):aux_m3_theme_init(display,kind)))return;
	aux_lv_fonts_apply(display);
	/* The screen took its styles when it was made; give it the new theme's. */
	lv_theme_apply(screen);
}

static void aux_lv_app_build(
	const struct aux_lv_app_host*host,lv_obj_t*screen,const aux_theme_pack*pack
){
	lv_display_t*display=lv_obj_get_display(screen);
	if(display)lv_display_enable_invalidation(display,false);
	/* The theme lies below what the application styles itself, now and later. */
	aux_css_set_base(pack?aux_theme_pack_sheet(pack):NULL);
	host->build(screen,host->opaque);
	if(display)lv_display_enable_invalidation(display,true);
	if(aux_css_apply_base(screen)<0)
		fprintf(stderr,"theme: %s: CSS apply failed: %s\n",
			aux_theme_pack_id(pack),strerror(errno));
}

static void aux_lv_app_cleanup(const struct aux_lv_app_host*host){
	if(host->cleanup)host->cleanup(host->opaque);
}

static uint64_t aux_lv_app_env_u64(const char *name, uint64_t fallback)
{
	const char *text = getenv(name);
	char *end = NULL;
	unsigned long long value;

	if (!text || !text[0])
		return fallback;
	errno = 0;
	value = strtoull(text, &end, 10);
	if (errno || !end || *end || !value)
		return fallback;
	return (uint64_t)value;
}

static void aux_lv_app_state_restore(
	const struct aux_lv_app_host *host, const char *app_key,
	uint64_t task_id, uint64_t activity_id, uint64_t *revision
)
{
	ipcbus_value *state = NULL;
	bool found = false;

	if (!host || host->state_schema <= 0 || !host->restore_state ||
	    host->window_ops || !app_key || !app_key[0])
		return;
	if (gui_saved_state_restore(app_key, task_id, activity_id,
				    host->state_schema, &state,
				    revision, &found) == 0 &&
	    found && state) {
		host->restore_state(state, host->opaque);
		ipcbus_value_free(state);
	}
}

static void aux_lv_app_state_save(
	const struct aux_lv_app_host *host, const char *app_key,
	uint64_t task_id, uint64_t activity_id, uint64_t *revision
)
{
	ipcbus_value *map;
	uint64_t next_rev = revision ? *revision : 0;

	if (!host || host->state_schema <= 0 || !host->save_state ||
	    host->window_ops || !app_key || !app_key[0])
		return;
	map = ipcbus_value_map();
	if (!map)
		return;
	if (host->save_state(map, host->opaque) == 0 &&
	    ipcbus_value_count(map) > 0) {
		if (gui_saved_state_save(app_key, task_id, activity_id,
					 host->state_schema, next_rev,
					 map, &next_rev) == 0 && revision)
			*revision = next_rev;
	}
	ipcbus_value_free(map);
}

/* Reload outside the callback, after the current frame. */
static void aux_lv_app_prefs_saved(int bus,int watch,const ipcbus_message*message,void*userdata){
	bool*due=userdata;
	(void)bus,(void)watch;
	if(shell_prefs_changed(message))*due=true,gui_window_interrupt();
}

/* True when the saved theme differs from the one this run last applied. */
static bool aux_lv_app_theme_changed(shell_prefs*prefs){
	shell_prefs current;
	shell_prefs_init(&current);
	if(shell_prefs_load(&current,NULL)<0)return false;
	return shell_prefs_theme_sync(prefs,&current);
}

static aux_theme_pack*aux_lv_app_rebuild(
	const struct aux_lv_app_host*host,aux_lv_window*window,lv_obj_t*screen,
	aux_theme_pack*old
){
	shell_prefs prefs;
	aux_theme_pack*pack;
	shell_prefs_init(&prefs);
	(void)shell_prefs_load(&prefs,NULL);
	pack=aux_lv_app_load_pack(&prefs);
	(void)aux_lv_fonts_init();
	aux_css_clear(screen);
	lv_obj_clean(screen);
	aux_lv_app_apply_theme(screen,pack,prefs.theme);
	aux_lv_app_build(host,screen,pack);
	(void)aux_lv_app_present_now(window, screen, true);
	aux_theme_pack_release(old);
	return pack;
}

/*
 * The chosen mode is not readable here, and an output may have its own: a
 * manager that publishes its layout has decided whether it is a television.
 */
static shell_prefs_mode aux_lv_app_output_mode(unsigned output,shell_prefs_mode mode){
	ipcbus_result layout={0};
	char path[GUI_WINDOW_PATH_MAX];
	const char*type;
	int bus=gui_bus();
	if(bus<0||gui_wm_client_path(output,path,sizeof(path))<0||
		ipcbus_read_property(bus,path,"FoldLayout",&layout)!=0)return mode;
	type=ipcbus_view_string(ipcbus_view_get(layout.value,"desktopType"),NULL);
	if(type)mode=!strcmp(type,"tv")?SHELL_PREFS_MODE_TV:SHELL_PREFS_MODE_DESKTOP;
	ipcbus_result_release(bus,&layout);
	return mode;
}

uint32_t aux_lv_app_output_dpi(unsigned output,uint32_t configured,gui_window_caps*caps){
	uint32_t detected=0;
	if(gui_window_output_caps(output,caps)<0)*caps=(gui_window_caps){0};
	else if(gui_window_caps_dpi(caps,&detected)<0)detected=0;
	/* Only an automatic density depends on the mode: a television's is larger. */
	shell_prefs prefs;
	shell_prefs_init(&prefs);
	if(!configured){
		(void)shell_prefs_load(&prefs,NULL);
		prefs.mode=aux_lv_app_output_mode(output,prefs.mode);
	}
	return gui_tv_resolve_dpi(prefs.mode,caps->features,caps->form_factor,configured,detected);
}

int aux_lv_app_run(const struct aux_lv_app_host*host){
	struct aux_lv_window_create create;
	aux_lv_app_observer_state observer={.host=host};
	shell_prefs prefs;
	gui_window_caps caps={0};
	aux_lv_window*window;
	gui_window_client*client;
	lv_obj_t*screen;
	aux_theme_pack*pack;
	uint64_t rendered_generation=0;
	uint32_t dpi,output_dpi=0,win_w,win_h;
	int64_t win_x,win_y;
	bool decorated,have_caps=false;
	const char*application;
	const char *state_app;
	uint64_t state_task, state_activity, state_revision = 0;
	int result=1;
	bool window_live=false;
	if(!host||!host->title||!host->width||!host->height||!host->build){
		errno=EINVAL;
		return -1;
	}
	aux_lv_app_stopping=0;
	aux_lv_app_redrawing=0;
	/* Without the fd the loop has to keep turning to notice what it would have told. */
	bool interrupted=gui_window_interrupt_open()==0;
	if(signal(SIGINT,aux_lv_app_signal)==SIG_ERR||
		signal(SIGTERM,aux_lv_app_signal)==SIG_ERR){
		aux_lv_app_cleanup(host);
		return -1;
	}
	if(host->domain)(void)textdomain(host->domain);
	shell_prefs_init(&prefs);
	(void)shell_prefs_load(&prefs,NULL);
	gui_i18n_init_from_prefs(&prefs);
	dpi=host->dpi?host->dpi:prefs.dpi;
	/* An automatic dpi follows the density the target output reports. */
	if(!host->window_ops&&gui_window_output_caps(host->output,&caps)==0){
		have_caps=true;
		if(gui_window_caps_dpi(&caps,&output_dpi)<0)output_dpi=0;
	}else if(gui_window_output_dpi(host->output,&output_dpi)<0){
		output_dpi=0;
	}
	dpi=gui_tv_resolve_dpi(
		dpi||host->window_ops?prefs.mode:aux_lv_app_output_mode(host->output,prefs.mode),
		caps.features,caps.form_factor,dpi,output_dpi
	);
	shell_prefs_set_ui_dpi(dpi);
	win_x=host->x;
	win_y=host->y;
	win_w=host->width;
	win_h=host->height;
	decorated=!host->fullscreen;
	/* Pre-size mobile windows to the WM workarea to avoid an immediate post-show resize. */
	if(!host->window_ops&&!host->fullscreen&&have_caps&&caps.width&&caps.height&&
		shell_prefs_output_is_mobile(
			(shell_prefs_form_factor)caps.form_factor,
			caps.width,caps.height,caps.width_mm,caps.height_mm,prefs.mode
		)){
		char wm_path[GUI_WINDOW_PATH_MAX];
		uint32_t left=0,right=caps.width,top=0,bottom=0;
		gui_safe_insets safe={0};
		bool have_work=false;
		if(gui_wm_client_path(host->output,wm_path,sizeof(wm_path))==0){
			have_work=gui_wm_client_workarea(wm_path,&top,&bottom)==0;
			if(gui_wm_client_safe_area(wm_path,&safe)==0){
				left=safe.left;
				right=caps.width>safe.right?caps.width-safe.right:0;
				if(top<safe.top)top=safe.top;
				if(bottom<safe.bottom)bottom=safe.bottom;
			}
		}
		if (!have_work) {
			uint32_t gap = shell_prefs_scale(4U, dpi);

			prefs.dpi = dpi;
			shell_prefs_safe_area(&prefs, caps.width, caps.height, 0, &top, &bottom);
			if (safe.top && top < safe.top + gap)
				top = safe.top + gap;
			if (safe.bottom && bottom < safe.bottom + gap)
				bottom = safe.bottom + gap;
		}
		if(right>left&&caps.height>top+bottom){
			win_x=(int64_t)left;
			win_y=(int64_t)top;
			win_w=right-left;
			win_h=caps.height-top-bottom;
			decorated=false;
		}
	}
	application=host->application;
	if(!application||!application[0])application=getenv("AUXILIARYOS_APPLICATION_ID");
	state_app = (application && application[0]) ? application : host->title;
	state_task = aux_lv_app_env_u64("AUXILIARYOS_TASK_ID", 1);
	state_activity = aux_lv_app_env_u64("AUXILIARYOS_ACTIVITY_ID", 1);
	aux_lv_app_state_restore(host, state_app, state_task, state_activity,
				 &state_revision);
	create=(struct aux_lv_window_create){
		.output=host->output,
		.x=win_x,
		.y=win_y,
		.width=win_w,
		.height=win_h,
		.dpi=dpi,
		.title=_(host->title),
		.application=application,
		.decorated = decorated && !host->transparent,
		.fullscreen = host->fullscreen,
		.transparent = host->transparent,
		.capabilities=(host->capabilities?host->capabilities:
			(host->fullscreen?0U:WINDOW_WINDOW_CAPABILITY_RESIZE|
			 WINDOW_WINDOW_CAPABILITY_SPLIT|WINDOW_WINDOW_CAPABILITY_FLOAT))|
			(host->close_request?WINDOW_WINDOW_CAPABILITY_CLOSE_REQUEST:0U),
			.ops=host->window_ops,
			.ops_opaque=host->window_ops_opaque,
		.no_keyboard_focus=host->no_keyboard_focus,
		.disable_cursor=true,
			.monitor_ui=true,
		.start_hidden=true,
		.activity=host->window_ops==NULL,
		.event_observer=aux_lv_app_observe,
		.event_opaque=&observer,
		.present_observer=aux_lv_app_presented,
		.present_opaque=&observer,
	};
	window=aux_lv_window_create(&create);
	if(!window){
		int saved=errno;
		aux_lv_app_cleanup(host);
		errno=saved;
		return -1;
	}
	window_live=true;
	setvbuf(stderr,NULL,_IONBF,0);
	fprintf(stdout,"lvgl-app: created %s id=%u\n",host->title,aux_lv_window_id(window));
	screen=(lv_obj_t*)aux_lv_window_screen(window);
	if(!screen){
		aux_lv_app_cleanup(host);
		aux_lv_window_destroy(window);
		errno=EINVAL;
		return -1;
	}
	aux_lv_window_set_refresh(window,false);
	(void)aux_lv_fonts_init();
	pack=aux_lv_app_load_pack(&prefs);
	aux_lv_app_apply_theme(screen,pack,prefs.theme);
	aux_lv_app_build(host,screen,pack);
	fprintf(stdout,"lvgl-app: built %s\n",host->title);
	client=aux_lv_window_client(window);
	if(aux_lv_app_show(host,window)<0){result=-1;goto done;}
	if(client->mapping){
		int present = aux_lv_app_present_now(window, screen, true);
		if(present<0){
			int saved=errno;
			aux_lv_app_cleanup(host);
			aux_css_clear(screen);
			aux_css_set_base(NULL);
			aux_theme_pack_release(pack);
			aux_lv_window_destroy(window);
			errno=saved;
			return -1;
		}
		if(present==AUX_LV_WINDOW_DESTROYED){
			window_live=false;
			result=0;
			goto done;
		}
	}
	if(client->mapping)rendered_generation=client->mapped_info.generation;
	aux_lv_window_set_refresh(window,true);
	if(host->once&&observer.presented){
		result=0;
	}else{
		/* Outside a session nobody says so, and the file is looked at every turn instead. */
		bool prefs_due=false;
		int prefs_watch=shell_prefs_watch(gui_bus(),aux_lv_app_prefs_saved,&prefs_due);
		lv_timer_t*turn=NULL;
		if(!interrupted||prefs_watch<0||(host->tick&&!host->tick_on_event))
			turn=lv_timer_create(aux_lv_app_turn,AUX_LV_APP_TURN_MS,NULL);
		/* The first turn comes at once, a tick waiting for it has nothing else to wake it. */
		gui_window_interrupt();
		while(!aux_lv_app_stopping){
			/* The window renders and runs its timers while it waits. */
			{
				int poll=aux_lv_window_poll(window,client->activity?-1:50);
				if(poll<0){
					/* Closing from its frame answers ENODEV until the destroyed event is read. */
					result=errno==ENODEV?0:-1;
					break;
				}
				if(poll==AUX_LV_WINDOW_DESTROYED){
					window_live=false;
					result=0;
					break;
				}
			}
			/* Cleared before anything is looked at, so what comes later wakes the next wait. */
			gui_window_interrupt_clear();
			(void)gui_bus_dispatch();
			/* Closing the window from its frame ends the app as quitting does. */
			if(!aux_lv_window_alive(window)){result=0;break;}
			if(observer.back_commit){
				enum aux_lv_app_back_result back_result;
				bool consumed;
				observer.back_commit=false;
				back_result=aux_lv_app_back(host,window,&prefs);
				consumed=back_result!=AUX_LV_APP_BACK_UNHANDLED;
				if(gui_window_client_complete_back(
					client,client->info.navigation_epoch,observer.back_gesture,
					observer.back_revision,consumed
				)<0&&errno!=ESTALE&&errno!=EAGAIN){
					result=-1;break;
				}
				if(back_result==AUX_LV_APP_BACK_QUIT){result=0;break;}
			}
			if(observer.close_request){
				observer.close_request=false;
				if(!host->close_request||host->close_request(host->opaque)){result=0;break;}
				if(gui_window_client_keep_open(client)<0&&errno!=ENODEV){result=-1;break;}
			}
			if(observer.error){errno=observer.error;result=-1;break;}
			if (observer.quit || aux_lv_app_stopping ||
			    (host->once && observer.presented)) {
				result = 0;
				break;
			}
			if (host->tick_hidden && host->tick &&
			    (!client->mapping || (client->activity &&
						  client->activity != WINDOW_ACTIVITY_RESUMED)) &&
			    host->tick(host->opaque) < 0) {
				errno = errno ? errno : EIO;
				result = -1;
				break;
			}
			if(aux_lv_app_stopping){result=0;break;}
			if(!client->mapping)continue;
			if (observer.presented_generation == client->mapped_info.generation)
				rendered_generation = client->mapped_info.generation;
			if (client->mapped_info.generation != rendered_generation) {
				observer.redraw = true;
				observer.redraw_full = true;
			}
			if ((!client->activity || client->activity == WINDOW_ACTIVITY_RESUMED) &&
				host->tick && host->tick(host->opaque) < 0) {
				errno=errno?errno:EIO;
				result=-1;
				break;
			}
			if(observer.error){errno=observer.error;result=-1;break;}
			if(aux_lv_app_redrawing){
				aux_lv_app_redrawing=0;observer.redraw=true;
			}
			if (observer.quit || aux_lv_app_stopping) {
				result = 0;
				break;
			}
			if(observer.back){
				observer.back=false;
				if(aux_lv_app_back(host,window,&prefs)==AUX_LV_APP_BACK_QUIT){result=0;break;}
			}
			/* A hidden tick's redraw waits for the window to draw again. */
			if (observer.redraw && (!host->tick_hidden || !client->activity ||
						window_activity_draws(client->activity))) {
				bool full = observer.redraw_full;

				observer.redraw = false;
				observer.redraw_full = false;
				/* The window may go before its destroyed event is read. */
				{
					int present = aux_lv_app_present_now(window, screen, full);
					if(present<0){result=errno==ENODEV?0:-1;break;}
					if(present==AUX_LV_WINDOW_DESTROYED){
						window_live=false;
						result=0;
						break;
					}
				}
				rendered_generation=client->mapped_info.generation;
			}
			if (observer.save_due) {
				observer.save_due = false;
				aux_lv_app_state_save(host, state_app,
						      state_task,
						      state_activity,
						      &state_revision);
			}
			if(prefs_watch<0||prefs_due){
				prefs_due=false;
				if(gui_i18n_sync_prefs(NULL)){
					if(gui_window_client_set_title(
						aux_lv_window_client(window),_(host->title)
					)<0)break;
					aux_lv_app_state_save(host, state_app,
							      state_task,
							      state_activity,
							      &state_revision);
					pack=aux_lv_app_rebuild(host,window,screen,pack);
				}else if(aux_lv_app_theme_changed(&prefs)){
					if(host->theme_changed)host->theme_changed(prefs.theme,host->opaque);
					aux_lv_app_state_save(host, state_app,
							      state_task,
							      state_activity,
							      &state_revision);
					pack=aux_lv_app_rebuild(host,window,screen,pack);
				}
			}
			if(aux_lv_window_checkpoint(window)<0){
				result=-1;
				break;
			}
			result=0;
		}
		if(turn)lv_timer_delete(turn);
		if(prefs_watch>=0)(void)ipcbus_close(prefs_watch);
	}
done:
	{
		int saved=errno;
		aux_lv_app_state_save(host, state_app, state_task,
				      state_activity, &state_revision);
		if(window_live&&aux_lv_window_alive(window)&&aux_lv_window_client(window)->created&&
			gui_window_client_destroy(aux_lv_window_client(window))==0)
			(void)aux_lv_window_dispatch_input(window);
		aux_lv_app_cleanup(host);
		if(window_live)aux_css_clear(screen);
		aux_css_set_base(NULL);
		aux_theme_pack_release(pack);
		if(window_live)aux_lv_window_destroy(window);
		if(result<0)errno=saved;
	}
	return result;
}
