/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<gui/window-client.h>
#include<gui/utf8.h>
#include"window-fake.h"
#include<errno.h>
#include<linux/input-event-codes.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<sys/eventfd.h>
#include<sys/wait.h>
#include<unistd.h>

#define WINDOW_CLIENT_HIGH_OUTPUT_INDEX 49U

typedef struct window_client_test window_client_test;

/* What the fake output keeps past the calls it answers itself. */
struct window_client_test{
	window_fake output;
	/* The last call the hook saw, its arguments copied. */
	char method[32];
	ipcbus_value*args;
	uint8_t clipboard[128];
	size_t clipboard_length;
	uint64_t clipboard_generation;
	bool clipboard_owned;
	bool manager;
	bool accessibility_owner;
	struct window_accessibility_node nodes[4];
	size_t node_count;
	char text[128];
	size_t text_length;
	uint64_t snapshot_generation;
	/* How many window queries the scene still moves under, and how many were made. */
	unsigned window_moves,window_queries;
	window_gesture_exclusion gesture_exclusions[2];
};

static window_client_test test;
static unsigned failures;
static unsigned cancel_frame_calls;

static void check(bool condition,const char*message){
	if(condition)return;
	failures++;
	printf("FAIL: %s\n",message);
}

static void named_check(bool condition,const char*message){
	check(condition,message);
	if(condition)printf("PASS: %s\n",message);
}
#define check_named named_check

static void test_feature_bits(void){
	check_named((WINDOW_FEATURE_EINK&WINDOW_FEATURE_SAFE_AREA)==0&&
		WINDOW_FEATURE_EINK==UINT32_C(0x00080000),
		"E-ink and safe-area capability bits remain independent");
}

/* An argument of the last call the hook saw. */
static int64_t arg_int(const char*key){
	int64_t value=-1;
	bool flag;
	ipcbus_value*entry=test.args?ipcbus_value_get(test.args,key):NULL;
	if(entry&&ipcbus_value_as_bool(entry,&flag))return flag;
	if(entry)(void)ipcbus_value_as_int(entry,&value);
	return value;
}

static bool arg_has(const char*key){
	return test.args&&ipcbus_value_get(test.args,key);
}

static const char*arg_string(const char*key){
	ipcbus_value*entry=test.args?ipcbus_value_get(test.args,key):NULL;
	return entry?ipcbus_value_as_string(entry,NULL):NULL;
}

static void put_int(ipcbus_writer*writer,const char*key,int64_t value){
	ipcbus_write_key(writer,key);
	ipcbus_write_int(writer,value);
}

static void put_bool(ipcbus_writer*writer,const char*key,bool value){
	ipcbus_write_key(writer,key);
	ipcbus_write_bool(writer,value);
}

static int answer_clipboard(gui_window_answer*answer,size_t copied,int error){
	ipcbus_writer*writer=gui_window_answer_begin(answer);
	put_int(writer,"generation",(int64_t)test.clipboard_generation);
	put_int(writer,"length",(int64_t)test.clipboard_length);
	put_int(writer,"format",test.clipboard_owned?WINDOW_CLIPBOARD_FORMAT_UTF8:WINDOW_CLIPBOARD_FORMAT_NONE);
	put_int(writer,"copied",(int64_t)copied);
	put_bool(writer,"owned",test.clipboard_owned);
	put_int(writer,"ownerWindow",test.clipboard_owned?17:WINDOW_UAPI_ID_AUTO);
	put_int(writer,"ownerPid",test.clipboard_owned?42:0);
	if(gui_window_answer_finish(answer)<0)return -1;
	if(error){errno=error;return -1;}
	return 0;
}

static int hook_clipboard(const char*method,ipcbus_view args,gui_window_answer*answer){
	ipcbus_shm_ref ref;
	void*text;
	size_t length;
	if(!strcmp(method,"ClipboardSet")){
		const void*data=ipcbus_view_blob(ipcbus_view_get(args,"text"),&length);
		if(!data&&window_fake_arg_shm(args,"text",&ref,&text)){
			length=(size_t)ref.size;
			if(length>sizeof(test.clipboard))length=sizeof(test.clipboard);
			memcpy(test.clipboard,text,length);
			(void)ipcbus_shm_unmap(&ref,text);
			test.clipboard_length=(size_t)ref.size;
		}else{
			if(length>sizeof(test.clipboard)){errno=EINVAL;return -1;}
			if(length)memcpy(test.clipboard,data,length);
			test.clipboard_length=length;
		}
		test.clipboard_owned=true,test.clipboard_generation++;
		return answer_clipboard(answer,0,0);
	}
	if(!strcmp(method,"ClipboardQuery"))return answer_clipboard(answer,0,0);
	if(!test.clipboard_owned)return answer_clipboard(answer,0,ENODATA);
	if(!window_fake_arg_shm(args,"text",&ref,&text))return answer_clipboard(answer,0,0);
	if(ref.size<test.clipboard_length&&arg_int("truncate")!=1){
		(void)ipcbus_shm_unmap(&ref,text);
		return answer_clipboard(answer,0,ENOSPC);
	}
	length=ref.size<test.clipboard_length?(size_t)ref.size:test.clipboard_length;
	memcpy(text,test.clipboard,length);
	(void)ipcbus_shm_unmap(&ref,text);
	return answer_clipboard(answer,length,0);
}

static int answer_manager(gui_window_answer*answer){
	ipcbus_writer*writer=gui_window_answer_begin(answer);
	put_bool(writer,"claimed",test.manager);
	put_bool(writer,"locked",true);
	put_int(writer,"generation",7);
	put_int(writer,"windows",1);
	put_int(writer,"focused",17);
	put_int(writer,"focusSerial",2);
	put_int(writer,"pointerX",-3);
	put_int(writer,"pointerY",12);
	put_bool(writer,"pointerPlaced",true);
	put_bool(writer,"pointerVisible",false);
	return gui_window_answer_finish(answer);
}

static int answer_manager_window(gui_window_answer*answer){
	ipcbus_writer*writer=gui_window_answer_begin(answer);
	put_int(writer,"index",0);
	put_int(writer,"id",17);
	put_int(writer,"client",3);
	put_int(writer,"desktop",2);
	put_int(writer,"pid",42);
	put_int(writer,"ownerTgid",40);
	put_int(writer,"ownerSid",40);
	put_int(writer,"ownerUid",1001);
	put_int(writer,"ownerGid",1001);
	put_bool(writer,"noKeyboardFocus",false);
	put_int(writer,"ownerBus",21);
	put_int(writer,"birth",19);
	put_int(writer,"x",-5);
	put_int(writer,"y",6);
	put_int(writer,"z",3);
	put_int(writer,"width",16);
	put_int(writer,"height",8);
	put_int(writer,"border",2);
	put_int(writer,"format",WINDOW_FORMAT_ARGB8888);
	put_int(writer,"opacity",220);
	put_int(writer,"generation",7);
	put_int(writer,"capabilities",WINDOW_WINDOW_CAPABILITY_RESIZE);
	put_int(writer,"frame",9);
	ipcbus_write_key(writer,"GestureExclusion");
	ipcbus_write_map_begin(writer);
	put_int(writer,"schema",1);
	put_int(writer,"epoch",17);
	put_int(writer,"revision",1);
	ipcbus_write_key(writer,"requestedRects");
	ipcbus_write_blob(writer,test.gesture_exclusions,sizeof(test.gesture_exclusions));
	ipcbus_write_key(writer,"effectiveRects");
	ipcbus_write_blob(writer,test.gesture_exclusions,sizeof(test.gesture_exclusions));
	ipcbus_write_map_end(writer);
	ipcbus_write_key(writer,"Navigation");
	ipcbus_write_map_begin(writer);
	put_int(writer,"schema",1);
	put_int(writer,"epoch",17);
	put_int(writer,"revision",1);
	ipcbus_write_key(writer,"mode");
	ipcbus_write_string(writer,"buttons");
	put_bool(writer,"immersive",false);
	put_bool(writer,"handleVisible",true);
	put_bool(writer,"backHandler",false);
	ipcbus_write_map_end(writer);
	ipcbus_write_key(writer,"title");
	ipcbus_write_string(writer,"Client");
	put_bool(writer,"visible",true);
	put_bool(writer,"focused",true);
	put_bool(writer,"manager",false);
	return gui_window_answer_finish(answer);
}

/* Snapshots and captures fill the caller's shared memory with 0x5a. */
static int hook_manager(const char*method,ipcbus_view args,gui_window_answer*answer){
	if(!strcmp(method,"ManagerClaim")){test.manager=true;return answer_manager(answer);}
	if(!strcmp(method,"ManagerRelease")){test.manager=false;return 0;}
	if(!strcmp(method,"ManagerStatus"))return answer_manager(answer);
	if(!strcmp(method,"ManagerWindow")){
		test.window_queries++;
		if(test.window_moves){
			test.window_moves--;
			errno=EAGAIN;
			return -1;
		}
		return answer_manager_window(answer);
	}
	if(!strcmp(method,"ManagerAction"))return 0;
	if(!strcmp(method,"ManagerSnapshot")||!strcmp(method,"ManagerCapture")){
		bool snapshot=!strcmp(method,"ManagerSnapshot");
		uint32_t width=snapshot?(uint32_t)arg_int("width"):10,height=snapshot?(uint32_t)arg_int("height"):4;
		size_t size=(size_t)width*height*4U;
		ipcbus_writer*writer;
		ipcbus_shm_ref ref;
		void*pixels;
		bool shared=window_fake_arg_shm(args,"pixels",&ref,&pixels);
		if(snapshot&&!shared){errno=EINVAL;return -1;}
		if(shared){
			if(ref.size<size){(void)ipcbus_shm_unmap(&ref,pixels);errno=ENOSPC;return -1;}
			memset(pixels,0x5a,size);
			(void)ipcbus_shm_unmap(&ref,pixels);
		}
		writer=gui_window_answer_begin(answer);
		if(!snapshot){
			put_int(writer,"width",width);
			put_int(writer,"height",height);
		}
		put_int(writer,"stride",width*4U);
		if(shared)put_int(writer,"copied",(int64_t)size);
		if(snapshot){
			put_int(writer,"frame",31);
			put_int(writer,"generation",7);
		}
		return gui_window_answer_finish(answer);
	}
	return WINDOW_FAKE_UNHANDLED;
}

