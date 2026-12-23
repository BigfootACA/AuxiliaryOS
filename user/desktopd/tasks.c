/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<gui/app-principal.h>
#include<gui/task-context.h>
#include<ipcbus.h>
#include<errno.h>
#include<poll.h>
#include<signal.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<sys/pidfd.h>
#include<unistd.h>

typedef struct desktop_task{
	ipcbus_call*lease;
	uint64_t bus;
	pid_t pid;
	uid_t uid;
	int pidfd;
	char id[GUI_TASK_ID_MAX],package[GUI_TASK_PACKAGE_MAX];
}desktop_task;

typedef struct desktop_tasks{
	desktop_task tasks[GUI_TASK_LIMIT];
	uint64_t epoch,serial,revision;
	int events;
}desktop_tasks;

static volatile sig_atomic_t stopping;

static void stop(int signal){
	(void)signal;
	stopping=1;
}

static void task_exit(desktop_tasks*s,desktop_task*t){
	if(t->lease){
		ipcbus_writer event;
		ipcbus_writer_init(&event,NULL,0);
		ipcbus_write_map_begin(&event);
		ipcbus_write_key(&event,"epoch");ipcbus_write_int(&event,s->epoch);
		ipcbus_write_key(&event,"revision");ipcbus_write_int(&event,++s->revision);
		ipcbus_write_key(&event,"kind");ipcbus_write_string(&event,"task-exit");
		ipcbus_write_key(&event,"task");ipcbus_write_string(&event,t->id);
		ipcbus_write_key(&event,"package");ipcbus_write_string(&event,t->package);
		ipcbus_write_map_end(&event);
		(void)ipcbus_send_channel_writer(s->events,&event);
		ipcbus_writer_fini(&event);
		(void)ipcbus_reply(t->lease,-ECANCELED,NULL);
	}
	close(t->pidfd);
	memset(t,0,sizeof(*t));
}

static void reap(desktop_tasks*s){
	for(size_t i=0;i<GUI_TASK_LIMIT;i++){
		desktop_task*t=&s->tasks[i];
		if(!t->pid)continue;
		struct pollfd fd={.fd=t->pidfd,.events=POLLIN};
		if(poll(&fd,1,0)>0)task_exit(s,t);
	}
}

static int32_t admit(int bus,ipcbus_call*call,const ipcbus_message*msg,void*opaque){
	desktop_tasks*s=opaque;
	desktop_task*slot=NULL;
	int64_t pid,uid;
	size_t length,count=0;
	(void)bus;(void)call;
	if(msg->uid)return -EACCES;
	const char*package=ipcbus_view_string(ipcbus_view_get(msg->value,"package"),&length);
	if(!package||!length||length>=GUI_TASK_PACKAGE_MAX||memchr(package,0,length)||
		!ipcbus_view_int(ipcbus_view_get(msg->value,"pid"),&pid)||pid<=0||pid>INT32_MAX||
		!ipcbus_view_int(ipcbus_view_get(msg->value,"uid"),&uid)||uid<0||uid>UINT32_MAX)
		return -EINVAL;
	reap(s);
	for(size_t i=0;i<GUI_TASK_LIMIT;i++){
		desktop_task*t=&s->tasks[i];
		if(!t->pid){if(!slot)slot=t;continue;}
		if(t->pid==pid)return -EEXIST;
		/* Packages share these users, so theirs are told apart by name. */
		if (uid == 0 || gui_session_app_uid((uid_t)uid)) {
			if (!strcmp(t->package, package))
				count++;
		} else if (t->uid == uid) {
			count++;
		}
	}
	if(!slot||count>=GUI_TASKS_PER_UID)return -ENOSPC;
	int fd=pidfd_open((pid_t)pid,0);
	if(fd<0)return -errno;
	slot->pidfd=fd;slot->pid=(pid_t)pid;slot->uid=(uid_t)uid;
	memcpy(slot->package,package,length);slot->package[length]=0;
	snprintf(slot->id,sizeof(slot->id),"%016llx-%016llx",
		(unsigned long long)s->epoch,(unsigned long long)++s->serial);
	return 0;
}

static int32_t bind_task(int bus,ipcbus_call*call,const ipcbus_message*msg,void*opaque){
	desktop_tasks*s=opaque;
	(void)bus;
	if(msg->flags&IPCBUS_MSGF_NOREPLY)return -EINVAL;
	reap(s);
	for(size_t i=0;i<GUI_TASK_LIMIT;i++){
		desktop_task*t=&s->tasks[i];
		if(!t->pid||t->pid!=msg->tgid||t->uid!=msg->uid)continue;
		if(t->lease)return -EBUSY;
		if(!(t->lease=ipcbus_defer(call)))return -errno;
		t->bus=msg->bus;
		return 0;
	}
	return -EACCES;
}

static void cancel_task(int bus,int handle,const ipcbus_message*msg,void*opaque){
	desktop_tasks*s=opaque;
	(void)bus;(void)handle;
	for(size_t i=0;i<GUI_TASK_LIMIT;i++){
		desktop_task*t=&s->tasks[i];
		if(t->lease&&ipcbus_call_id(t->lease)==msg->call_id){task_exit(s,t);break;}
	}
}

static int32_t identity(int bus,ipcbus_call*call,const ipcbus_message*msg,void*opaque){
	desktop_tasks*s=opaque;
	(void)bus;
	reap(s);
	for(size_t i=0;i<GUI_TASK_LIMIT;i++){
		desktop_task*t=&s->tasks[i];
		if(!t->lease||t->bus!=msg->bus||t->uid!=msg->uid||t->pid!=msg->tgid)continue;
		ipcbus_value*value=ipcbus_value_string(t->id);
		if(!value)return -ENOMEM;
		int result=ipcbus_reply(call,0,value)<0?-errno:0;
		ipcbus_value_free(value);
		return result;
	}
	return -EACCES;
}

