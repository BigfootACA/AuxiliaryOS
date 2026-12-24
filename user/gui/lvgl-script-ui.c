/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<gui/lvgl-script-ui.h>
#include<gui/gesture.h>
#include<gui/image.h>
#include<gui/lvgl-dialog.h>
#include<gui/lvgl-fonts.h>
#include<gui/lvgl-window.h>
#include<gui/lvgl-material.h>
#include"../script/script.h"
#include<aux-log.h>
#include<errno.h>
#include<libintl.h>
#include<linux/input-event-codes.h>
#include<stdint.h>
#include<limits.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<strings.h>
#include<unistd.h>

#define UI_LISTENER_MAX 256U
#define UI_EVENT_MAX 64U
#define UI_CALLBACK_NAME_MAX 64U
#define UI_PROPERTY_BINDING_MAX 16U
#define UI_PROPERTY_SOURCE_MAX AUX_LV_SCRIPT_UI_PROPERTY_SOURCE_MAX
#define UI_PROPERTY_STRING_MAX 256U
#define UI_PROPERTY_POOL_SIZE (256U*1024U)
#define UI_NAV_MAX_DEPTH 32U
#define UI_SHORTCUT_MAX 64U
#define UI_DIALOG_FIELD_MAX 16U
#define UI_DIALOG_ACTION_MAX 8U
#define UI_DIALOG_OPTION_MAX 256U
/* Results, unlike widget events, are kept past UI_EVENT_MAX; this only stops a runaway. */
#define UI_RESULT_MAX 1024U
#define UI_KEY_HELD_MAX 16U
#define UI_CONTACT_MAX 10U
#define UI_IMAGE_SOURCE_MAX (8U*1024U*1024U)
#define UI_VLIST_COUNT_MAX 1000000
#define UI_VLIST_ROW_HEIGHT 64
#define UI_VLIST_INDENT_MAX 16
#define UI_VLIST_COLUMN_MAX 32U
#define UI_VLIST_REPORT_MS 100U
#define UI_VLIST_KEY_MAX 256U
/* How many places a selected row may move in new data before it counts as gone. */
#define UI_VLIST_FOLLOW_MAX 8192U

enum ui_handle_kind{
	UI_HANDLE_WIDGET,UI_HANDLE_LISTENER,UI_HANDLE_DIALOG,
	UI_HANDLE_SHEET,UI_HANDLE_PROGRESS,UI_HANDLE_VLIST,
};

typedef struct ui_property_source ui_property_source;
typedef struct ui_property_binding ui_property_binding;

struct ui_property_binding{
	ui_property_source*source;
	char*subject;
	struct ui_property_binding*next;
};

struct ui_property_source{
	aux_lv_script_ui*ui;
	char*alias,*path,*name;
	enum aux_lv_xml_subject_type type;
	uid_t writer_uid;
	bool check_writer;
	int watch;
	bool rebind,online,seen,pending,invalid;
	uint64_t sequence;
	int32_t pending_int;
	char pending_string[UI_PROPERTY_STRING_MAX];
	bool applied_valid;
	int32_t applied_int;
	char applied_string[UI_PROPERTY_STRING_MAX];
	unsigned binding_count;
};

typedef struct ui_listener{
	char*name;
	script_callback*callback;
	struct ui_listener*next;
}ui_listener;

typedef struct ui_event{
	aux_lv_script_ui *ui;
	script_callback*callback;
	char*trigger,*user_data,*target;
	ipcbus_value *payload;
	bool retained_ui;
	/* A move that a later one of the same binding and slot replaces while it waits. */
	const void *source;
	uint32_t slot;
	bool motion;
	/* The index of the list row the target is in, or SIZE_MAX. */
	size_t row;
	/* What the row was then; the event is dropped when that is gone. */
	struct ui_vlist *list;
	ipcbus_value *key;
	uint64_t generation;
	/* The second event of a click, and whether the first one was delivered. */
	bool follows,settled;
	struct ui_event*next;
}ui_event;

typedef struct ui_nav_page {
	char *id;
	lv_obj_t *object;
	ipcbus_value *params;
}ui_nav_page;

enum ui_field_type {
	UI_FIELD_TEXT,UI_FIELD_SELECT,UI_FIELD_RADIO,UI_FIELD_SWITCH,
};

typedef struct ui_dialog_field {
	char name[AUX_LV_XML_NAME_MAX];
	enum ui_field_type type;
	lv_obj_t *input,*error;
	ipcbus_value *options;
	/* A named listener; validate functions share the overlay's callback. */
	script_callback *validate;
	bool checked;
}ui_dialog_field;

typedef struct ui_dialog_action {
	char id[AUX_LV_XML_NAME_MAX];
	aux_lv_dialog_response response;
}ui_dialog_action;

/*
 * Linked and holding its callbacks from being shown until it is answered or
 * the view closes. The references are the link, the script handle and the
 * widgets, whose events carry the pointer.
 */
typedef struct ui_overlay {
	unsigned refs;
	bool linked,progress,chosen;
	aux_lv_script_ui *ui;
	aux_lv_dialog *dialog;
	/* The sheet, and what had the focus before it. */
	lv_obj_t *sheet,*behind;
	script_callback *callback,*validate;
	const ipcbus_value *options;
	ui_dialog_field fields[UI_DIALOG_FIELD_MAX];
	ui_dialog_action actions[UI_DIALOG_ACTION_MAX];
	size_t field_count,action_count,action;
	ipcbus_value *values;
	lv_obj_t *message;
	int64_t value,maximum;
	struct ui_overlay *next;
}ui_overlay;

typedef struct ui_vlist ui_vlist;
typedef struct ui_vlist_row {
	ui_vlist *list;
	/* SIZE_MAX while the row of a template shows nothing. */
	size_t index;
	uint64_t id;
	/* What the script calls the row, when it was bound to that, and when it was pressed. */
	ipcbus_value *key;
	uint64_t changed,pressed;
	/* The click at hand began on another row; bind failed, so the row shows nothing of its own. */
	bool stale,blank;
}ui_vlist_row;

typedef struct ui_vlist_column {
	int32_t width;
	uint8_t grow;
	bool hidden,aligned;
	lv_text_align_t align;
}ui_vlist_column;

/* A selected row: with keys it is the key that counts, and the index is where that was last. */
typedef struct ui_vlist_pick {
	size_t index;
	ipcbus_value *key;
	bool found;
}ui_vlist_pick;

/* What the list told its script last, in pixels. */
typedef struct ui_vlist_view {
	int32_t width,height,top,rows;
	size_t first;
}ui_vlist_view;

/*
 * Belongs to its widget. When that goes the object is cleared, and the rest
 * is freed on the next turn, outside LVGL's deletion of the rows.
 */
struct ui_vlist {
	unsigned refs;
	aux_lv_script_ui *ui;
	lv_obj_t *object;
	aux_m3_vlist *native;
	size_t count,next_count;
	int32_t row_height;
	bool multiple,refresh_due,count_due,key_failed,key_shared;
	script_callback *bind,*activate,*select,*key;
	/* Without keys, any new data makes the rows others; the serial is when that was. */
	uint64_t generation,changed;
	ui_vlist_pick *selected;
	size_t selected_count,selected_capacity;
	/* With a template the recycler has the rows, and native is NULL. */
	aux_m3_recycler *recycler;
	char *template,*header;
	ui_vlist_column columns[UI_VLIST_COLUMN_MAX];
	size_t column_count;
	int32_t font_px;
	script_callback *scroll,*resize;
	ui_vlist_view view;
	/* Runs only for a moment after a report, to hold back the next one. */
	lv_timer_t *timer;
	bool moved;
	struct ui_vlist *next;
};

enum ui_input_kind {
	UI_INPUT_KEYS,UI_INPUT_TOUCH,UI_INPUT_PINCH,
};

typedef struct ui_contact {
	uint32_t slot;
	uint64_t source;
} ui_contact;

/*
 * Input a script asked for on one widget. The widget's deletion frees it;
 * a view that closes first takes the callback and the link to itself back.
 */
typedef struct ui_input_binding {
	aux_lv_script_ui *ui;
	script_callback *callback;
	lv_obj_t *object;
	enum ui_input_kind kind;
	bool capture;
	/* Keys whose press was reported, so that their release is as well. */
	uint16_t held[UI_KEY_HELD_MAX];
	unsigned held_count;
	/* Fingers that went down on the widget are its own until they lift. */
	ui_contact contacts[UI_CONTACT_MAX];
	unsigned contact_count;
	gui_pinch_state pinch;
	double scale;
	struct ui_input_binding *next;
} ui_input_binding;

enum ui_modifier {
	UI_MOD_LEFT_CTRL=1<<0,UI_MOD_RIGHT_CTRL=1<<1,UI_MOD_CTRL=3<<0,
	UI_MOD_LEFT_ALT=1<<2,UI_MOD_RIGHT_ALT=1<<3,UI_MOD_ALT=3<<2,
	UI_MOD_LEFT_SHIFT=1<<4,UI_MOD_RIGHT_SHIFT=1<<5,UI_MOD_SHIFT=3<<4,
	UI_MOD_LEFT_META=1<<6,UI_MOD_RIGHT_META=1<<7,UI_MOD_META=3<<6,
};

typedef struct ui_shortcut_key {
	char *text;
	const char *name;
	script_callback *callback;
	uint16_t code;
	uint8_t modifiers;
	struct ui_shortcut_key *next;
} ui_shortcut_key;

typedef struct ui_handle{
	aux_lv_script_ui*ui;
	enum ui_handle_kind kind;
	lv_obj_t*obj;
	void *extra;
	void (*extra_release)(void *extra);
	struct ui_handle*next;
}ui_handle;

struct aux_lv_script_ui{
	unsigned refs;
	struct script*script;
	aux_lv_xml_doc*doc;
	aux_css_sheet*css;
	script_api*api_table;
	size_t api_count;
	void*host_data;
	ui_listener*listeners;
	ui_event*event_head,*event_tail;
	ui_handle*handles;
	unsigned pending,overflows;
	size_t listener_count;
	bool restricted_before;
	int last_error;
	bool closed,dispatching,detached,failed,redraw;
	int property_bus;
	ui_property_source*sources;
	size_t source_count;
	ui_property_binding*property_bindings;
	unsigned property_binding_count;
	ui_nav_page nav_pages[UI_NAV_MAX_DEPTH];
	size_t nav_depth;
	script_callback *nav_leave, *nav_resume;
	ui_overlay *overlays;
	ui_vlist *vlists;
	uint64_t vlist_serial;
	ui_shortcut_key *shortcuts;
	size_t shortcut_count;
	uint8_t modifiers;
	uint32_t locks;
	/* The event whose key is being delivered. */
	const struct window_event *key_event;
	ui_input_binding *inputs;
	aux_lv_script_ui_read_fn read;
	void *read_opaque;
	/* Rows are being built in LVGL's loop; what would delete them waits. */
	unsigned binding;
	bool close_due,flushing;
	aux_lv_script_ui_wake_fn wake;
	void *wake_opaque;
};

static void ui_unref(aux_lv_script_ui*ui);
static void ui_overlay_abort(aux_lv_script_ui *ui);
static void ui_shortcuts_clear(aux_lv_script_ui *ui);
static void ui_inputs_detach(aux_lv_script_ui *ui);
static void vlist_unref(void *opaque);

static void ui_wake(const aux_lv_script_ui *ui)
{
	if(ui->wake)ui->wake(ui->wake_opaque);
}

static bool ui_utf8_valid(const char*value,size_t length){
	for(size_t index=0;index<length;index++){
		unsigned char first=(unsigned char)value[index];
		if(first<0x80)continue;
		if(first>=0xc2&&first<=0xdf){
			if(index+1>=length||(value[index+1]&0xc0)!=0x80)return false;
			index++;continue;
		}
		if(first>=0xe0&&first<=0xef){
			if(index+2>=length||(value[index+1]&0xc0)!=0x80||
			   (value[index+2]&0xc0)!=0x80||
			   (first==0xe0&&(unsigned char)value[index+1]<0xa0)||
			   (first==0xed&&(unsigned char)value[index+1]>=0xa0))return false;
			index+=2;continue;
		}
		if(first>=0xf0&&first<=0xf4){
			if(index+3>=length||(value[index+1]&0xc0)!=0x80||
			   (value[index+2]&0xc0)!=0x80||
			   (value[index+3]&0xc0)!=0x80||
			   (first==0xf0&&(unsigned char)value[index+1]<0x90)||
			   (first==0xf4&&(unsigned char)value[index+1]>=0x90))return false;
			index+=3;continue;
		}
		return false;
	}
	return true;
}

static bool ui_name_valid(const char*text,size_t maximum){
	size_t length;
	if(!text||(length=strlen(text))==0||length>=maximum||memchr(text,0,length))return false;
	return true;
}

static bool ui_path_valid(const char*path){
	const char*start;
	if(!path||path[0]!='/'||!path[1]||strlen(path)>=AUX_LV_SCRIPT_UI_PROPERTY_PATH_MAX)return false;
	for(start=path+1;*start;){
		const char*end=strchr(start,'/');
		size_t length=end?(size_t)(end-start):strlen(start);
		if(!length||(length==1&&start[0]=='.')||
		   (length==2&&start[0]=='.'&&start[1]=='.'))return false;
		if(!end)break;
		start=end+1;
	}
	return true;
}

static ui_property_source*property_source_find(
	aux_lv_script_ui*ui,const char*alias
){
	if(!ui||!alias)return NULL;
	for(size_t index=0;index<ui->source_count;index++)
		if(!strcmp(ui->sources[index].alias,alias))return ui->sources+index;
	return NULL;
}

static ui_property_binding*property_binding_find(
	const aux_lv_script_ui*ui,const char*subject
){
	for(ui_property_binding*binding=ui?ui->property_bindings:NULL;
	    binding;binding=binding->next)
		if(!strcmp(binding->subject,subject))return binding;
	return NULL;
}

static void property_source_reset_applied(ui_property_source*source){
	source->applied_valid=false;
	source->applied_string[0]=0;
}

static void property_source_reset_watch_state(ui_property_source*source){
	if(!source)return;
	source->online=false;
	source->rebind=false;
	source->seen=false;
	source->pending=false;
	source->invalid=false;
	source->sequence=0;
	source->pending_int=0;
	source->pending_string[0]=0;
	property_source_reset_applied(source);
}

static void property_source_free(ui_property_source*source){
	if(!source)return;
	if(source->watch>=0){
		(void)ipcbus_close(source->watch);
		source->watch=-1;
	}
	free(source->alias);free(source->path);free(source->name);
	memset(source,0,sizeof(*source));source->watch=-1;
}

static void property_sources_stop(aux_lv_script_ui*ui){
	if(!ui)return;
	for(size_t index=0;index<ui->source_count;index++){
		if(ui->sources[index].watch>=0){
			(void)ipcbus_close(ui->sources[index].watch);
			ui->sources[index].watch=-1;
		}
		property_source_reset_watch_state(ui->sources+index);
	}
	if(ui->property_bus>=0){
		(void)ipcbus_destroy(ui->property_bus);
		ui->property_bus=-1;
	}
}

static void property_bindings_free(aux_lv_script_ui*ui){
	while(ui&&ui->property_bindings){
		ui_property_binding*binding=ui->property_bindings;
		ui->property_bindings=binding->next;
		if(binding->source&&binding->source->binding_count)
			binding->source->binding_count--;
		binding->source=NULL;
		free(binding->subject);free(binding);
	}
	if(ui)ui->property_binding_count=0;
}

static void ui_notify_closed(aux_lv_script_ui*ui){
	if(!ui||ui->closed)return;
	ui_overlay_abort(ui);
	ui_shortcuts_clear(ui);
	ui_inputs_detach(ui);
	ui->closed=true;
	ui->redraw=true;
	ui_wake(ui);
}

static bool property_source_busy(const ui_property_source*source){
	return source&& (source->watch>=0||source->binding_count);
}

static void property_source_maybe_stop(aux_lv_script_ui*ui,
	ui_property_source*source
){
	bool active=false;
	if(source&&source->binding_count==0&&source->watch>=0){
		(void)ipcbus_close(source->watch);
		source->watch=-1;
		property_source_reset_watch_state(source);
	}
	if(!ui)return;
	for(size_t index=0;index<ui->source_count;index++)
		if(ui->sources[index].watch>=0){active=true;break;}
	if(!active&&ui->property_bus>=0){
		(void)ipcbus_destroy(ui->property_bus);
		ui->property_bus=-1;
	}
}

static void event_free(ui_event*event){
	aux_lv_script_ui *ui;
	bool retained;
	if(!event)return;
	ui=event->ui;retained=event->retained_ui;
	script_callback_unref(event->callback);
	script_tree_free(event->payload);script_tree_free(event->key);
	vlist_unref(event->list);
	free(event->trigger);free(event->user_data);free(event->target);free(event);
	if(retained)ui_unref(ui);
}

static void property_invalid(ui_property_source*source){
	source->pending=true;
	source->invalid=true;
	source->seen=false;
}

static void property_event(
	int bus,int subscription,const ipcbus_message*message,void*userdata
){
	ui_property_source*source=userdata;
	size_t length;
	int64_t number;
	(void)bus;(void)subscription;
	if(!source||!source->ui||source->ui->closed||!message)return;
	switch(message->type){
	case IPCBUS_MSG_UP:
		source->online=true;
		return;
	case IPCBUS_MSG_HANGUP:
		source->online=false;
		source->sequence=0;
		source->pending=false;
		source->invalid=false;
		source->seen=false;
		source->pending=true;
		return;
	case IPCBUS_MSG_LOST:
		source->rebind=true;
		source->sequence=0;
		property_invalid(source);
		return;
	case IPCBUS_MSG_CHANGED:
		break;
	default:
		return;
	}
	if(message->type==IPCBUS_MSG_CHANGED&&message->seq&&
	   message->seq<=source->sequence)return;
	/* Direct property watches do not carry an object name; the exact path
	 * and name were authenticated when the subscription was registered. */
	if((message->kind&&message->kind!=IPCBUS_OBJ_PROPERTY)||
	   (source->check_writer&&message->uid!=source->writer_uid)||!message->seq){
		property_invalid(source);return;
	}
	source->sequence=message->seq;
	source->online=true;
	if(source->type==AUX_LV_XML_SUBJECT_INT){
		if(!ipcbus_view_int(message->value,&number)||
		   number<INT32_MIN||number>INT32_MAX){
			property_invalid(source);return;
		}
		source->pending_int=(int32_t)number;
		source->pending=true;
		source->invalid=false;
		source->seen=true;
		return;
	}
	if(source->type!=AUX_LV_XML_SUBJECT_STRING||
	   !ipcbus_view_string(message->value,&length)||
	   length>=UI_PROPERTY_STRING_MAX||
	   !ui_utf8_valid(ipcbus_view_string(message->value,NULL),length)){
		property_invalid(source);return;
	}
	memcpy(source->pending_string,ipcbus_view_string(message->value,NULL),length);
	source->pending_string[length]=0;
	source->pending=true;
	source->invalid=false;
	source->seen=true;
}

static int property_watch(ui_property_source*source){
	if(!source||!source->ui||source->ui->property_bus<0){errno=EINVAL;return -1;}
	source->watch=ipcbus_watch_property(source->ui->property_bus,source->path,
		source->name,property_event,source);
	return source->watch<0?-1:0;
}

static int property_apply(aux_lv_script_ui*ui){
	if(!ui||ui->closed||!ui->doc)return 0;
	for(size_t index=0;index<ui->source_count;index++){
		ui_property_source*source=ui->sources+index;
		bool fallback=source->pending&&(!source->seen||source->invalid);
		if(!source->pending)continue;
		if(fallback){
			if(source->applied_valid){
				for(ui_property_binding*binding=ui->property_bindings;binding;
				    binding=binding->next)
					if(binding->source==source&&
					   aux_lv_xml_subject_reset(ui->doc,binding->subject)<0&&
					   errno!=ENOENT)return -1;
				ui->redraw=true;
				property_source_reset_applied(source);
			}
			source->pending=false;
			continue;
		}
		if(source->type==AUX_LV_XML_SUBJECT_INT){
			if(source->applied_valid&&source->applied_int==source->pending_int){
				source->pending=false;continue;
			}
			for(ui_property_binding*binding=ui->property_bindings;binding;
			    binding=binding->next)
				if(binding->source==source&&
				   aux_lv_xml_subject_set_int(ui->doc,binding->subject,
					 source->pending_int)<0&&errno!=ENOENT)return -1;
			source->applied_valid=true;
			source->applied_int=source->pending_int;
		}else{
			if(source->applied_valid&&!strcmp(source->applied_string,
				   source->pending_string)){source->pending=false;continue;}
			for(ui_property_binding*binding=ui->property_bindings;binding;
			    binding=binding->next)
				if(binding->source==source&&
				   aux_lv_xml_subject_set_string(ui->doc,binding->subject,
					 source->pending_string,strlen(source->pending_string))<0&&
				   errno!=ENOENT)return -1;
			source->applied_valid=true;
			snprintf(source->applied_string,sizeof(source->applied_string),
				"%s",source->pending_string);
		}
		ui->redraw=true;
		source->pending=false;
	}
	return 0;
}

static int property_pump(aux_lv_script_ui*ui){
	if(!ui||ui->property_bus<0)return 0;
	if(ipcbus_poll(ui->property_bus,0)<0&&errno!=EINTR)return -1;
	for(size_t index=0;index<ui->source_count;index++){
		ui_property_source*source=ui->sources+index;
		if(!source->rebind)continue;
		bool retry=source->rebind;
		if(source->watch>=0){
			(void)ipcbus_close(source->watch);
			source->watch=-1;
		}
		property_source_reset_watch_state(source);
		if(property_watch(source)<0)source->rebind=retry;
	}
	return property_apply(ui);
}

static void events_clear(aux_lv_script_ui*ui){
	while(ui->event_head){
		ui_event*event=ui->event_head;
		ui->event_head=event->next;
		event_free(event);
	}
	ui->event_tail=NULL;
	ui->pending=0;
}

static void listener_remove(aux_lv_script_ui*ui,ui_listener*listener){
	ui_listener**link;
	for(link=&ui->listeners;*link;link=&(*link)->next)
		if(*link==listener)break;
	if(*link)*link=listener->next;
	ui->listener_count--;
	script_callback_unref(listener->callback);
	free(listener->name);free(listener);
}

static void listeners_clear(aux_lv_script_ui*ui){
	while(ui->listeners)listener_remove(ui,ui->listeners);
}

static void handle_unlink(ui_handle*handle){
	aux_lv_script_ui*ui=handle->ui;
	ui_handle**link;
	for(link=&ui->handles;*link;link=&(*link)->next)
		if(*link==handle)break;
	if(*link)*link=handle->next;
	handle->next=NULL;
}

static void handle_release(void*data){
	ui_handle*handle=data;
	if(!handle)return;
	handle_unlink(handle);
	if(handle->extra&&handle->extra_release){
		void *extra=handle->extra;
		handle->extra=NULL;
		handle->extra_release(extra);
	}
	ui_unref(handle->ui);
	free(handle);
}

static void ui_free(aux_lv_script_ui*ui){
	events_clear(ui);
	listeners_clear(ui);
	property_sources_stop(ui);
	property_bindings_free(ui);
	for(size_t index=0;index<ui->source_count;index++)property_source_free(ui->sources+index);
	free(ui->sources);
	if(ui->doc)aux_lv_xml_close(ui->doc);
	aux_css_free(ui->css);
	free(ui->api_table);
	free(ui);
}

static void ui_unref(aux_lv_script_ui*ui){
	if(ui&&!--ui->refs)ui_free(ui);
}

static ui_handle*handle_new(
	aux_lv_script_ui*ui,lv_obj_t*obj,enum ui_handle_kind kind
){
	ui_handle*handle;
	if(ui->closed){ errno=ENOENT;return NULL; }
	if(!(handle=calloc(1,sizeof(*handle))))return NULL;
	handle->ui=ui;handle->obj=obj;handle->kind=kind;
	handle->next=ui->handles;
	ui->handles=handle;
	ui->refs++;
	return handle;
}

static bool handle_known(aux_lv_script_ui*ui,const void*data){
	for(ui_handle*handle=ui->handles;handle;handle=handle->next)
		if(handle==data)return true;
	return false;
}

static ui_handle*value_handle(script_value*value){
	void*data;
	aux_lv_script_ui*ui;
	if(!value||!value->object){ errno=EINVAL;return NULL; }
	ui=script_app_data(value->object->owner);
	if(!ui){ errno=EINVAL;return NULL; }
	if(!(data=script_object_native_data(value->object))||!handle_known(ui,data)){
		errno=EINVAL;return NULL;
	}
	return data;
}

static int handle_object(script_value*value,lv_obj_t**obj){
	ui_handle*handle=value_handle(value);
	if(!handle||handle->kind!=UI_HANDLE_WIDGET){ errno=EINVAL;return -1; }
	if(handle->ui->closed||!handle->ui->doc){ errno=ENOENT;return -1; }
	if(!aux_lv_xml_contains(handle->ui->doc,handle->obj)){ errno=ENOENT;return -1; }
	*obj=handle->obj;
	return 0;
}

