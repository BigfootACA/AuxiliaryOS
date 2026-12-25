/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"ui.h"
#include<gui/lvgl-fonts.h>
#include<gui/lvgl-dialog.h>
#include<gui/lvgl-material.h>
#include<gui/i18n.h>
#include<errno.h>
#include<linux/input-event-codes.h>
#include<lvgl.h>
#include<stdarg.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>

#define BUSMGR_ICON_SEARCH "\xEF\x80\x82"
#define BUSMGR_TREE_WIDTH 300

enum busmgr_tab{
	BUSMGR_TAB_PROPERTIES,
	BUSMGR_TAB_METHODS,
	BUSMGR_TAB_CHANNELS,
	BUSMGR_TAB_EVENTS,
	BUSMGR_TAB_COUNT,
};

typedef struct busmgr_call_dialog busmgr_call_dialog;
typedef struct busmgr_tree_row busmgr_tree_row;
typedef struct busmgr_detail_row busmgr_detail_row;
typedef struct busmgr_detail_list busmgr_detail_list;
typedef struct busmgr_ui busmgr_ui;

#define BUSMGR_DIALOG_WIDTH 560

struct busmgr_call_dialog{
	aux_lv_dialog*dialog;
	lv_obj_t*input_field;
	lv_obj_t*input;
	lv_obj_t*result_box;
	lv_obj_t*result;
	lv_obj_t*chips[5];
	char path[BUSMGR_PATH_MAX];
	char name[BUSMGR_NAME_MAX];
	busmgr_argument_type type;
	uint64_t request;
	bool closed;
};

struct busmgr_tree_row {
	const busmgr_entry *entry;
	bool header;
	uint64_t key;
	bool is_folder;
	char folder_name[BUSMGR_NAME_MAX];
	char folder_path[BUSMGR_PATH_MAX];
	size_t child_count;
};

struct busmgr_detail_row{
	char name[BUSMGR_NAME_MAX];
	uint64_t key;
	size_t entry;
};

/* One kind of member of one path. Rows own their names, so a new listing cannot leave them stale. */
struct busmgr_detail_list{
	lv_obj_t*list;
	aux_m3_recycler*recycler;
	busmgr_detail_row*rows;
	size_t count;
	uint64_t epoch,revision,press_key;
	int64_t kind;
	char path[BUSMGR_PATH_MAX];
};

struct busmgr_ui{
	busmgr_model*model;
	lv_obj_t*screen;
	lv_obj_t*navigation;
	lv_obj_t*tree_pane;
	lv_obj_t*details_pane;
	lv_obj_t *crumbs;
	lv_obj_t*tree;
	aux_m3_recycler*tree_recycler;
	busmgr_tree_row*tree_rows;
	size_t tree_row_count,tree_row_capacity,tree_shown;
	uint64_t tree_revision;
	lv_obj_t*tree_press_holder;
	uint64_t tree_press_key,tree_press_ticket;
	char current_dir[BUSMGR_PATH_MAX];
	uint64_t tree_structure_hash;
	bool tree_structure_valid;
	lv_obj_t*filter;
	lv_obj_t*tree_status;
	lv_obj_t*path_label;
	lv_obj_t*tabs;
	lv_obj_t*pages[BUSMGR_TAB_COUNT];
	busmgr_detail_list details[BUSMGR_TAB_EVENTS];
	lv_obj_t*events_text;
	aux_lv_dialog*value_dialog;
	busmgr_call_dialog*call;
	uint32_t stale_tabs;
	bool tree_empty;
	bool details_open;
	bool sync_pending;
	/* A window loop watches the flags, so the tick may stop or sleep longer. */
	bool turned;
	bool throttled;
};

static busmgr_ui busmgr_main;

static void busmgr_enter_dir(const char*path);
static int refresh_tree(void);
static lv_timer_t*busmgr_timer;
static FILE*trace_file;

static void busmgr_sync(void*unused);
static void update_call_dialog(void);
static void refresh_details_page(uint32_t tab);

static void trace(const char*format,...){
	char text[1024];
	va_list args;
	int length;
	if(!trace_file)return;
	va_start(args,format);
	length=vsnprintf(text,sizeof(text),format,args);
	va_end(args);
	if(length<0)return;
	if((size_t)length>=sizeof(text))length=sizeof(text)-1U;
	(void)fwrite(text,1,(size_t)length,trace_file);
	fputc('\n',trace_file);
	fflush(trace_file);
}

static const char*error_reason(int error){
	switch(error){
		case ENOENT:return _("Not found");
		case EACCES:
		case EPERM:return _("Permission denied");
		case EBUSY:return _("Busy");
		case ENOMEM:return _("Out of memory");
		default:return _("Unknown error");
	}
}

static const char*model_error_text(const busmgr_model*model){
	static char text[160];
	const char*reason=error_reason(model->error_code);
	const char*format;
	switch(model->error){
		case BUSMGR_ERROR_LIST:format=_("Could not list objects: %s");break;
		case BUSMGR_ERROR_WATCH:format=_("Could not watch properties: %s");break;
		case BUSMGR_ERROR_NAME_WATCH:format=_("Could not watch object names: %s");break;
		case BUSMGR_ERROR_READ:format=_("Could not read properties: %s");break;
		case BUSMGR_ERROR_SUBSCRIBE:format=_("Could not subscribe: %s");break;
		default:return "";
	}
	snprintf(text,sizeof(text),format,reason);
	return text;
}

static const char*property_text(
	const busmgr_model*model,const char*name,const char**value
){
	const char*cached=NULL;
	busmgr_value_state state=busmgr_property_state(model,name,&cached);
	if(value)*value=cached;
	switch(state){
		case BUSMGR_VALUE_PRESENT:return cached?cached:"";
		case BUSMGR_VALUE_NONE:return _("(no value)");
		case BUSMGR_VALUE_UNAVAILABLE:return _("(unavailable)");
		default:return _("(unreadable)");
	}
}

static void trace_dialog_geometry(const char*kind,lv_obj_t*dialog){
	lv_area_t area;
	lv_obj_t*screen=busmgr_main.screen;
	if(!trace_file||!dialog||!screen)return;
	lv_obj_update_layout(dialog);
	lv_obj_get_coords(dialog,&area);
	trace("dialog kind=%s x=%d y=%d width=%d height=%d screen=%d,%d",kind,
		(int)area.x1,(int)area.y1,(int)lv_area_get_width(&area),
		(int)lv_area_get_height(&area),lv_obj_get_width(screen),lv_obj_get_height(screen));
}

static void trace_body(const char*tag,uint64_t request,const char*text){
	if(!trace_file)return;
	fprintf(trace_file,"%s request=%llu ",tag,(unsigned long long)request);
	if(text)fputs(text,trace_file);
	fputc('\n',trace_file);
	fflush(trace_file);
}

static void busmgr_schedule(void){
	if(busmgr_main.sync_pending)return;
	busmgr_main.sync_pending=true;
	lv_async_call(busmgr_sync,NULL);
}

static const char*kind_icon(int64_t kind){
	switch(kind){
		case IPCBUS_OBJ_CHANNEL:return LV_SYMBOL_BELL;
		case IPCBUS_OBJ_METHOD:return LV_SYMBOL_PLAY;
		case IPCBUS_OBJ_PROPERTY:return LV_SYMBOL_EDIT;
		default:return LV_SYMBOL_FILE;
	}
}

static const char*kind_name(int64_t kind){
	switch(kind){
		case IPCBUS_OBJ_CHANNEL:return _("Channel");
		case IPCBUS_OBJ_METHOD:return _("Method");
		case IPCBUS_OBJ_PROPERTY:return _("Property");
		default:return _("Object");
	}
}

static void apply_mode(void)
{
	bool show_details = !busmgr_main.model->mobile || busmgr_main.details_open;
	bool in_subdir = busmgr_main.current_dir[0] && strcmp(busmgr_main.current_dir, "/") != 0;
	bool show_nav = (busmgr_main.model->mobile && busmgr_main.details_open) || in_subdir;

	if (busmgr_main.model->mobile) {
		if (show_details)
			lv_obj_add_flag(busmgr_main.tree_pane, LV_OBJ_FLAG_HIDDEN);
		else
			lv_obj_remove_flag(busmgr_main.tree_pane, LV_OBJ_FLAG_HIDDEN);
		if (show_details)
			lv_obj_remove_flag(busmgr_main.details_pane, LV_OBJ_FLAG_HIDDEN);
		else
			lv_obj_add_flag(busmgr_main.details_pane, LV_OBJ_FLAG_HIDDEN);
	} else {
		lv_obj_remove_flag(busmgr_main.tree_pane, LV_OBJ_FLAG_HIDDEN);
		lv_obj_remove_flag(busmgr_main.details_pane, LV_OBJ_FLAG_HIDDEN);
	}
	if (busmgr_main.navigation) {
		if (show_nav)
			lv_obj_remove_flag(busmgr_main.navigation, LV_OBJ_FLAG_HIDDEN);
		else
			lv_obj_add_flag(busmgr_main.navigation, LV_OBJ_FLAG_HIDDEN);
	}
}

