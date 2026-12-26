/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"window-fake.h"
#include<errno.h>
#include<poll.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<unistd.h>
#include<sys/mman.h>

#define WINDOW_FAKE_PAGE 4096U

bool window_fake_arg_int(ipcbus_view args,const char*key,int64_t*value){
	return ipcbus_view_int(ipcbus_view_get(args,key),value);
}

bool window_fake_arg_bool(ipcbus_view args,const char*key,bool*value){
	return ipcbus_view_bool(ipcbus_view_get(args,key),value);
}

const char*window_fake_arg_string(ipcbus_view args,const char*key){
	return ipcbus_view_string(ipcbus_view_get(args,key),NULL);
}

bool window_fake_arg_shm(ipcbus_view args,const char*key,ipcbus_shm_ref*ref,void**address){
	if(!ipcbus_view_shm(ipcbus_view_get(args,key),ref))return false;
	return ipcbus_shm_map(ref,ref->writable,address)==0;
}

static uint32_t window_fake_bytes(uint32_t format){
	switch(format){
	case WINDOW_FORMAT_RGB565:case WINDOW_FORMAT_BGR565:return 2;
	case WINDOW_FORMAT_RGB888:case WINDOW_FORMAT_BGR888:return 3;
	default:return 4;
	}
}

/* A buffer at least size bytes long; the pixels move when it has to grow. */
int window_fake_reserve(window_fake*fake,size_t size){
	void*pixels;
	int fd;
	if(fake->pixels&&fake->pixels_size>=size)return 0;
	if((fd=ipcbus_shm_create("window-fake",size,&pixels))<0)return -1;
	window_fake_fini(fake);
	fake->buffer_fd=fd,fake->pixels=pixels,fake->pixels_size=size;
	return 0;
}

void window_fake_set_size(window_fake*fake,uint32_t width,uint32_t height){
	uint32_t bytes=window_fake_bytes(fake->info.format);
	fake->info.width=width,fake->info.height=height;
	fake->info.frame_width=width+fake->info.border_width*2U;
	fake->info.frame_height=height+fake->info.border_width*2U;
	fake->info.stride=(uint64_t)width*bytes+fake->stride_pad;
	fake->info.buffer_size=fake->info.stride*height;
	fake->info.generation++;
	fake->solid=false;
}

/* The pages the buffer takes: at least what the window's rows need, though a test changed them. */
static uint64_t window_fake_map_size(window_fake*fake){
	uint64_t size=(fake->info.buffer_size+WINDOW_FAKE_PAGE-1U)&~(uint64_t)(WINDOW_FAKE_PAGE-1U);
	if(fake->info.map_size<size)fake->info.map_size=size;
	return fake->info.map_size;
}

void window_fake_init(window_fake*fake,uint32_t width,uint32_t height){
	memset(fake,0,sizeof(*fake));
	fake->buffer_fd=-1;
	fake->create_id=17;
	fake->caps=(gui_window_caps){
		.features=WINDOW_FEATURE_MMAP|WINDOW_FEATURE_DAMAGE|WINDOW_FEATURE_EVENTS|
			WINDOW_FEATURE_INPUT|WINDOW_FEATURE_TITLE|WINDOW_FEATURE_BORDER|
			WINDOW_FEATURE_OPACITY|WINDOW_FEATURE_RESTACK|WINDOW_FEATURE_CONFIGURE_BUFFER_EVENTS,
		.supported_formats=WINDOW_FORMAT_BIT(WINDOW_FORMAT_ARGB8888)|WINDOW_FORMAT_BIT(WINDOW_FORMAT_RGB565),
		.width=width,
		.height=height,
		.preferred_format=WINDOW_FORMAT_ARGB8888,
		.output_generation=1,
			.eink=false,
	};
	fake->info.format=WINDOW_FORMAT_ARGB8888;
	fake->ui_probe=(gui_window_ui_probe){.attachment=77,.revision=1};
	(void)gui_eink_output_init(&fake->eink,width,height,true);
}

/* A fake never set up, zeroed as a static one is, has no buffer: descriptor 0 is not its. */
void window_fake_fini(window_fake*fake){
	if(fake->pixels){
		(void)munmap(fake->pixels,fake->pixels_size);
		(void)close(fake->buffer_fd);
	}
	fake->pixels=NULL,fake->pixels_size=0,fake->buffer_fd=-1;
}