/* The part of a composite widget that has its focus, state and text. */
static int handle_control(script_value*value,lv_obj_t**obj){
	if(handle_object(value,obj)<0)return -1;
	*obj=aux_lv_xml_control(value_handle(value)->ui->doc,*obj);
	return 0;
}

static const char*value_string(const script_value*value,size_t*length){
	size_t len;
	const char*text=ipcbus_value_as_string(value->value,&len);
	if(!text||strlen(text)!=len){ errno=EINVAL;return NULL; }
	if(length)*length=len;
	return text;
}

static int value_int(const script_value*value,int32_t*number){
	int64_t result;
	if(!ipcbus_value_as_int(value->value,&result)||
	   result<INT32_MIN||result>INT32_MAX){ errno=EINVAL;return -1; }
	*number=result;
	return 0;
}

static int value_bool(const script_value*value,bool*enabled){
	if(!ipcbus_value_as_bool(value->value,enabled)){ errno=EINVAL;return -1; }
	return 0;
}

static ui_listener*listener_find(const aux_lv_script_ui*ui,const char*name){
	for(ui_listener*listener=ui->listeners;listener;listener=listener->next)
		if(!strcmp(listener->name,name))return listener;
	return NULL;
}

static ui_vlist_row *vlist_row_of(const aux_lv_script_ui *ui,lv_obj_t *object);
static bool vlist_row_current(const ui_vlist_row *row);
static int event_set_row(ui_event *event,const ui_vlist_row *row);

static int event_queue(
	aux_lv_script_ui*ui,const char*callback,lv_obj_t*target,
	const char*trigger,const char*user_data
){
	ui_listener*listener=listener_find(ui,callback);
	ui_event*event;
	ui_vlist_row*row=vlist_row_of(ui,target);
	const char*target_name;
	if(!listener){ errno=ENOENT;return -1; }
	if(row&&!vlist_row_current(row))return 0;
	if(ui->pending>=UI_EVENT_MAX){
		ui->overflows++;ui->last_error=E2BIG;errno=E2BIG;return -1;
	}
	if(!(event=calloc(1,sizeof(*event)))){ ui->failed=true;return -1; }
	event->ui=ui;
	ui->refs++;
	event->retained_ui=true;
	event->callback=listener->callback;
	script_callback_ref(event->callback);
	event->trigger=strdup(trigger?trigger:"");
	event->target=strdup((target_name=aux_lv_xml_name_of(ui->doc,target))?target_name:"");
	event->row=SIZE_MAX;
	if(user_data)event->user_data=strdup(user_data);
	if(!event->trigger||!event->target||(user_data&&!event->user_data)||
	   (row&&event_set_row(event,row)<0)){
		event_free(event);ui->failed=true;errno=ENOMEM;return -1;
	}
	if(ui->event_tail)ui->event_tail->next=event;
	else ui->event_head=event;
	ui->event_tail=event;
	ui->pending++;
	ui_wake(ui);
	return 0;
}

/* For results and answers, which nothing would bring back; they do not count as overflow. */
static int event_queue_callback(
	aux_lv_script_ui *ui,script_callback *callback,ipcbus_value *payload
){
	ui_event *event;
	if(!ui||!callback||!payload){
		script_tree_free(payload);errno=EINVAL;return -1;
	}
	if(ui->closed){script_tree_free(payload);errno=ENOENT;return -1;}
	if(ui->pending>=UI_RESULT_MAX){
		ui->overflows++;ui->last_error=E2BIG;script_tree_free(payload);
		errno=E2BIG;return -1;
	}
	if(!(event=calloc(1,sizeof(*event)))){script_tree_free(payload);return -1;}
	event->ui=ui;ui->refs++;event->retained_ui=true;
	event->callback=callback;script_callback_ref(callback);
	event->payload=payload;
	if(ui->event_tail)ui->event_tail->next=event;
	else ui->event_head=event;
	ui->event_tail=event;ui->pending++;
	ui_wake(ui);
	return 0;
}

static int event_queue_input(
	aux_lv_script_ui *ui,script_callback *callback,const void *source,
	uint32_t slot,bool motion,ipcbus_value *payload
){
	ui_event *last=NULL;
	if(motion&&payload)for(ui_event *event=ui->event_head;event;event=event->next)
		if(event->source==source&&event->slot==slot)last=event;
	if(last&&last->motion){
		script_tree_free(last->payload);last->payload=payload;
		return 0;
	}
	if(event_queue_callback(ui,callback,payload)<0)return -1;
	ui->event_tail->source=source;
	ui->event_tail->slot=slot;ui->event_tail->motion=motion;
	return 0;
}

static ui_overlay *ui_overlay_new(aux_lv_script_ui *ui,script_callback *callback)
{
	ui_overlay *overlay=calloc(1,sizeof(*overlay));
	if(!overlay)return NULL;
	overlay->refs=1;overlay->linked=true;overlay->ui=ui;
	overlay->callback=callback;script_callback_ref(callback);
	overlay->next=ui->overlays;ui->overlays=overlay;
	return overlay;
}

static void ui_overlay_unref(void *opaque)
{
	ui_overlay *overlay=opaque;
	if(!overlay||--overlay->refs)return;
	for(size_t i=0;i<overlay->field_count;i++)script_tree_free(overlay->fields[i].options);
	script_tree_free(overlay->values);
	free(overlay);
}

static bool input_within(const lv_obj_t *object,const lv_obj_t *ancestor)
{
	for(;object;object=lv_obj_get_parent(object))if(object==ancestor)return true;
	return false;
}

static bool ui_sheet_focused(const lv_obj_t *sheet)
{
	lv_group_t *group=lv_group_get_default();
	return group&&input_within(lv_group_get_focused(group),sheet);
}

static void ui_sheet_focus(lv_obj_t *sheet)
{
	lv_obj_t *content=aux_m3_sheet_content(sheet);
	for(uint32_t i=0;content&&i<lv_obj_get_child_count(content);i++){
		lv_obj_t *item=lv_obj_get_child(content,(int32_t)i);
		if(!lv_obj_get_group(item)||lv_obj_has_state(item,LV_STATE_DISABLED))continue;
		lv_group_focus_obj(item);
		return;
	}
}

/* Before the sheet goes, so that no other widget gets the focus in between. */
static void ui_sheet_leave(ui_overlay *overlay)
{
	lv_obj_t *behind=overlay->behind,*sheet=overlay->sheet,*focused;
	overlay->behind=NULL;
	if(!sheet)return;
	if(behind&&!lv_obj_is_valid(behind))behind=NULL;
	/* A sheet opened from this one goes back to what is behind both. */
	for(ui_overlay *other=overlay->ui->overlays;other;other=other->next)
		if(other->behind&&lv_obj_is_valid(other->behind)&&input_within(other->behind,sheet))
			other->behind=behind;
	if(!behind||!lv_obj_get_group(behind))return;
	focused=lv_group_get_focused(lv_obj_get_group(behind));
	if(!focused||input_within(focused,sheet))lv_group_focus_obj(behind);
}

/* Closes the overlay without an answer. The caller's pointer may die here. */
static void ui_overlay_detach(ui_overlay *overlay)
{
	ui_overlay **link;
	aux_lv_dialog *dialog=overlay->dialog;
	lv_obj_t *sheet=overlay->sheet;
	if(!overlay->linked)return;
	ui_sheet_leave(overlay);
	for(link=&overlay->ui->overlays;*link!=overlay;link=&(*link)->next);
	*link=overlay->next;
	overlay->linked=false;overlay->ui=NULL;
	overlay->dialog=NULL;overlay->sheet=NULL;overlay->message=NULL;
	script_callback_unref(overlay->callback);overlay->callback=NULL;
	script_callback_unref(overlay->validate);overlay->validate=NULL;
	for(size_t i=0;i<overlay->field_count;i++){
		script_callback_unref(overlay->fields[i].validate);
		overlay->fields[i].validate=NULL;
	}
	if(dialog)aux_lv_dialog_close(dialog);
	if(sheet)aux_m3_sheet_close(sheet);
	ui_overlay_unref(overlay);
}

static void ui_overlay_complete(ui_overlay *overlay,ipcbus_value *payload)
{
	if(overlay->linked&&overlay->callback&&payload)
		(void)event_queue_callback(overlay->ui,overlay->callback,payload);
	else script_tree_free(payload);
	ui_overlay_detach(overlay);
}

static void ui_overlay_abort(aux_lv_script_ui *ui)
{
	while(ui->overlays)ui_overlay_detach(ui->overlays);
}

static void ui_overlay_widgets_deleted(lv_event_t *event)
{
	ui_overlay_unref(lv_event_get_user_data(event));
}

/* The widgets may outlive the answer, and their events keep the pointer. */
static int ui_overlay_hold(ui_overlay *overlay,lv_obj_t *content)
{
	if(!content||!lv_obj_add_event_cb(
		content,ui_overlay_widgets_deleted,LV_EVENT_DELETE,overlay
	)){errno=ENOMEM;return -1;}
	overlay->refs++;
	return 0;
}

static const char *map_string(const ipcbus_value *map,const char *key)
{
	const ipcbus_value *value=map?ipcbus_value_get(map,key):NULL;
	return value?ipcbus_value_as_string(value,NULL):NULL;
}

static bool map_bool(const ipcbus_value *map,const char *key,bool fallback)
{
	const ipcbus_value *value=map?ipcbus_value_get(map,key):NULL;
	bool result;
	return value&&ipcbus_value_as_bool(value,&result)?result:fallback;
}

static int64_t map_int(const ipcbus_value *map,const char *key,int64_t fallback)
{
	const ipcbus_value *value=map?ipcbus_value_get(map,key):NULL;
	int64_t result;
	return value&&ipcbus_value_as_int(value,&result)?result:fallback;
}

static const char *overlay_response_name(aux_lv_dialog_response response)
{
	switch(response){
	case AUX_LV_DIALOG_ACCEPT:return "accept";
	case AUX_LV_DIALOG_SECONDARY:return "secondary";
	default:return "cancel";
	}
}

/* Takes values, or answers with an empty map. */
static ipcbus_value *overlay_result(const char *id,
	aux_lv_dialog_response response,const char *text,ipcbus_value *values)
{
	ipcbus_value *result=ipcbus_value_map();
	ipcbus_value *string=ipcbus_value_string(text?text:"");
	if(!values)values=ipcbus_value_map();
	if(!result){script_tree_free(string);script_tree_free(values);return NULL;}
	if(script_tree_set(result,"values",values)<0){script_tree_free(string);goto fail;}
	if(script_tree_set(result,"text",string)<0||
	   script_tree_set(result,"id",ipcbus_value_string(id))<0||
	   script_tree_set(result,"response",
		ipcbus_value_string(overlay_response_name(response)))<0)goto fail;
	return result;
fail:
	script_tree_free(result);return NULL;
}

static void ui_dialog_done(void *opaque,aux_lv_dialog_response response,
	const char *text)
{
	ui_overlay *overlay=opaque;
	const char *id=overlay_response_name(response);
	const ipcbus_value *first=NULL;
	ipcbus_value *values=NULL;
	(void)text;
	overlay->dialog=NULL;
	if(overlay->chosen&&overlay->actions[overlay->action].response==response)
		id=overlay->actions[overlay->action].id;
	else for(size_t i=0;i<overlay->action_count;i++)
		if(overlay->actions[i].response==response){id=overlay->actions[i].id;break;}
	if(response!=AUX_LV_DIALOG_CANCEL){
		values=overlay->values;overlay->values=NULL;
		if(values&&overlay->field_count)
			first=ipcbus_value_get(values,overlay->fields[0].name);
	}
	ui_overlay_complete(overlay,overlay_result(id,response,
		first?ipcbus_value_as_string(first,NULL):NULL,values));
}

static const char *option_label(const ipcbus_value *option)
{
	const char *label=ipcbus_value_as_string(option,NULL);
	if(label||ipcbus_value_type(option)!=IPCBUS_TYPE_MAP)return label;
	return map_string(option,"label")?:map_string(option,"value")?:map_string(option,"id");
}

static const ipcbus_value *option_value(const ipcbus_value *option)
{
	const ipcbus_value *value;
	if(ipcbus_value_type(option)!=IPCBUS_TYPE_MAP)return option;
	value=ipcbus_value_get(option,"value")?:ipcbus_value_get(option,"id");
	return value?value:ipcbus_value_get(option,"label");
}

static bool option_equal(const ipcbus_value *left,const ipcbus_value *right)
{
	const char *a,*b;
	int64_t x,y;
	if(!left||!right||ipcbus_value_type(left)!=ipcbus_value_type(right))return false;
	if((a=ipcbus_value_as_string(left,NULL))&&(b=ipcbus_value_as_string(right,NULL)))
		return !strcmp(a,b);
	return ipcbus_value_as_int(left,&x)&&ipcbus_value_as_int(right,&y)&&x==y;
}

static ipcbus_value *ui_dialog_field_value(const ui_dialog_field *field)
{
	size_t index=SIZE_MAX;
	const ipcbus_value *option;
	switch(field->type){
	case UI_FIELD_TEXT:return ipcbus_value_string(lv_textarea_get_text(field->input));
	case UI_FIELD_SWITCH:return ipcbus_value_bool(lv_obj_has_state(field->input,LV_STATE_CHECKED));
	case UI_FIELD_SELECT:index=lv_dropdown_get_selected(field->input);break;
	case UI_FIELD_RADIO:
		for(uint32_t i=0;i<lv_obj_get_child_count(field->input);i++)
			if(lv_obj_has_state(lv_obj_get_child(field->input,(int32_t)i),LV_STATE_CHECKED))
				index=i;
		break;
	}
	option=index<ipcbus_value_count(field->options)?
		ipcbus_value_at(field->options,index):NULL;
	return option?script_tree_clone(option_value(option)):ipcbus_value_null();
}

static int ui_dialog_collect(ui_overlay *overlay)
{
	ipcbus_value *values=ipcbus_value_map();
	if(!values)return -1;
	for(size_t i=0;i<overlay->field_count;i++)
		if(script_tree_set(values,overlay->fields[i].name,
			ui_dialog_field_value(overlay->fields+i))<0){
			script_tree_free(values);return -1;
		}
	script_tree_free(overlay->values);overlay->values=values;
	return 0;
}

static void ui_dialog_error(ui_dialog_field *field,const char *message)
{
	lv_label_set_text(field->error,message?message:"");
	if(message)lv_obj_remove_flag(field->error,LV_OBJ_FLAG_HIDDEN);
	else lv_obj_add_flag(field->error,LV_OBJ_FLAG_HIDDEN);
}

/* The validator may close the dialog or the whole view before it returns. */
static bool ui_dialog_check(ui_overlay *overlay,size_t index)
{
	ui_dialog_field *field=overlay->fields+index;
	script_callback *callback=field->validate?field->validate:
		field->checked?overlay->validate:NULL;
	const ipcbus_value *value=ipcbus_value_get(overlay->values,field->name);
	ipcbus_value *payload,*answer=NULL;
	const char *error;
	bool accepted=true,failed;
	if(!callback)return true;
	if(!(payload=ipcbus_value_map())||
	   script_tree_set(payload,"index",ipcbus_value_int((int64_t)index))<0||
	   script_tree_set(payload,"name",ipcbus_value_string(field->name))<0||
	   script_tree_set(payload,"value",script_tree_clone(value))<0||
	   script_tree_set(payload,"values",script_tree_clone(overlay->values))<0){
		script_tree_free(payload);return false;
	}
	script_callback_ref(callback);
	failed=script_callback_invoke_result(callback,payload,&answer)<0;
	script_callback_unref(callback);
	script_tree_free(payload);
	error=answer?ipcbus_value_as_string(answer,NULL):NULL;
	if(answer)(void)ipcbus_value_as_bool(answer,&accepted);
	if(failed||(error&&error[0]))accepted=false;
	if(overlay->dialog)ui_dialog_error(field,error&&error[0]?error:NULL);
	script_tree_free(answer);
	return accepted&&overlay->dialog;
}

static bool ui_dialog_submit(void *opaque)
{
	ui_overlay *overlay=opaque;
	bool accepted=true;
	if(!overlay->dialog)return false;
	overlay->refs++;
	if(ui_dialog_collect(overlay)<0)accepted=false;
	for(size_t i=0;overlay->dialog&&i<overlay->field_count;i++)
		if(!ui_dialog_check(overlay,i))accepted=false;
	if(!overlay->dialog)accepted=false;
	if(!accepted)overlay->chosen=false;
	ui_overlay_unref(overlay);
	return accepted;
}

static void ui_dialog_choose(ui_overlay *overlay,size_t index)
{
	aux_lv_dialog_response response;
	if(!overlay->dialog||overlay->chosen||index>=overlay->action_count)return;
	response=overlay->actions[index].response;
	if(response==AUX_LV_DIALOG_SECONDARY&&ui_dialog_collect(overlay)<0)return;
	overlay->action=index;overlay->chosen=true;
	if(aux_lv_dialog_complete(overlay->dialog,response)<0)overlay->chosen=false;
}

static void ui_dialog_action_clicked(lv_event_t *event)
{
	ui_dialog_choose(lv_event_get_user_data(event),(size_t)(uintptr_t)
		lv_obj_get_user_data(lv_event_get_current_target(event)));
}

static void ui_dialog_ready(lv_event_t *event)
{
	ui_overlay *overlay=lv_event_get_user_data(event);
	for(size_t i=0;i<overlay->action_count;i++)
		if(overlay->actions[i].response==AUX_LV_DIALOG_ACCEPT){
			ui_dialog_choose(overlay,i);return;
		}
}

static void ui_dialog_radio_clicked(lv_event_t *event)
{
	lv_obj_t *item=lv_event_get_current_target(event);
	lv_obj_t *group=lv_obj_get_parent(item);
	for(uint32_t i=0;i<lv_obj_get_child_count(group);i++){
		lv_obj_t *child=lv_obj_get_child(group,(int32_t)i);
		aux_m3_list_item_set_selected(child,child==item);
	}
}

static int ui_dialog_build_select(ui_dialog_field *field,const ipcbus_value *value)
{
	size_t count=ipcbus_value_count(field->options),length=1,used=0;
	char *text;
	for(size_t i=0;i<count;i++)
		length+=strlen(option_label(ipcbus_value_at(field->options,i)))+1U;
	if(!(text=malloc(length)))return -1;
	for(size_t i=0;i<count;i++){
		const char *label=option_label(ipcbus_value_at(field->options,i));
		if(i)text[used++]='\n';
		for(;*label;label++)text[used++]=*label=='\n'?' ':*label;
	}
	text[used]=0;
	lv_dropdown_set_options(field->input,text);
	free(text);
	for(size_t i=0;i<count;i++)
		if(option_equal(option_value(ipcbus_value_at(field->options,i)),value))
			lv_dropdown_set_selected(field->input,(uint32_t)i);
	return 0;
}

static int ui_dialog_build_field(
	ui_overlay *overlay,ui_dialog_field *field,const ipcbus_value *item,lv_obj_t *content
)
{
	const char *label=map_string(item,"label");
	const ipcbus_value *value=ipcbus_value_get(item,"value");
	lv_obj_t *row;
	int64_t number;
	bool checked=false;
	char text[24];
	if(label&&(field->type==UI_FIELD_SELECT||field->type==UI_FIELD_RADIO))
		aux_m3_text_set_variant(aux_m3_text(content,AUX_M3_TEXT_BODY_SMALL,label));
	switch(field->type){
	case UI_FIELD_TEXT:
		row=aux_m3_text_field(content,label,map_string(item,"placeholder"));
		if(!row||!(field->input=aux_m3_text_field_input(row)))return -1;
		if(map_bool(item,"multiline",false)){
			lv_textarea_set_one_line(field->input,false);
			lv_obj_set_height(field->input,aux_m3_dp(120));
		}
		if(ipcbus_value_as_int(value,&number)){
			snprintf(text,sizeof(text),"%lld",(long long)number);
			lv_textarea_set_text(field->input,text);
		}else if(ipcbus_value_as_string(value,NULL))
			lv_textarea_set_text(field->input,ipcbus_value_as_string(value,NULL));
		if(map_bool(item,"password",false)||
		   (map_string(item,"type")&&!strcmp(map_string(item,"type"),"password")))
			lv_textarea_set_password_mode(field->input,true);
		lv_obj_add_event_cb(field->input,ui_dialog_ready,LV_EVENT_READY,overlay);
		break;
	case UI_FIELD_SELECT:
		if(!(field->input=lv_dropdown_create(content)))return -1;
		lv_obj_set_width(field->input,LV_PCT(100));
		if(ui_dialog_build_select(field,value)<0)return -1;
		break;
	case UI_FIELD_RADIO:
		if(!(field->input=aux_m3_list(content)))return -1;
		for(size_t i=0;i<ipcbus_value_count(field->options);i++){
			const ipcbus_value *option=ipcbus_value_at(field->options,i);
			if(!(row=aux_m3_list_item(field->input,NULL,option_label(option),NULL)))return -1;
			aux_m3_list_item_set_selected(row,option_equal(option_value(option),value));
			lv_obj_add_event_cb(row,ui_dialog_radio_clicked,LV_EVENT_CLICKED,NULL);
		}
		break;
	case UI_FIELD_SWITCH:
		(void)ipcbus_value_as_bool(value,&checked);
		row=aux_m3_list_item(content,NULL,label?label:field->name,NULL);
		if(!row||!(field->input=aux_m3_list_item_switch(row,checked)))return -1;
		break;
	}
	if(!(field->error=aux_m3_text(content,AUX_M3_TEXT_BODY_SMALL,"")))return -1;
	lv_label_set_long_mode(field->error,LV_LABEL_LONG_WRAP);
	lv_obj_set_width(field->error,LV_PCT(100));
	lv_obj_set_style_text_color(field->error,aux_m3_scheme_current()->error,0);
	lv_obj_add_flag(field->error,LV_OBJ_FLAG_HIDDEN);
	return 0;
}

static void ui_dialog_build(lv_obj_t *content,void *opaque)
{
	ui_overlay *overlay=opaque;
	const ipcbus_value *fields=ipcbus_value_get(overlay->options,"fields");
	int error=0;
	if(ui_overlay_hold(overlay,content)<0)error=ENOMEM;
	for(size_t i=0;!error&&i<overlay->field_count;i++)
		if(ui_dialog_build_field(overlay,overlay->fields+i,
			ipcbus_value_at(fields,i),content)<0)error=ENOMEM;
	/* Shows that the build finished; ui_dialog reports the failure. */
	if(!error)overlay->options=NULL;
}

static int ui_dialog_parse_field(
	aux_lv_script_ui *ui,ui_dialog_field *field,const ipcbus_value *item,size_t index
)
{
	const char *name=map_string(item,"name"),*type=map_string(item,"type");
	const char *validate=map_string(item,"validate");
	const ipcbus_value *options=ipcbus_value_get(item,"options");
	ui_listener *listener;
	if(name&&strlen(name)>=sizeof(field->name)){errno=E2BIG;return -1;}
	if(name&&name[0])strcpy(field->name,name);
	else if(!index)strcpy(field->name,"value");
	else snprintf(field->name,sizeof(field->name),"value%zu",index);
	if(type&&!strcmp(type,"select"))field->type=UI_FIELD_SELECT;
	else if(type&&!strcmp(type,"radio"))field->type=UI_FIELD_RADIO;
	else if(type&&(!strcmp(type,"switch")||!strcmp(type,"checkbox")))field->type=UI_FIELD_SWITCH;
	else field->type=UI_FIELD_TEXT;
	field->checked=map_bool(item,"validate",false);
	if(validate&&(listener=listener_find(ui,validate))){
		field->validate=listener->callback;script_callback_ref(field->validate);
	}
	if(field->type!=UI_FIELD_SELECT&&field->type!=UI_FIELD_RADIO)return 0;
	if(!options||ipcbus_value_type(options)!=IPCBUS_TYPE_ARRAY||!ipcbus_value_count(options)){
		errno=EINVAL;return -1;
	}
	if(ipcbus_value_count(options)>UI_DIALOG_OPTION_MAX){errno=E2BIG;return -1;}
	for(size_t i=0;i<ipcbus_value_count(options);i++)
		if(!option_label(ipcbus_value_at(options,i))){errno=EINVAL;return -1;}
	return (field->options=script_tree_clone(options))?0:-1;
}

static int ui_dialog_parse(aux_lv_script_ui *ui,ui_overlay *overlay)
{
	const ipcbus_value *fields=ipcbus_value_get(overlay->options,"fields");
	const ipcbus_value *actions=ipcbus_value_get(overlay->options,"actions");
	if(fields&&ipcbus_value_type(fields)==IPCBUS_TYPE_ARRAY){
		if(ipcbus_value_count(fields)>UI_DIALOG_FIELD_MAX){errno=E2BIG;return -1;}
		for(size_t i=0;i<ipcbus_value_count(fields);i++){
			const ipcbus_value *item=ipcbus_value_at(fields,i);
			if(ipcbus_value_type(item)!=IPCBUS_TYPE_MAP){errno=EINVAL;return -1;}
			overlay->field_count=i+1U;
			if(ui_dialog_parse_field(ui,overlay->fields+i,item,i)<0)return -1;
		}
	}
	if(!actions||ipcbus_value_type(actions)!=IPCBUS_TYPE_ARRAY)return 0;
	if(ipcbus_value_count(actions)>UI_DIALOG_ACTION_MAX){errno=E2BIG;return -1;}
	for(size_t i=0;i<ipcbus_value_count(actions);i++){
		const ipcbus_value *item=ipcbus_value_at(actions,i);
		const char *id,*kind,*label;
		ui_dialog_action *action=overlay->actions+i;
		if(ipcbus_value_type(item)!=IPCBUS_TYPE_MAP||
		   !(label=map_string(item,"label"))||!label[0]){errno=EINVAL;return -1;}
		id=map_string(item,"id");kind=map_string(item,"kind");
		if((kind&&!strcmp(kind,"cancel"))||(id&&!strcmp(id,"cancel")))
			action->response=AUX_LV_DIALOG_CANCEL;
		else if(kind&&!strcmp(kind,"secondary"))action->response=AUX_LV_DIALOG_SECONDARY;
		else action->response=AUX_LV_DIALOG_ACCEPT;
		if(!id||!id[0])id=overlay_response_name(action->response);
		if(strlen(id)>=sizeof(action->id)){errno=E2BIG;return -1;}
		strcpy(action->id,id);
	}
	overlay->action_count=ipcbus_value_count(actions);
	return 0;
}

