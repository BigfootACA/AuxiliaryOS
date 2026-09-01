/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"search-query.h"
#include<gui/desktop-shell.h>
#include<gui/font.h>
#include<errno.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>

static bool shell_hit_equal(gui_desktop_shell_hit first,gui_desktop_shell_hit second){
	return first.kind==second.kind&&first.index==second.index;
}

static int shell_draw_text(
	gui_canvas*canvas,const gui_rect*frame,const char*text,
	gui_color color,bool centered
){
	const gui_font*font=gui_font_builtin();
	gui_rect saved,clip;
	gui_size measured;
	gui_point origin;
	int result;
	size_t length;
	if(gui_rect_empty(frame)||!text||!text[0])return 0;
	if(gui_canvas_get_clip(canvas,&saved)<0)return -1;
	if(!gui_rect_intersect(&saved,frame,&clip))return 0;
	if(gui_canvas_set_clip(canvas,&clip)<0)return -1;
	length=strlen(text);
	if(gui_font_measure(font,text,length,&measured)<0){
		(void)gui_canvas_set_clip(canvas,&saved);
		return -1;
	}
	origin=(gui_point){
		frame->x+(int32_t)(centered&&frame->width>measured.width?(frame->width-measured.width)/2:2),
		frame->y+(int32_t)(frame->height>measured.height?(frame->height-measured.height)/2:0),
	};
	result=gui_font_draw(
		canvas,origin,font,text,length,color,GUI_COLOR_TRANSPARENT
	);
	if(gui_canvas_set_clip(canvas,&saved)<0&&result==0)result=-1;
	return result;
}

static int shell_draw_button(
	const gui_desktop_shell*shell,gui_canvas*canvas,const gui_rect*frame,
	const char*text,gui_desktop_shell_hit hit,bool active
){
	gui_color fill=shell->theme.surface_alt;
	gui_color border=shell->theme.border;
	gui_color foreground=shell->theme.foreground;
	if(gui_rect_empty(frame))return 0;
	if(active)fill=shell->theme.accent,foreground=shell->theme.accent_text;
	else if(shell_hit_equal(shell->hover,hit))
		fill=gui_theme_blend(shell->theme.accent,shell->theme.surface_alt,64);
	if(shell->pointer_pressed&&shell_hit_equal(shell->pressed,hit)){
		fill=shell->theme.accent;
		foreground=shell->theme.accent_text;
	}
	if(shell_hit_equal(shell->hover,hit))border=shell->theme.focus;
	if(gui_canvas_fill_rect(canvas,frame,fill)<0)return -1;
	if(gui_canvas_stroke_rect(canvas,frame,shell->theme.border_width,border)<0)return -1;
	return shell_draw_text(canvas,frame,text,foreground,true);
}

static int shell_draw_wallpaper(
	const gui_desktop_shell*shell,gui_canvas*canvas
){
	gui_rect wordmark=shell->layout.workspace;
	if(gui_canvas_fill_rect(canvas,&shell->layout.workspace,shell->theme.background)<0)return -1;
	if(shell->mode==GUI_DESKTOP_SHELL_MODE_DESKTOP)
		return shell_draw_text(canvas,&wordmark,"AuxiliaryOS",shell->theme.muted,true);
	return 0;
}

static bool shell_app_selected(const gui_desktop_shell*shell,size_t index){
	return shell->launcher_selection<shell->launcher_match_count&&
		shell->launcher_matches[shell->launcher_selection]==index;
}

static int shell_draw_launcher_query(
	const gui_desktop_shell*shell,gui_canvas*canvas
){
	const char*text=desktop_shell_search_query_text(shell->launcher_query);
	const char*label="Search";
	char*query=NULL;
	int result;
	size_t capacity;
	if(gui_rect_empty(&shell->layout.launcher_query))return 0;
	if(shell->launcher_query_length){
		if(shell->launcher_query_length>SIZE_MAX-sizeof("Search: ")){
			errno=EOVERFLOW;
			return -1;
		}
		capacity=shell->launcher_query_length+sizeof("Search: ");
		if(!(query=malloc(capacity))){errno=ENOMEM;return -1;}
		memcpy(query,"Search: ",sizeof("Search: ")-1U);
		memcpy(
			query+sizeof("Search: ")-1U,text,
			shell->launcher_query_length+1U
		);
		label=query;
	}
	if(gui_canvas_fill_rect(
		canvas,&shell->layout.launcher_query,shell->theme.surface_alt
	)<0||gui_canvas_stroke_rect(
		canvas,&shell->layout.launcher_query,shell->theme.border_width,shell->theme.border
	)<0){
		free(query);
		return -1;
	}
	result=shell_draw_text(
		canvas,&shell->layout.launcher_query,label,shell->theme.foreground,false
	);
	free(query);
	return result;
}