void window_fake_events(window_fake*fake,const struct window_event*events,size_t count){
	struct window_event*normalized;
	if(count&&!(normalized=malloc(count*sizeof(*normalized))))return;
	if(!count)normalized=NULL;
	for(size_t index=0;index<count;index++){
		normalized[index]=events[index];
		if(normalized[index].type==WINDOW_EVENT_COMMIT_DONE&&
			!normalized[index].serial)
			normalized[index].serial=fake->pending_generation;
		if(normalized[index].type==WINDOW_EVENT_COMMIT_DONE&&
			!normalized[index].cookie)
			normalized[index].cookie=fake->pending_cookie;
		if(normalized[index].type==WINDOW_EVENT_COMMIT_DONE&&
			!normalized[index].frame)
			normalized[index].frame=fake->pending_frame;
	}
	for(size_t index=0;index<count;index++)
		if(normalized[index].type==WINDOW_EVENT_COMMIT_DONE&&fake->pending_frame&&
			(!normalized[index].cookie||normalized[index].cookie==fake->pending_cookie)&&
			(!normalized[index].serial||normalized[index].serial==fake->pending_generation)&&
			(!normalized[index].frame||normalized[index].frame==fake->pending_frame))
			fake->info.frame=fake->pending_frame,fake->pending_frame=0;
	if(fake->listener){
		gui_window_client_deliver(fake->listener,normalized,count);
		free(normalized);
		return;
	}
	for(size_t index=0;index<count&&fake->held_count<WINDOW_FAKE_HELD_EVENTS;index++)
		fake->held[fake->held_count++]=normalized[index];
	free(normalized);
}

static void window_fake_put_int(ipcbus_writer*writer,const char*key,int64_t value){
	ipcbus_write_key(writer,key);
	ipcbus_write_int(writer,value);
}

static void window_fake_put_bool(ipcbus_writer*writer,const char*key,bool value){
	ipcbus_write_key(writer,key);
	ipcbus_write_bool(writer,value);
}

/* The window's buffer as an answer shares it: the client takes a descriptor of its own. */
static int window_fake_answer_buffer(window_fake*fake,gui_window_answer*answer){
	ipcbus_writer*writer;
	int fd;
	if(window_fake_reserve(fake,(size_t)window_fake_map_size(fake))<0)return -1;
	if((fd=dup(fake->buffer_fd))<0)return -1;
	writer=gui_window_answer_begin(answer);
	window_fake_put_int(writer,"id",fake->info.id);
	window_fake_put_int(writer,"stride",(int64_t)fake->info.stride);
	window_fake_put_int(writer,"size",(int64_t)fake->info.buffer_size);
	window_fake_put_int(writer,"mapSize",(int64_t)fake->info.map_size);
	ipcbus_write_key(writer,"pixels");
	ipcbus_write_shm(writer,fd,0,fake->info.map_size,true);
	return gui_window_answer_finish(answer);
}

