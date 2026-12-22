/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<errno.h>
#include<gui/bus.h>
#include<gui/window-client.h>
#include<linux/input-event-codes.h>
#include<pthread.h>
#include<signal.h>
#include<stdio.h>
#include<string.h>
#include<sys/wait.h>
#include<unistd.h>

static unsigned passed,failed;

static int output_fixture(const char*action);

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
	/* A manager also hears every display commit; those must not use up the reads. */
	for(unsigned i=0,n=0;i<256&&n<4096&&gui_window_client_wait_event(client,&event,50)>0;n++){
		if(event.type!=WINDOW_EVENT_COMMIT_DONE)i++;
		if(event.type==WINDOW_EVENT_KEYBOARD_KEY||event.type==WINDOW_EVENT_IME_KEY){
			count++;
			if(last)*last=event;
		}
	}
	return count;
}

/* EAGAIN means the compositor is mid-update and the request is to be repeated. */
#define RETRY(call) ({int r_;for(unsigned i_=0;(r_=(call))<0&&errno==EAGAIN&&i_<100;i_++)usleep(10000);r_;})
#define gui_window_client_manager_focus(...) RETRY((gui_window_client_manager_focus)(__VA_ARGS__))
#define gui_window_client_manager_inject_key(...) RETRY((gui_window_client_manager_inject_key)(__VA_ARGS__))
#define gui_window_client_manager_ime_arm(...) RETRY((gui_window_client_manager_ime_arm)(__VA_ARGS__))
#define gui_window_client_manager_ime_key(...) RETRY((gui_window_client_manager_ime_key)(__VA_ARGS__))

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

static int ime_call(
	int bus,const gui_window_client*manager,const char*action,uint32_t id,
	uint64_t serial,uint64_t field,uint64_t generation,uint32_t overlay,uint32_t code
){
	ipcbus_writer writer;
	struct ipcbus_call_args args={
		.path=(uintptr_t)manager->path,
		.name=(uintptr_t)"ManagerAction",
		.timeout_ms=1000,
	};
	const void*data;
	size_t length;
	unsigned char reply[1024];
	int r;
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"client");ipcbus_write_int(&writer,manager->id);
	ipcbus_write_key(&writer,"action");ipcbus_write_string(&writer,action);
	ipcbus_write_key(&writer,"id");ipcbus_write_int(&writer,id);
	ipcbus_write_key(&writer,"focusSerial");ipcbus_write_int(&writer,serial);
	ipcbus_write_key(&writer,"field");ipcbus_write_int(&writer,field);
	ipcbus_write_key(&writer,"generation");ipcbus_write_int(&writer,generation);
	if(!strcmp(action,"imeArm")){
		ipcbus_write_key(&writer,"overlay");ipcbus_write_int(&writer,overlay);
		ipcbus_write_key(&writer,"ready");ipcbus_write_bool(&writer,true);
		ipcbus_write_key(&writer,"route");ipcbus_write_string(&writer,"none");
	}else{
		ipcbus_write_key(&writer,"code");ipcbus_write_int(&writer,code);
		ipcbus_write_key(&writer,"shift");ipcbus_write_bool(&writer,false);
	}
	ipcbus_write_map_end(&writer);
	if((r=ipcbus_writer_finish(&writer,&data,&length))==0){
		args.data=(uintptr_t)data,args.len=length;
		args.reply=(uintptr_t)reply,args.reply_cap=sizeof(reply);
		r=ipcbus_sys_call(bus,&args)<0?errno:-args.status;
	}
	ipcbus_writer_fini(&writer);
	return r;
}