static int shell_draw_launcher_page(
	const gui_desktop_shell*shell,gui_canvas*canvas
){
	char label[32];
	int length;
	if(shell->launcher_page_count<=1)return 0;
	length=snprintf(
		label,sizeof(label),"%zu / %zu",
		shell->launcher_page+1U,shell->launcher_page_count
	);
	if(length<0||(size_t)length>=sizeof(label)){errno=EOVERFLOW;return -1;}
	if(shell_draw_button(
		shell,canvas,&shell->layout.launcher_previous,"<",
		(gui_desktop_shell_hit){GUI_DESKTOP_SHELL_HIT_LAUNCHER_PREVIOUS,0},false
	)<0||shell_draw_button(
		shell,canvas,&shell->layout.launcher_next,">",
		(gui_desktop_shell_hit){GUI_DESKTOP_SHELL_HIT_LAUNCHER_NEXT,0},false
	)<0)return -1;
	return shell_draw_text(
		canvas,&shell->layout.launcher_page_label,label,shell->theme.foreground,true
	);
}

static int shell_draw_task_close(
	const gui_desktop_shell*shell,gui_canvas*canvas,size_t index
){
	return shell_draw_button(
		shell,canvas,&shell->layout.task_closes[index],"x",
		(gui_desktop_shell_hit){GUI_DESKTOP_SHELL_HIT_TASK_CLOSE,index},
		shell->tasks[index].close_requested
	);
}

static int shell_draw_desktop_apps(
	const gui_desktop_shell*shell,gui_canvas*canvas
){
	for(size_t index=0;index<shell->app_count;index++)if(
		!gui_rect_empty(&shell->layout.desktop_apps[index])&&shell_draw_button(
			shell,canvas,&shell->layout.desktop_apps[index],shell->apps[index].name,
			(gui_desktop_shell_hit){GUI_DESKTOP_SHELL_HIT_APP,index},false
		)<0)return -1;
	return 0;
}

