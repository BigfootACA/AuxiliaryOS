/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"launcher-page.h"
#include<gui/desktop-shell.h>
#include<errno.h>
#include<string.h>

#define SHELL_DESKTOP_PAGE_MAX 8U

static uint32_t shell_min_u32(uint32_t first,uint32_t second){
	return first<second?first:second;
}

static gui_rect shell_rect_inset_xy(
	const gui_rect*rect,uint32_t horizontal,uint32_t vertical
){
	uint32_t twice_x=horizontal>UINT32_MAX/2?UINT32_MAX:horizontal*2;
	uint32_t twice_y=vertical>UINT32_MAX/2?UINT32_MAX:vertical*2;
	return (gui_rect){
		rect->x+(int32_t)shell_min_u32(horizontal,rect->width),
		rect->y+(int32_t)shell_min_u32(vertical,rect->height),
		rect->width>twice_x?rect->width-twice_x:0,
		rect->height>twice_y?rect->height-twice_y:0,
	};
}

static gui_rect shell_panel_control(
	const gui_rect*panel,int32_t x,uint32_t width,uint32_t height
){
	uint32_t actual_height=shell_min_u32(height,panel->height);
	return (gui_rect){
		x,
		panel->y+(int32_t)((panel->height-actual_height)/2),
		width,
		actual_height,
	};
}

static size_t shell_layout_page(gui_desktop_shell*shell,size_t count,size_t capacity){
	if(!capacity)capacity=1;
	shell->task_page_size=capacity;
	shell->task_page_count=count?count/capacity+(count%capacity!=0):1;
	if(shell->task_page>=shell->task_page_count)shell->task_page=shell->task_page_count-1;
	return shell->task_page*capacity;
}

static void shell_layout_follow_active(
	gui_desktop_shell*shell,size_t active,size_t capacity
){
	if(!shell->task_page_follow_active)return;
	if(active<shell->task_count&&capacity)shell->task_page=active/capacity;
	else shell->task_page=0;
	shell->task_page_follow_active=false;
}

static size_t shell_layout_capacity(uint32_t extent,uint32_t gap,uint32_t minimum){
	uint64_t total,unit,capacity;
	if(!extent)return 1;
	if(!minimum)minimum=1;
	total=(uint64_t)extent+gap;
	unit=(uint64_t)minimum+gap;
	capacity=total/unit;
	return capacity?(size_t)capacity:1;
}

static void shell_layout_grid(
	const gui_rect*area,gui_rect*frames,const size_t*indices,size_t count,
	uint32_t columns,uint32_t gap,uint32_t preferred_height
){
	uint32_t rows,cell_width,cell_height;
	uint64_t gaps;
	if(!count||!columns||!area->width||!area->height)return;
	if(columns>count)columns=(uint32_t)count;
	rows=count/columns+(count%columns!=0);
	gaps=(uint64_t)(columns-1)*gap;
	if(gaps>=area->width)gap=0,gaps=0;
	cell_width=(uint32_t)((area->width-gaps)/columns);
	gaps=(uint64_t)(rows-1)*gap;
	if(gaps>=area->height)gap=0,gaps=0;
	cell_height=(uint32_t)((area->height-gaps)/rows);
	if(preferred_height&&cell_height>preferred_height)cell_height=preferred_height;
	for(size_t item=0;item<count;item++){
		uint32_t row=(uint32_t)(item/columns),column=(uint32_t)(item%columns);
		size_t index=indices?indices[item]:item;
		frames[index]=(gui_rect){
			area->x+(int32_t)(column*(cell_width+gap)),
			area->y+(int32_t)(row*(cell_height+gap)),
			cell_width,
			cell_height,
		};
	}
}

static size_t shell_layout_launcher_capacity(
	const gui_rect*area,uint32_t columns,uint32_t gap,uint32_t preferred_height
){
	size_t rows;
	if(!columns||!area->width||!area->height)return 1;
	rows=shell_layout_capacity(area->height,gap,preferred_height);
	if(rows>SIZE_MAX/columns)return SIZE_MAX;
	return rows*columns;
}

