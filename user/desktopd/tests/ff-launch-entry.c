/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<gui/intent.h>
#include<gui/wm-protocol.h>
#include"../activity-internal.h"
#include<pkgd/manifest.h>
#include<errno.h>
#include<signal.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<sys/wait.h>
#include<time.h>
#include<unistd.h>

static gui_activity_catalog catalog;
static gui_activity_session*session;
static gui_activity_record*record;
static gui_intent intent;
static gui_intent_caller caller;
static gui_intent_candidate candidates[8];
static gui_activity_launch result;
static unsigned checks,failures;

#define BUS_TEST_PATH "/test/ff-intent/session"

static void expect(bool ok,const char*message){
	checks++;
	if(ok)return;
	failures++;
	fprintf(stderr,"FAIL: %s (%s)\n",message,errno?strerror(errno):"-");
}

static int reset_fixture(void){
	gui_activity_catalog_clear(&catalog);
	desktop_activity_session_destroy(session);
	session=NULL;
	gui_activity_catalog_init(&catalog);
	session=desktop_activity_session_create();
	if(!session){errno=ENOMEM;return -1;}
	memset(&caller,0,sizeof(caller));
	caller.user=1;
	caller.uid=1000;
	caller.user_interaction=true;
	return 0;
}

static void prepare(const char*package,const char*id,bool exported,const char*permission,
	const char*mode,uint64_t generation
){
	memset(record,0,sizeof(*record));
	strlcpy(record->package,package,sizeof(record->package));
	strlcpy(record->id,id,sizeof(record->id));
	snprintf(record->component,sizeof(record->component),"%s/%s",package,id);
	record->exported=exported;
	record->user=1;
	record->generation=generation;
	if(permission)strlcpy(record->permission,permission,sizeof(record->permission));
	if(mode)strlcpy(record->launch_mode,mode,sizeof(record->launch_mode));
}

static gui_intent_filter*push_filter(const char*action){
	gui_intent_filter*filter=&record->filters[record->filter_count++];
	memset(filter,0,sizeof(*filter));
	strlcpy(filter->actions[0],action,sizeof(filter->actions[0]));
	filter->action_count=1;
	return filter;
}

static int commit_activity(void){return gui_activity_catalog_add(&catalog,record);}

static void set_intent(const char*action,const char*type,const char*data){
	memset(&intent,0,sizeof(intent));
	if(action)strlcpy(intent.action,action,sizeof(intent.action));
	if(type)strlcpy(intent.type,type,sizeof(intent.type));
	if(data)strlcpy(intent.data,data,sizeof(intent.data));
}

static struct desktop_activity_identity grant;
static uid_t grant_uid;
static uint32_t grant_user;

static void set_permissions(const char*const*items,size_t count){
	grant.permission_count=0;
	for(size_t i=0;i<count;i++)
		strlcpy(grant.permissions[grant.permission_count++],items[i],GUI_INTENT_PERMISSION_MAX);
}

static void set_grants(const char*const*items,size_t count){
	grant.uri_grant_count=0;
	for(size_t i=0;i<count;i++)
		strlcpy(grant.uri_grants[grant.uri_grant_count++],items[i],GUI_INTENT_URI_MAX);
}

static int rebind(void){
	uint64_t revision=caller.catalog_revision;
	caller.uid=grant_uid;
	caller.user=grant_user;
	caller.auth=grant;
	caller.catalog_revision=revision;
	return 0;
}

static void as_caller(const char*package,uint32_t user){
	memset(&grant,0,sizeof(grant));
	grant_uid=1000;
	grant_user=user?user:1;
	if(package)strlcpy(grant.package,package,sizeof(grant.package));
	caller.background=false;
	caller.user_interaction=true;
	rebind();
}

static int launch(bool new_instance,uint64_t hint){
	errno=0;
	memset(&result,0,sizeof(result));
	return desktop_start_activity(&catalog,session,&caller,&intent,new_instance,hint,candidates,8,&result);
}

static int bus_identity(
	void*opaque,uid_t uid,uint32_t user,struct desktop_activity_identity*identity
){
	(void)opaque;(void)user;
	memset(identity,0,sizeof(*identity));
	if(uid==1000)strlcpy(identity->package,"org.victim",sizeof(identity->package));
	else if(uid==1001)strlcpy(identity->package,"org.attacker",sizeof(identity->package));
	else{
		errno=EPERM;
		return -1;
	}
	return 0;
}

static bool bus_background=true;
static bool bus_interaction=false;

static int32_t bus_state_method(int bus,ipcbus_call*call,const ipcbus_message*message,void*opaque){
	bool background,user_interaction;
	(void)bus;(void)call;(void)opaque;
	if(!ipcbus_view_bool(ipcbus_view_get(message->value,"background"),&background)||
	   !ipcbus_view_bool(ipcbus_view_get(message->value,"userInteraction"),&user_interaction))
		return -EINVAL;
	bus_background=background;
	bus_interaction=user_interaction;
	return 0;
}

static int bus_state(
	void*opaque,pid_t tgid,bool*background,bool*user_interaction
){
	(void)opaque;(void)tgid;
	*background=bus_background;
	*user_interaction=bus_interaction;
	return 0;
}

static void bus_server(int ready){
	static struct desktop_activity_bus activity;
	int bus;
	char result='0';
	bus=ipcbus_create();
	if(bus>=0&&desktop_activity_bus_open(
		&activity,bus,BUS_TEST_PATH,&catalog,session,bus_identity,bus_state,NULL
	)==0&&ipcbus_create_method(bus,BUS_TEST_PATH,"TestState",bus_state_method,NULL)>=0)
		result='1';
	if(write(ready,&result,1)!=1)_exit(1);
	if(result!='1')_exit(1);
	while(ipcbus_poll(bus,100)>=0){
	}
	(void)ipcbus_destroy(bus);
	_exit(0);
}

static int bus_client(const char*path,uid_t uid,const char*component,int expected){
	ipcbus_writer writer;
	ipcbus_result answer={0};
	int bus,status;
	if(setgroups(0,NULL)<0||setgid(uid)<0||setuid(uid)<0)_exit(2);
	if((bus=ipcbus_create())<0)_exit(3);
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"intent");ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"action");ipcbus_write_string(&writer,GUI_INTENT_ACTION_VIEW);
	ipcbus_write_key(&writer,"component");ipcbus_write_string(&writer,component);
	ipcbus_write_map_end(&writer);
	ipcbus_write_key(&writer,"newInstance");ipcbus_write_bool(&writer,false);
	ipcbus_write_key(&writer,"uid");ipcbus_write_int(&writer,1000);
	ipcbus_write_key(&writer,"user");ipcbus_write_int(&writer,1000);
	ipcbus_write_key(&writer,"package");ipcbus_write_string(&writer,"org.victim");
	ipcbus_write_map_end(&writer);
	status=ipcbus_call_method_writer(bus,path,"StartActivity",&writer,&answer);
	ipcbus_writer_fini(&writer);
	if(status<0)_exit(5);
	status=answer.status;
	ipcbus_result_release(bus,&answer);
	(void)ipcbus_destroy(bus);
	_exit(status==expected?0:1);
}