static int answer_accessibility_owner(gui_window_answer*answer){
	ipcbus_writer*writer=gui_window_answer_begin(answer);
	put_bool(writer,"claimed",test.accessibility_owner);
	put_int(writer,"generation",5);
	put_int(writer,"windows",1);
	return gui_window_answer_finish(answer);
}

static int hook_accessibility(const char*method,ipcbus_view args,gui_window_answer*answer){
	ipcbus_writer*writer;
	if(!strcmp(method,"AccessibilitySet")){
		size_t node_bytes=0,text_length=0;
		const void*nodes=ipcbus_view_blob(ipcbus_view_get(args,"nodes"),&node_bytes);
		const void*text=ipcbus_view_blob(ipcbus_view_get(args,"text"),&text_length);
		if(node_bytes%sizeof(test.nodes[0])||node_bytes>sizeof(test.nodes)||text_length>sizeof(test.text)){
			errno=EINVAL;
			return -1;
		}
		if(node_bytes)memcpy(test.nodes,nodes,node_bytes);
		if(text_length)memcpy(test.text,text,text_length);
		test.node_count=node_bytes/sizeof(test.nodes[0]),test.text_length=text_length;
		writer=gui_window_answer_begin(answer);
		put_int(writer,"generation",(int64_t)++test.snapshot_generation);
		return gui_window_answer_finish(answer);
	}
	if(!strcmp(method,"AccessibilityClaim")){test.accessibility_owner=true;return answer_accessibility_owner(answer);}
	if(!strcmp(method,"AccessibilityRelease")){test.accessibility_owner=false;return 0;}
	if(!strcmp(method,"AccessibilityStatus"))return answer_accessibility_owner(answer);
	if(!strcmp(method,"AccessibilityWindow")){
		writer=gui_window_answer_begin(answer);
		put_int(writer,"index",0);
		put_int(writer,"id",17);
		put_int(writer,"pid",42);
		put_int(writer,"generation",5);
		put_int(writer,"snapshotGeneration",(int64_t)test.snapshot_generation);
		put_int(writer,"nodes",(int64_t)test.node_count);
		put_int(writer,"textLength",(int64_t)test.text_length);
		return gui_window_answer_finish(answer);
	}
	if(!strcmp(method,"AccessibilityRead")){
		ipcbus_shm_ref node_ref,text_ref;
		void*nodes=NULL,*text=NULL;
		int error=0;
		if(!window_fake_arg_shm(args,"nodes",&node_ref,&nodes))node_ref.size=0;
		if(!window_fake_arg_shm(args,"text",&text_ref,&text))text_ref.size=0;
		if((uint64_t)arg_int("generation")!=test.snapshot_generation)error=EAGAIN;
		else if(node_ref.size<test.node_count*sizeof(test.nodes[0])||text_ref.size<test.text_length)error=ENOSPC;
		else{
			if(test.node_count)memcpy(nodes,test.nodes,test.node_count*sizeof(test.nodes[0]));
			if(test.text_length)memcpy(text,test.text,test.text_length);
		}
		if(nodes)(void)ipcbus_shm_unmap(&node_ref,nodes);
		if(text)(void)ipcbus_shm_unmap(&text_ref,text);
		writer=gui_window_answer_begin(answer);
		put_int(writer,"id",17);
		put_int(writer,"windowGeneration",5);
		put_int(writer,"generation",(int64_t)test.snapshot_generation);
		put_int(writer,"nodeCount",(int64_t)test.node_count);
		put_int(writer,"textLength",(int64_t)test.text_length);
		if(gui_window_answer_finish(answer)<0)return -1;
		if(error){errno=error;return -1;}
		return 0;
	}
	if(!strcmp(method,"AccessibilityAction"))return 0;
	return WINDOW_FAKE_UNHANDLED;
}

static int answer_desktop(gui_window_answer*answer,uint32_t id){
	ipcbus_writer*writer=gui_window_answer_begin(answer);
	put_int(writer,"id",id);
	put_int(writer,"windows",3);
	put_int(writer,"generation",8);
	put_bool(writer,"active",id==2);
	return gui_window_answer_finish(answer);
}

/* Every call is recorded; the ones the fake does not know are answered here. */
static int test_hook(window_fake*fake,const char*method,ipcbus_view args,gui_window_answer*answer){
	int r;
	(void)fake;
	ipcbus_value_free(test.args);
	test.args=ipcbus_value_from_view(args);
	strncpy(test.method,method,sizeof(test.method)-1);
	if(!strncmp(method,"Clipboard",9))return hook_clipboard(method,args,answer);
	if((r=hook_manager(method,args,answer))!=WINDOW_FAKE_UNHANDLED)return r;
	if((r=hook_accessibility(method,args,answer))!=WINDOW_FAKE_UNHANDLED)return r;
	if(!strcmp(method,"CancelFrame")){cancel_frame_calls++;return 0;}
	if(!strcmp(method,"DesktopCreate")||!strcmp(method,"DesktopGet"))
		return answer_desktop(answer,arg_has("index")?(uint32_t)arg_int("index")+1U:(uint32_t)arg_int("id"));
	if(!strcmp(method,"DesktopDestroy")||!strcmp(method,"DesktopActivate")||!strcmp(method,"SetDesktop"))return 0;
	if(!strcmp(method,"SetGestureExclusion")||!strcmp(method,"SetNavigation"))return 0;
	if(!strcmp(method,"BootLogo"))return 0;
	return WINDOW_FAKE_UNHANDLED;
}

static void test_reset(void){
	window_fake_fini(&test.output);
	ipcbus_value_free(test.args);
	memset(&test,0,sizeof(test));
	window_fake_init(&test.output,800,600);
	test.output.caps.features|=WINDOW_FEATURE_DESKTOPS|WINDOW_FEATURE_MANAGER|WINDOW_FEATURE_CLIPBOARD|
		WINDOW_FEATURE_ACCESSIBILITY|WINDOW_FEATURE_MANAGER_SNAPSHOT|WINDOW_FEATURE_MANAGER_CAPTURE|
		WINDOW_FEATURE_PHYSICAL_SIZE|WINDOW_FEATURE_SAFE_AREA;
	test.output.caps.output_index=WINDOW_CLIENT_HIGH_OUTPUT_INDEX;
	test.output.caps.dpi_x=160,test.output.caps.dpi_y=161;
	test.output.caps.safe_area.cutout_count=1;
	test.output.caps.safe_area.clip=(gui_clip){
		.kind=GUI_CLIP_CIRCLE,.cx=400,.cy=300,.radius=300,
	};
	test.output.caps.safe_area.cutouts[0]=(gui_cutout){
		.x=120,.y=8,.width=48,.height=24,
	};
	test.output.caps.safe_area.corner_radius[0]=12;
	test.output.hook=test_hook;
	test.clipboard_generation=1;
	test.snapshot_generation=1;
}

static void test_open_create(gui_window_client*client){
	gui_window_create_options options={
		.flags=WINDOW_CREATE_VISIBLE|WINDOW_CREATE_NO_KEYBOARD_FOCUS,
		.id=WINDOW_UAPI_ID_AUTO,
		.desktop_id=WINDOW_UAPI_DESKTOP_ACTIVE,
		.x=20,
		.y=30,
		.width=16,
		.height=8,
		.border_width=2,
		.format=WINDOW_FORMAT_ARGB8888,
		.border_argb=0xff102030,
		.opacity=220,
		.capabilities=WINDOW_WINDOW_CAPABILITY_RESIZE,
		.cookie=11,
	};
	gui_safe_area area;
	uint32_t id=0,dpi=0;
	char configuration_path[64];
	errno=0;
	check(gui_window_client_open(client,UINT32_MAX)<0&&errno==ERANGE&&!test.output.opens,
		"window client reserves the all-ones output index as an internal sentinel");
	check(gui_window_client_open(client,WINDOW_CLIENT_HIGH_OUTPUT_INDEX)==0&&test.output.opens==1&&
		!strcmp(test.output.path,"/kernel/window/49")&&gui_window_client_is_open(client)&&
		client->id==1&&client->caps_valid&&client->caps.output_index==WINDOW_CLIENT_HIGH_OUTPUT_INDEX&&
		test.output.listener==client,
		"window client opens a high-index output's object and hears its events before it has a client");
	check(gui_window_caps_dpi(&client->caps,&dpi)==0&&dpi==161,
		"window client averages the output's physical density");
	check(gui_window_caps_safe_area(&client->caps,&area)==0&&area.cutout_count==1&&
		area.cutouts[0].x==120&&area.cutouts[0].height==24&&
		area.corner_radius[0]==12&&area.clip.kind==GUI_CLIP_CIRCLE&&
		area.clip.cx==400&&area.clip.radius==300,
		"window client exposes the panel cutout geometry from Caps");
	puts("watch Caps discriminated clip: passed");
	errno=0;
	check(gui_window_client_open(client,0)<0&&errno==EBUSY,"an open window client refuses a second output");
	check(gui_window_client_create(client,&options,&id)==0&&id==17&&
		client->created&&client->info_valid&&client->info.width==16&&client->info.x==20&&
		client->info.flags==(WINDOW_CREATE_VISIBLE|WINDOW_CREATE_NO_KEYBOARD_FOCUS)&&
		client->info.border_width==2&&client->info.opacity==220&&client->buffer.fd>=0&&
		client->buffer.writable&&client->buffer.size==4096,
		"window client creates a surface, keeps its shared buffer and caches authoritative info");
	check(gui_window_client_configuration_path(client,configuration_path,
		 sizeof(configuration_path))==0&&
		!strcmp(configuration_path,"/desktop/wm/49/windows/17"),
		"configuration paths use the created window id rather than the client handle");
	check(client->info.navigation_epoch!=0&&
		client->info.navigation_mode==WINDOW_NAVIGATION_MODE_BUTTONS&&
		(client->info.capabilities&WINDOW_WINDOW_CAPABILITY_RESIZE),
		"window metadata publishes a nonzero epoch, navigation mode and capabilities");
	check(gui_window_client_map(client)==0&&gui_window_client_pixels(client)==test.output.pixels&&
		gui_window_client_mapping_size(client)==4096&&test.output.maps==1&&!test.output.buffers,
		"window client maps the buffer its creation shared without asking again");
	errno=0;
	check(gui_window_client_create(client,&options,&id)<0&&errno==EBUSY,"a client holds one window");
}

