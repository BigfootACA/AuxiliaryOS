/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<errno.h>
#include<gui/bus.h>
#include<gui/window-client.h>
#include<linux/input-event-codes.h>
#include<stdio.h>
#include<sys/wait.h>
#include<unistd.h>

static unsigned passed,failed;

static bool check(bool ok,const char*label){
	if(ok)passed++;
	else{
		printf("window-ime-target: check failed: %s (errno=%d)\n",label,errno);
		failed++;
	}
	return ok;
}

static int surface(gui_window_client*client,unsigned output,uint32_t flags,uint32_t requested,uint32_t*id){
	gui_window_create_options opts={
		.flags=WINDOW_CREATE_VISIBLE|flags,
		.id=requested,
		.desktop_id=WINDOW_UAPI_DESKTOP_ACTIVE,
		.width=64,
		.height=48,
		.format=WINDOW_FORMAT_ARGB8888,
		.opacity=255,
	};
	gui_window_client_init(client);
	if(gui_window_client_open(client,output)<0)return -1;
	return gui_window_client_create(client,&opts,id);
}

static unsigned count_input(gui_window_client*client,struct window_event*last){
	struct window_event event;
	unsigned count=0;
	for(unsigned i=0;i<256&&gui_window_client_wait_event(client,&event,50)>0;i++)
		if(event.type==WINDOW_EVENT_KEYBOARD_KEY||event.type==WINDOW_EVENT_IME_KEY){
			count++;
			if(last)*last=event;
		}
	return count;
}

static int status_call(int bus,const gui_window_client*manager){
	ipcbus_writer writer;
	struct ipcbus_call_args args={
		.path=(uintptr_t)manager->path,
		.name=(uintptr_t)"ManagerStatus",
		.timeout_ms=1000,
	};
	const void*data;
	size_t len;
	unsigned char reply[1024];
	int r;
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"client");
	ipcbus_write_int(&writer,manager->id);
	ipcbus_write_map_end(&writer);
	if((r=ipcbus_writer_finish(&writer,&data,&len))==0){
		args.data=(uintptr_t)data;
		args.len=len;
		args.reply=(uintptr_t)reply;
		args.reply_cap=sizeof(reply);
		r=ipcbus_sys_call(bus,&args)<0?errno:-args.status;
	}
	ipcbus_writer_fini(&writer);
	return r;
}

static void check_caller(const gui_window_client*manager,bool drop_uid){
	int inherited=gui_bus_current();
	int status;
	pid_t pid=fork();
	if(pid==0){
		int bus,r;
		if(drop_uid&&(setgid(65534)<0||setuid(65534)<0))_exit(2);
		if(!drop_uid&&status_call(inherited,manager)!=EPERM)_exit(3);
		if((bus=ipcbus_create())<0)_exit(4);
		r=status_call(bus,manager);
		_exit((drop_uid?(r==EACCES||r==EPERM):r==ENOENT)?0:5);
	}
	check(pid>0&&waitpid(pid,&status,0)==pid&&WIFEXITED(status)&&WEXITSTATUS(status)==0,
		drop_uid?"different UID cannot use the manager role":"same UID cannot use another or inherited manager bus");
}

static int output_fixture(const char*action){
	int bus=gui_bus();
	ipcbus_result result={0};
	int r;
	if(bus<0||ipcbus_call_method(bus,"/test/window-output",action,NULL,&result)<0)return -1;
	r=result.status;
	ipcbus_result_release(bus,&result);
	if(r<0){errno=-r;return -1;}
	return 0;
}

static void check_cross_output(gui_window_client*manager,uint32_t target,uint64_t serial){
	gui_window_client other,foreign_manager;
	gui_window_manager_status status;
	uint32_t id;
	gui_window_client_init(&foreign_manager);
	if(!check(output_fixture("Add")==0,"publish a second output"))return;
	unsigned output=1;
	if(!check(surface(&other,output,WINDOW_CREATE_NO_KEYBOARD_FOCUS,501,&id)==0&&
		gui_window_client_open(&foreign_manager,output)==0&&
		gui_window_client_manager_claim(&foreign_manager,&status)==0,"make a surface and separate claim on the second output"))return;
	check(gui_window_client_manager_ime_arm(manager,target,serial,11,3,id)<0&&errno==ESTALE,
		"a foreign output's surface cannot arm the local focus");
	check(gui_window_client_manager_ime_key(&foreign_manager,target,serial,11,1,KEY_A,false)<0&&errno==ESTALE&&
		count_input(&other,NULL)==0,"the second output cannot use the first output's target or binding");
	check(gui_window_client_close(&foreign_manager)==0&&gui_window_client_close(&other)==0&&output_fixture("Remove")==0,
		"close the second output's test clients and remove it");
}

