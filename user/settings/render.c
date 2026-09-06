/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"settings-private.h"
#include<errno.h>
#include<net/if.h>
#include<stdio.h>
#include<string.h>

#define SETTINGS_HEADER_HEIGHT 48U
#define SETTINGS_NAVIGATION_WIDTH 156U
#define SETTINGS_INFORMATION_ROW 26U

static const char*const settings_page_names[SETTINGS_PAGE_COUNT]={
	"Display","Input","Network","System",
};

static const char*const settings_theme_names[SETTINGS_THEME_COUNT]={
	"Dark","Light","Contrast",
};

static const char*const settings_density_names[SETTINGS_DENSITY_COUNT]={
	"Compact","Desktop","Touch",
};

static uint32_t settings_subtract(uint32_t value,uint32_t amount){
	return value>amount?value-amount:0;
}

int settings_layout_compute(
	settings_layout*layout,uint32_t width,uint32_t height,
	const gui_theme*theme
){
	uint32_t padding,gap,button_height;
	if(!layout||!width||!height||!theme){errno=EINVAL;return -1;}
	memset(layout,0,sizeof(*layout));
	padding=theme->padding,gap=theme->spacing;
	button_height=theme->control_height;
	if(button_height<22)button_height=22;
	layout->header=(gui_rect){0,0,width,height<SETTINGS_HEADER_HEIGHT?height:SETTINGS_HEADER_HEIGHT};
	layout->narrow=width<560;
	if(!layout->narrow){
		uint32_t nav_width=width<SETTINGS_NAVIGATION_WIDTH?width:SETTINGS_NAVIGATION_WIDTH;
		layout->navigation=(gui_rect){
			0,(int32_t)layout->header.height,nav_width,
			settings_subtract(height,layout->header.height),
		};
		layout->content=(gui_rect){
			(int32_t)nav_width,(int32_t)layout->header.height,
			settings_subtract(width,nav_width),settings_subtract(height,layout->header.height),
		};
		for(size_t index=0;index<SETTINGS_PAGE_COUNT;index++)
			layout->page_buttons[index]=(gui_rect){
				(int32_t)padding,
				layout->navigation.y+(int32_t)padding+(int32_t)(index*(button_height+gap)),
				settings_subtract(nav_width,padding*2),button_height,
			};
	}else{
		uint32_t navigation_height=button_height+padding*2;
		uint32_t available=settings_subtract(width,padding*2+gap*(SETTINGS_PAGE_COUNT-1));
		uint32_t button_width=available/SETTINGS_PAGE_COUNT;
		layout->navigation=(gui_rect){
			0,(int32_t)layout->header.height,width,
			height>layout->header.height?navigation_height:0,
		};
		layout->content=(gui_rect){
			0,layout->navigation.y+(int32_t)layout->navigation.height,width,
			settings_subtract(height,layout->header.height+navigation_height),
		};
		for(size_t index=0;index<SETTINGS_PAGE_COUNT;index++)
			layout->page_buttons[index]=(gui_rect){
				(int32_t)(padding+index*(button_width+gap)),
				layout->navigation.y+(int32_t)padding,button_width,button_height,
			};
	}
	{
		uint32_t content_width=settings_subtract(layout->content.width,padding*2);
		uint32_t segment_width=settings_subtract(content_width,gap*2)/3;
		int32_t theme_y=layout->content.y+(int32_t)padding+214;
		for(size_t index=0;index<SETTINGS_THEME_COUNT;index++)
			layout->theme_buttons[index]=(gui_rect){
				layout->content.x+(int32_t)padding+(int32_t)(index*(segment_width+gap)),
				theme_y,segment_width,button_height,
			};
		for(size_t index=0;index<SETTINGS_DENSITY_COUNT;index++)
			layout->density_buttons[index]=(gui_rect){
				layout->content.x+(int32_t)padding+(int32_t)(index*(segment_width+gap)),
				theme_y+(int32_t)button_height+36,segment_width,button_height,
			};
		layout->refresh_button=(gui_rect){
			layout->content.x+(int32_t)layout->content.width-(int32_t)padding-84,
			layout->content.y+(int32_t)padding,84,button_height,
		};
	}
	return 0;
}

