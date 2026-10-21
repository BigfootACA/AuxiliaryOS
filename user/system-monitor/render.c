/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"system-monitor-private.h"
#include<gui/style.h>
#include<errno.h>
#include<limits.h>
#include<stdio.h>
#include<string.h>

/*
 * Chrome metrics come from the shared style so the monitor matches the other
 * apps and grows touch-sized targets on a narrow screen.
 */
#define SYSTEM_MONITOR_HEADER_HEIGHT ((uint32_t)gui_style_current()->bar)
#define SYSTEM_MONITOR_SUMMARY_HEIGHT ((uint32_t)gui_style_current()->bar)
#define SYSTEM_MONITOR_TOOLBAR_HEIGHT ((uint32_t)gui_style_current()->bar)
#define SYSTEM_MONITOR_TABLE_HEADER_HEIGHT ((uint32_t)gui_style_current()->header)
#define SYSTEM_MONITOR_DETAILS_HEIGHT ((uint32_t)gui_style_current()->row*3U)
#define SYSTEM_MONITOR_FILTER_WIDTH ((uint32_t)gui_style_current()->row*6U)
#define SYSTEM_MONITOR_ACTION_WIDTH ((uint32_t)gui_style_current()->row*2U)

static uint32_t system_monitor_subtract(uint32_t value,uint32_t amount){
	return value>amount?value-amount:0;
}

/*
 * Every cell is drawn inside its own rectangle, so the proportional face keeps
 * the columns aligned while reading far better than the fixed-width one.
 */
static const gui_font*system_monitor_font(void){
	const gui_font*ui=gui_font_ui();
	return ui?:gui_font_builtin();
}

static int system_monitor_draw_text(
	gui_canvas*canvas,const gui_rect*frame,const char*text,gui_color color,
	bool centered
){
	const gui_font*font=system_monitor_font();
	gui_rect saved,clip;
	gui_size measured;
	gui_point origin;
	size_t length;
	if(!canvas||!frame||!text||!text[0]||gui_rect_empty(frame))return 0;
	if(gui_canvas_get_clip(canvas,&saved)<0)return -1;
	if(!gui_rect_intersect(&saved,frame,&clip))return 0;
	if(gui_canvas_set_clip(canvas,&clip)<0)return -1;
	length=strlen(text);
	if(gui_font_measure(font,text,length,&measured)<0){
		(void)gui_canvas_set_clip(canvas,&saved);
		return -1;
	}
	origin=(gui_point){
		frame->x+(int32_t)(centered&&frame->width>measured.width?
			(frame->width-measured.width)/2:0),
		frame->y+(int32_t)(frame->height>measured.height?
			(frame->height-measured.height)/2:0),
	};
	{
		int result=gui_font_draw(
			canvas,origin,font,text,length,color,GUI_COLOR_TRANSPARENT
		);
		if(gui_canvas_set_clip(canvas,&saved)<0&&result==0)result=-1;
		return result;
	}
}

static int system_monitor_draw_filter(system_monitor_app*app){
	const gui_font*font=system_monitor_font();
	const char*parts[]={
		"Filter: ",
		app->model.filter_length?system_monitor_model_filter_text(&app->model):"all",
		app->filter_editing?"|":"",
	};
	gui_rect saved,clip;
	gui_size measured;
	gui_point origin={app->layout.filter.x,app->layout.filter.y};
	int result=0;
	if(gui_rect_empty(&app->layout.filter))return 0;
	if(gui_canvas_get_clip(&app->canvas,&saved)<0)return -1;
	if(!gui_rect_intersect(&saved,&app->layout.filter,&clip))return 0;
	if(gui_canvas_set_clip(&app->canvas,&clip)<0)return -1;
	for(size_t index=0;index<ARRAY_SIZE(parts);index++){
		int64_t next;
		size_t length=strlen(parts[index]);
		if(!length)continue;
		if(gui_font_measure(font,parts[index],length,&measured)<0){result=-1;break;}
		origin.y=app->layout.filter.y+(int32_t)(
			app->layout.filter.height>measured.height?
				(app->layout.filter.height-measured.height)/2U:0
		);
		if(gui_font_draw(
			&app->canvas,origin,font,parts[index],length,
			app->theme.muted,GUI_COLOR_TRANSPARENT
		)<0){result=-1;break;}
		next=(int64_t)origin.x+measured.width;
		origin.x=next>INT32_MAX?INT32_MAX:(int32_t)next;
	}
	if(gui_canvas_set_clip(&app->canvas,&saved)<0&&result==0)result=-1;
	return result;
}