static void check_ime_callers(
	const gui_window_client*manager,uint32_t id,uint64_t serial,uint32_t overlay
){
	const char*actions[]={"imeArm","imeKey"};
	for(size_t action_index=0;action_index<2;action_index++)
		for(unsigned mode=0;mode<3;mode++){
			int inherited=gui_bus_current();
			int status=0;
			pid_t pid=fork();
			if(pid==0){
				int bus=inherited,r;
				if(mode==2&&(setgid(65534)<0||setuid(65534)<0))_exit(2);
				if(mode==1&&(bus=ipcbus_create())<0)_exit(3);
				r=ime_call(
					bus,manager,actions[action_index],id,serial,11,9,overlay,KEY_A
				);
				if(mode==1)_exit(r==ENOENT?0:4);
				_exit((r==EPERM||r==EACCES)?0:5);
			}
			status=0;
			if(pid>0)waitpid(pid,&status,0);
			check(pid>0&&WIFEXITED(status)&&WEXITSTATUS(status)==0,
				mode==0?(action_index==0?"same-UID child cannot arm through inherited bus":"same-UID child cannot key through inherited bus"):
				mode==1?(action_index==0?"a second bus cannot arm another manager":"a second bus cannot key another manager"):
				(action_index==0?"a different UID cannot arm through inherited bus":"a different UID cannot key through inherited bus"));
		}
}

typedef struct ime_queue_call{
	gui_window_client*manager;
	uint32_t id;
	uint64_t serial,field,generation;
	volatile int*start;
	int result,error;
}ime_queue_call;

static void*ime_queue_worker(void*opaque){
	ime_queue_call*call=opaque;
	while(!*call->start);
	errno=0;
	call->result=gui_window_client_manager_ime_key(
		call->manager,call->id,call->serial,call->field,call->generation,KEY_A,false
	);
	call->error=errno;
	return NULL;
}

static __attribute__((noinline)) void check_ime_queue_limit(
	gui_window_client*manager,gui_window_client*target,uint32_t id,
	uint64_t serial,uint64_t field,uint64_t generation,uint64_t previous_serial
){
	const unsigned workers=GUI_WINDOW_EVENT_QUEUE+1U;
	static pthread_t threads[GUI_WINDOW_EVENT_QUEUE+1U];
	static ime_queue_call calls[GUI_WINDOW_EVENT_QUEUE+1U];
	pthread_attr_t attr;
	unsigned created=0,accepted=0,enobufs=0,delivered=0;
	uint64_t queue_serial=previous_serial,last_serial=previous_serial;
	struct window_event event;
	volatile int start=0;
	for(unsigned index=0;index<256;index++){
		if(gui_window_client_wait_event(target,&event,50)<=0)break;
		queue_serial=event.serial;
	}
	check(output_fixture("PauseEvents")==0,
		"pause window event delivery before filling the IME queue");
	if(pthread_attr_init(&attr)!=0||pthread_attr_setstacksize(&attr,PTHREAD_STACK_MIN)!=0){
		check(false,"prepare the concurrent queue-limit workers");
		return;
	}
	for(;created<workers;created++){
		calls[created]=(ime_queue_call){
			.manager=manager,.id=id,.serial=serial,.field=field,
			.generation=generation,.start=&start,
		};
		if(pthread_create(&threads[created],&attr,ime_queue_worker,&calls[created])!=0)break;
	}
	pthread_attr_destroy(&attr);
	start=1;
	for(unsigned index=0;index<created;index++){
		(void)pthread_join(threads[index],NULL);
		if(calls[index].result==0)accepted++;
		else if(calls[index].error==ENOBUFS)enobufs++;
	}
	check(created==workers&&enobufs>0,
		"concurrent IME keys reach a full target queue and get ENOBUFS");
	check(output_fixture("ResumeEvents")==0,
		"resume window event delivery after the queue-limit check");
	for(unsigned index=0;index<256;index++){
		if(gui_window_client_wait_event(target,&event,50)<=0)break;
		last_serial=event.serial;
		if(event.type==WINDOW_EVENT_IME_KEY)delivered++;
	}
	check(delivered==accepted&&last_serial==queue_serial+accepted,
		"queue-limit rejection preserves every accepted IME event and serial");
}

static pid_t spawn_surface(unsigned output,uint32_t flags,uint32_t requested,int pipefd[2]){
	pid_t pid;
	if(pipe(pipefd)<0)return -1;
	if((pid=fork())<0){close(pipefd[0]);close(pipefd[1]);return -1;}
	if(!pid){
		gui_window_client client;
		uint32_t id=0;
		close(pipefd[0]);
		if(surface(&client,output,flags,requested,&id)<0||write(pipefd[1],&id,sizeof(id))!=sizeof(id))_exit(2);
		for(;;)pause();
	}
	close(pipefd[1]);
	return pid;
}