uint32_t settings_layout_hit(
	const settings_layout*layout,gui_point point
){
	if(!layout)return SETTINGS_HIT_NONE;
	for(size_t index=0;index<SETTINGS_PAGE_COUNT;index++)
		if(gui_rect_contains(&layout->page_buttons[index],point))
			return SETTINGS_HIT_PAGE_BASE+(uint32_t)index;
	for(size_t index=0;index<SETTINGS_THEME_COUNT;index++)
		if(gui_rect_contains(&layout->theme_buttons[index],point))
			return SETTINGS_HIT_THEME_BASE+(uint32_t)index;
	for(size_t index=0;index<SETTINGS_DENSITY_COUNT;index++)
		if(gui_rect_contains(&layout->density_buttons[index],point))
			return SETTINGS_HIT_DENSITY_BASE+(uint32_t)index;
	if(gui_rect_contains(&layout->refresh_button,point))return SETTINGS_HIT_REFRESH;
	return SETTINGS_HIT_NONE;
}

static int settings_draw_text(
	gui_canvas*canvas,const gui_rect*frame,const char*text,
	gui_color color,bool centered
){
	const gui_font*font=gui_font_builtin();
	gui_rect saved,clip;
	gui_size measured;
	gui_point origin;
	int result;
	size_t length;
	if(!text||!text[0]||gui_rect_empty(frame))return 0;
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
	result=gui_font_draw(
		canvas,origin,font,text,length,color,GUI_COLOR_TRANSPARENT
	);
	if(gui_canvas_set_clip(canvas,&saved)<0&&result==0)result=-1;
	return result;
}

static int settings_draw_choice(
	settings_app*app,const gui_rect*frame,const char*text,
	uint32_t hit,bool selected
){
	gui_color fill=app->model.theme.surface_alt;
	gui_color foreground=app->model.theme.foreground;
	if(selected||app->pressed_hit==hit)
		fill=app->model.theme.accent,foreground=app->model.theme.accent_text;
	else if(app->hover_hit==hit)
		fill=gui_theme_blend(app->model.theme.accent,fill,64);
	if(gui_canvas_fill_rect(&app->canvas,frame,fill)<0||
		gui_canvas_stroke_rect(
			&app->canvas,frame,app->model.theme.border_width,
			app->hover_hit==hit?app->model.theme.focus:app->model.theme.border
		)<0)return -1;
	return settings_draw_text(&app->canvas,frame,text,foreground,true);
}

static int settings_draw_navigation(settings_app*app){
	if(gui_canvas_fill_rect(
		&app->canvas,&app->layout.navigation,app->model.theme.surface
	)<0)return -1;
	for(size_t index=0;index<SETTINGS_PAGE_COUNT;index++)
		if(settings_draw_choice(
			app,&app->layout.page_buttons[index],settings_page_names[index],
			SETTINGS_HIT_PAGE_BASE+(uint32_t)index,app->model.page==index
		)<0)return -1;
	return 0;
}

static int settings_draw_page_title(settings_app*app,const char*title){
	gui_rect frame={
		app->layout.content.x+(int32_t)app->model.theme.padding,
		app->layout.content.y+(int32_t)app->model.theme.padding,
		settings_subtract(app->layout.content.width,app->model.theme.padding*2),
		app->model.theme.control_height,
	};
	return settings_draw_text(
		&app->canvas,&frame,title,app->model.theme.foreground,false
	);
}

static int settings_draw_information_row(
	settings_app*app,int32_t y,const char*label,const char*value,unsigned index
){
	uint32_t padding=app->model.theme.padding;
	gui_rect row={
		app->layout.content.x+(int32_t)padding,y,
		settings_subtract(app->layout.content.width,padding*2),SETTINGS_INFORMATION_ROW,
	};
	gui_rect label_frame=row,value_frame=row;
	uint32_t label_width=row.width>220?180:row.width/3;
	if(index&1U)if(gui_canvas_fill_rect(
		&app->canvas,&row,app->model.theme.surface
	)<0)return -1;
	label_frame.width=label_width;
	value_frame.x+=(int32_t)label_width+(int32_t)padding;
	value_frame.width=settings_subtract(value_frame.width,label_width+padding);
	if(settings_draw_text(
		&app->canvas,&label_frame,label,app->model.theme.muted,false
	)<0)return -1;
	return settings_draw_text(
		&app->canvas,&value_frame,value,app->model.theme.foreground,false
	);
}