static int system_monitor_draw_button(
	system_monitor_app*app,const gui_rect*frame,const char*text,uint32_t hit,
	bool selected
){
	gui_style_state state=selected?GUI_STYLE_ACTIVE:
		app->pressed_hit==hit?GUI_STYLE_PRESSED:GUI_STYLE_NORMAL;
	return gui_style_button(&app->canvas,gui_style_current(),frame,text,state);
}

static void system_monitor_format_percent(
	char*buffer,size_t size,uint32_t basis_points
){
	(void)snprintf(buffer,size,"%u.%02u%%",basis_points/100,basis_points%100);
}

static void system_monitor_format_memory(
	char*buffer,size_t size,uint64_t kib
){
	if(kib>=1024*1024)
		(void)snprintf(buffer,size,"%llu.%llu GiB",
			(unsigned long long)(kib/(1024*1024)),
			(unsigned long long)((kib%(1024*1024))*10/(1024*1024)));
	else if(kib>=1024)
		(void)snprintf(buffer,size,"%llu.%llu MiB",
			(unsigned long long)(kib/1024),
			(unsigned long long)((kib%1024)*10/1024));
	else (void)snprintf(buffer,size,"%llu KiB",(unsigned long long)kib);
}

static void system_monitor_format_load(
	char*buffer,size_t size,const uint32_t load[3]
){
	(void)snprintf(buffer,size,"Load %u.%02u %u.%02u %u.%02u",
		load[0]/1000,(load[0]%1000)/10,
		load[1]/1000,(load[1]%1000)/10,
		load[2]/1000,(load[2]%1000)/10);
}