static void test_resize(gui_window_client*client){
	unsigned maps=test.output.maps,unmaps=test.output.unmaps;
	test.output.fail_method="Resize",test.output.fail_errno=ENOMEM;
	errno=0;
	check(gui_window_client_resize(client,32,8,21)<0&&errno==ENOMEM&&client->mapping==test.output.pixels&&
		test.output.unmaps==unmaps,
		"failed resize keeps the current mapping");
	check(gui_window_client_resize(client,1024,8,22)==0&&client->info.width==1024&&
		client->mapping_size==32768&&test.output.unmaps==unmaps+1&&test.output.maps==maps+1&&
		test.output.resizes==1,
		"successful resize maps the new buffer the answer shared");
	check(gui_window_client_remap(client)==0&&test.output.buffers==1&&client->mapping_size==32768,
		"explicit remap asks for the current buffer");
	window_fake_set_size(&test.output,512,8);
	check(gui_window_client_sync_mapping(client)==0&&client->info.width==512&&test.output.buffers==2,
		"a geometry change seen before its configure replaces the buffer");
}

static void test_controls(gui_window_client*client){
	uint64_t frame=0;
	char long_title[WINDOW_TITLE_MAX+1];
	char malformed_title[]="bad\xc3";
	check(gui_window_client_move(client,-4,9,30)==0&&client->info_valid==false&&
		test.output.info.x==-4&&test.output.info.y==9,"move sends the position");
	check(gui_window_client_set_border(client,3,0xff00ff00,31)==0&&test.output.info.border_width==3&&
		test.output.info.border_argb==0xff00ff00,"set border sends width and colour");
	check(gui_window_client_set_visible(client,false,32)==0&&!(test.output.info.flags&WINDOW_CREATE_VISIBLE),
		"set visible sends the flag");
	check(gui_window_client_set_opacity(client,90,33)==0&&test.output.info.opacity==90,"set opacity sends the value");
	check(gui_window_client_set_solid(client,&(uint32_t){0xff102030})==0&&test.output.solid&&
		test.output.solid_argb==0xff102030&&gui_window_client_set_solid(client,NULL)==0&&!test.output.solid,
		"set solid sends the colour, and takes it back");
	errno=0;
	check(gui_window_client_restack(client,9,34)<0&&errno==EINVAL&&
		gui_window_client_restack(client,WINDOW_RESTACK_RAISE,35)==0&&test.output.restacks==1,
		"restack validates and sends its direction");
	check(gui_window_client_set_title(client,"Client")==0&&!strcmp(test.output.title,"Client"),"title is sent");
	errno=0;
	check(gui_window_client_set_title(client,malformed_title)<0&&errno==EILSEQ,
		"window client rejects malformed UTF-8 titles");
	{
		window_gesture_exclusion valid={.x=2,.y=1,.width=6,.height=5};
		window_gesture_exclusion invalid={.x=510,.y=4,.width=8,.height=5};
		unsigned calls=test.output.calls;
		check(gui_window_client_set_gesture_exclusion(client,&valid,1,
			client->info.gesture_exclusion_epoch,1)==0&&
			!strcmp(test.method,"SetGestureExclusion"),
			"an app can publish a bounded local edge-back exclusion");
		calls=test.output.calls;
		errno=0;
		check(gui_window_client_set_gesture_exclusion(client,&invalid,1,
			client->info.gesture_exclusion_epoch,1)<0&&errno==EINVAL&&
			test.output.calls==calls,
			"an app cannot publish an exclusion outside its window");
		errno=0;
		check(gui_window_client_set_gesture_exclusion(
			client,&valid,WINDOW_GESTURE_EXCLUSION_MAX+1U,
			client->info.gesture_exclusion_epoch,1
		)<0&&errno==EINVAL&&test.output.calls==calls,
			"an app cannot exceed the exclusion rectangle limit");
		check(gui_window_client_set_navigation(client,true,false,true,
			client->info.navigation_epoch,client->info.navigation_revision)==0&&
			!strcmp(test.method,"SetNavigation")&&arg_int("schema")==1&&
			arg_int("expectedEpoch")==client->info.navigation_epoch&&
			arg_int("expectedRevision")==client->info.navigation_revision&&
			arg_int("immersive")==1&&arg_int("handleVisible")==0&&
			arg_int("backHandler")==1,
			"an app publishes versioned per-window navigation state");
	}
	memset(long_title,'x',sizeof(long_title)-1),long_title[sizeof(long_title)-1]=0;
	errno=0;
	check(gui_window_client_set_title(client,long_title)<0&&errno==ENAMETOOLONG,"long titles are refused");
	check(gui_window_client_damage(client,&(gui_rect){1,2,3,4},36)==0&&!test.output.last_damage_full&&
		test.output.last_damage.x==1&&test.output.last_damage.height==4&&
		gui_window_client_damage(client,NULL,37)==0&&test.output.last_damage_full,
		"damage sends a rectangle, or none for the whole window");
	errno=0;
	check(gui_window_client_damage(client,&(gui_rect){-1,0,1,1},38)<0&&errno==EINVAL,
		"damage refuses a rectangle outside the window");
	check(gui_window_client_present(client,true,39,&frame)==0&&frame==test.output.presents&&
		test.output.last_present_full,"present answers its frame");
	check(gui_window_client_boot_logo(client,WINDOW_BOOT_LOGO_EXIT,5,6,64)==0&&!strcmp(test.method,"BootLogo")&&
		arg_int("exit")==1&&arg_int("x")==5&&arg_int("size")==64&&!arg_has("done"),
		"boot logo hand-over names what it asks for");
}

static void test_eink_present_lifecycle(gui_window_client*client){
	gui_rect damage={1,1,2,2};
	uint64_t frame;
	struct window_event event;
	test.output.caps.eink=true;
	test.output.eink.capable=true;
	test.output.eink.policy.refresh_hz=1;
	test.output.eink.policy.update_ms=120;
	test.output.eink.policy.partial_limit=3;
	check(gui_window_client_set_output_eink(client,true)==0,
		"E-ink policy binds to the window client");
	{
		ipcbus_writer args;
		ipcbus_writer_init(&args,NULL,0);
		ipcbus_write_map_begin(&args);
		ipcbus_write_key(&args,"client");ipcbus_write_int(&args,client->id);
		ipcbus_write_key(&args,"waveform");ipcbus_write_int(&args,1);
		errno=0;
		check(gui_window_client_call_writer(client,"SelectWaveform",&args,NULL)<0&&errno==EACCES,
			"ordinary window clients cannot select an output waveform");
	}
	{
		ipcbus_writer args;
		ipcbus_writer_init(&args,NULL,0);
		ipcbus_write_map_begin(&args);
		ipcbus_write_key(&args,"client");ipcbus_write_int(&args,client->id);
		ipcbus_write_key(&args,"profile");ipcbus_write_int(&args,1);
		errno=0;
		check(gui_window_client_call_writer(client,"SetPowerProfile",&args,NULL)<0&&errno==EACCES,
			"ordinary window clients cannot set output power policy");
	}
	test.output.output_owner=true;
	{
		ipcbus_writer args;
		ipcbus_writer_init(&args,NULL,0);
		ipcbus_write_map_begin(&args);
		ipcbus_write_key(&args,"client");ipcbus_write_int(&args,client->id);
		ipcbus_write_key(&args,"waveform");ipcbus_write_int(&args,1);
		errno=0;
		check_named(gui_window_client_call_writer(client,"SelectWaveform",&args,NULL)<0&&errno==EOPNOTSUPP,
			"the output owner is told waveform control is unsupported");
	}
	{
		ipcbus_writer args;
		ipcbus_writer_init(&args,NULL,0);
		ipcbus_write_map_begin(&args);
		ipcbus_write_key(&args,"client");ipcbus_write_int(&args,client->id);
		ipcbus_write_key(&args,"profile");ipcbus_write_int(&args,1);
		errno=0;
		check_named(gui_window_client_call_writer(client,"SetPowerProfile",&args,NULL)<0&&errno==EOPNOTSUPP,
			"the output owner is told power control is unsupported");
	}
	test.output.output_owner=false;
	for(unsigned update=0;update<3;update++){
		check(gui_window_client_damage(client,&damage,100+update)==0,
			"E-ink damage is accepted before a partial present");
		if(update==0)
			check(gui_window_client_damage(client,&(gui_rect){8,4,3,2},200)==0&&
				client->eink_damage.x==1&&client->eink_damage.y==1&&
				client->eink_damage.width==10&&client->eink_damage.height==5,
				"damage rectangles merge before one E-ink request");
		sleep(2);
		errno=0;
		check(gui_window_client_present(client,false,300+update,&frame)<0&&errno==EINPROGRESS&&
			!test.output.last_present_full&&client->eink_output->state.pending,
			"the first three E-ink requests submit as pending partial updates");
		sleep(1);
		window_fake_events(&test.output,&(struct window_event){
			.version=WINDOW_ABI_VERSION,.type=WINDOW_EVENT_COMMIT_DONE,.frame=frame,
		},1);
		check(gui_window_client_next_event(client,&event)==1&&event.type==WINDOW_EVENT_COMMIT_DONE&&
			client->eink_output->state.partial_updates==update+1&&
			!client->eink_output->state.pending&&!client->eink_damage_valid,
			"controller completion commits each partial update");
	}
	check_named(gui_window_client_damage(client,&damage,400)==0&&
		sleep(2)==0&&
		gui_window_client_present(client,false,401,&frame)<0&&errno==EINPROGRESS&&
		test.output.last_present_full&&client->eink_output->state.pending,
		"gui_window_client_present promotes ghosting exhaustion to full refresh");
	sleep(2);
	window_fake_events(&test.output,&(struct window_event){
		.version=WINDOW_ABI_VERSION,.type=WINDOW_EVENT_COMMIT_DONE,.frame=frame,
	},1);
	check_named(gui_window_client_next_event(client,&event)==1&&
		client->eink_output->state.partial_updates==0&&client->eink_output->state.full_updates==1,
		"a completed full refresh clears the output ghosting budget");
	gui_window_client_eink_retire(client);
	gui_window_client_eink_retire(client);
	test.output.fail_method="Present";
	test.output.fail_errno=ETIMEDOUT;
	check(gui_window_client_damage(client,&damage,450)==0&&
		gui_window_client_present(client,false,451,&frame)<0&&
		!client->eink_damage_valid&&!client->eink_output->state.pending&&
		client->eink_output->state.partial_updates==0,
		"a failed Present cancels its merged damage without counting a refresh");
	gui_window_client_eink_cancel(client);
	check(!client->eink_damage_valid&&client->eink_output->state.partial_updates==0,
		"cancelling an already retired request remains idempotent");
	check(gui_window_client_damage(client,&damage,500)==0&&
		gui_window_client_present(client,false,501,&frame)<0&&errno==EINPROGRESS&&
		!test.output.last_present_full,
		"retiring a request clears ghosting and pacing state without a full refresh");
	check(gui_window_client_set_output_eink(client,false)==0,
		"disabling E-ink retires the client policy");
}