static void select_tab(enum busmgr_tab tab){
	if(busmgr_main.tabs)lv_tabview_set_active(busmgr_main.tabs,(uint32_t)tab,LV_ANIM_OFF);
}

static void target_free(lv_event_t*event){
	free(lv_event_get_user_data(event));
}

static void tree_target_clicked(lv_event_t*event){
	lv_obj_t*item=lv_event_get_current_target(event);
	busmgr_tree_row*row;
	size_t index;
	uint64_t key;
	uint64_t ticket;
	if(aux_m3_recycler_item(item,&index,&key,&ticket)||index>=busmgr_main.tree_row_count){
		busmgr_main.tree_press_holder=NULL;
		return;
	}
	if(!busmgr_main.tree_press_holder){
		if(!ticket||!aux_m3_recycler_ticket_valid(item,ticket))return;
	}else if(busmgr_main.tree_press_holder!=item||busmgr_main.tree_press_key!=key||
		busmgr_main.tree_press_ticket!=ticket||
		!aux_m3_recycler_ticket_valid(item,busmgr_main.tree_press_ticket)){
		busmgr_main.tree_press_holder=NULL;
		return;
	}
	busmgr_main.tree_press_holder=NULL;
	row=&busmgr_main.tree_rows[index];
	if(key!=row->key)return;
	if(row->is_folder){
		busmgr_enter_dir(row->folder_path);
		return;
	}
	if(row->header)busmgr_select_path(busmgr_main.model,row->entry->path);
	else busmgr_select_object(
		busmgr_main.model,row->entry->path,row->entry->name,row->entry->kind
	);
	if(row->header)select_tab(BUSMGR_TAB_PROPERTIES);
	else if(row->entry->kind==IPCBUS_OBJ_PROPERTY)select_tab(BUSMGR_TAB_PROPERTIES);
	else if(row->entry->kind==IPCBUS_OBJ_METHOD)select_tab(BUSMGR_TAB_METHODS);
	else if(row->entry->kind==IPCBUS_OBJ_CHANNEL)select_tab(BUSMGR_TAB_CHANNELS);
	/* A header only borrows its first member's entry, so it is traced as the path itself. */
	int64_t kind=row->header?0:row->entry->kind;
	trace("selected path=%s name=%s kind=%lld tab=%u",row->entry->path,
		row->header?"":row->entry->name,(long long)kind,
		kind==IPCBUS_OBJ_METHOD?BUSMGR_TAB_METHODS:
		kind==IPCBUS_OBJ_CHANNEL?BUSMGR_TAB_CHANNELS:BUSMGR_TAB_PROPERTIES);
	busmgr_main.details_open=true;
	apply_mode();
	busmgr_schedule();
}

static void tree_target_pressed(lv_event_t*event){
	size_t index;
	lv_obj_t*item=lv_event_get_current_target(event);
	if(aux_m3_recycler_item(item,&index,&busmgr_main.tree_press_key,
		&busmgr_main.tree_press_ticket)==0)
		busmgr_main.tree_press_holder=item;
	else busmgr_main.tree_press_holder=NULL,busmgr_main.tree_press_key=0,
		busmgr_main.tree_press_ticket=0;
	(void)index;
}

static lv_obj_t*tree_row_create(lv_obj_t*parent,void*opaque){
	lv_obj_t*item=aux_m3_list_item(parent,LV_SYMBOL_FILE,"","");
	(void)opaque;
	if(item){
		lv_obj_add_event_cb(item,tree_target_clicked,LV_EVENT_CLICKED,NULL);
		lv_obj_add_event_cb(item,tree_target_pressed,LV_EVENT_PRESSED,NULL);
		lv_group_remove_obj(item);
	}
	return item;
}

static void tree_row_labels(
	lv_obj_t*item,const char*icon,const char*headline,const char*supporting,
	const char*path,const char*name,bool selected
){
	const aux_m3_scheme*scheme=aux_m3_scheme_current();
	bool member=name&&*name,header=!member&&path&&path[0];
	lv_obj_t*icon_label=lv_obj_get_child(item,0);
	if(icon_label)lv_label_set_text(icon_label,icon?icon:LV_SYMBOL_FILE);
	aux_m3_list_item_set_headline(item,headline);
	aux_m3_list_item_set_supporting(item,supporting);
	lv_obj_set_style_pad_left(item,aux_m3_dp(member?32:14),0);
	lv_obj_set_style_radius(item,aux_m3_dp(12),0);
	if(header&&!selected){
		lv_obj_set_style_bg_color(item,scheme->surface_container,0);
		lv_obj_set_style_bg_opa(item,LV_OPA_60,0);
	}
	aux_m3_list_item_set_selected(item,selected);
}

static int tree_row_bind(
	lv_obj_t*item,size_t index,uint64_t key,uint64_t ticket,void*opaque
){
	busmgr_ui*ui=opaque;
	busmgr_tree_row*row;
	busmgr_model*model=ui->model;
	bool selected;
	(void)ticket;
	if(ui->tree_empty&&index==0&&key==UINT64_MAX){
		tree_row_labels(item,LV_SYMBOL_FILE,_("No matching objects"),"","","",false);
		return 0;
	}
	if(index>=ui->tree_row_count||key==0)return -(errno=EINVAL);
	row=&ui->tree_rows[index];
	if(row->key!=key)return -(errno=EAGAIN);
	if(row->is_folder){
		tree_row_labels(item,LV_SYMBOL_DIRECTORY,row->folder_name,NULL,
			row->folder_path,NULL,false);
		return 0;
	}
	if(row->header)selected=!model->name[0]&&!strcmp(model->path,row->entry->path);
	else selected=!strcmp(model->path,row->entry->path)&&!strcmp(model->name,row->entry->name)&&
		model->selected_kind==row->entry->kind;
	tree_row_labels(item,row->header?LV_SYMBOL_DIRECTORY:kind_icon(row->entry->kind),
		row->header?row->entry->path:row->entry->name,
		row->header?NULL:(row->entry->description?row->entry->description:kind_name(row->entry->kind)),
		row->entry->path,row->header?NULL:row->entry->name,selected);
	return 0;
}

static void tree_row_unbind(
	lv_obj_t*item,size_t index,uint64_t key,uint64_t ticket,void*opaque
){
	(void)index,(void)key,(void)ticket,(void)opaque;
	if(item){
		aux_m3_list_item_set_headline(item,"");
		aux_m3_list_item_set_supporting(item,NULL);
		aux_m3_list_item_set_selected(item,false);
		(void)aux_lv_set_accessible_name(item,NULL);
	}
}

static void tree_row_destroy(lv_obj_t*item,void*opaque){
	(void)item,(void)opaque;
}

static void add_tree_descriptor(const busmgr_entry*entry,bool header){
	busmgr_tree_row*grown;
	size_t capacity;
	if(busmgr_main.tree_row_count==busmgr_main.tree_row_capacity){
		capacity=busmgr_main.tree_row_capacity?busmgr_main.tree_row_capacity*2U:256U;
		if(!(grown=realloc(busmgr_main.tree_rows,capacity*sizeof(*grown))))return;
		busmgr_main.tree_rows=grown,busmgr_main.tree_row_capacity=capacity;
	}
	uint64_t key=UINT64_C(0xcbf29ce484222325);
	const char*name=header?"":entry->name;
	for(const char*text=entry->path;*text;text++)key=(key^(unsigned char)*text)*UINT64_C(0x100000001b3);
	for(const char*text=name;*text;text++)key=(key^(unsigned char)*text)*UINT64_C(0x100000001b3);
	key=(key^(unsigned char)(header?0:entry->kind))*UINT64_C(0x100000001b3);
	if(!key)key=1;
	for(;;key++){
		bool used=false;
		for(size_t i=0;i<busmgr_main.tree_row_count;i++)
			if(busmgr_main.tree_rows[i].key==key){used=true;break;}
		if(!used)break;
	}
	busmgr_main.tree_rows[busmgr_main.tree_row_count++]=(busmgr_tree_row){
		.entry=entry,.header=header,
		.key=key,
	};
}