int system_monitor_layout_compute(
	system_monitor_layout*layout,uint32_t width,uint32_t height,
	const gui_theme*theme
){
	uint32_t padding,gap,toolbar_y,body_top,details_height=0;
	if(!layout||!width||!height||!theme){errno=EINVAL;return -1;}
	memset(layout,0,sizeof(*layout));
	padding=theme->padding,gap=theme->spacing;
	/* Breakpoints and minimums are base-density lengths, as the rest of the chrome. */
	layout->narrow=width<gui_style_px(640U);
	layout->row_height=theme->control_height<gui_style_px(24U)?gui_style_px(24U):theme->control_height;
	if(layout->narrow&&layout->row_height<gui_style_px(30U))layout->row_height=gui_style_px(30U);
	/*
	 * The window manager already shows the title, so the app bar carries it
	 * together with the live summary instead of spending a band on each.
	 */
	layout->header=(gui_rect){0,0,width,0};
	layout->summary=(gui_rect){0,0,width,height};
	if(layout->summary.height>SYSTEM_MONITOR_SUMMARY_HEIGHT)
		layout->summary.height=SYSTEM_MONITOR_SUMMARY_HEIGHT;
	toolbar_y=layout->header.height+layout->summary.height;
	layout->toolbar=(gui_rect){0,(int32_t)toolbar_y,width,
		system_monitor_subtract(height,toolbar_y)};
	{
		uint32_t toolbar_height=layout->narrow?
			SYSTEM_MONITOR_TOOLBAR_HEIGHT*2:SYSTEM_MONITOR_TOOLBAR_HEIGHT;
		if(layout->toolbar.height>toolbar_height)layout->toolbar.height=toolbar_height;
	}
	{
		uint32_t filter_height=theme->control_height;
		uint32_t inset=gui_style_px(4U);
		if(layout->narrow){
			if(layout->toolbar.height<=inset)filter_height=0;
			else if(filter_height>layout->toolbar.height-inset)
				filter_height=layout->toolbar.height-inset;
		}else if(filter_height>layout->toolbar.height)
			filter_height=layout->toolbar.height;
		layout->filter=(gui_rect){(int32_t)padding,
			(int32_t)(toolbar_y+(layout->narrow?inset:
				(layout->toolbar.height>filter_height?
				(layout->toolbar.height-filter_height)/2:0))),
		layout->narrow?system_monitor_subtract(width,padding*2):SYSTEM_MONITOR_FILTER_WIDTH,
			filter_height};
	}
	if(layout->narrow){
		uint32_t action_width=system_monitor_subtract(width,padding*2+gap*3)/4;
		uint32_t action_offset=gui_style_px(4U)*2U+layout->filter.height;
		uint32_t action_height=theme->control_height;
		int32_t action_y=(int32_t)(toolbar_y+action_offset);
		if(action_offset>=layout->toolbar.height)action_height=0;
		else if(action_height>layout->toolbar.height-action_offset)
			action_height=layout->toolbar.height-action_offset;
		layout->pause_button=(gui_rect){(int32_t)padding,action_y,
			action_width,action_height};
		layout->refresh_button=(gui_rect){layout->pause_button.x+
			(int32_t)action_width+(int32_t)gap,action_y,action_width,action_height};
		layout->term_button=(gui_rect){layout->refresh_button.x+
			(int32_t)action_width+(int32_t)gap,action_y,action_width,action_height};
		layout->kill_button=(gui_rect){layout->term_button.x+
			(int32_t)action_width+(int32_t)gap,action_y,action_width,action_height};
	}else{
		uint32_t right=width-padding;
		layout->kill_button=(gui_rect){(int32_t)(right-SYSTEM_MONITOR_ACTION_WIDTH),
			layout->filter.y,SYSTEM_MONITOR_ACTION_WIDTH,theme->control_height};
		right-=SYSTEM_MONITOR_ACTION_WIDTH+gap;
		layout->term_button=(gui_rect){(int32_t)(right-SYSTEM_MONITOR_ACTION_WIDTH),
			layout->filter.y,SYSTEM_MONITOR_ACTION_WIDTH,theme->control_height};
		right-=SYSTEM_MONITOR_ACTION_WIDTH+gap;
		layout->refresh_button=(gui_rect){(int32_t)(right-SYSTEM_MONITOR_ACTION_WIDTH),
			layout->filter.y,SYSTEM_MONITOR_ACTION_WIDTH,theme->control_height};
		right-=SYSTEM_MONITOR_ACTION_WIDTH+gap;
		layout->pause_button=(gui_rect){(int32_t)(right-SYSTEM_MONITOR_ACTION_WIDTH),
			layout->filter.y,SYSTEM_MONITOR_ACTION_WIDTH,theme->control_height};
	}
	body_top=toolbar_y+layout->toolbar.height;
	if(layout->narrow){
		uint32_t remaining=system_monitor_subtract(height,body_top);
		details_height=remaining>gui_style_px(200U)?SYSTEM_MONITOR_DETAILS_HEIGHT:remaining/2;
		layout->details=(gui_rect){0,(int32_t)(body_top+remaining-details_height),
			width,details_height};
	}else{
		uint32_t details_width=width<gui_style_px(300U)?width/3:gui_style_px(260U);
		layout->details=(gui_rect){(int32_t)system_monitor_subtract(width,details_width),
			(int32_t)body_top,details_width,system_monitor_subtract(height,body_top)};
	}
	{
		uint32_t table_width=layout->narrow?width:layout->details.x;
		uint32_t table_height=layout->narrow?
			system_monitor_subtract(height,body_top+details_height):
			layout->details.height;
		layout->table_header=(gui_rect){0,(int32_t)body_top,table_width,
			table_height>SYSTEM_MONITOR_TABLE_HEADER_HEIGHT?
			SYSTEM_MONITOR_TABLE_HEADER_HEIGHT:table_height};
		layout->table_body=(gui_rect){0,(int32_t)(body_top+layout->table_header.height),
			table_width,system_monitor_subtract(table_height,layout->table_header.height)};
		uint32_t pid_width=layout->narrow?table_width*16/100:gui_style_px(76U);
		uint32_t cpu_width=layout->narrow?table_width*18/100:gui_style_px(78U);
		uint32_t memory_width=layout->narrow?table_width*20/100:gui_style_px(88U);
		uint32_t state_width=layout->narrow?table_width*10/100:gui_style_px(32U);
		layout->pid_column=(gui_rect){(int32_t)padding,layout->table_header.y,
			pid_width,layout->table_header.height};
		layout->cpu_column=(gui_rect){layout->pid_column.x+(int32_t)layout->pid_column.width,
			layout->table_header.y,cpu_width,layout->table_header.height};
		layout->memory_column=(gui_rect){layout->cpu_column.x+(int32_t)layout->cpu_column.width,
			layout->table_header.y,memory_width,layout->table_header.height};
		layout->state_column=(gui_rect){layout->memory_column.x+(int32_t)layout->memory_column.width,
			layout->table_header.y,state_width,layout->table_header.height};
		layout->name_column=(gui_rect){layout->state_column.x+(int32_t)layout->state_column.width,
			layout->table_header.y,system_monitor_subtract(table_width,
				(uint32_t)(layout->state_column.x+(int32_t)layout->state_column.width)+padding),
			layout->table_header.height};
	}
	layout->cancel_button=(gui_rect){0,0,0,0};
	layout->confirm_button=(gui_rect){0,0,0,0};
	return 0;
}

