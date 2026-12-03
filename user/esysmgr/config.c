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
#define STORAGE_BUS "/system/storage"
#define CONFIG_MOUNT "/data"
#define CONFIG_DIR CONFIG_MOUNT "/auxiliaryos"
#define CONFIG_FILE CONFIG_DIR "/config.json"
#define SECRET_FILE CONFIG_DIR "/secrets.bin"
#define SECRET_KEY CONFIG_DIR "/secrets.key"
#define VOLATILE_DIR "/run/auxiliaryos"
#define VOLATILE_FILE VOLATILE_DIR "/secrets.bin"
#define VOLATILE_KEY VOLATILE_DIR "/secrets.key"

static int config_bus=-1;
static bool booted,ready,attached,dirty,busy;
static bool secret_attempted;
static bool volatile_live,volatile_failed;
/* A failed move of the volatile store is tried again from this time on. */
#define SECRET_RETRY_MS 5000U
static uint64_t secret_retry;
static int storage_property=-1;
static bool storage_state;
static bool storage_state_known;
static uint64_t due;
static dev_t device;
static mgr_timer tick;

static void config_done(int bus,int handle,const ipcbus_message*m,void*userdata);

static void config_schedule(uint64_t deadline){
	if(!shutting_down()&&(!tick.armed||deadline<tick.due))timer_arm(&tick,deadline);
}

static void config_wait_reply(void){
	int timeout;
	if(busy&&(timeout=ipcbus_timeout(config_bus))>=0)
		config_schedule(now_ms()+(unsigned)timeout);
}

/* A key is made only when neither the store nor its key exists. */
static bool secret_absent(const char*file,const char*key){
	struct stat st;
	return lstat(file,&st)<0&&errno==ENOENT&&lstat(key,&st)<0&&errno==ENOENT;
}

static void secret_volatile(void);

static void secret_attach(void){
	struct stat st;
	bool create=false,store_absent;
	if(secret_attempted)return;
	secret_attempted=true;
	store_absent=lstat(SECRET_FILE,&st)<0&&errno==ENOENT;
	if(store_absent){
		if(lstat(SECRET_KEY,&st)<0&&errno==ENOENT)create=true;
	}
	/* A restarted confd forgot the volatile store; its files still hold this boot's secrets. */
	if(!volatile_live&&lstat(VOLATILE_FILE,&st)==0){
		volatile_failed=false;
		secret_volatile();
	}
	if(volatile_live){
		/*
		 * A key without a store is what a stopped move leaves; confd reuses it.
		 * confd keeps the volatile store when this fails, and the tick retries.
		 */
		if(conf_secret_migrate(config_bus,SECRET_FILE,SECRET_KEY,store_absent)<0){
			mgr_log(LOG_ERR,"config: move volatile secrets to persistent storage: %s",
				strerror(errno));
			secret_attempted=false;
			secret_retry=now_ms()+SECRET_RETRY_MS;
			return;
		}
		volatile_live=false;
		mgr_log(LOG_DEBUG,"config: volatile secrets moved to persistent storage");
		return;
	}
	if(conf_secret_open(config_bus,SECRET_FILE,SECRET_KEY,create)<0)
		mgr_log(LOG_ERR,"config: secret store unavailable: %s",strerror(errno));
}

/* Without persistent storage, secrets still work until reboot from RAM. */
static void secret_volatile(void){
	struct stat st;
	if(volatile_live||volatile_failed)return;
	volatile_failed=true;
	if(mkdir(VOLATILE_DIR,0700)<0&&errno!=EEXIST)goto fail;
	if(lstat(VOLATILE_DIR,&st)<0)goto fail;
	if(!S_ISDIR(st.st_mode)||st.st_uid){
		errno=EPERM;
		goto fail;
	}
	if((st.st_mode&077)&&chmod(VOLATILE_DIR,0700)<0)goto fail;
	if(conf_secret_open_volatile(config_bus,VOLATILE_FILE,VOLATILE_KEY,
		secret_absent(VOLATILE_FILE,VOLATILE_KEY))<0)goto fail;
	volatile_live=true;
	volatile_failed=false;
	mgr_log(LOG_DEBUG,"config: secrets kept in memory until persistent storage appears");
	return;
fail:
	mgr_log(LOG_ERR,"config: volatile secret store unavailable: %s",strerror(errno));
}