static void add_folder_descriptor(const char*name,const char*path,size_t count){
	busmgr_tree_row*grown;
	size_t capacity;
	if(busmgr_main.tree_row_count==busmgr_main.tree_row_capacity){
		capacity=busmgr_main.tree_row_capacity?busmgr_main.tree_row_capacity*2U:256U;
		if(!(grown=realloc(busmgr_main.tree_rows,capacity*sizeof(*grown))))return;
		busmgr_main.tree_rows=grown,busmgr_main.tree_row_capacity=capacity;
	}
	busmgr_main.tree_rows[busmgr_main.tree_row_count++]=(busmgr_tree_row){
		.is_folder=true,.child_count=count,
	};
	busmgr_tree_row*row=&busmgr_main.tree_rows[busmgr_main.tree_row_count-1];
	snprintf(row->folder_name,sizeof(row->folder_name),"%s",name);
	snprintf(row->folder_path,sizeof(row->folder_path),"%s",path);
	row->key=UINT64_C(1469598103934665603);
	for(const char*text=row->folder_path;*text;text++)
		row->key=(row->key^(unsigned char)*text)*UINT64_C(1099511628211);
	if(!row->key)row->key=1;
}

static uint64_t tree_row_key(size_t index,void*opaque){
	busmgr_ui*ui=opaque;
	return index<ui->tree_row_count?ui->tree_rows[index].key:UINT64_MAX;
}

static int tree_row_find(uint64_t key,size_t*index,void*opaque){
	busmgr_ui*ui=opaque;
	if(ui->tree_empty&&key==UINT64_MAX){if(index)*index=0;return 0;}
	for(size_t i=0;i<ui->tree_row_count;i++)if(ui->tree_rows[i].key==key){
		if(index)*index=i;
		return 0;
	}
	return -(errno=ENOENT);
}

static void busmgr_enter_dir(const char*path){
	if(!path||!path[0])path="/";
	snprintf(busmgr_main.current_dir,sizeof(busmgr_main.current_dir),"%s",path);
	busmgr_main.details_open=false;
	if(busmgr_main.tree)lv_obj_scroll_to_y(busmgr_main.tree,0,LV_ANIM_OFF);
	if(busmgr_main.crumbs)lv_obj_clean(busmgr_main.crumbs);
	apply_mode();
	(void)refresh_tree();
	busmgr_schedule();
}

static bool busmgr_go_up(void){
	char*slash;
	if(!busmgr_main.current_dir[0]||!strcmp(busmgr_main.current_dir,"/"))return false;
	slash=strrchr(busmgr_main.current_dir,'/');
	if(!slash||slash==busmgr_main.current_dir)
		snprintf(busmgr_main.current_dir,sizeof(busmgr_main.current_dir),"/");
	else *slash=0;
	busmgr_enter_dir(busmgr_main.current_dir);
	return true;
}

static void crumb_clicked(lv_event_t*event){
	const char*path=lv_event_get_user_data(event);
	if(path)busmgr_enter_dir(path);
}

static void refresh_breadcrumbs(void){
	lv_obj_t*button;
	if(!busmgr_main.crumbs)return;
	lv_obj_clean(busmgr_main.crumbs);
	button=aux_m3_button(busmgr_main.crumbs,AUX_M3_BUTTON_TEXT,LV_SYMBOL_HOME,"/");
	if(button){
		char*path=strdup("/");
		if(path){
			lv_obj_add_event_cb(button,crumb_clicked,LV_EVENT_CLICKED,path);
			lv_obj_add_event_cb(button,target_free,LV_EVENT_DELETE,path);
		}
	}
	if(busmgr_main.current_dir[0]&&strcmp(busmgr_main.current_dir,"/")){
		button=aux_m3_button(busmgr_main.crumbs,AUX_M3_BUTTON_TONAL,NULL,
			busmgr_main.current_dir);
		if(button){
			char*path=strdup(busmgr_main.current_dir);
			if(path){
				lv_obj_add_event_cb(button,crumb_clicked,LV_EVENT_CLICKED,path);
				lv_obj_add_event_cb(button,target_free,LV_EVENT_DELETE,path);
			}
		}
	}
}


static int refresh_tree(void){
	busmgr_model*model=busmgr_main.model;
	const char*last_path=NULL;
	char status[160];
	int result=0;
	if(!busmgr_main.tree)return -(errno=EINVAL);
	if(!busmgr_main.current_dir[0])snprintf(busmgr_main.current_dir,
		sizeof(busmgr_main.current_dir),"/");
	refresh_breadcrumbs();
	busmgr_main.tree_row_count=0;
	busmgr_main.tree_shown=0;
	if(model->filter[0]){
		for(size_t i=0;i<model->count;i++){
			busmgr_entry*entry=&model->entries[i];
			if(!busmgr_entry_visible(model,entry))continue;
			if(!last_path||strcmp(last_path,entry->path)){
				last_path=entry->path;
				add_tree_descriptor(entry,true);
			}
			add_tree_descriptor(entry,false);
			busmgr_main.tree_shown++;
		}
	}else{
		const char*dir=busmgr_main.current_dir;
		size_t dir_len=!strcmp(dir,"/")?0U:strlen(dir);
		for(size_t i=0;i<model->count;i++){
			busmgr_entry*entry=&model->entries[i];
			const char*rest,*slash;
			char folder[BUSMGR_NAME_MAX],path[BUSMGR_PATH_MAX];
			size_t length;
			if(!busmgr_entry_visible(model,entry))continue;
			if(!strcmp(entry->path,dir)){
				add_tree_descriptor(entry,false),busmgr_main.tree_shown++;
				continue;
			}
			if(dir_len&&!strncmp(entry->path,dir,dir_len)&&entry->path[dir_len]=='/')
				rest=entry->path+dir_len+1U;
			else if(!dir_len&&entry->path[0]=='/')rest=entry->path+1;
			else continue;
			if(!*rest)continue;
			slash=strchr(rest,'/');
			length=slash?(size_t)(slash-rest):strlen(rest);
			if(length>=sizeof(folder))length=sizeof(folder)-1U;
			memcpy(folder,rest,length),folder[length]=0;
			snprintf(path,sizeof(path),dir_len?"%s/%s":"/%s",dir,folder);
			bool exists=false;
			for(size_t row=0;row<busmgr_main.tree_row_count;row++)
				if(busmgr_main.tree_rows[row].is_folder&&!strcmp(
					busmgr_main.tree_rows[row].folder_path,path)){exists=true;break;}
			if(!exists)add_folder_descriptor(folder,path,1),busmgr_main.tree_shown++;
		}
	}
	busmgr_main.tree_empty=!busmgr_main.tree_shown;
	if(busmgr_main.tree_recycler&&aux_m3_recycler_set_model(busmgr_main.tree_recycler,&(aux_m3_recycler_model){
		.count=busmgr_main.tree_empty?1:busmgr_main.tree_row_count,
		/* Keep the source epoch stable so a refresh can restore a stable-ID
		 * anchor; revision still forces visible rows to rebind. */
		.epoch=busmgr_main.model->source_epoch,.revision=++busmgr_main.tree_revision,
		.min_height=aux_m3_dp(56),.estimate_height=aux_m3_dp(72),
		.max_height=aux_m3_dp(72),.gap=lv_obj_get_style_pad_row(busmgr_main.tree,0),
		.layout_revision=1,.key_at=tree_row_key,.find=tree_row_find,
		.create=tree_row_create,.bind=tree_row_bind,.unbind=tree_row_unbind,
		.destroy=tree_row_destroy,.opaque=&busmgr_main,
	})<0){
		snprintf(status,sizeof(status),"%s: %s",_("Cannot show objects"),strerror(errno));
		result=-1;
	}else if(model->error!=BUSMGR_ERROR_NONE)
		snprintf(status,sizeof(status),"%s",model_error_text(model));
	else snprintf(status,sizeof(status),_("%zu objects shown"),busmgr_main.tree_shown);
	if(busmgr_main.tree_status)lv_label_set_text(busmgr_main.tree_status,status);
	return result;
}

static int refresh_tree_selection(void){
	return busmgr_main.tree_recycler?aux_m3_recycler_invalidate(busmgr_main.tree_recycler):
		-(errno=EINVAL);
}

static void add_empty(lv_obj_t*parent,const char*text){
	lv_obj_t*label=aux_m3_text(parent,AUX_M3_TEXT_BODY_SMALL,text);
	lv_obj_set_width(label,LV_PCT(100));
	lv_obj_set_style_text_align(label,LV_TEXT_ALIGN_CENTER,0);
	lv_obj_set_style_pad_ver(label,aux_m3_dp(24),0);
}

typedef struct busmgr_value_build{const char*value;}busmgr_value_build;