uint32_t system_monitor_layout_hit(
	const system_monitor_layout*layout,gui_point point
){
	if(!layout)return SYSTEM_MONITOR_HIT_NONE;
	if(gui_rect_contains(&layout->filter,point))return SYSTEM_MONITOR_HIT_FILTER;
	if(gui_rect_contains(&layout->pause_button,point))return SYSTEM_MONITOR_HIT_PAUSE;
	if(gui_rect_contains(&layout->refresh_button,point))return SYSTEM_MONITOR_HIT_REFRESH;
	if(gui_rect_contains(&layout->term_button,point))return SYSTEM_MONITOR_HIT_TERM;
	if(gui_rect_contains(&layout->kill_button,point))return SYSTEM_MONITOR_HIT_KILL;
	if(gui_rect_contains(&layout->pid_column,point))return SYSTEM_MONITOR_HIT_SORT_PID;
	if(gui_rect_contains(&layout->cpu_column,point))return SYSTEM_MONITOR_HIT_SORT_CPU;
	if(gui_rect_contains(&layout->memory_column,point))return SYSTEM_MONITOR_HIT_SORT_MEMORY;
	if(gui_rect_contains(&layout->name_column,point))return SYSTEM_MONITOR_HIT_SORT_NAME;
	return SYSTEM_MONITOR_HIT_NONE;
}

size_t system_monitor_layout_row(
	const system_monitor_app*app,gui_point point
){
	int64_t relative;
	size_t index;
	if(!app||!gui_rect_contains(&app->layout.table_body,point))return SYSTEM_MONITOR_NO_INDEX;
	relative=(int64_t)point.y-app->layout.table_body.y;
	if(relative<0||!app->layout.row_height)return SYSTEM_MONITOR_NO_INDEX;
	index=app->model.first_visible+(size_t)relative/app->layout.row_height;
	return index<app->model.view_count?index:SYSTEM_MONITOR_NO_INDEX;
}

static int system_monitor_draw_summary(system_monitor_app*app){
	char memory[64],available[64],load[96],text[192];
	if(app->layout.narrow){
		system_monitor_format_memory(
			memory,sizeof(memory),app->model.snapshot.memory_available_kib
		);
		(void)snprintf(text,sizeof(text),"CPU %u.%02u%%   Free %s   %zu tasks",
			app->model.cpu_basis_points/100,app->model.cpu_basis_points%100,
			memory,app->model.view_count);
	}else{
		system_monitor_format_memory(
			memory,sizeof(memory),app->model.snapshot.memory_total_kib
		);
		system_monitor_format_memory(available,sizeof(available),
			app->model.snapshot.memory_available_kib);
		system_monitor_format_load(load,sizeof(load),app->model.load_milli);
		(void)snprintf(text,sizeof(text),
			"CPU %u.%02u%%   Memory %s free %s   %s   %zu processes",
			app->model.cpu_basis_points/100,app->model.cpu_basis_points%100,
			memory,available,load,app->model.view_count);
	}
	return gui_style_app_bar(
		&app->canvas,gui_style_current(),&app->layout.summary,
		"System Monitor",text
	);
}