static int32_t snapshot(int bus,ipcbus_call*call,const ipcbus_message*msg,void*opaque){
	desktop_tasks*s=opaque;
	ipcbus_writer writer;
	(void)bus;
	if(msg->uid)return -EACCES;
	reap(s);
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"epoch");ipcbus_write_int(&writer,s->epoch);
	ipcbus_write_key(&writer,"revision");ipcbus_write_int(&writer,s->revision);
	ipcbus_write_key(&writer,"tasks");ipcbus_write_array_begin(&writer);
	for(size_t i=0;i<GUI_TASK_LIMIT;i++){
		const desktop_task*t=&s->tasks[i];
		if(!t->lease)continue;
		ipcbus_write_map_begin(&writer);
		ipcbus_write_key(&writer,"task");ipcbus_write_string(&writer,t->id);
		ipcbus_write_key(&writer,"package");ipcbus_write_string(&writer,t->package);
		ipcbus_write_key(&writer,"uid");ipcbus_write_int(&writer,t->uid);
		ipcbus_write_key(&writer,"bus");ipcbus_write_int(&writer,t->bus);
		ipcbus_write_map_end(&writer);
	}
	ipcbus_write_array_end(&writer);
	ipcbus_write_map_end(&writer);
	int result=ipcbus_reply_writer(call,0,&writer)<0?-errno:0;
	ipcbus_writer_fini(&writer);
	return result;
}

static int32_t finish(int bus,ipcbus_call*call,const ipcbus_message*msg,void*opaque){
	desktop_tasks*s=opaque;
	size_t length;
	(void)bus;(void)call;
	if(msg->uid)return -EACCES;
	const char*id=ipcbus_view_string(msg->value,&length);
	if(!id||!length||length>=GUI_TASK_ID_MAX||memchr(id,0,length))return -EINVAL;
	for(size_t i=0;i<GUI_TASK_LIMIT;i++){
		desktop_task*t=&s->tasks[i];
		if(t->lease&&strlen(t->id)==length&&!memcmp(t->id,id,length)){
			task_exit(s,t);
			return 0;
		}
	}
	return -ENOENT;
}

/* Calls and task exits both wake this wait; SIGTERM may only arrive inside it. */
static int wait_event(const desktop_tasks*s,int bus,const sigset_t*unblocked){
	struct pollfd items[GUI_TASK_LIMIT+1];
	nfds_t count=0;
	items[count++]=(struct pollfd){.fd=bus,.events=POLLIN};
	for(size_t i=0;i<GUI_TASK_LIMIT;i++)
		if(s->tasks[i].pid)
			items[count++]=(struct pollfd){.fd=s->tasks[i].pidfd,.events=POLLIN};
	if(ppoll(items,count,NULL,unblocked)<0)return -1;
	return ipcbus_poll(bus,0);
}

int desktop_tasks_main(int argc,char**argv){
	static desktop_tasks tasks;
	int bus=ipcbus_create(),result=1,method;
	sigset_t blocked,unblocked;
	const char*ready;
	(void)argc;(void)argv;
	if(bus<0)return 1;
	sigemptyset(&blocked);
	sigaddset(&blocked,SIGTERM);
	if(sigprocmask(SIG_BLOCK,&blocked,&unblocked)<0)goto done;
	sigdelset(&unblocked,SIGTERM);
	tasks.epoch=ipcbus_bus_id(bus);
	if(ipcbus_set_policy(bus,GUI_TASK_PATH,0,-1)<0||ipcbus_set_mode(bus,0555)<0||
		(tasks.events=ipcbus_create_channel(bus,GUI_TASK_PATH,GUI_TASK_EVENTS))<0||
		ipcbus_chmod(tasks.events,0400)<0||
		(method=ipcbus_create_method(bus,GUI_TASK_PATH,"Admit",admit,&tasks))<0||
		ipcbus_chmod(method,0500)<0||
		(method=ipcbus_create_method(bus,GUI_TASK_PATH,"Snapshot",snapshot,&tasks))<0||
		ipcbus_chmod(method,0500)<0||
		(method=ipcbus_create_method(bus,GUI_TASK_PATH,"Finish",finish,&tasks))<0||
		ipcbus_chmod(method,0500)<0||
		(method=ipcbus_create_method_ex(bus,GUI_TASK_PATH,"Bind",IPCBUS_REG_CANCEL,bind_task,&tasks))<0||
		ipcbus_method_on_cancel(method,cancel_task)<0||
		ipcbus_create_method(bus,GUI_TASK_PATH,"Identity",identity,&tasks)<0||
		signal(SIGTERM,stop)==SIG_ERR)goto done;
	if((ready=getenv("ESYSMGR_STARTUP_FD"))){
		int fd=atoi(ready);
		if(fd>=3){(void)write(fd,"OK\n",3);close(fd);}
	}
	while(!stopping){
		if(wait_event(&tasks,bus,&unblocked)<0&&errno!=EINTR)goto done;
		reap(&tasks);
	}
	result=0;
done:
	for(size_t i=0;i<GUI_TASK_LIMIT;i++)if(tasks.tasks[i].pid)task_exit(&tasks,&tasks.tasks[i]);
	ipcbus_destroy(bus);
	return result;
}