static int shell_draw_desktop(
	const gui_desktop_shell*shell,gui_canvas*canvas
){
	char label[24];
	if(shell_draw_wallpaper(shell,canvas)<0)return -1;
	if(shell_draw_desktop_apps(shell,canvas)<0)return -1;
	if(gui_canvas_fill_rect(canvas,&shell->layout.top_panel,shell->theme.surface)<0||
		gui_canvas_fill_rect(canvas,&shell->layout.bottom_panel,shell->theme.surface)<0)
		return -1;
	if(shell_draw_button(
		shell,canvas,&shell->layout.launcher,"Apps",
		(gui_desktop_shell_hit){GUI_DESKTOP_SHELL_HIT_LAUNCHER,0},shell->launcher_open
	)<0)return -1;
	for(size_t index=0;index<shell->desktop_count;index++){
		(void)snprintf(label,sizeof(label),"%u",shell->desktops[index]+1);
		if(shell_draw_button(
			shell,canvas,&shell->layout.desktops[index],label,
			(gui_desktop_shell_hit){GUI_DESKTOP_SHELL_HIT_DESKTOP,index},
			index==shell->active_desktop
		)<0)return -1;
	}
	if(!gui_rect_empty(&shell->layout.desktop_previous)&&(shell_draw_button(
		shell,canvas,&shell->layout.desktop_previous,"<",
		(gui_desktop_shell_hit){GUI_DESKTOP_SHELL_HIT_DESKTOP_PREVIOUS,0},false
	)<0||shell_draw_button(
		shell,canvas,&shell->layout.desktop_next,">",
		(gui_desktop_shell_hit){GUI_DESKTOP_SHELL_HIT_DESKTOP_NEXT,0},false
	)<0))return -1;
	if(shell_draw_text(
		canvas,&shell->layout.clock,shell->clock[0]?shell->clock:"--:--",
		shell->theme.foreground,true
	)<0)return -1;
	for(size_t index=0;index<shell->task_count;index++)if(
		!gui_rect_empty(&shell->layout.tasks[index])
	){
		if(shell_draw_button(
			shell,canvas,&shell->layout.tasks[index],shell->tasks[index].title,
			(gui_desktop_shell_hit){GUI_DESKTOP_SHELL_HIT_TASK,index},
			index==shell->active_task
		)<0||shell_draw_task_close(shell,canvas,index)<0)return -1;
	}
	if(shell->task_page_count>1&&(shell_draw_button(
		shell,canvas,&shell->layout.task_previous,"<",
		(gui_desktop_shell_hit){GUI_DESKTOP_SHELL_HIT_TASK_PREVIOUS,0},false
	)<0||shell_draw_button(
		shell,canvas,&shell->layout.task_next,">",
		(gui_desktop_shell_hit){GUI_DESKTOP_SHELL_HIT_TASK_NEXT,0},false
	)<0))return -1;
	if(shell->launcher_open){
		if(gui_canvas_fill_rect(canvas,&shell->layout.launcher_popup,shell->theme.surface)<0||
			gui_canvas_stroke_rect(
				canvas,&shell->layout.launcher_popup,shell->theme.border_width,shell->theme.border
			)<0)return -1;
		if(shell_draw_launcher_query(shell,canvas)<0)return -1;
		if(!shell->launcher_match_count&&shell_draw_text(
			canvas,&shell->layout.launcher_popup,"No applications",
			shell->theme.muted,true
		)<0)return -1;
		for(size_t match=0;match<shell->launcher_match_count;match++){
			size_t index=shell->launcher_matches[match];
			if(!gui_rect_empty(&shell->layout.apps[index])&&shell_draw_button(
				shell,canvas,&shell->layout.apps[index],shell->apps[index].name,
				(gui_desktop_shell_hit){GUI_DESKTOP_SHELL_HIT_APP,index},
				shell_app_selected(shell,index)
			)<0)return -1;
		}
		if(shell_draw_launcher_page(shell,canvas)<0)return -1;
	}
	return 0;
}

static int shell_draw_mobile_status(
	const gui_desktop_shell*shell,gui_canvas*canvas
){
	gui_rect brand=shell->layout.top_panel;
	brand.width=brand.width>shell->layout.clock.width?
		brand.width-shell->layout.clock.width:0;
	if(gui_canvas_fill_rect(canvas,&shell->layout.top_panel,shell->theme.surface)<0)return -1;
	if(shell_draw_text(canvas,&brand,"AuxiliaryOS",shell->theme.foreground,false)<0)return -1;
	return shell_draw_text(
		canvas,&shell->layout.clock,shell->clock[0]?shell->clock:"--:--",
		shell->theme.foreground,true
	);
}