static int system_monitor_draw_table(
	system_monitor_app*app,const system_monitor_render_plan*plan
){
	char pid_header[16]="PID",cpu_header[16]="CPU";
	char memory_header[16]="MEM",name_header[16]="PROCESS";
	char text[96];
	char direction=app->model.ascending?'^':'v';
	if(plan->table_header){
		switch(app->model.sort){
		case SYSTEM_MONITOR_SORT_PID:
			(void)snprintf(pid_header,sizeof(pid_header),"PID%c",direction);
			break;
		case SYSTEM_MONITOR_SORT_CPU:
			(void)snprintf(cpu_header,sizeof(cpu_header),"CPU%c",direction);
			break;
		case SYSTEM_MONITOR_SORT_MEMORY:
			(void)snprintf(memory_header,sizeof(memory_header),"MEM%c",direction);
			break;
		case SYSTEM_MONITOR_SORT_NAME:
			(void)snprintf(name_header,sizeof(name_header),"PROCESS%c",direction);
			break;
		}
		if(gui_style_fill_surface(
			&app->canvas,gui_style_current(),&app->layout.table_header,
			GUI_STYLE_SURFACE_RAISED
		)<0||gui_style_separator(
			&app->canvas,gui_style_current(),&app->layout.table_header,true
		)<0||
			system_monitor_draw_text(&app->canvas,&app->layout.pid_column,pid_header,
				app->theme.muted,false)<0||
			system_monitor_draw_text(&app->canvas,&app->layout.cpu_column,cpu_header,
				app->theme.muted,false)<0||
			system_monitor_draw_text(&app->canvas,&app->layout.memory_column,memory_header,
				app->theme.muted,false)<0||
			system_monitor_draw_text(&app->canvas,&app->layout.state_column,"S",
				app->theme.muted,false)<0||
			system_monitor_draw_text(&app->canvas,&app->layout.name_column,name_header,
				app->theme.muted,false)<0)return -1;
	}
	if(plan->full&&gui_canvas_fill_rect(
		&app->canvas,&app->layout.table_body,app->theme.background
	)<0)return -1;
	for(size_t row=0;row<app->model.visible_rows;row++){
		size_t index=app->model.first_visible+row;
		const system_monitor_process*process=NULL;
		gui_rect frame={0,app->layout.table_body.y+(int32_t)(row*app->layout.row_height),
			app->layout.table_body.width,app->layout.row_height};
		bool selected;
		if(index<app->model.view_count&&app->model.view[index]<
			app->model.snapshot.process_count)
			process=&app->model.snapshot.processes[app->model.view[index]];
		if(!system_monitor_render_cache_row_changed(app,row))continue;
		selected=process&&index==app->model.selected_view;
		if(gui_style_row(
			&app->canvas,gui_style_current(),&frame,
			selected?GUI_STYLE_ACTIVE:GUI_STYLE_NORMAL,(row&1U)!=0
		)<0)return -1;
		if(!process)continue;
		(void)snprintf(text,sizeof(text),"%d",(int)process->identity.pid);
		if(system_monitor_draw_text(&app->canvas,&(gui_rect){
			frame.x+app->layout.pid_column.x,frame.y,app->layout.pid_column.width,frame.height
		},text,app->theme.foreground,false)<0)return -1;
		system_monitor_format_percent(text,sizeof(text),process->cpu_basis_points);
		if(system_monitor_draw_text(&app->canvas,&(gui_rect){
			frame.x+app->layout.cpu_column.x,frame.y,app->layout.cpu_column.width,frame.height
		},text,app->theme.foreground,false)<0)return -1;
		system_monitor_format_percent(text,sizeof(text),process->memory_basis_points);
		if(system_monitor_draw_text(&app->canvas,&(gui_rect){
			frame.x+app->layout.memory_column.x,frame.y,app->layout.memory_column.width,frame.height
		},text,app->theme.foreground,false)<0)return -1;
		text[0]=process->state,text[1]='\0';
		if(system_monitor_draw_text(&app->canvas,&(gui_rect){
			frame.x+app->layout.state_column.x,frame.y,app->layout.state_column.width,frame.height
		},text,app->theme.foreground,false)<0)return -1;
		if(system_monitor_draw_text(&app->canvas,&(gui_rect){
			frame.x+app->layout.name_column.x,frame.y,app->layout.name_column.width,frame.height
		},process->identity.name,app->theme.foreground,false)<0)return -1;
	}
	{
		/* The table scrolls by whole rows, so the bar reports row positions. */
		gui_scroll_view view={
			.content_width=app->layout.table_body.width,
			.content_height=(uint64_t)app->model.view_count*
				app->layout.row_height,
			.viewport_width=app->layout.table_body.width,
			.viewport_height=app->layout.table_body.height,
			.offset_y=(uint64_t)app->model.first_visible*
				app->layout.row_height,
		};
		return gui_style_scrollbar(
			&app->canvas,gui_style_current(),&app->layout.table_body,&view,
			GUI_SCROLL_VERTICAL
		);
	}
}