static void test_external_resize_after_map(gui_window_client*client){
	window_fake_set_size(&test.output,256,8);
	test.output.fail_method="Damage",test.output.fail_errno=EINVAL;
	errno=0;
	check(gui_window_client_damage(client,&(gui_rect){500,0,1,1},40)<0&&errno==EAGAIN&&client->mapping_stale,
		"damage that finds the window shrunk marks the mapping stale");
	errno=0;
	check(gui_window_client_present(client,false,41,NULL)<0&&errno==EAGAIN,"a stale mapping presents nothing");
	check(gui_window_client_remap(client)==0&&!client->mapping_stale&&client->info.width==256,
		"remap recovers from the external resize");
}

static void test_desktops(gui_window_client*client){
	gui_window_desktop desktop={0};
	check(gui_window_client_desktop_create(client,2,&desktop)==0&&desktop.id==2&&desktop.active&&
		desktop.window_count==3&&desktop.generation==8,"desktop creation answers the desktop");
	check(gui_window_client_desktop_get_index(client,4,&desktop)==0&&arg_int("index")==4&&!arg_has("id")&&
		desktop.id==5&&!desktop.active,"desktop lookup by place names the index");
	check(gui_window_client_desktop_activate(client,5)==0&&!strcmp(test.method,"DesktopActivate")&&
		arg_int("id")==5,"desktop activation names the desktop");
	check(gui_window_client_set_desktop(client,5)==0&&arg_int("desktop")==5,"a window moves to a desktop");
}

static void test_clipboard(gui_window_client*client){
	gui_window_clipboard_status status;
	gui_window_clipboard_read read;
	uint64_t generation=0;
	char text[8]={0},*large;
	check(gui_window_client_clipboard_set_text(client,"copy",4,&generation)==0&&generation==2&&
		test.clipboard_length==4&&!memcmp(test.clipboard,"copy",4),"clipboard text is sent in the message");
	check(gui_window_client_clipboard_query(client,&status)==0&&status.flags==WINDOW_CLIPBOARD_STATUS_OWNED&&
		status.length==4&&status.owner_window_id==17&&status.owner_pid==42,"clipboard status is read");
	check(gui_window_client_clipboard_read_text(client,2,text,sizeof(text),false,&read)==0&&
		read.copied==4&&!memcmp(text,"copy",4),"clipboard text comes back through shared memory");
	errno=0;
	check(gui_window_client_clipboard_read_text(client,2,text,2,false,&read)<0&&errno==ENOSPC&&
		read.length==4&&!read.copied,"a short read fails with the length to retry with");
	check(gui_window_client_clipboard_read_text(client,2,text,2,true,&read)==0&&read.copied==2,
		"a truncating read copies what fits");
	if((large=malloc(70000))){
		memset(large,'a',70000);
		check(gui_window_client_clipboard_set_text(client,large,70000,NULL)==0&&test.clipboard_length==70000&&
			test.clipboard[0]=='a',"text too long for a message goes through shared memory");
		free(large);
	}
	test.clipboard_owned=false,test.clipboard_length=0;
	errno=0;
	check(gui_window_client_clipboard_read_text(client,0,text,sizeof(text),false,&read)<0&&errno==ENODATA&&
		read.format==WINDOW_CLIPBOARD_FORMAT_NONE,"an empty clipboard reads ENODATA with its state");
}

static void test_manager(gui_window_client*client){
	gui_window_manager_status status;
	gui_window_manager_window window;
	gui_window_snapshot snapshot;
	gui_window_capture capture;
	uint8_t pixels[3*2*4]={0},*screen;
	check(gui_window_client_manager_claim(client,&status)==0&&client->manager_claimed&&
		status.flags==(WINDOW_MANAGER_CLAIMED|WINDOW_MANAGER_POINTER|WINDOW_MANAGER_LOCKED)&&
		status.pointer_x==-3&&
		status.focused_id==17&&status.focus_serial==2,"manager claim answers the scene");
	check(gui_window_client_manager_window(client,WINDOW_QUERY_BY_ID,0,17,7,&window)==0&&
		arg_int("id")==17&&arg_int("generation")==7&&!arg_has("index")&&
		window.flags==(WINDOW_STATE_VISIBLE|WINDOW_STATE_FOCUSED)&&window.x==-5&&window.owner_pid==42&&
		window.owner_uid==1001&&window.owner_gid==1001&&
		!strcmp(window.title,"Client"),"manager window lookup by id answers the window");
	{
		window_gesture_exclusion regions[2];
		size_t count=2;
		test.gesture_exclusions[0]=(window_gesture_exclusion){.x=1,.y=2,.width=3,.height=4};
		test.gesture_exclusions[1]=(window_gesture_exclusion){.x=5,.y=6,.width=7,.height=8};
		check(gui_window_client_manager_gesture_exclusion(
			client,WINDOW_QUERY_BY_ID,0,17,7,regions,&count,NULL,NULL
		)==0&&count==2&&regions[1].y==6&&regions[1].width==7,
			"manager exclusion rectangles are queried separately from window metadata");
		count=1;errno=0;
		check(gui_window_client_manager_gesture_exclusion(
			client,WINDOW_QUERY_BY_ID,0,17,7,regions,&count,NULL,NULL
		)<0&&errno==ENOSPC&&count==2,
			"manager exclusion query reports a short output buffer");
	}
	check(gui_window_client_manager_window(client,0,3,0,0,&window)==0&&arg_int("index")==3&&!arg_has("id")&&
		arg_int("generation")==7,"manager window lookup by place pins the enumerated generation");
	test.window_moves=2,test.window_queries=0;
	check(gui_window_client_manager_window(client,WINDOW_QUERY_BY_ID,0,17,0,&window)==0&&
		window.birth==19&&test.window_queries==3,"a lookup by id follows a scene that moves");
	test.window_moves=1,test.window_queries=0;
	check(gui_window_client_manager_window(client,WINDOW_QUERY_BY_ID,0,17,7,&window)<0&&errno==EAGAIN&&
		test.window_queries==1,"a lookup in a named scene tells that it moved");
	test.window_moves=1000,test.window_queries=0;
	check(gui_window_client_manager_window(client,WINDOW_QUERY_BY_ID,0,17,0,&window)<0&&errno==EAGAIN&&
		test.window_queries<100,"a scene that never settles ends the lookup");
	test.window_moves=0;
	check(gui_window_client_manager_activate(client,17,true,50)==0&&!strcmp(arg_string("action"),"activate")&&
		arg_int("id")==17&&arg_int("birth")==19&&arg_int("desktop")==1&&arg_int("cookie")==50,"activate pins its target birth");
	check(gui_window_client_manager_move_deferred(client,17,-9,8,51,true)==0&&
		!strcmp(arg_string("action"),"move")&&arg_int("x")==-9&&arg_int("defer")==1,"a deferred move says so");
	check(gui_window_client_manager_resize(client,17,30,20,52)==0&&!strcmp(arg_string("action"),"resize")&&
		arg_int("width")==30,"resize sends its size");
	check(gui_window_client_manager_restack(client,17,WINDOW_RESTACK_LOWER,53)==0&&
		!strcmp(arg_string("action"),"lower"),"restack lowers");
	check(gui_window_client_manager_set_visible(client,17,false,54)==0&&!strcmp(arg_string("action"),"setVisible")&&
		arg_int("visible")==0,"visibility is sent");
	check(gui_window_client_manager_set_desktop(client,17,3,55)==0&&arg_int("desktop")==3,"desktop is sent");
	check(gui_window_client_manager_set_border(client,17,4,0xff112233,56)==0&&arg_int("argb")==0xff112233,
		"border is sent");
	check(gui_window_client_manager_inject_key(client,17,2,KEY_A,true,57)==0&&
		!strcmp(arg_string("action"),"injectKey")&&arg_int("code")==KEY_A&&arg_int("pressed")==1,"keys are injected");
	check(gui_window_client_manager_send_input(
		client,17,WINDOW_INPUT_SOURCE_GAMEPAD,3,0x1234,0x5678,1,
		EV_KEY,BTN_TL,2,1234,9,58
	)==0&&!strcmp(arg_string("action"),"injectInput")&&
		arg_int("sourceKind")==WINDOW_INPUT_SOURCE_GAMEPAD&&
		arg_int("sourceVendor")==0x1234&&arg_int("sourceProduct")==0x5678&&
		arg_int("inputType")==EV_KEY&&arg_int("inputCode")==BTN_TL&&
		arg_int("inputValue")==2&&arg_int("timestampMs")==1234&&
		arg_int("sequence")==9,
		"targeted controller input preserves Linux identity, repeat and ordering");
	errno=0;
	check(gui_window_client_manager_send_input(
		client,17,WINDOW_INPUT_SOURCE_GAMEPAD,3,0,0,0,EV_KEY,BTN_TL,3,1234,10,59
	)<0&&errno==EINVAL,
		"invalid Linux key values cannot enter the window input channel");
	check(gui_window_client_manager_close_window(client,17)==0&&!strcmp(arg_string("action"),"close"),
		"close is sent");
	check(gui_window_client_manager_request_close(client,17)==0&&!strcmp(arg_string("action"),"requestClose"),
		"a close that asks the owner is sent");
	check(gui_window_client_manager_snapshot(
		client,17,7,3,2,WINDOW_FORMAT_BGRA8888,pixels,sizeof(pixels),&snapshot
	)==0&&snapshot.stride==12&&snapshot.copied==24&&snapshot.frame==31&&pixels[0]==0x5a&&pixels[23]==0x5a,
		"a snapshot is copied out of the client's shared memory");
	errno=0;
	check(gui_window_client_manager_snapshot(
		client,17,7,3,2,WINDOW_FORMAT_BGRA8888,pixels,8,&snapshot
	)<0&&errno==ENOSPC,"a snapshot needs room for all its pixels");
	check(gui_window_client_manager_capture(client,WINDOW_FORMAT_BGRA8888,NULL,0,&capture)==0&&
		capture.width==10&&capture.height==4&&capture.stride==40&&!arg_has("pixels"),
		"a capture without a buffer only answers its size");
	if((screen=calloc(1,160))){
		check(gui_window_client_manager_capture(client,WINDOW_FORMAT_BGRA8888,screen,160,&capture)==0&&
			capture.copied==160&&screen[159]==0x5a,"a capture fills the caller's buffer");
		free(screen);
	}
	check(gui_window_client_manager_release(client)==0&&!client->manager_claimed&&!test.manager,
		"manager release lets the role go");
}