int main(void){
	gui_window_client manager,a,b,overlay;
	gui_window_manager_status status;
	gui_window_manager_window owner;
	gui_window_desktop desktop,original;
	struct window_event event;
	uint32_t aid,bid,oid;
	uint64_t first,serial;
	gui_window_client_init(&manager);
	if(!check(
		gui_window_client_open(&manager,0)==0&&gui_window_client_manager_claim(&manager,&status)==0&&
		surface(&a,0,0,WINDOW_UAPI_ID_AUTO,&aid)==0&&surface(&b,0,0,WINDOW_UAPI_ID_AUTO,&bid)==0&&
		surface(&overlay,0,WINDOW_CREATE_NO_KEYBOARD_FOCUS,WINDOW_UAPI_ID_AUTO,&oid)==0,
		"claim the output and create two visible windows"
	))goto out;
	check(gui_window_client_manager_window(&manager,WINDOW_QUERY_BY_ID,0,oid,0,&owner)==0&&
		owner.client_id==overlay.id&&owner.owner_bus>0&&owner.owner_tgid==getpid()&&owner.owner_sid==getsid(0)&&
		owner.owner_uid==geteuid()&&owner.owner_gid==getegid()&&owner.no_keyboard_focus,
		"manager sees the kernel-stamped owner of a live no-focus surface");
	check(gui_window_client_manager_window(&a,WINDOW_QUERY_BY_ID,0,oid,0,&owner)<0&&errno==EPERM,
		"a client that did not claim the output cannot read owner metadata");
	check_caller(&manager,false);
	check_caller(&manager,true);
	if(!check(
		gui_window_client_manager_focus(&manager,aid,false,0)==0&&
		gui_window_client_manager_status(&manager,&status)==0&&status.focused_id==aid&&status.focus_serial>0,
		"focus A and read its serial"
	))goto out;
	first=status.focus_serial;
	check(gui_window_client_manager_ime_arm(&a,aid,first,11,1,oid)<0&&errno==EPERM,
		"an ordinary client cannot arm its own focus");
	if(!check(gui_window_client_manager_ime_arm(&manager,aid,first,11,1,oid)==0&&
		gui_window_client_manager_focus(&manager,bid,false,0)==0,
		"arm A and move focus from A to B"))goto out;
	check(
		gui_window_client_manager_inject_key(&manager,aid,first,KEY_A,true,0)<0&&errno==ESTALE,
		"legacy injection rejects the old target"
	);
	check(gui_window_client_manager_ime_key(&manager,aid,first,11,1,KEY_A,true)<0&&errno==ESTALE,
		"an armed request cannot follow focus to B");
	check(count_input(&b,NULL)==0,"the newly focused window received no key");
	if(!check(gui_window_client_manager_focus(&manager,aid,false,0)==0&&
		gui_window_client_manager_status(&manager,&status)==0&&status.focused_id==aid&&status.focus_serial>first,
		"returning to A has a new focus serial"))goto out;
	serial=status.focus_serial;
	check(gui_window_client_manager_inject_key(&manager,aid,first,KEY_A,true,0)<0&&errno==ESTALE&&
		gui_window_client_manager_ime_key(&manager,aid,first,11,1,KEY_A,true)<0&&errno==ESTALE&&
		count_input(&a,NULL)==0,"A does not receive either old key after focus leaves and returns");
	check(gui_window_client_manager_ime_arm(&manager,aid,serial,11,1,oid)<0&&errno==ESTALE,
		"a revoked generation cannot be armed again");
	check(gui_window_client_manager_ime_arm(&manager,aid,serial,11,2,bid)<0&&errno==ESTALE,
		"a focusable window cannot be an overlay");
	check(gui_window_client_manager_ime_arm(&manager,aid,serial,11,2,oid)==0,
		"the current A field can be armed");
	check(gui_window_client_manager_ime_key(&manager,aid,serial,12,2,KEY_A,true)<0&&errno==ESTALE,
		"a different field cannot receive a key");
	check(gui_window_client_manager_ime_key(&manager,aid,serial,11,2,KEY_LEFTSHIFT,false)<0&&errno==EINVAL&&
		gui_window_client_manager_ime_key(&manager,aid,serial,11,2,KEY_ENTER,true)<0&&errno==EINVAL,
		"modifier and shifted control keys are rejected");
	check(gui_window_client_manager_ime_key(&manager,aid,serial,11,2,KEY_A,true)==0&&
		count_input(&a,&event)==1&&event.type==WINDOW_EVENT_IME_KEY&&event.window_id==aid&&
		event.flags==WINDOW_EVENT_HAS_TARGET&&event.ime_key.field==11&&event.ime_key.code==KEY_A&&event.ime_key.shift==1&&
		count_input(&b,NULL)==0&&count_input(&manager,NULL)==0&&count_input(&overlay,NULL)==0,
		"the target alone receives a single shifted edit without raw key or modifier events");
	check_cross_output(&manager,aid,serial);
	check(gui_window_client_manager_ime_disarm(&manager,aid,1)<0&&errno==ESTALE&&
		gui_window_client_manager_ime_disarm(&manager,aid,2)==0&&
		gui_window_client_manager_ime_key(&manager,aid,serial,11,2,KEY_A,false)<0&&errno==ESTALE,
		"only the matching generation can disarm the binding");
	check(gui_window_client_manager_ime_arm(&manager,aid,serial,11,3,oid)==0&&
		gui_window_client_set_visible(&overlay,false,0)==0&&gui_window_client_set_visible(&overlay,true,0)==0&&
		gui_window_client_manager_ime_key(&manager,aid,serial,11,3,KEY_A,false)<0&&errno==ESTALE,
		"hiding the overlay revokes its binding even after it is shown again");
	check(gui_window_client_manager_ime_arm(&manager,aid,serial,11,4,oid)==0&&
		gui_window_client_set_visible(&a,false,0)==0&&gui_window_client_set_visible(&a,true,0)==0&&
		gui_window_client_manager_focus(&manager,aid,false,0)==0&&
		gui_window_client_manager_ime_key(&manager,aid,serial,11,4,KEY_A,false)<0&&errno==ESTALE,
		"hiding and refocusing the target cannot restore its old binding");
	check(gui_window_client_manager_status(&manager,&status)==0&&
		gui_window_client_manager_ime_arm(&manager,aid,status.focus_serial,11,5,oid)==0&&
		gui_window_client_desktop_get(&manager,WINDOW_UAPI_DESKTOP_ACTIVE,&original)==0&&
		gui_window_client_desktop_create(&manager,WINDOW_UAPI_ID_AUTO,&desktop)==0&&
		gui_window_client_desktop_activate(&manager,desktop.id)==0&&
		gui_window_client_desktop_activate(&manager,original.id)==0&&
		gui_window_client_manager_focus(&manager,aid,false,0)==0&&
		gui_window_client_manager_ime_key(&manager,aid,status.focus_serial,11,5,KEY_A,false)<0&&errno==ESTALE,
		"switching away and back invalidates the focused field");
	check(gui_window_client_manager_status(&manager,&status)==0&&
		gui_window_client_manager_ime_arm(&manager,aid,status.focus_serial,11,6,oid)==0&&
		gui_window_client_manager_release(&manager)==0&&gui_window_client_manager_claim(&manager,NULL)==0&&
		gui_window_client_manager_ime_key(&manager,aid,status.focus_serial,11,6,KEY_A,false)<0&&errno==ESTALE,
		"release and reclaim do not restore a binding");
	check(gui_window_client_manager_ime_arm(&manager,aid,status.focus_serial,11,7,oid)==0&&
		gui_window_client_destroy(&a)==0&&gui_window_client_close(&a)==0&&surface(&a,0,0,aid,&aid)==0&&
		gui_window_client_manager_focus(&manager,aid,false,0)==0&&
		gui_window_client_manager_ime_key(&manager,aid,status.focus_serial,11,7,KEY_A,false)<0&&errno==ESTALE&&
		count_input(&a,NULL)==0,"destroy and recreate with the same id cannot retarget an old key");
out:
	printf("window-ime-target: %u passed, %u failed\n",passed,failed);
	return failed?1:0;
}