static gui_rect shell_layout_launcher_footer(
	const gui_desktop_shell*shell,gui_rect*area,uint32_t gap
){
	gui_rect footer={0};
	uint32_t height;
	if(!area->width||!area->height)return footer;
	height=shell_min_u32(shell->theme.control_height,area->height);
	footer=(gui_rect){
		area->x,area->y+(int32_t)(area->height-height),area->width,height,
	};
	if(area->height>height+gap)area->height-=height+gap;
	else area->height=0;
	return footer;
}

static void shell_layout_launcher(
	gui_desktop_shell*shell,gui_rect area,uint32_t columns,
	uint32_t gap,uint32_t preferred_height
){
	desktop_shell_launcher_page page;
	gui_rect footer={0};
	size_t capacity,requested=shell->launcher_page;
	uint32_t control;
	capacity=shell_layout_launcher_capacity(&area,columns,gap,preferred_height);
	if(shell->launcher_selection<shell->launcher_match_count)
		requested=shell->launcher_selection/capacity;
	page=desktop_shell_launcher_page_make(
		shell->launcher_match_count,capacity,requested
	);
	if(page.paged){
		footer=shell_layout_launcher_footer(shell,&area,gap);
		capacity=shell_layout_launcher_capacity(&area,columns,gap,preferred_height);
		requested=shell->launcher_page;
		if(shell->launcher_selection<shell->launcher_match_count)
			requested=shell->launcher_selection/capacity;
		page=desktop_shell_launcher_page_make(
			shell->launcher_match_count,capacity,requested
		);
		control=shell_min_u32(shell->theme.control_height,footer.width/3U);
		shell->layout.launcher_previous=(gui_rect){
			footer.x,footer.y,control,footer.height,
		};
		shell->layout.launcher_page_label=(gui_rect){
			footer.x+(int32_t)control,footer.y,footer.width-control*2U,footer.height,
		};
		shell->layout.launcher_next=(gui_rect){
			footer.x+(int32_t)(footer.width-control),footer.y,control,footer.height,
		};
	}
	shell->launcher_page=page.page;
	shell->launcher_page_size=page.capacity;
	shell->launcher_page_count=page.page_count;
	shell->launcher_columns=shell->launcher_match_count<columns?
		shell->launcher_match_count:columns;
	if(!shell->launcher_columns)shell->launcher_columns=1;
	shell_layout_grid(
		&area,shell->layout.apps,shell->launcher_matches+page.first,
		page.shown,columns,gap,preferred_height
	);
}

static void shell_layout_desktops(
	gui_desktop_shell*shell,int32_t left,int32_t right,uint32_t width,
	uint32_t height,uint32_t gap
){
	gui_desktop_shell_layout*layout=&shell->layout;
	uint32_t available,control=0;
	uint64_t reserved,stride;
	size_t capacity,first,shown;
	bool paged=false;
	shell->desktop_page_size=0,shell->desktop_page_count=1;
	if(right<=left||!width||!shell->desktop_count)return;
	available=(uint32_t)(right-left);
	if(available<width)return;
	capacity=shell_layout_capacity(available,gap,width);
	if(capacity>SHELL_DESKTOP_PAGE_MAX)capacity=SHELL_DESKTOP_PAGE_MAX;
	if(shell->desktop_count>capacity){
		control=shell_min_u32(width,available/4U);
		reserved=(uint64_t)control*2U+(uint64_t)gap*2U;
		if(control&&reserved<available&&available-reserved>=width){
			capacity=shell_layout_capacity(available-(uint32_t)reserved,gap,width);
			if(capacity>SHELL_DESKTOP_PAGE_MAX)capacity=SHELL_DESKTOP_PAGE_MAX;
			paged=capacity!=0;
		}
	}
	if(!capacity)return;
	shell->desktop_page_size=capacity;
	shell->desktop_page_count=shell->desktop_count/capacity+
		(shell->desktop_count%capacity!=0);
	if(shell->desktop_page_follow_active){
		shell->desktop_page=shell->active_desktop/capacity;
		shell->desktop_page_follow_active=false;
	}
	if(shell->desktop_page>=shell->desktop_page_count)
		shell->desktop_page=shell->desktop_page_count-1U;
	first=shell->desktop_page*capacity;
	shown=shell->desktop_count-first<capacity?shell->desktop_count-first:capacity;
	stride=(uint64_t)width+gap;
	for(size_t item=0;item<shown;item++)
		layout->desktops[first+item]=shell_panel_control(
			&layout->top_panel,left+(int32_t)(item*stride),width,height
		);
	if(paged){
		int32_t controls=left+(int32_t)(capacity*stride);
		layout->desktop_previous=shell_panel_control(
			&layout->top_panel,controls,control,height
		);
		layout->desktop_next=shell_panel_control(
			&layout->top_panel,controls+(int32_t)(control+gap),control,height
		);
	}
}