static int window_fake_answer_caps(window_fake*fake,gui_window_answer*answer){
	ipcbus_writer*writer=gui_window_answer_begin(answer);
	window_fake_put_int(writer,"features",fake->caps.features);
	window_fake_put_int(writer,"output",fake->caps.output_index);
	window_fake_put_int(writer,"formats",fake->caps.supported_formats);
	window_fake_put_int(writer,"format",fake->caps.preferred_format);
	window_fake_put_int(writer,"width",fake->caps.width);
	window_fake_put_int(writer,"height",fake->caps.height);
	window_fake_put_int(writer,"rotation",fake->caps.rotation);
	window_fake_put_int(writer,"generation",(int64_t)fake->caps.output_generation);
	window_fake_put_int(writer,"widthMm",fake->caps.width_mm);
	window_fake_put_int(writer,"heightMm",fake->caps.height_mm);
	window_fake_put_int(writer,"dpiX",fake->caps.dpi_x);
	window_fake_put_int(writer,"dpiY",fake->caps.dpi_y);
	window_fake_put_int(writer,"formFactor",fake->caps.form_factor);
	if(fake->caps.features&WINDOW_FEATURE_SAFE_AREA){
		ipcbus_write_key(writer,"clip");
		if(fake->caps.safe_area.clip.kind==GUI_CLIP_UNKNOWN)ipcbus_write_null(writer);
		else ipcbus_write_map_begin(writer);
		if(fake->caps.safe_area.clip.kind==GUI_CLIP_RECT){
			ipcbus_write_key(writer,"kind");ipcbus_write_string(writer,"rect");
			ipcbus_write_key(writer,"rect");ipcbus_write_map_begin(writer);
			ipcbus_write_key(writer,"x");ipcbus_write_int(writer,fake->caps.safe_area.clip.x);
			ipcbus_write_key(writer,"y");ipcbus_write_int(writer,fake->caps.safe_area.clip.y);
			ipcbus_write_key(writer,"width");ipcbus_write_int(writer,fake->caps.safe_area.clip.width);
			ipcbus_write_key(writer,"height");ipcbus_write_int(writer,fake->caps.safe_area.clip.height);
			ipcbus_write_map_end(writer);
		}else if(fake->caps.safe_area.clip.kind==GUI_CLIP_CIRCLE){
			ipcbus_write_key(writer,"kind");ipcbus_write_string(writer,"circle");
			ipcbus_write_key(writer,"center");ipcbus_write_map_begin(writer);
			ipcbus_write_key(writer,"x");ipcbus_write_int(writer,fake->caps.safe_area.clip.cx);
			ipcbus_write_key(writer,"y");ipcbus_write_int(writer,fake->caps.safe_area.clip.cy);
			ipcbus_write_map_end(writer);
			ipcbus_write_key(writer,"radius");ipcbus_write_int(writer,fake->caps.safe_area.clip.radius);
		}
		if(fake->caps.safe_area.clip.kind!=GUI_CLIP_UNKNOWN)ipcbus_write_map_end(writer);
		ipcbus_write_key(writer,"cutoutRects");
		ipcbus_write_array_begin(writer);
		for(size_t index=0;index<fake->caps.safe_area.cutout_count;index++){
			ipcbus_write_int(writer,fake->caps.safe_area.cutouts[index].x);
			ipcbus_write_int(writer,fake->caps.safe_area.cutouts[index].y);
			ipcbus_write_int(writer,fake->caps.safe_area.cutouts[index].width);
			ipcbus_write_int(writer,fake->caps.safe_area.cutouts[index].height);
		}
		ipcbus_write_array_end(writer);
		ipcbus_write_key(writer,"cornerRadii");
		ipcbus_write_array_begin(writer);
		for(size_t index=0;index<GUI_SAFE_AREA_CORNER_COUNT;index++)
			ipcbus_write_int(writer,fake->caps.safe_area.corner_radius[index]);
		ipcbus_write_array_end(writer);
	}
	window_fake_put_int(writer,"waveformModes",fake->caps.waveform_modes);
	window_fake_put_bool(writer,"temperatureSupported",fake->caps.temperature_supported);
	if(fake->caps.temperature_supported)
		window_fake_put_int(writer,"temperatureMillidegrees",fake->caps.temperature_millidegrees);
	return gui_window_answer_finish(answer);
}