static bool read_surface_id(int pipefd[2],uint32_t*id){
	bool ok=read(pipefd[0],id,sizeof(*id))==sizeof(*id);
	close(pipefd[0]);
	return ok;
}

typedef struct manager_probe_result{
	int result,error;
}manager_probe_result;

static __attribute__((noinline)) int probe_dead_manager_binding(
	uint32_t target_id,uint64_t serial
){
	int pipefd[2];
	manager_probe_result report={.result=-2,.error=0};
	pid_t pid;
	if(pipe(pipefd)<0)return -1;
	if((pid=fork())==0){
		gui_window_client manager;
		gui_window_manager_status status;
		manager_probe_result child_report={.result=-2,.error=0};
		close(pipefd[0]);
		gui_window_client_init(&manager);
		if(gui_window_client_open(&manager,0)==0&&
			gui_window_client_manager_claim(&manager,&status)==0){
			child_report.result=gui_window_client_manager_ime_key(
				&manager,target_id,serial,11,1,KEY_A,false
			);
			child_report.error=errno;
		}
		(void)write(pipefd[1],&child_report,sizeof(child_report));
		for(;;)pause();
	}
	close(pipefd[1]);
	if(pid<0){close(pipefd[0]);return -1;}
	if(read(pipefd[0],&report,sizeof(report))!=sizeof(report))report=(manager_probe_result){.result=-1};
	close(pipefd[0]);
	kill(pid,SIGTERM);waitpid(pid,NULL,0);
	if(report.result==-2)return -1;
	if(report.result==0)return 1;
	if(report.result<0&&report.error==ESTALE)return 0;
	return -1;
}

static void check_process_surface_death(
	gui_window_client*manager,gui_window_client*target,uint32_t target_id,
	uint32_t overlay_id
){
	int pipefd[2];
	uint32_t id=0;
	pid_t pid=spawn_surface(0,0,710,pipefd);
	check(pid>0&&read_surface_id(pipefd,&id)&&id==710,"a separate target process creates a live window");
	if(pid>0&&id==710){
		check(gui_window_client_manager_focus(manager,id,false,0)==0&&
			gui_window_client_manager_status(manager,(gui_window_manager_status*)&(gui_window_manager_status){0})==0,
			"the manager can focus a target owned by another process");
		gui_window_manager_status status;
		if(gui_window_client_manager_status(manager,&status)==0&&
			gui_window_client_manager_ime_arm(manager,id,status.focus_serial,11,8,overlay_id)==0){
			kill(pid,SIGTERM);waitpid(pid,NULL,0);usleep(100000);
			check(gui_window_client_manager_ime_key(manager,id,status.focus_serial,11,8,KEY_A,false)<0&&errno==ESTALE&&
				count_input(target,NULL)==0,"closing a target process revokes its old IME binding");
			/* Reusing the numeric id must not resurrect the old binding. */
			pid=spawn_surface(0,0,710,pipefd);
			check(pid>0&&read_surface_id(pipefd,&id)&&id==710,
				"a replacement process can reuse the closed target id");
			if(pid>0&&id==710){
				gui_window_manager_status replacement_status;
				check(gui_window_client_manager_focus(manager,id,false,0)==0&&
					gui_window_client_manager_status(manager,&replacement_status)==0&&
					gui_window_client_manager_ime_key(manager,id,replacement_status.focus_serial,11,8,KEY_A,false)<0&&errno==ESTALE&&
					count_input(target,NULL)==0,
					"a replacement target cannot inherit the dead process binding");
				kill(pid,SIGTERM);waitpid(pid,NULL,0);usleep(100000);
			}else if(pid>0)kill(pid,SIGTERM),waitpid(pid,NULL,0);
		}else check(false,"arm the target process binding before death");
	}
	else if(pid>0){kill(pid,SIGTERM);waitpid(pid,NULL,0);}
	pid=spawn_surface(0,WINDOW_CREATE_NO_KEYBOARD_FOCUS,711,pipefd);
	check(pid>0&&read_surface_id(pipefd,&id)&&id==711,"a separate overlay process creates a live surface");
	if(pid>0&&id==711){
		gui_window_manager_status status;
		check(gui_window_client_manager_focus(manager,target_id,false,0)==0&&
			gui_window_client_manager_status(manager,&status)==0&&
			gui_window_client_manager_ime_arm(manager,target_id,status.focus_serial,11,9,id)==0,
			"arm a binding through a separate overlay process");
		kill(pid,SIGTERM);waitpid(pid,NULL,0);usleep(100000);
		check(gui_window_client_manager_ime_key(manager,target_id,status.focus_serial,11,9,KEY_A,false)<0&&errno==ESTALE&&
			count_input(target,NULL)==0,"closing the overlay process revokes its old IME binding");
	}else if(pid>0){kill(pid,SIGTERM);waitpid(pid,NULL,0);}
}