static void shell_layout_desktop(gui_desktop_shell*shell){
	gui_desktop_shell_layout*layout=&shell->layout;
	uint32_t panel_height=shell->theme.control_height+shell->theme.padding;
	uint32_t padding=shell->theme.padding,gap=shell->theme.spacing;
	uint32_t button_height=shell->theme.control_height;
	uint32_t launcher_width,clock_width,desktop_width;
	int32_t desktop_left,desktop_right;
	int64_t right;
	size_t task_count=0;
	if(panel_height*2>=shell->height)panel_height=shell->height/3;
	layout->top_panel=(gui_rect){0,0,shell->width,panel_height};
	layout->bottom_panel=(gui_rect){0,(int32_t)(shell->height-panel_height),shell->width,panel_height};
	layout->workspace=(gui_rect){0,(int32_t)panel_height,shell->width,shell->height-panel_height*2};
	launcher_width=shell_min_u32(88,shell->width>padding*2?shell->width-padding*2:shell->width);
	layout->launcher=shell_panel_control(&layout->top_panel,(int32_t)padding,launcher_width,button_height);
	clock_width=shell_min_u32(76,shell->width/3);
	right=(int64_t)shell->width-padding;
	layout->clock=shell_panel_control(
		&layout->top_panel,(int32_t)(right-clock_width),clock_width,button_height
	);
	right=layout->clock.x-gap;
	desktop_width=shell_min_u32(button_height,44);
	desktop_left=layout->launcher.x+(int32_t)layout->launcher.width+(int32_t)gap;
	desktop_right=(int32_t)right;
	shell_layout_desktops(
		shell,desktop_left,desktop_right,desktop_width,button_height,gap
	);
	for(size_t index=0;index<shell->task_count;index++)
		if(shell->tasks[index].desktop_id==shell->desktops[shell->active_desktop])task_count++;
	if(task_count){
		gui_rect task_area=shell_rect_inset_xy(&layout->bottom_panel,padding/2,padding/2);
		uint32_t minimum=shell->theme.control_height*2;
		size_t capacity=shell_layout_capacity(task_area.width,gap,minimum);
		size_t active=GUI_DESKTOP_SHELL_NO_INDEX,offset,shown;
		uint64_t total_gaps;
		uint32_t width;
		if(task_count>capacity){
			uint32_t control=shell_min_u32(shell->theme.control_height,task_area.width/4);
			uint32_t reserved=control*2+(gap*2);
			if(reserved<task_area.width){
				layout->task_previous=shell_panel_control(
					&task_area,task_area.x+(int32_t)(task_area.width-control*2-gap),control,task_area.height
				);
				layout->task_next=shell_panel_control(
					&task_area,task_area.x+(int32_t)(task_area.width-control),control,task_area.height
				);
				task_area.width-=reserved;
			}
			capacity=shell_layout_capacity(task_area.width,gap,minimum);
		}
		if(shell->active_task<shell->task_count&&
			shell->tasks[shell->active_task].desktop_id==shell->desktops[shell->active_desktop]){
			active=0;
			for(size_t index=0;index<shell->active_task;index++)
				if(shell->tasks[index].desktop_id==shell->desktops[shell->active_desktop])active++;
		}
		shell_layout_follow_active(shell,active,capacity);
		offset=shell_layout_page(shell,task_count,capacity);
		shown=task_count-offset<capacity?task_count-offset:capacity;
		total_gaps=shown?(uint64_t)(shown-1)*gap:0;
		if(total_gaps>=task_area.width)gap=0,total_gaps=0;
		width=shown?(uint32_t)((task_area.width-total_gaps)/shown):0;
		if(width>180)width=180;
		task_count=0;
		for(size_t index=0;index<shell->task_count;index++)if(
			shell->tasks[index].desktop_id==shell->desktops[shell->active_desktop]
		){
			if(task_count>=offset&&task_count-offset<shown)
				layout->tasks[index]=(gui_rect){
					task_area.x+(int32_t)((task_count-offset)*(width+gap)),task_area.y,
					width,task_area.height,
				};
			task_count++;
		}
	}else (void)shell_layout_page(shell,0,1);
	if(shell->app_count){
		gui_rect app_area=shell_rect_inset_xy(&layout->workspace,padding,padding);
		uint32_t columns=shell->width>=1024?6:shell->width>=600?4:2;
		uint32_t preferred=button_height*3+padding*2;
		shell_layout_grid(
			&app_area,layout->desktop_apps,NULL,shell->app_count,columns,gap,preferred
		);
	}
	if(shell->launcher_open){
		gui_rect popup_area;
		uint32_t popup_width=shell_min_u32(440,shell->width>padding*2?shell->width-padding*2:shell->width);
		uint32_t popup_height=shell_min_u32(360,layout->workspace.height>padding*2?layout->workspace.height-padding*2:layout->workspace.height);
		uint32_t columns=popup_width>=380?3:popup_width>=240?2:1;
		layout->launcher_popup=(gui_rect){
			(int32_t)padding,layout->workspace.y+(int32_t)padding,popup_width,popup_height
		};
		popup_area=shell_rect_inset_xy(&layout->launcher_popup,padding,padding);
		if(popup_area.height){
			uint32_t query_height=shell_min_u32(button_height,popup_area.height);
			layout->launcher_query=(gui_rect){
				popup_area.x,popup_area.y,popup_area.width,query_height
			};
			if(popup_area.height>query_height+gap){
				popup_area.y+=(int32_t)(query_height+gap);
				popup_area.height-=query_height+gap;
			}else popup_area.height=0;
		}
		shell_layout_launcher(
			shell,popup_area,columns,gap,button_height+padding*2
		);
	}
}