static int system_monitor_draw_toolbar(system_monitor_app*app){
	const char*pause_label=app->model.paused?"Resume":"Pause";
	const char*refresh_label="Refresh",*term_label="TERM",*kill_label="KILL";
	if(app->layout.narrow&&app->layout.pause_button.width<gui_style_px(56U)){
		pause_label=app->model.paused?"Run":"Pause";
		refresh_label="Ref";
	}
	if(app->layout.narrow&&app->layout.pause_button.width<gui_style_px(36U)){
		pause_label=app->model.paused?">":"||";
		refresh_label="R",term_label="T",kill_label="K";
	}
	const gui_style*style=gui_style_current();
	if(gui_style_fill_surface(
		&app->canvas,style,&app->layout.toolbar,GUI_STYLE_SURFACE_RAISED
	)<0||gui_style_separator(
		&app->canvas,style,&app->layout.toolbar,true
	)<0||gui_canvas_fill_round_rect(
		&app->canvas,&app->layout.filter,style->radius,app->theme.background
	)<0||gui_canvas_stroke_round_rect(
		&app->canvas,&app->layout.filter,style->radius,
		app->theme.border_width?:1,
		app->filter_editing?app->theme.focus:app->theme.border
	)<0||system_monitor_draw_filter(app)<0)return -1;
	if(system_monitor_draw_button(app,&app->layout.pause_button,
		pause_label,SYSTEM_MONITOR_HIT_PAUSE,app->model.paused)<0||
		system_monitor_draw_button(app,&app->layout.refresh_button,refresh_label,
			SYSTEM_MONITOR_HIT_REFRESH,false)<0||
		system_monitor_draw_button(app,&app->layout.term_button,term_label,
			SYSTEM_MONITOR_HIT_TERM,false)<0||
		system_monitor_draw_button(app,&app->layout.kill_button,kill_label,
			SYSTEM_MONITOR_HIT_KILL,false)<0)return -1;
	return 0;
}