static void build_value_dialog(lv_obj_t*content,void*opaque){
	busmgr_value_build*build=opaque;
	lv_obj_t*box=lv_obj_create(content);
	lv_obj_t*text=lv_label_create(box);
	lv_obj_set_size(box,LV_PCT(100),aux_m3_dp(180));
	lv_obj_set_scroll_dir(box,LV_DIR_VER);
	lv_label_set_text(text,build->value?build->value:"");
	lv_label_set_long_mode(text,LV_LABEL_LONG_WRAP);
	lv_obj_set_width(text,LV_PCT(100));
	lv_obj_set_style_text_font(text,aux_lv_font_px(14),0);
}

static void value_dialog_done(
	void*opaque,aux_lv_dialog_response response,const char*text
){
	(void)opaque,(void)response,(void)text;
	busmgr_main.value_dialog=NULL;
}

static void value_dialog(const char*path,const char*name,const char*value){
	busmgr_value_build build={value};
	busmgr_main.value_dialog=aux_lv_dialog_show(
		aux_lv_window_for_display(lv_obj_get_display(busmgr_main.screen)),
		&(struct aux_lv_dialog_options){
			.kind=AUX_LV_DIALOG_CUSTOM,.title=name,.message=path,
			.width=aux_m3_dp(BUSMGR_DIALOG_WIDTH),.build=build_value_dialog,
			.build_opaque=&build,
			.accept_label=_("Close"),
		},value_dialog_done,NULL
	);
	if(busmgr_main.value_dialog){
		trace_body("value-body",0,value?value:"");
		trace_dialog_geometry("value",aux_lv_dialog_content(busmgr_main.value_dialog));
	}
	trace("value path=%s name=%s",path,name);
}

static void call_type_changed(lv_event_t*event){
	busmgr_call_dialog*context=lv_event_get_user_data(event);
	lv_obj_t*target=lv_event_get_target(event);
	if(!context||!target)return;
	for(unsigned i=0;i<5;i++)if(context->chips[i]==target){
		context->type=(busmgr_argument_type)i;
		for(unsigned j=0;j<5;j++){
			if(context->chips[j]==target)lv_obj_add_state(context->chips[j],LV_STATE_CHECKED);
			else lv_obj_remove_state(context->chips[j],LV_STATE_CHECKED);
		}
		trace("argument type=%u",(unsigned)context->type);
		break;
	}
	if(context->type==BUSMGR_ARGUMENT_NONE)lv_obj_add_flag(context->input_field,LV_OBJ_FLAG_HIDDEN);
	else{
		lv_obj_remove_flag(context->input_field,LV_OBJ_FLAG_HIDDEN);
		if(context->type==BUSMGR_ARGUMENT_INTEGER)lv_textarea_set_placeholder_text(
			context->input,_("Integer, base 0"));
		else if(context->type==BUSMGR_ARGUMENT_BOOLEAN)lv_textarea_set_placeholder_text(
			context->input,_("true or false"));
		else if(context->type==BUSMGR_ARGUMENT_STRING)lv_textarea_set_placeholder_text(
			context->input,_("Text"));
		else lv_textarea_set_placeholder_text(context->input,_("JSON value"));
	}
	/* The field's visibility resizes the dialog, which moves its actions. */
	trace_dialog_geometry("call",aux_lv_dialog_content(context->dialog));
}

static void call_dialog_call(lv_event_t*event){
	busmgr_call_dialog*context=lv_event_get_user_data(event);
	busmgr_model*model=busmgr_main.model;
	int result;
	(void)event;
	if(!context)return;
	trace("call button path=%s name=%s",context->path,context->name);
	if(model->call_pending){
		lv_label_set_text(context->result,_("Another call is pending"));
		return;
	}
	context->request=0;
	result=busmgr_call(model,context->path,context->name,context->type,
		lv_textarea_get_text(context->input),&context->request);
	if(context->request)trace("call request=%llu path=%s name=%s result=%d",
		(unsigned long long)context->request,context->path,context->name,result);
	if(!result)lv_label_set_text(context->result,_("Calling..."));
	else update_call_dialog();
}

static void build_call_dialog(lv_obj_t*content,void*opaque){
	busmgr_call_dialog*context=opaque;
	lv_obj_t*row;
	static const char*const labels[]={
		N_("None"),N_("String"),N_("Integer"),N_("Boolean"),N_("JSON"),
	};
	lv_obj_set_flex_flow(content,LV_FLEX_FLOW_COLUMN);
	lv_obj_set_style_pad_row(content,aux_m3_dp(10),0);
	row=lv_obj_create(content);
	lv_obj_set_size(row,LV_PCT(100),LV_SIZE_CONTENT);
	lv_obj_set_flex_flow(row,LV_FLEX_FLOW_ROW_WRAP);
	lv_obj_set_style_pad_gap(row,aux_m3_dp(6),0);
	lv_obj_remove_flag(row,LV_OBJ_FLAG_SCROLLABLE);
	lv_obj_remove_flag(row,LV_OBJ_FLAG_CLICKABLE);
	for(unsigned i=0;i<5;i++){
		context->chips[i]=aux_m3_chip(row,NULL,_(labels[i]),true);
		if(i==BUSMGR_ARGUMENT_JSON)lv_obj_add_state(context->chips[i],LV_STATE_CHECKED);
		lv_obj_add_event_cb(context->chips[i],call_type_changed,LV_EVENT_CLICKED,context);
	}
	context->input_field=aux_m3_text_field(content,_("Arguments"),_("JSON value"));
	context->input=aux_m3_text_field_input(context->input_field);
	lv_textarea_set_one_line(context->input,false);
	lv_obj_set_height(context->input,aux_m3_dp(96));
	context->result_box=lv_obj_create(content);
	lv_obj_set_size(context->result_box,LV_PCT(100),aux_m3_dp(160));
	lv_obj_set_scroll_dir(context->result_box,LV_DIR_VER);
	context->result=aux_m3_text(context->result_box,AUX_M3_TEXT_BODY_SMALL,"");
	lv_obj_set_width(context->result,LV_PCT(100));
	lv_label_set_long_mode(context->result,LV_LABEL_LONG_WRAP);
}

static void call_dialog_done(
	void*opaque,aux_lv_dialog_response response,const char*text
){
	(void)opaque,(void)response,(void)text;
}

static void call_dialog_destroy(void*opaque){
	busmgr_call_dialog*context=opaque;
	if(busmgr_main.call==context)busmgr_main.call=NULL;
	free(context);
}

static void method_open(const char*path,const char*name){
	busmgr_call_dialog*context;
	lv_obj_t*button;
	if(busmgr_main.call)return;
	if(!(context=calloc(1,sizeof(*context))))return;
	context->type=BUSMGR_ARGUMENT_JSON;
	snprintf(context->path,sizeof(context->path),"%s",path);
	snprintf(context->name,sizeof(context->name),"%s",name);
	context->dialog=aux_lv_dialog_show(
		aux_lv_window_for_display(lv_obj_get_display(busmgr_main.screen)),
		&(struct aux_lv_dialog_options){
			.kind=AUX_LV_DIALOG_CUSTOM,.title=context->name,.message=context->path,
				.width=aux_m3_dp(BUSMGR_DIALOG_WIDTH),.cancel_label=_("Cancel"),
				.build=build_call_dialog,.build_opaque=context,
				.destroy=call_dialog_destroy,.destroy_opaque=context,
			},call_dialog_done,context
	);
	if(!context->dialog){free(context);return;}
	trace("method path=%s name=%s",context->path,context->name);
	button=aux_lv_dialog_action(context->dialog,_("Call"),true);
	lv_obj_add_event_cb(button,call_dialog_call,LV_EVENT_CLICKED,context);
	lv_group_focus_obj(context->input);
	busmgr_main.call=context;
	trace_dialog_geometry("call",aux_lv_dialog_content(context->dialog));
}

/* The row's entry, while the model still lists the path the rows were taken from. */
static const busmgr_entry*detail_entry(
	const busmgr_detail_list*detail,const busmgr_detail_row*row
){
	const busmgr_model*model=busmgr_main.model;
	const busmgr_entry*entry;
	if(row->entry>=model->count||strcmp(detail->path,model->path))return NULL;
	entry=&model->entries[row->entry];
	return entry->kind==detail->kind&&!strcmp(entry->path,detail->path)&&
		!strcmp(entry->name,row->name)?entry:NULL;
}