static const char*settings_pixel_format(uint32_t format){
	switch(format){
	case WINDOW_FORMAT_RGB565:return "RGB565";
	case WINDOW_FORMAT_BGR565:return "BGR565";
	case WINDOW_FORMAT_RGB888:return "RGB888";
	case WINDOW_FORMAT_BGR888:return "BGR888";
	case WINDOW_FORMAT_ARGB8888:return "ARGB8888";
	case WINDOW_FORMAT_ABGR8888:return "ABGR8888";
	case WINDOW_FORMAT_BGRA8888:return "BGRA8888";
	case WINDOW_FORMAT_RGBA8888:return "RGBA8888";
	default:return "--";
	}
}

static void settings_append_feature(
	char*buffer,size_t size,const char*name,bool enabled
){
	size_t used;
	if(!enabled||!size)return;
	used=strlen(buffer);
	if(used>=size-1)return;
	(void)snprintf(buffer+used,size-used,"%s%s",used?", ":"",name);
}

static int settings_draw_display(settings_app*app){
	char text[160],features[160]={0};
	int32_t y=app->layout.content.y+(int32_t)app->model.theme.padding+38;
	unsigned row=0;
	const struct window_ioctl_caps*caps=&app->model.display_caps;
	const struct window_ioctl_info*info=&app->model.window_info;
	if(settings_draw_page_title(app,"Display")<0)return -1;
	(void)snprintf(text,sizeof(text),"%u",caps->output_index);
	if(settings_draw_information_row(app,y,"Output",text,row++)<0)return -1;
	y+=SETTINGS_INFORMATION_ROW;
	(void)snprintf(text,sizeof(text),"%u x %u",caps->width,caps->height);
	if(settings_draw_information_row(app,y,"Output size",text,row++)<0)return -1;
	y+=SETTINGS_INFORMATION_ROW;
	(void)snprintf(text,sizeof(text),"%u x %u",info->width,info->height);
	if(settings_draw_information_row(app,y,"Window size",text,row++)<0)return -1;
	y+=SETTINGS_INFORMATION_ROW;
	if(settings_draw_information_row(
		app,y,"Pixel format",settings_pixel_format(info->format),row++
	)<0)return -1;
	y+=SETTINGS_INFORMATION_ROW;
	settings_append_feature(features,sizeof(features),"mmap",caps->features&WINDOW_FEATURE_MMAP);
	settings_append_feature(features,sizeof(features),"damage",caps->features&WINDOW_FEATURE_DAMAGE);
	settings_append_feature(features,sizeof(features),"events",caps->features&WINDOW_FEATURE_EVENTS);
	settings_append_feature(features,sizeof(features),"input",caps->features&WINDOW_FEATURE_INPUT);
	settings_append_feature(features,sizeof(features),"desktops",caps->features&WINDOW_FEATURE_DESKTOPS);
	if(settings_draw_information_row(app,y,"Capabilities",features[0]?features:"--",row++)<0)return -1;
	y+=SETTINGS_INFORMATION_ROW;
	(void)snprintf(text,sizeof(text),"%llu",(unsigned long long)caps->output_generation);
	if(settings_draw_information_row(app,y,"Generation",text,row)<0)return -1;
	{
		gui_rect label=app->layout.theme_buttons[0];
		label.y-=22,label.height=18;
		label.width=settings_subtract(app->layout.content.width,app->model.theme.padding*2);
		if(settings_draw_text(&app->canvas,&label,"Theme",app->model.theme.muted,false)<0)return -1;
		for(size_t index=0;index<SETTINGS_THEME_COUNT;index++)
			if(settings_draw_choice(
				app,&app->layout.theme_buttons[index],settings_theme_names[index],
				SETTINGS_HIT_THEME_BASE+(uint32_t)index,app->model.theme_mode==index
			)<0)return -1;
		label=app->layout.density_buttons[0];
		label.y-=22,label.height=18;
		label.width=settings_subtract(app->layout.content.width,app->model.theme.padding*2);
		if(settings_draw_text(&app->canvas,&label,"Density",app->model.theme.muted,false)<0)return -1;
		for(size_t index=0;index<SETTINGS_DENSITY_COUNT;index++)
			if(settings_draw_choice(
				app,&app->layout.density_buttons[index],settings_density_names[index],
				SETTINGS_HIT_DENSITY_BASE+(uint32_t)index,app->model.density==index
			)<0)return -1;
	}
	return 0;
}