static void shell_layout_mobile(gui_desktop_shell*shell){
	gui_desktop_shell_layout*layout=&shell->layout;
	uint32_t padding=shell->theme.padding,gap=shell->theme.spacing;
	uint32_t status_height=28+padding/2,nav_height=shell->theme.control_height+padding;
	gui_rect content;
	if(status_height+nav_height>=shell->height){
		status_height=shell->height/5;
		nav_height=shell->height/4;
	}
	layout->top_panel=(gui_rect){0,0,shell->width,status_height};
	layout->bottom_panel=(gui_rect){0,(int32_t)(shell->height-nav_height),shell->width,nav_height};
	layout->workspace=(gui_rect){0,(int32_t)status_height,shell->width,shell->height-status_height-nav_height};
	layout->clock=(gui_rect){
		(int32_t)(shell->width-shell_min_u32(84,shell->width)),0,
		shell_min_u32(84,shell->width),status_height,
	};
	layout->nav_back=(gui_rect){0,layout->bottom_panel.y,shell->width/3,nav_height};
	layout->nav_home=(gui_rect){
		(int32_t)(shell->width/3),layout->bottom_panel.y,shell->width/3,nav_height
	};
	layout->nav_tasks=(gui_rect){
		(int32_t)((shell->width/3)*2),layout->bottom_panel.y,
		shell->width-(shell->width/3)*2,nav_height
	};
	content=shell_rect_inset_xy(&layout->workspace,padding,padding);
	if(shell->mobile_view==GUI_DESKTOP_SHELL_MOBILE_HOME){
		uint32_t columns=shell->width>=600?4:shell->width>=320?3:2;
		uint32_t query_height=shell_min_u32(shell->theme.control_height,content.height);
		layout->launcher_query=(gui_rect){content.x,content.y,content.width,query_height};
		if(content.height>query_height+gap){
			content.y+=(int32_t)(query_height+gap);
			content.height-=query_height+gap;
		}else content.height=0;
		shell_layout_launcher(
			shell,content,columns,gap,shell->theme.control_height+padding*3
		);
	}else if(shell->mobile_view==GUI_DESKTOP_SHELL_MOBILE_TASKS){
		uint32_t columns=shell->width>=540?3:shell->width>=300?2:1;
		uint32_t preferred=shell->theme.control_height+padding*4;
		uint32_t rows;
		size_t capacity,offset,count;
		rows=(uint32_t)shell_layout_capacity(content.height,gap,preferred);
		capacity=(size_t)columns*rows;
		if(shell->task_count>capacity&&content.height>shell->theme.control_height+gap){
			uint32_t control=shell_min_u32(shell->theme.control_height,content.width/4);
			layout->task_previous=(gui_rect){content.x,content.y+(int32_t)(content.height-control),control,control};
			layout->task_next=(gui_rect){
				content.x+(int32_t)(content.width-control),content.y+(int32_t)(content.height-control),control,control,
			};
			content.height-=control+gap;
			rows=(uint32_t)shell_layout_capacity(content.height,gap,preferred);
			capacity=(size_t)columns*rows;
		}
		shell_layout_follow_active(shell,shell->active_task,capacity);
		offset=shell_layout_page(shell,shell->task_count,capacity);
		count=shell->task_count-offset<capacity?shell->task_count-offset:capacity;
		shell_layout_grid(
			&content,layout->tasks+offset,NULL,count,columns,gap,preferred
		);
	}else (void)shell_layout_page(shell,shell->task_count,1);
}