/* The first cancelling action is the dialog's own, so its scrim cancels too. */
static int ui_dialog_add_actions(
	ui_overlay *overlay,const ipcbus_value *actions,size_t skip
)
{
	const aux_m3_scheme *scheme=aux_m3_scheme_current();
	lv_obj_t *focus=NULL;
	for(size_t i=0;i<overlay->action_count;i++){
		const ipcbus_value *item=ipcbus_value_at(actions,i);
		const char *kind=map_string(item,"kind");
		bool danger=kind&&!strcmp(kind,"danger");
		bool primary=overlay->actions[i].response==AUX_LV_DIALOG_ACCEPT&&
			(!kind||(strcmp(kind,"text")&&strcmp(kind,"tonal")));
		lv_obj_t *button;
		if(i==skip)continue;
		button=aux_lv_dialog_action(overlay->dialog,map_string(item,"label"),primary);
		if(!button)return -1;
		if(danger){
			lv_obj_set_style_bg_color(button,scheme->error,0);
			lv_obj_set_style_text_color(button,scheme->on_error,0);
		}
		lv_obj_set_user_data(button,(void *)(uintptr_t)i);
		if(!lv_obj_add_event_cb(button,ui_dialog_action_clicked,LV_EVENT_CLICKED,overlay)){
			errno=ENOMEM;return -1;
		}
		if(primary&&!danger&&!focus)focus=button;
	}
	if(overlay->field_count){
		focus=overlay->fields[0].input;
		if(overlay->fields[0].type==UI_FIELD_RADIO)focus=lv_obj_get_child(focus,0);
	}
	if(focus)lv_group_focus_obj(focus);
	return 0;
}

static aux_lv_window *ui_parent_window(const aux_lv_script_ui *ui)
{
	lv_obj_t *root=aux_lv_xml_root(ui->doc);
	aux_lv_window *window=root?aux_lv_window_for_display(lv_obj_get_display(root)):NULL;
	if(!window)errno=ENOTSUP;
	return window;
}

/*
 * A dialog that goes leaves the focus to the view's window. When another one is
 * open the newest gets it. They are not each other's parents, as closing the
 * older one would then close the newer.
 */
static void ui_dialog_gone(void *opaque)
{
	aux_lv_script_ui *ui=opaque;
	for(const ui_overlay *overlay=ui->overlays;overlay;overlay=overlay->next){
		aux_lv_window *window=aux_lv_dialog_window(overlay->dialog);
		if(!aux_lv_window_alive(window))continue;
		aux_lv_window_become_default(window);
		break;
	}
	ui_unref(ui);
}

/* The dialog holds the view until it is gone, which is after it was closed. */
static aux_lv_dialog *ui_dialog_show(
	ui_overlay *overlay,aux_lv_window *parent,struct aux_lv_dialog_options *config
)
{
	aux_lv_script_ui *ui=overlay->ui;
	config->destroy=ui_dialog_gone;config->destroy_opaque=ui;
	overlay->dialog=aux_lv_dialog_show(parent,config,ui_dialog_done,overlay);
	if(overlay->dialog)ui->refs++;
	return overlay->dialog;
}

/* The view holds the overlay itself; the handle only names it. */
static int ui_overlay_handle(
	struct script *script,aux_lv_script_ui *ui,ui_overlay *overlay,
	enum ui_handle_kind kind,script_value *result
)
{
	ui_handle *handle;
	int error;
	if(!(handle=handle_new(ui,NULL,kind)))goto fail;
	handle->extra=overlay;handle->extra_release=ui_overlay_unref;overlay->refs++;
	if(!(result->object=script_object_native(script,handle,handle_release))){
		handle_release(handle);goto fail;
	}
	return 0;
fail:
	error=errno?errno:ENOMEM;
	ui_overlay_detach(overlay);
	errno=error;
	return -1;
}

static int ui_dialog(
	struct script *script,script_value *args,size_t count,script_value *result
)
{
	aux_lv_script_ui *ui=script_app_data(script);
	const ipcbus_value *options=args[0].value,*actions;
	aux_lv_window *parent;
	ui_overlay *overlay;
	struct aux_lv_dialog_options config={0};
	size_t cancel=SIZE_MAX;
	int error;
	if(!ui||ui->closed||!ui->doc||ipcbus_value_type(options)!=IPCBUS_TYPE_MAP){
		errno=EINVAL;return -1;
	}
	if(!script_serializable(options,0)){errno=E2BIG;return -1;}
	if(!(parent=ui_parent_window(ui)))return -1;
	if(!(overlay=ui_overlay_new(ui,args[1].callback)))return -1;
	if(count>2){overlay->validate=args[2].callback;script_callback_ref(overlay->validate);}
	overlay->options=options;
	if(ui_dialog_parse(ui,overlay)<0)goto fail;
	actions=ipcbus_value_get(options,"actions");
	for(size_t i=0;i<overlay->action_count&&cancel==SIZE_MAX;i++)
		if(overlay->actions[i].response==AUX_LV_DIALOG_CANCEL)cancel=i;
	config.kind=AUX_LV_DIALOG_CUSTOM;
	config.title=map_string(options,"title");config.message=map_string(options,"text");
	config.build=ui_dialog_build;config.build_opaque=overlay;
	config.submit=ui_dialog_submit;
	/* A synthetic event must not answer a question, as in the built-in kinds. */
	config.secure_input=true;
	if(!overlay->action_count){config.cancellable=true;config.accept_label=gettext("OK");}
	if(cancel!=SIZE_MAX)
		config.cancel_label=map_string(ipcbus_value_at(actions,cancel),"label");
	if(!ui_dialog_show(overlay,parent,&config))goto fail;
	if(overlay->options){errno=ENOMEM;goto fail;}
	if(ui_dialog_add_actions(overlay,actions,cancel)<0)goto fail;
	if(!overlay->action_count){
		overlay->actions[0]=(ui_dialog_action){.id="accept",.response=AUX_LV_DIALOG_ACCEPT};
		overlay->action_count=1;
	}
	return ui_overlay_handle(script,ui,overlay,UI_HANDLE_DIALOG,result);
fail:
	error=errno?errno:ENOMEM;
	ui_overlay_detach(overlay);
	errno=error;
	return -1;
}

/* A glyph shows as it is, a name through the symbol font, or not at all. */
static const char *ui_icon(const char *name)
{
	static const struct {const char *name,*symbol;} icons[]={
		{"directory",LV_SYMBOL_DIRECTORY},{"folder",LV_SYMBOL_DIRECTORY},
		{"file",LV_SYMBOL_FILE},{"image",LV_SYMBOL_IMAGE},{"audio",LV_SYMBOL_AUDIO},
		{"video",LV_SYMBOL_VIDEO},{"drive",LV_SYMBOL_DRIVE},{"usb",LV_SYMBOL_USB},
		{"warning",LV_SYMBOL_WARNING},{"error",LV_SYMBOL_CLOSE},{"ok",LV_SYMBOL_OK},
		{"add",LV_SYMBOL_PLUS},{"remove",LV_SYMBOL_MINUS},{"delete",LV_SYMBOL_TRASH},
		{"edit",LV_SYMBOL_EDIT},{"save",LV_SYMBOL_SAVE},{"copy",LV_SYMBOL_COPY},
		{"cut",LV_SYMBOL_CUT},{"paste",LV_SYMBOL_PASTE},{"refresh",LV_SYMBOL_REFRESH},
		{"settings",LV_SYMBOL_SETTINGS},{"home",LV_SYMBOL_HOME},{"list",LV_SYMBOL_LIST},
		{"wifi",LV_SYMBOL_WIFI},{"bluetooth",LV_SYMBOL_BLUETOOTH},{"power",LV_SYMBOL_POWER},
		{"download",LV_SYMBOL_DOWNLOAD},{"upload",LV_SYMBOL_UPLOAD},{"play",LV_SYMBOL_PLAY},
	};
	if(!name||!name[0])return NULL;
	if((unsigned char)name[0]>=0x80)return name;
	for(size_t i=0;i<sizeof(icons)/sizeof(*icons);i++)
		if(!strcmp(name,icons[i].name))return icons[i].symbol;
	return NULL;
}

static void ui_sheet_closed(void *opaque)
{
	ui_overlay *overlay=opaque;
	if(overlay->linked)ui_sheet_leave(overlay);
	overlay->sheet=NULL;
	if(overlay->linked)
		ui_overlay_complete(overlay,overlay_result("cancel",AUX_LV_DIALOG_CANCEL,NULL,NULL));
}

static void ui_sheet_click(lv_event_t *event)
{
	ui_overlay *overlay=lv_event_get_user_data(event);
	const char *id=lv_obj_get_user_data(lv_event_get_current_target(event));
	if(overlay->linked)
		ui_overlay_complete(overlay,overlay_result(id,AUX_LV_DIALOG_ACCEPT,NULL,NULL));
}

static void ui_sheet_item_deleted(lv_event_t *event)
{
	lv_obj_t *object=lv_event_get_current_target(event);
	free(lv_obj_get_user_data(object));
}

static int ui_sheet(struct script *script,script_value *args,size_t count,
	script_value *result)
{
	aux_lv_script_ui *ui=script_app_data(script);
	const ipcbus_value *options=args[0].value,*items;
	lv_group_t *group=lv_group_get_default();
	lv_obj_t *content,*button;
	ui_overlay *overlay;
	char *copy;
	int error=EINVAL;
	(void)count;
	if(!ui||ui->closed||!ui->doc||ipcbus_value_type(options)!=IPCBUS_TYPE_MAP){
		errno=EINVAL;return -1;
	}
	items=ipcbus_value_get(options,"items");
	if(!items||ipcbus_value_type(items)!=IPCBUS_TYPE_ARRAY||ipcbus_value_count(items)>64){
		errno=EINVAL;return -1;
	}
	if(!ui_parent_window(ui))return -1;
	if(!(overlay=ui_overlay_new(ui,args[1].callback)))return -1;
	overlay->behind=group?lv_group_get_focused(group):NULL;
	overlay->sheet=aux_m3_sheet_create(aux_lv_xml_root(ui->doc),
		map_string(options,"title"),ui_sheet_closed,overlay);
	content=overlay->sheet?aux_m3_sheet_content(overlay->sheet):NULL;
	if(ui_overlay_hold(overlay,content)<0){error=ENOMEM;goto fail;}
	for(size_t i=0;i<ipcbus_value_count(items);i++){
		const ipcbus_value *item=ipcbus_value_at(items,i);
		const char *label=map_string(item,"label"),*id=map_string(item,"id");
		if(!label||!id||strlen(id)>=AUX_LV_XML_NAME_MAX)goto fail;
		button=aux_m3_button(content,AUX_M3_BUTTON_TEXT,ui_icon(map_string(item,"icon")),label);
		if(!button||!(copy=strdup(id))){error=ENOMEM;goto fail;}
		lv_obj_set_user_data(button,copy);
		lv_obj_add_event_cb(button,ui_sheet_click,LV_EVENT_CLICKED,overlay);
		lv_obj_add_event_cb(button,ui_sheet_item_deleted,LV_EVENT_DELETE,NULL);
		if(!map_bool(item,"enabled",true))lv_obj_add_state(button,LV_STATE_DISABLED);
	}
	/* Tab and the arrows stay inside a dialog. */
	(void)aux_lv_set_accessible_role(overlay->sheet,GUI_ACCESSIBILITY_ROLE_DIALOG);
	ui_sheet_focus(overlay->sheet);
	ui->redraw=true;
	return ui_overlay_handle(script,ui,overlay,UI_HANDLE_SHEET,result);
fail:
	ui_overlay_detach(overlay);
	errno=error;
	return -1;
}

static int ui_progress(struct script *script,script_value *args,size_t count,
	script_value *result)
{
	aux_lv_script_ui *ui=script_app_data(script);
	const ipcbus_value *options=args[0].value;
	const char *message;
	aux_lv_window *parent;
	ui_overlay *overlay;
	struct aux_lv_dialog_options config={0};
	int64_t value,maximum;
	int error;
	(void)count;
	if(!ui||ui->closed||!ui->doc||ipcbus_value_type(options)!=IPCBUS_TYPE_MAP){
		errno=EINVAL;return -1;
	}
	value=map_int(options,"value",0);maximum=map_int(options,"maximum",100);
	if(value<0||maximum<=0){errno=EINVAL;return -1;}
	if(!(parent=ui_parent_window(ui)))return -1;
	if(!(overlay=ui_overlay_new(ui,args[1].callback)))return -1;
	overlay->progress=true;overlay->value=value;overlay->maximum=maximum;
	config.kind=AUX_LV_DIALOG_PROGRESS;config.title=map_string(options,"title");
	config.progress=(uint64_t)value;config.progress_maximum=(uint64_t)maximum;
	config.cancellable=map_bool(options,"cancellable",false);
	if(!ui_dialog_show(overlay,parent,&config))goto fail;
	/* Kept here instead of the dialog's message, which cannot change. */
	message=map_string(options,"text");
	overlay->message=aux_m3_text(aux_lv_dialog_content(overlay->dialog),
		AUX_M3_TEXT_BODY,message?message:"");
	if(!overlay->message){errno=ENOMEM;goto fail;}
	lv_label_set_long_mode(overlay->message,LV_LABEL_LONG_WRAP);
	lv_obj_set_width(overlay->message,LV_PCT(100));
	lv_obj_move_to_index(overlay->message,0);
	return ui_overlay_handle(script,ui,overlay,UI_HANDLE_PROGRESS,result);
fail:
	error=errno?errno:ENOMEM;
	ui_overlay_detach(overlay);
	errno=error;
	return -1;
}

static ui_overlay *overlay_from_value(aux_lv_script_ui *ui,script_value *value)
{
	ui_handle *handle=value_handle(value);
	if(!handle||handle->ui!=ui||!handle->extra||(handle->kind!=UI_HANDLE_DIALOG&&
	   handle->kind!=UI_HANDLE_PROGRESS&&handle->kind!=UI_HANDLE_SHEET)){errno=EINVAL;return NULL;}
	return handle->extra;
}

static int ui_progress_update(struct script *script,script_value *args,size_t count,
	script_value *result)
{
	aux_lv_script_ui *ui=script_app_data(script);ui_overlay *overlay;
	const ipcbus_value *options=args[1].value;
	const char *message;
	int64_t value,maximum;
	(void)count;(void)result;
	if(!ui||ipcbus_value_type(options)!=IPCBUS_TYPE_MAP||
	   !(overlay=overlay_from_value(ui,args))||!overlay->progress){errno=EINVAL;return -1;}
	/* The user may have cancelled before the script heard of it. */
	if(!overlay->dialog)return 0;
	value=map_int(options,"value",overlay->value);
	maximum=map_int(options,"maximum",overlay->maximum);
	if(value<0||maximum<=0){errno=EINVAL;return -1;}
	overlay->value=value;overlay->maximum=maximum;
	if((message=map_string(options,"text")))lv_label_set_text(overlay->message,message);
	return aux_lv_dialog_set_progress(overlay->dialog,(uint64_t)value,(uint64_t)maximum);
}

static int ui_overlay_close(struct script *script,script_value *args,size_t count,
	script_value *result)
{
	aux_lv_script_ui *ui=script_app_data(script);ui_overlay *overlay;
	(void)count;(void)result;
	if(!ui||(overlay=overlay_from_value(ui,args))==NULL)return -1;
	ui_overlay_detach(overlay);
	return 0;
}

static void vlist_row_clicked(lv_event_t *event);

static ipcbus_value *vlist_row_payload(size_t index)
{
	ipcbus_value *payload=ipcbus_value_map();
	if(!payload||script_tree_set(payload,"index",ipcbus_value_int((int64_t)index))<0){
		script_tree_free(payload);return NULL;
	}
	return payload;
}

/* What the script calls the row; NULL without keys. */
static int vlist_row_key(ui_vlist *list,size_t index,ipcbus_value **key)
{
	ipcbus_value *payload;
	size_t length=0;
	int result;
	*key=NULL;
	if(!list->key)return 0;
	if(!(payload=vlist_row_payload(index)))return -1;
	list->ui->binding++;
	result=script_callback_invoke_result(list->key,payload,key);
	list->ui->binding--;
	script_tree_free(payload);
	if(!result&&*key&&(ipcbus_value_type(*key)==IPCBUS_TYPE_INTEGER||
	   (ipcbus_value_as_string(*key,&length)&&length<=UI_VLIST_KEY_MAX)))return 0;
	/* Clicks on such a row are lost, so tell once for each list. */
	(void)aux_log(list->key_failed?AUX_LOG_DEBUG:AUX_LOG_WARN,"script-ui","list row %zu: no usable key",index);
	list->key_failed=true;
	script_tree_free(*key);*key=NULL;
	errno=EINVAL;
	return -1;
}

static bool vlist_key_equal(const ipcbus_value *left,const ipcbus_value *right)
{
	const char *text,*other;
	size_t length,other_length;
	int64_t number,other_number;
	if(!left||!right||ipcbus_value_type(left)!=ipcbus_value_type(right))return false;
	if(ipcbus_value_as_int(left,&number))
		return ipcbus_value_as_int(right,&other_number)&&number==other_number;
	text=ipcbus_value_as_string(left,&length);
	other=ipcbus_value_as_string(right,&other_length);
	return text&&other&&length==other_length&&!memcmp(text,other,length);
}

static ui_vlist_pick *vlist_pick(const ui_vlist *list,size_t index,const ipcbus_value *key)
{
	for(size_t i=0;i<list->selected_count;i++){
		ui_vlist_pick *pick=list->selected+i;
		if(list->key?vlist_key_equal(pick->key,key):pick->index==index)return pick;
	}
	return NULL;
}

static bool vlist_selected(const ui_vlist_row *row)
{
	return vlist_pick(row->list,row->index,row->key)!=NULL;
}

static void vlist_pick_drop(ui_vlist *list,ui_vlist_pick *pick)
{
	script_tree_free(pick->key);
	*pick=list->selected[--list->selected_count];
}

static void vlist_unselect(ui_vlist *list)
{
	while(list->selected_count)
		vlist_pick_drop(list,list->selected+list->selected_count-1U);
}

static int vlist_select(const ui_vlist_row *row,bool selected)
{
	ui_vlist *list=row->list;
	ui_vlist_pick *pick=vlist_pick(list,row->index,row->key);
	ipcbus_value *key=NULL;
	if(pick){
		pick->index=row->index;
		if(!selected)vlist_pick_drop(list,pick);
		return 0;
	}
	/* A row whose key failed could not be found again. */
	if(!selected||(list->key&&!row->key))return 0;
	if(list->selected_count==list->selected_capacity){
		size_t capacity=list->selected_capacity?list->selected_capacity*2U:8U;
		ui_vlist_pick *grown;
		if(capacity<list->selected_capacity||capacity>SIZE_MAX/sizeof(*grown)){
			errno=E2BIG;return -1;
		}
		grown=realloc(list->selected,capacity*sizeof(*grown));
		if(!grown)return -1;
		list->selected=grown;list->selected_capacity=capacity;
	}
	if(row->key&&!(key=script_tree_clone(row->key)))return -1;
	list->selected[list->selected_count++]=(ui_vlist_pick){.index=row->index,.key=key};
	return 0;
}

/* Looks at one row for the selected ones not found yet; returns how many it is. */
static size_t vlist_follow_at(ui_vlist *list,size_t index)
{
	ipcbus_value *key;
	size_t found=0;
	if(vlist_row_key(list,index,&key)<0)return 0;
	for(size_t i=0;i<list->selected_count;i++){
		ui_vlist_pick *pick=list->selected+i;
		size_t moved=pick->index<index?index-pick->index:pick->index-index;
		if(pick->found||moved>UI_VLIST_FOLLOW_MAX||!vlist_key_equal(pick->key,key))continue;
		pick->index=index;pick->found=true;found++;
	}
	script_tree_free(key);
	return found;
}

/*
 * Finds the selected rows again in new data, first where they were and then
 * outwards from there. What is gone is no longer selected.
 */
static void vlist_follow(ui_vlist *list)
{
	size_t missing=0,from=0;
	for(size_t i=0;i<list->selected_count;i++)
		list->selected[i].found=!list->key&&list->selected[i].index<list->count;
	for(size_t i=0;list->key&&i<list->selected_count;i++){
		ui_vlist_pick *pick=list->selected+i;
		if(!pick->found&&pick->index<list->count)(void)vlist_follow_at(list,pick->index);
	}
	for(size_t i=0;list->key&&i<list->selected_count;i++)
		if(!list->selected[i].found&&!missing++)from=list->selected[i].index;
	if(from>=list->count)from=list->count?list->count-1U:0;
	for(size_t step=0;missing&&step<=UI_VLIST_FOLLOW_MAX&&(step<=from||step<list->count-from);step++){
		if(step<list->count-from)missing-=vlist_follow_at(list,from+step);
		if(missing&&step&&step<=from)missing-=vlist_follow_at(list,from-step);
	}
	for(size_t i=0;i<list->selected_count;){
		if(list->selected[i].found)i++;
		else vlist_pick_drop(list,list->selected+i);
	}
}

/* Notes what the widgets of a row show from now on. */
static void vlist_row_show(ui_vlist_row *row,size_t index)
{
	ui_vlist *list=row->list;
	ipcbus_value *key;
	bool same;
	(void)vlist_row_key(list,index,&key);
	same=list->key?vlist_key_equal(key,row->key):index==row->index;
	script_tree_free(row->key);
	row->key=key;row->index=index;
	if(!same)row->changed=++list->ui->vlist_serial;
}

static bool vlist_row_shared(const ui_vlist_row *row);

/* Whether the row is still what it was when the pointer or key went down, and the only one with its key. */
static bool vlist_row_current(const ui_vlist_row *row)
{
	return !row->stale&&!row->blank&&row->index!=SIZE_MAX&&row->list->object&&
		(!row->list->key||(row->key&&!vlist_row_shared(row)));
}

static int event_set_row(ui_event *event,const ui_vlist_row *row)
{
	if(row->key&&!(event->key=script_tree_clone(row->key)))return -1;
	event->row=row->index;event->generation=row->list->generation;
	event->list=row->list;row->list->refs++;
	return 0;
}

static bool vlist_queue(const ui_vlist_row *row,script_callback *callback,bool follows)
{
	ui_vlist *list=row->list;
	ipcbus_value *payload;
	ui_event *event;
	if(!callback||!(payload=vlist_row_payload(row->index)))return false;
	if(script_tree_set(payload,"selected",ipcbus_value_bool(vlist_selected(row)))<0){
		script_tree_free(payload);return false;
	}
	if(event_queue_callback(list->ui,callback,payload)<0)return false;
	event=list->ui->event_tail;
	event->follows=follows;
	if(event_set_row(event,row)<0){
		/* Left without its row, it would name whatever is there by then. */
		script_callback_unref(event->callback);event->callback=NULL;
		return false;
	}
	return true;
}

static int32_t vlist_height(size_t index,void *opaque)
{
	ui_vlist *list=opaque;
	(void)index;
	return list->row_height;
}

static ui_vlist_row *vlist_row(lv_obj_t *object)
{
	uint32_t count=object?lv_obj_get_event_count(object):0;
	for(uint32_t i=0;i<count;i++){
		lv_event_dsc_t *event=lv_obj_get_event_dsc(object,i);
		if(event&&lv_event_dsc_get_cb(event)==vlist_row_clicked)
			return lv_event_dsc_get_user_data(event);
	}
	return NULL;
}

/* The row a child of the list shows, or NULL for the list's other children. */
static ui_vlist_row *vlist_child(const ui_vlist *list,uint32_t at,lv_obj_t **object)
{
	lv_obj_t *child=lv_obj_get_child(list->object,(int32_t)at);
	ui_vlist_row *row=vlist_row(child);
	if(!row||row->list!=list)return NULL;
	*object=child;
	return row;
}

static ui_vlist_row *vlist_row_of(const aux_lv_script_ui *ui,lv_obj_t *object)
{
	ui_vlist_row *row;
	if(ui->vlists)for(;object;object=lv_obj_get_parent(object))
		if((row=vlist_row(object)))return row;
	return NULL;
}