static void detail_clicked(lv_event_t*event){
	busmgr_detail_list*detail=lv_event_get_user_data(event);
	busmgr_model*model=busmgr_main.model;
	const char*name;
	size_t index;
	uint64_t key,pressed=detail->press_key;
	detail->press_key=0;
	if(aux_m3_recycler_item(lv_event_get_current_target(event),&index,&key,NULL)<0||
		index>=detail->count||detail->rows[index].key!=key)return;
	/* A value may change between press and release: the row has to be the same, not its binding. */
	if(lv_event_get_indev(event)&&pressed!=key)return;
	name=detail->rows[index].name;
	if(!detail_entry(detail,&detail->rows[index]))return;
	if(detail->kind==IPCBUS_OBJ_PROPERTY)
		value_dialog(detail->path,name,property_text(model,name,NULL));
	else if(detail->kind==IPCBUS_OBJ_METHOD)method_open(detail->path,name);
	else{
		(void)busmgr_toggle_channel(model,detail->path,name);
		trace("channel path=%s name=%s listening=%d",detail->path,name,model->channel_listening);
		busmgr_schedule();
	}
}

static void detail_pressed(lv_event_t*event){
	busmgr_detail_list*detail=lv_event_get_user_data(event);
	if(aux_m3_recycler_item(lv_event_get_current_target(event),NULL,&detail->press_key,NULL)<0)
		detail->press_key=0;
}

static uint64_t detail_key(size_t index,void*opaque){
	const busmgr_detail_list*detail=opaque;
	return index<detail->count?detail->rows[index].key:0;
}

static int detail_find(uint64_t key,size_t*index,void*opaque){
	const busmgr_detail_list*detail=opaque;
	for(size_t i=0;i<detail->count;i++)if(detail->rows[i].key==key){
		if(index)*index=i;
		return 0;
	}
	return -(errno=ENOENT);
}

static lv_obj_t*detail_create(lv_obj_t*parent,void*opaque){
	busmgr_detail_list*detail=opaque;
	lv_obj_t*item=aux_m3_list_item(parent,kind_icon(detail->kind),"","");
	if(!item)return NULL;
	if(detail->kind==IPCBUS_OBJ_METHOD)(void)aux_m3_list_item_chevron(item);
	else if(detail->kind==IPCBUS_OBJ_CHANNEL)(void)aux_m3_list_item_value(item,"");
	lv_obj_add_event_cb(item,detail_clicked,LV_EVENT_CLICKED,detail);
	lv_obj_add_event_cb(item,detail_pressed,LV_EVENT_PRESSED,detail);
	lv_group_remove_obj(item);
	return item;
}

static int detail_bind(
	lv_obj_t*item,size_t index,uint64_t key,uint64_t ticket,void*opaque
){
	busmgr_detail_list*detail=opaque;
	const busmgr_model*model=busmgr_main.model;
	const busmgr_detail_row*row;
	const busmgr_entry*entry;
	const char*text;
	(void)ticket;
	if(index>=detail->count||detail->rows[index].key!=key)return -(errno=EAGAIN);
	row=&detail->rows[index];
	entry=detail_entry(detail,row);
	if(detail->kind==IPCBUS_OBJ_PROPERTY){
		text=entry?property_text(model,row->name,NULL):"";
		trace("property-preview path=%s name=%s value=%s",detail->path,row->name,text);
	}else if(entry&&entry->description)text=entry->description;
	else text=detail->kind==IPCBUS_OBJ_METHOD?_("Call this method"):_("Live event channel");
	aux_m3_list_item_set_headline(item,row->name);
	aux_m3_list_item_set_supporting(item,text);
	if(detail->kind==IPCBUS_OBJ_CHANNEL){
		bool listening=model->channel_listening&&!strcmp(model->channel_path,detail->path)&&
			!strcmp(model->channel_name,row->name);
		lv_obj_t*value=lv_obj_get_child(aux_m3_list_item_trailing(item),0);
		if(value)lv_label_set_text(value,listening?_("Listening"):_("Listen"));
		aux_m3_list_item_set_selected(item,listening);
	}
	return 0;
}

static void detail_unbind(
	lv_obj_t*item,size_t index,uint64_t key,uint64_t ticket,void*opaque
){
	(void)index,(void)key,(void)ticket,(void)opaque;
	aux_m3_list_item_set_headline(item,"");
	aux_m3_list_item_set_supporting(item,NULL);
}

static void detail_destroy(lv_obj_t*item,void*opaque){
	(void)item,(void)opaque;
}

static void reset_detail_list(busmgr_detail_list*detail){
	uint64_t epoch=detail->epoch;
	aux_m3_recycler_destroy(detail->recycler);
	free(detail->rows);
	*detail=(busmgr_detail_list){.epoch=epoch};
}

static uint64_t detail_row_key(const busmgr_detail_list*detail,size_t count,const char*name){
	uint64_t key=UINT64_C(0xcbf29ce484222325)^detail->epoch;
	for(;*name;name++)key=(key^(unsigned char)*name)*UINT64_C(0x100000001b3);
	for(;;key++){
		bool used=!key;
		for(size_t i=0;i<count&&!used;i++)used=detail->rows[i].key==key;
		if(!used)return key;
	}
}

/* Point the rows at the current listing, and build them anew only when the names changed. */
static int update_detail_rows(busmgr_detail_list*detail,int64_t kind){
	const busmgr_model*model=busmgr_main.model;
	busmgr_detail_row*rows=NULL;
	size_t first=0,high=model->count,count=0;
	bool same=detail->rows&&detail->kind==kind&&!strcmp(detail->path,model->path);
	while(first<high){
		size_t middle=first+(high-first)/2;
		if(strcmp(model->entries[middle].path,model->path)<0)first=middle+1U;
		else high=middle;
	}
	for(size_t i=first;i<model->count&&!strcmp(model->entries[i].path,model->path);i++){
		if(model->entries[i].kind!=kind)continue;
		if(same&&count<detail->count&&!strcmp(detail->rows[count].name,model->entries[i].name))
			detail->rows[count].entry=i;
		else same=false;
		count++;
	}
	if(same&&count==detail->count)return 0;
	if(count&&!(rows=calloc(count,sizeof(*rows))))return -1;
	free(detail->rows);
	detail->rows=rows,detail->count=0;
	if(!detail->epoch||detail->kind!=kind||strcmp(detail->path,model->path))detail->epoch++;
	detail->kind=kind;
	snprintf(detail->path,sizeof(detail->path),"%s",model->path);
	for(size_t i=first;detail->count<count;i++){
		if(model->entries[i].kind!=kind)continue;
		snprintf(rows->name,sizeof(rows->name),"%s",model->entries[i].name);
		rows->key=detail_row_key(detail,detail->count,rows->name);
		rows->entry=i;
		rows++,detail->count++;
	}
	return 0;
}

static void refresh_detail_list(uint32_t tab,int64_t kind,const char*empty){
	busmgr_detail_list*detail=&busmgr_main.details[tab];
	lv_obj_t*page=busmgr_main.pages[tab];
	aux_m3_recycler_model model;
	int64_t height;
	int result=update_detail_rows(detail,kind);
	if(result<0||!detail->count){
		reset_detail_list(detail);
		lv_obj_clean(page);
		add_empty(page,result<0?_("Cannot show objects"):empty);
		return;
	}
	model=(aux_m3_recycler_model){
		.count=detail->count,.epoch=detail->epoch,.revision=++detail->revision,
		.min_height=aux_m3_dp(72),.estimate_height=aux_m3_dp(72),.max_height=aux_m3_dp(72),
		.layout_revision=1,.key_at=detail_key,.find=detail_find,
		.create=detail_create,.bind=detail_bind,.unbind=detail_unbind,
		.destroy=detail_destroy,.opaque=detail,
	};
	if(!detail->recycler){
		lv_obj_clean(page);
		detail->list=aux_m3_list(page);
		lv_obj_set_style_max_height(detail->list,LV_PCT(100),0);
	}
	height=(int64_t)detail->count*aux_m3_dp(72)+
		lv_obj_get_style_space_top(detail->list,0)+lv_obj_get_style_space_bottom(detail->list,0);
	lv_obj_set_height(detail->list,height<LV_COORD_MAX?(int32_t)height:LV_COORD_MAX);
	if(detail->recycler&&aux_m3_recycler_set_model(detail->recycler,&model)==0)return;
	if(!detail->recycler&&(detail->recycler=aux_m3_recycler_create(detail->list,&model)))return;
	reset_detail_list(detail);
	lv_obj_clean(page);
	add_empty(page,_("Cannot show objects"));
}

static void clear_log_clicked(lv_event_t*event){
	(void)event;
	busmgr_clear_log(busmgr_main.model);
	busmgr_schedule();
}