static int bus_child(const char*path,uid_t uid,const char*component,int expected){
	pid_t child=fork();
	int status;
	if(child<0)return -1;
	if(!child)bus_client(path,uid,component,expected);
	if(waitpid(child,&status,0)<0)return -1;
	return WIFEXITED(status)&&!WEXITSTATUS(status)?0:-1;
}

static int bus_set_state(bool background,bool user_interaction){
	ipcbus_writer writer;
	ipcbus_result answer={0};
	int bus,status;
	if((bus=ipcbus_create())<0)return -1;
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"background");ipcbus_write_bool(&writer,background);
	ipcbus_write_key(&writer,"userInteraction");ipcbus_write_bool(&writer,user_interaction);
	ipcbus_write_map_end(&writer);
	status=ipcbus_call_method_writer(bus,BUS_TEST_PATH,"TestState",&writer,&answer);
	ipcbus_writer_fini(&writer);
	if(status<0)status=-1;
	else status=answer.status;
	ipcbus_result_release(bus,&answer);
	(void)ipcbus_destroy(bus);
	return status;
}

static void wm_test_task(ipcbus_writer*writer,int64_t pid,bool visible,
	bool map_ref,int64_t ref_id){
	ipcbus_write_map_begin(writer);
	ipcbus_write_key(writer,"pid");ipcbus_write_int(writer,pid);
	ipcbus_write_key(writer,"visible");ipcbus_write_bool(writer,visible);
	ipcbus_write_key(writer,"ref");
	if(map_ref){
		ipcbus_write_map_begin(writer);
		ipcbus_write_key(writer,"id");ipcbus_write_int(writer,ref_id);
		ipcbus_write_map_end(writer);
	}else ipcbus_write_int(writer,ref_id);
	ipcbus_write_map_end(writer);
}

static int wm_set_activity(int property){
	struct timespec time;
	ipcbus_writer writer;
	int result;
	if(clock_gettime(CLOCK_MONOTONIC,&time)<0)return -1;
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"timestamp");
	ipcbus_write_int(&writer,(int64_t)time.tv_sec*1000+time.tv_nsec/1000000);
	ipcbus_write_key(&writer,"events");ipcbus_write_int(&writer,1);
	ipcbus_write_map_end(&writer);
	result=ipcbus_property_set_view(property,
		ipcbus_view_root(writer.buf,writer.len,NULL));
	ipcbus_writer_fini(&writer);
	return result;
}

static int wm_set_scene(int property,int64_t active_id,int64_t first_pid,
	bool first_visible,bool first_map,int64_t first_ref,int64_t second_pid,
	bool second_visible,bool second_map,int64_t second_ref){
	ipcbus_writer writer;
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"active");ipcbus_write_int(&writer,active_id);
	ipcbus_write_key(&writer,"tasks");ipcbus_write_array_begin(&writer);
	wm_test_task(&writer,first_pid,first_visible,first_map,first_ref);
	if(second_pid>=0)
		wm_test_task(&writer,second_pid,second_visible,second_map,second_ref);
	ipcbus_write_array_end(&writer);
	ipcbus_write_map_end(&writer);
	int result=ipcbus_property_set_view(property,
		ipcbus_view_root(writer.buf,writer.len,NULL));
	ipcbus_writer_fini(&writer);
	return result;
}

#ifdef DESKTOP_ACTIVITY_WM_CACHE
static desktop_activity_wm_cache wm_state_cache={
	.bus=-1,.activity_watch=-1,.scene_watch=-1
};
#endif

static int wm_state_poll(int bus){
	return ipcbus_poll(bus,0);
}

static int wm_state_read(int bus,pid_t tgid,bool*background,bool*user_interaction){
#ifdef DESKTOP_ACTIVITY_WM_CACHE
	(void)bus;
	return desktop_activity_wm_state(
		&wm_state_cache,tgid,background,user_interaction
	);
#else
	return desktop_activity_wm_state(
		&bus,tgid,background,user_interaction
	);
#endif
}

static void test_wm_state_fold(void){
	ipcbus_writer activity,scene;
	bool background,user_interaction;
	int bus=-1,activity_property,scene_property;
	bool writers_live=true;
	ipcbus_writer_init(&activity,NULL,0);
	ipcbus_write_map_begin(&activity);
	ipcbus_write_key(&activity,"timestamp");ipcbus_write_int(&activity,0);
	ipcbus_write_key(&activity,"events");ipcbus_write_int(&activity,1);
	ipcbus_write_map_end(&activity);
	ipcbus_writer_init(&scene,NULL,0);
	ipcbus_write_map_begin(&scene);
	ipcbus_write_key(&scene,"active");ipcbus_write_int(&scene,2);
	ipcbus_write_key(&scene,"tasks");ipcbus_write_array_begin(&scene);
	wm_test_task(&scene,123,true,false,2);
	wm_test_task(&scene,123,false,false,3);
	ipcbus_write_array_end(&scene);
	ipcbus_write_map_end(&scene);
	if((bus=ipcbus_create())<0)goto fail;
	activity_property=ipcbus_create_property_writer(
		bus,WM_BUS_PATH,"Activity",0,&activity,NULL,NULL
	);
	scene_property=ipcbus_create_property_writer(
		bus,WM_BUS_PATH,"Scene",0,&scene,NULL,NULL
	);
	ipcbus_writer_fini(&activity);
	ipcbus_writer_fini(&scene);
	writers_live=false;
	if(activity_property<0||scene_property<0)goto fail_bus;
#ifdef DESKTOP_ACTIVITY_WM_CACHE
	if(desktop_activity_wm_cache_open(&wm_state_cache,bus)<0||wm_state_poll(bus)<0)
		goto fail_bus;
#endif
	if(wm_set_activity(activity_property)<0||
	   wm_state_poll(bus)<0||
	   wm_state_read(bus,123,&background,&user_interaction)<0||
	   background||!user_interaction)
		expect(false,"a later hidden window does not clear focused state");
	else expect(true,"a later hidden window does not clear focused state");
	if(wm_set_activity(activity_property)<0||
	   wm_set_scene(scene_property,9,123,true,false,2,-1,false,false,0)<0||
	   wm_state_poll(bus)<0||
	   wm_state_read(bus,123,&background,&user_interaction)<0||
	   background||user_interaction)
		expect(false,"a visible process without the active window is unfocused");
	else expect(true,"a visible process without the active window is unfocused");
	if(wm_set_activity(activity_property)<0||
	   wm_set_scene(scene_property,2,456,true,false,2,-1,false,false,0)<0||
	   wm_state_poll(bus)<0||
	   wm_state_read(bus,123,&background,&user_interaction)<0||
	   !background||user_interaction)
		expect(false,"a different pid does not inherit active state");
	else expect(true,"a different pid does not inherit active state");
	if(wm_set_activity(activity_property)<0||
	   wm_set_scene(scene_property,7,123,true,true,7,-1,false,false,0)<0||
	   wm_state_poll(bus)<0||
	   wm_state_read(bus,123,&background,&user_interaction)<0||
	   background||!user_interaction)
		expect(false,"a map-shaped active window reference is recognized");
	else expect(true,"a map-shaped active window reference is recognized");
#ifdef DESKTOP_ACTIVITY_WM_CACHE
	desktop_activity_wm_cache_close(&wm_state_cache);
#endif
	(void)ipcbus_destroy(bus);
	return;
fail_bus:
#ifdef DESKTOP_ACTIVITY_WM_CACHE
	desktop_activity_wm_cache_close(&wm_state_cache);
#endif
	(void)ipcbus_destroy(bus);
fail:
	if(writers_live){
		ipcbus_writer_fini(&activity);
		ipcbus_writer_fini(&scene);
	}
	expect(false,"WM state fixture");
}