static int window_fake_answer_info(window_fake*fake,gui_window_answer*answer){
	gui_window_info*info=&fake->info;
	ipcbus_writer*writer=gui_window_answer_begin(answer);
	window_fake_put_int(writer,"id",info->id);
	window_fake_put_int(writer,"desktop",info->desktop_id);
	window_fake_put_int(writer,"x",info->x);
	window_fake_put_int(writer,"y",info->y);
	window_fake_put_int(writer,"width",info->width);
	window_fake_put_int(writer,"height",info->height);
	window_fake_put_int(writer,"frameWidth",info->frame_width);
	window_fake_put_int(writer,"frameHeight",info->frame_height);
	window_fake_put_int(writer,"border",info->border_width);
	window_fake_put_int(writer,"format",info->format);
	window_fake_put_int(writer,"borderArgb",info->border_argb);
	window_fake_put_int(writer,"opacity",info->opacity);
	window_fake_put_int(writer,"z",info->z);
	window_fake_put_int(writer,"stride",(int64_t)info->stride);
	window_fake_put_int(writer,"size",(int64_t)info->buffer_size);
	window_fake_put_int(writer,"mapSize",(int64_t)window_fake_map_size(fake));
	window_fake_put_int(writer,"generation",(int64_t)info->generation);
	window_fake_put_int(writer,"capabilities",fake->info.capabilities);
	ipcbus_write_key(writer,"Navigation");
	ipcbus_write_map_begin(writer);
	window_fake_put_int(writer,"schema",1);
	window_fake_put_int(writer,"epoch",info->id?:1);
	window_fake_put_int(writer,"revision",info->navigation_revision?:1);
	ipcbus_write_key(writer,"mode");ipcbus_write_string(writer,
		info->navigation_immersive?"gestures":"buttons");
	window_fake_put_bool(writer,"immersive",info->navigation_immersive);
	window_fake_put_bool(writer,"handleVisible",info->navigation_handle_visible);
	window_fake_put_bool(writer,"backHandler",info->navigation_back_handler);
	ipcbus_write_map_end(writer);
	ipcbus_write_key(writer,"GestureExclusion");
	ipcbus_write_map_begin(writer);
	window_fake_put_int(writer,"schema",1);
	window_fake_put_int(writer,"epoch",info->id?:1);
	window_fake_put_int(writer,"revision",1);
	ipcbus_write_key(writer,"requestedRects");ipcbus_write_blob(writer,NULL,0);
	ipcbus_write_key(writer,"effectiveRects");ipcbus_write_blob(writer,NULL,0);
	ipcbus_write_map_end(writer);
	window_fake_put_int(writer,"frame",(int64_t)info->frame);
	window_fake_put_bool(writer,"visible",(info->flags&WINDOW_CREATE_VISIBLE)!=0);
	window_fake_put_bool(writer,"noInput",(info->flags&WINDOW_CREATE_NO_INPUT)!=0);
	window_fake_put_bool(writer,"noKeyboardFocus",(info->flags&WINDOW_CREATE_NO_KEYBOARD_FOCUS)!=0);
	window_fake_put_bool(writer,"secureInput",(info->flags&WINDOW_CREATE_SECURE_INPUT)!=0);
	window_fake_put_bool(writer,"focused",info->focused);
	return gui_window_answer_finish(answer);
}

static int window_fake_create(window_fake*fake,ipcbus_view args,gui_window_answer*answer){
	int64_t width=0,height=0,format=0,value;
	int64_t client=0;
	bool flag;
	if(!window_fake_arg_int(args,"width",&width)||!window_fake_arg_int(args,"height",&height)||
		!window_fake_arg_int(args,"format",&format)||width<=0||height<=0){errno=EINVAL;return -1;}
	(void)window_fake_arg_int(args,"client",&client);
	fake->title_before_create=fake->title[0]!=0;
	fake->info=(gui_window_info){.id=fake->create_id+(uint32_t)(client?client-1:0),
		.format=(uint32_t)format,.opacity=UINT8_MAX,.focused=true};
	if(window_fake_arg_int(args,"x",&value))fake->info.x=value;
	if(window_fake_arg_int(args,"y",&value))fake->info.y=value;
	if(window_fake_arg_int(args,"desktop",&value))fake->info.desktop_id=(uint32_t)value;
	if(window_fake_arg_int(args,"border",&value))fake->info.border_width=(uint32_t)value;
	if(window_fake_arg_int(args,"borderArgb",&value))fake->info.border_argb=(uint32_t)value;
	if(window_fake_arg_int(args,"opacity",&value))fake->info.opacity=(uint32_t)value;
	if(window_fake_arg_int(args,"capabilities",&value))fake->info.capabilities=(uint32_t)value;
	if(window_fake_arg_bool(args,"visible",&flag)&&flag)fake->info.flags|=WINDOW_CREATE_VISIBLE;
	if(window_fake_arg_bool(args,"noInput",&flag)&&flag)fake->info.flags|=WINDOW_CREATE_NO_INPUT;
	if(window_fake_arg_bool(args,"noKeyboardFocus",&flag)&&flag)fake->info.flags|=WINDOW_CREATE_NO_KEYBOARD_FOCUS;
	if(window_fake_arg_bool(args,"secureInput",&flag)&&flag)fake->info.flags|=WINDOW_CREATE_SECURE_INPUT;
	window_fake_set_size(fake,(uint32_t)width,(uint32_t)height);
	fake->info.generation=1;
	fake->created=true,fake->live_windows++;
	fake->creates++;
	return window_fake_answer_buffer(fake,answer);
}