/* No telling which row is meant, so the event is lost; told once for each list. */
static void vlist_key_shared(ui_vlist *list,size_t index)
{
	(void)aux_log(list->key_shared?AUX_LOG_DEBUG:AUX_LOG_WARN,"script-ui",
		"list row %zu: another row has the same key",index);
	list->key_shared=true;
}

static bool vlist_row_shared(const ui_vlist_row *row)
{
	const ui_vlist_row *other;
	lv_obj_t *object;
	/* Within bind some rows still show what they were. */
	if(row->list->ui->binding)return false;
	for(uint32_t i=0;i<lv_obj_get_child_count(row->list->object);i++){
		other=vlist_child(row->list,i,&object);
		if(!other||other==row||other->index==SIZE_MAX||!vlist_key_equal(other->key,row->key))continue;
		vlist_key_shared(row->list,row->index);
		return true;
	}
	return false;
}

/*
 * Finds the row of the event again: by its key among the rows shown, else where
 * it was. False when it is gone, when two rows have the key, or when the list
 * has no keys and new data.
 */
static bool vlist_event_resolve(ui_event *event)
{
	ui_vlist *list=event->list;
	ipcbus_value *key;
	lv_obj_t *object;
	const size_t at=event->row;
	size_t found=SIZE_MAX;
	bool same;
	if(!event->key)
		return event->settled||(list->object&&!list->key&&event->generation==list->generation);
	if(!list->object)return false;
	for(uint32_t i=0;i<lv_obj_get_child_count(list->object);i++){
		ui_vlist_row *row=vlist_child(list,i,&object);
		if(!row||row->index==SIZE_MAX||!vlist_key_equal(row->key,event->key))continue;
		if(found!=SIZE_MAX){vlist_key_shared(list,at);return false;}
		found=row->index;
	}
	/* The row it was for may have gone out of sight and another one with its key come in. */
	if(found!=SIZE_MAX&&found!=at&&at<list->count&&!vlist_row_key(list,at,&key)){
		same=vlist_key_equal(key,event->key);
		script_tree_free(key);
		if(same){vlist_key_shared(list,at);return false;}
	}
	if(found!=SIZE_MAX)event->row=found;
	if(event->row>=list->count||vlist_row_key(list,event->row,&key)<0)return false;
	same=vlist_key_equal(key,event->key);
	script_tree_free(key);
	return same;
}

/* Comes before the listeners of the widget. Only an input device gives a parameter. */
static void vlist_row_touched(lv_event_t *event)
{
	ui_vlist_row *row;
	const ui_vlist *list;
	switch(lv_event_get_code(event)){
	case LV_EVENT_PRESSED:
	/* A slider tells its value while it is held. */
	case LV_EVENT_PRESSING:
	case LV_EVENT_SHORT_CLICKED:
	case LV_EVENT_LONG_PRESSED:
	case LV_EVENT_RELEASED:
	case LV_EVENT_CLICKED:
	case LV_EVENT_KEY:
		break;
	default:
		return;
	}
	row=lv_event_get_user_data(event);list=row->list;
	if(lv_event_get_code(event)==LV_EVENT_PRESSED)row->pressed=list->ui->vlist_serial;
	row->stale=lv_event_get_code(event)!=LV_EVENT_KEY&&lv_event_get_param(event)&&
		(row->changed>row->pressed||(!list->key&&list->changed>row->pressed));
}

/* For every widget of a row, as each may have a listener of its own. */
static int vlist_row_watch(lv_obj_t *object,ui_vlist_row *row)
{
	if(!lv_obj_add_event_cb(object,vlist_row_touched,LV_EVENT_ALL|LV_EVENT_PREPROCESS,row)){
		errno=ENOMEM;return -1;
	}
	for(uint32_t i=0;i<lv_obj_get_child_count(object);i++)
		if(vlist_row_watch(lv_obj_get_child(object,(int32_t)i),row)<0)return -1;
	return 0;
}

static void vlist_row_deleted(lv_event_t *event)
{
	ui_vlist_row *row=lv_event_get_user_data(event);
	script_tree_free(row->key);
	free(row);
}

static void vlist_row_clicked(lv_event_t *event)
{
	ui_vlist_row *row=lv_event_get_user_data(event),*other;
	ui_vlist *list=row->list;
	lv_obj_t *object;
	bool selected;
	if(!list->object||list->ui->closed||!vlist_row_current(row))return;
	selected=!list->multiple||!vlist_selected(row);
	if(!list->multiple)vlist_unselect(list);
	if(vlist_select(row,selected)<0)return;
	for(uint32_t i=0;i<lv_obj_get_child_count(list->object);i++)
		if((other=vlist_child(list,i,&object)))
			aux_m3_list_item_set_selected(object,vlist_selected(other));
	(void)vlist_queue(row,list->activate,vlist_queue(row,list->select,false));
}

/* What bind returned when that is a map; the row's id goes with a template. */
static int vlist_bind(ui_vlist *list,size_t index,uint64_t id,ipcbus_value **bound)
{
	ipcbus_value *payload;
	int result;
	*bound=NULL;
	if(!list->bind)return 0;
	if(!(payload=vlist_row_payload(index)))return -1;
	if(id&&script_tree_set(payload,"row",ipcbus_value_int((int64_t)id))<0){
		script_tree_free(payload);return -1;
	}
	list->ui->binding++;
	result=script_callback_invoke_result(list->bind,payload,bound);
	list->ui->binding--;
	script_tree_free(payload);
	if(result<0)
		(void)aux_log(AUX_LOG_DEBUG,"script-ui","list row %zu: bind failed",index);
	if(ipcbus_value_type(*bound)!=IPCBUS_TYPE_MAP){
		script_tree_free(*bound);*bound=NULL;
	}
	return result;
}

static lv_obj_t *vlist_row_create(lv_obj_t *parent,size_t index,void *opaque)
{
	ui_vlist *list=opaque;
	ui_vlist_row *row;
	ipcbus_value *bound;
	lv_obj_t *item;
	const char *label;
	int64_t indent;
	bool selected;
	char number[24];
	if(!(row=calloc(1,sizeof(*row))))return NULL;
	row->list=list;row->index=SIZE_MAX;
	vlist_row_show(row,index);
	row->blank=vlist_bind(list,index,0,&bound)<0;
	label=map_string(bound,"label");
	if(!list->bind){
		snprintf(number,sizeof(number),"%zu",index);
		label=number;
	}
	item=aux_m3_list_item(parent,ui_icon(map_string(bound,"icon")),
		label?label:"",map_string(bound,"detail"));
	if(!item||!lv_obj_add_event_cb(item,vlist_row_deleted,LV_EVENT_DELETE,row)){
		if(item)lv_obj_delete(item);
		script_tree_free(bound);script_tree_free(row->key);free(row);
		return NULL;
	}
	lv_obj_add_event_cb(item,vlist_row_clicked,LV_EVENT_CLICKED,row);
	if(vlist_row_watch(item,row)<0){
		script_tree_free(bound);lv_obj_delete(item);
		return NULL;
	}
	indent=map_int(bound,"indent",0);
	if(indent>UI_VLIST_INDENT_MAX)indent=UI_VLIST_INDENT_MAX;
	if(indent>0)lv_obj_set_style_pad_left(item,aux_m3_dp(16+24*(int32_t)indent),0);
	if(!map_bool(bound,"enabled",true))lv_obj_add_state(item,LV_STATE_DISABLED);
	if((label=map_string(bound,"value")))(void)aux_m3_list_item_value(item,label);
	if(map_bool(bound,"chevron",false))(void)aux_m3_list_item_chevron(item);
	selected=map_bool(bound,"selected",vlist_selected(row));
	if(selected&&!list->multiple)vlist_unselect(list);
	(void)vlist_select(row,selected);
	aux_m3_list_item_set_selected(item,selected);
	script_tree_free(bound);
	return item;
}

/* Gives the children of a row, or of the header, the widths of the columns. */
static void vlist_columns_apply(const ui_vlist *list,lv_obj_t *object)
{
	if(list->font_px){
		/* The list has the size already, so this does not fail. */
		const lv_font_t *font=aux_lv_font_px_get((uint32_t)list->font_px);
		if(font)lv_obj_set_style_text_font(object,font,0);
		if(font)aux_lv_font_px_put((uint32_t)list->font_px);
	}
	if(!list->column_count)return;
	if(lv_obj_get_style_layout(object,0)!=LV_LAYOUT_FLEX){
		lv_obj_set_flex_flow(object,LV_FLEX_FLOW_ROW);
		lv_obj_set_flex_align(object,LV_FLEX_ALIGN_START,LV_FLEX_ALIGN_CENTER,LV_FLEX_ALIGN_CENTER);
	}
	for(size_t i=0;i<list->column_count;i++){
		const ui_vlist_column *column=list->columns+i;
		lv_obj_t *cell=lv_obj_get_child(object,(int32_t)i);
		if(!cell)return;
		if(column->hidden)lv_obj_add_flag(cell,LV_OBJ_FLAG_HIDDEN);
		else lv_obj_remove_flag(cell,LV_OBJ_FLAG_HIDDEN);
		lv_obj_set_flex_grow(cell,column->grow);
		if(!column->grow)lv_obj_set_width(cell,column->width);
		if(column->aligned)lv_obj_set_style_text_align(cell,column->align,0);
	}
}

static void vlist_columns_show(const ui_vlist *list)
{
	lv_obj_t *object,*header=list->header?aux_lv_xml_find(list->ui->doc,list->header):NULL;
	for(uint32_t i=0;i<lv_obj_get_child_count(list->object);i++)
		if(vlist_child(list,i,&object))vlist_columns_apply(list,object);
	if(header)vlist_columns_apply(list,header);
	list->ui->redraw=true;
}

static int vlist_columns_parse(ui_vlist *list,const ipcbus_value *value)
{
	ui_vlist_column columns[UI_VLIST_COLUMN_MAX]={0};
	size_t count;
	if(ipcbus_value_type(value)!=IPCBUS_TYPE_ARRAY){errno=EINVAL;return -1;}
	if((count=ipcbus_value_count(value))>UI_VLIST_COLUMN_MAX){errno=E2BIG;return -1;}
	for(size_t i=0;i<count;i++){
		const ipcbus_value *item=ipcbus_value_at(value,i);
		int64_t width=map_int(item,"width",0),grow=map_int(item,"grow",width?0:1);
		const char *align=map_string(item,"align");
		if(ipcbus_value_type(item)!=IPCBUS_TYPE_MAP||width<0||width>4096||
		   grow<0||grow>UINT8_MAX||(!width&&!grow)){errno=EINVAL;return -1;}
		columns[i].width=aux_m3_dp((int32_t)width);columns[i].grow=(uint8_t)grow;
		columns[i].hidden=map_bool(item,"hidden",false);
		if(!align)continue;
		columns[i].aligned=true;
		if(!strcmp(align,"left"))columns[i].align=LV_TEXT_ALIGN_LEFT;
		else if(!strcmp(align,"center"))columns[i].align=LV_TEXT_ALIGN_CENTER;
		else if(!strcmp(align,"right"))columns[i].align=LV_TEXT_ALIGN_RIGHT;
		else{errno=EINVAL;return -1;}
	}
	memcpy(list->columns,columns,sizeof(columns));
	list->column_count=count;
	return 0;
}

static lv_obj_t *vlist_holder_create(lv_obj_t *parent,void *opaque)
{
	static uint64_t serial;
	ui_vlist *list=opaque;
	aux_lv_script_ui *ui=list->ui;
	ui_vlist_row *row;
	lv_obj_t *object=aux_lv_xml_instantiate(ui->doc,parent,list->template,NULL);
	if(!object)return NULL;
	if(!(row=calloc(1,sizeof(*row)))){lv_obj_delete(object);return NULL;}
	row->list=list;row->index=SIZE_MAX;row->id=++serial;
	if(!lv_obj_add_event_cb(object,vlist_row_deleted,LV_EVENT_DELETE,row)){
		free(row);lv_obj_delete(object);return NULL;
	}
	lv_obj_add_event_cb(object,vlist_row_clicked,LV_EVENT_CLICKED,row);
	if(vlist_row_watch(object,row)<0){lv_obj_delete(object);return NULL;}
	/* The sheet comes after the row's looks, so that it can change them. */
	aux_m3_list_row(object);
	if(ui->css&&aux_css_apply(ui->css,object)<0){lv_obj_delete(object);return NULL;}
	vlist_columns_apply(list,object);
	return object;
}

static void vlist_holder_destroy(lv_obj_t *holder,void *opaque)
{
	(void)holder;(void)opaque;
}

static int vlist_holder_bind(
	lv_obj_t *holder,size_t index,uint64_t key,uint64_t ticket,void *opaque
)
{
	ui_vlist *list=opaque;
	ui_vlist_row *row=vlist_row(holder);
	lv_group_t *group=lv_group_get_default();
	ipcbus_value *bound;
	bool selected;
	(void)key;(void)ticket;
	vlist_row_show(row,index);
	if((row->blank=vlist_bind(list,index,row->id,&bound)<0)){
		/* The widgets may still show the row they had before. A refresh or updateRow tries again. */
		lv_obj_add_flag(holder,LV_OBJ_FLAG_HIDDEN);
		script_tree_free(bound);
		return 0;
	}
	lv_obj_remove_flag(holder,LV_OBJ_FLAG_HIDDEN);
	if(map_bool(bound,"enabled",true))lv_obj_remove_state(holder,LV_STATE_DISABLED);
	else lv_obj_add_state(holder,LV_STATE_DISABLED);
	selected=map_bool(bound,"selected",vlist_selected(row));
	if(selected&&!list->multiple)vlist_unselect(list);
	(void)vlist_select(row,selected);
	aux_m3_list_item_set_selected(holder,selected);
	if(group&&!lv_obj_get_group(holder))lv_group_add_obj(group,holder);
	script_tree_free(bound);
	return 0;
}

static void vlist_holder_unbind(
	lv_obj_t *holder,size_t index,uint64_t key,uint64_t ticket,void *opaque
)
{
	ui_vlist_row *row=vlist_row(holder);
	(void)index;(void)key;(void)ticket;(void)opaque;
	if(row)row->index=SIZE_MAX;
}

static uint64_t vlist_key(size_t index,void *opaque)
{
	(void)opaque;
	return (uint64_t)index+1U;
}

static int vlist_key_find(uint64_t key,size_t *index,void *opaque)
{
	const ui_vlist *list=opaque;
	if(!key||key>list->count){errno=ENOENT;return -1;}
	*index=(size_t)(key-1U);
	return 0;
}

static aux_m3_recycler_model vlist_model(ui_vlist *list)
{
	return (aux_m3_recycler_model){
		.count=list->count,.epoch=1,.revision=1,
		.min_height=list->row_height,.estimate_height=list->row_height,
		.max_height=list->row_height,.layout_revision=(uint64_t)list->row_height,
		.gap=lv_obj_get_style_pad_row(list->object,0),
		.key_at=vlist_key,.find=vlist_key_find,
		.create=vlist_holder_create,.destroy=vlist_holder_destroy,
		.bind=vlist_holder_bind,.unbind=vlist_holder_unbind,.opaque=list,
	};
}

static int32_t vlist_step(const ui_vlist *list)
{
	return list->row_height+lv_obj_get_style_pad_row(list->object,0);
}

static ui_vlist_view vlist_view(const ui_vlist *list)
{
	ui_vlist_view view={
		.width=lv_obj_get_width(list->object),.height=lv_obj_get_height(list->object),
		.top=lv_obj_get_scroll_y(list->object),
		.rows=lv_obj_get_content_height(list->object)/vlist_step(list),
	};
	if(view.top<0)view.top=0;
	if(view.rows<1)view.rows=1;
	view.first=(size_t)(view.top/vlist_step(list));
	if(view.first>=list->count)view.first=list->count?list->count-1U:0;
	return view;
}

static int64_t vlist_dp(int32_t px)
{
	int32_t thousand=aux_m3_dp(1000);
	return thousand>0?((int64_t)px*1000+thousand/2)/thousand:px;
}

static ipcbus_value *vlist_view_payload(const ui_vlist_view *view)
{
	ipcbus_value *payload=ipcbus_value_map();
	if(!payload||script_tree_set(payload,"width",ipcbus_value_int(vlist_dp(view->width)))<0||
	   script_tree_set(payload,"height",ipcbus_value_int(vlist_dp(view->height)))<0||
	   script_tree_set(payload,"top",ipcbus_value_int(vlist_dp(view->top)))<0||
	   script_tree_set(payload,"first",ipcbus_value_int((int64_t)view->first))<0||
	   script_tree_set(payload,"rows",ipcbus_value_int(view->rows))<0){
		script_tree_free(payload);return NULL;
	}
	return payload;
}

/* True when there was something new to tell. */
static bool vlist_report(ui_vlist *list)
{
	ui_vlist_view view=vlist_view(list),last=list->view;
	bool resized=view.width!=last.width||view.height!=last.height||view.rows!=last.rows;
	bool scrolled=view.top!=last.top;
	if(list->ui->closed||view.width<=0||(!resized&&!scrolled))return false;
	list->view=view;
	if(resized&&list->resize)
		(void)event_queue_input(list->ui,list->resize,list,0,true,vlist_view_payload(&view));
	if(scrolled&&list->scroll)
		(void)event_queue_input(list->ui,list->scroll,list,1,true,vlist_view_payload(&view));
	return true;
}

static void vlist_timer_stop(ui_vlist *list)
{
	if(list->timer)lv_timer_delete(list->timer);
	list->timer=NULL;
}

static void vlist_timer(lv_timer_t *timer)
{
	ui_vlist *list=lv_timer_get_user_data(timer);
	bool moved=list->moved;
	list->moved=false;
	if(!moved||!vlist_report(list))vlist_timer_stop(list);
}

/* The first change is told at once, the ones after it at intervals. */
static void vlist_moved(lv_event_t *event)
{
	ui_vlist *list=lv_event_get_user_data(event);
	if(!list->object)return;
	if(list->timer)list->moved=true;
	else if(vlist_report(list))
		list->timer=lv_timer_create(vlist_timer,UI_VLIST_REPORT_MS,list);
}

/* No report of the list is pending or comes any more. */
static void vlist_silence(ui_vlist *list)
{
	vlist_timer_stop(list);
	for(ui_event *event=list->ui->event_head;event;event=event->next)
		if(event->source==list)event->source=NULL;
}

static void vlist_unref(void *opaque)
{
	ui_vlist *list=opaque;
	if(!list||--list->refs)return;
	free(list->template);free(list->header);
	vlist_unselect(list);
	free(list->selected);free(list);
}

/* The size may be made another one after this, so the header gives it up as well. */
static void vlist_font_drop(ui_vlist *list)
{
	const aux_lv_xml_doc *doc=list->ui->doc;
	lv_obj_t *header=list->font_px&&list->header&&doc?aux_lv_xml_find(doc,list->header):NULL;
	if(header)lv_obj_remove_local_style_prop(header,LV_STYLE_TEXT_FONT,0);
	aux_lv_font_px_put((uint32_t)list->font_px);
	list->font_px=0;
}

static void vlist_object_deleted(lv_event_t *event)
{
	ui_vlist *list=lv_event_get_user_data(event);
	vlist_font_drop(list);
	vlist_silence(list);
	list->object=NULL;
}

/* Takes the rows out of a widget that stays. */
static void vlist_detach(ui_vlist *list)
{
	lv_obj_t *row;
	if(!list->object)return;
	lv_obj_remove_event_cb_with_user_data(list->object,vlist_object_deleted,list);
	lv_obj_remove_event_cb_with_user_data(list->object,vlist_moved,list);
	vlist_silence(list);
	aux_m3_recycler_destroy(list->recycler);
	list->recycler=NULL;
	if(list->native)(void)aux_m3_vlist_set_count(list->native,0);
	for(uint32_t i=lv_obj_get_child_count(list->object);i>0;i--)
		if(vlist_child(list,i-1U,&row))lv_obj_delete(row);
	vlist_font_drop(list);
	list->object=NULL;
}

/* Frees the lists whose widget is gone; not from inside an LVGL event. */
static void ui_vlists_reap(aux_lv_script_ui *ui)
{
	ui_vlist **link=&ui->vlists;
	while(*link){
		ui_vlist *list=*link;
		if(list->object){link=&list->next;continue;}
		*link=list->next;
		aux_m3_vlist_destroy(list->native);
		aux_m3_recycler_destroy(list->recycler);
		list->native=NULL;list->recycler=NULL;
		script_callback_unref(list->bind);
		script_callback_unref(list->activate);
		script_callback_unref(list->select);
		script_callback_unref(list->key);
		script_callback_unref(list->scroll);
		script_callback_unref(list->resize);
		vlist_unref(list);
	}
}

/* Without keys an index may name something else from now on. */
static void vlist_renew(ui_vlist *list)
{
	list->generation++;list->changed=++list->ui->vlist_serial;
}

/* Rebuilds the rows, keeping the scroll position and the focused index. */
static int vlist_apply(ui_vlist *list,size_t count)
{
	lv_group_t *group=lv_group_get_default();
	lv_obj_t *focused=group?lv_group_get_focused(group):NULL,*object;
	int32_t y=lv_obj_get_scroll_y(list->object);
	size_t before=list->count,focus=SIZE_MAX;
	ui_vlist_row *row;
	int result;
	for(uint32_t i=0;focused&&i<lv_obj_get_child_count(list->object);i++)
		if((row=vlist_child(list,i,&object))&&object==focused)focus=row->index;
	list->count=count;
	vlist_follow(list);
	if(list->recycler){
		/* It keeps the position, the focus and the widgets by itself. */
		aux_m3_recycler_model model=vlist_model(list);
		if(count==before)result=aux_m3_recycler_refresh(list->recycler);
		else if((result=aux_m3_recycler_set_model(list->recycler,&model))<0){
			list->count=before;
			(void)aux_m3_recycler_refresh(list->recycler);
		}
		list->ui->redraw=true;
		return result<0?-1:0;
	}
	result=count==before?aux_m3_vlist_refresh(list->native):
		aux_m3_vlist_set_count(list->native,count);
	if(result<0){list->count=before;return -1;}
	lv_obj_scroll_to_y(list->object,y,LV_ANIM_OFF);
	for(uint32_t i=0;focus<count&&i<lv_obj_get_child_count(list->object);i++)
		if((row=vlist_child(list,i,&object))&&row->index==focus){
			lv_group_focus_obj(object);
			lv_obj_scroll_to_y(list->object,y,LV_ANIM_OFF);
			break;
		}
	list->ui->redraw=true;
	return 0;
}

/*
 * A bind callback runs while the rows are being built, so what it asks for
 * waits for the next turn; one that always asks again is not heard there.
 */
static int vlist_request(ui_vlist *list,size_t count)
{
	aux_lv_script_ui *ui=list->ui;
	if(!ui->binding){
		vlist_renew(list);
		return vlist_apply(list,count);
	}
	if(count!=list->count){list->count_due=true;list->next_count=count;}
	else if(!ui->flushing)list->refresh_due=true;
	else return 0;
	ui_wake(ui);
	return 0;
}

static void ui_vlists_flush(aux_lv_script_ui *ui)
{
	ui_vlists_reap(ui);
	ui->flushing=true;
	for(ui_vlist *list=ui->vlists;list;list=list->next){
		size_t count=list->count_due?list->next_count:list->count;
		if(!list->object||(!list->count_due&&!list->refresh_due))continue;
		if(list->count_due)vlist_renew(list);
		list->count_due=list->refresh_due=false;
		(void)vlist_apply(list,count);
	}
	ui->flushing=false;
}

static ui_vlist *vlist_from_value(aux_lv_script_ui *ui,script_value *value)
{
	ui_handle *handle=value_handle(value);
	ui_vlist *list;
	if(!handle||handle->kind!=UI_HANDLE_VLIST||handle->ui!=ui){errno=EINVAL;return NULL;}
	list=handle->extra;
	if(ui->closed||!list->object){errno=ENOENT;return NULL;}
	return list;
}

static script_callback *vlist_callback(aux_lv_script_ui *ui,
	const ipcbus_value *options,const char *name,script_callback *callback)
{
	const char *text=map_string(options,name);
	ui_listener *listener=!callback&&text?listener_find(ui,text):NULL;
	if(listener)callback=listener->callback;
	script_callback_ref(callback);
	return callback;
}