static void test_bus_identity(void){
	gui_intent_filter*filter;
	int ready[2];
	pid_t server;
	char registered=0;
	if(reset_fixture()<0){expect(false,"bus fixture");return;}
	prepare("org.victim","Private",false,NULL,"standard",1);
	filter=push_filter(GUI_INTENT_ACTION_VIEW);
	filter->data_count=0;
	record->user=1000;
	expect(commit_activity()==0,"private activity for the bus test");
	prepare("org.victim","Exported",true,NULL,"standard",1);
	push_filter(GUI_INTENT_ACTION_VIEW)->data_count=0;
	record->user=1001;
	expect(commit_activity()==0,"exported activity for the other package");
	prepare("org.attacker","Home",true,NULL,"standard",1);
	push_filter(GUI_INTENT_ACTION_VIEW)->data_count=0;
	record->user=1001;
	expect(commit_activity()==0,"exported activity for the caller package");
	if(pipe(ready)<0){expect(false,"bus pipe");return;}
	server=fork();
	if(server<0){close(ready[0]);close(ready[1]);expect(false,"bus server");return;}
	if(!server){
		close(ready[0]);
		bus_server(ready[1]);
	}
	close(ready[1]);
	if(read(ready[0],&registered,1)!=1)registered=0;
	close(ready[0]);
	expect(registered=='1',"desktopd registers StartActivity on ipcbus");
	if(registered=='1'){
		expect(bus_set_state(true,false)==0,"background state fixture");
		expect(bus_child(BUS_TEST_PATH,1000,"org.victim/Private",0)==0,
			"the owning uid starts its private activity through ipcbus");
		expect(bus_child(BUS_TEST_PATH,1001,"org.victim/Exported",-EPERM)==0,
			"a background app cannot start another package's exported activity");
		expect(bus_child(BUS_TEST_PATH,1001,"org.attacker/Home",0)==0,
			"a background app still starts its own activity");
		expect(bus_set_state(false,false)==0,"foreground without interaction");
		expect(bus_child(BUS_TEST_PATH,1001,"org.victim/Exported",-EPERM)==0,
			"foreground without user interaction cannot cross packages");
		expect(bus_set_state(false,true)==0,"foreground interaction fixture");
		expect(bus_child(BUS_TEST_PATH,1001,"org.victim/Exported",0)==0,
			"foreground user interaction allows another package");
		expect(bus_child(BUS_TEST_PATH,1001,"org.victim/Private",-EPERM)==0,
			"another uid cannot impersonate the package through ipcbus");
	}
	kill(server,SIGTERM);
	while(waitpid(server,NULL,0)<0&&errno==EINTR){
	}
}

static void test_launch_entry(void){
	const char*grants[]={"content://docs/"};
	gui_intent_filter*filter;
	if(reset_fixture()<0){expect(false,"fixture");return;}
	prepare("org.example.notes","Main",true,NULL,"standard",1);
	filter=push_filter(GUI_INTENT_ACTION_VIEW);
	strlcpy(filter->data[0].mime,"text/plain",sizeof(filter->data[0].mime));
	strlcpy(filter->data[0].scheme,"content",sizeof(filter->data[0].scheme));
	filter->data_count=1;
	expect(commit_activity()==0,"catalog accepts the view activity");
	as_caller("org.other",1);
	set_grants(grants,1);
	rebind();
	set_intent(GUI_INTENT_ACTION_VIEW,"text/plain","content://docs/note");
	expect(launch(false,0)==0&&!strcmp(result.result,"started")&&result.task==1&&
		result.operation==1&&result.generation==1&&
		!strcmp(result.component,"org.example.notes/Main"),
		"managed StartActivity returns a task identity");
}

static void test_placement(void){
	gui_intent_filter*filter;
	if(reset_fixture()<0){expect(false,"fixture");return;}
	prepare("org.example.notes","Main",true,NULL,"singleTask",1);
	filter=push_filter(GUI_INTENT_ACTION_VIEW);
	strlcpy(filter->data[0].mime,"text/plain",sizeof(filter->data[0].mime));
	filter->data_count=1;
	expect(commit_activity()==0,"singleTask activity");
	as_caller("org.example.notes",1);
	set_intent(GUI_INTENT_ACTION_VIEW,"text/plain",NULL);
	expect(launch(false,0)==0&&result.task==1,"first singleTask launch allocates a task");
	expect(launch(false,0)==0&&result.task==1&&result.operation==2,"singleTask reuses the live task");
	expect(launch(true,0)==0&&result.task==2,"newInstance allocates another task");
}