static int system_monitor_draw_details(system_monitor_app*app){
	const system_monitor_process*process=system_monitor_model_selected(&app->model);
	const gui_style*style=gui_style_current();
	const gui_rect*panel=&app->layout.details;
	char text[192],memory[64],percent[32];
	gui_rect line={
		panel->x+(int32_t)style->pad,panel->y+(int32_t)style->pad,
		system_monitor_subtract(panel->width,(uint32_t)style->pad*2U),
		style->ui?style->ui->glyph_height+style->unit:style->status,
	};
	gui_rect edge=app->layout.narrow?
		(gui_rect){panel->x,panel->y,panel->width,1}:
		(gui_rect){panel->x,panel->y,1,panel->height};
	if(gui_style_fill_surface(
		&app->canvas,style,panel,GUI_STYLE_SURFACE_RAISED
	)<0||gui_canvas_fill_rect(&app->canvas,&edge,gui_theme_blend(
		app->theme.border,app->theme.surface,120
	))<0)return -1;
	if(!process)return system_monitor_draw_text(
		&app->canvas,&line,"Select a process",app->theme.muted,false
	);
	system_monitor_format_memory(memory,sizeof(memory),process->rss_kib);
	system_monitor_format_percent(percent,sizeof(percent),process->memory_basis_points);
	(void)snprintf(text,sizeof(text),"%s",process->identity.name);
	if(system_monitor_draw_text(
		&app->canvas,&line,text,app->theme.foreground,false
	)<0)return -1;
	line.y+=(int32_t)line.height;
	(void)snprintf(text,sizeof(text),"PID %d   Parent %d   State %c",
		(int)process->identity.pid,(int)process->ppid,process->state);
	if(system_monitor_draw_text(
		&app->canvas,&line,text,app->theme.muted,false
	)<0)return -1;
	line.y+=(int32_t)line.height;
	(void)snprintf(text,sizeof(text),"RSS %s (%s)",memory,percent);
	if(system_monitor_draw_text(
		&app->canvas,&line,text,app->theme.muted,false
	)<0)return -1;
	line.y+=(int32_t)line.height;
	line.height*=2U;
	return system_monitor_draw_text(
		&app->canvas,&line,process->command,app->theme.muted,false
	);
}

static int system_monitor_draw_confirmation(system_monitor_app*app){
	uint32_t padding=app->theme.padding;
	uint32_t available_width=system_monitor_subtract(app->canvas.width,padding*2);
	uint32_t available_height=system_monitor_subtract(app->canvas.height,padding*2);
	uint32_t frame_width=available_width<gui_style_px(560U)?available_width:gui_style_px(560U);
	uint32_t frame_height=available_height<gui_style_px(160U)?available_height:gui_style_px(160U);
	uint32_t button_gap=app->theme.spacing;
	uint32_t button_width,button_height,inside_width;
	gui_rect frame;
	char text[192];
	if(!app->model.confirmation)return 0;
	frame=(gui_rect){
		(int32_t)((app->canvas.width-frame_width)/2),
		(int32_t)((app->canvas.height-frame_height)/2),
		frame_width,frame_height,
	};
	if(gui_canvas_fill_round_rect(
		&app->canvas,&frame,app->theme.radius,app->theme.surface_alt
	)<0||gui_canvas_stroke_round_rect(
		&app->canvas,&frame,app->theme.radius,app->theme.border_width?:1,
		app->theme.border
	)<0)return -1;
	(void)snprintf(text,sizeof(text),"Send %s to %s (PID %d)?",
		app->model.confirmation==SYSTEM_MONITOR_CONFIRM_KILL?"KILL":"TERM",
		app->model.confirmation_identity.name,
		(int)app->model.confirmation_identity.pid);
	inside_width=system_monitor_subtract(frame.width,padding*2+button_gap);
	button_width=inside_width/2;
	if(button_width>gui_style_px(76U))button_width=gui_style_px(76U);
	button_height=system_monitor_subtract(frame.height,padding*2);
	if(button_height>gui_style_px(30U))button_height=gui_style_px(30U);
	if(system_monitor_draw_text(&app->canvas,&(gui_rect){
		frame.x+(int32_t)app->theme.padding,frame.y+(int32_t)app->theme.padding,
		system_monitor_subtract(frame.width,app->theme.padding*2),
		system_monitor_subtract(frame.height,button_height+padding*3)
	},text,app->theme.foreground,false)<0)return -1;
	app->layout.cancel_button=(gui_rect){
		frame.x+(int32_t)padding,
		frame.y+(int32_t)frame.height-(int32_t)padding-(int32_t)button_height,
		button_width,button_height
	};
	app->layout.confirm_button=(gui_rect){
		frame.x+(int32_t)frame.width-(int32_t)padding-(int32_t)button_width,
		app->layout.cancel_button.y,button_width,button_height
	};
	if(system_monitor_draw_button(app,&app->layout.cancel_button,"Cancel",
		SYSTEM_MONITOR_HIT_CANCEL,false)<0||
		system_monitor_draw_button(app,&app->layout.confirm_button,"Confirm",
		SYSTEM_MONITOR_HIT_CONFIRM,true)<0)return -1;
	return 0;
}