static int ui_vlist_create(struct script *script,script_value *args,size_t count,
	script_value *result)
{
	aux_lv_script_ui *ui=script_app_data(script);
	lv_obj_t *object;
	const ipcbus_value *options=args[1].value;
	int64_t number,height;
	const char *template,*header;
	ui_vlist *list;
	ui_handle *handle;
	int error;
	(void)count;
	if(!ui||ui->closed||ipcbus_value_type(options)!=IPCBUS_TYPE_MAP){errno=EINVAL;return -1;}
	if(ui->binding){errno=EBUSY;return -1;}
	if(handle_object(args,&object)<0)return -1;
	template=map_string(options,"template");header=map_string(options,"header");
	if(template?!args[2].callback:header||ipcbus_value_get(options,"columns")){
		errno=EINVAL;return -1;
	}
	if((template&&!aux_lv_xml_has_template(ui->doc,template))||
	   (header&&!aux_lv_xml_find(ui->doc,header))){errno=ENOENT;return -1;}
	number=map_int(options,"count",-1);
	height=map_int(options,"rowHeight",UI_VLIST_ROW_HEIGHT);
	if(number<0||height<16||height>1024){errno=EINVAL;return -1;}
	if(number>UI_VLIST_COUNT_MAX){errno=E2BIG;return -1;}
	for(list=ui->vlists;list;list=list->next)if(list->object==object)vlist_detach(list);
	ui_vlists_reap(ui);
	if(!(list=calloc(1,sizeof(*list))))return -1;
	list->refs=1;list->ui=ui;list->object=object;list->count=(size_t)number;
	list->row_height=aux_m3_dp((int32_t)height);
	list->multiple=map_bool(options,"multiple",false);
	list->bind=vlist_callback(ui,options,"bind",args[2].callback);
	list->activate=vlist_callback(ui,options,"activate",args[3].callback);
	list->select=vlist_callback(ui,options,"select",args[4].callback);
	list->scroll=vlist_callback(ui,options,"scroll",args[5].callback);
	list->resize=vlist_callback(ui,options,"resize",args[6].callback);
	list->key=vlist_callback(ui,options,"key",args[7].callback);
	list->next=ui->vlists;ui->vlists=list;
	if((template&&!(list->template=strdup(template)))||
	   (header&&!(list->header=strdup(header))))goto fail;
	if(ipcbus_value_get(options,"columns")&&
	   vlist_columns_parse(list,ipcbus_value_get(options,"columns"))<0)goto fail;
	if(template){
		aux_m3_recycler_model model=vlist_model(list);
		list->recycler=aux_m3_recycler_create(object,&model);
	}else list->native=aux_m3_vlist_create(object,list->count,vlist_height,vlist_row_create,list);
	if(!list->native&&!list->recycler)goto fail;
	/* After the native handler, so that has let go of its rows first. */
	if(!lv_obj_add_event_cb(object,vlist_object_deleted,LV_EVENT_DELETE,list)){
		errno=ENOMEM;goto fail;
	}
	/* The first layout is no change to tell, so the first scroll is told at once. */
	if(list->scroll||list->resize)lv_obj_update_layout(object);
	if((list->scroll||list->resize)&&(
	   !lv_obj_add_event_cb(object,vlist_moved,LV_EVENT_SCROLL,list)||
	   !lv_obj_add_event_cb(object,vlist_moved,LV_EVENT_SIZE_CHANGED,list))){
		errno=ENOMEM;goto fail;
	}
	if(!(handle=handle_new(ui,object,UI_HANDLE_VLIST)))goto fail;
	handle->extra=list;handle->extra_release=vlist_unref;list->refs++;
	if(!(result->object=script_object_native(script,handle,handle_release))){
		handle_release(handle);goto fail;
	}
	if(header)vlist_columns_show(list);
	if(list->resize){
		lv_obj_update_layout(object);
		(void)vlist_report(list);
	}
	ui->redraw=true;
	return 0;
fail:
	error=errno?errno:ENOMEM;
	vlist_detach(list);
	ui_vlists_reap(ui);
	errno=error;
	return -1;
}

static int ui_vlist_refresh(struct script *script,script_value *args,size_t count,
	script_value *result)
{
	ui_vlist *list=vlist_from_value(script_app_data(script),args);
	(void)count;(void)result;
	return list?vlist_request(list,list->count):-1;
}

static int ui_vlist_set_count(struct script *script,script_value *args,size_t count,
	script_value *result)
{
	ui_vlist *list=vlist_from_value(script_app_data(script),args);
	int64_t number;
	(void)count;(void)result;
	if(!list)return -1;
	if(!ipcbus_value_as_int(args[1].value,&number)||number<0){errno=EINVAL;return -1;}
	if(number>UI_VLIST_COUNT_MAX){errno=E2BIG;return -1;}
	return vlist_request(list,(size_t)number);
}

/* The other rows stay, and so do the generation and the clicks that wait. */
static int vlist_native_update(ui_vlist *list,size_t index)
{
	lv_group_t *group=lv_group_get_default();
	lv_obj_t *focused=group?lv_group_get_focused(group):NULL,*object;
	const ui_vlist_row *row=focused?vlist_row(focused):NULL;
	const bool focus=row&&row->list==list&&row->index==index;
	const int32_t y=lv_obj_get_scroll_y(list->object);
	int result=aux_m3_vlist_update(list->native,index);
	for(uint32_t i=0;focus&&i<lv_obj_get_child_count(list->object);i++)
		if((row=vlist_child(list,i,&object))&&row->index==index){
			lv_group_focus_obj(object);
			lv_obj_scroll_to_y(list->object,y,LV_ANIM_OFF);
			break;
		}
	list->ui->redraw=true;
	return result<0?-1:0;
}

static int ui_vlist_update_row(struct script *script,script_value *args,size_t count,
	script_value *result)
{
	ui_vlist *list=vlist_from_value(script_app_data(script),args);
	int64_t number;
	(void)count;(void)result;
	if(!list)return -1;
	if(!ipcbus_value_as_int(args[1].value,&number)||number<0||
	   (uint64_t)number>=list->count){errno=EINVAL;return -1;}
	if(list->ui->binding)return vlist_request(list,list->count);
	if(!list->recycler)return vlist_native_update(list,(size_t)number);
	list->ui->redraw=true;
	return aux_m3_recycler_update(list->recycler,(size_t)number)<0?-1:0;
}

static int ui_vlist_selection(struct script *script,script_value *args,size_t count,
	script_value *result)
{
	ui_vlist *list=vlist_from_value(script_app_data(script),args);
	ipcbus_value *array,*item;
	(void)count;
	if(!list)return -1;
	/* The data can be new without a refresh so far. */
	if(!list->ui->binding)vlist_follow(list);
	array=ipcbus_value_array();
	if(!array)return -1;
	for(size_t i=0;i<list->selected_count;i++){
		const ui_vlist_pick *pick=list->selected+i;
		item=pick->key?vlist_row_payload(pick->index):ipcbus_value_int((int64_t)pick->index);
		if(item&&pick->key&&script_tree_set(item,"key",script_tree_clone(pick->key))<0){
			script_tree_free(item);item=NULL;
		}
		if(script_tree_append(array,item)<0){script_tree_free(array);return -1;}
	}
	result->value=array;return 0;
}

static int ui_vlist_scroll_to(struct script *script,script_value *args,size_t count,
	script_value *result)
{
	ui_vlist *list=vlist_from_value(script_app_data(script),args);
	int64_t number,y,top,view;
	bool nearest=false;
	(void)result;
	if(!list)return -1;
	if(list->ui->binding){errno=EBUSY;return -1;}
	if(!ipcbus_value_as_int(args[1].value,&number)||number<0||
	   (uint64_t)number>=list->count||
	   (count>2&&value_bool(args+2,&nearest)<0)){errno=EINVAL;return -1;}
	/* The list was measured, so the offset of any of its rows fits. */
	y=number*vlist_step(list);
	if(nearest){
		lv_obj_update_layout(list->object);
		top=lv_obj_get_scroll_y(list->object);
		view=lv_obj_get_content_height(list->object);
		if(y>=top&&y+list->row_height<=top+view)return 0;
		if(y>top&&view>list->row_height)y+=list->row_height-view;
	}
	lv_obj_scroll_to_y(list->object,(int32_t)y,LV_ANIM_OFF);
	list->ui->redraw=true;
	return 0;
}

static int ui_vlist_page(struct script *script,script_value *args,size_t count,
	script_value *result)
{
	ui_vlist *list=vlist_from_value(script_app_data(script),args);
	int64_t number,y,end;
	(void)count;(void)result;
	if(!list)return -1;
	if(list->ui->binding){errno=EBUSY;return -1;}
	if(!ipcbus_value_as_int(args[1].value,&number)||number<-INT16_MAX||number>INT16_MAX){
		errno=EINVAL;return -1;
	}
	lv_obj_update_layout(list->object);
	end=(int64_t)list->count*vlist_step(list);
	y=lv_obj_get_scroll_y(list->object)+number*vlist_view(list).rows*vlist_step(list);
	lv_obj_scroll_to_y(list->object,(int32_t)(y<0?0:y>end?end:y),LV_ANIM_OFF);
	list->ui->redraw=true;
	return 0;
}

static int ui_vlist_metrics(struct script *script,script_value *args,size_t count,
	script_value *result)
{
	ui_vlist *list=vlist_from_value(script_app_data(script),args);
	ui_vlist_view view;
	(void)count;
	if(!list)return -1;
	if(!list->ui->binding)lv_obj_update_layout(list->object);
	view=vlist_view(list);
	return (result->value=vlist_view_payload(&view))?0:-1;
}

static int ui_vlist_set_columns(struct script *script,script_value *args,size_t count,
	script_value *result)
{
	ui_vlist *list=vlist_from_value(script_app_data(script),args);
	(void)count;(void)result;
	if(!list)return -1;
	if(!list->recycler){errno=ENOTSUP;return -1;}
	if(vlist_columns_parse(list,args[1].value)<0)return -1;
	vlist_columns_show(list);
	return 0;
}

static int ui_vlist_set_font_size(struct script *script,script_value *args,size_t count,
	script_value *result)
{
	ui_vlist *list=vlist_from_value(script_app_data(script),args);
	int64_t number;
	int32_t before;
	(void)count;(void)result;
	if(!list)return -1;
	if(!list->recycler){errno=ENOTSUP;return -1;}
	if(!ipcbus_value_as_int(args[1].value,&number)||number<6||number>96){errno=EINVAL;return -1;}
	before=list->font_px;
	if(number==before)return 0;
	if(!aux_lv_font_px_get((uint32_t)number))return -1;
	list->font_px=(int32_t)number;
	vlist_columns_show(list);
	aux_lv_font_px_put((uint32_t)before);
	return 0;
}

/* The row at the top stays there. */
static int ui_vlist_set_row_height(struct script *script,script_value *args,size_t count,
	script_value *result)
{
	ui_vlist *list=vlist_from_value(script_app_data(script),args);
	int32_t before,step;
	int64_t number,y;
	int status;
	(void)count;(void)result;
	if(!list)return -1;
	if(list->ui->binding){errno=EBUSY;return -1;}
	if(!ipcbus_value_as_int(args[1].value,&number)||number<16||number>1024){
		errno=EINVAL;return -1;
	}
	before=list->row_height;step=vlist_step(list);
	y=lv_obj_get_scroll_y(list->object);
	list->row_height=aux_m3_dp((int32_t)number);
	if(list->row_height==before)return 0;
	if(list->recycler){
		aux_m3_recycler_model model=vlist_model(list);
		status=aux_m3_recycler_set_model(list->recycler,&model);
	}else status=vlist_apply(list,list->count);
	if(status<0){list->row_height=before;return -1;}
	lv_obj_update_layout(list->object);
	lv_obj_scroll_to_y(list->object,(int32_t)(y*vlist_step(list)/step),LV_ANIM_OFF);
	list->ui->redraw=true;
	return 0;
}

/* The widget of that name in the row with that id; no name is the row. */
static int ui_vlist_cell(struct script *script,script_value *args,size_t count,
	script_value *result)
{
	aux_lv_script_ui *ui=script_app_data(script);
	lv_obj_t *object,*cell=NULL;
	ui_vlist_row *row;
	ui_handle *handle;
	const char *name;
	int64_t id;
	(void)count;
	if(!ui||ui->closed){errno=ENOENT;return -1;}
	if(!ipcbus_value_as_int(args[0].value,&id)||id<=0){errno=EINVAL;return -1;}
	if(!(name=value_string(args+1,NULL)))return -1;
	for(ui_vlist *list=ui->vlists;list&&!cell;list=list->next){
		if(!list->object||!list->template)continue;
		for(uint32_t i=0;i<lv_obj_get_child_count(list->object)&&!cell;i++)
			if((row=vlist_child(list,i,&object))&&row->id==(uint64_t)id)
				if(!(cell=name[0]?aux_lv_xml_find_in(ui->doc,object,name):object))return -1;
	}
	if(!cell){errno=ENOENT;return -1;}
	if(!(handle=handle_new(ui,cell,UI_HANDLE_WIDGET)))return -1;
	if(!(result->object=script_object_native(script,handle,handle_release))){
		handle_release(handle);return -1;
	}
	return 0;
}

/* Ends the reports; the binding itself stays with its widget. */
static void input_release(ui_input_binding *binding)
{
	aux_lv_script_ui *ui=binding->ui;
	ui_input_binding **link;
	if(!ui)return;
	for(link=&ui->inputs;*link!=binding;link=&(*link)->next);
	*link=binding->next;
	for(ui_event *event=ui->event_head;event;event=event->next)
		if(event->source==binding)event->source=NULL;
	binding->ui=NULL;binding->next=NULL;
	script_callback_unref(binding->callback);binding->callback=NULL;
}

static void ui_inputs_detach(aux_lv_script_ui *ui)
{
	while(ui->inputs)input_release(ui->inputs);
}

static void input_deleted(lv_event_t *event)
{
	ui_input_binding *binding=lv_event_get_user_data(event);
	if(lv_event_get_target(event)!=lv_event_get_current_target(event))return;
	input_release(binding);
	free(binding);
}

static ui_input_binding *input_find(
	const aux_lv_script_ui *ui,const lv_obj_t *object,enum ui_input_kind kind
){
	for(ui_input_binding *binding=ui->inputs;binding;binding=binding->next)
		if(binding->object==object&&binding->kind==kind)return binding;
	return NULL;
}

static void input_unbind(ui_input_binding *binding)
{
	(void)lv_obj_remove_event_cb_with_user_data(binding->object,input_deleted,binding);
	input_release(binding);
	free(binding);
}

static int input_bind(
	aux_lv_script_ui *ui,lv_obj_t *object,enum ui_input_kind kind,
	script_callback *callback,bool capture
){
	ui_input_binding *binding=input_find(ui,object,kind);
	lv_group_t *group=lv_group_get_default();
	if(binding){
		script_callback_ref(callback);
		script_callback_unref(binding->callback);
		binding->callback=callback;binding->capture=capture;
		return 0;
	}
	if(!(binding=calloc(1,sizeof(*binding))))return -1;
	if(!lv_obj_add_event_cb(object,input_deleted,LV_EVENT_DELETE,binding)){
		free(binding);errno=ENOMEM;return -1;
	}
	binding->ui=ui;binding->object=object;binding->kind=kind;binding->capture=capture;
	binding->callback=callback;script_callback_ref(callback);
	binding->scale=1.0;
	binding->next=ui->inputs;ui->inputs=binding;
	if(kind!=UI_INPUT_KEYS)lv_obj_add_flag(object,LV_OBJ_FLAG_CLICKABLE);
	/* A drawing takes keys once it can have the focus. */
	else if(group&&!lv_obj_get_group(object)&&!lv_obj_get_child_count(object)&&
		object!=aux_lv_xml_root(ui->doc))lv_group_add_obj(group,object);
	return 0;
}

static int ui_keys(struct script *script,script_value *args,size_t count,
	script_value *result)
{
	aux_lv_script_ui *ui=script_app_data(script);
	ui_input_binding *binding;
	lv_obj_t *object;
	(void)result;
	if(!ui||handle_object(args,&object)<0)return -1;
	if(args[1].callback)return input_bind(ui,object,UI_INPUT_KEYS,args[1].callback,
		count>2&&map_bool(args[2].value,"capture",false));
	if((binding=input_find(ui,object,UI_INPUT_KEYS)))input_unbind(binding);
	return 0;
}

/* The three-argument ui.on: touch input of a widget found by its name. */
static int ui_input_on(struct script *script,script_value *args,size_t count,
	script_value *result)
{
	aux_lv_script_ui *ui=script_app_data(script);
	ui_input_binding *binding;
	enum ui_input_kind kind;
	const char *name,*event;
	lv_obj_t *object;
	(void)count;(void)result;
	if(!ui||ui->closed||!ui->doc){errno=ENOENT;return -1;}
	if(!(name=value_string(args,NULL))||!(event=value_string(args+1,NULL)))return -1;
	if(!strcmp(event,"touch"))kind=UI_INPUT_TOUCH;
	else if(!strcmp(event,"pinch"))kind=UI_INPUT_PINCH;
	else{errno=EINVAL;return -1;}
	object=aux_lv_xml_find(ui->doc,name);
	if(!object&&!strcmp(name,"root"))object=aux_lv_xml_root(ui->doc);
	if(!object){errno=ENOENT;return -1;}
	if(args[2].callback)return input_bind(ui,object,kind,args[2].callback,false);
	if((binding=input_find(ui,object,kind)))input_unbind(binding);
	return 0;
}

/* The device an event came from. */
static ipcbus_value *input_source(const struct window_event_input *input)
{
	ipcbus_value *source=ipcbus_value_map();
	if(!source||
	   script_tree_set(source,"kind",ipcbus_value_int(input->source_kind))<0||
	   script_tree_set(source,"bustype",ipcbus_value_int(input->source_bustype))<0||
	   script_tree_set(source,"vendor",ipcbus_value_int(input->source_vendor))<0||
	   script_tree_set(source,"product",ipcbus_value_int(input->source_product))<0||
	   script_tree_set(source,"version",ipcbus_value_int(input->source_version))<0||
	   script_tree_set(source,"instance",ipcbus_value_int((int64_t)input->source_instance))<0){
		script_tree_free(source);return NULL;
	}
	return source;
}

static ipcbus_value *input_touch_payload(
	const ui_input_binding *binding,const struct window_event *event,
	const char *type,uint32_t slot,bool overflow
){
	const struct window_event_input *input=&event->input;
	const char *name=aux_lv_xml_name_of(binding->ui->doc,binding->object);
	ipcbus_value *payload=ipcbus_value_map(),*source=input_source(input);
	lv_area_t area;
	lv_obj_get_coords(binding->object,&area);
	if(!source||!payload||script_tree_set(payload,"target",ipcbus_value_string(name?name:""))<0||
	   script_tree_set(payload,"type",ipcbus_value_string(type))<0||
	   script_tree_set(payload,"slot",ipcbus_value_int(slot))<0||
	   script_tree_set(payload,"x",ipcbus_value_int(input->local_x-area.x1))<0||
	   script_tree_set(payload,"y",ipcbus_value_int(input->local_y-area.y1))<0||
	   script_tree_set(payload,"windowX",ipcbus_value_int(input->local_x))<0||
	   script_tree_set(payload,"windowY",ipcbus_value_int(input->local_y))<0||
	   script_tree_set(payload,"time",ipcbus_value_int((int64_t)input->timestamp_ms))<0||
	   script_tree_set(payload,"overflow",ipcbus_value_bool(overflow))<0)goto fail;
	if(script_tree_set(payload,"source",source)<0){script_tree_free(payload);return NULL;}
	return payload;
fail:
	script_tree_free(source);script_tree_free(payload);
	return NULL;
}

static void input_pinch(ui_input_binding *binding,const struct window_event *event)
{
	static const char *const phases[]={
		[GUI_PINCH_BEGIN]="begin",[GUI_PINCH_UPDATE]="update",[GUI_PINCH_END]="end",
	};
	const char *name=aux_lv_xml_name_of(binding->ui->doc,binding->object);
	gui_pinch_result pinch;
	ipcbus_value *payload;
	lv_area_t area;
	int64_t x=binding->pinch.last_center_x,y=binding->pinch.last_center_y;
	if(!gui_pinch_feed(&binding->pinch,event,&pinch)||pinch.phase==GUI_PINCH_NONE)return;
	/* The end tells the last scale and center again. */
	if(pinch.phase!=GUI_PINCH_END)binding->scale=pinch.scale,x=pinch.center_x,y=pinch.center_y;
	if(pinch.phase==GUI_PINCH_BEGIN){
		/* The finger that is down already neither clicks nor scrolls any more. */
		lv_display_t *display=lv_obj_get_display(binding->object);
		for(lv_indev_t *indev=lv_indev_get_next(NULL);indev;indev=lv_indev_get_next(indev))
			if(lv_indev_get_type(indev)==LV_INDEV_TYPE_POINTER&&
			   lv_indev_get_display(indev)==display)lv_indev_wait_release(indev);
	}
	lv_obj_get_coords(binding->object,&area);
	payload=ipcbus_value_map();
	if(!payload||script_tree_set(payload,"target",ipcbus_value_string(name?name:""))<0||
	   script_tree_set(payload,"phase",ipcbus_value_string(phases[pinch.phase]))<0||
	   script_tree_set(payload,"scale",ipcbus_value_number(binding->scale))<0||
	   script_tree_set(payload,"centerX",ipcbus_value_int(x-area.x1))<0||
	   script_tree_set(payload,"centerY",ipcbus_value_int(y-area.y1))<0){
		script_tree_free(payload);return;
	}
	(void)event_queue_input(binding->ui,binding->callback,binding,UINT32_MAX,
		pinch.phase==GUI_PINCH_UPDATE,payload);
}

static void input_cancel(
	ui_input_binding *binding,const struct window_event *event,bool overflow
){
	const struct window_event cancel={.type=WINDOW_EVENT_TOUCH_CANCEL};
	if(binding->kind==UI_INPUT_PINCH)input_pinch(binding,&cancel);
	else for(unsigned i=0;i<binding->contact_count;i++){
		ipcbus_value *payload=input_touch_payload(
			binding,event,"cancel",binding->contacts[i].slot,overflow);
		if(payload)(void)event_queue_input(binding->ui,binding->callback,binding,
			binding->contacts[i].slot,false,payload);
	}
	binding->contact_count=0;
}

static lv_obj_t *input_object_at(aux_lv_script_ui *ui,const struct window_event *event)
{
	lv_obj_t *root=aux_lv_xml_root(ui->doc),*hit=NULL;
	lv_display_t *display=root?lv_obj_get_display(root):NULL;
	lv_point_t point={(int32_t)event->input.local_x,(int32_t)event->input.local_y};
	if(!display)return NULL;
	if(!(hit=lv_indev_search_obj(lv_display_get_layer_sys(display),&point))&&
	   !(hit=lv_indev_search_obj(lv_display_get_layer_top(display),&point)))
		hit=lv_indev_search_obj(lv_display_get_screen_active(display),&point);
	return hit;
}

static bool ui_touch(aux_lv_script_ui *ui,const struct window_event *event)
{
	static const char *const types[]={"down","motion","up"};
	lv_obj_t *hit=NULL;
	unsigned type,index;
	bool consumed=false,touch=false;
	if(!ui||ui->closed||!ui->doc||!event)return false;
	switch(event->type){
	case WINDOW_EVENT_TOUCH_DOWN:type=0;break;
	case WINDOW_EVENT_TOUCH_MOTION:type=1;break;
	case WINDOW_EVENT_TOUCH_UP:type=2;break;
	case WINDOW_EVENT_TOUCH_CANCEL:type=3;break;
	default:return false;
	}
	for(ui_input_binding *binding=ui->inputs;binding;binding=binding->next)
		if(binding->kind!=UI_INPUT_KEYS)touch=true;
	if(!touch)return false;
	if(!type)hit=input_object_at(ui,event);
	for(ui_input_binding *binding=ui->inputs;binding;binding=binding->next){
		if(binding->kind==UI_INPUT_KEYS)continue;
		/* Lost events may have been the ones that lifted a finger. */
		if(binding->contact_count&&(type==3||(event->flags&WINDOW_EVENT_OVERFLOW)))
			input_cancel(binding,event,(event->flags&WINDOW_EVENT_OVERFLOW)!=0);
		if(type==3)continue;
		for(index=0;index<binding->contact_count;index++)
			if(binding->contacts[index].slot==event->input.slot&&
			   binding->contacts[index].source==event->input.source_instance)break;
		if(index==binding->contact_count){
			if(type||index>=UI_CONTACT_MAX||!input_within(hit,binding->object))continue;
			binding->contacts[binding->contact_count++]=(ui_contact){
				.slot=event->input.slot,.source=event->input.source_instance};
		}
		if(binding->kind==UI_INPUT_PINCH){
			input_pinch(binding,event);
			if(type==1&&binding->pinch.active)consumed=true;
		}else{
			ipcbus_value *payload=input_touch_payload(
				binding,event,types[type],event->input.slot,
				(event->flags&WINDOW_EVENT_OVERFLOW)!=0);
			if(payload)(void)event_queue_input(ui,binding->callback,binding,
				event->input.slot,type==1,payload);
		}
		if(type==2)binding->contacts[index]=binding->contacts[--binding->contact_count];
	}
	return consumed;
}