static int window_fake_accessibility_set(window_fake*fake,ipcbus_view args,gui_window_answer*answer){
	const void*nodes,*text;
	size_t nodes_length=0,text_length=0;
	ipcbus_writer*writer;
	int64_t client=0;
	(void)window_fake_arg_int(args,"client",&client);
	if(fake->restrict_accessibility_client&&
		fake->accessibility_client&&client!=fake->accessibility_client){
		writer=gui_window_answer_begin(answer);
		window_fake_put_int(writer,"generation",fake->accessibility_sets+1U);
		return gui_window_answer_finish(answer);
	}
	nodes=ipcbus_view_blob(ipcbus_view_get(args,"nodes"),&nodes_length);
	text=ipcbus_view_blob(ipcbus_view_get(args,"text"),&text_length);
	if(nodes_length%sizeof(fake->accessibility_nodes[0])||nodes_length>sizeof(fake->accessibility_nodes)||
		text_length>sizeof(fake->accessibility_text)){errno=E2BIG;return -1;}
	if(nodes_length)memcpy(fake->accessibility_nodes,nodes,nodes_length);
	if(text_length)memcpy(fake->accessibility_text,text,text_length);
	fake->accessibility_count=nodes_length/sizeof(fake->accessibility_nodes[0]);
	fake->accessibility_text_length=text_length;
	fake->accessibility_client=(uint32_t)client;
	fake->accessibility_sets++;
	writer=gui_window_answer_begin(answer);
	window_fake_put_int(writer,"generation",fake->accessibility_sets);
	return gui_window_answer_finish(answer);
}

const struct window_accessibility_node*window_fake_accessibility_find(
	const window_fake*fake,const char*name,uint32_t role
){
	size_t length=strlen(name);
	for(size_t index=0;index<fake->accessibility_count;index++){
		const struct window_accessibility_node*node=&fake->accessibility_nodes[index];
		if(node->role==role&&node->name_length==length&&
			(size_t)node->name_offset+length<=sizeof(fake->accessibility_text)&&
			!memcmp(fake->accessibility_text+node->name_offset,name,length))return node;
	}
	return NULL;
}

void window_fake_accessibility_action(window_fake*fake,uint64_t node,uint32_t action,int64_t value){
	window_fake_accessibility_action_generation(fake,node,action,value,fake->accessibility_sets);
}

void window_fake_accessibility_action_generation(
	window_fake*fake,uint64_t node,uint32_t action,int64_t value,uint64_t generation
){
	window_fake_events(fake,&(struct window_event){
		.version=WINDOW_ABI_VERSION,
		.type=WINDOW_EVENT_ACCESSIBILITY_ACTION,
		.accessibility={.snapshot_generation=generation,.node_id=node,.action=action,.value=value},
	},1);
}