static void storage_publish(bool available){
	ipcbus_value*value;
	if(config_bus<0||(storage_state_known&&storage_state==available))return;
	if(!(value=ipcbus_value_string(available?"ready":"unavailable")))return;
	if(storage_property<0)
		storage_property=ipcbus_create_property(config_bus,STORAGE_BUS,"State",
			IPCBUS_PROP_READONLY,value,NULL,NULL);
	else if(ipcbus_property_set(storage_property,value)<0)
		mgr_log(LOG_WARN,"config: publish storage state: %s",strerror(errno));
	if(storage_property>=0)storage_state=available,storage_state_known=true;
	ipcbus_value_free(value);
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
			if(error!=EINVAL&&error!=E2BIG&&error!=ELOOP&&error!=ERANGE&&error!=EOPNOTSUPP){
				config_schedule(now_ms()+5000);
				return;
			}
			if(rename(CONFIG_FILE,CONFIG_FILE ".corrupt")<0){
				mgr_log(LOG_ERR,"config: preserve corrupt store: %s",strerror(errno));
				config_schedule(now_ms()+5000);
				return;
			}
		}
		attached=true;dirty=true;due=now_ms()+500;
		mgr_log(LOG_INFO,"config: persistent store attached");
	}else if(error){
		dirty=true;due=now_ms()+5000;
		mgr_log(LOG_ERR,"config: save %s: %s",CONFIG_FILE,strerror(error));
	}
	config_schedule(due);
}

static void config_changed(int bus,int handle,const ipcbus_message*m,void*userdata){
	(void)bus,(void)handle,(void)userdata;
	if(m->type==IPCBUS_MSG_EVENT||m->type==IPCBUS_MSG_LOST){
		dirty=true;
		due=now_ms()+500;
		if(attached&&!busy)config_schedule(due);
	}
}

static void config_mount_changed(int bus,int handle,const ipcbus_message*m,void*userdata){
	(void)bus,(void)handle,(void)userdata;
	if(m->type==IPCBUS_MSG_LOST||
		(m->type==IPCBUS_MSG_CHANGED&&m->name&&!strcmp(m->name,"Generation")))
		config_schedule(now_ms());
}

static void config_events(void*ctx,uint32_t events){
	(void)ctx,(void)events;
	(void)ipcbus_poll(config_bus,0);
	config_wait_reply();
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
		bool available=storage();
		storage_publish(available);
		if(!available){
			attached=false;
			/* A volatile store whose move failed stays open for the next attach. */
			if(volatile_live)secret_attempted=false;
			if(secret_attempted){(void)conf_secret_lock(config_bus);secret_attempted=false;}
			secret_volatile();
		}
		else if(!attached){
			if(mkdir(CONFIG_DIR,0700)==0||errno==EEXIST){
				secret_attach();
				if(config_call("Load",CONFIG_FILE,false)==0)busy=true;
				else config_schedule(now_ms()+5000);
			}else config_schedule(now_ms()+5000);
		}else{
			if(volatile_live&&!secret_attempted){
				if(now_ms()>=secret_retry)secret_attach();
				if(!secret_attempted)config_schedule(secret_retry);
			}
			if(dirty){
				if(now_ms()<due)config_schedule(due);
				else if(config_call("Save",CONFIG_FILE,false)==0)busy=true,dirty=false;
				else config_schedule(now_ms()+5000);
			}
		}
	}
	config_wait_reply();
}

void config_unit_changed(unit*u){
	if(!strcmp(u->name,"default")&&unit_active(u)){
		booted=true;
		if(ready)config_schedule(now_ms());
	}
	if(strcmp(u->name,"confd"))return;
	/* confd forgets an open store when it stops or starts again. */
	if(u->status==STAT_STOPPED||u->status==STAT_RUNNING){
		volatile_live=false;
		volatile_failed=false;
	}
	if(u->status==STAT_STOPPED){
		ready=false;attached=false;secret_attempted=false;
		if(config_bus>=0){ipcbus_destroy(config_bus);config_bus=-1;}
		storage_property=-1;storage_state_known=false;
		return;
	}
	if(u->status!=STAT_RUNNING)return;
	ready=true;attached=false;dirty=true;
	/* A new confd has no store open: attach, and move a volatile one, again. */
	secret_attempted=false;
	if(config_bus<0){
		if((config_bus=ipcbus_create())<0)return;
		ipcbus_set_timeout(config_bus,10000);
		if(ipcbus_subscribe(config_bus,CONFIG_BUS,"Changed",config_changed,NULL)<0||
			ipcbus_watch_properties(config_bus,"/kernel/mounts",config_mount_changed,NULL)<0||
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