/* The first name of a key is the one a shortcut carries. */
static const struct ui_key_name {const char *name;uint16_t code;} ui_key_names[]={
	{"a",KEY_A},{"b",KEY_B},{"c",KEY_C},{"d",KEY_D},{"e",KEY_E},{"f",KEY_F},{"g",KEY_G},
	{"h",KEY_H},{"i",KEY_I},{"j",KEY_J},{"k",KEY_K},{"l",KEY_L},{"m",KEY_M},{"n",KEY_N},
	{"o",KEY_O},{"p",KEY_P},{"q",KEY_Q},{"r",KEY_R},{"s",KEY_S},{"t",KEY_T},{"u",KEY_U},
	{"v",KEY_V},{"w",KEY_W},{"x",KEY_X},{"y",KEY_Y},{"z",KEY_Z},
	{"0",KEY_0},{"1",KEY_1},{"2",KEY_2},{"3",KEY_3},{"4",KEY_4},
	{"5",KEY_5},{"6",KEY_6},{"7",KEY_7},{"8",KEY_8},{"9",KEY_9},
	{"f1",KEY_F1},{"f2",KEY_F2},{"f3",KEY_F3},{"f4",KEY_F4},{"f5",KEY_F5},{"f6",KEY_F6},
	{"f7",KEY_F7},{"f8",KEY_F8},{"f9",KEY_F9},{"f10",KEY_F10},{"f11",KEY_F11},{"f12",KEY_F12},
	{"escape",KEY_ESC},{"esc",KEY_ESC},{"enter",KEY_ENTER},{"return",KEY_ENTER},
	{"backspace",KEY_BACKSPACE},{"tab",KEY_TAB},{"space",KEY_SPACE},
	{"delete",KEY_DELETE},{"del",KEY_DELETE},{"insert",KEY_INSERT},
	{"home",KEY_HOME},{"end",KEY_END},{"pageup",KEY_PAGEUP},{"pagedown",KEY_PAGEDOWN},
	{"up",KEY_UP},{"arrowup",KEY_UP},{"down",KEY_DOWN},{"arrowdown",KEY_DOWN},
	{"left",KEY_LEFT},{"arrowleft",KEY_LEFT},{"right",KEY_RIGHT},{"arrowright",KEY_RIGHT},
	{"menu",KEY_MENU},{"-",KEY_MINUS},{"minus",KEY_MINUS},{"=",KEY_EQUAL},{"+",KEY_EQUAL},
	{"plus",KEY_EQUAL},{"[",KEY_LEFTBRACE},{"]",KEY_RIGHTBRACE},{";",KEY_SEMICOLON},
	{"'",KEY_APOSTROPHE},{"`",KEY_GRAVE},{"\\",KEY_BACKSLASH},{",",KEY_COMMA},
	{".",KEY_DOT},{"/",KEY_SLASH},
};

static int shortcut_parse(const char *text,ui_shortcut_key *key)
{
	static const struct {const char *name;uint8_t modifier;} modifiers[]={
		{"ctrl",UI_MOD_CTRL},{"control",UI_MOD_CTRL},{"alt",UI_MOD_ALT},
		{"shift",UI_MOD_SHIFT},{"meta",UI_MOD_META},{"super",UI_MOD_META},
	};
	const char *plus;
	size_t index;
	/* A leading plus is the key itself, as in "Ctrl++". */
	while(text[0]&&(plus=strchr(text+1,'+'))){
		size_t length=(size_t)(plus-text);
		for(index=0;index<sizeof(modifiers)/sizeof(*modifiers);index++)
			if(strlen(modifiers[index].name)==length&&
			   !strncasecmp(modifiers[index].name,text,length))break;
		if(index==sizeof(modifiers)/sizeof(*modifiers)){errno=EINVAL;return -1;}
		key->modifiers|=modifiers[index].modifier;
		text=plus+1;
	}
	for(index=0;index<sizeof(ui_key_names)/sizeof(*ui_key_names);index++)
		if(!strcasecmp(ui_key_names[index].name,text))break;
	if(index==sizeof(ui_key_names)/sizeof(*ui_key_names)){errno=EINVAL;return -1;}
	key->code=ui_key_names[index].code;
	for(index=0;ui_key_names[index].code!=key->code;index++);
	key->name=ui_key_names[index].name;
	return 0;
}

static void shortcut_free(ui_shortcut_key *key)
{
	script_callback_unref(key->callback);
	free(key->text);free(key);
}

static void ui_shortcuts_clear(aux_lv_script_ui *ui)
{
	while(ui->shortcuts){
		ui_shortcut_key *key=ui->shortcuts;
		ui->shortcuts=key->next;
		shortcut_free(key);
	}
	ui->shortcut_count=0;
}

static int ui_shortcut(struct script *script,script_value *args,size_t count,
	script_value *result)
{
	aux_lv_script_ui *ui=script_app_data(script);
	ui_shortcut_key *key,**link;
	const char *text;
	(void)count;(void)result;
	if(!ui||ui->closed||!ui->doc){errno=ENOENT;return -1;}
	if(!(text=value_string(args,NULL)))return -1;
	if(strlen(text)>=UI_CALLBACK_NAME_MAX){errno=EINVAL;return -1;}
	if(!(key=calloc(1,sizeof(*key))))return -1;
	if(shortcut_parse(text,key)<0||!(key->text=strdup(text))){free(key);return -1;}
	for(link=&ui->shortcuts;*link;link=&(*link)->next)
		if((*link)->code==key->code&&(*link)->modifiers==key->modifiers)break;
	if(!*link&&ui->shortcut_count>=UI_SHORTCUT_MAX){
		free(key->text);free(key);errno=E2BIG;return -1;
	}
	key->callback=args[1].callback;script_callback_ref(key->callback);
	if(*link){
		ui_shortcut_key *old=*link;
		key->next=old->next;*link=key;
		shortcut_free(old);
	}else{
		*link=key;ui->shortcut_count++;
	}
	return 0;
}

/* Keys that edit text stay with the focused field. */
static bool shortcut_edits(uint16_t code,uint8_t modifiers)
{
	lv_group_t *group=lv_group_get_default();
	lv_obj_t *focused=group?lv_group_get_focused(group):NULL;
	if(!focused||!lv_obj_check_type(focused,&lv_textarea_class))return false;
	if(modifiers&(UI_MOD_ALT|UI_MOD_META))return false;
	if(modifiers&UI_MOD_CTRL)
		return !(modifiers&UI_MOD_SHIFT)&&
			(code==KEY_A||code==KEY_C||code==KEY_V||code==KEY_X);
	return code!=KEY_ESC&&(code<KEY_F1||code>KEY_F10)&&code!=KEY_F11&&code!=KEY_F12;
}

static uint8_t ui_modifier(uint32_t code)
{
	switch(code){
	case KEY_LEFTCTRL:return UI_MOD_LEFT_CTRL;
	case KEY_RIGHTCTRL:return UI_MOD_RIGHT_CTRL;
	case KEY_LEFTALT:return UI_MOD_LEFT_ALT;
	case KEY_RIGHTALT:return UI_MOD_RIGHT_ALT;
	case KEY_LEFTSHIFT:return UI_MOD_LEFT_SHIFT;
	case KEY_RIGHTSHIFT:return UI_MOD_RIGHT_SHIFT;
	case KEY_LEFTMETA:return UI_MOD_LEFT_META;
	case KEY_RIGHTMETA:return UI_MOD_RIGHT_META;
	default:return 0;
	}
}

/* What a key is called in events: as in a browser, but letters are lower-case. */
static const char *key_event_name(uint32_t code,char text[2])
{
	static const struct {uint16_t code;const char *name;} names[]={
		{KEY_ENTER,"Enter"},{KEY_KPENTER,"Enter"},{KEY_ESC,"Escape"},
		{KEY_BACKSPACE,"Backspace"},{KEY_TAB,"Tab"},{KEY_SPACE,"Space"},
		{KEY_DELETE,"Delete"},{KEY_INSERT,"Insert"},{KEY_HOME,"Home"},{KEY_END,"End"},
		{KEY_PAGEUP,"PageUp"},{KEY_PAGEDOWN,"PageDown"},{KEY_UP,"ArrowUp"},
		{KEY_DOWN,"ArrowDown"},{KEY_LEFT,"ArrowLeft"},{KEY_RIGHT,"ArrowRight"},
		{KEY_F1,"F1"},{KEY_F2,"F2"},{KEY_F3,"F3"},{KEY_F4,"F4"},{KEY_F5,"F5"},{KEY_F6,"F6"},
		{KEY_F7,"F7"},{KEY_F8,"F8"},{KEY_F9,"F9"},{KEY_F10,"F10"},{KEY_F11,"F11"},{KEY_F12,"F12"},
		{KEY_MENU,"ContextMenu"},{KEY_COMPOSE,"ContextMenu"},{KEY_CAPSLOCK,"CapsLock"},
		{KEY_VOLUMEUP,"AudioVolumeUp"},{KEY_VOLUMEDOWN,"AudioVolumeDown"},
		{KEY_LEFTCTRL,"Control"},{KEY_RIGHTCTRL,"Control"},{KEY_LEFTALT,"Alt"},{KEY_RIGHTALT,"Alt"},
		{KEY_LEFTSHIFT,"Shift"},{KEY_RIGHTSHIFT,"Shift"},{KEY_LEFTMETA,"Meta"},{KEY_RIGHTMETA,"Meta"},
	};
	for(size_t index=0;index<sizeof(names)/sizeof(*names);index++)
		if(names[index].code==code)return names[index].name;
	text[0]=(char)aux_lv_key_text(code,false,false);text[1]=0;
	return text;
}

static ipcbus_value *key_payload(
	const char *code,const char *key,uint32_t keycode,int32_t value,uint8_t modifiers
){
	ipcbus_value *payload=ipcbus_value_map();
	if(!payload||
	   script_tree_set(payload,"code",ipcbus_value_string(code))<0||
	   script_tree_set(payload,"key",ipcbus_value_string(key))<0||
	   script_tree_set(payload,"keycode",ipcbus_value_int(keycode))<0||
	   script_tree_set(payload,"value",ipcbus_value_int(value))<0||
	   script_tree_set(payload,"repeat",ipcbus_value_bool(value==2))<0||
	   script_tree_set(payload,"ctrl",ipcbus_value_bool(modifiers&UI_MOD_CTRL))<0||
	   script_tree_set(payload,"alt",ipcbus_value_bool(modifiers&UI_MOD_ALT))<0||
	   script_tree_set(payload,"shift",ipcbus_value_bool(modifiers&UI_MOD_SHIFT))<0||
	   script_tree_set(payload,"meta",ipcbus_value_bool(modifiers&UI_MOD_META))<0){
		script_tree_free(payload);return NULL;
	}
	return payload;
}

static void shortcut_queue(
	aux_lv_script_ui *ui,const ui_shortcut_key *key,uint32_t code,uint8_t modifiers
){
	char text[2];
	ipcbus_value *payload=key_payload(
		key->name,key_event_name(key->code,text),code,1,modifiers);
	if(!payload)return;
	if(script_tree_set(payload,"shortcut",ipcbus_value_string(key->text))<0){
		script_tree_free(payload);return;
	}
	(void)event_queue_callback(ui,key->callback,payload);
}

static uint8_t key_modifiers(const aux_lv_script_ui *ui)
{
	uint8_t modifiers=0;
	if(ui->modifiers&UI_MOD_CTRL)modifiers|=UI_MOD_CTRL;
	if(ui->modifiers&UI_MOD_ALT)modifiers|=UI_MOD_ALT;
	if(ui->modifiers&UI_MOD_SHIFT)modifiers|=UI_MOD_SHIFT;
	if(ui->modifiers&UI_MOD_META)modifiers|=UI_MOD_META;
	return modifiers;
}

static void key_queue(ui_input_binding *binding,uint32_t code,int32_t value,uint8_t modifiers)
{
	aux_lv_script_ui *ui=binding->ui;
	char name[2],text[2]={0};
	const char *label=key_event_name(code,name);
	ipcbus_value *payload;
	if(!(modifiers&(UI_MOD_CTRL|UI_MOD_ALT|UI_MOD_META)))
		text[0]=(char)aux_lv_key_text(code,(modifiers&UI_MOD_SHIFT)!=0,(ui->locks&WINDOW_LOCK_CAPS)!=0);
	if(!(payload=key_payload(label,text[0]?text:label,code,value,modifiers)))return;
	if(script_tree_set(payload,"text",ipcbus_value_string(text))<0)goto fail;
	if(ui->key_event){
		const struct window_event *event=ui->key_event;
		if(script_tree_set(payload,"synthetic",ipcbus_value_bool(event->flags&WINDOW_EVENT_SYNTHETIC))<0||
		   ((event->flags&WINDOW_EVENT_HAS_SOURCE)&&
			script_tree_set(payload,"source",input_source(&event->input))<0))goto fail;
	}
	(void)event_queue_callback(ui,binding->callback,payload);
	return;
fail:
	script_tree_free(payload);
}

/* The focused widget and what holds it get the key; the view's root gets every key. */
static bool keys_deliver(aux_lv_script_ui *ui,uint32_t code,int32_t value,uint8_t modifiers)
{
	lv_group_t *group=lv_group_get_default();
	lv_obj_t *focused=group?lv_group_get_focused(group):NULL,*root=aux_lv_xml_root(ui->doc);
	bool consumed=false;
	for(ui_input_binding *binding=ui->inputs;binding;binding=binding->next){
		unsigned held;
		if(binding->kind!=UI_INPUT_KEYS)continue;
		for(held=0;held<binding->held_count&&binding->held[held]!=code;held++);
		if(!value){
			if(held==binding->held_count)continue;
			binding->held[held]=binding->held[--binding->held_count];
		}else{
			/* A dialog or sheet keeps its keys from the view below it. */
			if(ui->overlays||(binding->object!=root&&!input_within(focused,binding->object)))continue;
			if(held==binding->held_count){
				if(value!=1||held>=UI_KEY_HELD_MAX)continue;
				binding->held[binding->held_count++]=(uint16_t)code;
			}
		}
		if(value!=2||ui->pending<UI_EVENT_MAX)key_queue(binding,code,value,modifiers);
		if(binding->capture)consumed=true;
	}
	return consumed;
}

bool aux_lv_script_ui_modal(const aux_lv_script_ui *ui)
{
	return ui&&ui->overlays;
}

/* The widgets of the view share the sheet's window, but get no key while it is open. */
static bool ui_sheet_key(aux_lv_script_ui *ui,lv_obj_t *sheet,uint32_t code,int32_t value)
{
	if(code==KEY_ESC||code==KEY_BACK){
		if(value==1){aux_m3_sheet_close(sheet);ui->redraw=true;}
		return true;
	}
	if(!ui_sheet_focused(sheet)){
		ui_sheet_focus(sheet);ui->redraw=true;
		return true;
	}
	/* The key that opened the sheet, still held, chooses nothing in it. */
	return value==2&&(code==KEY_ENTER||code==KEY_KPENTER||code==KEY_SPACE);
}

bool aux_lv_script_ui_key(aux_lv_script_ui *ui,uint32_t code,int32_t value)
{
	uint8_t bit=ui_modifier(code),modifiers;
	uint32_t match=code;
	if(!ui||ui->closed||!ui->doc)return false;
	if(bit){
		if(value)ui->modifiers|=bit;
		else ui->modifiers&=(uint8_t)~bit;
		(void)keys_deliver(ui,code,value,key_modifiers(ui));
		return false;
	}
	if(value&&ui->overlays&&ui->overlays->sheet)
		return ui_sheet_key(ui,ui->overlays->sheet,code,value);
	modifiers=key_modifiers(ui);
	if(code==KEY_KPENTER)match=KEY_ENTER;
	else if(code==KEY_KPPLUS)match=KEY_EQUAL;
	else if(code==KEY_KPMINUS)match=KEY_MINUS;
	/* A dialog or sheet keeps its keys from the view below it. */
	for(ui_shortcut_key *key=value&&!ui->overlays?ui->shortcuts:NULL;key;key=key->next){
		/* Plus is a shifted key on most layouts. */
		if(key->code!=match||(key->modifiers!=modifiers&&
		   (match!=KEY_EQUAL||key->modifiers!=(modifiers&~UI_MOD_SHIFT))))continue;
		if(shortcut_edits(key->code,modifiers))break;
		if(value==1)shortcut_queue(ui,key,code,modifiers);
		return true;
	}
	return keys_deliver(ui,code,value,modifiers);
}

bool aux_lv_script_ui_input(aux_lv_script_ui *ui,const struct window_event *event)
{
	bool consumed;
	if(!ui||!event)return false;
	if(event->type!=WINDOW_EVENT_KEYBOARD_KEY)return ui_touch(ui,event);
	if(event->input.input_type!=EV_KEY)return false;
	ui->locks=event->input.locks;
	ui->key_event=event;
	consumed=aux_lv_script_ui_key(ui,event->input.input_code,event->input.input_value);
	ui->key_event=NULL;
	return consumed;
}

void aux_lv_script_ui_keys_reset(aux_lv_script_ui *ui)
{
	if(!ui)return;
	ui->modifiers=0;
	for(ui_input_binding *binding=ui->inputs;binding;binding=binding->next)
		while(binding->held_count)key_queue(binding,binding->held[--binding->held_count],0,0);
}

/* A character index of the text as its byte offset. */
static size_t text_offset(const char *text,uint32_t index)
{
	size_t offset=0;
	while(index&&text[offset]){
		offset++;
		while(((unsigned char)text[offset]&0xc0U)==0x80U)offset++;
		index--;
	}
	return offset;
}

/* The cursor and selection of a text field, in characters. */
static int ui_selection(struct script *script,script_value *args,size_t count,
	script_value *result)
{
	aux_lv_script_ui *ui=script_app_data(script);
	lv_obj_t *object,*label;
	const char *text;
	uint32_t start,end,length=0;
	size_t from,to;
	if(handle_control(args,&object)<0)return -1;
	if(!lv_obj_check_type(object,&lv_textarea_class)){errno=ENOTSUP;return -1;}
	label=lv_textarea_get_label(object);
	text=lv_textarea_get_text(object);
	for(const char *at=text;*at;at++)if(((unsigned char)*at&0xc0U)!=0x80U)length++;
	if(count>1&&args[1].value&&ipcbus_value_type(args[1].value)!=IPCBUS_TYPE_NULL){
		int64_t first=map_int(args[1].value,"start",-1),last=map_int(args[1].value,"end",first);
		if(first<0||last<first){errno=EINVAL;return -1;}
		start=first>length?length:(uint32_t)first;end=last>length?length:(uint32_t)last;
		lv_textarea_set_cursor_pos(object,(int32_t)end);
		if(start==end)lv_textarea_clear_selection(object);
		else{
			lv_textarea_set_text_selection(object,true);
			lv_label_set_text_selection_start(label,start);
			lv_label_set_text_selection_end(label,end);
		}
		ui->redraw=true;
	}else{
		start=lv_label_get_text_selection_start(label);end=lv_label_get_text_selection_end(label);
		if(start==LV_LABEL_TEXT_SELECTION_OFF||end==LV_LABEL_TEXT_SELECTION_OFF||start==end)
			start=end=lv_textarea_get_cursor_pos(object);
		if(start>end){uint32_t swap=start;start=end;end=swap;}
		if(end>length)end=length;
		if(start>end)start=end;
	}
	from=text_offset(text,start);to=text_offset(text,end);
	if(!(result->value=ipcbus_value_map())||
	   script_tree_set(result->value,"start",ipcbus_value_int(start))<0||
	   script_tree_set(result->value,"end",ipcbus_value_int(end))<0||
	   script_tree_set(result->value,"cursor",
		ipcbus_value_int(lv_textarea_get_cursor_pos(object)))<0||
	   script_tree_set(result->value,"text",ipcbus_value_stringn(text+from,to-from))<0){
		script_tree_free(result->value);result->value=NULL;return -1;
	}
	return 0;
}

void aux_lv_script_ui_set_wake(
	aux_lv_script_ui *ui,aux_lv_script_ui_wake_fn wake,void *opaque
)
{
	if(!ui)return;
	ui->wake=wake;ui->wake_opaque=opaque;
}

static int ui_menu(struct script *script,script_value *args,size_t count,
	script_value *result)
{
	ipcbus_value *options;
	script_value converted[2];
	int rc;
	(void)count;
	if(ipcbus_value_type(args[0].value)!=IPCBUS_TYPE_ARRAY){errno=EINVAL;return -1;}
	options=ipcbus_value_map();
	if(!options||script_tree_set(options,"items",script_tree_clone(args[0].value))<0){script_tree_free(options);return -1;}
	converted[0]=(script_value){.value=options};converted[1]=(script_value){.callback=args[1].callback};
	rc=ui_sheet(script,converted,2,result);
	script_tree_free(options);
	return rc;
}

/* The pixels an image widget shows; they live as long as it shows them. */
typedef struct ui_picture {
	lv_image_dsc_t source;
	gui_image image;
} ui_picture;

static void picture_free(ui_picture *picture)
{
	lv_image_cache_drop(&picture->source);
	gui_image_destroy(&picture->image);
	free(picture);
}

static void picture_deleted(lv_event_t *event)
{
	if(lv_event_get_target(event)==lv_event_get_current_target(event))
		picture_free(lv_event_get_user_data(event));
}

static ui_picture *picture_of(lv_obj_t *object)
{
	for(uint32_t i=0;i<lv_obj_get_event_count(object);i++){
		lv_event_dsc_t *dsc=lv_obj_get_event_dsc(object,i);
		if(lv_event_dsc_get_cb(dsc)==picture_deleted)return lv_event_dsc_get_user_data(dsc);
	}
	return NULL;
}

/* A package drawing has no size of its own; it is made for the widget's. */
static uint32_t picture_side(lv_obj_t *object)
{
	int32_t width,height;
	lv_obj_update_layout(object);
	width=lv_obj_get_content_width(object);height=lv_obj_get_content_height(object);
	if(height>width)width=height;
	return width>0?(uint32_t)width:(uint32_t)aux_m3_dp(48);
}

static ui_picture *picture_decode(
	lv_obj_t *object,const char *path,const void *data,size_t length
){
	const char *dot=path?strrchr(path,'.'):NULL;
	bool drawing=dot?!strcasecmp(dot,".svg"):!gui_image_raster_supported(data,length);
	ui_picture *picture=calloc(1,sizeof(*picture));
	if(!picture)return NULL;
	if(gui_image_decode(data,length,drawing?"svg":NULL,
		drawing?picture_side(object):0,&picture->image)<0){
		int error=errno?errno:EINVAL;
		free(picture);errno=error;return NULL;
	}
	picture->source=(lv_image_dsc_t){
		.header={
			.magic=LV_IMAGE_HEADER_MAGIC,.cf=LV_COLOR_FORMAT_ARGB8888,
			.w=picture->image.width,.h=picture->image.height,
			.stride=(uint32_t)picture->image.stride,
		},
		.data_size=(uint32_t)picture->image.size,
		.data=(const uint8_t*)picture->image.pixels,
	};
	return picture;
}

static int ui_image(struct script *script,script_value *args,size_t count,
	script_value *result)
{
	aux_lv_script_ui *ui=script_app_data(script);
	lv_obj_t *object;
	ui_picture *old,*picture=NULL;
	const char *text=NULL;
	const void *data;
	void *file=NULL;
	size_t length;
	(void)count;(void)result;
	if(!ui||handle_object(args,&object)<0)return -1;
	if(!lv_obj_check_type(object,&lv_image_class)){errno=ENOTSUP;return -1;}
	if((data=ipcbus_value_as_blob(args[1].value,&length))){
		if(length>UI_IMAGE_SOURCE_MAX){errno=E2BIG;return -1;}
		if(!(picture=picture_decode(object,NULL,data,length)))return -1;
	}else{
		if(!(text=value_string(args+1,NULL)))return -1;
		if(text[0]=='/'){
			if(!ui->read){errno=ENOTSUP;return -1;}
			if(ui->read(ui->read_opaque,text,UI_IMAGE_SOURCE_MAX,&file,&length)<0)return -1;
			picture=picture_decode(object,text,file,length);
			free(file);
			if(!picture)return -1;
		}else if(text[0]&&(unsigned char)text[0]<0x80U){
			/* LVGL would take plain text for a file outside the package. */
			errno=EINVAL;return -1;
		}
	}
	old=picture_of(object);
	if(picture&&!lv_obj_add_event_cb(object,picture_deleted,LV_EVENT_DELETE,picture)){
		picture_free(picture);errno=ENOMEM;return -1;
	}
	lv_image_set_src(object,picture?(const void*)&picture->source:text[0]?text:NULL);
	if(old){
		(void)lv_obj_remove_event_cb_with_user_data(object,picture_deleted,old);
		picture_free(old);
	}
	ui->redraw=true;
	return 0;
}

void aux_lv_script_ui_set_reader(
	aux_lv_script_ui *ui,aux_lv_script_ui_read_fn read,void *opaque
)
{
	if(!ui)return;
	ui->read=read;ui->read_opaque=opaque;
}

static int ui_canvas(struct script *script,script_value *args,size_t count,
	script_value *result)
{
	aux_lv_script_ui *ui=script_app_data(script);
	lv_obj_t *object;
	(void)count;
	if(!ui||handle_object(args,&object)<0)return -1;
	if(!lv_obj_check_type(object,&lv_canvas_class)){errno=ENOTSUP;return -1;}
	script_object_ref(args[0].object);result->object=args[0].object;return 0;
}