/* What the output would do with a call to method. */
static int window_fake_handle(window_fake*fake,const char*method,ipcbus_view args,gui_window_answer*answer){
	int64_t x,y,width,height;
	bool flag;
	if(!strcmp(method,"Open")){
		ipcbus_writer*writer=gui_window_answer_begin(answer);
		fake->opens++;
		window_fake_put_int(writer,"client",++fake->client_id);
		return gui_window_answer_finish(answer);
	}
	/* As the output does, a client that closes takes its window with it. */
	if(!strcmp(method,"Close")){
		fake->closes++;
		if(fake->live_windows)fake->live_windows--;
		fake->created=fake->live_windows!=0;
		return 0;
	}
	if(!strcmp(method,"Caps"))return window_fake_answer_caps(fake,answer);
	if(!strcmp(method,"UiProbe")){
		ipcbus_writer*writer=gui_window_answer_begin(answer);
		window_fake_put_int(writer,"attachment",(int64_t)fake->ui_probe.attachment);
		window_fake_put_int(writer,"revision",(int64_t)fake->ui_probe.revision);
		window_fake_put_int(writer,"serial",(int64_t)fake->ui_probe.serial);
		window_fake_put_int(writer,"dueNs",(int64_t)fake->ui_probe.due_ns);
		window_fake_put_int(writer,"state",(int64_t)fake->ui_probe.state);
		return gui_window_answer_finish(answer);
	}
	if(!strcmp(method,"UiCheckpoint")){
		int64_t attachment=0,serial=0;
		if(!window_fake_arg_int(args,"attachment",&attachment)||
			!window_fake_arg_int(args,"serial",&serial)||
			(uint64_t)attachment!=fake->ui_probe.attachment||
			(uint64_t)serial!=fake->ui_probe.serial){errno=ESTALE;return -1;}
		fake->ui_probe.state=WINDOW_UI_PROBE_ACKED;
		fake->ui_probe.due_ns=0;
		ipcbus_writer*writer=gui_window_answer_begin(answer);
		window_fake_put_int(writer,"revision",(int64_t)fake->ui_probe.revision);
		return gui_window_answer_finish(answer);
	}
	if(!strcmp(method,"Create"))return window_fake_create(fake,args,answer);
	if(!strcmp(method,"SetTitle")){
		const char*title=window_fake_arg_string(args,"title");
		if(!title||strlen(title)>=sizeof(fake->title)){errno=EINVAL;return -1;}
		strcpy(fake->title,title);
		return 0;
	}
	if(!strcmp(method,"SetGestureExclusion"))return 0;
	if(!strcmp(method,"SetNavigation")){
		fake->info.navigation_revision++;
		fake->info.navigation_immersive=window_fake_arg_bool(args,"immersive",&flag)&&flag;
		fake->info.navigation_handle_visible=window_fake_arg_bool(args,"handleVisible",&flag)&&flag;
		fake->info.navigation_back_handler=window_fake_arg_bool(args,"backHandler",&flag)&&flag;
		return 0;
	}
	if(!strcmp(method,"CompleteBack"))return 0;
	if(!fake->created){errno=ENODEV;return -1;}
	if(!strcmp(method,"Info"))return window_fake_answer_info(fake,answer);
	if(!strcmp(method,"Buffer")){fake->buffers++;return window_fake_answer_buffer(fake,answer);}
	if(!strcmp(method,"Destroy")){
		fake->destroys++;
		if(fake->live_windows)fake->live_windows--;
		fake->created=fake->live_windows!=0;
		return 0;
	}
	if(!strcmp(method,"Damage")){
		fake->damages++;
		fake->solid=false;
		fake->last_damage_full=!window_fake_arg_int(args,"width",&width);
		if(!fake->last_damage_full&&window_fake_arg_int(args,"height",&height)&&
			window_fake_arg_int(args,"x",&x)&&window_fake_arg_int(args,"y",&y))
			fake->last_damage=(gui_rect){(int32_t)x,(int32_t)y,(uint32_t)width,(uint32_t)height};
		return 0;
	}
	if(!strcmp(method,"Present")){
		ipcbus_writer*writer=gui_window_answer_begin(answer);
		int64_t cookie=0;
		fake->presents++;
		fake->solid=false;
		fake->last_present_full=window_fake_arg_bool(args,"full",&flag)&&flag;
		if(fake->eink.enabled){
			fake->pending_frame=fake->presents;
			if(window_fake_arg_int(args,"cookie",&cookie)&&cookie>=0)
				fake->pending_cookie=(uint64_t)cookie;
			else fake->pending_cookie=0;
			fake->pending_generation=++fake->eink.generation;
		}
		else fake->info.frame=fake->presents;
		window_fake_put_int(writer,"frame",fake->presents);
		if(fake->eink.enabled)window_fake_put_int(writer,"generation",fake->pending_generation);
		return gui_window_answer_finish(answer);
	}
	if(!strcmp(method,"CancelPresent")){
		if(fake->cancel_present_errno){errno=fake->cancel_present_errno;return -1;}
		fake->pending_frame=0,fake->pending_cookie=0,fake->pending_generation=0;
		return 0;
	}
	if(!strcmp(method,"Move")){
		if(!window_fake_arg_int(args,"x",&x)||!window_fake_arg_int(args,"y",&y)){errno=EINVAL;return -1;}
		fake->moves++,fake->info.x=x,fake->info.y=y;
		return 0;
	}
	if(!strcmp(method,"Resize")){
		if(!window_fake_arg_int(args,"width",&width)||!window_fake_arg_int(args,"height",&height)||
			width<=0||height<=0){errno=EINVAL;return -1;}
		fake->resizes++;
		window_fake_set_size(fake,(uint32_t)width,(uint32_t)height);
		return window_fake_answer_buffer(fake,answer);
	}
	if(!strcmp(method,"Restack")){fake->restacks++;return 0;}
	if(!strcmp(method,"SetVisible")){
		if(!window_fake_arg_bool(args,"visible",&flag)){errno=EINVAL;return -1;}
		fake->info.flags=flag?fake->info.flags|WINDOW_CREATE_VISIBLE:fake->info.flags&~WINDOW_CREATE_VISIBLE;
		return 0;
	}
	if(!strcmp(method,"SetSecureInput")){
		if(!window_fake_arg_bool(args,"secure",&flag)){errno=EINVAL;return -1;}
		fake->info.flags=flag?fake->info.flags|WINDOW_CREATE_SECURE_INPUT:
			fake->info.flags&~WINDOW_CREATE_SECURE_INPUT;
		return 0;
	}
	if(!strcmp(method,"SetOpacity")){
		if(!window_fake_arg_int(args,"opacity",&x)){errno=EINVAL;return -1;}
		fake->info.opacity=(uint32_t)x;
		return 0;
	}
	if(!strcmp(method,"SetSolid")){
		int64_t generation=0;
		ipcbus_view argb=ipcbus_view_get(args,"argb");
		fake->solids++;
		if(!argb.at||!window_fake_arg_int(args,"generation",&generation)){errno=EINVAL;return -1;}
		if((uint64_t)generation!=fake->info.generation){errno=ESTALE;return -1;}
		fake->solid=!ipcbus_view_is_null(argb);
		if(fake->solid&&!window_fake_arg_int(args,"argb",&x)){errno=EINVAL;return -1;}
		fake->solid_argb=fake->solid?(uint32_t)x:0;
		return 0;
	}
	if(!strcmp(method,"SetBorder")){
		if(!window_fake_arg_int(args,"width",&width)||!window_fake_arg_int(args,"argb",&x)){errno=EINVAL;return -1;}
		fake->info.border_width=(uint32_t)width,fake->info.border_argb=(uint32_t)x;
		return 0;
	}
	if(!strcmp(method,"AccessibilitySet"))return window_fake_accessibility_set(fake,args,answer);
	errno=ENOTSUP;
	return -1;
}