int gui_desktop_shell_layout_update(gui_desktop_shell*shell){
	gui_rect*app_frames,*desktop_app_frames,*task_frames,*task_close_frames,*desktop_frames;
	if(!shell||!shell->width||!shell->height){errno=EINVAL;return -1;}
	app_frames=shell->app_frames;
	desktop_app_frames=shell->desktop_app_frames;
	task_frames=shell->task_frames;
	task_close_frames=shell->task_close_frames;
	desktop_frames=shell->desktop_frames;
	if(app_frames)memset(app_frames,0,shell->app_capacity*sizeof(app_frames[0]));
	if(desktop_app_frames)memset(
		desktop_app_frames,0,shell->app_capacity*sizeof(desktop_app_frames[0])
	);
	if(task_frames)memset(task_frames,0,shell->task_capacity*sizeof(task_frames[0]));
	if(task_close_frames)memset(
		task_close_frames,0,shell->task_capacity*sizeof(task_close_frames[0])
	);
	if(desktop_frames)memset(
		desktop_frames,0,shell->desktop_capacity*sizeof(desktop_frames[0])
	);
	memset(&shell->layout,0,sizeof(shell->layout));
	shell->layout.apps=app_frames;
	shell->layout.desktop_apps=desktop_app_frames;
	shell->layout.tasks=task_frames;
	shell->layout.task_closes=task_close_frames;
	shell->layout.desktops=desktop_frames;
	shell->launcher_columns=1;
	shell->layout.bounds=(gui_rect){0,0,shell->width,shell->height};
	if(shell->mode==GUI_DESKTOP_SHELL_MODE_DESKTOP)shell_layout_desktop(shell);
	else if(shell->mode==GUI_DESKTOP_SHELL_MODE_MOBILE)shell_layout_mobile(shell);
	else {errno=EINVAL;return -1;}
	for(size_t index=0;index<shell->task_count;index++)if(
		task_close_frames&&!gui_rect_empty(&task_frames[index])
	){
		const gui_rect*task=&task_frames[index];
		uint32_t inset=task->height>8?4:0;
		uint32_t size=shell_min_u32(task->height-inset*2,32);
		uint32_t right_inset;
		if(size>task->width)size=task->width;
		right_inset=shell_min_u32(inset,task->width-size);
		task_close_frames[index]=(gui_rect){
			task->x+(int32_t)(task->width-size-right_inset),
			task->y+(int32_t)inset,size,size,
		};
	}
	return 0;
}