static gui_accessibility_role ui_role(const char *text)
{
	static const struct {const char *name;gui_accessibility_role role;} roles[]={
		{"application",GUI_ACCESSIBILITY_ROLE_APPLICATION},{"window",GUI_ACCESSIBILITY_ROLE_WINDOW},
		{"group",GUI_ACCESSIBILITY_ROLE_GROUP},{"label",GUI_ACCESSIBILITY_ROLE_LABEL},
		{"button",GUI_ACCESSIBILITY_ROLE_BUTTON},{"checkbox",GUI_ACCESSIBILITY_ROLE_CHECKBOX},
		{"slider",GUI_ACCESSIBILITY_ROLE_SLIDER},{"progress",GUI_ACCESSIBILITY_ROLE_PROGRESS},
		{"text_field",GUI_ACCESSIBILITY_ROLE_TEXT_FIELD},{"list",GUI_ACCESSIBILITY_ROLE_LIST},
		{"list_item",GUI_ACCESSIBILITY_ROLE_LIST_ITEM},{"menu",GUI_ACCESSIBILITY_ROLE_MENU},
		{"menu_item",GUI_ACCESSIBILITY_ROLE_MENU_ITEM},{"dialog",GUI_ACCESSIBILITY_ROLE_DIALOG},
		{"terminal",GUI_ACCESSIBILITY_ROLE_TERMINAL},{"image",GUI_ACCESSIBILITY_ROLE_IMAGE},
		{"textbox",GUI_ACCESSIBILITY_ROLE_TEXT_FIELD},{"text-field",GUI_ACCESSIBILITY_ROLE_TEXT_FIELD},
		{"searchbox",GUI_ACCESSIBILITY_ROLE_TEXT_FIELD},
		{"listitem",GUI_ACCESSIBILITY_ROLE_LIST_ITEM},{"list-item",GUI_ACCESSIBILITY_ROLE_LIST_ITEM},
		{"menuitem",GUI_ACCESSIBILITY_ROLE_MENU_ITEM},{"menu-item",GUI_ACCESSIBILITY_ROLE_MENU_ITEM},
		{"status",GUI_ACCESSIBILITY_ROLE_LABEL},{"text",GUI_ACCESSIBILITY_ROLE_LABEL},
		{"heading",GUI_ACCESSIBILITY_ROLE_LABEL},{"canvas",GUI_ACCESSIBILITY_ROLE_IMAGE},
		{"img",GUI_ACCESSIBILITY_ROLE_IMAGE},{"progressbar",GUI_ACCESSIBILITY_ROLE_PROGRESS},
		{"switch",GUI_ACCESSIBILITY_ROLE_CHECKBOX},{"radio",GUI_ACCESSIBILITY_ROLE_CHECKBOX},
		{"region",GUI_ACCESSIBILITY_ROLE_GROUP},
	};
	for(size_t i=0;i<sizeof(roles)/sizeof(*roles);i++)if(!strcmp(text,roles[i].name))return roles[i].role;
	return GUI_ACCESSIBILITY_ROLE_COUNT;
}

static int ui_a11y(struct script *script,script_value *args,size_t count,
	script_value *result)
{
	aux_lv_script_ui *ui=script_app_data(script);
	lv_obj_t *object,*control;
	const ipcbus_value *options=args[1].value;
	const char *label,*role,*state;
	gui_accessibility_role parsed;
	(void)count;(void)result;
	if(!ui||ipcbus_value_type(options)!=IPCBUS_TYPE_MAP){errno=EINVAL;return -1;}
	if(handle_object(args,&object)<0||handle_control(args,&control)<0)return -1;
	/* A reader stops at the input of a text field, but a bar is not its button. */
	if(lv_obj_check_type(control,&lv_textarea_class))object=control;
	label=map_string(options,"label");role=map_string(options,"role");
	if((state=map_string(options,"state"))){
		/* Readers are told the state the widget is in, so this sets that one. */
		if(!strcmp(state,"enabled"))lv_obj_remove_state(object,LV_STATE_DISABLED);
		else if(!strcmp(state,"disabled"))lv_obj_add_state(object,LV_STATE_DISABLED);
		else if(!strcmp(state,"checked"))lv_obj_add_state(object,LV_STATE_CHECKED);
		else if(!strcmp(state,"unchecked"))lv_obj_remove_state(object,LV_STATE_CHECKED);
		else (void)aux_log(AUX_LOG_DEBUG,"script-ui","unknown accessible state %s",state);
	}
	if(label&&aux_lv_set_accessible_name(object,label)<0)return -1;
	if(!role)return 0;
	/* A role this version does not know leaves the widget its own. */
	if((parsed=ui_role(role))==GUI_ACCESSIBILITY_ROLE_COUNT){
		(void)aux_log(AUX_LOG_DEBUG,"script-ui","unknown accessible role %s",role);
		return 0;
	}
	return aux_lv_set_accessible_role(object,parsed);
}

static ipcbus_value*event_payload(ui_event*event){
	if(event->payload){
		ipcbus_value *payload=event->payload;
		event->payload=NULL;
		if(event->list&&(
		   script_tree_set(payload,"index",ipcbus_value_int((int64_t)event->row))<0||
		   (event->key&&script_tree_set(payload,"key",script_tree_clone(event->key))<0))){
			script_tree_free(payload);return NULL;
		}
		return payload;
	}
	ipcbus_value*payload=ipcbus_value_map();
	if(!payload)return NULL;
	if(script_tree_set(payload,"trigger",ipcbus_value_string(event->trigger))<0||
	   script_tree_set(payload,"target",ipcbus_value_string(event->target))<0||
	   script_tree_set(payload,"user_data",event->user_data?
		ipcbus_value_string(event->user_data):ipcbus_value_null())<0||
	   (event->row!=SIZE_MAX&&
		script_tree_set(payload,"row",ipcbus_value_int((int64_t)event->row))<0)||
	   (event->key&&script_tree_set(payload,"key",script_tree_clone(event->key))<0)){
		script_tree_free(payload);
		return NULL;
	}
	return payload;
}

static void ui_nav_page_free(ui_nav_page *page)
{
	if(!page)return;
	free(page->id);
	script_tree_free(page->params);
	memset(page,0,sizeof(*page));
}

static void ui_nav_clear(aux_lv_script_ui *ui)
{
	if(!ui)return;
	while(ui->nav_depth)ui_nav_page_free(&ui->nav_pages[--ui->nav_depth]);
	script_callback_unref(ui->nav_leave);ui->nav_leave=NULL;
	script_callback_unref(ui->nav_resume);ui->nav_resume=NULL;
}

static int ui_nav_event(
	aux_lv_script_ui *ui,script_callback *callback,const ui_nav_page *page,
	const char *event
){
	ipcbus_value *payload;
	if(!callback)return 0;
	if(!(payload=ipcbus_value_map())||
	   script_tree_set(payload,"event",ipcbus_value_string(event))<0||
	   script_tree_set(payload,"view",ipcbus_value_string(page->id))<0||
	   script_tree_set(payload,"params",page->params?
		script_tree_clone(page->params):ipcbus_value_null())<0){
		script_tree_free(payload);return -1;
	}
	return event_queue_callback(ui,callback,payload);
}

static int ui_nav_ensure_root(aux_lv_script_ui *ui)
{
	lv_obj_t *root;
	if(ui->nav_depth)return 0;
	if(!(root=aux_lv_xml_root(ui->doc))){errno=ENOENT;return -1;}
	ui->nav_pages[0]=(ui_nav_page){
		.id=strdup("root"),.object=root,.params=ipcbus_value_null()};
	if(!ui->nav_pages[0].id||!ui->nav_pages[0].params){
		ui_nav_page_free(ui->nav_pages);return -1;
	}
	ui->nav_depth=1;
	return 0;
}

/* A page is a named widget of the view, shown in the place of its root. */
static lv_obj_t *ui_nav_find_view(aux_lv_script_ui *ui,const char *view)
{
	lv_obj_t *root=aux_lv_xml_root(ui->doc);
	lv_obj_t *parent=root?lv_obj_get_parent(root):NULL;
	lv_obj_t *object=aux_lv_xml_find(ui->doc,view);
	if(!object&&!strcmp(view,"root"))object=root;
	if(!object||!parent){errno=ENOENT;return NULL;}
	if(object!=root&&lv_obj_get_parent(object)!=parent)
		lv_obj_set_parent(object,parent);
	return object;
}

/* The script may have removed the page meanwhile. */
static void ui_nav_show(aux_lv_script_ui *ui,const ui_nav_page *page,bool visible)
{
	if(!aux_lv_xml_contains(ui->doc,page->object))return;
	if(visible)lv_obj_remove_flag(page->object,LV_OBJ_FLAG_HIDDEN);
	else lv_obj_add_flag(page->object,LV_OBJ_FLAG_HIDDEN);
}

static int ui_nav_params(script_value *value,ipcbus_value **copy)
{
	*copy=NULL;
	if(!value||!value->value||ipcbus_value_type(value->value)==IPCBUS_TYPE_NULL)
		return 0;
	if(!script_serializable(value->value,0)){errno=E2BIG;return -1;}
	*copy=script_tree_clone(value->value);
	return *copy?0:-1;
}

static int ui_nav_change(
	struct script *script,script_value *args,size_t count,
	script_value *result,bool replace
){
	aux_lv_script_ui *ui=script_app_data(script);
	const char *view;
	ui_nav_page page={0},*old;
	ipcbus_value *params=NULL;
	if(!ui||ui->closed||!ui->doc){errno=ENOENT;return -1;}
	if(!(view=value_string(args,NULL))||!view[0]||strlen(view)>=AUX_LV_XML_PATH_MAX){
		errno=EINVAL;return -1;
	}
	if(ui_nav_ensure_root(ui)<0||ui_nav_params(count>1?args+1:NULL,&params)<0)return -1;
	if(!replace&&ui->nav_depth>=UI_NAV_MAX_DEPTH){script_tree_free(params);errno=E2BIG;return -1;}
	if(!(page.object=ui_nav_find_view(ui,view))){script_tree_free(params);return -1;}
	page.id=strdup(view);page.params=params;
	if(!page.id){ui_nav_page_free(&page);return -1;}
	old=&ui->nav_pages[ui->nav_depth-1];
	(void)ui_nav_event(ui,ui->nav_leave,old,"leave");
	ui_nav_show(ui,old,false);
	if(replace){ui_nav_page_free(old);*old=page;}
	else ui->nav_pages[ui->nav_depth++]=page;
	ui_nav_show(ui,&page,true);
	(void)ui_nav_event(ui,ui->nav_resume,&page,"resume");
	ui->redraw=true;
	result->value=ipcbus_value_int((int64_t)ui->nav_depth);
	return result->value?0:-1;
}

static int nav_push(struct script*s,script_value*a,size_t n,script_value*r)
{
	return ui_nav_change(s,a,n,r,false);
}

static int nav_replace(struct script*s,script_value*a,size_t n,script_value*r)
{
	return ui_nav_change(s,a,n,r,true);
}

bool aux_lv_script_ui_back(aux_lv_script_ui *ui)
{
	ui_nav_page top;
	if(!ui||ui->closed||!ui->doc||ui->nav_depth<=1)return false;
	top=ui->nav_pages[--ui->nav_depth];
	(void)ui_nav_event(ui,ui->nav_leave,&top,"leave");
	ui_nav_show(ui,&top,false);
	ui_nav_page_free(&top);
	while(ui->nav_depth>1&&!aux_lv_xml_contains(ui->doc,ui->nav_pages[ui->nav_depth-1].object))
		ui_nav_page_free(&ui->nav_pages[--ui->nav_depth]);
	ui_nav_show(ui,&ui->nav_pages[ui->nav_depth-1],true);
	(void)ui_nav_event(ui,ui->nav_resume,&ui->nav_pages[ui->nav_depth-1],"resume");
	ui->redraw=true;
	return true;
}

static int nav_pop(struct script *script,script_value *args,size_t count,
	script_value *result)
{
	aux_lv_script_ui *ui=script_app_data(script);
	(void)args;(void)count;
	if(!ui||ui->closed||!ui->doc){errno=ENOENT;return -1;}
	result->value=ipcbus_value_bool(aux_lv_script_ui_back(ui));
	return result->value?0:-1;
}

static int nav_on(struct script *script,script_value *args,size_t count,
	script_value *result)
{
	aux_lv_script_ui *ui=script_app_data(script);
	const char *event;
	script_callback **slot;
	(void)count;(void)result;
	if(!ui||ui->closed){errno=ENOENT;return -1;}
	if(!(event=value_string(args,NULL)))return -1;
	if(!strcmp(event,"leave"))slot=&ui->nav_leave;
	else if(!strcmp(event,"resume"))slot=&ui->nav_resume;
	else{errno=EINVAL;return -1;}
	script_callback_ref(args[1].callback);
	script_callback_unref(*slot);*slot=args[1].callback;
	return 0;
}

static int xml_event(
	void*opaque,const char*callback,lv_obj_t*target,
	const char*trigger,const char*user_data
){
	aux_lv_script_ui*ui=opaque;
	if(!ui||ui->closed){ errno=ENOENT;return -1; }
	return event_queue(ui,callback,target,trigger,user_data);
}

static void xml_closing(void*opaque){
	aux_lv_script_ui*ui=opaque;
	if(!ui)return;
	ui_notify_closed(ui);
	listeners_clear(ui);
	events_clear(ui);
	property_sources_stop(ui);
	property_bindings_free(ui);
	ui_nav_clear(ui);
}

static int ui_find(struct script*script,script_value*args,size_t count,script_value*result){
	aux_lv_script_ui*ui=script_app_data(script);
	const char*name;
	lv_obj_t*obj;
	ui_handle*handle;
	(void)count;
	if(!ui||ui->closed){ errno=ENOENT;return -1; }
	if(!(name=value_string(args,NULL)))return -1;
	if(!(obj=aux_lv_xml_find(ui->doc,name)))return -1;
	if(!(handle=handle_new(ui,obj,UI_HANDLE_WIDGET)))return -1;
	if(!(result->object=script_object_native(script,handle,handle_release))){
		handle_release(handle);return -1;
	}
	return 0;
}

int aux_lv_script_ui_set_property_sources(
	aux_lv_script_ui*ui,const aux_lv_script_ui_property_source*sources,size_t count
){
	ui_property_source*copy=NULL;
	if(!ui||(!sources&&count)||count>UI_PROPERTY_SOURCE_MAX){errno=EINVAL;return -1;}
	if(ui->closed){errno=ENOENT;return -1;}
	for(size_t index=0;index<ui->source_count;index++)
		if(property_source_busy(ui->sources+index)){errno=EBUSY;return -1;}
	if(count){
		if(!(copy=calloc(count,sizeof(*copy))))return -1;
		for(size_t index=0;index<count;index++){
			const aux_lv_script_ui_property_source*source=sources+index;
			if(!ui_name_valid(source->alias,AUX_LV_SCRIPT_UI_PROPERTY_ALIAS_MAX)||
			   !ui_path_valid(source->path)||
			   !ui_name_valid(source->name,AUX_LV_SCRIPT_UI_PROPERTY_NAME_MAX)||
			   (source->type!=AUX_LV_XML_SUBJECT_INT&&
			    source->type!=AUX_LV_XML_SUBJECT_STRING)){
				errno=EINVAL;goto fail;
			}
			for(size_t other=0;other<index;other++)
				if(!strcmp(copy[other].alias,source->alias)){
					errno=EEXIST;goto fail;
				}
			copy[index].ui=ui;copy[index].watch=-1;
			copy[index].type=source->type;
			copy[index].writer_uid=source->writer_uid;
			copy[index].check_writer=source->check_writer;
			copy[index].alias=strdup(source->alias);
			copy[index].path=strdup(source->path);
			copy[index].name=strdup(source->name);
			if(!copy[index].alias||!copy[index].path||!copy[index].name){
				errno=ENOMEM;goto fail;
			}
		}
	}
	property_sources_stop(ui);
	for(size_t index=0;index<ui->source_count;index++)property_source_free(ui->sources+index);
	free(ui->sources);ui->sources=copy;ui->source_count=count;
	return 0;
fail:
	if(copy){
		for(size_t index=0;index<count;index++){
			free(copy[index].alias);free(copy[index].path);free(copy[index].name);
		}
		free(copy);
	}
	return -1;
}

int aux_lv_script_ui_set_finalized_observer(
	aux_lv_script_ui*ui,aux_lv_script_ui_finalized_fn callback,void*opaque
){
	if(!ui||!ui->doc){errno=EINVAL;return -1;}
	return aux_lv_xml_set_finalized(ui->doc,callback,opaque);
}

int aux_lv_script_ui_bind_property(
	aux_lv_script_ui*ui,const char*subject,const char*alias
){
	ui_property_source*source;
	ui_property_binding*binding;
	enum aux_lv_xml_subject_type type;
	bool new_bus=false,new_watch=false;
	int saved;
	if(!ui||!subject||!alias){errno=EINVAL;return -1;}
	if(ui->closed||!ui->doc){errno=ENOENT;return -1;}
	if(!ui_name_valid(subject,AUX_LV_SCRIPT_UI_PROPERTY_ALIAS_MAX)||
	   !ui_name_valid(alias,AUX_LV_SCRIPT_UI_PROPERTY_ALIAS_MAX)){errno=EINVAL;return -1;}
	if(ui->property_binding_count>=UI_PROPERTY_BINDING_MAX){errno=E2BIG;return -1;}
	if(property_binding_find(ui,subject)){errno=EEXIST;return -1;}
	if(!(source=property_source_find(ui,alias))){errno=EACCES;return -1;}
	if(aux_lv_xml_subject_get_type(ui->doc,subject,&type)<0)return -1;
	if(type!=source->type){errno=EINVAL;return -1;}
	if(!(binding=calloc(1,sizeof(*binding))))return -1;
	if(!(binding->subject=strdup(subject))){free(binding);return -1;}
	binding->source=source;
	if(aux_lv_xml_subject_attach(ui->doc,subject)<0)goto fail;
	if(ui->property_bus<0){
		ui->property_bus=ipcbus_create_ex(IPCBUS_CLOEXEC,UI_PROPERTY_POOL_SIZE);
		if(ui->property_bus<0)goto detach;
		ipcbus_set_timeout(ui->property_bus,0);
		new_bus=true;
	}
	if(source->watch<0){
		if(property_watch(source)<0)goto detach;
		new_watch=true;
	}
	binding->next=ui->property_bindings;
	ui->property_bindings=binding;
	ui->property_binding_count++;
	source->binding_count++;
	return 0;
detach:
	saved=errno;
	(void)aux_lv_xml_subject_detach(ui->doc,subject);
	if(new_watch&&source->watch>=0){
		(void)ipcbus_close(source->watch);source->watch=-1;
	}
	if(new_bus&&ui->property_bus>=0){
		(void)ipcbus_destroy(ui->property_bus);ui->property_bus=-1;
	}
	errno=saved;
fail:
	free(binding->subject);free(binding);return -1;
}

int aux_lv_script_ui_unbind_property(
	aux_lv_script_ui*ui,const char*subject
){
	ui_property_binding**link;
	ui_property_binding*binding;
	int saved;
	if(!ui||!subject){errno=EINVAL;return -1;}
	if(ui->closed||!ui->doc){errno=ENOENT;return -1;}
	if(ui->dispatching){errno=EBUSY;return -1;}
	for(link=&ui->property_bindings;*link;link=&(*link)->next)
		if(!strcmp((*link)->subject,subject))break;
	if(!*link){errno=ENOENT;return -1;}
	binding=*link;
	if(aux_lv_xml_subject_detach(ui->doc,subject)<0){
		saved=errno;
		if(saved!=ENOENT){errno=saved;return -1;}
	}
	*link=binding->next;
	if(ui->property_binding_count)ui->property_binding_count--;
	if(binding->source&&binding->source->binding_count)
		binding->source->binding_count--;
	{
		ui_property_source*source=binding->source;
		binding->source=NULL;
		free(binding->subject);free(binding);
		property_source_maybe_stop(ui,source);
	}
	return 0;
}

static int ui_bind_property(struct script*script,script_value*args,
	size_t count,script_value*result){
	aux_lv_script_ui*ui=script_app_data(script);
	const char*subject,*alias;
	(void)count;(void)result;
	if(!ui||ui->closed){errno=ENOENT;return -1;}
	if(!(subject=value_string(args,NULL))||!(alias=value_string(args+1,NULL)))return -1;
	return aux_lv_script_ui_bind_property(ui,subject,alias);
}

static lv_obj_t *ui_find_text_label(lv_obj_t *obj)
{
	lv_obj_t *lbl = aux_m3_button_label(obj);
	uint32_t cnt;

	if (lbl)
		return lbl;
	cnt = obj ? lv_obj_get_child_count(obj) : 0;
	for (uint32_t i = 0; i < cnt; i++) {
		lv_obj_t *child = lv_obj_get_child(obj, i);

		if (!child)
			continue;
		if (lv_obj_check_type(child, &lv_label_class))
			return child;
		if (lv_obj_get_child_count(child) > 0) {
			lv_obj_t *sub = lv_obj_get_child(child, 0);

			if (sub && lv_obj_check_type(sub, &lv_label_class))
				return sub;
		}
	}
	return NULL;
}

static int ui_text(struct script*script,script_value*args,size_t count,script_value*result){
	aux_lv_script_ui*ui=script_app_data(script);
	lv_obj_t *obj, *inner;
	const char*text=NULL;
	if(handle_object(args,&obj)<0)return -1;
	if(count==2&&!(text=value_string(args+1,NULL)))return -1;
	if(count==2&&aux_lv_xml_object_display_attached(ui->doc,obj)){
		errno=EACCES;return -1;
	}
	if((inner=aux_lv_xml_label(ui->doc,obj)))obj=inner;
	else if(handle_control(args,&obj)<0)return -1;
	if(count==2){
		if (lv_obj_check_type(obj, &lv_label_class)) {
			const char *cur = lv_label_get_text(obj);

			if (!cur || strcmp(cur, text)) {
				lv_label_set_text(obj, text);
				ui->redraw = true;
			}
		} else if (lv_obj_check_type(obj, &lv_checkbox_class)) {
			const char *cur = lv_checkbox_get_text(obj);

			if (!cur || strcmp(cur, text)) {
				lv_checkbox_set_text(obj, text);
				ui->redraw = true;
			}
		} else if (lv_obj_check_type(obj, &lv_textarea_class)) {
			const char *cur = lv_textarea_get_text(obj);

			if (!cur || strcmp(cur, text)) {
				lv_textarea_set_text(obj, text);
				ui->redraw = true;
			}
		} else {
			inner = ui_find_text_label(obj);
			if (inner) {
				const char *cur = lv_label_get_text(inner);

				if (!cur || strcmp(cur, text)) {
					lv_label_set_text(inner, text);
					ui->redraw = true;
				}
			} else {
				errno = ENOTSUP;
				return -1;
			}
		}
	}
	if (lv_obj_check_type(obj, &lv_label_class)) {
		text = lv_label_get_text(obj);
	} else if (lv_obj_check_type(obj, &lv_checkbox_class)) {
		text = lv_checkbox_get_text(obj);
	} else if (lv_obj_check_type(obj, &lv_textarea_class)) {
		text = lv_textarea_get_text(obj);
	} else {
		inner = ui_find_text_label(obj);
		if (inner)
			text = lv_label_get_text(inner);
		else {
			errno = ENOTSUP;
			return -1;
		}
	}
	result->value=ipcbus_value_string(text?text:"");
	return result->value?0:-1;
}

static int ui_value(struct script*script,script_value*args,size_t count,script_value*result){
	aux_lv_script_ui*ui=script_app_data(script);
	lv_obj_t*obj;
	int32_t number = 0;
	if(handle_object(args,&obj)<0)return -1;
	if(count==2&&value_int(args+1,&number)<0)return -1;
	if (lv_obj_check_type(obj, &lv_slider_class)) {
		if (count == 2 && lv_slider_get_value(obj) != number) {
			lv_slider_set_value(obj, number, LV_ANIM_OFF);
			ui->redraw = true;
		}
		number = lv_slider_get_value(obj);
	} else if (lv_obj_check_type(obj, &lv_bar_class)) {
		if (count == 2 && lv_bar_get_value(obj) != number) {
			lv_bar_set_value(obj, number, LV_ANIM_OFF);
			ui->redraw = true;
		}
		number = lv_bar_get_value(obj);
	} else if (lv_obj_check_type(obj, &lv_arc_class)) {
		if (count == 2 && lv_arc_get_value(obj) != number) {
			lv_arc_set_value(obj, number);
			ui->redraw = true;
		}
		number = lv_arc_get_value(obj);
	} else if (lv_obj_check_type(obj, &lv_dropdown_class)) {
		if (count == 2) {
			if (number < 0) {
				errno = EINVAL;
				return -1;
			}
			if (lv_dropdown_get_selected(obj) != (uint32_t)number) {
				lv_dropdown_set_selected(obj, (uint32_t)number);
				ui->redraw = true;
			}
		}
		number = (int32_t)lv_dropdown_get_selected(obj);
	} else if (lv_obj_check_type(obj, &lv_roller_class)) {
		if (count == 2) {
			if (number < 0) {
				errno = EINVAL;
				return -1;
			}
			lv_roller_set_selected(obj, (uint32_t)number,
					       LV_ANIM_OFF);
			ui->redraw = true;
		}
		number = (int32_t)lv_roller_get_selected(obj);
	}else{ errno=ENOTSUP;return -1; }
	result->value=ipcbus_value_int(number);
	return result->value?0:-1;
}

static int ui_checked(struct script*script,script_value*args,size_t count,script_value*result){
	aux_lv_script_ui*ui=script_app_data(script);
	lv_obj_t*obj;
	bool checked;
	if(handle_control(args,&obj)<0)return -1;
	if(count==2&&value_bool(args+1,&checked)<0)return -1;
	if(count==2){
		if(checked)lv_obj_add_state(obj,LV_STATE_CHECKED);
		else lv_obj_remove_state(obj,LV_STATE_CHECKED);
		ui->redraw=true;
	}
	result->value=ipcbus_value_bool(lv_obj_has_state(obj,LV_STATE_CHECKED));
	return result->value?0:-1;
}