static void test_accessibility(gui_window_client*client){
	gui_accessibility_node nodes[1]={{
		.id=7,
		.role=GUI_ACCESSIBILITY_ROLE_BUTTON,
		.actions=GUI_ACCESSIBILITY_ACTION_BIT(GUI_ACCESSIBILITY_ACTION_ACTIVATE),
		.frame={1,2,30,10},
		.name="Launch",
		.name_length=6,
	}};
	gui_accessibility_tree tree={.nodes=nodes,.count=1,.capacity=1};
	gui_window_accessibility_status status;
	gui_window_accessibility_window window;
	gui_window_accessibility_read read;
	struct window_accessibility_node read_nodes[2];
	char text[16];
	uint64_t generation=0;
	check(gui_window_client_accessibility_set(client,&tree,&generation)==0&&generation==2&&
		test.node_count==1&&test.nodes[0].id==7&&test.nodes[0].name_length==6&&test.text_length==6&&
		!memcmp(test.text,"Launch",6),"a semantic tree is packed into nodes and text");
	check(gui_window_client_accessibility_claim(client,&status)==0&&client->accessibility_claimed&&
		status.flags==WINDOW_ACCESSIBILITY_OWNER_CLAIMED&&status.generation==5,"accessibility claim answers");
	check(gui_window_client_accessibility_window(client,WINDOW_ACCESSIBILITY_QUERY_BY_ID,0,17,5,&window)==0&&
		window.snapshot_generation==2&&window.node_count==1&&window.text_length==6,
		"accessibility window answers its snapshot");
	check(gui_window_client_accessibility_read(
		client,WINDOW_ACCESSIBILITY_QUERY_BY_ID,17,5,2,
		read_nodes,2,text,sizeof(text),&read
	)==0&&read.node_count==1&&read_nodes[0].id==7&&!memcmp(text,"Launch",6),
		"accessibility read copies nodes and text through shared memory");
	errno=0;
	check(gui_window_client_accessibility_read(
		client,WINDOW_ACCESSIBILITY_QUERY_BY_ID,17,5,1,
		read_nodes,2,text,sizeof(text),&read
	)<0&&errno==EAGAIN&&read.generation==2,"a stale snapshot read answers the current generation");
	check(gui_window_client_accessibility_action(
		client,17,5,2,7,GUI_ACCESSIBILITY_ACTION_ACTIVATE,0,60
	)==0&&arg_int("node")==7&&arg_int("action")==GUI_ACCESSIBILITY_ACTION_ACTIVATE&&arg_int("cookie")==60,
		"accessibility actions are sent");
	check(gui_window_client_accessibility_release(client)==0&&!client->accessibility_claimed,
		"accessibility release lets the role go");
}

static void test_events(gui_window_client*client){
	static struct window_event events[GUI_WINDOW_EVENT_QUEUE+2];
	struct window_event event;
	for(size_t index=0;index<sizeof(events)/sizeof(events[0]);index++)
		events[index]=(struct window_event){.version=WINDOW_ABI_VERSION,.type=WINDOW_EVENT_FRAME,.frame=index};
	window_fake_events(&test.output,events,sizeof(events)/sizeof(events[0]));
	check(gui_window_client_has_events(client)&&client->event_count==GUI_WINDOW_EVENT_QUEUE,
		"delivered events wait in the client's bounded queue");
	check(gui_window_client_next_event(client,&event)==1&&event.frame==2&&
		(event.flags&WINDOW_EVENT_OVERFLOW)==0,"the oldest events go when the queue overflows");
	while(client->event_count>1)(void)gui_window_client_next_event(client,&event);
	check(gui_window_client_next_event(client,&event)==1&&event.frame==GUI_WINDOW_EVENT_QUEUE+1&&
		gui_window_client_next_event(client,&event)==0,"events come out in order and then none");
	window_fake_events(&test.output,events,sizeof(events)/sizeof(events[0]));
	while(gui_window_client_next_event(client,&event)>0)
		if(event.flags&WINDOW_EVENT_OVERFLOW)break;
	check(event.flags&WINDOW_EVENT_OVERFLOW,"the first event kept after a loss is marked");
	while(gui_window_client_next_event(client,&event)>0)continue;
	gui_window_client_deliver_lost(client);
	check(gui_window_client_next_event(client,&event)==1&&event.type==WINDOW_EVENT_CONFIGURE&&
		(event.flags&WINDOW_EVENT_OVERFLOW)&&client->mapping_stale&&client->buffer.fd<0,
		"events lost on the way resynchronize as an overflowed configure");
	check(gui_window_client_sync_mapping(client)==0&&client->buffer.fd>=0&&!client->mapping_stale,
		"mapping synchronization replaces an invalidated buffer even at the same size");
	window_fake_events(&test.output,(struct window_event[]){
		{.version=WINDOW_ABI_VERSION,.type=WINDOW_EVENT_KEYBOARD_KEY,.input={.input_code=KEY_LEFTALT,.input_value=1}},
		{.version=WINDOW_ABI_VERSION,.type=WINDOW_EVENT_KEYBOARD_KEY,.input={.input_code=KEY_TAB,.input_value=1}},
		{.version=WINDOW_ABI_VERSION,.type=WINDOW_EVENT_KEYBOARD_KEY,.input={.input_code=KEY_LEFTALT,.input_value=0}},
		{.version=WINDOW_ABI_VERSION,.type=WINDOW_EVENT_KEYBOARD_KEY,.input={.input_code=KEY_TAB,.input_value=1}},
	},4);
	check(gui_window_client_next_event(client,&event)==1&&event.input.input_code==KEY_LEFTALT&&
		gui_window_client_next_event(client,&event)==1&&event.input.input_code==KEY_LEFTALT&&
		gui_window_client_next_event(client,&event)==1&&event.input.input_code==KEY_TAB&&
		gui_window_client_next_event(client,&event)==0,"Alt+Tab is the manager's and never reaches the window");
	{
		struct window_event raw[]={
			{
				.version=WINDOW_ABI_VERSION,.type=WINDOW_EVENT_DEVICE_INPUT,
				.flags=WINDOW_EVENT_HAS_SOURCE,
				.input={.timestamp_ms=200,.sequence=41,
					.source_kind=WINDOW_INPUT_SOURCE_GAMEPAD,
					.source_bustype=3,.source_vendor=0x1234,.source_product=0x5678,
					.input_type=EV_KEY,.input_code=BTN_TL,.input_value=2},
			},
			{
				.version=WINDOW_ABI_VERSION,.type=WINDOW_EVENT_DEVICE_INPUT,
				.flags=WINDOW_EVENT_HAS_SOURCE,
				.input={.timestamp_ms=201,.sequence=42,
					.source_kind=WINDOW_INPUT_SOURCE_GAMEPAD,
					.input_type=EV_SYN,.input_code=SYN_REPORT},
			},
		};
		window_fake_events(&test.output,raw,sizeof(raw)/sizeof(raw[0]));
		check(gui_window_client_next_event(client,&event)==1&&
			event.type==WINDOW_EVENT_DEVICE_INPUT&&
			event.input.input_type==EV_KEY&&event.input.input_code==BTN_TL&&
			event.input.input_value==2&&event.input.sequence==41&&
			event.input.source_vendor==0x1234&&
			gui_window_client_next_event(client,&event)==1&&
			event.input.input_type==EV_SYN&&event.input.input_code==SYN_REPORT&&
			event.input.sequence==42,
			"the focused window keeps raw controller identity and SYN frame order");
	}
	window_fake_events(&test.output,&(struct window_event){
		.version=WINDOW_ABI_VERSION,.type=WINDOW_EVENT_CONFIGURE,
	},1);
	check(gui_window_client_wait_event(client,&event,0)==1&&!client->mapping_stale&&client->buffer.fd>=0,
		"a configure without a new buffer keeps the mapping");
}