static int settings_draw_input(settings_app*app){
	int32_t y=app->layout.content.y+(int32_t)app->model.theme.padding+42;
	uint32_t padding=app->model.theme.padding;
	if(settings_draw_page_title(app,"Input")<0)return -1;
	if(!app->model.input_source_count){
		gui_rect empty={
			app->layout.content.x+(int32_t)padding,y,
			settings_subtract(app->layout.content.width,padding*2),32,
		};
		return settings_draw_text(
			&app->canvas,&empty,"No directed input sources observed",
			app->model.theme.muted,false
		);
	}
	for(size_t index=0;index<app->model.input_source_count;index++){
		const settings_input_source*source=&app->model.input_sources[index];
		gui_rect row={
			app->layout.content.x+(int32_t)padding,y,
			settings_subtract(app->layout.content.width,padding*2),44,
		};
		gui_rect first=row,second=row;
		char identity[128],activity[128];
		if(index&1U)if(gui_canvas_fill_rect(
			&app->canvas,&row,app->model.theme.surface
		)<0)return -1;
		(void)snprintf(
			identity,sizeof(identity),"%s  bus %04x  %04x:%04x  v%04x",
			settings_input_kind_name(source->kind),source->bustype,
			source->vendor,source->product,source->version
		);
		(void)snprintf(
			activity,sizeof(activity),"%llu events  sequence %llu  %llu ms",
			(unsigned long long)source->events,(unsigned long long)source->sequence,
			(unsigned long long)source->timestamp_ms
		);
		first.height=20,second.y+=22,second.height=18;
		if(settings_draw_text(
			&app->canvas,&first,identity,app->model.theme.foreground,false
		)<0||settings_draw_text(
			&app->canvas,&second,activity,app->model.theme.muted,false
		)<0)return -1;
		y+=46;
		if(y>=app->layout.content.y+(int32_t)app->layout.content.height)break;
	}
	return 0;
}

static int settings_draw_refresh(settings_app*app){
	return settings_draw_choice(
		app,&app->layout.refresh_button,"Refresh",SETTINGS_HIT_REFRESH,false
	);
}

static int settings_draw_network(settings_app*app){
	int32_t y=app->layout.content.y+(int32_t)app->model.theme.padding+42;
	uint32_t padding=app->model.theme.padding;
	if(settings_draw_page_title(app,"Network")<0||settings_draw_refresh(app)<0)return -1;
	if(!app->model.network_valid||!app->model.network.count){
		gui_rect empty={
			app->layout.content.x+(int32_t)padding,y,
			settings_subtract(app->layout.content.width,padding*2),32,
		};
		return settings_draw_text(
			&app->canvas,&empty,"No network interface data",
			app->model.theme.muted,false
		);
	}
	for(size_t index=0;index<app->model.network.count;index++){
		const settings_network_interface*item=&app->model.network.interfaces[index];
		gui_rect row={
			app->layout.content.x+(int32_t)padding,y,
			settings_subtract(app->layout.content.width,padding*2),48,
		};
		gui_rect first=row,second=row;
		char summary[160],detail[160],mac[32]="--";
		if(item->mac_valid)(void)snprintf(
			mac,sizeof(mac),"%02x:%02x:%02x:%02x:%02x:%02x",
			item->mac[0],item->mac[1],item->mac[2],
			item->mac[3],item->mac[4],item->mac[5]
		);
		(void)snprintf(
			summary,sizeof(summary),"%s  #%u  %s%s",
			item->name,item->index,item->flags&IFF_UP?"UP":"DOWN",
			item->flags&IFF_RUNNING?"  RUNNING":""
		);
		(void)snprintf(
			detail,sizeof(detail),"IPv4 %s%s%s  MTU %d  MAC %s",
			item->address_valid?item->ipv4:"--",
			item->address_valid&&item->netmask[0]?" / ":"",
			item->address_valid&&item->netmask[0]?item->netmask:"",
			item->mtu,mac
		);
		if(index&1U)if(gui_canvas_fill_rect(
			&app->canvas,&row,app->model.theme.surface
		)<0)return -1;
		first.height=20,second.y+=24,second.height=18;
		if(settings_draw_text(
			&app->canvas,&first,summary,app->model.theme.foreground,false
		)<0||settings_draw_text(
			&app->canvas,&second,detail,app->model.theme.muted,false
		)<0)return -1;
		y+=50;
		if(y>=app->layout.content.y+(int32_t)app->layout.content.height)break;
	}
	return 0;
}