static bool system_monitor_mapping_changed(
	const struct window_ioctl_info*mapped,const struct window_ioctl_info*current
){
	return mapped->width!=current->width||mapped->height!=current->height||
		mapped->format!=current->format||mapped->stride!=current->stride||
		mapped->buffer_size!=current->buffer_size||mapped->map_size!=current->map_size;
}

int system_monitor_render(system_monitor_app*app){
	struct window_ioctl_info info;
	gui_rect damage;
	size_t visible_rows;
	system_monitor_render_plan plan;
	char text[96];
	int saved;
	if(!app||!app->window_alive){errno=EINVAL;return -1;}
	if(gui_window_client_get_info(&app->window,&info)<0)return -1;
	if(app->window.mapping&&system_monitor_mapping_changed(&app->window.mapped_info,&info)){
		damage=(gui_rect){0,0,app->canvas.width,app->canvas.height};
		if(gui_window_client_damage(&app->window,&damage,++app->cookie)<0){
			saved=errno;
			if(saved!=EAGAIN){errno=saved;return -1;}
		}else app->window.mapping_stale=true;
		return 0;
	}
	if(system_monitor_layout_compute(
		&app->layout,app->canvas.width,app->canvas.height,&app->theme
	)<0)return -1;
	visible_rows=app->layout.row_height?
		app->layout.table_body.height/app->layout.row_height:0;
	if(!visible_rows)visible_rows=1;
	if(app->model.visible_rows!=visible_rows&&
		system_monitor_model_set_visible_rows(&app->model,visible_rows)<0)return -1;
	if(system_monitor_render_cache_prepare(app,&plan)<0)return -1;
	if(plan.full&&gui_canvas_clear(&app->canvas,app->theme.background)<0)return -1;
	if(plan.summary&&system_monitor_draw_summary(app)<0)return -1;
	if(plan.toolbar&&system_monitor_draw_toolbar(app)<0)return -1;
	if(system_monitor_draw_table(app,&plan)<0||
		(plan.details&&system_monitor_draw_details(app)<0))return -1;
	if(app->model.error[0]){
		(void)snprintf(text,sizeof(text),"%s",app->model.error);
		if(system_monitor_draw_text(&app->canvas,&(gui_rect){
			app->layout.header.x+(int32_t)app->theme.padding,
			(int32_t)app->canvas.height-(int32_t)gui_style_px(20U),
			system_monitor_subtract(app->canvas.width,app->theme.padding*2),gui_style_px(20U)
		},text,app->theme.focus,false)<0)return -1;
	}
	if(system_monitor_draw_confirmation(app)<0)return -1;
	if(plan.accessibility&&system_monitor_accessibility_publish(
		&app->accessibility,app
	)<0)return -1;
	if(!gui_canvas_take_damage(&app->canvas,&damage)){
		if(system_monitor_render_cache_capture(app)<0)return -1;
		app->model.dirty=false;
		return 0;
	}
	if(gui_window_client_damage(&app->window,&damage,++app->cookie)<0){
		saved=errno;
		(void)gui_canvas_restore_damage(&app->canvas,&damage);
		if(saved==EAGAIN)return 0;
		errno=saved;
		return -1;
	}
	if(gui_window_client_present(&app->window,false,app->cookie,NULL)<0){
		saved=errno;
		(void)gui_canvas_restore_damage(&app->canvas,&damage);
		if(saved==EAGAIN)return 0;
		errno=saved;
		return -1;
	}
	if(system_monitor_render_cache_capture(app)<0)return -1;
	app->model.dirty=false;
	return 0;
}