/* A transport that can end its wait for another fd does, and one that cannot says so. */
static void test_wake_fd(gui_window_client*client){
	const gui_window_client_ops*ops=client->ops;
	gui_window_client_ops deaf=*ops;
	static gui_window_client refused;
	struct window_event event;
	bool woken=true;
	int fd=eventfd(0,EFD_CLOEXEC);
	check(fd>=0,"an fd to wake the wait with is created");
	if(fd<0)return;
	check(gui_window_client_wait_event_wake(client,&event,fd,10,&woken)==0&&!woken,
		"a quiet wake fd does not end the wait");
	check(eventfd_write(fd,1)==0&&
		gui_window_client_wait_event_wake(client,&event,fd,10,&woken)==0&&woken,
		"a transport of its own reports a ready wake fd");
	check(gui_window_interrupt_open()==0,"the interrupt of the process opens");
	check(gui_window_client_wait_event_wake(client,&event,-1,10,&woken)==0&&!woken,
		"an interrupt nobody raised does not end the wait");
	gui_window_interrupt();
	check(gui_window_client_wait_event_wake(client,&event,-1,10,&woken)==0&&woken,
		"a transport of its own reports an interrupt");
	gui_window_interrupt_clear();
	check(gui_window_client_wait_ready(client,fd,10,&woken)==0&&woken,
		"a wait that takes no event reports the wake fd too");
	gui_window_client_deliver(client,&(struct window_event){
		.version=WINDOW_ABI_VERSION,.type=WINDOW_EVENT_KEYBOARD_FOCUS_IN,
	},1);
	check(gui_window_client_wait_ready(client,-1,10,&woken)==1&&!woken&&
		gui_window_client_next_event(client,&event)==1&&
		event.type==WINDOW_EVENT_KEYBOARD_FOCUS_IN,
		"and leaves an event that has come for its reader");
	deaf.wait_wake=NULL;
	client->ops=&deaf;
	errno=0;
	check(gui_window_client_wait_ready(client,fd,10,&woken)<0&&errno==ENOTSUP&&!woken,
		"that wait refuses an fd the transport does not know");
	errno=0;
	check(gui_window_client_wait_event_wake(client,&event,fd,10,&woken)<0&&
		errno==ENOTSUP&&!woken,
		"a transport that knows no other fd refuses to wait for one");
	check(gui_window_client_wait_event(client,&event,0)==0&&
		gui_window_client_wait_event_wake(client,&event,-1,0,&woken)==0&&!woken,
		"and still waits for its own events");
	gui_window_client_init(&refused);
	errno=0;
	check(gui_window_client_set_ops(&refused,&deaf,client->opaque)<0&&errno==ENOTSUP,
		"a client takes no transport that sleeps through the interrupt");
	refused.ops=&deaf;
	errno=0;
	check(gui_window_client_open(&refused,0)<0&&errno==ENOTSUP,"and opens no window over one");
	errno=0;
	check(gui_window_output_set_transport(&deaf,client->opaque)<0&&errno==ENOTSUP,
		"the output takes none either");
	client->ops=ops;
	(void)close(fd);
}

static void test_ui_probe(gui_window_client*client){
	gui_window_ui_probe probe={0};
	uint64_t revision=0;
	struct window_event events[]={
		{.version=WINDOW_ABI_VERSION,.type=WINDOW_EVENT_POINTER_BUTTON,
			.input={.input_type=EV_KEY,.input_code=BTN_LEFT,.input_value=1,
				.ui_expires_ns=UINT64_MAX}},
		{.version=WINDOW_ABI_VERSION,.type=WINDOW_EVENT_UI_PROBE,
			.ui={.attachment=77,.serial=1,.revision=2}},
	};
	test.output.ui_probe=(gui_window_ui_probe){.attachment=77,.revision=2,.serial=1,
		.state=WINDOW_UI_PROBE_PENDING,.due_ns=5};
	check(gui_window_client_ui_probe(client,&probe)==0&&probe.state==WINDOW_UI_PROBE_PENDING&&
		probe.attachment==77&&probe.serial==1,"window client reads its retained UI probe");
	window_fake_events(&test.output,events,2);
	check(gui_window_client_next_event(client,&(struct window_event){0})==1,
		"window client receives the input probe pair");
	check(gui_window_client_ui_checkpoint(client,77,1,&revision)==0&&revision==2&&
		test.output.ui_probe.state==WINDOW_UI_PROBE_ACKED,
		"window client acknowledges the exact pending UI serial");
	errno=0;
	check(gui_window_client_ui_checkpoint(client,77,9,NULL)<0&&errno==ESTALE,
		"window client rejects an old or replaced UI serial");
}

static void test_overflow_cancels_frame_demand(gui_window_client*client){
	struct window_event filler={
		.version=WINDOW_ABI_VERSION,.type=WINDOW_EVENT_FRAME,.frame=1,
	};
	struct window_event event;
	bool seen=false;
	client->event_head=0,client->event_count=GUI_WINDOW_EVENT_QUEUE,client->event_overflow=false;
	for(unsigned index=0;index<GUI_WINDOW_EVENT_QUEUE;index++)client->events[index]=filler;
	client->events[0]=(struct window_event){
		.version=WINDOW_ABI_VERSION,.type=WINDOW_EVENT_FRAME_OPPORTUNITY,
		.frame=7,.cookie=91,
	};
	client->frame_pending=true,client->frame_clock_generation=7,client->frame_request_cookie=91;
	cancel_frame_calls=0;
	window_fake_events(&test.output,&(struct window_event){
		.version=WINDOW_ABI_VERSION,.type=WINDOW_EVENT_POINTER_MOTION,
	},1);
	while(gui_window_client_next_event(client,&event)>0){
		if(event.type==WINDOW_EVENT_POINTER_MOTION){seen=true;break;}
	}
	named_check(seen&&!client->frame_pending&&cancel_frame_calls==1,
		"an overflowed input cancels a lost frame opportunity and clears its demand");
	while(gui_window_client_next_event(client,&event)>0)continue;
	client->event_head=0,client->event_count=GUI_WINDOW_EVENT_QUEUE,client->event_overflow=false;
	for(unsigned index=0;index<GUI_WINDOW_EVENT_QUEUE;index++)client->events[index]=filler;
	client->events[0]=(struct window_event){
		.version=WINDOW_ABI_VERSION,.type=WINDOW_EVENT_FRAME_OPPORTUNITY,
		.frame=8,.cookie=92,
	};
	client->frame_pending=true,client->frame_clock_generation=8,client->frame_request_cookie=92;
	cancel_frame_calls=0;
	window_fake_events(&test.output,&(struct window_event){
		.version=WINDOW_ABI_VERSION,.type=WINDOW_EVENT_CONFIGURE,
	},1);
	seen=false;
	while(gui_window_client_next_event(client,&event)>0){
		if(event.type==WINDOW_EVENT_CONFIGURE){seen=true;break;}
	}
	named_check(seen&&(event.flags&WINDOW_EVENT_OVERFLOW)&&!client->frame_pending&&
		cancel_frame_calls==1,
		"an overflowed configure cancels a lost frame opportunity and clears its demand");
	while(gui_window_client_next_event(client,&event)>0)continue;
	(void)gui_window_client_sync_mapping(client);
}

static void test_overflow_keeps_frame_demand(gui_window_client*client){
	struct window_event event;
	bool seen=false;

	/* Only a UI notification is displaced, so the outstanding grant is live. */
	client->event_head=0,client->event_count=GUI_WINDOW_EVENT_QUEUE,client->event_overflow=false;
	for(unsigned i=0;i<GUI_WINDOW_EVENT_QUEUE;i++)client->events[i]=(struct window_event){
		.version=WINDOW_ABI_VERSION,.type=WINDOW_EVENT_UI_PROBE,
		.ui={.attachment=77,.serial=1,.revision=2},
	};
	client->frame_pending=true,client->frame_clock_generation=9,client->frame_request_cookie=93;
	cancel_frame_calls=0;
	window_fake_events(&test.output,&(struct window_event){
		.version=WINDOW_ABI_VERSION,.type=WINDOW_EVENT_UI_PROBE,
		.ui={.attachment=77,.serial=1,.revision=3},
	},1);
	while(gui_window_client_next_event(client,&event)>0){
		if(event.type==WINDOW_EVENT_UI_PROBE&&event.ui.revision==3){seen=true;break;}
	}
	named_check(seen&&(event.flags&WINDOW_EVENT_OVERFLOW)&&client->frame_pending&&
		client->frame_request_cookie==93&&!cancel_frame_calls,
		"an overflowed UI probe preserves the pending frame demand");

	window_fake_events(&test.output,&(struct window_event){
		.version=WINDOW_ABI_VERSION,.type=WINDOW_EVENT_CONFIGURE,.flags=WINDOW_EVENT_OVERFLOW,
	},1);
	named_check(gui_window_client_next_event(client,&event)==1&&
		event.type==WINDOW_EVENT_CONFIGURE&&client->frame_pending&&!cancel_frame_calls,
		"a configure without frame loss preserves the pending frame demand");
	(void)gui_window_client_sync_mapping(client);

	window_fake_events(&test.output,&(struct window_event){
		.version=WINDOW_ABI_VERSION,.type=WINDOW_EVENT_FRAME_OPPORTUNITY,
		.frame=9,.cookie=93,
	},1);
	named_check(gui_window_client_next_event(client,&event)==1&&
		event.type==WINDOW_EVENT_FRAME_OPPORTUNITY&&!client->frame_pending&&!cancel_frame_calls,
		"the preserved demand receives its matching frame grant");

	client->frame_pending=true,client->frame_request_cookie=94;
	gui_window_client_deliver_lost(client);
	named_check(gui_window_client_next_event(client,&event)==1&&
		event.type==WINDOW_EVENT_CONFIGURE&&!client->frame_pending&&cancel_frame_calls==1,
		"unknown event stream loss recovers a potentially lost frame grant");
	(void)gui_window_client_sync_mapping(client);
}