static int ui_visible(struct script*script,script_value*args,size_t count,script_value*result){
	aux_lv_script_ui*ui=script_app_data(script);
	lv_obj_t*obj;
	bool visible;
	if(handle_object(args,&obj)<0)return -1;
	if(count==2&&value_bool(args+1,&visible)<0)return -1;
	if(count==2){
		if(visible)lv_obj_remove_flag(obj,LV_OBJ_FLAG_HIDDEN);
		else lv_obj_add_flag(obj,LV_OBJ_FLAG_HIDDEN);
		ui->redraw=true;
	}
	result->value=ipcbus_value_bool(!lv_obj_has_flag(obj,LV_OBJ_FLAG_HIDDEN));
	return result->value?0:-1;
}

static int ui_enabled(struct script*script,script_value*args,size_t count,script_value*result){
	aux_lv_script_ui*ui=script_app_data(script);
	lv_obj_t*obj;
	bool enabled;
	if(handle_control(args,&obj)<0)return -1;
	if(count==2&&value_bool(args+1,&enabled)<0)return -1;
	if(count==2){
		if(enabled)lv_obj_remove_state(obj,LV_STATE_DISABLED);
		else lv_obj_add_state(obj,LV_STATE_DISABLED);
		ui->redraw=true;
	}
	result->value=ipcbus_value_bool(!lv_obj_has_state(obj,LV_STATE_DISABLED));
	return result->value?0:-1;
}

static int ui_class(struct script*script,script_value*args,size_t count,script_value*result){
	aux_lv_script_ui*ui=script_app_data(script);
	lv_obj_t*obj;
	const char*classes;
	if(handle_object(args,&obj)<0)return -1;
	if(count==2){
		if(!(classes=value_string(args+1,NULL)))return -1;
		if(aux_css_set_class(obj,classes)<0)return -1;
		if(ui->css&&aux_css_apply_object(ui->css,obj)<0)return -1;
		ui->redraw=true;
	}
	classes=aux_css_get_class(obj);
	result->value=ipcbus_value_string(classes?classes:"");
	return result->value?0:-1;
}

static int ui_focus(struct script*script,script_value*args,size_t count,script_value*result){
	aux_lv_script_ui*ui=script_app_data(script);
	lv_obj_t*obj;
	lv_group_t*group;
	(void)count;(void)result;
	if(handle_control(args,&obj)<0)return -1;
	if(!(group=lv_obj_get_group(obj))){ errno=ENOTSUP;return -1; }
	lv_group_focus_obj(obj);
	ui->redraw=true;
	return 0;
}

static int ui_on(struct script*script,script_value*args,size_t count,script_value*result){
	aux_lv_script_ui*ui=script_app_data(script);
	const char*name;
	size_t length;
	ui_listener*listener;
	ui_handle*handle;
	(void)count;
	if(!ui||ui->closed){ errno=ENOENT;return -1; }
	if(!(name=value_string(args,&length)))return -1;
	if(!length){ errno=EINVAL;return -1; }
	if(length>=UI_CALLBACK_NAME_MAX){ errno=E2BIG;return -1; }
	if(ui->listener_count>=UI_LISTENER_MAX){ errno=E2BIG;return -1; }
	if(listener_find(ui,name)){ errno=EEXIST;return -1; }
	if(!(listener=calloc(1,sizeof(*listener))))return -1;
	if(!(listener->name=strdup(name))){ free(listener);return -1; }
	listener->callback=args[1].callback;
	script_callback_ref(listener->callback);
	listener->next=ui->listeners;
	ui->listeners=listener;
	ui->listener_count++;
	/* The view keeps the listener until ui.off; the handle owns nothing. */
	if(!(handle=handle_new(ui,NULL,UI_HANDLE_LISTENER))){
		listener_remove(ui,listener);return -1;
	}
	if(!(result->object=script_object_native(script,handle,handle_release))){
		handle_release(handle);listener_remove(ui,listener);return -1;
	}
	ui_wake(ui);
	return 0;
}

static int ui_off(struct script*script,script_value*args,size_t count,script_value*result){
	aux_lv_script_ui*ui=script_app_data(script);
	const char*name;
	ui_listener*listener;
	(void)count;(void)result;
	if(!ui||ui->closed){ errno=ENOENT;return -1; }
	if(!(name=value_string(args,NULL)))return -1;
	if(!(listener=listener_find(ui,name))){ errno=ENOENT;return -1; }
	listener_remove(ui,listener);
	return 0;
}

static int ui_close(struct script*script,script_value*args,size_t count,script_value*result){
	aux_lv_script_ui*ui=script_app_data(script);
	(void)args;(void)count;(void)result;
	if(!ui){ errno=EINVAL;return -1; }
	if(ui->binding){
		ui->close_due=true;
		ui_wake(ui);
		return 0;
	}
	return aux_lv_script_ui_close(ui);
}

static int ui_create(
	struct script *script, script_value *args,
	size_t count, script_value *result
)
{
	aux_lv_script_ui *ui = script_app_data(script);
	lv_obj_t *parent, *obj;
	const char *tag, *name = NULL;
	ui_vlist_row *row;
	ui_handle *handle;

	if (!ui || ui->closed || !ui->doc) {
		errno = ENOENT;
		return -1;
	}
	if (handle_object(args, &parent) < 0)
		return -1;
	tag = value_string(args + 1, NULL);
	if (!tag)
		return -1;
	if (count >= 3 && args[2].value &&
	    ipcbus_value_type(args[2].value) != IPCBUS_TYPE_NULL) {
		name = value_string(args + 2, NULL);
		if (!name)
			return -1;
	}
	obj = aux_lv_xml_create_child(ui->doc, parent, tag, name);
	if (!obj)
		return -1;
	row = vlist_row_of(ui, obj);
	if (row)
		(void)vlist_row_watch(obj, row);
	if (ui->css)
		(void)aux_css_apply_object(ui->css, obj);
	ui->redraw = true;
	handle = handle_new(ui, obj, UI_HANDLE_WIDGET);
	if (!handle)
		return -1;
	result->object = script_object_native(script, handle, handle_release);
	if (!result->object) {
		handle_release(handle);
		return -1;
	}
	return 0;
}

static int ui_remove(
	struct script *script, script_value *args,
	size_t count, script_value *result
)
{
	aux_lv_script_ui *ui = script_app_data(script);
	lv_obj_t *obj;

	(void)count;
	(void)result;
	if (!ui || ui->closed || !ui->doc) {
		errno = ENOENT;
		return -1;
	}
	if (ui->binding) {
		errno = EBUSY;
		return -1;
	}
	if (handle_object(args, &obj) < 0)
		return -1;
	if (aux_lv_xml_remove(ui->doc, obj) < 0)
		return -1;
	ui->redraw = true;
	return 0;
}

static int ui_clear(
	struct script *script, script_value *args,
	size_t count, script_value *result
)
{
	aux_lv_script_ui *ui = script_app_data(script);
	lv_obj_t *parent;

	(void)count;
	(void)result;
	if (!ui || ui->closed || !ui->doc) {
		errno = ENOENT;
		return -1;
	}
	if (ui->binding) {
		errno = EBUSY;
		return -1;
	}
	if (handle_object(args, &parent) < 0)
		return -1;
	/* A list lets go of its rows before they are deleted. */
	for (ui_vlist *list = ui->vlists; list; list = list->next)
		if (list->object == parent)
			vlist_detach(list);
	ui_vlists_reap(ui);
	if (aux_lv_xml_clear(ui->doc, parent) < 0)
		return -1;
	ui->redraw = true;
	return 0;
}

static int ui_placeholder(
	struct script *script, script_value *args,
	size_t count, script_value *result
)
{
	aux_lv_script_ui *ui = script_app_data(script);
	lv_obj_t *obj;
	const char *text = NULL;

	if (handle_control(args, &obj) < 0)
		return -1;
	if (!lv_obj_check_type(obj, &lv_textarea_class)) {
		errno = ENOTSUP;
		return -1;
	}
	if (count == 2) {
		text = value_string(args + 1, NULL);
		if (!text)
			return -1;
		lv_textarea_set_placeholder_text(obj, text);
		ui->redraw = true;
	}
	text = lv_textarea_get_placeholder_text(obj);
	result->value = ipcbus_value_string(text ? text : "");
	return result->value ? 0 : -1;
}

static int ui_options(
	struct script *script, script_value *args,
	size_t count, script_value *result
)
{
	aux_lv_script_ui *ui = script_app_data(script);
	lv_obj_t *obj;
	const char *opts;

	(void)count;
	(void)result;
	if (handle_object(args, &obj) < 0)
		return -1;
	opts = value_string(args + 1, NULL);
	if (!opts)
		return -1;
	if (lv_obj_check_type(obj, &lv_dropdown_class))
		lv_dropdown_set_options(obj, opts);
	else if (lv_obj_check_type(obj, &lv_roller_class))
		lv_roller_set_options(obj, opts, LV_ROLLER_MODE_NORMAL);
	else {
		errno = ENOTSUP;
		return -1;
	}
	ui->redraw = true;
	return 0;
}

static int ui_listen(
	struct script *script, script_value *args,
	size_t count, script_value *result
)
{
	aux_lv_script_ui *ui = script_app_data(script);
	lv_obj_t *obj;
	const char *trigger, *callback, *user_data = NULL;

	(void)result;
	if (!ui || ui->closed || !ui->doc) {
		errno = ENOENT;
		return -1;
	}
	if (handle_object(args, &obj) < 0)
		return -1;
	trigger = value_string(args + 1, NULL);
	callback = value_string(args + 2, NULL);
	if (!trigger || !callback)
		return -1;
	if (count >= 4 && args[3].value &&
	    ipcbus_value_type(args[3].value) != IPCBUS_TYPE_NULL) {
		user_data = value_string(args + 3, NULL);
		if (!user_data)
			return -1;
	}
	return aux_lv_xml_attach_event(ui->doc, obj, trigger,
				       callback, user_data);
}

static int ui_snackbar(
	struct script *script, script_value *args,
	size_t count, script_value *result
)
{
	aux_lv_script_ui *ui = script_app_data(script);
	const char *msg;
	int32_t duration = 3000;
	lv_obj_t *root;
	lv_display_t *disp;

	(void)result;
	if (!ui || ui->closed || !ui->doc) {
		errno = ENOENT;
		return -1;
	}
	msg = value_string(args, NULL);
	if (!msg || !msg[0]) {
		errno = EINVAL;
		return -1;
	}
	if (count >= 2 && args[1].value &&
	    ipcbus_value_type(args[1].value) != IPCBUS_TYPE_NULL) {
		if (value_int(args + 1, &duration) < 0 || duration < 0) {
			errno = EINVAL;
			return -1;
		}
	}
	root = aux_lv_xml_root(ui->doc);
	disp = root ? lv_obj_get_display(root) : lv_display_get_default();
	if (!aux_m3_snackbar_show(disp, msg, NULL, NULL, NULL,
				  (uint32_t)duration)) {
		errno = ENOMEM;
		return -1;
	}
	ui->redraw = true;
	return 0;
}

static int ui_theme(
	struct script *script, script_value *args,
	size_t count, script_value *result
)
{
	const aux_m3_scheme *scheme = aux_m3_scheme_current();

	(void)script;
	(void)args;
	(void)count;
	result->value = ipcbus_value_string(scheme && scheme->dark ?
					    "dark" : "light");
	return result->value ? 0 : -1;
}

static int ui_tr(struct script *script,script_value *args,size_t count,
	script_value *result)
{
	const char *message;
	(void)script;(void)count;
	if(!(message=value_string(args,NULL)))return -1;
	/* The empty message is the header of the catalog. */
	result->value=ipcbus_value_string(message[0]?gettext(message):message);
	return result->value?0:-1;
}

static const script_api ui_apis[]={
	{"nav.push","sv?",'v',nav_push},
	{"nav.pop","",'v',nav_pop},
	{"nav.replace","sv?",'v',nav_replace},
	{"nav.on","sc",'-',nav_on},
	{"tr","s",'s',ui_tr},
	{"ui.dialog","vff?",'o',ui_dialog},
	{"ui.sheet","vf",'o',ui_sheet},
	{"ui.progress","vf",'o',ui_progress},
	{"ui.progress.update","ov",'-',ui_progress_update},
	{"ui.overlay.close","o",'-',ui_overlay_close},
	{"ui.vlist","ovffffff",'o',ui_vlist_create},
	{"ui.vlist.cell","is",'o',ui_vlist_cell},
	{"ui.vlist.page","oi",'-',ui_vlist_page},
	{"ui.vlist.metrics","o",'v',ui_vlist_metrics},
	{"ui.vlist.setColumns","ov",'-',ui_vlist_set_columns},
	{"ui.vlist.setFontSize","oi",'-',ui_vlist_set_font_size},
	{"ui.vlist.setRowHeight","oi",'-',ui_vlist_set_row_height},
	{"ui.vlist.refresh","o",'-',ui_vlist_refresh},
	{"ui.vlist.setCount","oi",'-',ui_vlist_set_count},
	{"ui.vlist.updateRow","oi",'-',ui_vlist_update_row},
	{"ui.vlist.selection","o",'v',ui_vlist_selection},
	{"ui.vlist.scrollTo","oiv?",'-',ui_vlist_scroll_to},
	{"ui.keys","ofv?",'-',ui_keys},
	{"ui.input","ssf",'-',ui_input_on},
	{"ui.selection","ov?",'v',ui_selection},
	{"ui.shortcut","sc",'-',ui_shortcut},
	{"ui.menu","af",'o',ui_menu},
	{"ui.image","ov",'-',ui_image},
	{"ui.canvas","o",'o',ui_canvas},
	{"ui.a11y","ov",'-',ui_a11y},
	{"ui.find","s",'o',ui_find},
	{"ui.bind_property","ss",'-',ui_bind_property},
	{"ui.text","ov?",'v',ui_text},
	{"ui.value","ov?",'v',ui_value},
	{"ui.checked","ov?",'v',ui_checked},
	{"ui.visible","ob?",'v',ui_visible},
	{"ui.enabled","ob?",'v',ui_enabled},
	{"ui.class","os?",'v',ui_class},
	{"ui.focus","o",'-',ui_focus},
	{"ui.on","sc",'o',ui_on},
	{"ui.off","s",'-',ui_off},
	{"ui.close","",'-',ui_close},
	{"ui.create", "osv?", 'o', ui_create},
	{"ui.remove", "o", '-', ui_remove},
	{"ui.clear", "o", '-', ui_clear},
	{"ui.placeholder", "os?", 'v', ui_placeholder},
	{"ui.options", "os", '-', ui_options},
	{"ui.listen", "osss?", '-', ui_listen},
	{"ui.snackbar", "sv?", '-', ui_snackbar},
	{"ui.theme", "", 'v', ui_theme},
};

/* Installs the ui.* table, and the host table behind it, on the script. */
static int ui_install_apis(
	aux_lv_script_ui*ui,const aux_lv_script_ui_apis*host
){
	size_t count=sizeof(ui_apis)/sizeof(*ui_apis);
	if(!host||!host->count||!host->apis){
		script_set_app_apis(ui->script,ui_apis,count,ui);
		return 0;
	}
	script_api*table=malloc(sizeof(*table)*(count+host->count));
	if(!table)return -1;
	memcpy(table,ui_apis,sizeof(ui_apis));
	memcpy(table+count,host->apis,sizeof(*host->apis)*host->count);
	ui->api_table=table,ui->api_count=count+host->count,ui->host_data=host->data;
	script_set_app_apis(ui->script,table,ui->api_count,ui);
	return 0;
}

aux_lv_script_ui*aux_lv_script_ui_load(
	struct script*script,lv_obj_t*parent,
	const char*xml,size_t xml_length,const char*xml_path,
	const char*css,size_t css_length,const char*css_path,
	aux_lv_script_ui_diag*diag
){
	return aux_lv_script_ui_load_with_apis(script,parent,xml,xml_length,
		xml_path,css,css_length,css_path,NULL,diag);
}

aux_lv_script_ui*aux_lv_script_ui_load_with_apis(
	struct script*script,lv_obj_t*parent,
	const char*xml,size_t xml_length,const char*xml_path,
	const char*css,size_t css_length,const char*css_path,
	const aux_lv_script_ui_apis*host,
	aux_lv_script_ui_diag*diag
){
	aux_lv_script_ui*ui=NULL;
	aux_css_sheet*sheet=NULL;
	struct aux_lv_xml_options options={0};
	if(diag)*diag=(aux_lv_script_ui_diag){0};
	if(!script||!parent||!xml){ errno=EINVAL;return NULL; }
	if(script->app_apis||script->app_api_count){ errno=EBUSY;return NULL; }
	if(css&&css_length){
		if(!(sheet=aux_css_parse(css,css_length,css_path?css_path:"<css>",
		   diag?&diag->css:NULL)))return NULL;
	}
	if(!(ui=calloc(1,sizeof(*ui)))){
		aux_css_free(sheet);return NULL;
	}
	ui->refs=1;ui->script=script;ui->css=sheet;ui->property_bus=-1;
	ui->restricted_before=script->restricted;
	options.css=sheet;
	options.event=xml_event;options.event_opaque=ui;
	options.closing=xml_closing;options.closing_opaque=ui;
	if(!(ui->doc=aux_lv_xml_load(parent,xml,xml_length,xml_path,&options,
	   diag?&diag->xml:NULL))){
		int error=errno;
		ui_unref(ui);errno=error;return NULL;
	}
	script_set_restricted(script,true);
	if(ui_install_apis(ui,host)<0){
		int error=errno;
		ui_unref(ui);
		errno=error;
		return NULL;
	}
	return ui;
}

void*aux_lv_script_ui_host_data(const aux_lv_script_ui*ui){
	return ui?ui->host_data:NULL;
}

aux_lv_script_ui*aux_lv_script_ui_load_apis(
	struct script*script,const aux_lv_script_ui_apis*host,
	aux_lv_script_ui_diag*diag
){
	aux_lv_script_ui*ui=NULL;
	if(diag)*diag=(aux_lv_script_ui_diag){0};
	if(!script){ errno=EINVAL;return NULL; }
	if(script->app_apis||script->app_api_count){ errno=EBUSY;return NULL; }
	if(!(ui=calloc(1,sizeof(*ui))))return NULL;
	ui->refs=1;ui->script=script;ui->property_bus=-1;
	ui->restricted_before=script->restricted;
	script_set_restricted(script,true);
	if(ui_install_apis(ui,host)<0){
		int error=errno;
		ui_unref(ui);
		errno=error;
		return NULL;
	}
	return ui;
}

/* Does what could not be done while rows were built or widgets deleted. */
static void ui_settle(aux_lv_script_ui*ui){
	if(ui->close_due){
		ui->close_due=false;
		(void)aux_lv_script_ui_close(ui);
	}
	if(ui->closed)ui_vlists_reap(ui);
	else ui_vlists_flush(ui);
}

int aux_lv_script_ui_dispatch(aux_lv_script_ui*ui,size_t max_events){
	size_t handled=0;
	if(!ui){ errno=EINVAL;return -1; }
	if(ui->dispatching){ errno=EBUSY;return -1; }
	if(ui->closed||ui->failed){ errno=ui->closed?ENOENT:ui->last_error?:EIO;return -1; }
	if(!max_events||max_events>UI_EVENT_MAX)max_events=UI_EVENT_MAX;
	ui_settle(ui);
	if(ui->closed)return 0;
	if(property_pump(ui)<0){
		ui->failed=true;ui->last_error=errno?errno:EIO;return -1;
	}
	ui->dispatching=true;
	while(ui->event_head&&handled<max_events){
		ui_event*event=ui->event_head;
		ipcbus_value*payload;
		int rc;
		ui->event_head=event->next;
		if(!ui->event_head)ui->event_tail=NULL;
		ui->pending--;
		if(!event->callback||(event->list&&!vlist_event_resolve(event))){
			(void)aux_log(AUX_LOG_DEBUG,"script-ui","dropped the event of a list row that is gone");
			event_free(event);
			continue;
		}
		if(ui->event_head&&ui->event_head->follows)ui->event_head->settled=true;
		if(!(payload=event_payload(event))){
			ui->failed=true;ui->last_error=ENOMEM;
			event_free(event);errno=ENOMEM;break;
		}
		rc=event->callback->invoke(event->callback,payload);
		script_tree_free(payload);
		event_free(event);
		handled++;
		if(rc<0){
			ui->failed=true;ui->last_error=EIO;errno=EIO;break;
		}
		if(ui->closed)break;
	}
	ui->dispatching=false;
	if(ui->failed)return -1;
	ui_settle(ui);
	return 0;
}

int aux_lv_script_ui_close(aux_lv_script_ui*ui){
	if(!ui){ errno=EINVAL;return -1; }
	if(ui->closed)return 0;
	ui_notify_closed(ui);
	listeners_clear(ui);
	events_clear(ui);
	property_sources_stop(ui);
	if(ui->doc){
		lv_obj_t*root=aux_lv_xml_root(ui->doc);
		if(root)aux_css_clear(root);
		aux_lv_xml_close(ui->doc);
		ui->doc=NULL;
	}
	aux_css_free(ui->css);
	ui->css=NULL;
	property_bindings_free(ui);
	ui_nav_clear(ui);
	return 0;
}

void aux_lv_script_ui_destroy(aux_lv_script_ui*ui){
	if(!ui)return;
	if(!ui->detached&&ui->script&&script_app_data(ui->script)==ui){
		script_set_app_apis(ui->script,NULL,0,NULL);
		script_set_restricted(ui->script,ui->restricted_before);
		ui->detached=true;
	}
	/* Every callback goes before the engine does, and a closing list asks for no more rows. */
	for(ui_vlist *list=ui->vlists;list;list=list->next)vlist_detach(list);
	(void)aux_lv_script_ui_close(ui);
	ui_vlists_reap(ui);
	ui->wake=NULL;
	ui_unref(ui);
}

lv_obj_t*aux_lv_script_ui_find(const aux_lv_script_ui*ui,const char*name){
	if(!ui||ui->closed||!ui->doc||!name){ errno=ENOENT;return NULL; }
	return aux_lv_xml_find(ui->doc,name);
}

lv_obj_t*aux_lv_script_ui_root(const aux_lv_script_ui*ui){
	if(!ui||ui->closed||!ui->doc){ errno=ENOENT;return NULL; }
	return aux_lv_xml_root(ui->doc);
}

bool aux_lv_script_ui_closed(const aux_lv_script_ui*ui){ return !ui||ui->closed; }
unsigned aux_lv_script_ui_pending(const aux_lv_script_ui*ui){ return ui?ui->pending:0; }
unsigned aux_lv_script_ui_overflows(const aux_lv_script_ui*ui){ return ui?ui->overflows:0; }
unsigned aux_lv_script_ui_property_bindings(const aux_lv_script_ui*ui){
	return ui?ui->property_binding_count:0;
}
bool aux_lv_script_ui_take_redraw(aux_lv_script_ui*ui){
	bool redraw;
	if(!ui)return false;
	redraw=ui->redraw;
	ui->redraw=false;
	return redraw;
}

aux_lv_xml_doc *aux_lv_script_ui_doc(const aux_lv_script_ui *ui)
{
	if (!ui || ui->closed)
		return NULL;
	return ui->doc;
}

lv_obj_t *aux_lv_script_ui_find_widget(
	const aux_lv_script_ui *ui, const char *name
)
{
	if (!ui || ui->closed || !ui->doc || !name || !name[0])
		return NULL;
	return aux_lv_xml_find(ui->doc, name);
}

void aux_lv_script_ui_request_redraw(aux_lv_script_ui *ui)
{
	if (ui && !ui->closed)
		ui->redraw = true;
}

int aux_lv_script_ui_emit(
	aux_lv_script_ui *ui, const char *callback,
	const char *target_name, const char *trigger, const char *user_data
)
{
	lv_obj_t *target = NULL;

	if (!ui || ui->closed || !callback || !callback[0]) {
		errno = EINVAL;
		return -1;
	}
	if (target_name && target_name[0] && ui->doc)
		target = aux_lv_xml_find(ui->doc, target_name);
	if (!target && ui->doc)
		target = aux_lv_xml_root(ui->doc);
	return event_queue(ui, callback, target,
			   trigger && trigger[0] ? trigger : "native",
			   user_data);
}

int aux_lv_script_ui_emit_payload(
	aux_lv_script_ui *ui, const char *callback, const char *trigger,
	ipcbus_value *payload
)
{
	ui_listener *listener;
	(void)trigger;
	if (!ui || ui->closed || !callback || !callback[0] || !payload) {
		script_tree_free(payload);
		errno = EINVAL;
		return -1;
	}
	listener = listener_find(ui, callback);
	if (!listener) {
		script_tree_free(payload);
		errno = ENOENT;
		return -1;
	}
	return event_queue_callback(ui, listener->callback, payload);
}

bool aux_lv_script_ui_listens(const aux_lv_script_ui *ui, const char *callback)
{
	return ui && !ui->closed && callback && listener_find(ui, callback);
}

int aux_lv_script_ui_queue_callback(
	aux_lv_script_ui *ui, struct script_callback *callback,
	const char *trigger, ipcbus_value *payload
)
{
	(void)trigger;
	return event_queue_callback(ui, callback, payload);
}