static void refresh_events_page(void){
	busmgr_model*model=busmgr_main.model;
	char status[BUSMGR_PATH_MAX+BUSMGR_NAME_MAX+32];
	lv_obj_t*page=busmgr_main.pages[BUSMGR_TAB_EVENTS];
	lv_obj_t*bar;
	if(!page)return;
	lv_obj_clean(page);
	bar=lv_obj_create(page);
	lv_obj_set_size(bar,LV_PCT(100),LV_SIZE_CONTENT);
	lv_obj_set_flex_flow(bar,LV_FLEX_FLOW_ROW);
	lv_obj_set_flex_align(bar,LV_FLEX_ALIGN_START,LV_FLEX_ALIGN_CENTER,LV_FLEX_ALIGN_CENTER);
	lv_obj_set_style_pad_column(bar,aux_m3_dp(8),0);
	lv_obj_remove_flag(bar,LV_OBJ_FLAG_SCROLLABLE);
	lv_obj_remove_flag(bar,LV_OBJ_FLAG_CLICKABLE);
	if(model->channel_listening)snprintf(status,sizeof(status),_("Listening to %s%s%s"),
		model->channel_path,strcmp(model->channel_path,"/")?"/":"",model->channel_name);
	else snprintf(status,sizeof(status),"%s",_("Choose a channel and select Listen"));
	{
		lv_obj_t*label=aux_m3_text(bar,AUX_M3_TEXT_BODY_SMALL,status);
		lv_obj_set_flex_grow(label,1);
		lv_label_set_long_mode(label,LV_LABEL_LONG_DOT);
	}
	{
		lv_obj_t*button=aux_m3_button(bar,AUX_M3_BUTTON_TEXT,LV_SYMBOL_TRASH,_("Clear"));
		lv_obj_add_event_cb(button,clear_log_clicked,LV_EVENT_CLICKED,NULL);
	}
	busmgr_main.events_text=lv_label_create(page);
	lv_obj_set_width(busmgr_main.events_text,LV_PCT(100));
	lv_label_set_long_mode(busmgr_main.events_text,LV_LABEL_LONG_WRAP);
	lv_obj_set_style_text_font(busmgr_main.events_text,aux_lv_font_px(14),0);
	lv_label_set_text(busmgr_main.events_text,busmgr_log_text(model));
}

static void refresh_details_page(uint32_t tab){
	switch(tab){
		case BUSMGR_TAB_PROPERTIES:
			refresh_detail_list(tab,IPCBUS_OBJ_PROPERTY,_("No properties at this path"));
			break;
		case BUSMGR_TAB_METHODS:
			refresh_detail_list(tab,IPCBUS_OBJ_METHOD,_("No methods at this path"));
			break;
		case BUSMGR_TAB_CHANNELS:
			refresh_detail_list(tab,IPCBUS_OBJ_CHANNEL,_("No channels at this path"));
			break;
		case BUSMGR_TAB_EVENTS:refresh_events_page();break;
	}
}

static void tab_changed(lv_event_t*event){
	uint32_t active;
	(void)event;
	if(!busmgr_main.tabs)return;
	active=lv_tabview_get_tab_active(busmgr_main.tabs);
	if(active>=BUSMGR_TAB_COUNT||!(busmgr_main.stale_tabs&(1U<<active)))return;
	refresh_details_page(active);
	busmgr_main.stale_tabs&=~(1U<<active);
}

static void refresh_details(void){
	busmgr_model*model=busmgr_main.model;
	uint32_t active;
	char path[sizeof(model->path)+sizeof(model->name)+8];
	if(!busmgr_main.tabs)return;
	active=lv_tabview_get_tab_active(busmgr_main.tabs);
	if(active>=BUSMGR_TAB_COUNT)active=BUSMGR_TAB_PROPERTIES;
	if(model->name[0])snprintf(path,sizeof(path),"%s%s%s",model->path,
		strcmp(model->path,"/")?"/":"",model->name);
	else snprintf(path,sizeof(path),"%s",model->path[0]?model->path:"/");
	lv_label_set_text(busmgr_main.path_label,path);
	refresh_details_page(active);
	busmgr_main.stale_tabs=(1U<<BUSMGR_TAB_COUNT)-1U;
	busmgr_main.stale_tabs&=~(1U<<active);
}

static const char*call_result_text(const busmgr_model*model){
	static char text[BUSMGR_STATUS_MAX+64];
	switch(model->call_kind){
		case BUSMGR_CALL_VALUE:return model->call_result?model->call_result:"";
		case BUSMGR_CALL_INTEGER_EXPECTED:return _("Integer expected");
		case BUSMGR_CALL_BOOLEAN_EXPECTED:return _("True or false expected");
		case BUSMGR_CALL_JSON_INVALID:return _("Invalid JSON");
		case BUSMGR_CALL_REMOTE_ERROR:
			snprintf(text,sizeof(text),_("Method failed: %s"),model->call_result?model->call_result:"");
			return text;
		case BUSMGR_CALL_STATUS:
			if(model->call_status<0)snprintf(text,sizeof(text),_("Method failed: %s"),
				error_reason(-model->call_status));
			else snprintf(text,sizeof(text),_("Method returned status %d"),model->call_status);
			return text;
		case BUSMGR_CALL_FAILED:
			snprintf(text,sizeof(text),_("Call failed: %s"),error_reason(model->call_status));
			return text;
		case BUSMGR_CALL_NONE:return _("No reply value");
		default:return "";
	}
}

static void update_call_dialog(void){
	busmgr_call_dialog*context=busmgr_main.call;
	busmgr_model*model=busmgr_main.model;
	if(!context||!context->result||!context->request)return;
	if(model->call_pending){
		if(context->request==model->call_request)lv_label_set_text(context->result,_("Calling..."));
		return;
	}
	if(busmgr_call_result_owned(model,context->request)){
		lv_label_set_text(context->result,call_result_text(model));
		trace("reply request=%llu kind=%u status=%d length=%zu",
			(unsigned long long)context->request,(unsigned)model->call_kind,
			model->call_status,model->call_result?strlen(model->call_result):0U);
		trace_body("reply-body",context->request,model->call_result?model->call_result:"");
		lv_obj_update_layout(context->result_box);
		trace("call-view request=%llu box=%d content=%d",(unsigned long long)context->request,
			lv_obj_get_height(context->result_box),lv_obj_get_height(context->result));
	}
}

static void busmgr_sync(void*unused){
	busmgr_model*model=busmgr_main.model;
	unsigned tree_dirty;
	(void)unused;
	busmgr_main.sync_pending=false;
	if(!model)return;
	/* A failed listing is retried at the background pace, not on every tick. */
	if(model->refresh_due&&busmgr_refresh(model)<0)
		model->refresh_due=false,model->bg_refresh_due=true;
	tree_dirty=busmgr_take_tree_dirty(model);
	if((tree_dirty&BUSMGR_TREE_REFRESH)&&refresh_tree()<0)model->tree_dirty=true;
	if((tree_dirty&BUSMGR_TREE_SELECTION)&&refresh_tree_selection()<0)
		model->tree_selection_dirty=true;
	if(model->details_dirty){
		refresh_details();
		model->details_dirty=false;
	}
	if(model->log_dirty){
		const char*log=busmgr_log_text(model),*line=strrchr(log,'\n');
		if(busmgr_main.events_text)lv_label_set_text(busmgr_main.events_text,log);
		trace("event %s",line?line+1:log);
		model->log_dirty=false;
	}
	if(model->call_dirty){
		update_call_dialog();
		model->call_dirty=false;
	}
}

/* The flags are looked at this often, and the bus listed again no sooner than that. */
#define BUSMGR_TICK_MS 250U
#define BUSMGR_REFRESH_MS 10000U

static bool busmgr_due(const busmgr_model*model){
	return model->refresh_due||model->tree_dirty||model->tree_selection_dirty||
		model->details_dirty||model->log_dirty||model->call_dirty;
}

/* The bus sets the model's flags on the way into a turn; the tick runs only while one is. */
static int busmgr_turn(void*opaque,aux_lv_window*window,uint64_t now_ms,uint32_t*next_ms){
	busmgr_model*model=busmgr_main.model;
	(void)opaque;(void)window;(void)now_ms;(void)next_ms;
	if(!model||!busmgr_timer)return 0;
	/* A drawing flag does not wait for the throttle the timer may be sleeping out. */
	if((lv_timer_get_paused(busmgr_timer)&&(busmgr_due(model)||busmgr_needs_refresh(model)))||
		(busmgr_due(model)&&busmgr_main.throttled)){
		busmgr_main.throttled=false;
		lv_timer_set_period(busmgr_timer,BUSMGR_TICK_MS);
		lv_timer_reset(busmgr_timer);
		lv_timer_resume(busmgr_timer);
	}
	return 0;
}