static void test_activity_input_epoch(gui_window_client*client){
	struct window_event event={
		.version=WINDOW_ABI_VERSION,.type=WINDOW_EVENT_KEYBOARD_KEY,.cookie=11,
		.input={.input_code=KEY_A,.input_value=1},
	};
	client->activity=WINDOW_ACTIVITY_RESUMED;
	client->activity_revision=12;
	gui_window_client_deliver(client,&event,1);
	check(gui_window_client_next_event(client,&event)==0,
		"a queued input from before pause is dropped after the activity epoch changes");
	printf("PASS: a queued input from before pause is dropped after the activity epoch changes\n");
	event.cookie=12;
	gui_window_client_deliver(client,&event,1);
	check(gui_window_client_next_event(client,&event)==1&&event.cookie==12,
		"input from the resumed activity epoch is delivered");
	printf("PASS: input from the resumed activity epoch is delivered\n");
	event=(struct window_event){
		.version=WINDOW_ABI_VERSION,.type=WINDOW_EVENT_KEYBOARD_KEY,
		.flags=WINDOW_EVENT_GLOBAL,.cookie=11,
		.input={.input_code=KEY_B,.input_value=1},
	};
	gui_window_client_deliver(client,&event,1);
	check(gui_window_client_next_event(client,&event)==1&&event.flags&WINDOW_EVENT_GLOBAL,
		"global manager input ignores a target activity epoch");
	printf("PASS: global manager input ignores a target activity epoch\n");
	event=(struct window_event){
		.version=WINDOW_ABI_VERSION,.type=WINDOW_EVENT_ACCESSIBILITY_ACTION,.cookie=60,
		.accessibility={.action=GUI_ACCESSIBILITY_ACTION_ACTIVATE},
	};
	gui_window_client_deliver(client,&event,1);
	check(gui_window_client_next_event(client,&event)==1&&event.cookie==60&&
		event.type==WINDOW_EVENT_ACCESSIBILITY_ACTION,
		"accessibility action cookie remains a correlation cookie across activity epochs");
	printf("PASS: accessibility action cookie remains a correlation cookie across activity epochs\n");
	client->activity=0;
	client->activity_revision=0;
}

static void test_present_completion_boundary(gui_window_client*client){
	uint64_t frame=0,stale_frame;
	int result;
#ifdef WINDOW_FEATURE_EINK
	struct window_event event;
	check(gui_window_client_set_output_eink(client,true)==0,
		"completion boundary enables the output policy");
#else
	check(gui_window_client_set_eink(client,true)==0,
		"completion boundary enables the legacy policy fixture");
#endif
	errno=0;
	result=gui_window_client_present(client,false,700,&frame);
	check(result<0&&errno==EINPROGRESS,
		"Present stays pending until the provider reports completion");
#ifdef WINDOW_FEATURE_EINK
	check(client->eink_output->state.pending,
		"the production Present path records an in-flight request");
	stale_frame=frame;
	gui_window_client_eink_cancel(client);
	check_named(gui_window_client_damage(client,&(gui_rect){1,1,1,1},701)==0&&
		sleep(2)==0&&gui_window_client_present(client,false,701,&frame)<0&&
		errno==EINPROGRESS&&client->eink_output->state.pending,
		"replacement Present B is pending after explicit cancellation of A");
	window_fake_events(&test.output,&(struct window_event){
		.version=WINDOW_ABI_VERSION,.type=WINDOW_EVENT_COMMIT_DONE,
		.cookie=700,.frame=stale_frame,
	},1);
	check_named(gui_window_client_next_event(client,&event)==1&&event.cookie==700&&
		client->eink_output->state.pending&&
		client->eink_output->state.pending_cookie==701,
		"stale provider completion A cannot complete replacement Present B");
	window_fake_events(&test.output,&(struct window_event){
		.version=WINDOW_ABI_VERSION,.type=WINDOW_EVENT_COMMIT_DONE,
		.cookie=701,.serial=UINT64_MAX,
		.frame=frame,
	},1);
	check_named(gui_window_client_next_event(client,&event)==1&&
		client->eink_output->state.pending,
		"a matching cookie with a stale provider generation cannot complete Present B");
	window_fake_events(&test.output,&(struct window_event){
		.version=WINDOW_ABI_VERSION,.type=WINDOW_EVENT_COMMIT_DONE,
		.cookie=701,.frame=frame,
	},1);
	check_named(gui_window_client_next_event(client,&event)==1&&
		event.type==WINDOW_EVENT_COMMIT_DONE&&
		!client->eink_output->state.pending,
		"provider completion retires the pending Present");
	gui_window_client_set_output_eink(client,false);
#else
	gui_window_client_set_eink(client,false);
#endif
}

static void test_output_wide_overlap(gui_window_client*client){
	gui_window_client peer;
	gui_window_create_options options={
		.id=WINDOW_UAPI_ID_AUTO,.width=4,.height=4,
		.format=WINDOW_FORMAT_ARGB8888,.opacity=255,
	};
	gui_rect damage={0,0,1,1};
	uint64_t frame=0;
	#ifdef WINDOW_FEATURE_EINK
	struct window_event event;
	#endif
	gui_window_client_init(&peer);
	check(gui_window_client_set_ops(&peer,&window_fake_ops,&test.output)==0&&
		gui_window_client_open(&peer,0)==0&&
		gui_window_client_create(&peer,&options,NULL)==0&&
		gui_window_client_map(&peer)==0,
		"output overlap fixture opens a second window");
#ifdef WINDOW_FEATURE_EINK
	check(gui_window_client_set_output_eink(client,true)==0&&
		gui_window_client_set_output_eink(&peer,true)==0,
		"both windows bind the shared output policy");
	gui_window_client_eink_retire(client);
#else
	check(gui_window_client_set_eink(client,true)==0&&
		gui_window_client_set_eink(&peer,true)==0,
		"both windows bind the legacy policy fixture");
#endif
	check_named(gui_window_client_damage(client,&damage,710)==0,
		"the first output window queues damage");
	errno=0;
	check_named(gui_window_client_present(client,false,711,&frame)<0&&errno==EINPROGRESS,
		"the first output window has an in-flight Present");
	errno=0;
	check(gui_window_client_damage(&peer,&damage,712)<0&&errno==EBUSY,
		"a second window cannot overlap the output Present");
	errno=0;
	check_named(gui_window_client_damage(client,&damage,713)<0&&errno==EBUSY&&
		client->eink_output->state.pending&&!strcmp(test.output.last_method,"Present"),
		"damage during an in-flight Present preserves the sent request");
#ifdef WINDOW_FEATURE_EINK
	window_fake_events(&test.output,&(struct window_event){
		.version=WINDOW_ABI_VERSION,.type=WINDOW_EVENT_COMMIT_DONE,
		.cookie=711,.frame=frame,
	},1);
	(void)gui_window_client_next_event(client,&event);
	gui_window_client_eink_cancel(client);
	gui_window_client_set_output_eink(&peer,false);
#else
	gui_window_client_set_eink(&peer,false);
	gui_window_client_set_eink(client,false);
#endif
	check(gui_window_client_close(&peer)==0,"output overlap fixture closes its peer");
	test.output.listener=client;
	test.output.primary_listener=client;
}

typedef struct window_client_cross_process_result{
	int result;
	int error;
}window_client_cross_process_result;

