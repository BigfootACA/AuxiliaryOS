/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<errno.h>
#include<ipcbus.h>
#include<conf.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<sys/epoll.h>
#include<sys/stat.h>
#include<sys/statfs.h>
#include<unistd.h>
#include"esysmgr.h"

#define CONFIG_BUS "/system/config"
#define CONFIG_MOUNT "/data"
#define CONFIG_DIR CONFIG_MOUNT "/auxiliaryos"
#define CONFIG_FILE CONFIG_DIR "/config.json"
#define SECRET_FILE CONFIG_DIR "/secrets.bin"
#define SECRET_KEY CONFIG_DIR "/secrets.key"

static int config_bus=-1;
static bool booted,ready,attached,dirty,busy;
static bool secret_attempted;
static uint64_t due;
static dev_t device;
static mgr_timer tick;

static void config_done(int bus,int handle,const ipcbus_message*m,void*userdata);

static void secret_attach(void){
	struct stat st;
	bool create=false;
	if(secret_attempted)return;
	secret_attempted=true;
	if(lstat(SECRET_FILE,&st)<0&&errno==ENOENT){
		if(lstat(SECRET_KEY,&st)<0&&errno==ENOENT)create=true;
	}
	if(conf_secret_open(config_bus,SECRET_FILE,SECRET_KEY,create)<0)
		mgr_log(LOG_ERR,"config: secret store unavailable: %s",strerror(errno));
}

static int config_call(const char*method,const char*path,bool wait){
	ipcbus_writer w;
	ipcbus_result reply={.timeout_ms=10000};
	int r,saved;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"path");ipcbus_write_string(&w,path);
	ipcbus_write_map_end(&w);
	if(wait){
		r=ipcbus_call_method_writer(config_bus,CONFIG_BUS,method,&w,&reply);
		if(r>=0){r=reply.status;ipcbus_result_release(config_bus,&reply);if(r<0)errno=-r;}
	}else r=ipcbus_call_method_async_writer(config_bus,CONFIG_BUS,method,&w,0,config_done,(void*)method);
	saved=errno;ipcbus_writer_fini(&w);errno=saved;return r<0?-1:0;
}

static void config_done(int bus,int handle,const ipcbus_message*m,void*userdata){
	const char*method=userdata;
	int error=m->error?m->error:m->status<0?-m->status:0;
	(void)bus,(void)handle;
	busy=false;
	if(!strcmp(method,"Load")){
		if(error&&error!=ENOENT){
			mgr_log(LOG_ERR,"config: load %s: %s",CONFIG_FILE,strerror(error));
			if(error!=EINVAL&&error!=E2BIG&&error!=ELOOP&&error!=ERANGE&&error!=EOPNOTSUPP)return;
			if(rename(CONFIG_FILE,CONFIG_FILE ".corrupt")<0){
				mgr_log(LOG_ERR,"config: preserve corrupt store: %s",strerror(errno));return;
			}
		}
		attached=true;dirty=true;due=now_ms()+500;
		mgr_log(LOG_INFO,"config: persistent store attached");
	}else if(error){
		dirty=true;due=now_ms()+5000;
		mgr_log(LOG_ERR,"config: save %s: %s",CONFIG_FILE,strerror(error));
	}
}

static void config_changed(int bus,int handle,const ipcbus_message*m,void*userdata){
	(void)bus,(void)handle,(void)userdata;
	if(m->type==IPCBUS_MSG_EVENT||m->type==IPCBUS_MSG_LOST){dirty=true;due=now_ms()+500;}
}

static void config_events(void*ctx,uint32_t events){
	(void)ctx,(void)events;
	(void)ipcbus_poll(config_bus,0);
}

static bool storage(void){
	char source[512],type[64];
	struct stat st;
	struct statfs fs;
	if(!mounted_at(CONFIG_MOUNT,source,sizeof(source),type,sizeof(type))||
		stat(CONFIG_MOUNT,&st)<0||statfs(CONFIG_MOUNT,&fs)<0||fs.f_type!=0xef53||(fs.f_flags&ST_RDONLY))return false;
	if(device!=st.st_dev){attached=false;secret_attempted=false;device=st.st_dev;}
	return true;
}

static void config_tick(mgr_timer*t){
	(void)t;
	if(config_bus>=0)(void)ipcbus_poll(config_bus,0);
	if(!shutting_down()&&booted&&ready&&!busy){
		if(!storage()){
			attached=false;
			if(secret_attempted){(void)conf_secret_lock(config_bus);secret_attempted=false;}
		}
		else if(!attached){
			if(mkdir(CONFIG_DIR,0700)==0||errno==EEXIST){
				secret_attach();
				if(config_call("Load",CONFIG_FILE,false)==0)busy=true;
			}
		}else if(dirty&&now_ms()>=due){
			if(config_call("Save",CONFIG_FILE,false)==0)busy=true,dirty=false;
		}
	}
	if(!shutting_down())timer_arm_in(&tick,100);
}

void config_unit_changed(unit*u){
	if(!strcmp(u->name,"default")&&unit_active(u))booted=true;
	if(strcmp(u->name,"confd"))return;
	if(u->status==STAT_STOPPED){ready=false;attached=false;secret_attempted=false;return;}
	if(u->status!=STAT_RUNNING)return;
	ready=true;attached=false;dirty=true;
	if(config_bus<0){
		if((config_bus=ipcbus_create())<0)return;
		ipcbus_set_timeout(config_bus,10000);
		if(ipcbus_subscribe(config_bus,CONFIG_BUS,"Changed",config_changed,NULL)<0||
			!watch_fd(config_bus,EPOLLIN,config_events,NULL)){
			ipcbus_destroy(config_bus);config_bus=-1;return;
		}
	}
	tick.fn=config_tick;timer_arm_in(&tick,0);
}

void config_flush(void){
	if(config_bus<0||!ready||!booted||!storage())return;
	for(uint64_t until=now_ms()+10000;busy&&now_ms()<until;)(void)ipcbus_poll(config_bus,100);
	if(busy){mgr_log(LOG_ERR,"config: flush waiting for pending I/O timed out");return;}
	if(!attached&&config_call("Load",CONFIG_FILE,true)<0&&errno!=ENOENT){
		mgr_log(LOG_ERR,"config: shutdown load: %s",strerror(errno));return;
	}
	if(config_call("Flush",CONFIG_FILE,true)<0)mgr_log(LOG_ERR,"config: flush: %s",strerror(errno));
	else mgr_log(LOG_DEBUG,"config: flushed persistent store");
}

bool config_hold_mount(const char*path){
	return shutting_down()&&ready&&booted&&!strcmp(path,CONFIG_MOUNT);
}