static void tick(lv_timer_t *timer)
{
	static uint32_t last_bg_refresh_ms;
	static bool waiting;
	busmgr_model *model = busmgr_main.model;
	uint32_t now;
	bool waited = waiting;

	if (!model)
		return;
	waiting = !model->refresh_due && busmgr_needs_refresh(model);
	/* A change has to last for a whole tick: a name that is gone by then needs no listing. */
	busmgr_main.throttled = false;
	lv_timer_set_period(timer, BUSMGR_TICK_MS);
	if (waiting && waited) {
		now = lv_tick_get();
		if (!last_bg_refresh_ms)
			last_bg_refresh_ms = now;
		else if (now - last_bg_refresh_ms >= BUSMGR_REFRESH_MS) {
			last_bg_refresh_ms = now;
			model->bg_refresh_due = false;
			model->refresh_due = true;
		}
		/* Only the throttle is left to wait for: sleep it out in one go. */
		if (!model->refresh_due && busmgr_main.turned) {
			busmgr_main.throttled = true;
			lv_timer_set_period(timer, BUSMGR_REFRESH_MS - (now - last_bg_refresh_ms));
		}
	}
	if (busmgr_due(model))
		busmgr_schedule();
	else if (!busmgr_needs_refresh(model) && busmgr_main.turned)
		lv_timer_pause(timer);
}

static void filter_changed(lv_event_t*event){
	(void)event;
	(void)busmgr_set_filter(busmgr_main.model,lv_textarea_get_text(busmgr_main.filter));
	busmgr_schedule();
}

static void refresh_clicked(lv_event_t*event){
	(void)event;
	/* The tree rows point into the listing: replace both in one sync. */
	busmgr_main.model->refresh_due=true;
	busmgr_schedule();
}

static void back_clicked(lv_event_t *event)
{
	(void)event;
	if (busmgr_main.model && busmgr_main.model->mobile && busmgr_main.details_open) {
		busmgr_main.details_open = false;
		apply_mode();
		return;
	}
	(void)busmgr_go_up();
}

static lv_obj_t*bar_action(lv_obj_t*bar,const char*icon,lv_event_cb_t callback){
	lv_obj_t*button=aux_m3_app_bar_action(bar,icon,NULL);
	lv_obj_add_event_cb(button,callback,LV_EVENT_CLICKED,NULL);
	return button;
}