static int shell_draw_mobile_content(
	const gui_desktop_shell*shell,gui_canvas*canvas
){
	if(shell->mobile_view==GUI_DESKTOP_SHELL_MOBILE_HOME){
		if(shell_draw_launcher_query(shell,canvas)<0)return -1;
		if(!shell->launcher_match_count&&shell_draw_text(
			canvas,&shell->layout.workspace,"No applications",shell->theme.muted,true
		)<0)return -1;
		for(size_t match=0;match<shell->launcher_match_count;match++){
			size_t index=shell->launcher_matches[match];
			if(!gui_rect_empty(&shell->layout.apps[index])&&shell_draw_button(
				shell,canvas,&shell->layout.apps[index],shell->apps[index].name,
				(gui_desktop_shell_hit){GUI_DESKTOP_SHELL_HIT_APP,index},
				shell_app_selected(shell,index)
			)<0)return -1;
		}
		if(shell_draw_launcher_page(shell,canvas)<0)return -1;
	}else if(shell->mobile_view==GUI_DESKTOP_SHELL_MOBILE_TASKS){
		for(size_t index=0;index<shell->task_count;index++)if(
			!gui_rect_empty(&shell->layout.tasks[index])
		){
			if(shell_draw_button(
				shell,canvas,&shell->layout.tasks[index],shell->tasks[index].title,
				(gui_desktop_shell_hit){GUI_DESKTOP_SHELL_HIT_TASK,index},
				index==shell->active_task
			)<0||shell_draw_task_close(shell,canvas,index)<0)return -1;
		}
		if(shell->task_page_count>1&&(shell_draw_button(
			shell,canvas,&shell->layout.task_previous,"<",
			(gui_desktop_shell_hit){GUI_DESKTOP_SHELL_HIT_TASK_PREVIOUS,0},false
		)<0||shell_draw_button(
			shell,canvas,&shell->layout.task_next,">",
			(gui_desktop_shell_hit){GUI_DESKTOP_SHELL_HIT_TASK_NEXT,0},false
		)<0))return -1;
	}else if(shell->active_task<shell->task_count){
		if(shell_draw_text(
			canvas,&shell->layout.workspace,shell->tasks[shell->active_task].title,
			shell->theme.foreground,true
		)<0)return -1;
	}
	return 0;
}

static int shell_draw_mobile(
	const gui_desktop_shell*shell,gui_canvas*canvas
){
	if(shell_draw_wallpaper(shell,canvas)<0||shell_draw_mobile_status(shell,canvas)<0)
		return -1;
	if(shell_draw_mobile_content(shell,canvas)<0)return -1;
	if(gui_canvas_fill_rect(canvas,&shell->layout.bottom_panel,shell->theme.surface)<0)return -1;
	if(shell_draw_button(
		shell,canvas,&shell->layout.nav_back,"<",
		(gui_desktop_shell_hit){GUI_DESKTOP_SHELL_HIT_NAV_BACK,0},false
	)<0||shell_draw_button(
		shell,canvas,&shell->layout.nav_home,"O",
		(gui_desktop_shell_hit){GUI_DESKTOP_SHELL_HIT_NAV_HOME,0},
		shell->mobile_view==GUI_DESKTOP_SHELL_MOBILE_HOME
	)<0||shell_draw_button(
		shell,canvas,&shell->layout.nav_tasks,"[]",
		(gui_desktop_shell_hit){GUI_DESKTOP_SHELL_HIT_NAV_TASKS,0},
		shell->mobile_view==GUI_DESKTOP_SHELL_MOBILE_TASKS
	)<0)return -1;
	return 0;
}

int gui_desktop_shell_render(
	const gui_desktop_shell*shell,gui_canvas*canvas
){
	if(!shell||!gui_canvas_valid(canvas)){errno=EINVAL;return -1;}
	if(canvas->width!=shell->width||canvas->height!=shell->height){errno=ERANGE;return -1;}
	if(gui_canvas_clear(canvas,shell->theme.background)<0)return -1;
	if(shell->mode==GUI_DESKTOP_SHELL_MODE_DESKTOP)return shell_draw_desktop(shell,canvas);
	if(shell->mode==GUI_DESKTOP_SHELL_MODE_MOBILE)return shell_draw_mobile(shell,canvas);
	errno=EINVAL;
	return -1;
}

int gui_desktop_shell_flush(gui_desktop_shell*shell,gui_canvas*canvas){
	gui_rect damage;
	if(!shell||!canvas){errno=EINVAL;return -1;}
	if(!shell->dirty)return 0;
	if(gui_desktop_shell_render(shell,canvas)<0){shell->last_error=errno;return -1;}
	if(!gui_canvas_take_damage(canvas,&damage))damage=shell->layout.bounds;
	if(shell->backend&&shell->backend->present)
		if(shell->backend->present(shell->backend_opaque,&damage)<0){
			(void)gui_canvas_restore_damage(canvas,&damage);
			shell->last_error=errno?:EIO;
			errno=shell->last_error;
			return -1;
		}
	shell->dirty=false,shell->last_error=0;
	return 1;
}