static void check_manager_process_death(gui_window_client*manager){
	int pipefd[2];
	pid_t target_pid,overlay_pid,manager_pid;
	uint32_t target_id=0,overlay_id=0;
	uint64_t old_serial=0;
	char ready=0;
	int target_pipe[2],overlay_pipe[2];
	if(!check(gui_window_client_manager_release(manager)==0,
		"release the original manager before a separate manager process test"))return;
	target_pid=spawn_surface(0,0,700,target_pipe);
	overlay_pid=spawn_surface(0,WINDOW_CREATE_NO_KEYBOARD_FOCUS,701,overlay_pipe);
	check(target_pid>0&&read_surface_id(target_pipe,&target_id)&&target_id==700&&
		overlay_pid>0&&read_surface_id(overlay_pipe,&overlay_id)&&overlay_id==701,
		"separate target and overlay processes create live surfaces");
	if(target_pid<=0||overlay_pid<=0||target_id!=700||overlay_id!=701){
		if(target_pid>0)kill(target_pid,SIGTERM),waitpid(target_pid,NULL,0);
		if(overlay_pid>0)kill(overlay_pid,SIGTERM),waitpid(overlay_pid,NULL,0);
		(void)gui_window_client_manager_claim(manager,NULL);
		return;
	}
	if(pipe(pipefd)<0){
		check(false,"create a manager death pipe");
		kill(target_pid,SIGTERM);waitpid(target_pid,NULL,0);
		kill(overlay_pid,SIGTERM);waitpid(overlay_pid,NULL,0);
		(void)gui_window_client_manager_claim(manager,NULL);
		return;
	}
	if((manager_pid=fork())==0){
		gui_window_client child_manager;
		gui_window_manager_status status;
		close(pipefd[0]);
		gui_window_client_init(&child_manager);
		if(gui_window_client_open(&child_manager,0)<0||
			gui_window_client_manager_claim(&child_manager,&status)<0||
			gui_window_client_manager_focus(&child_manager,target_id,false,0)<0||
			gui_window_client_manager_status(&child_manager,&status)<0||
			gui_window_client_manager_ime_arm(&child_manager,target_id,status.focus_serial,11,1,overlay_id)<0)_exit(3);
		old_serial=status.focus_serial;
		ready=1;
		(void)write(pipefd[1],&ready,1);
		(void)write(pipefd[1],&old_serial,sizeof(old_serial));
		for(;;)pause();
	}
	close(pipefd[1]);
	check(manager_pid>0&&read(pipefd[0],&ready,1)==1&&
		read(pipefd[0],&old_serial,sizeof(old_serial))==sizeof(old_serial)&&ready==1,
		"a separate manager process arms a binding for separate surfaces");
	close(pipefd[0]);
	if(manager_pid>0)kill(manager_pid,SIGTERM),waitpid(manager_pid,NULL,0);
	usleep(100000);
	{
		bool inherited=false;
		unsigned completed=0;
		for(unsigned probe=0;probe<16;probe++){
			int result=probe_dead_manager_binding(target_id,old_serial);
			if(result<0)break;
			completed++;
			if(result>0){inherited=true;break;}
			usleep(20000);
		}
		check(completed>0&&!inherited,
			"replacement manager processes cannot inherit a dead manager binding");
	}
	check(gui_window_client_manager_claim(manager,NULL)==0,
		"a new manager can claim an output after the old manager dies");
	gui_window_manager_status status;
	check(gui_window_client_manager_focus(manager,target_id,false,0)==0&&
		gui_window_client_manager_status(manager,&status)==0&&
		gui_window_client_manager_ime_key(manager,target_id,status.focus_serial,11,1,KEY_A,false)<0&&errno==ESTALE,
		"a new manager cannot inherit the dead process binding");
	kill(target_pid,SIGTERM);waitpid(target_pid,NULL,0);
	kill(overlay_pid,SIGTERM);waitpid(overlay_pid,NULL,0);
}