static void test_match_matrix(void){
	const char*grants[]={"content://docs:80/","content://docs:81/","content://other:80/"};
	gui_intent_filter*filter;
	if(reset_fixture()<0){expect(false,"fixture");return;}
	prepare("org.example.notes","Main",true,NULL,"standard",1);
	filter=push_filter(GUI_INTENT_ACTION_VIEW);
	strlcpy(filter->data[0].mime,"text/plain",sizeof(filter->data[0].mime));
	strlcpy(filter->data[0].scheme,"content",sizeof(filter->data[0].scheme));
	strlcpy(filter->data[0].host,"docs",sizeof(filter->data[0].host));
	strlcpy(filter->data[0].path_prefix,"/notes",sizeof(filter->data[0].path_prefix));
	filter->data[0].port=80;
	strlcpy(filter->data[1].mime,"image/png",sizeof(filter->data[1].mime));
	strlcpy(filter->data[1].scheme,"http",sizeof(filter->data[1].scheme));
	filter->data_count=2;
	filter->categories[0][0]=0;
	strlcpy(filter->categories[0],GUI_INTENT_CATEGORY_LAUNCHER,sizeof(filter->categories[0]));
	filter->category_count=1;
	expect(commit_activity()==0,"matrix activity");
	as_caller("org.other",1);
	set_grants(grants,3);
	rebind();
	set_intent(GUI_INTENT_ACTION_VIEW,"image/png","content://docs:80/notes/a");
	expect(launch(false,0)<0&&result.error==ENOENT,"unrelated data alternatives are not crossed");
	set_intent(GUI_INTENT_ACTION_VIEW,"text/plain","content://docs:80/notes/a");
	strlcpy(intent.categories[0],GUI_INTENT_CATEGORY_LAUNCHER,sizeof(intent.categories[0]));
	intent.category_count=1;
	expect(launch(false,0)==0&&result.task==1,"scheme host port path and category match together");
	set_intent(GUI_INTENT_ACTION_VIEW,"text/plain","content://docs:80/notes-evil");
	intent.category_count=1;
	strlcpy(intent.categories[0],GUI_INTENT_CATEGORY_LAUNCHER,sizeof(intent.categories[0]));
	expect(launch(false,0)<0&&result.error==ENOENT,"path prefix stops at a boundary");
	set_intent(GUI_INTENT_ACTION_VIEW,"text/plain","content://other:80/notes/a");
	intent.category_count=1;
	strlcpy(intent.categories[0],GUI_INTENT_CATEGORY_LAUNCHER,sizeof(intent.categories[0]));
	expect(launch(false,0)<0&&result.error==ENOENT,"host must match");
	set_intent(GUI_INTENT_ACTION_VIEW,"text/plain","content://docs:81/notes/a");
	intent.category_count=1;
	strlcpy(intent.categories[0],GUI_INTENT_CATEGORY_LAUNCHER,sizeof(intent.categories[0]));
	expect(launch(false,0)<0&&result.error==ENOENT,"port must match");
	set_intent(GUI_INTENT_ACTION_VIEW,"text/plain","content://docs:80/notes/a");
	strlcpy(intent.categories[0],"org.auxiliaryos.intent.category.OTHER",sizeof(intent.categories[0]));
	intent.category_count=1;
	expect(launch(false,0)<0&&result.error==ENOENT,"missing category is not implied");
	set_intent(GUI_INTENT_ACTION_VIEW,"text/plain",NULL);
	expect(launch(false,0)<0&&result.error==ENOENT,"mime-only intent does not satisfy a scheme alternative");
}

static void test_wild_and_empty(void){
	gui_intent_filter*filter;
	if(reset_fixture()<0){expect(false,"fixture");return;}
	prepare("org.example.notes","Main",true,NULL,"standard",1);
	filter=push_filter(GUI_INTENT_ACTION_MAIN);
	strlcpy(filter->categories[0],GUI_INTENT_CATEGORY_LAUNCHER,sizeof(filter->categories[0]));
	filter->category_count=1;
	filter=push_filter(GUI_INTENT_ACTION_VIEW);
	strlcpy(filter->data[0].mime,"image/*",sizeof(filter->data[0].mime));
	filter->data_count=1;
	expect(commit_activity()==0,"wild activity");
	as_caller("org.other",1);
	set_intent(GUI_INTENT_ACTION_VIEW,"image/png",NULL);
	expect(launch(false,0)==0&&result.task==1,"wildcard subtype matches a concrete type");
	set_intent(GUI_INTENT_ACTION_VIEW,"text/plain",NULL);
	expect(launch(false,0)<0&&result.error==ENOENT,"wildcard subtype rejects another type");
	set_intent(GUI_INTENT_ACTION_VIEW,"*/*",NULL);
	expect(launch(false,0)<0&&result.error==ENOENT,"a caller wildcard does not match a concrete filter");
	set_intent(GUI_INTENT_ACTION_MAIN,NULL,NULL);
	strlcpy(intent.categories[0],GUI_INTENT_CATEGORY_LAUNCHER,sizeof(intent.categories[0]));
	intent.category_count=1;
	expect(launch(false,0)==0,"empty data matches an intent without type or URI");
	set_intent(GUI_INTENT_ACTION_MAIN,"text/plain",NULL);
	strlcpy(intent.categories[0],GUI_INTENT_CATEGORY_LAUNCHER,sizeof(intent.categories[0]));
	intent.category_count=1;
	expect(launch(false,0)<0&&result.error==ENOENT,"a type does not match an empty data list");
	set_intent(GUI_INTENT_ACTION_VIEW,NULL,"http://example.com/a.txt");
	expect(launch(false,0)<0&&result.error==ENOENT,"a filename suffix does not supply a MIME type");
}

static void test_export_and_explicit(void){
	if(reset_fixture()<0){expect(false,"fixture");return;}
	prepare("org.secret","Hidden",false,NULL,"standard",1);
	push_filter(GUI_INTENT_ACTION_VIEW);
	expect(commit_activity()==0,"private activity");
	prepare("org.example.notes","Main",true,NULL,"standard",1);
	push_filter(GUI_INTENT_ACTION_VIEW)->data_count=0;
	{
		gui_intent_filter*filter=&record->filters[0];
		strlcpy(filter->data[0].mime,"image/*",sizeof(filter->data[0].mime));
		filter->data_count=1;
	}
	expect(commit_activity()==0,"exported activity");
	as_caller("org.other",1);
	set_intent(GUI_INTENT_ACTION_VIEW,"text/plain",NULL);
	strlcpy(intent.component,"org.secret/Hidden",sizeof(intent.component));
	expect(launch(false,0)<0&&result.error==EPERM,"explicit launch still checks export");
	grant_uid=0;
	rebind();
	expect(launch(false,0)<0&&result.error==EPERM,"uid 0 does not skip export");
	as_caller("org.secret",1);
	expect(launch(false,0)==0&&result.task==1,"the owning package may start a private activity");
	as_caller("org.other",1);
	set_intent(GUI_INTENT_ACTION_VIEW,"text/plain",NULL);
	strlcpy(intent.component,"org.example.notes/Main",sizeof(intent.component));
	expect(launch(false,0)==0&&!strcmp(result.component,"org.example.notes/Main"),
		"explicit launch skips filter matching");
	set_intent(GUI_INTENT_ACTION_VIEW,"text/plain",NULL);
	expect(launch(false,0)<0&&result.error==ENOENT,"implicit resolution omits non-matching filters");
	set_intent(GUI_INTENT_ACTION_VIEW,"image/png",NULL);
	expect(launch(false,0)==0&&!strcmp(result.component,"org.example.notes/Main"),
		"implicit resolution omits a non-exported activity");
}