static int settings_draw_system(settings_app*app){
	const settings_system_info*info=&app->model.system;
	int32_t y=app->layout.content.y+(int32_t)app->model.theme.padding+42;
	char text[160];
	unsigned row=0;
	if(settings_draw_page_title(app,"System")<0||settings_draw_refresh(app)<0)return -1;
	if(!app->model.system_valid){
		gui_rect empty={
			app->layout.content.x+(int32_t)app->model.theme.padding,y,
			settings_subtract(app->layout.content.width,app->model.theme.padding*2),32,
		};
		return settings_draw_text(
			&app->canvas,&empty,"No system information data",
			app->model.theme.muted,false
		);
	}
	if(settings_draw_information_row(app,y,"Operating system",info->sysname,row++)<0)return -1;
	y+=SETTINGS_INFORMATION_ROW;
	if(settings_draw_information_row(app,y,"Node",info->nodename,row++)<0)return -1;
	y+=SETTINGS_INFORMATION_ROW;
	if(settings_draw_information_row(app,y,"Release",info->release,row++)<0)return -1;
	y+=SETTINGS_INFORMATION_ROW;
	if(settings_draw_information_row(app,y,"Machine",info->machine,row++)<0)return -1;
	y+=SETTINGS_INFORMATION_ROW;
	if(settings_draw_information_row(app,y,"Processor",info->cpu_name[0]?info->cpu_name:"--",row++)<0)return -1;
	y+=SETTINGS_INFORMATION_ROW;
	(void)snprintf(text,sizeof(text),"%u",info->cpu_count);
	if(settings_draw_information_row(app,y,"Logical CPUs",text,row++)<0)return -1;
	y+=SETTINGS_INFORMATION_ROW;
	(void)snprintf(text,sizeof(text),"%llu MiB",(unsigned long long)(info->memory_total_kib/1024));
	if(settings_draw_information_row(app,y,"Memory",text,row++)<0)return -1;
	y+=SETTINGS_INFORMATION_ROW;
	(void)snprintf(
		text,sizeof(text),"%llu MiB free, %llu MiB available",
		(unsigned long long)(info->memory_free_kib/1024),
		(unsigned long long)(info->memory_available_kib/1024)
	);
	return settings_draw_information_row(app,y,"Memory status",text,row);
}

int settings_render(settings_app*app){
	gui_rect damage;
	int result,saved;
	if(!app||!app->window_alive||!gui_canvas_valid(&app->canvas)){
		errno=EINVAL;
		return -1;
	}
	if(!app->model.dirty)return 0;
	if(settings_layout_compute(
		&app->layout,app->canvas.width,app->canvas.height,&app->model.theme
	)<0||gui_canvas_clear(&app->canvas,app->model.theme.background)<0||
		gui_canvas_fill_rect(
			&app->canvas,&app->layout.header,app->model.theme.surface_alt
		)<0)return -1;
	{
		gui_rect title=gui_rect_inset(&app->layout.header,app->model.theme.padding);
		if(settings_draw_text(
			&app->canvas,&title,"Settings",app->model.theme.foreground,false
		)<0||settings_draw_navigation(app)<0)return -1;
	}
	switch(app->model.page){
	case SETTINGS_PAGE_DISPLAY:result=settings_draw_display(app);break;
	case SETTINGS_PAGE_INPUT:result=settings_draw_input(app);break;
	case SETTINGS_PAGE_NETWORK:result=settings_draw_network(app);break;
	case SETTINGS_PAGE_SYSTEM:result=settings_draw_system(app);break;
	default:errno=EINVAL;return -1;
	}
	if(result<0)return -1;
	if(settings_accessibility_publish(app)<0)return -1;
	if(!gui_canvas_take_damage(&app->canvas,&damage)){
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
	app->model.dirty=false;
	return 1;
}