static int window_fake_call(
	void*opaque,const char*path,const char*method,ipcbus_writer*args,gui_window_answer*answer
){
	window_fake*fake=opaque;
	ipcbus_view view;
	int r;
	if(gui_window_args_view(args,&view)<0)return -1;
	strncpy(fake->path,path,sizeof(fake->path)-1);
	strncpy(fake->last_method,method,sizeof(fake->last_method)-1);
	fake->calls++;
	if(fake->fail_method&&!strcmp(fake->fail_method,method)){
		if(!fake->fail_count||!--fake->fail_count)fake->fail_method=NULL;
		errno=fake->fail_errno;
		return -1;
	}
	if(fake->hook&&(r=fake->hook(fake,method,view,answer))!=WINDOW_FAKE_UNHANDLED)return r;
	if(!strcmp(method,"SelectWaveform")||!strcmp(method,"SetPowerProfile")){
		errno=fake->output_owner?EOPNOTSUPP:EACCES;
		return -1;
	}
	return window_fake_handle(fake,method,view,answer);
}

static int window_fake_send(void*opaque,const char*path,const char*method,ipcbus_writer*args){
	gui_window_answer answer={0};
	int r=window_fake_call(opaque,path,method,args,&answer);
	/* Nobody waits for it: what it shares goes with it. */
	if(answer.written){
		for(uint32_t index=0;index<answer.fds.count;index++)(void)close(answer.fds.fds[index]);
		ipcbus_writer_fini(answer.writer);
		free(answer.writer);
	}
	return r;
}