static void test_permission(void){
	const char*perms[]={"aux.permission.read","aux.permission.other"};
	gui_intent_filter*filter;
	if(reset_fixture()<0){expect(false,"fixture");return;}
	prepare("org.example.notes","Main",true,"aux.permission.read","standard",1);
	filter=push_filter(GUI_INTENT_ACTION_VIEW);
	strlcpy(filter->data[0].mime,"text/plain",sizeof(filter->data[0].mime));
	filter->data_count=1;
	expect(commit_activity()==0,"permission activity");
	prepare("org.example.other","Main",true,NULL,"standard",1);
	filter=push_filter(GUI_INTENT_ACTION_VIEW);
	strlcpy(filter->data[0].mime,"text/plain",sizeof(filter->data[0].mime));
	filter->data_count=1;
	expect(commit_activity()==0,"open activity");
	as_caller("org.other",1);
	set_intent(GUI_INTENT_ACTION_VIEW,"text/plain",NULL);
	strlcpy(intent.component,"org.example.notes/Main",sizeof(intent.component));
	expect(launch(false,0)<0&&result.error==EACCES,"explicit launch checks the activity permission");
	set_permissions(perms,2);
	rebind();
	expect(launch(false,0)==0&&result.task==1,"a held permission allows the explicit launch");
	set_intent(GUI_INTENT_ACTION_VIEW,"text/plain",NULL);
	set_permissions(NULL,0);
	rebind();
	expect(launch(false,0)==0&&!strcmp(result.component,"org.example.other/Main"),
		"an unauthorized candidate is omitted rather than offered");
}

static void test_chooser_default_generation(void){
	const char*perms[]={"aux.permission.read","aux.permission.next"};
	gui_intent_filter*filter;
	uint64_t epoch=0,revision=0;
	size_t count=0;
	if(reset_fixture()<0){expect(false,"fixture");return;}
	prepare("org.a","Main",true,NULL,"standard",1);
	filter=push_filter(GUI_INTENT_ACTION_VIEW);
	strlcpy(filter->data[0].mime,"text/plain",sizeof(filter->data[0].mime));
	strlcpy(filter->data[0].scheme,"content",sizeof(filter->data[0].scheme));
	filter->data_count=1;
	expect(commit_activity()==0,"candidate a");
	prepare("org.b","Main",true,"aux.permission.read","standard",1);
	filter=push_filter(GUI_INTENT_ACTION_VIEW);
	strlcpy(filter->data[0].mime,"text/plain",sizeof(filter->data[0].mime));
	strlcpy(filter->data[0].scheme,"content",sizeof(filter->data[0].scheme));
	filter->data_count=1;
	expect(commit_activity()==0,"candidate b");
	prepare("org.a","Main",true,NULL,"standard",1);
	filter=push_filter(GUI_INTENT_ACTION_VIEW);
	strlcpy(filter->data[0].mime,"text/plain",sizeof(filter->data[0].mime));
	strlcpy(filter->data[0].scheme,"content",sizeof(filter->data[0].scheme));
	filter->data_count=1;
	record->user=2;
	expect(commit_activity()==0,"candidate a for the other user");
	prepare("org.b","Main",true,"aux.permission.read","standard",1);
	filter=push_filter(GUI_INTENT_ACTION_VIEW);
	strlcpy(filter->data[0].mime,"text/plain",sizeof(filter->data[0].mime));
	strlcpy(filter->data[0].scheme,"content",sizeof(filter->data[0].scheme));
	filter->data_count=1;
	record->user=2;
	expect(commit_activity()==0,"candidate b for the other user");
	as_caller("org.other",1);
	set_permissions(perms,2);
	set_grants((const char*[]){"content://docs/"},1);
	rebind();
	set_intent(GUI_INTENT_ACTION_VIEW,"text/plain","content://docs/a");
	expect(launch(false,0)==0&&!strcmp(result.result,"chooser")&&result.task==0&&
		result.candidate_count==2&&!strcmp(candidates[0].component,"org.a/Main")&&
		!strcmp(candidates[1].component,"org.b/Main"),
		"no default presents a stable chooser and no task");
	expect(desktop_set_intent_default(session,&catalog,1,GUI_INTENT_ACTION_VIEW,"Text/Plain","content",
		"org.b/Main")==0,"user default is stored");
	expect(launch(false,0)==0&&result.task==1&&!strcmp(result.component,"org.b/Main"),
		"a valid default selects one candidate");
	as_caller("org.other",2);
	set_permissions(perms,2);
	set_grants((const char*[]){"content://docs/"},1);
	rebind();
	expect(launch(false,0)==0&&!strcmp(result.result,"chooser"),"defaults are per user");
	as_caller("org.other",1);
	set_permissions(perms,2);
	set_grants((const char*[]){"content://docs/"},1);
	rebind();
	expect(gui_activity_catalog_set_generation(&catalog,"org.b/Main",2)==0,"generation bump");
	expect(launch(false,0)==0&&!strcmp(result.result,"chooser"),
		"a generation mismatch invalidates the default");
	expect(desktop_set_intent_default(session,&catalog,1,GUI_INTENT_ACTION_VIEW,"text/plain","content",
		"org.b/Main")==0,"default tracks the new generation");
	expect(gui_activity_catalog_set_permission(&catalog,"org.b/Main","aux.permission.next")==0,
		"permission change");
	expect(launch(false,0)==0&&!strcmp(result.result,"chooser"),
		"a permission change invalidates the default");
	expect(desktop_set_intent_default(session,&catalog,1,GUI_INTENT_ACTION_VIEW,"text/plain","content",
		"org.b/Main")==0,"refresh default after permission change");
	gui_activity_catalog_summary(&catalog,&epoch,&revision,&count);
	caller.catalog_revision=revision;
	expect(launch(false,0)==0&&!strcmp(result.component,"org.b/Main"),"current revision still resolves");
	caller.catalog_revision=revision+9;
	expect(launch(false,0)<0&&result.error==ESTALE,"a stale catalog revision is rejected");
	caller.catalog_revision=0;
	expect(gui_activity_catalog_remove(&catalog,"org.b/Main")==0,"remove");
	set_intent(GUI_INTENT_ACTION_VIEW,"text/plain","content://docs/a");
	strlcpy(intent.component,"org.b/Main",sizeof(intent.component));
	expect(launch(false,0)<0&&result.error==ENOENT,"a removed activity cannot be launched");
}