static void test_cross_process_present(gui_window_client*client){
	gui_window_create_options options={
		.id=WINDOW_UAPI_ID_AUTO,.width=4,.height=4,
		.format=WINDOW_FORMAT_ARGB8888,.opacity=255,
	};
	gui_window_client peer;
	gui_eink_output local_output={0};
	window_client_cross_process_result report={.result=-1,.error=EIO};
	int channel[2]={-1,-1};
	pid_t child;
	int status;
	gui_rect damage={0,0,1,1};
	uint64_t frame=0;
	test.output.caps.eink=true;
	test.output.eink.capable=true;
	check_named(gui_window_client_set_output_eink(client,true)==0&&
		gui_window_client_damage(client,&damage,801)==0&&sleep(2)==0&&
		gui_window_client_present(client,false,802,&frame)<0&&errno==EINPROGRESS,
		"the first process owns a pending shared-output Present");
	if(!client->eink_output||!client->eink_output->state.pending)return;
	check_named(pipe(channel)==0,"the cross-process Present fixture creates a result pipe");
	if(channel[0]<0)return;
	test.output.fail_method="Present";
	test.output.fail_errno=EBUSY;
	test.output.cancel_present_errno=ENOENT;
	child=fork();
	if(child==0){
		int result=-1,error=EIO;
		gui_window_client_init(&peer);
		if(gui_window_client_set_ops(&peer,&window_fake_ops,&test.output)==0&&
			gui_window_client_open(&peer,0)==0){
			peer.eink_output=&local_output;
			if(gui_eink_output_init(&local_output,peer.caps.width,peer.caps.height,true)==0&&
				gui_window_client_create(&peer,&options,NULL)==0&&
				gui_window_client_map(&peer)==0&&
				gui_window_client_set_output_eink(&peer,true)==0&&
				gui_window_client_damage(&peer,&damage,803)==0){
				errno=0;
				result=gui_window_client_present(&peer,false,804,NULL);
				error=errno;
			}
		}
		report=(window_client_cross_process_result){.result=result,.error=error};
		(void)write(channel[1],&report,sizeof(report));
		(void)gui_window_client_close(&peer);
		_exit(result<0&&error==EBUSY?0:1);
	}
	close(channel[1]),channel[1]=-1;
	if(child>0){
		ssize_t received=read(channel[0],&report,sizeof(report));
		(void)waitpid(child,&status,0);
		check_named(received==(ssize_t)sizeof(report)&&WIFEXITED(status)&&!WEXITSTATUS(status)&&
			report.result<0&&report.error==EBUSY,
			"a second process defers shared-output EBUSY after foreign CancelPresent returns ENOENT");
	}else check_named(false,"fork the second shared-output window process");
	close(channel[0]);
	test.output.fail_method=NULL;
	test.output.cancel_present_errno=0;
	gui_window_client_eink_cancel(client);
	check_named(!client->eink_output->state.pending,
		"the original process can cancel its own shared-output Present");
	check(gui_window_client_set_output_eink(client,false)==0,
		"cross-process Present fixture retires the output policy");
}

static void test_destroy_close(gui_window_client*client){
	unsigned closes=test.output.closes;
	check(gui_window_client_destroy(client)==0&&!client->created&&!client->mapping&&
		test.output.destroys==1&&client->buffer.fd<0,"destroy lets the window and its buffer go");
	check(gui_window_client_close(client)==0&&!gui_window_client_is_open(client)&&
		test.output.closes==closes+1&&!test.output.listener,
		"close closes the client and stops its events");
}

static void test_external_destroy(void){
	gui_window_client client;
	struct window_event event;
	gui_window_client_init(&client);
	test_reset();
	check(gui_window_client_set_ops(&client,&window_fake_ops,&test.output)==0&&
		gui_window_client_open(&client,0)==0&&
		gui_window_client_create(&client,&(gui_window_create_options){
			.id=WINDOW_UAPI_ID_AUTO,.width=4,.height=4,.format=WINDOW_FORMAT_ARGB8888,.opacity=255,
		},NULL)==0&&gui_window_client_map(&client)==0&&
		gui_window_client_set_output_eink(&client,true)==0&&
		gui_window_client_damage(&client,&(gui_rect){0,0,1,1},70)==0&&
		gui_window_client_present(&client,false,71,NULL)<0&&errno==EINPROGRESS&&
		client.eink_output->state.pending,
		"output removal fixture has a completed E-ink request to retire");
	window_fake_events(&test.output,&(struct window_event){
		.version=WINDOW_ABI_VERSION,.type=WINDOW_EVENT_DESTROYED,.window_id=17,
	},1);
	check(gui_window_client_next_event(&client,&event)==1&&event.type==WINDOW_EVENT_DESTROYED&&
		!client.created&&client.mapping&&!client.eink_output->state.partial_updates&&
		!client.eink_damage_valid,"external destroy retires E-ink state with the mapping");
	check(gui_window_client_close(&client)==0&&!client.mapping&&test.output.unmaps==1,
		"close releases the mapping of an externally destroyed window");
	test.output.listener=&client;
	window_fake_events(&test.output,&(struct window_event){.version=WINDOW_ABI_VERSION},1);
	test.output.listener=NULL;
	check(!client.events,"a closed client has no queue to deliver into");
}

static void test_endpoint_resolver(void){
	gui_window_client client;
	uint64_t endpoint=0;
	gui_window_client_init(&client);
	test_reset();
	check(gui_window_client_set_ops(&client,&window_fake_ops,&test.output)==0&&
		gui_window_client_open(&client,WINDOW_CLIENT_HIGH_OUTPUT_INDEX)==0,
		"endpoint resolver opens a live window object");
	test.output.endpoint_property=WINDOW_FAKE_ENDPOINT_INTEGER;
	test.output.endpoint_id=73;
	check(gui_window_client_resolve_display_endpoint(&client,&endpoint)==0&&endpoint==73&&
		client.display_endpoint_valid&&client.display_endpoint_id==73&&endpoint!=client.caps.output_index,
		"endpoint resolver returns the property's identity instead of the output index");
	check(!strcmp(test.output.property_path,client.path)&&
		!strcmp(test.output.property_name,"DisplayEndpointId"),
		"endpoint resolver reads its own window property path");
	test.output.endpoint_property=WINDOW_FAKE_ENDPOINT_NONE;
	errno=0;
	check(gui_window_client_resolve_display_endpoint(&client,&endpoint)<0&&errno==ENOENT&&
		!client.display_endpoint_valid,
		"endpoint resolver does not fall back when the property is absent");
	test.output.endpoint_property=WINDOW_FAKE_ENDPOINT_NEGATIVE;
	errno=0;
	check(gui_window_client_resolve_display_endpoint(&client,&endpoint)<0&&errno==EPROTO&&
		!client.display_endpoint_valid,
		"endpoint resolver rejects a negative endpoint value");
	test.output.endpoint_property=WINDOW_FAKE_ENDPOINT_ZERO;
	errno=0;
	check(gui_window_client_resolve_display_endpoint(&client,&endpoint)<0&&errno==EPROTO&&
		!client.display_endpoint_valid,
		"endpoint resolver rejects endpoint identity zero");
	test.output.endpoint_property=WINDOW_FAKE_ENDPOINT_STRING;
	errno=0;
	check(gui_window_client_resolve_display_endpoint(&client,&endpoint)<0&&errno==EPROTO&&
		!client.display_endpoint_valid,
		"endpoint resolver rejects a property with the wrong type");
	check(gui_window_client_close(&client)==0&&!client.display_endpoint_valid&&
		!client.display_endpoint_id,"closing clears the resolved endpoint state");
	test.output.endpoint_property=WINDOW_FAKE_ENDPOINT_INTEGER;
	test.output.endpoint_id=73;
	check(gui_window_client_open(&client,WINDOW_CLIENT_HIGH_OUTPUT_INDEX)==0&&
		gui_window_client_resolve_display_endpoint(&client,&endpoint)==0,
		"endpoint resolver reopens the original output");
	gui_window_client_deliver_lost(&client);
	check(!client.display_endpoint_valid&&!client.display_endpoint_id,
		"lost output invalidates the endpoint identity");
	check(gui_window_client_close(&client)==0&&!gui_window_client_is_open(&client),
		"closing the old output completes a migration handoff");
	test.output.endpoint_id=91;
	check(gui_window_client_open_path(&client,"/kernel/window/50")==0&&
		gui_window_client_resolve_display_endpoint(&client,&endpoint)==0&&endpoint==91&&
		!strcmp(test.output.property_path,"/kernel/window/50")&&
		client.display_endpoint_id!=73,
		"reopening another output obtains its new endpoint identity");
	check(gui_window_client_close(&client)==0&&!client.display_endpoint_valid&&
		!client.display_endpoint_id,"closing the destination invalidates its identity");
	test_reset();
}

static void test_real_endpoint_syscall(const char*path){
	gui_window_client client;
	uint64_t endpoint=0;
	int foreign=-1;
	ipcbus_result result={0};

	gui_window_client_init(&client);
	check(gui_window_client_open_path(&client,path)==0,
		"real endpoint fixture opens a window through IPCBUS");
	if(!gui_window_client_is_open(&client))return;
	errno=0;
	check(gui_window_client_resolve_display_endpoint(&client,&endpoint)==0&&endpoint>0,
		"the owning bus resolves DisplayEndpointId through the property syscall");
	foreign=ipcbus_create();
	check(foreign>=0,"real endpoint fixture creates a second bus");
	if(foreign>=0){
		errno=0;
		check(ipcbus_read_property(foreign,client.path,"DisplayEndpointId",&result)<0&&
			errno==EACCES,
			"a non-owner bus is denied by the property syscall");
		ipcbus_result_release(foreign,&result);
		ipcbus_destroy(foreign);
	}
	check(gui_window_client_close(&client)==0,
		"real endpoint fixture closes its IPCBUS window");
}

int main(int argc,char**argv){
	if(argc==3&&!strcmp(argv[1],"--real-endpoint")){
		test_real_endpoint_syscall(argv[2]);
		return failures?1:0;
	}
	static gui_window_client client;
	gui_window_client_init(&client);
	test_reset();
	test_feature_bits();
	check(gui_window_client_set_ops(&client,&window_fake_ops,&test.output)==0,"window client takes a transport");
	test_open_create(&client);
	test_resize(&client);
	test_controls(&client);
	test_eink_present_lifecycle(&client);
	test_present_completion_boundary(&client);
	test_output_wide_overlap(&client);
	test_cross_process_present(&client);
	test_external_resize_after_map(&client);
	test_desktops(&client);
	test_clipboard(&client);
	test_manager(&client);
	test_accessibility(&client);
	test_events(&client);
	test_wake_fd(&client);
	test_overflow_cancels_frame_demand(&client);
	test_overflow_keeps_frame_demand(&client);
	test_activity_input_epoch(&client);
	test_ui_probe(&client);
	puts("anr-ui-progress: probe checkpoint passed");
	test_destroy_close(&client);
	test_external_destroy();
	test_endpoint_resolver();
	window_fake_fini(&test.output);
	ipcbus_value_free(test.args);
	if(failures){
		printf("%u window client selftest failure(s)\n",failures);
		return 1;
	}
	puts("gui-window-client-selftest passed");
	return 0;
}
