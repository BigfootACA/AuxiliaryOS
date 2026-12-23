/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<gui/lvgl-script-ui.h>
#include<gui/lvgl-dialog.h>
#include<gui/lvgl-window.h>
#include<gui/lvgl-material.h>
#include"../script/script.h"
#include<errno.h>
#include<libintl.h>
#include<stdint.h>
#include<limits.h>
#include<stdlib.h>
#include<string.h>
#include<unistd.h>

#define UI_LISTENER_MAX 64U
#define UI_EVENT_MAX 64U
#define UI_CALLBACK_NAME_MAX 64U
#define UI_PROPERTY_BINDING_MAX 16U
#define UI_PROPERTY_SOURCE_MAX AUX_LV_SCRIPT_UI_PROPERTY_SOURCE_MAX
#define UI_PROPERTY_STRING_MAX 256U
#define UI_PROPERTY_POOL_SIZE (256U*1024U)
#define UI_NAV_MAX_DEPTH 32U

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
	aux_lv_script_ui*ui;
	char*name;
	script_callback*callback;
	bool linked;
	struct ui_listener*next;
}ui_listener;

typedef struct ui_event{
	aux_lv_script_ui *ui;
	script_callback*callback;
	char*trigger,*user_data,*target;
	ipcbus_value *payload;
	bool retained_ui;
	struct ui_event*next;
}ui_event;

typedef struct ui_nav_page {
	char *id;
	lv_obj_t *object;
	ipcbus_value *params;
	bool owned;
}ui_nav_page;

typedef struct ui_overlay {
	aux_lv_script_ui *ui;
	aux_lv_dialog *dialog;
	lv_obj_t *sheet;
	script_callback *callback;
	char *selected;
	char action_accept[64],action_cancel[64],action_secondary[64];
	char field_name[64];
	script_callback *validate;
	lv_obj_t *error_label;
	bool progress;
	bool completed;
}ui_overlay;

typedef struct ui_vlist ui_vlist;
typedef struct ui_vlist_row {
	ui_vlist *list;
	size_t index;
}ui_vlist_row;

struct ui_vlist {
	aux_lv_script_ui *ui;
	lv_obj_t *object;
	aux_m3_vlist *native;
	size_t count;
	script_callback *bind,*activate,*select;
	size_t *selected;
	size_t selected_count,selected_capacity;
};

typedef struct ui_key_binding {
	aux_lv_script_ui *ui;
	script_callback *callback;
	lv_obj_t *object;
	char shortcut[32];
} ui_key_binding;

typedef struct ui_handle{
	aux_lv_script_ui*ui;
	enum ui_handle_kind kind;
	lv_obj_t*obj;
	ui_listener*listener;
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
};

static void ui_unref(aux_lv_script_ui*ui);
static void ui_overlay_abort(aux_lv_script_ui *ui);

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
	ui->closed=true;
	ui->redraw=true;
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
	script_tree_free(event->payload);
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

static void listener_unlink(ui_listener*listener){
	aux_lv_script_ui*ui=listener->ui;
	ui_listener**link;
	if(!listener->linked)return;
	for(link=&ui->listeners;*link;link=&(*link)->next)
		if(*link==listener)break;
	if(*link)*link=listener->next;
	listener->next=NULL;
	listener->linked=false;
	ui->listener_count--;
	script_callback_unref(listener->callback);
	listener->callback=NULL;
}