static void test_uri_grants(void){
	const char*broad[]={"content://"};
	const char*docs[]={"content://docs"};
	const char*evil[]={"content://docs-evil"};
	gui_intent_filter*filter;
	uint8_t extra[]={1,2,0,'a',0};
	uint8_t resource[]={0x80,0,0};
	char dummy;
	if(reset_fixture()<0){expect(false,"fixture");return;}
	prepare("org.example.notes","Main",true,NULL,"standard",1);
	filter=push_filter(GUI_INTENT_ACTION_VIEW);
	strlcpy(filter->data[0].mime,"text/plain",sizeof(filter->data[0].mime));
	filter->data_count=1;
	expect(commit_activity()==0,"grant activity");
	as_caller("org.other",1);
	set_intent(GUI_INTENT_ACTION_VIEW,"text/plain","content://docs/a");
	expect(launch(false,0)<0&&result.error==EACCES,"content URI requires a broker grant");
	intent.extras=extra;
	intent.extras_len=sizeof(extra);
	expect(launch(false,0)<0&&result.error==EACCES,"extras cannot carry a URI grant");
	set_grants(broad,1);
	rebind();
	intent.extras=NULL;
	intent.extras_len=0;
	expect(launch(false,0)<0&&result.error==EACCES,"a scheme-only grant is too broad");
	set_grants(evil,1);
	rebind();
	expect(launch(false,0)<0&&result.error==EACCES,"a grant for another tree is rejected");
	set_grants(docs,1);
	rebind();
	expect(launch(false,0)==0&&result.task==1,"a boundary-aware content grant allows the launch");
	set_intent(GUI_INTENT_ACTION_VIEW,"text/plain","content://docs:80/a");
	expect(launch(false,0)==0,"a host grant extends across a port boundary");
	set_grants((const char*[]){"content://docs/file"},1);
	rebind();
	set_intent(GUI_INTENT_ACTION_VIEW,"text/plain","content://docs/file:secret");
	expect(launch(false,0)<0&&result.error==EACCES,"a colon inside a path does not extend a grant");
	set_intent(GUI_INTENT_ACTION_VIEW,"text/plain","content://docs/file/child");
	expect(launch(false,0)==0,"a slash still extends a path grant");
	set_grants(docs,1);
	rebind();
	set_intent(GUI_INTENT_ACTION_VIEW,"text/plain","content://docs/a?name=note");
	expect(launch(false,0)==0,"a normal query remains granted");
	set_intent(GUI_INTENT_ACTION_VIEW,"text/plain","content://docs/a?x=%2e%2e");
	expect(launch(false,0)<0&&result.error==EINVAL,"encoded dot segments in a query are rejected");
	set_intent(GUI_INTENT_ACTION_VIEW,"text/plain","content://docs/a?x=%2fsecret");
	expect(launch(false,0)<0&&result.error==EINVAL,"an encoded slash in a query is rejected");
	set_intent(GUI_INTENT_ACTION_VIEW,"text/plain","content://docs/a?x=%00");
	expect(launch(false,0)<0&&result.error==EINVAL,"an encoded NUL in a query is rejected");
	set_intent(GUI_INTENT_ACTION_VIEW,"text/plain","file:///tmp/secret.txt");
	set_grants(NULL,0);
	rebind();
	expect(launch(false,0)<0&&result.error==EPERM,"a file URI cannot cross packages");
	as_caller("org.example.notes",1);
	expect(launch(false,0)==0,"the owning package may pass its own file URI");
	as_caller("org.other",1);
	set_intent(GUI_INTENT_ACTION_VIEW,"text/plain","/tmp/secret.txt");
	expect(launch(false,0)<0&&result.error==EPERM,"an absolute path is a file URI");
	set_intent(GUI_INTENT_ACTION_VIEW,"text/plain","content://docs/../secret");
	expect(launch(false,0)<0&&result.error==EINVAL,"dot segments are rejected");
	set_intent(GUI_INTENT_ACTION_VIEW,"text/plain","content://docs/%2e%2e/secret");
	expect(launch(false,0)<0&&result.error==EINVAL,"encoded dot segments are rejected");
	set_intent(GUI_INTENT_ACTION_VIEW,"text/plain","content://docs/%2fsecret");
	expect(launch(false,0)<0&&result.error==EINVAL,"an encoded slash is rejected");
	set_intent(GUI_INTENT_ACTION_VIEW,"text/plain","content://docs/a%00b");
	expect(launch(false,0)<0&&result.error==EINVAL,"an encoded NUL is rejected");
	set_intent(GUI_INTENT_ACTION_VIEW,"text/plain","content://docs/a");
	intent.extras=&dummy;
	intent.extras_len=70U*1024U;
	expect(launch(false,0)<0&&result.error==E2BIG,"an intent above 64KiB is rejected");
	intent.extras=resource;
	intent.extras_len=sizeof(resource);
	expect(launch(false,0)<0&&result.error==EINVAL,"resource extras are rejected");
	intent.category_count=2;
	strlcpy(intent.categories[0],"org.example.One",sizeof(intent.categories[0]));
	strlcpy(intent.categories[1],"org.example.One",sizeof(intent.categories[1]));
	intent.extras=NULL;
	intent.extras_len=0;
	expect(launch(false,0)<0&&result.error==EEXIST,"duplicate categories are rejected");
}

static int deny_policy(void*opaque,const gui_activity_record*activity,const gui_intent*item,
	const gui_intent_caller*who
){
	(void)opaque;(void)activity;(void)item;(void)who;
	errno=EPERM;
	return -1;
}

static void test_background_and_policy(void){
	if(reset_fixture()<0){expect(false,"fixture");return;}
	prepare("org.example.notes","Main",true,NULL,"standard",1);
	push_filter(GUI_INTENT_ACTION_VIEW);
	expect(commit_activity()==0,"visible activity");
	as_caller("org.other",1);
	caller.background=true;
	caller.user_interaction=false;
	set_intent(GUI_INTENT_ACTION_VIEW,NULL,NULL);
	strlcpy(intent.component,"org.example.notes/Main",sizeof(intent.component));
	expect(launch(false,0)<0&&result.error==EPERM,"a background caller cannot start another package");
	caller.background=false;
	caller.user_interaction=false;
	expect(launch(false,0)<0&&result.error==EPERM,
		"a foreground caller without user interaction cannot cross packages");
	caller.user_interaction=true;
	expect(launch(false,0)==0&&result.task==1,
		"a foreground caller with user interaction may start another package");
	as_caller("org.example.notes",1);
	caller.background=true;
	caller.user_interaction=false;
	set_intent(GUI_INTENT_ACTION_VIEW,NULL,NULL);
	strlcpy(intent.component,"org.example.notes/Main",sizeof(intent.component));
	expect(launch(false,0)==0,"a background caller may start its own activity");
	desktop_activity_set_policy(session,deny_policy,NULL);
	as_caller("org.example.notes",1);
	expect(launch(false,0)<0&&result.error==EPERM,"policy is checked for explicit targets");
}