static void check_manager_close_revoke(
	gui_window_client*manager,gui_window_client*target,
	uint32_t target_id,uint32_t overlay_id
){
	gui_window_manager_status status;
	check(gui_window_client_manager_status(manager,&status)==0&&
		gui_window_client_manager_ime_arm(manager,target_id,status.focus_serial,11,200,overlay_id)==0,
		"arm a binding before closing the manager client");
	bool inherited=false,completed=false;
	for(unsigned attempt=0;attempt<64&&!inherited;attempt++){
		if(!check(gui_window_client_close(manager)==0&&gui_window_client_open(manager,0)==0&&
			gui_window_client_manager_claim(manager,&status)==0,
			"close and reopen the manager client while its old binding is live"))break;
		completed=true;
		if(gui_window_client_manager_ime_key(manager,target_id,status.focus_serial,11,200,KEY_A,false)==0){
			inherited=true;
			(void)count_input(target,NULL);
		}else if(errno!=ESTALE)break;
	}
	check(completed&&!inherited,
		"closing and reopening the manager client revokes its old IME binding");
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
	if(!check(output_fixture("ReleaseManager")==0&&
		surface(&other,output,WINDOW_CREATE_NO_KEYBOARD_FOCUS,501,&id)==0&&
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
	static gui_window_client manager,a,b,overlay,secure;
	static gui_window_manager_status status;
	static gui_window_manager_window owner;
	static gui_window_desktop desktop,original;
	static struct window_event event;
	uint32_t aid,bid,oid,sid;
	uint64_t first,serial;
	gui_window_client_init(&manager);
	if(!check(
		gui_window_client_open(&manager,0)==0&&gui_window_client_manager_claim(&manager,&status)==0&&
		surface(&a,0,0,WINDOW_UAPI_ID_AUTO,&aid)==0&&surface(&b,0,0,WINDOW_UAPI_ID_AUTO,&bid)==0&&
		surface(&overlay,0,WINDOW_CREATE_NO_KEYBOARD_FOCUS,WINDOW_UAPI_ID_AUTO,&oid)==0&&
		surface(&secure,0,WINDOW_CREATE_SECURE_INPUT,WINDOW_UAPI_ID_AUTO,&sid)==0,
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
	check(gui_window_client_manager_inject_key(&manager,aid,serial,KEY_F1,true,0)==0&&
		count_input(&a,&event)==1&&event.type==WINDOW_EVENT_KEYBOARD_KEY&&
		event.input.input_code==KEY_F1&&count_input(&manager,&event)==1&&
		(event.flags&WINDOW_EVENT_GLOBAL),
		"injectKey delivers a non-text key to the focused ordinary window");
	check(gui_window_client_manager_focus(&manager,sid,false,0)==0&&
		gui_window_client_manager_status(&manager,&status)==0&&status.focused_id==sid,
		"focus the secure-input window for injected-key isolation");
	check(gui_window_client_manager_inject_key(&manager,sid,status.focus_serial,KEY_F1,true,0)==0&&
		count_input(&secure,NULL)==0&&count_input(&manager,NULL)==0,
		"secure-input windows receive no injected key or manager copy");
	check(gui_window_client_manager_focus(&manager,aid,false,0)==0&&
		gui_window_client_manager_status(&manager,&status)==0&&status.focused_id==aid,
		"restore focus to the ordinary window after secure-input coverage");
	serial=status.focus_serial;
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
	check_ime_callers(&manager,aid,serial,oid);
	check_ime_queue_limit(&manager,&a,aid,serial,11,2,event.serial);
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
	check_process_surface_death(&manager,&a,aid,oid);
	check_manager_close_revoke(&manager,&a,aid,oid);
	check_manager_process_death(&manager);
out:
	printf("window-ime-target: %u passed, %u failed\n",passed,failed);
	return failed?1:0;
}