static void listeners_clear(aux_lv_script_ui*ui){
	while(ui->listeners)listener_unlink(ui->listeners);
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
	if(handle->listener){
		listener_unlink(handle->listener);
		free(handle->listener->name);
		free(handle->listener);
	}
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
	aux_lv_script_ui*ui,lv_obj_t*obj,ui_listener*listener,
	enum ui_handle_kind kind
){
	ui_handle*handle;
	if(ui->closed){ errno=ENOENT;return NULL; }
	if(!(handle=calloc(1,sizeof(*handle))))return NULL;
	handle->ui=ui;handle->obj=obj;handle->listener=listener;handle->kind=kind;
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

static ui_listener*listener_find(aux_lv_script_ui*ui,const char*name){
	for(ui_listener*listener=ui->listeners;listener;listener=listener->next)
		if(!strcmp(listener->name,name))return listener;
	return NULL;
}

static int event_queue(
	aux_lv_script_ui*ui,const char*callback,lv_obj_t*target,
	const char*trigger,const char*user_data
){
	ui_listener*listener=listener_find(ui,callback);
	ui_event*event;
	const char*target_name;
	if(!listener){ errno=ENOENT;return -1; }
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
	if(user_data)event->user_data=strdup(user_data);
	if(!event->trigger||!event->target||(user_data&&!event->user_data)){
		event_free(event);ui->failed=true;errno=ENOMEM;return -1;
	}
	if(ui->event_tail)ui->event_tail->next=event;
	else ui->event_head=event;
	ui->event_tail=event;
	ui->pending++;
	return 0;
}

static int event_queue_callback(
	aux_lv_script_ui *ui,script_callback *callback,ipcbus_value *payload
){
	ui_event *event;
	if(!ui||!callback||!payload){
		script_tree_free(payload);errno=EINVAL;return -1;
	}
	if(ui->closed){script_tree_free(payload);errno=ENOENT;return -1;}
	if(ui->pending>=UI_EVENT_MAX){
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
	return 0;
}

static void ui_overlay_release(void *opaque)
{
	ui_overlay *overlay=opaque;
	if(!overlay)return;
	if(overlay->dialog){
		aux_lv_dialog_close(overlay->dialog);
		overlay->dialog=NULL;
	}
	if(overlay->sheet){
		aux_m3_sheet_close(overlay->sheet);
		overlay->sheet=NULL;
	}
	script_callback_unref(overlay->callback);
	script_callback_unref(overlay->validate);
	free(overlay->selected);
	free(overlay);
}

static void ui_overlay_abort(aux_lv_script_ui *ui)
{
	for(ui_handle *handle=ui?ui->handles:NULL;handle;handle=handle->next){
		ui_overlay *overlay;
		if(!handle->extra||(handle->kind!=UI_HANDLE_DIALOG&&
		   handle->kind!=UI_HANDLE_SHEET&&handle->kind!=UI_HANDLE_PROGRESS))
			continue;
		overlay=handle->extra;
		overlay->completed=true;
		script_callback_unref(overlay->callback);
		overlay->callback=NULL;
		if(overlay->dialog){aux_lv_dialog_close(overlay->dialog);overlay->dialog=NULL;}
		if(overlay->sheet){aux_m3_sheet_close(overlay->sheet);overlay->sheet=NULL;}
	}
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

static ipcbus_value *overlay_result(const char *id,const char *response,
	const char *field,const char *text)
{
	ipcbus_value *result=ipcbus_value_map(),*values=ipcbus_value_map();
	if(!result||!values)goto fail;
	if(script_tree_set(result,"id",ipcbus_value_string(id?id:""))<0||
	   script_tree_set(result,"response",ipcbus_value_string(response))<0||
	   script_tree_set(result,"text",ipcbus_value_string(text?text:""))<0||
	   script_tree_set(values,field&&field[0]?field:"value",
		ipcbus_value_string(text?text:""))<0)
		goto fail;
	if(script_tree_set(result,"values",values)<0)goto fail;
	values=NULL;
	return result;
fail:
	script_tree_free(result);script_tree_free(values);return NULL;
}

static void ui_dialog_done(void *opaque,aux_lv_dialog_response response,
	const char *text)
{
	ui_overlay *overlay=opaque;
	const char *name=response==AUX_LV_DIALOG_CANCEL?
		(overlay->action_cancel[0]?overlay->action_cancel:"cancel"):
		(response==AUX_LV_DIALOG_SECONDARY?
		 (overlay->action_secondary[0]?overlay->action_secondary:"secondary"):
		 (overlay->action_accept[0]?overlay->action_accept:"accept"));
	if(!overlay)return;
	overlay->dialog=NULL;
	if(!overlay->completed){
		ipcbus_value *payload=overlay_result(name,name,overlay->field_name,text);
		overlay->completed=true;
		if(payload&&overlay->callback)
			(void)event_queue_callback(overlay->ui,overlay->callback,payload);
		else script_tree_free(payload);
	}
}

static bool ui_dialog_submit(void *opaque)
{
	ui_overlay *overlay=opaque;
	ipcbus_value *payload,*answer=NULL;
	const char *error;
	const char *text="";
	if(!overlay||!overlay->validate||!overlay->dialog)return true;
	if(aux_lv_dialog_input(overlay->dialog))
		text=lv_textarea_get_text(aux_lv_dialog_input(overlay->dialog));
	payload=ipcbus_value_map();
	if(!payload||script_tree_set(payload,"value",ipcbus_value_string(text))<0){
		script_tree_free(payload);return false;
	}
	if(script_callback_invoke_result(overlay->validate,payload,&answer)<0){
		script_tree_free(payload);return false;
	}
	script_tree_free(payload);
	error=answer?ipcbus_value_as_string(answer,NULL):NULL;
	if(error&&error[0]){
		if(overlay->error_label)lv_label_set_text(overlay->error_label,error);
		script_tree_free(answer);return false;
	}
	script_tree_free(answer);
	return true;
}

static int ui_overlay_handle(
	struct script *script,aux_lv_script_ui *ui,ui_overlay *overlay,
	enum ui_handle_kind kind,lv_obj_t *object,script_value *result
)
{
	ui_handle *handle;
	if(!(handle=handle_new(ui,object,NULL,kind)))return -1;
	handle->extra=overlay;handle->extra_release=ui_overlay_release;
	if(!(result->object=script_object_native(script,handle,handle_release))){
		handle_release(handle);return -1;
	}
	return 0;
}

static int ui_dialog(
	struct script *script,script_value *args,size_t count,script_value *result
)
{
	aux_lv_script_ui *ui=script_app_data(script);
	const ipcbus_value *options=args[0].value,*fields,*field;
	const char *title,*message,*accept=NULL,*cancel=NULL,*secondary=NULL,*initial=NULL;
	aux_lv_window *parent;
	ui_overlay *overlay;
	struct aux_lv_dialog_options config={0};
	lv_obj_t *root;
	(void)count;
	if(!ui||ui->closed||!ui->doc||!options||
	   ipcbus_value_type(options)!=IPCBUS_TYPE_MAP||!args[1].callback){errno=EINVAL;return -1;}
	if(!script_serializable(options,0)){errno=E2BIG;return -1;}
	root=aux_lv_xml_root(ui->doc);parent=root?
		aux_lv_window_for_display(lv_obj_get_display(root)):NULL;
	if(!parent){errno=ENOTSUP;return -1;}
	if(!(overlay=calloc(1,sizeof(*overlay))))return -1;
	overlay->ui=ui;overlay->callback=args[1].callback;script_callback_ref(overlay->callback);
	title=map_string(options,"title");message=map_string(options,"text");
	fields=ipcbus_value_get(options,"fields");
	if(fields&&ipcbus_value_type(fields)==IPCBUS_TYPE_ARRAY&&
	   ipcbus_value_count(fields)){
		field=ipcbus_value_at(fields,0);
		if(field&&ipcbus_value_type(field)==IPCBUS_TYPE_MAP){
			initial=map_string(field,"value");
			if(map_string(field,"name"))
				snprintf(overlay->field_name,sizeof(overlay->field_name),"%s",map_string(field,"name"));
			config.secure_input=map_bool(field,"password",false);
			{
				const char *validate=map_string(field,"validate");
				ui_listener *listener=validate?listener_find(ui,validate):NULL;
				if(listener){script_callback_ref(listener->callback);overlay->validate=listener->callback;}
			}
		}
	}
	{
		const ipcbus_value *actions=ipcbus_value_get(options,"actions");
		if(actions&&ipcbus_value_type(actions)==IPCBUS_TYPE_ARRAY){
			for(size_t i=0;i<ipcbus_value_count(actions)&&i<8;i++){
				const ipcbus_value *item=ipcbus_value_at(actions,i);
				const char *label=item&&ipcbus_value_type(item)==IPCBUS_TYPE_MAP?
					map_string(item,"label"):NULL;
				const char *kind=item&&ipcbus_value_type(item)==IPCBUS_TYPE_MAP?
					map_string(item,"kind"):NULL;
				const char *id=item&&ipcbus_value_type(item)==IPCBUS_TYPE_MAP?
					map_string(item,"id"):NULL;
				if(!label)continue;
				if(kind&&!strcmp(kind,"cancel")){cancel=label;if(id)snprintf(overlay->action_cancel,sizeof(overlay->action_cancel),"%s",id);}
				else if(kind&&!strcmp(kind,"secondary")){secondary=label;if(id)snprintf(overlay->action_secondary,sizeof(overlay->action_secondary),"%s",id);}
				else {accept=label;if(id)snprintf(overlay->action_accept,sizeof(overlay->action_accept),"%s",id);}
			}
		}
	}
	config.kind=initial?AUX_LV_DIALOG_INPUT:AUX_LV_DIALOG_CONFIRM;
	config.title=title;config.message=message;config.initial_text=initial;
	config.accept_label=accept;config.cancel_label=cancel;
	config.secondary_label=secondary;config.cancellable=true;config.submit=ui_dialog_submit;
	overlay->dialog=aux_lv_dialog_show(parent,&config,ui_dialog_done,overlay);
	if(!overlay->dialog){ui_overlay_release(overlay);return -1;}
	if(overlay->validate)
		overlay->error_label=aux_m3_text(aux_lv_dialog_content(overlay->dialog),AUX_M3_TEXT_BODY_SMALL,"");
	return ui_overlay_handle(script,ui,overlay,UI_HANDLE_DIALOG,NULL,result);
}

static void ui_sheet_closed(void *opaque)
{
	ui_overlay *overlay=opaque;
	if(!overlay)return;
	overlay->sheet=NULL;
	if(!overlay->completed){
		ipcbus_value *payload=overlay_result("cancel","cancel",NULL,NULL);
		overlay->completed=true;
		if(payload&&overlay->callback)(void)event_queue_callback(overlay->ui,overlay->callback,payload);
		else script_tree_free(payload);
	}
}

static void ui_sheet_click(lv_event_t *event)
{
	ui_overlay *overlay=lv_event_get_user_data(event);
	const char *id=lv_obj_get_user_data(lv_event_get_current_target(event));
	ipcbus_value *payload;
	if(!overlay||overlay->completed)return;
	payload=overlay_result(id,"accept",NULL,NULL);
	overlay->completed=true;
	if(overlay->sheet){aux_m3_sheet_close(overlay->sheet);overlay->sheet=NULL;}
	if(payload&&overlay->callback)(void)event_queue_callback(overlay->ui,overlay->callback,payload);
	else script_tree_free(payload);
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
	const char *title;
	lv_obj_t *root,*content,*button;
	aux_lv_window *window;
	ui_overlay *overlay;
	(void)count;
	if(!ui||ui->closed||!ui->doc||!options||
	   ipcbus_value_type(options)!=IPCBUS_TYPE_MAP||!args[1].callback){errno=EINVAL;return -1;}
	root=aux_lv_xml_root(ui->doc);
	window=root?aux_lv_window_for_display(lv_obj_get_display(root)):NULL;
	if(!window){errno=ENOTSUP;return -1;}
	if(!(overlay=calloc(1,sizeof(*overlay))))return -1;
	overlay->ui=ui;overlay->callback=args[1].callback;script_callback_ref(overlay->callback);
	title=map_string(options,"title");
	overlay->sheet=aux_m3_sheet_create(root,title,ui_sheet_closed,overlay);
	if(!overlay->sheet){ui_overlay_release(overlay);return -1;}
	content=aux_m3_sheet_content(overlay->sheet);
	items=ipcbus_value_get(options,"items");
	if(!items||ipcbus_value_type(items)!=IPCBUS_TYPE_ARRAY||ipcbus_value_count(items)>64){
		ui_overlay_release(overlay);errno=EINVAL;return -1;
	}
	for(size_t i=0;i<ipcbus_value_count(items);i++){
		const ipcbus_value *item=ipcbus_value_at(items,i);
		const char *label=item&&ipcbus_value_type(item)==IPCBUS_TYPE_MAP?map_string(item,"label"):NULL;
		const char *id=item&&ipcbus_value_type(item)==IPCBUS_TYPE_MAP?map_string(item,"id"):NULL;
		if(!label||!id||strlen(id)>=AUX_LV_XML_NAME_MAX){ui_overlay_release(overlay);errno=EINVAL;return -1;}
		button=aux_m3_button(content,AUX_M3_BUTTON_TEXT,NULL,label);
		if(!button){ui_overlay_release(overlay);return -1;}
		lv_obj_set_user_data(button,strdup(id));
		lv_obj_add_event_cb(button,ui_sheet_click,LV_EVENT_CLICKED,overlay);
		lv_obj_add_event_cb(button,ui_sheet_item_deleted,LV_EVENT_DELETE,NULL);
		if(item&&!map_bool(item,"enabled",true))lv_obj_add_state(button,LV_STATE_DISABLED);
	}
	return ui_overlay_handle(script,ui,overlay,UI_HANDLE_SHEET,overlay->sheet,result);
}

static int ui_progress(struct script *script,script_value *args,size_t count,
	script_value *result)
{
	aux_lv_script_ui *ui=script_app_data(script);
	const ipcbus_value *options=args[0].value;
	const char *title,*message;
	lv_obj_t *root;
	aux_lv_window *parent;
	ui_overlay *overlay;
	struct aux_lv_dialog_options config={0};
	int64_t value,maximum;
	(void)count;
	if(!ui||ui->closed||!ui->doc||!options||
	   ipcbus_value_type(options)!=IPCBUS_TYPE_MAP||!args[1].callback){errno=EINVAL;return -1;}
	root=aux_lv_xml_root(ui->doc);parent=root?
		aux_lv_window_for_display(lv_obj_get_display(root)):NULL;
	if(!parent){errno=ENOTSUP;return -1;}
	if(!(overlay=calloc(1,sizeof(*overlay))))return -1;
	overlay->ui=ui;overlay->progress=true;overlay->callback=args[1].callback;
	script_callback_ref(overlay->callback);
	title=map_string(options,"title");message=map_string(options,"text");
	value=map_int(options,"value",0);maximum=map_int(options,"maximum",100);
	if(value<0||maximum<=0){ui_overlay_release(overlay);errno=EINVAL;return -1;}
	config.kind=AUX_LV_DIALOG_PROGRESS;config.title=title;config.message=message;
	config.progress=(uint64_t)value;config.progress_maximum=(uint64_t)maximum;
	config.cancellable=map_bool(options,"cancellable",false);
	overlay->dialog=aux_lv_dialog_show(parent,&config,ui_dialog_done,overlay);
	if(!overlay->dialog){ui_overlay_release(overlay);return -1;}
	return ui_overlay_handle(script,ui,overlay,UI_HANDLE_PROGRESS,NULL,result);
}

static ui_overlay *overlay_from_value(aux_lv_script_ui *ui,script_value *value)
{
	ui_handle *handle=value_handle(value);
	if(!handle||!handle->extra||(handle->kind!=UI_HANDLE_DIALOG&&
	   handle->kind!=UI_HANDLE_PROGRESS&&handle->kind!=UI_HANDLE_SHEET)){errno=EINVAL;return NULL;}
	return handle->extra;
}

static int ui_progress_update(struct script *script,script_value *args,size_t count,
	script_value *result)
{
	aux_lv_script_ui *ui=script_app_data(script);ui_overlay *overlay;
	const ipcbus_value *options=args[1].value;
	int64_t value,maximum;
	(void)count;(void)result;
	if(!ui||!options||ipcbus_value_type(options)!=IPCBUS_TYPE_MAP||
	   !(overlay=overlay_from_value(ui,args))||!overlay->progress||!overlay->dialog){errno=EINVAL;return -1;}
	value=map_int(options,"value",0);maximum=map_int(options,"maximum",100);
	if(value<0||maximum<=0){errno=EINVAL;return -1;}
	return aux_lv_dialog_set_progress(overlay->dialog,(uint64_t)value,(uint64_t)maximum);
}

static int ui_overlay_close(struct script *script,script_value *args,size_t count,
	script_value *result)
{
	aux_lv_script_ui *ui=script_app_data(script);ui_overlay *overlay;
	(void)count;(void)result;
	if(!ui||(overlay=overlay_from_value(ui,args))==NULL)return -1;
	overlay->completed=true;
	if(overlay->dialog){aux_lv_dialog_close(overlay->dialog);overlay->dialog=NULL;}
	if(overlay->sheet){aux_m3_sheet_close(overlay->sheet);overlay->sheet=NULL;}
	return 0;
}

static ipcbus_value *vlist_row_payload(size_t index)
{
	ipcbus_value *payload=ipcbus_value_map();
	if(!payload||script_tree_set(payload,"index",ipcbus_value_int((int64_t)index))<0){
		script_tree_free(payload);return NULL;
	}
	return payload;
}

static int vlist_select_toggle(ui_vlist *list,size_t index)
{
	for(size_t i=0;i<list->selected_count;i++)if(list->selected[i]==index){
		list->selected[i]=list->selected[--list->selected_count];return 0;
	}
	if(list->selected_count==list->selected_capacity){
		size_t capacity=list->selected_capacity?list->selected_capacity*2U:8U;
		size_t *grown;
		if(capacity<list->selected_capacity||capacity>SIZE_MAX/sizeof(*grown)){
			errno=E2BIG;return -1;
		}
		grown=realloc(list->selected,capacity*sizeof(*grown));
		if(!grown)return -1;
		list->selected=grown;list->selected_capacity=capacity;
	}
	list->selected[list->selected_count++]=index;
	return 0;
}

static void vlist_queue(ui_vlist *list,script_callback *callback,size_t index)
{
	ipcbus_value *payload;
	if(!callback||!list||list->ui->closed)return;
	if(!(payload=vlist_row_payload(index)))return;
	(void)event_queue_callback(list->ui,callback,payload);
}

static int32_t vlist_height(size_t index,void *opaque)
{
	(void)index;(void)opaque;
	return aux_m3_dp(56);
}

static void vlist_row_deleted(lv_event_t *event)
{
	ui_vlist_row *row=lv_event_get_user_data(event);
	free(row);
}

static void vlist_row_clicked(lv_event_t *event)
{
	ui_vlist_row *row=lv_event_get_user_data(event);
	if(!row||!row->list||row->list->ui->closed)return;
	if(vlist_select_toggle(row->list,row->index)<0)return;
	vlist_queue(row->list,row->list->select,row->index);
	if(row->list->activate)vlist_queue(row->list,row->list->activate,row->index);
}

static lv_obj_t *vlist_row_create(lv_obj_t *parent,size_t index,void *opaque)
{
	ui_vlist *list=opaque;
	ui_vlist_row *row;
	ipcbus_value *payload=NULL,*bound=NULL;
	lv_obj_t *label;
	lv_obj_t *button=lv_button_create(parent);
	if(!button)return NULL;
	lv_obj_set_size(button,LV_PCT(100),aux_m3_dp(56));
	if(!(row=calloc(1,sizeof(*row)))){lv_obj_delete(button);return NULL;}
	row->list=list;row->index=index;
	label=lv_label_create(button);
	if(label){
		char text[32];
		snprintf(text,sizeof(text),"%zu",index);
		lv_label_set_text(label,text);
	}
	lv_obj_add_event_cb(button,vlist_row_clicked,LV_EVENT_CLICKED,row);
	lv_obj_add_event_cb(button,vlist_row_deleted,LV_EVENT_DELETE,row);
	if(list->bind&&(payload=vlist_row_payload(index))){
		if(!script_callback_invoke_result(list->bind,payload,&bound)&&bound&&
		   ipcbus_value_type(bound)==IPCBUS_TYPE_MAP){
			const char *text=ipcbus_value_as_string(
				ipcbus_value_get(bound,"label"),NULL);
			bool enabled,selected;
			if(text&&label)lv_label_set_text(label,text);
			if(ipcbus_value_as_bool(ipcbus_value_get(bound,"enabled"),&enabled)){
				if(enabled)lv_obj_clear_state(button,LV_STATE_DISABLED);
				else lv_obj_add_state(button,LV_STATE_DISABLED);
			}
			if(ipcbus_value_as_bool(ipcbus_value_get(bound,"selected"),&selected)){
				if(selected)lv_obj_add_state(button,LV_STATE_CHECKED);
				else lv_obj_clear_state(button,LV_STATE_CHECKED);
			}
		}else if(list->bind)vlist_queue(list,list->bind,index);
		script_tree_free(bound);script_tree_free(payload);
	}
	return button;
}

static void ui_vlist_release(void *opaque)
{
	ui_vlist *list=opaque;
	if(!list)return;
	if(list->native)aux_m3_vlist_destroy(list->native);
	script_callback_unref(list->bind);
	script_callback_unref(list->activate);
	script_callback_unref(list->select);
	free(list->selected);free(list);
}

static ui_vlist *vlist_from_value(aux_lv_script_ui *ui,script_value *value)
{
	ui_handle *handle=value_handle(value);
	if(!handle||handle->kind!=UI_HANDLE_VLIST||!handle->extra){errno=EINVAL;return NULL;}
	return handle->extra;
}

static int ui_vlist_create(struct script *script,script_value *args,size_t count,
	script_value *result)
{
	aux_lv_script_ui *ui=script_app_data(script);
	lv_obj_t *object;
	const ipcbus_value *options=args[1].value,*value;
	int64_t number=0;
	ui_vlist *list;
	(void)count;
	if(!ui||ui->closed||!options||ipcbus_value_type(options)!=IPCBUS_TYPE_MAP){errno=EINVAL;return -1;}
	if(handle_object(args,&object)<0)return -1;
	value=ipcbus_value_get(options,"count");
	if(!value||!ipcbus_value_as_int(value,&number)||number<0){errno=EINVAL;return -1;}
	if((uint64_t)number>SIZE_MAX){errno=E2BIG;return -1;}
	if(!(list=calloc(1,sizeof(*list))))return -1;
	list->ui=ui;list->object=object;list->count=(size_t)number;
	{
		const char *names[]={"bind","activate","select"};
		for(size_t n=0;n<3;n++){
			const ipcbus_value *callback=ipcbus_value_get(options,names[n]);
			ui_listener *listener;
			if (callback&&ipcbus_value_type(callback)==IPCBUS_TYPE_STRING&&
			    (listener=listener_find(ui,ipcbus_value_as_string(callback,NULL)))){
				script_callback_ref(listener->callback);
				if(!strcmp(names[n],"bind"))list->bind=listener->callback;
				else if(!strcmp(names[n],"activate"))list->activate=listener->callback;
				else list->select=listener->callback;
			}
		}
	}
	list->native=aux_m3_vlist_create(object,list->count,vlist_height,vlist_row_create,list);
	if(!list->native){free(list);return -1;}
	{
		ui_handle *handle=handle_new(ui,object,NULL,UI_HANDLE_VLIST);
		if(!handle){ui_vlist_release(list);return -1;}
		handle->extra=list;handle->extra_release=ui_vlist_release;
		result->object=script_object_native(script,handle,handle_release);
		if(!result->object){handle_release(handle);return -1;}
	}
	return 0;
}

static int ui_vlist_refresh(struct script *script,script_value *args,size_t count,
	script_value *result)
{
	ui_vlist *list=vlist_from_value(script_app_data(script),args);
	(void)count;(void)result;
	return list?aux_m3_vlist_refresh(list->native):-1;
}

static int ui_vlist_set_count(struct script *script,script_value *args,size_t count,
	script_value *result)
{
	ui_vlist *list=vlist_from_value(script_app_data(script),args);
	int32_t y;
	int64_t number;
	(void)count;(void)result;
	if(!list||!ipcbus_value_as_int(args[1].value,&number)||number<0||
	   (uint64_t)number>SIZE_MAX){errno=EINVAL;return -1;}
	y=lv_obj_get_scroll_y(list->object);
	list->count=(size_t)number;
	if(aux_m3_vlist_set_count(list->native,list->count)<0)return -1;
	lv_obj_scroll_to_y(list->object,y,LV_ANIM_OFF);
	return 0;
}

static int ui_vlist_update_row(struct script *script,script_value *args,size_t count,
	script_value *result)
{
	ui_vlist *list=vlist_from_value(script_app_data(script),args);
	int64_t number;
	(void)count;(void)result;
	if(!list||!ipcbus_value_as_int(args[1].value,&number)||number<0||
	   (uint64_t)number>=list->count){errno=EINVAL;return -1;}
	return aux_m3_vlist_invalidate(list->native);
}

static int ui_vlist_selection(struct script *script,script_value *args,size_t count,
	script_value *result)
{
	ui_vlist *list=vlist_from_value(script_app_data(script),args);
	ipcbus_value *array;
	(void)count;
	if(!list)return -1;
	array=ipcbus_value_array();
	if(!array)return -1;
	for(size_t i=0;i<list->selected_count;i++)
		if(script_tree_append(array,ipcbus_value_int((int64_t)list->selected[i]))<0){script_tree_free(array);return -1;}
	result->value=array;return 0;
}

static int ui_vlist_scroll_to(struct script *script,script_value *args,size_t count,
	script_value *result)
{
	ui_vlist *list=vlist_from_value(script_app_data(script),args);
	int64_t number;
	(void)count;(void)result;
	if(!list||!ipcbus_value_as_int(args[1].value,&number)||number<0||
	   (uint64_t)number>=list->count){errno=EINVAL;return -1;}
	lv_obj_scroll_to_y(list->object,(int32_t)((uint64_t)number*(uint64_t)aux_m3_dp(56)),LV_ANIM_OFF);
	return 0;
}

static void ui_key_binding_delete(lv_event_t *event)
{
	ui_key_binding *binding=lv_event_get_user_data(event);
	if(!binding)return;
	script_callback_unref(binding->callback);
	free(binding);
}

static void ui_key_binding_event(lv_event_t *event)
{
	ui_key_binding *binding=lv_event_get_user_data(event);
	uint32_t code;
	ipcbus_value *payload;
	char text[2]={0};
	if(!binding||!binding->ui||binding->ui->closed)return;
	code=lv_event_get_key(event);
	if(code>=0x20&&code<0x7f)text[0]=(char)code;
	payload=ipcbus_value_map();
	if(!payload||
	   script_tree_set(payload,"keycode",ipcbus_value_int(code))<0||
	   script_tree_set(payload,"code",ipcbus_value_int(code))<0||
	   script_tree_set(payload,"value",ipcbus_value_int(1))<0||
	   script_tree_set(payload,"text",ipcbus_value_string(text))<0){
		script_tree_free(payload);return;
	}
	(void)event_queue_callback(binding->ui,binding->callback,payload);
}

static int ui_keys(struct script *script,script_value *args,size_t count,
	script_value *result)
{
	aux_lv_script_ui *ui=script_app_data(script);
	lv_obj_t *object;
	ui_key_binding *binding;
	(void)count;(void)result;
	if(!ui||!args[1].callback||handle_object(args,&object)<0)return -1;
	if(!(binding=calloc(1,sizeof(*binding))))return -1;
	binding->ui=ui;binding->callback=args[1].callback;binding->object=object;
	script_callback_ref(binding->callback);
	if(!lv_obj_add_event_cb(object,ui_key_binding_event,LV_EVENT_KEY,binding)||
	   !lv_obj_add_event_cb(object,ui_key_binding_delete,LV_EVENT_DELETE,binding)){
		script_callback_unref(binding->callback);free(binding);errno=ENOMEM;return -1;
	}
	return 0;
}

static int ui_shortcut(struct script *script,script_value *args,size_t count,
	script_value *result)
{
	aux_lv_script_ui *ui=script_app_data(script);
	lv_obj_t *root;
	ui_key_binding *binding;
	const char *shortcut;
	(void)count;(void)result;
	if(!ui||ui->closed||!args[1].callback||!(shortcut=value_string(args,NULL))||
	   strlen(shortcut)>=sizeof(binding->shortcut)||!(root=aux_lv_xml_root(ui->doc))){errno=EINVAL;return -1;}
	if(!(binding=calloc(1,sizeof(*binding))))return -1;
	binding->ui=ui;binding->callback=args[1].callback;binding->object=root;
	strcpy(binding->shortcut,shortcut);script_callback_ref(binding->callback);
	if(!lv_obj_add_event_cb(root,ui_key_binding_event,LV_EVENT_KEY,binding)||
	   !lv_obj_add_event_cb(root,ui_key_binding_delete,LV_EVENT_DELETE,binding)){
		script_callback_unref(binding->callback);free(binding);errno=ENOMEM;return -1;
	}
	return 0;
}

static int ui_menu(struct script *script,script_value *args,size_t count,
	script_value *result)
{
	ipcbus_value *options;
	script_value converted[2];
	int rc;
	(void)count;
	if(!args[0].value||ipcbus_value_type(args[0].value)!=IPCBUS_TYPE_ARRAY||!args[1].callback){errno=EINVAL;return -1;}
	options=ipcbus_value_map();
	if(!options||script_tree_set(options,"items",script_tree_clone(args[0].value))<0){script_tree_free(options);return -1;}
	converted[0]=(script_value){.value=options};converted[1]=(script_value){.callback=args[1].callback};
	rc=ui_sheet(script,converted,2,result);
	script_tree_free(options);
	return rc;
}

static int ui_image(struct script *script,script_value *args,size_t count,
	script_value *result)
{
	lv_obj_t *object;
	const char *source;
	(void)script;(void)count;(void)result;
	if(handle_object(args,&object)<0)return -1;
	source=value_string(args+1,NULL);
	if(!source){errno=EINVAL;return -1;}
	if(!lv_obj_check_type(object,&lv_image_class)){errno=ENOTSUP;return -1;}
	lv_image_set_src(object,source);
	return 0;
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
	};
	for(size_t i=0;i<sizeof(roles)/sizeof(*roles);i++)if(!strcmp(text,roles[i].name))return roles[i].role;
	return GUI_ACCESSIBILITY_ROLE_COUNT;
}

static int ui_a11y(struct script *script,script_value *args,size_t count,
	script_value *result)
{
	aux_lv_script_ui *ui=script_app_data(script);
	lv_obj_t *object;
	const ipcbus_value *options=args[1].value;
	const char *label,*role;
	(void)count;(void)result;
	if(!ui||!options||ipcbus_value_type(options)!=IPCBUS_TYPE_MAP||handle_object(args,&object)<0)return -1;
	label=map_string(options,"label");role=map_string(options,"role");
	if(label&&aux_lv_set_accessible_name(object,label)<0)return -1;
	if(role){gui_accessibility_role parsed=ui_role(role);if(parsed==GUI_ACCESSIBILITY_ROLE_COUNT){errno=EINVAL;return -1;}if(aux_lv_set_accessible_role(object,parsed)<0)return -1;}
	return 0;
}

static ipcbus_value*event_payload(ui_event*event){
	if(event->payload){
		ipcbus_value *payload=event->payload;
		event->payload=NULL;
		return payload;
	}
	ipcbus_value*payload=ipcbus_value_map();
	if(!payload)return NULL;
	if(script_tree_set(payload,"trigger",ipcbus_value_string(event->trigger))<0||
	   script_tree_set(payload,"target",ipcbus_value_string(event->target))<0||
	   script_tree_set(payload,"user_data",event->user_data?
		ipcbus_value_string(event->user_data):ipcbus_value_null())<0){
		script_tree_free(payload);
		return NULL;
	}
	return payload;
}

static void ui_nav_page_free(ui_nav_page *page)
{
	if(!page)return;
	if(page->owned&&page->object&&lv_obj_is_valid(page->object))
		lv_obj_delete(page->object);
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
		.id=strdup("root"),.object=root,.params=ipcbus_value_null(),.owned=false};
	if(!ui->nav_pages[0].id||!ui->nav_pages[0].params){
		ui_nav_page_free(ui->nav_pages);return -1;
	}
	ui->nav_depth=1;
	return 0;
}

static lv_obj_t *ui_nav_find_view(aux_lv_script_ui *ui,const char *view,bool *owned)
{
	lv_obj_t *object;
	const char *name;
	lv_obj_t *root=aux_lv_xml_root(ui->doc);
	lv_obj_t *parent=root?lv_obj_get_parent(root):NULL;
	if(owned)*owned=false;
	name=strrchr(view,'/');name=name?name+1:view;
	object=aux_lv_xml_find(ui->doc,name);
	if(object&&object!=root){
		if(parent&&lv_obj_get_parent(object)!=parent)
			lv_obj_set_parent(object,parent);
		return object;
	}
	if(!parent){errno=ENOENT;return NULL;}
	object=lv_obj_create(parent);
	if(!object)return NULL;
	lv_obj_set_size(object,LV_PCT(100),LV_PCT(100));
	if(owned)*owned=true;
	return object;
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
	ui_nav_page page={0};
	bool owned=false;
	ipcbus_value *params=NULL;
	if(!ui||ui->closed||!ui->doc){errno=ENOENT;return -1;}
	if(!(view=value_string(args,NULL))||!view[0]||strlen(view)>=AUX_LV_XML_PATH_MAX){
		errno=EINVAL;return -1;
	}
	if(ui_nav_ensure_root(ui)<0||ui_nav_params(count>1?args+1:NULL,&params)<0)return -1;
	if(!replace&&ui->nav_depth>=UI_NAV_MAX_DEPTH){script_tree_free(params);errno=E2BIG;return -1;}
	if(!(page.object=ui_nav_find_view(ui,view,&owned))){script_tree_free(params);return -1;}
	page.id=strdup(view);page.params=params;page.owned=owned;
	if(!page.id){ui_nav_page_free(&page);return -1;}
	if(replace){
		ui_nav_page *old=&ui->nav_pages[ui->nav_depth-1];
		(void)ui_nav_event(ui,ui->nav_leave,old,"leave");
		ui_nav_page_free(old);ui->nav_pages[ui->nav_depth-1]=page;
	}else{
		ui_nav_page *old=&ui->nav_pages[ui->nav_depth-1];
		(void)ui_nav_event(ui,ui->nav_leave,old,"leave");
		lv_obj_add_flag(old->object,LV_OBJ_FLAG_HIDDEN);
		ui->nav_pages[ui->nav_depth++]=page;
	}
	lv_obj_clear_flag(page.object,LV_OBJ_FLAG_HIDDEN);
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

static int nav_pop(struct script *script,script_value *args,size_t count,
	script_value *result)
{
	aux_lv_script_ui *ui=script_app_data(script);
	ui_nav_page top;
	(void)args;(void)count;
	if(!ui||ui->closed){errno=ENOENT;return -1;}
	if(ui_nav_ensure_root(ui)<0)return -1;
	if(ui->nav_depth<=1){result->value=ipcbus_value_bool(false);return result->value?0:-1;}
	top=ui->nav_pages[--ui->nav_depth];
	(void)ui_nav_event(ui,ui->nav_leave,&top,"leave");
	ui_nav_page_free(&top);
	lv_obj_clear_flag(ui->nav_pages[ui->nav_depth-1].object,LV_OBJ_FLAG_HIDDEN);
	(void)ui_nav_event(ui,ui->nav_resume,&ui->nav_pages[ui->nav_depth-1],"resume");
	ui->redraw=true;
	result->value=ipcbus_value_bool(true);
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
	if(!(handle=handle_new(ui,obj,NULL,UI_HANDLE_WIDGET)))return -1;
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
	const char*text;
	if(handle_object(args,&obj)<0)return -1;
	if(count==2&&!(text=value_string(args+1,NULL)))return -1;
	if(count==2){
		if(aux_lv_xml_object_display_attached(ui->doc,obj)){
			errno=EACCES;return -1;
		}
		inner = aux_m3_text_field_input(obj);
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
		} else if (inner) {
			const char *cur = lv_textarea_get_text(inner);

			if (!cur || strcmp(cur, text)) {
				lv_textarea_set_text(inner, text);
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
	inner = aux_m3_text_field_input(obj);
	if (lv_obj_check_type(obj, &lv_label_class)) {
		text = lv_label_get_text(obj);
	} else if (lv_obj_check_type(obj, &lv_checkbox_class)) {
		text = lv_checkbox_get_text(obj);
	} else if (lv_obj_check_type(obj, &lv_textarea_class)) {
		text = lv_textarea_get_text(obj);
	} else if (inner) {
		text = lv_textarea_get_text(inner);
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
	if(handle_object(args,&obj)<0)return -1;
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
	if(handle_object(args,&obj)<0)return -1;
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
	if(handle_object(args,&obj)<0)return -1;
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
	listener->ui=ui;
	listener->callback=args[1].callback;
	script_callback_ref(listener->callback);
	listener->linked=true;
	listener->next=ui->listeners;
	ui->listeners=listener;
	ui->listener_count++;
	if(!(handle=handle_new(ui,NULL,listener,UI_HANDLE_LISTENER))){
		listener_unlink(listener);free(listener->name);free(listener);return -1;
	}
	if(!(result->object=script_object_native(script,handle,handle_release))){
		handle_release(handle);return -1;
	}
	return 0;
}

static int ui_close(struct script*script,script_value*args,size_t count,script_value*result){
	aux_lv_script_ui*ui=script_app_data(script);
	(void)args;(void)count;(void)result;
	if(!ui){ errno=EINVAL;return -1; }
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
	if (ui->css)
		(void)aux_css_apply_object(ui->css, obj);
	ui->redraw = true;
	handle = handle_new(ui, obj, NULL, UI_HANDLE_WIDGET);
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
	if (handle_object(args, &parent) < 0)
		return -1;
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
	lv_obj_t *obj, *inner;
	const char *text = NULL;

	if (handle_object(args, &obj) < 0)
		return -1;
	inner = lv_obj_check_type(obj, &lv_textarea_class) ? obj :
		aux_m3_text_field_input(obj);
	if (!inner) {
		errno = ENOTSUP;
		return -1;
	}
	if (count == 2) {
		text = value_string(args + 1, NULL);
		if (!text)
			return -1;
		lv_textarea_set_placeholder_text(inner, text);
		ui->redraw = true;
	}
	text = lv_textarea_get_placeholder_text(inner);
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
	result->value=ipcbus_value_string(gettext(message));
	return result->value?0:-1;
}

static const script_api ui_apis[]={
	{"nav.push","sv?",'v',nav_push},
	{"nav.pop","",'v',nav_pop},
	{"nav.replace","sv?",'v',nav_replace},
	{"nav.on","sc",'-',nav_on},
	{"tr","s",'s',ui_tr},
	{"ui.dialog","vc",'o',ui_dialog},
	{"ui.sheet","vc",'o',ui_sheet},
	{"ui.progress","vc",'o',ui_progress},
	{"ui.progress.update","ov",'-',ui_progress_update},
	{"ui.overlay.close","o",'-',ui_overlay_close},
	{"ui.vlist","ov",'o',ui_vlist_create},
	{"ui.vlist.refresh","o",'-',ui_vlist_refresh},
	{"ui.vlist.setCount","oi",'-',ui_vlist_set_count},
	{"ui.vlist.updateRow","oi",'-',ui_vlist_update_row},
	{"ui.vlist.selection","o",'v',ui_vlist_selection},
	{"ui.vlist.scrollTo","oi",'-',ui_vlist_scroll_to},
	{"ui.keys","oc",'-',ui_keys},
	{"ui.shortcut","sc",'-',ui_shortcut},
	{"ui.menu","ac",'o',ui_menu},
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
	{"ui.close","",'-',ui_close},
	{"ui.create", "oss?", 'o', ui_create},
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
	ui->refs=1;ui->script=script;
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

int aux_lv_script_ui_dispatch(aux_lv_script_ui*ui,size_t max_events){
	size_t handled=0;
	if(!ui){ errno=EINVAL;return -1; }
	if(ui->dispatching){ errno=EBUSY;return -1; }
	if(ui->closed||ui->failed){ errno=ui->closed?ENOENT:ui->last_error?:EIO;return -1; }
	if(!max_events||max_events>UI_EVENT_MAX)max_events=UI_EVENT_MAX;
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
	return ui->failed?-1:0;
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
	(void)aux_lv_script_ui_close(ui);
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

int aux_lv_script_ui_queue_callback(
	aux_lv_script_ui *ui, struct script_callback *callback,
	const char *trigger, ipcbus_value *payload
)
{
	(void)trigger;
	return event_queue_callback(ui, callback, payload);
}