static int window_fake_read_property(
	void*opaque,const char*path,const char*name,gui_window_answer*answer
){
	window_fake*fake=opaque;
	ipcbus_writer*writer;
	const void*data;
	size_t length;
	strlcpy(fake->property_path,path,sizeof(fake->property_path));
	strlcpy(fake->property_name,name,sizeof(fake->property_name));
	if(strcmp(name,"DisplayEndpointId")||fake->endpoint_property==WINDOW_FAKE_ENDPOINT_NONE){
		errno=ENOENT;
		return -1;
	}
	if(!(writer=malloc(sizeof(*writer)))){errno=ENOMEM;return -1;}
	ipcbus_writer_init(writer,NULL,0);
	if(fake->endpoint_property==WINDOW_FAKE_ENDPOINT_STRING)
		ipcbus_write_string(writer,"endpoint");
	else if(fake->endpoint_property==WINDOW_FAKE_ENDPOINT_ZERO)
		ipcbus_write_int(writer,0);
	else if(fake->endpoint_property==WINDOW_FAKE_ENDPOINT_NEGATIVE)
		ipcbus_write_int(writer,-1);
	else ipcbus_write_int(writer,fake->endpoint_id);
	if(ipcbus_writer_finish(writer,&data,&length)){
		int saved=writer->error;
		ipcbus_writer_fini(writer);
		free(writer);
		errno=saved?:ENOMEM;
		return -1;
	}
	answer->writer=writer,answer->written=true;
	answer->fds=(ipcbus_fdset){.fds=writer->fds,.count=writer->nfds};
	answer->value=ipcbus_view_root(data,length,&answer->fds);
	return 0;
}

static int window_fake_listen(void*opaque,gui_window_client*client){
	window_fake*fake=opaque;
	if(!fake->primary_listener)fake->primary_listener=client;
	fake->listener=client;
	client->eink_output=&fake->eink;
	if(fake->held_count)gui_window_client_deliver(client,fake->held,fake->held_count);
	fake->held_count=0;
	return 0;
}

static void window_fake_unlisten(void*opaque,gui_window_client*client){
	window_fake*fake=opaque;
	if(fake->listener==client)fake->listener=fake->primary_listener==client?NULL:
		fake->primary_listener;
	if(fake->primary_listener==client)fake->primary_listener=NULL;
}

/* The client draws straight into the fake's pixels. */
static void*window_fake_map(void*opaque,const ipcbus_shm_ref*ref){
	window_fake*fake=opaque;
	if(fake->fail_map){
		fake->fail_map=false;
		errno=ENOMEM;
		return MAP_FAILED;
	}
	if(!fake->pixels||ref->size>fake->pixels_size){errno=ENOMEM;return MAP_FAILED;}
	fake->maps++;
	return fake->pixels;
}

static int window_fake_unmap(void*opaque,const ipcbus_shm_ref*ref,void*address){
	window_fake*fake=opaque;
	(void)ref,(void)address;
	fake->unmaps++;
	return 0;
}

static int window_fake_wait(void*opaque,int timeout_ms){
	window_fake*fake=opaque;
	fake->waits++;
	fake->wait_timeout_ms=timeout_ms;
	if(fake->wait_hook)return fake->wait_hook(fake,timeout_ms);
	return 0;
}

/* Like the wait above it does not block, and only looks whether an fd is ready. */
static int window_fake_wait_wake(void*opaque,int wake_fd,int interrupt_fd,int timeout_ms,bool*woken){
	struct pollfd ready[2]={{.fd=wake_fd,.events=POLLIN},{.fd=interrupt_fd,.events=POLLIN}};
	if(poll(ready,2,0)<0)return -1;
	if((ready[0].revents|ready[1].revents)&POLLNVAL){errno=EBADF;return -1;}
	if(ready[0].revents|ready[1].revents)*woken=true;
	return window_fake_wait(opaque,timeout_ms);
}

const gui_window_client_ops window_fake_ops={
	.call=window_fake_call,
	.send=window_fake_send,
	.read_property=window_fake_read_property,
	.listen=window_fake_listen,
	.unlisten=window_fake_unlisten,
	.map=window_fake_map,
	.unmap=window_fake_unmap,
	.wait=window_fake_wait,
	.wait_wake=window_fake_wait_wake,
};