static bool shell_hit_rect(const gui_rect*rect,gui_point point){
	return !gui_rect_empty(rect)&&gui_rect_contains(rect,point);
}

gui_desktop_shell_hit gui_desktop_shell_hit_test(
	const gui_desktop_shell*shell,gui_point point
){
	gui_desktop_shell_hit none={GUI_DESKTOP_SHELL_HIT_NONE,GUI_DESKTOP_SHELL_NO_INDEX};
	if(!shell||!shell_hit_rect(&shell->layout.bounds,point))return none;
	if(shell->mode==GUI_DESKTOP_SHELL_MODE_MOBILE||shell->launcher_open)
		for(size_t match=0;match<shell->launcher_match_count;match++){
			size_t index=shell->launcher_matches[match];
			if(shell_hit_rect(&shell->layout.apps[index],point))
				return (gui_desktop_shell_hit){GUI_DESKTOP_SHELL_HIT_APP,index};
		}
	if(shell_hit_rect(&shell->layout.launcher_previous,point))
		return (gui_desktop_shell_hit){GUI_DESKTOP_SHELL_HIT_LAUNCHER_PREVIOUS,0};
	if(shell_hit_rect(&shell->layout.launcher_next,point))
		return (gui_desktop_shell_hit){GUI_DESKTOP_SHELL_HIT_LAUNCHER_NEXT,0};
	if(shell->mode==GUI_DESKTOP_SHELL_MODE_DESKTOP)
		for(size_t index=0;index<shell->app_count;index++)
			if(shell_hit_rect(&shell->layout.desktop_apps[index],point))
				return (gui_desktop_shell_hit){GUI_DESKTOP_SHELL_HIT_APP,index};
	for(size_t index=0;index<shell->task_count;index++)
		if(shell_hit_rect(&shell->layout.task_closes[index],point))
			return (gui_desktop_shell_hit){GUI_DESKTOP_SHELL_HIT_TASK_CLOSE,index};
	for(size_t index=0;index<shell->task_count;index++)
		if(shell_hit_rect(&shell->layout.tasks[index],point))
			return (gui_desktop_shell_hit){GUI_DESKTOP_SHELL_HIT_TASK,index};
	if(shell_hit_rect(&shell->layout.task_previous,point))
		return (gui_desktop_shell_hit){GUI_DESKTOP_SHELL_HIT_TASK_PREVIOUS,0};
	if(shell_hit_rect(&shell->layout.task_next,point))
		return (gui_desktop_shell_hit){GUI_DESKTOP_SHELL_HIT_TASK_NEXT,0};
	if(shell_hit_rect(&shell->layout.desktop_previous,point))
		return (gui_desktop_shell_hit){GUI_DESKTOP_SHELL_HIT_DESKTOP_PREVIOUS,0};
	if(shell_hit_rect(&shell->layout.desktop_next,point))
		return (gui_desktop_shell_hit){GUI_DESKTOP_SHELL_HIT_DESKTOP_NEXT,0};
	for(size_t index=0;index<shell->desktop_count;index++)
		if(shell_hit_rect(&shell->layout.desktops[index],point))
			return (gui_desktop_shell_hit){GUI_DESKTOP_SHELL_HIT_DESKTOP,index};
	if(shell_hit_rect(&shell->layout.launcher,point))
		return (gui_desktop_shell_hit){GUI_DESKTOP_SHELL_HIT_LAUNCHER,0};
	if(shell_hit_rect(&shell->layout.nav_back,point))
		return (gui_desktop_shell_hit){GUI_DESKTOP_SHELL_HIT_NAV_BACK,0};
	if(shell_hit_rect(&shell->layout.nav_home,point))
		return (gui_desktop_shell_hit){GUI_DESKTOP_SHELL_HIT_NAV_HOME,0};
	if(shell_hit_rect(&shell->layout.nav_tasks,point))
		return (gui_desktop_shell_hit){GUI_DESKTOP_SHELL_HIT_NAV_TASKS,0};
	return none;
}