static lv_obj_t*build_tree_pane(lv_obj_t*parent){
	const aux_m3_scheme*scheme=aux_m3_scheme_current();
	lv_obj_t*pane=lv_obj_create(parent),*strip;
	char placeholder[64];
	if(busmgr_main.model->mobile)lv_obj_set_size(pane,LV_PCT(100),LV_PCT(100));
	else lv_obj_set_size(pane,aux_m3_dp(BUSMGR_TREE_WIDTH),LV_PCT(100));
	lv_obj_set_style_bg_color(pane,scheme->surface_container_low,0);
	lv_obj_set_style_bg_opa(pane,LV_OPA_COVER,0);
	lv_obj_set_style_pad_all(pane,aux_m3_dp(8),0);
	lv_obj_set_style_pad_row(pane,aux_m3_dp(6),0);
	lv_obj_set_flex_flow(pane,LV_FLEX_FLOW_COLUMN);
	lv_obj_remove_flag(pane,LV_OBJ_FLAG_SCROLLABLE);
	strip=lv_obj_create(pane);
	lv_obj_set_size(strip,LV_PCT(100),LV_SIZE_CONTENT);
	lv_obj_set_flex_flow(strip,LV_FLEX_FLOW_ROW);
	lv_obj_set_flex_align(strip,LV_FLEX_ALIGN_START,LV_FLEX_ALIGN_CENTER,LV_FLEX_ALIGN_CENTER);
	lv_obj_set_style_radius(strip,LV_RADIUS_CIRCLE,0);
	lv_obj_set_style_bg_color(strip,scheme->surface_container_high,0);
	lv_obj_set_style_bg_opa(strip,LV_OPA_COVER,0);
	lv_obj_set_style_border_width(strip,0,0);
	lv_obj_set_style_pad_hor(strip,aux_m3_dp(16),0);
	lv_obj_set_style_pad_ver(strip,aux_m3_dp(2),0);
	lv_obj_set_style_pad_column(strip,aux_m3_dp(10),0);
	lv_obj_remove_flag(strip,LV_OBJ_FLAG_SCROLLABLE);
	lv_obj_remove_flag(strip,LV_OBJ_FLAG_CLICKABLE);
	{
		lv_obj_t*icon=aux_m3_text(strip,AUX_M3_TEXT_BODY,BUSMGR_ICON_SEARCH);
		aux_m3_text_set_variant(icon);
	}
	busmgr_main.filter=lv_textarea_create(strip);
	lv_textarea_set_one_line(busmgr_main.filter,true);
	snprintf(placeholder,sizeof(placeholder),"%s",_("Search objects"));
	lv_textarea_set_placeholder_text(busmgr_main.filter,placeholder);
	lv_textarea_set_text(busmgr_main.filter,busmgr_main.model->filter);
	lv_obj_set_flex_grow(busmgr_main.filter,1);
	lv_obj_set_style_bg_opa(busmgr_main.filter,LV_OPA_TRANSP,0);
	lv_obj_set_style_border_width(busmgr_main.filter,0,0);
	lv_obj_set_style_border_width(busmgr_main.filter,0,LV_STATE_FOCUSED);
	lv_obj_set_style_outline_width(busmgr_main.filter,0,LV_STATE_FOCUSED);
	lv_obj_set_style_outline_width(busmgr_main.filter,0,LV_STATE_FOCUS_KEY);
	lv_obj_set_style_pad_hor(busmgr_main.filter,0,0);
	lv_obj_set_style_pad_ver(busmgr_main.filter,aux_m3_dp(8),0);
	lv_obj_add_event_cb(busmgr_main.filter,filter_changed,LV_EVENT_VALUE_CHANGED,NULL);
	lv_obj_set_style_anim_duration(busmgr_main.filter,0,LV_PART_CURSOR);
	busmgr_main.crumbs = lv_obj_create(pane);
	lv_obj_remove_style_all(busmgr_main.crumbs);
	lv_obj_set_size(busmgr_main.crumbs, LV_PCT(100), LV_SIZE_CONTENT);
	lv_obj_set_flex_flow(busmgr_main.crumbs, LV_FLEX_FLOW_ROW);
	lv_obj_set_flex_align(busmgr_main.crumbs, LV_FLEX_ALIGN_START,
			      LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
	lv_obj_set_style_pad_column(busmgr_main.crumbs, aux_m3_dp(4), 0);
	lv_obj_set_style_pad_ver(busmgr_main.crumbs, aux_m3_dp(2), 0);
	lv_obj_set_scroll_dir(busmgr_main.crumbs, LV_DIR_HOR);
	lv_obj_set_scrollbar_mode(busmgr_main.crumbs, LV_SCROLLBAR_MODE_OFF);
	busmgr_main.tree=aux_m3_page(pane);
	lv_obj_set_flex_flow(busmgr_main.tree,LV_FLEX_FLOW_COLUMN);
	lv_obj_set_style_pad_row(busmgr_main.tree,aux_m3_dp(2),0);
	busmgr_main.tree_recycler=aux_m3_recycler_create(busmgr_main.tree,&(aux_m3_recycler_model){
		.count=0,.epoch=1,.revision=1,
		.min_height=aux_m3_dp(56),.estimate_height=aux_m3_dp(72),
		.max_height=aux_m3_dp(72),.gap=lv_obj_get_style_pad_row(busmgr_main.tree,0),
		.layout_revision=1,.key_at=tree_row_key,.find=tree_row_find,
		.create=tree_row_create,.bind=tree_row_bind,.unbind=tree_row_unbind,
		.destroy=tree_row_destroy,.opaque=&busmgr_main,
	});
	busmgr_main.tree_status=aux_m3_text(pane,AUX_M3_TEXT_BODY_SMALL,"");
	aux_m3_text_set_variant(busmgr_main.tree_status);
	lv_obj_set_width(busmgr_main.tree_status, LV_PCT(100));
	lv_obj_set_style_border_color(busmgr_main.tree_status, scheme->outline_variant, 0);
	lv_obj_set_style_border_width(busmgr_main.tree_status, aux_m3_dp(1), 0);
	lv_obj_set_style_border_side(busmgr_main.tree_status, LV_BORDER_SIDE_TOP, 0);
	lv_obj_set_style_pad_hor(busmgr_main.tree_status, aux_m3_dp(12), 0);
	lv_obj_set_style_pad_ver(busmgr_main.tree_status, aux_m3_dp(8), 0);
	lv_label_set_long_mode(busmgr_main.tree_status, LV_LABEL_LONG_DOT);
	return pane;
}

static lv_obj_t*build_details_pane(lv_obj_t*parent){
	lv_obj_t*pane=lv_obj_create(parent),*path_bar;
	static const char*const names[BUSMGR_TAB_COUNT]={
		N_("Properties"),N_("Methods"),N_("Channels"),N_("Events"),
	};
	lv_obj_set_flex_grow(pane,1);
	lv_obj_set_height(pane,LV_PCT(100));
	lv_obj_set_flex_flow(pane,LV_FLEX_FLOW_COLUMN);
	lv_obj_remove_flag(pane,LV_OBJ_FLAG_SCROLLABLE);
	lv_obj_set_style_pad_all(pane,aux_m3_dp(8),0);
	lv_obj_set_style_pad_row(pane,aux_m3_dp(6),0);
	path_bar=lv_obj_create(pane);
	lv_obj_set_size(path_bar,LV_PCT(100),LV_SIZE_CONTENT);
	lv_obj_set_style_pad_hor(path_bar,aux_m3_dp(12),0);
	lv_obj_set_style_pad_ver(path_bar,aux_m3_dp(6),0);
	lv_obj_set_style_bg_opa(path_bar,LV_OPA_TRANSP,0);
	lv_obj_remove_flag(path_bar,LV_OBJ_FLAG_SCROLLABLE);
	lv_obj_remove_flag(path_bar,LV_OBJ_FLAG_CLICKABLE);
	busmgr_main.path_label=aux_m3_text(path_bar,AUX_M3_TEXT_TITLE,"/");
	lv_label_set_long_mode(busmgr_main.path_label,LV_LABEL_LONG_DOT);
	lv_obj_set_width(busmgr_main.path_label,LV_PCT(100));
	busmgr_main.tabs=aux_m3_tabs(pane);
	lv_obj_add_event_cb(busmgr_main.tabs,tab_changed,LV_EVENT_VALUE_CHANGED,NULL);
	for(unsigned i=0;i<BUSMGR_TAB_COUNT;i++){
		busmgr_main.pages[i]=lv_tabview_add_tab(busmgr_main.tabs,_(names[i]));
		lv_obj_set_flex_flow(busmgr_main.pages[i],LV_FLEX_FLOW_COLUMN);
		lv_obj_set_style_pad_all(busmgr_main.pages[i],aux_m3_dp(8),0);
		lv_obj_set_style_pad_row(busmgr_main.pages[i],aux_m3_dp(6),0);
	}
	return pane;
}

void busmgr_ui_init(busmgr_model*model){
	memset(&busmgr_main,0,sizeof(busmgr_main));
	busmgr_main.model=model;
	snprintf(busmgr_main.current_dir, sizeof(busmgr_main.current_dir), "/");
}

void busmgr_ui_destroy(void){
	if(busmgr_timer)lv_timer_delete(busmgr_timer);
	busmgr_timer=NULL;
	if(busmgr_main.sync_pending)(void)lv_async_call_cancel(busmgr_sync,NULL);
	aux_m3_recycler_destroy(busmgr_main.tree_recycler);
	for(size_t i=0;i<BUSMGR_TAB_EVENTS;i++)reset_detail_list(&busmgr_main.details[i]);
	free(busmgr_main.tree_rows);
	if(trace_file){
		fclose(trace_file);
		trace_file=NULL;
	}
	memset(&busmgr_main,0,sizeof(busmgr_main));
}

void busmgr_ui_build(lv_obj_t*screen,void*opaque){
	lv_obj_t*bar,*body;
	const char*trace_path=getenv("BUSMGR_TRACE");
	(void)opaque;
	if(trace_path&&!trace_file)trace_file=fopen(trace_path,"a");
	aux_m3_recycler_destroy(busmgr_main.tree_recycler);
	for(size_t i=0;i<BUSMGR_TAB_EVENTS;i++)reset_detail_list(&busmgr_main.details[i]);
	free(busmgr_main.tree_rows);
	busmgr_main.tree_recycler=NULL;
	busmgr_main.tree_rows=NULL;
	busmgr_main.tree_row_count=busmgr_main.tree_row_capacity=0;
	busmgr_main.tree_structure_valid = false;
	busmgr_main.screen=screen;
	/* A rebuild cleans the screen, but dialogs live on the top layer. */
	if(busmgr_main.call&&busmgr_main.call->dialog)aux_lv_dialog_close(busmgr_main.call->dialog);
	if(busmgr_main.value_dialog)aux_lv_dialog_close(busmgr_main.value_dialog);
	busmgr_main.events_text=NULL;
	busmgr_main.value_dialog=NULL;
	busmgr_main.call=NULL;
	if(!busmgr_timer)busmgr_timer=lv_timer_create(tick,BUSMGR_TICK_MS,NULL);
	{
		aux_lv_window*window=aux_lv_window_for_display(lv_obj_get_display(screen));
		busmgr_main.turned=window&&
			aux_lv_window_set_poll_observer(window,busmgr_turn,NULL)==0;
	}
	lv_obj_remove_flag(screen,LV_OBJ_FLAG_SCROLLABLE);
	lv_obj_set_flex_flow(screen,LV_FLEX_FLOW_COLUMN);
	bar=aux_m3_app_bar(screen,LV_SYMBOL_LEFT,_("Bus Manager"));
	busmgr_main.navigation=aux_m3_app_bar_navigation(bar);
	(void)aux_lv_set_accessible_name(busmgr_main.navigation, _("Back"));
	lv_obj_add_event_cb(busmgr_main.navigation,back_clicked,LV_EVENT_CLICKED,NULL);
	(void)aux_lv_set_accessible_name(bar_action(bar, LV_SYMBOL_REFRESH, refresh_clicked),
					 _("Refresh"));
	body=lv_obj_create(screen);
	lv_obj_set_width(body,LV_PCT(100));
	lv_obj_set_flex_grow(body,1);
	lv_obj_set_flex_flow(body,LV_FLEX_FLOW_ROW);
	lv_obj_set_style_pad_all(body,0,0);
	lv_obj_set_style_pad_column(body,aux_m3_dp(1),0);
	lv_obj_remove_flag(body,LV_OBJ_FLAG_SCROLLABLE);
	busmgr_main.tree_pane=build_tree_pane(body);
	busmgr_main.details_pane=build_details_pane(body);
	(void)refresh_tree();
	refresh_details();
	if (busmgr_main.model->refresh_due)
		busmgr_schedule();
	else
		busmgr_main.model->tree_dirty = busmgr_main.model->details_dirty = false;
	apply_mode();
	lv_obj_update_layout(screen);
	trace("build path=%s mobile=%d screen=%d,%d tree=%d,%d",busmgr_main.model->path,
		busmgr_main.model->mobile,lv_obj_get_width(screen),lv_obj_get_height(screen),
		lv_obj_get_width(busmgr_main.tree_pane),lv_obj_get_height(busmgr_main.tree_pane));
}

int busmgr_ui_event(const struct window_event*event,void*opaque){
	(void)opaque;
	if(!event||event->version!=WINDOW_ABI_VERSION){errno=EPROTO;return -1;}
	if(event->type==WINDOW_EVENT_KEYBOARD_KEY&&event->input.input_type==EV_KEY&&
		event->input.input_value&&event->input.input_code==KEY_ESC){
		if(busmgr_main.model->mobile&&busmgr_main.details_open){
			busmgr_main.details_open=false;
			apply_mode();
		} else if (busmgr_main.filter && lv_textarea_get_text(busmgr_main.filter)[0]) {
			lv_textarea_set_text(busmgr_main.filter, "");
		} else {
			(void)busmgr_go_up();
		}
	}
	return AUX_LV_APP_EVENT_NONE;
}

enum aux_lv_app_back_result busmgr_ui_back(void*opaque){
	(void)opaque;
	if(busmgr_main.model&&busmgr_main.model->mobile&&busmgr_main.details_open){
		busmgr_main.details_open=false;
		apply_mode();
		return AUX_LV_APP_BACK_HANDLED;
	}
	if (busmgr_main.filter && lv_textarea_get_text(busmgr_main.filter)[0]) {
		lv_textarea_set_text(busmgr_main.filter, "");
		return AUX_LV_APP_BACK_HANDLED;
	}
	if (busmgr_go_up())
		return AUX_LV_APP_BACK_HANDLED;
	return AUX_LV_APP_BACK_UNHANDLED;
}