static void test_registry_import(void){
	char*types[]={"text/plain"};
	gui_app_registry_entry entry={
		.id="org.example.notes",.name="Notes",.program="/bin/notes",
		.media_types=types,.media_type_count=1,
	};
	uint64_t epoch=0,revision=0;
	size_t count=0;
	if(reset_fixture()<0){expect(false,"fixture");return;}
	expect(gui_app_registry_handles(&entry,"text/plain")&&
		!gui_app_registry_handles(&entry,"image/png"),
		"MIME registration still matches exact types");
	expect(gui_activity_catalog_import_entry(&catalog,&entry)==0,"registry entry becomes an activity");
	gui_activity_catalog_summary(&catalog,&epoch,&revision,&count);
	expect(epoch==1&&count==1&&revision==1,"catalog summary publishes epoch revision and count");
	as_caller("org.other",1);
	set_intent(GUI_INTENT_ACTION_VIEW,"TEXT/PLAIN",NULL);
	expect(launch(false,0)==0&&!strcmp(result.component,"org.example.notes"),
		"imported MIME handlers match case-insensitively");
	set_intent(GUI_INTENT_ACTION_MAIN,NULL,NULL);
	strlcpy(intent.categories[0],GUI_INTENT_CATEGORY_LAUNCHER,sizeof(intent.categories[0]));
	intent.category_count=1;
	expect(launch(false,0)==0,"imported entries stay launchable");
	expect(gui_activity_catalog_set_epoch(&catalog,3)==0,"epoch");
	gui_activity_catalog_summary(&catalog,&epoch,&revision,&count);
	expect(epoch==3&&revision==2,"epoch change bumps the revision");
}

static void test_task_hint_and_cap(void){
	unsigned i;
	if(reset_fixture()<0){expect(false,"fixture");return;}
	prepare("org.a","One",true,NULL,"standard",1);
	push_filter(GUI_INTENT_ACTION_MAIN);
	expect(commit_activity()==0,"one");
	prepare("org.a","Two",true,NULL,"standard",1);
	push_filter(GUI_INTENT_ACTION_MAIN);
	expect(commit_activity()==0,"two");
	prepare("org.b","Main",true,NULL,"standard",1);
	push_filter(GUI_INTENT_ACTION_MAIN);
	expect(commit_activity()==0,"other package");
	prepare("org.a","Only",true,NULL,"singleTask",1);
	push_filter(GUI_INTENT_ACTION_VIEW);
	expect(commit_activity()==0,"single");
	as_caller("org.a",1);
	set_intent(GUI_INTENT_ACTION_MAIN,NULL,NULL);
	strlcpy(intent.component,"org.a/One",sizeof(intent.component));
	expect(launch(false,0)==0&&result.task==1,"hint source");
	set_intent(GUI_INTENT_ACTION_MAIN,NULL,NULL);
	strlcpy(intent.component,"org.b/Main",sizeof(intent.component));
	expect(launch(false,1)<0&&result.error==EPERM,"a task hint cannot cross packages");
	set_intent(GUI_INTENT_ACTION_MAIN,NULL,NULL);
	strlcpy(intent.component,"org.a/Two",sizeof(intent.component));
	expect(launch(false,1)==0&&result.task==1&&!strcmp(result.component,"org.a/Two"),
		"a same-package hint stays on that task");
	expect(launch(true,1)<0&&result.error==EINVAL,"newInstance conflicts with a task hint");
	expect(launch(false,99)<0&&result.error==ENOENT,"an unknown task hint is rejected");
	set_intent(GUI_INTENT_ACTION_VIEW,NULL,NULL);
	strlcpy(intent.component,"org.a/Only",sizeof(intent.component));
	expect(launch(false,0)==0&&result.task==2,"singleTask allocates its own task");
	expect(launch(false,1)<0&&result.error==EEXIST,"singleTask cannot be split across tasks");
	expect(gui_activity_catalog_set_generation(&catalog,"org.a/Only",2)==0,"next generation");
	expect(launch(false,0)==0&&result.task==3,"a new generation does not reuse the old task");
	if(reset_fixture()<0){expect(false,"fixture");return;}
	prepare("org.a","Main",true,NULL,"standard",1);
	push_filter(GUI_INTENT_ACTION_MAIN);
	expect(commit_activity()==0,"cap activity");
	as_caller("org.a",1);
	set_intent(GUI_INTENT_ACTION_MAIN,NULL,NULL);
	strlcpy(intent.component,"org.a/Main",sizeof(intent.component));
	for(i=0;i<32;i++)expect(launch(false,0)==0&&result.task==i+1,"task slot");
	expect(launch(false,0)==0&&result.task==33,"the task identity table reclaims its oldest slot");
}


static void test_cross_user_rejected(void){
	if(reset_fixture()<0){expect(false,"fixture");return;}
	prepare("org.example.notes","Main",true,NULL,"standard",1);
	push_filter(GUI_INTENT_ACTION_VIEW);
	expect(commit_activity()==0,"user-owned activity");
	as_caller("org.other",2);
	set_intent(GUI_INTENT_ACTION_VIEW,NULL,NULL);
	expect(launch(false,0)<0&&result.error==EPERM&&result.task==0,
		"another user cannot resolve an activity");
	strlcpy(intent.component,"org.example.notes/Main",sizeof(intent.component));
	expect(launch(false,0)<0&&result.error==EPERM&&result.task==0,
		"another user cannot start an explicit activity");
	as_caller("org.example.notes",1);
	set_intent(GUI_INTENT_ACTION_VIEW,NULL,NULL);
	strlcpy(intent.component,"org.example.notes/Main",sizeof(intent.component));
	expect(launch(false,0)==0&&result.task==1,"the owning user can still start it");
	as_caller("org.other",2);
	expect(launch(false,1)<0&&result.error==EPERM&&result.task==0,
		"another user cannot reuse a task hint");
}

static void test_task_hint_owner(void){
	if(reset_fixture()<0){expect(false,"fixture");return;}
	prepare("org.a","One",true,NULL,"standard",1);
	push_filter(GUI_INTENT_ACTION_MAIN);
	expect(commit_activity()==0,"hint owner activity");
	prepare("org.a","Two",true,NULL,"standard",1);
	push_filter(GUI_INTENT_ACTION_MAIN);
	expect(commit_activity()==0,"hint target activity");
	as_caller("org.a",1);
	set_intent(GUI_INTENT_ACTION_MAIN,NULL,NULL);
	strlcpy(intent.component,"org.a/One",sizeof(intent.component));
	expect(launch(false,0)==0&&result.task==1,"owner creates task 1");
	as_caller("org.other",1);
	set_intent(GUI_INTENT_ACTION_MAIN,NULL,NULL);
	strlcpy(intent.component,"org.a/Two",sizeof(intent.component));
	expect(launch(false,1)<0&&result.error==EPERM&&result.task==0,
		"a third package cannot hijack a task hint");
	as_caller("org.a",1);
	set_intent(GUI_INTENT_ACTION_MAIN,NULL,NULL);
	strlcpy(intent.component,"org.a/One",sizeof(intent.component));
	expect(launch(false,1)==0&&result.task==1&&!strcmp(result.component,"org.a/One"),
		"the owner task still launches its original activity");
}


static void test_manifest_fields_kept(void){
	static const char filters[]=
		"[{\"actions\":[\"org.auxiliaryos.intent.action.VIEW\"],"
		"\"data\":[{\"mime\":\"text/plain\",\"scheme\":\"content\",\"host\":\"docs\",\"port\":80,\"pathPrefix\":\"/notes\"}]}]";
	const char*perms[]={"aux.permission.read"};
	const char*grants[]={"content://docs/"};
	pkgd_manifest*manifest;
	pkgd_instance_policy policy={.per_app_limit=2};
	const gui_activity_record*hidden,*view;
	if(reset_fixture()<0){expect(false,"fixture");return;}
	if(!(manifest=calloc(1,sizeof(*manifest)))){expect(false,"manifest");return;}
	strlcpy(manifest->id,"org.example.notes",sizeof(manifest->id));
	manifest->supports_multiple=false;
	manifest->activity_count=2;
	strlcpy(manifest->activities[0].id,"Hidden",sizeof(manifest->activities[0].id));
	strlcpy(manifest->activities[0].launch_mode,"singleTask",sizeof(manifest->activities[0].launch_mode));
	strlcpy(manifest->activities[1].id,"View",sizeof(manifest->activities[1].id));
	manifest->activities[1].exported=true;
	strlcpy(manifest->activities[1].permission,"aux.permission.read",sizeof(manifest->activities[1].permission));
	strlcpy(manifest->activities[1].launch_mode,"standard",sizeof(manifest->activities[1].launch_mode));
	strlcpy(manifest->activities[1].filters_json,filters,sizeof(manifest->activities[1].filters_json));
	expect(gui_activity_catalog_import_manifest(&catalog,manifest,1,7,NULL)==0,"manifest import keeps a private default");
	hidden=gui_activity_catalog_find(&catalog,"org.example.notes/Hidden");
	view=gui_activity_catalog_find(&catalog,"org.example.notes/View");
	expect(hidden&&!hidden->exported&&hidden->user==1&&hidden->generation==7&&hidden->instance_limit==1&&
		!hidden->permission[0]&&!strcmp(hidden->launch_mode,"singleTask")&&!hidden->filter_count,
		"an omitted exported flag stays private and launch mode is kept");
	expect(view&&view->exported&&!strcmp(view->permission,"aux.permission.read")&&
		!strcmp(view->launch_mode,"standard")&&view->filter_count==1&&
		!strcmp(view->filters[0].actions[0],GUI_INTENT_ACTION_VIEW)&&
		!strcmp(view->filters[0].data[0].mime,"text/plain")&&view->filters[0].data[0].port==80&&
		!strcmp(view->filters[0].data[0].path_prefix,"/notes"),
		"permission, launch mode and filters survive manifest import");
	as_caller("org.other",1);
	set_intent(GUI_INTENT_ACTION_VIEW,NULL,NULL);
	strlcpy(intent.component,"org.example.notes/Hidden",sizeof(intent.component));
	expect(launch(false,0)<0&&result.error==EPERM&&result.task==0,
		"a private imported activity cannot be started by another package");
	set_intent(GUI_INTENT_ACTION_VIEW,"text/plain","content://docs/notes/a");
	strlcpy(intent.component,"org.example.notes/View",sizeof(intent.component));
	set_grants(grants,1);
	rebind();
	expect(launch(false,0)<0&&result.error==EACCES,"imported permission is still required");
	set_permissions(perms,1);
	rebind();
	expect(launch(false,0)==0&&result.task==1&&result.generation==7,"imported filters and generation match");
	as_caller("org.example.notes",1);
	set_intent(GUI_INTENT_ACTION_VIEW,NULL,NULL);
	strlcpy(intent.component,"org.example.notes/Hidden",sizeof(intent.component));
	expect(launch(false,0)<0&&result.error==EEXIST,"supportsMultiple false caps instances");
	gui_activity_catalog_clear(&catalog);
	gui_activity_catalog_init(&catalog);
	manifest->supports_multiple=true;
	expect(gui_activity_catalog_import_manifest(&catalog,manifest,1,7,NULL)<0&&errno==EINVAL,
		"multiple instances need an instance policy");
	expect(gui_activity_catalog_import_manifest(&catalog,manifest,1,7,&policy)==0,"policy limit is imported");
	view=gui_activity_catalog_find(&catalog,"org.example.notes/View");
	expect(view&&view->instance_limit==2&&!gui_activity_catalog_find(&catalog,"org.example.notes/Hidden")->exported,
		"a later import still does not publish an undeclared activity");
	free(manifest);
}

static void test_invalid_record(void){
	if(reset_fixture()<0){expect(false,"fixture");return;}
	prepare("org.a","Main",true,NULL,"standard",0);
	expect(commit_activity()<0&&errno==EINVAL,"generation 0 is rejected");
	set_intent(NULL,NULL,NULL);
	as_caller("org.a",1);
	expect(launch(false,0)<0&&result.error==EINVAL,"an empty action is rejected");
}

int main(void){
	if(!(record=calloc(1,sizeof(*record))))return 1;
	test_launch_entry();
	test_placement();
	test_match_matrix();
	test_wild_and_empty();
	test_export_and_explicit();
	test_permission();
	test_chooser_default_generation();
	test_uri_grants();
	test_background_and_policy();
	test_registry_import();
	test_task_hint_and_cap();
	test_cross_user_rejected();
	test_task_hint_owner();
	test_manifest_fields_kept();
	test_invalid_record();
	test_wm_state_fold();
	test_bus_identity();
	free(record);
	desktop_activity_session_destroy(session);
	gui_activity_catalog_clear(&catalog);
	if(failures){
		printf("ff-launch-entry: %u checks, %u failures\n",checks,failures);
		return 1;
	}
	printf("ff-launch-entry: %u checks, 0 failures\n",checks);
	return 0;
}
