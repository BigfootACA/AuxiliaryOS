/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"vibration.h"
#include<errno.h>
#include<ipcbus.h>
#include<linux/input.h>
#include<poll.h>
#include<pthread.h>
#include<stdio.h>
#include<string.h>
#include<sys/eventfd.h>
#include<time.h>
#include<unistd.h>

#ifndef SETTINGS_VIBRATION_ROOT
#define SETTINGS_VIBRATION_ROOT "/kernel/input"
#endif

#define VIBRATION_INPUT_ROOT SETTINGS_VIBRATION_ROOT
#define VIBRATION_PATH_MAX 96U
#define VIBRATION_NAME_MAX 64U
#define VIBRATION_TIMEOUT_MS 1000
#define VIBRATION_SINGLE_MS 180U

typedef struct vibration_pattern_step{
	uint16_t duration_ms,gap_ms,percent;
}vibration_pattern_step;

static const vibration_pattern_step vibration_pattern[]={
	{120,70,100},
	{60,70,55},
	{120,0,100},
};

static struct{
	int discovery_bus,discovery_watch,session_bus;
	int64_t effect;
	char device[VIBRATION_PATH_MAX];
	char session[VIBRATION_PATH_MAX];
	char name[VIBRATION_NAME_MAX];
	uint64_t pattern_next;
	unsigned intensity,pattern_step;
	int error,probe_error,open_error,operation_error;
	bool available,active,pattern_active,changed,scan_pending;
}vibration={.discovery_bus=-1,.discovery_watch=-1,.session_bus=-1,
	.effect=-1,.intensity=SETTINGS_VIBRATION_INTENSITY_DEFAULT};

typedef struct vibration_snapshot{
	char name[VIBRATION_NAME_MAX];
	unsigned intensity;
	int error,probe_error,open_error,operation_error;
	bool available,active,scanning;
}vibration_snapshot;

static pthread_mutex_t vibration_worker_lock=PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t vibration_worker_cond=PTHREAD_COND_INITIALIZER;
static pthread_t vibration_worker_thread;
static vibration_snapshot vibration_public;
static char vibration_public_name[VIBRATION_NAME_MAX];
static uint64_t vibration_public_generation,vibration_public_reported;
static uint64_t vibration_worker_wakeup_count;
static int vibration_worker_wake_fd=-1;
/* Never closed: a window may still wait on it after the pages are gone. */
static int vibration_notify_fd=-1;
static bool vibration_worker_created,vibration_worker_running;
static bool vibration_worker_busy,vibration_worker_shutdown;
static bool vibration_worker_scan_active;
static bool vibration_worker_polling;
static unsigned vibration_worker_ui_ops;
static bool vibration_worker_scan,vibration_worker_open;
static bool vibration_worker_poll_pending;
static bool vibration_worker_suspend;
static bool vibration_worker_paused,vibration_worker_page_active;

static int vibration_scan(bool open,bool*selected_seen);
static int vibration_worker_start(void);
static int vibration_worker_schedule(bool scan,bool open,bool poll);
static void vibration_worker_stop(void);
static void vibration_snapshot_publish(void);
static bool vibration_ui_operation_begin(void);
static void vibration_ui_operation_end(void);

static __attribute__((noinline)) bool vibration_worker_cancelled(void){
	bool cancelled;
	pthread_mutex_lock(&vibration_worker_lock);
	cancelled=vibration_worker_shutdown||vibration_worker_suspend;
	pthread_mutex_unlock(&vibration_worker_lock);
	return cancelled;
}

static settings_vibration_foreground_cb vibration_foreground_check;
static settings_vibration_intensity_policy vibration_intensity_policy;
static void*vibration_intensity_policy_opaque;
static void vibration_update_error(void);

void settings_vibration_set_foreground_check(
	settings_vibration_foreground_cb callback
){
	vibration_foreground_check=callback;
}

void settings_vibration_set_intensity_policy(
	settings_vibration_intensity_policy policy,void*opaque
){
	vibration_intensity_policy=policy;
	vibration_intensity_policy_opaque=opaque;
}

static void vibration_copy(char*out,size_t size,const char*text){
	size_t length=text?strlen(text):0;
	if(!size)return;
	if(length>=size)length=size-1U;
	if(length)memcpy(out,text,length);
	out[length]=0;
}

static void vibration_watch(int bus,int watch,const ipcbus_message*message,
	void*userdata){
	(void)bus;(void)watch;(void)userdata;
	if(!message)return;
	if(message->type==IPCBUS_MSG_UP||message->type==IPCBUS_MSG_CHANGED||
	   message->type==IPCBUS_MSG_LOST||
	   (message->type==IPCBUS_MSG_HANGUP&&vibration.available))
		vibration.changed=true;
}

static void vibration_release_method(const char*name,bool count){
	ipcbus_writer writer;
	ipcbus_result reply={.timeout_ms=VIBRATION_TIMEOUT_MS};
	if(vibration.session_bus<0||vibration.effect<0||!vibration.session[0])return;
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"id");
	ipcbus_write_int(&writer,vibration.effect);
	if(count){
		ipcbus_write_key(&writer,"count");
		ipcbus_write_int(&writer,0);
	}
	ipcbus_write_map_end(&writer);
	if(!writer.error)(void)ipcbus_call_method_writer(
		vibration.session_bus,vibration.session,name,&writer,&reply
	);
	ipcbus_writer_fini(&writer);
	ipcbus_result_release(vibration.session_bus,&reply);
}

static int vibration_ensure_bus(void){
	if(vibration.discovery_bus<0&&(vibration.discovery_bus=ipcbus_create())<0){
		vibration.probe_error=errno?:EIO;
		vibration.scan_pending=true;
		vibration_update_error();
		return -1;
	}
	if(vibration.discovery_watch>=0)return 0;
	if((vibration.discovery_watch=ipcbus_watch_names(
		vibration.discovery_bus,VIBRATION_INPUT_ROOT,vibration_watch,NULL
	))<0){
		vibration.probe_error=errno?:ENOMEM;
		vibration.scan_pending=true;
		vibration_update_error();
		errno=vibration.probe_error;
		return -1;
	}
	return 0;
}

static void vibration_session_release(void){
	vibration.pattern_active=false;
	vibration.pattern_step=0;
	vibration.pattern_next=0;
	if(vibration.session_bus>=0&&vibration.effect>=0&&vibration.session[0]){
		vibration_release_method("PlayEffect",true);
		vibration_release_method("EraseEffect",false);
	}
	if(vibration.session_bus>=0){
		(void)ipcbus_destroy(vibration.session_bus);
	}
	vibration.session_bus=-1;
	vibration.effect=-1;
	vibration.session[0]=0;
	vibration.active=false;
}

static void vibration_failed(int error){
	vibration_session_release();
	vibration.operation_error=error?:EIO;
	vibration_update_error();
	vibration_snapshot_publish();
	errno=vibration.operation_error;
}

void settings_vibration_init(void){
	if(vibration_worker_created)settings_vibration_destroy();
	pthread_mutex_lock(&vibration_worker_lock);
	if(vibration_notify_fd<0)
		vibration_notify_fd=eventfd(0,EFD_CLOEXEC|EFD_NONBLOCK);
	pthread_mutex_unlock(&vibration_worker_lock);
	memset(&vibration,0,sizeof(vibration));
	vibration.discovery_bus=vibration.discovery_watch=vibration.session_bus=-1;
	vibration.effect=-1;
	vibration.intensity=SETTINGS_VIBRATION_INTENSITY_DEFAULT;
	vibration_update_error();
	vibration_snapshot_publish();
	if(vibration_worker_start()<0){
		vibration.probe_error=errno?:EAGAIN;
		vibration.scan_pending=true;
		vibration_update_error();
		vibration_snapshot_publish();
	}
}

void settings_vibration_destroy(void){
	vibration_worker_stop();
	vibration_session_release();
	if(vibration.discovery_watch>=0)
		(void)ipcbus_close(vibration.discovery_watch);
	if(vibration.discovery_bus>=0)(void)ipcbus_destroy(vibration.discovery_bus);
	vibration.discovery_watch=vibration.discovery_bus=-1;
	vibration.available=false;
	vibration.changed=false;
	vibration.scan_pending=false;
	vibration_update_error();
	vibration_snapshot_publish();
}

static int vibration_effects_rumble(ipcbus_view effects){
	ipcbus_view supported=ipcbus_view_get(effects,"supported");
	if(!supported.at||ipcbus_view_type(supported)!=IPCBUS_TYPE_ARRAY)return -EBADMSG;
	for(size_t index=0;index<ipcbus_view_count(supported);index++){
		int64_t code;
		if(!ipcbus_view_int(ipcbus_view_at(supported,index),&code))return -EBADMSG;
		if(code==FF_RUMBLE)return 1;
	}
	return 0;
}

static bool vibration_device_path(const char*path){
	static const char prefix[]=VIBRATION_INPUT_ROOT "/";
	const char*rest;
	if(!path||strncmp(path,prefix,sizeof(prefix)-1U))return false;
	rest=path+sizeof(prefix)-1U;
	return rest[0]&&!strchr(rest,'/');
}

static int vibration_error_rank(int error){
	if(error==EACCES||error==EPERM)return 4;
	if(error==ENODEV||error==ENOENT||error==ESTALE)return 3;
	if(error==EBADMSG||error==EINVAL||error==EIO)return 2;
	return 1;
}

static void vibration_note_error(int*current,int error){
	if(!error)return;
	if(!*current||vibration_error_rank(error)>vibration_error_rank(*current))
		*current=error;
}

static int vibration_best_error(int first,int second){
	if(!first)return second;
	if(!second)return first;
	return vibration_error_rank(first)>=vibration_error_rank(second)?first:second;
}

static void vibration_update_error(void){
	if(vibration.operation_error)vibration.error=vibration.operation_error;
	else if(vibration.open_error)vibration.error=vibration.open_error;
	else if(vibration.probe_error)vibration.error=vibration.probe_error;
	else vibration.error=vibration.available?0:ENODEV;
}

static int vibration_list_page(ipcbus_list_cursor*cursor,ipcbus_result*page,
	ipcbus_view*unavailable){
	return ipcbus_list_page_ex(vibration.discovery_bus,VIBRATION_INPUT_ROOT,
		cursor,page,unavailable);
}

static int vibration_read_property(const char*path,const char*name,
	ipcbus_result*result){
	return ipcbus_read_property(vibration.discovery_bus,path,name,result);
}

static void vibration_info_name(const char*path,char*out,size_t size){
	ipcbus_result info={.timeout_ms=VIBRATION_TIMEOUT_MS};
	const char*text;
	out[0]=0;
	if(ipcbus_read_property(vibration.discovery_bus,path,"Info",&info)<0){
		ipcbus_result_release(vibration.discovery_bus,&info);
		return;
	}
	if(info.status>=0){
		text=ipcbus_view_string(ipcbus_view_get(info.value,"name"),NULL);
		if(text)vibration_copy(out,size,text);
	}
	ipcbus_result_release(vibration.discovery_bus,&info);
}

static int vibration_open_device(const char*path,char*out,size_t size){
	ipcbus_writer writer;
	ipcbus_result reply={.timeout_ms=VIBRATION_TIMEOUT_MS};
	const char*opened;
	int status;
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_map_end(&writer);
	if(ipcbus_call_method_writer(vibration.session_bus,path,"Open",&writer,&reply)<0){
		int saved=errno?:EIO;
		ipcbus_writer_fini(&writer);
		ipcbus_result_release(vibration.session_bus,&reply);
		errno=saved;
		return -1;
	}
	ipcbus_writer_fini(&writer);
	status=reply.status;
	opened=status>=0?ipcbus_view_string(ipcbus_view_get(reply.value,"path"),NULL):NULL;
	if(status>=0&&(!opened||strlen(opened)>=size))status=-EBADMSG;
	if(status>=0)vibration_copy(out,size,opened);
	ipcbus_result_release(vibration.session_bus,&reply);
	if(status<0){errno=-status;return -1;}
	return 0;
}

static int vibration_scan(bool open,bool*selected_seen){
	ipcbus_list_cursor cursor={0};
	char first_path[VIBRATION_PATH_MAX]={0},first_name[VIBRATION_NAME_MAX]={0};
	bool found=false,selected=false,scan_failed=false,cancelled=false;
	if(selected_seen)*selected_seen=false;
	vibration.probe_error=0;
	if(open)vibration.open_error=0;
	if(vibration_ensure_bus()<0){
		vibration.available=false;
		vibration.scan_pending=true;
		vibration_update_error();
		return -1;
	}
	if(open&&vibration.session_bus<0&&(vibration.session_bus=ipcbus_create())<0){
		vibration.probe_error=errno?:EIO;
		vibration.available=false;
		vibration.scan_pending=true;
		vibration_update_error();
		return -1;
	}
	for(;;){
		if(vibration_worker_cancelled()){
			cancelled=true;
			break;
		}
		ipcbus_result page={.timeout_ms=VIBRATION_TIMEOUT_MS};
		ipcbus_view unavailable={0};
		int r;
		r=vibration_list_page(&cursor,&page,&unavailable);
		if(r<0){
			vibration_note_error(&vibration.probe_error,errno?:EIO);
			ipcbus_result_release(vibration.discovery_bus,&page);
			scan_failed=true;
			break;
		}
		if(page.status<0||(page.flags&IPCBUS_MSGF_ERROR)){
			int saved=page.status<0?-page.status:EIO;
			vibration_note_error(&vibration.probe_error,saved);
			ipcbus_result_release(vibration.discovery_bus,&page);
			scan_failed=true;
			break;
		}
		for(size_t index=0;index<ipcbus_view_count(unavailable);index++){
			int64_t error;
			if(ipcbus_view_int(
				ipcbus_view_get(ipcbus_view_at(unavailable,index),"error"),
				&error
			)&&error>0)vibration_note_error(
				&vibration.probe_error,(int)error
			);
		}
		for(size_t index=0;index<ipcbus_view_count(page.value);index++){
			if(vibration_worker_cancelled()){
				cancelled=true;
				break;
			}
			ipcbus_view row=ipcbus_view_at(page.value,index);
			ipcbus_result effects={.timeout_ms=VIBRATION_TIMEOUT_MS};
			const char*path=ipcbus_view_string(ipcbus_view_get(row,"path"),NULL);
			const char*row_name=ipcbus_view_string(ipcbus_view_get(row,"name"),NULL);
			int64_t kind;
			int supported;
			if(!path||!vibration_device_path(path)||!row_name||
			   strcmp(row_name,"Effects")||
			   !ipcbus_view_int(ipcbus_view_get(row,"kind"),&kind)||
			   kind!=IPCBUS_OBJ_PROPERTY)continue;
			if(vibration_read_property(path,"Effects",&effects)<0){
				vibration_note_error(
					&vibration.probe_error,errno?:EIO
				);
				ipcbus_result_release(vibration.discovery_bus,&effects);
				continue;
			}
			if(effects.status<0){
				vibration_note_error(
					&vibration.probe_error,-effects.status
				);
				ipcbus_result_release(vibration.discovery_bus,&effects);
				continue;
			}
			supported=vibration_effects_rumble(effects.value);
			if(supported<0){
				vibration_note_error(
					&vibration.probe_error,-supported
				);
				ipcbus_result_release(vibration.discovery_bus,&effects);
				continue;
			}
			if(!supported){
				ipcbus_result_release(vibration.discovery_bus,&effects);
				continue;
			}
			found=true;
			if(!first_path[0]){
				vibration_copy(first_path,sizeof(first_path),path);
				vibration_info_name(path,first_name,sizeof(first_name));
				if(!first_name[0])vibration_copy(
					first_name,sizeof(first_name),path
				);
			}
			if(vibration.device[0]&&!strcmp(path,vibration.device))selected=true;
			if(open&&!vibration.active){
				char session[VIBRATION_PATH_MAX]={0};
				if(vibration_foreground_check&&!vibration_foreground_check()){
					cancelled=true;
					ipcbus_result_release(
						vibration.discovery_bus,&effects
					);
					break;
				}
				if(vibration_open_device(path,session,sizeof(session))<0)
					vibration_note_error(
						&vibration.open_error,errno?:EIO
					);
				else{
					if(vibration_foreground_check&&!vibration_foreground_check()){
						cancelled=true;
						vibration_session_release();
						ipcbus_result_release(
							vibration.discovery_bus,&effects
						);
						break;
					}
					vibration_copy(
						vibration.device,sizeof(vibration.device),path
					);
					vibration_info_name(
						path,first_name,sizeof(first_name)
					);
					if(!first_name[0])vibration_copy(
						first_name,sizeof(first_name),path
					);
					vibration_copy(
						vibration.name,sizeof(vibration.name),first_name
					);
					if(vibration_foreground_check&&!vibration_foreground_check()){
						cancelled=true;
						vibration_session_release();
						ipcbus_result_release(
							vibration.discovery_bus,&effects
						);
						break;
					}
					vibration_copy(
						vibration.session,sizeof(vibration.session),session
					);
					vibration.effect=-1;
					vibration.pattern_active=false;
					vibration.active=true;
					vibration.available=true;
					vibration.operation_error=0;
					vibration.open_error=0;
					vibration.scan_pending=false;
					vibration_update_error();
					if(selected_seen)*selected_seen=true;
					ipcbus_result_release(
						vibration.discovery_bus,&effects
					);
					ipcbus_result_release(
						vibration.discovery_bus,&page
					);
					return 0;
				}
			}
			ipcbus_result_release(vibration.discovery_bus,&effects);
		}
		ipcbus_result_release(vibration.discovery_bus,&page);
		if(cancelled){
			scan_failed=true;
			break;
		}
		if(cursor.done)break;
	}
	if(open&&!vibration.active&&vibration.session_bus>=0){
		vibration_session_release();
	}
	/* A failed listing waits for the Changed watch instead of polling again. */
	vibration.scan_pending=false;
	vibration.available=found;
	if(found&&(!vibration.device[0]||!selected)){
		vibration_copy(vibration.device,sizeof(vibration.device),first_path);
		vibration_copy(vibration.name,sizeof(vibration.name),first_name);
	}
	if(open&&!vibration.active){
		int error=vibration_best_error(
			vibration.probe_error,vibration.open_error
		);
		if(cancelled)error=ECANCELED;
		else if(!error&&!found)error=0;
		else if(!error)error=EIO;
		vibration.operation_error=error;
		if(!found)vibration.open_error=0;
	}
	vibration_update_error();
	if(selected_seen)*selected_seen=selected;
	if(vibration.error)errno=vibration.error;
	return cancelled||(scan_failed&&!found)?-1:0;
}
static void vibration_snapshot_publish_locked(void){
	bool scanning=vibration_worker_scan_active||vibration_worker_scan||
		vibration_worker_open||vibration_worker_suspend;
	bool changed=vibration_public.available!=vibration.available||
		vibration_public.active!=vibration.active||
		vibration_public.error!=vibration.error||
		vibration_public.probe_error!=vibration.probe_error||
		vibration_public.open_error!=vibration.open_error||
		vibration_public.operation_error!=vibration.operation_error||
		vibration_public.intensity!=vibration.intensity||
		strcmp(vibration_public.name,vibration.name)!=0;
	if((changed||vibration_public.scanning!=scanning)&&vibration_notify_fd>=0)
		(void)eventfd_write(vibration_notify_fd,1);
	if(!changed){
		vibration_public.scanning=scanning;
		return;
	}
	vibration_public.available=vibration.available;
	vibration_public.active=vibration.active;
	vibration_public.scanning=scanning;
	vibration_public.error=vibration.error;
	vibration_public.probe_error=vibration.probe_error;
	vibration_public.open_error=vibration.open_error;
	vibration_public.operation_error=vibration.operation_error;
	vibration_public.intensity=vibration.intensity;
	vibration_copy(vibration_public.name,sizeof(vibration_public.name),
		vibration.name);
	vibration_public_generation++;
}

static void vibration_snapshot_publish(void){
	pthread_mutex_lock(&vibration_worker_lock);
	vibration_snapshot_publish_locked();
	pthread_mutex_unlock(&vibration_worker_lock);
}

static int vibration_worker_poll(void){
	int polled;
	if(vibration_ensure_bus()<0){
		vibration.scan_pending=true;
		vibration_update_error();
		return -1;
	}
	polled=ipcbus_poll(vibration.discovery_bus,0);
	if(polled<0){
		int saved=errno?:EIO;
		if(saved==EINTR)return 0;
		if(vibration.discovery_watch>=0){
			(void)ipcbus_close(vibration.discovery_watch);
			vibration.discovery_watch=-1;
		}
		vibration.probe_error=saved;
		vibration.scan_pending=true;
		if(vibration.active)vibration_session_release();
		vibration.available=false;
		vibration_update_error();
		return -1;
	}
	return vibration.scan_pending||vibration.changed;
}

static void vibration_worker_wake_locked(void){
	if(vibration_worker_wake_fd>=0)(void)eventfd_write(
		vibration_worker_wake_fd,1
	);
}

static void vibration_worker_unwatch(void){
	if(vibration.discovery_watch>=0){
		(void)ipcbus_close(vibration.discovery_watch);
		vibration.discovery_watch=-1;
	}
	vibration.changed=false;
	if(vibration.discovery_bus>=0){
		while(ipcbus_poll(vibration.discovery_bus,0)>0);
	}
}

static void*vibration_worker(void*unused){
	(void)unused;
	for(;;){
		bool scan,open,poll_pending,suspend,cancel,unwatch;
		pthread_mutex_lock(&vibration_worker_lock);
		for(;;){
			struct pollfd fds[2];
			int count=1,bus,wake_fd,ready;
			while(!vibration_worker_shutdown&&!vibration_worker_suspend&&
				!vibration_worker_scan&&!vibration_worker_open&&
				!vibration_worker_poll_pending&&
				(vibration_worker_paused||vibration_worker_ui_ops))
				pthread_cond_wait(&vibration_worker_cond,&vibration_worker_lock);
			if(vibration_worker_shutdown||vibration_worker_suspend||
			   vibration_worker_scan||vibration_worker_open||
			   vibration_worker_poll_pending)break;
			wake_fd=vibration_worker_wake_fd;
			bus=vibration_worker_page_active&&!vibration_worker_paused&&
				vibration.discovery_watch>=0?vibration.discovery_bus:-1;
			fds[0]=(struct pollfd){.fd=wake_fd,.events=POLLIN};
			if(bus>=0)fds[count++]=(struct pollfd){.fd=bus,.events=POLLIN};
			vibration_worker_polling=true;
			pthread_mutex_unlock(&vibration_worker_lock);
			ready=poll(fds,(nfds_t)count,-1);
			pthread_mutex_lock(&vibration_worker_lock);
			vibration_worker_polling=false;
			pthread_cond_broadcast(&vibration_worker_cond);
			if(ready<0&&errno==EINTR){
				continue;
			}
			if(ready<0){
				vibration.probe_error=errno?:EIO;
				vibration.scan_pending=true;
				vibration_update_error();
				vibration_worker_paused=true;
				vibration_snapshot_publish_locked();
				continue;
			}
			if(fds[0].revents&POLLIN){
				eventfd_t count_value;
				(void)eventfd_read(wake_fd,&count_value);
			}
			if(count>1&&fds[1].revents&&
			   !vibration_worker_shutdown&&!vibration_worker_suspend&&
			   !vibration_worker_paused&&!vibration_worker_ui_ops){
				vibration_worker_poll_pending=true;
				vibration_snapshot_publish_locked();
				pthread_cond_signal(&vibration_worker_cond);
			}
		}
		if(vibration_worker_shutdown){
			vibration_worker_busy=true;
			vibration_worker_running=false;
			pthread_mutex_unlock(&vibration_worker_lock);
			vibration_session_release();
			vibration_worker_unwatch();
			vibration_snapshot_publish();
			pthread_mutex_lock(&vibration_worker_lock);
			vibration_worker_busy=false;
			vibration_worker_scan_active=false;
			vibration_worker_polling=false;
			pthread_cond_broadcast(&vibration_worker_cond);
			pthread_mutex_unlock(&vibration_worker_lock);
			return NULL;
		}
		scan=vibration_worker_scan||vibration_worker_open;
		open=vibration_worker_open;
		poll_pending=vibration_worker_poll_pending;
		suspend=vibration_worker_suspend;
		vibration_worker_scan=false;
		vibration_worker_open=false;
		vibration_worker_poll_pending=false;
		if(!suspend)vibration_worker_suspend=false;
		vibration_worker_busy=true;
		vibration_worker_wakeup_count++;
		vibration_worker_scan_active=scan&&!suspend;
		vibration_snapshot_publish_locked();
		pthread_mutex_unlock(&vibration_worker_lock);
		if(suspend){
			open=false;
			scan=false;
			poll_pending=false;
			vibration_session_release();
			vibration_worker_unwatch();
		}
		if(poll_pending){
			int result=vibration_worker_poll();
			if(result>0)scan=true;
			else if(result<0){
				pthread_mutex_lock(&vibration_worker_lock);
				vibration_worker_paused=true;
				vibration_snapshot_publish_locked();
				pthread_mutex_unlock(&vibration_worker_lock);
			}
		}
		if(scan&&!open&&!suspend){
			pthread_mutex_lock(&vibration_worker_lock);
			vibration_worker_scan_active=true;
			vibration_snapshot_publish_locked();
			pthread_mutex_unlock(&vibration_worker_lock);
		}
		if(open){
			vibration_session_release();
			vibration.changed=false;
			(void)vibration_scan(true,NULL);
		}else if(scan){
			bool seen=false;
			vibration.changed=false;
			int r=vibration_scan(false,&seen);
			if(vibration.active&&(r<0||!seen))vibration_session_release();
		}
		pthread_mutex_lock(&vibration_worker_lock);
		cancel=vibration_worker_suspend||vibration_worker_shutdown;
		unwatch=cancel||!vibration_worker_page_active;
		if(cancel){
			vibration_worker_open=false;
			vibration_worker_scan=false;
			vibration_worker_poll_pending=false;
		}
		vibration_worker_suspend=false;
		if(unwatch&&!vibration_worker_shutdown)vibration_worker_paused=true;
		pthread_mutex_unlock(&vibration_worker_lock);
		if(cancel&&vibration.active)vibration_session_release();
		if(unwatch)vibration_worker_unwatch();
		vibration_snapshot_publish();
		pthread_mutex_lock(&vibration_worker_lock);
		vibration_worker_busy=false;
		vibration_worker_scan_active=false;
		vibration_snapshot_publish_locked();
		pthread_cond_broadcast(&vibration_worker_cond);
		pthread_mutex_unlock(&vibration_worker_lock);
	}
}

static int vibration_worker_start(void){
	int r,wake_fd;
	pthread_mutex_lock(&vibration_worker_lock);
	if(vibration_worker_created){
		pthread_mutex_unlock(&vibration_worker_lock);
		return 0;
	}
	vibration_worker_shutdown=false;
	vibration_worker_scan=false;
	vibration_worker_open=false;
	vibration_worker_poll_pending=false;
	vibration_worker_suspend=false;
	vibration_worker_paused=false;
	if(vibration_worker_wake_fd<0&&
	   (vibration_worker_wake_fd=eventfd(0,EFD_CLOEXEC))<0){
		r=errno?:EIO;
		pthread_mutex_unlock(&vibration_worker_lock);
		errno=r;
		return -1;
	}
	wake_fd=vibration_worker_wake_fd;
	vibration_worker_wakeup_count=0;
	vibration_worker_running=true;
	if((r=pthread_create(&vibration_worker_thread,NULL,vibration_worker,NULL))){
		vibration_worker_running=false;
		(void)close(wake_fd);
		vibration_worker_wake_fd=-1;
		pthread_mutex_unlock(&vibration_worker_lock);
		errno=r;
		return -1;
	}
	vibration_worker_created=true;
	pthread_mutex_unlock(&vibration_worker_lock);
	return vibration_worker_schedule(true,false,false);
}

static int vibration_worker_schedule(bool scan,bool open,bool poll){
	pthread_mutex_lock(&vibration_worker_lock);
	if(!vibration_worker_created||vibration_worker_shutdown){
		pthread_mutex_unlock(&vibration_worker_lock);
		errno=ENODEV;
		return -1;
	}
	if(scan){
		vibration_worker_scan=true;
		vibration_worker_paused=false;
	}
	if(open){
		vibration_worker_open=true;
		vibration_worker_scan=true;
		vibration_worker_suspend=false;
		vibration_worker_paused=false;
		vibration_worker_page_active=true;
	}
	if(poll){
		vibration_worker_poll_pending=true;
		vibration_worker_paused=false;
	}
	vibration_snapshot_publish_locked();
	vibration_worker_wake_locked();
	pthread_cond_signal(&vibration_worker_cond);
	pthread_mutex_unlock(&vibration_worker_lock);
	return 0;
}

static bool vibration_ui_operation_begin(void){
	pthread_mutex_lock(&vibration_worker_lock);
	if(vibration_worker_shutdown||vibration_worker_busy||
	   vibration_worker_scan||vibration_worker_open){
		pthread_mutex_unlock(&vibration_worker_lock);
		errno=EBUSY;
		return false;
	}
	vibration_worker_poll_pending=false;
	vibration_worker_ui_ops++;
	pthread_mutex_unlock(&vibration_worker_lock);
	return true;
}

static void vibration_ui_operation_end(void){
	pthread_mutex_lock(&vibration_worker_lock);
	if(vibration_worker_ui_ops)vibration_worker_ui_ops--;
	pthread_cond_broadcast(&vibration_worker_cond);
	pthread_mutex_unlock(&vibration_worker_lock);
}

static void vibration_worker_stop(void){
	pthread_t thread;
	bool join;
	pthread_mutex_lock(&vibration_worker_lock);
	join=vibration_worker_created;
	thread=vibration_worker_thread;
	if(join){
		vibration_worker_shutdown=true;
		vibration_worker_suspend=true;
		vibration_worker_paused=true;
		vibration_worker_wake_locked();
		pthread_cond_signal(&vibration_worker_cond);
	}
	pthread_mutex_unlock(&vibration_worker_lock);
	if(join)(void)pthread_join(thread,NULL);
	pthread_mutex_lock(&vibration_worker_lock);
	vibration_worker_created=false;
	vibration_worker_running=false;
	vibration_worker_busy=false;
	vibration_worker_scan_active=false;
	vibration_worker_ui_ops=0;
	vibration_worker_shutdown=false;
	vibration_worker_scan=false;
	vibration_worker_open=false;
	vibration_worker_poll_pending=false;
	vibration_worker_suspend=false;
	vibration_worker_paused=false;
	vibration_worker_page_active=false;
	if(vibration_worker_wake_fd>=0){
		(void)close(vibration_worker_wake_fd);
		vibration_worker_wake_fd=-1;
	}
	pthread_mutex_unlock(&vibration_worker_lock);
}

static void vibration_worker_wait_idle(void){
	pthread_mutex_lock(&vibration_worker_lock);
	while(vibration_worker_created&&(vibration_worker_busy||
		vibration_worker_ui_ops||
		vibration_worker_polling||
		vibration_worker_scan||vibration_worker_open||
		vibration_worker_poll_pending||vibration_worker_suspend))
		pthread_cond_wait(&vibration_worker_cond,&vibration_worker_lock);
	pthread_mutex_unlock(&vibration_worker_lock);
}

int settings_vibration_refresh(void){
	bool created,page_active;
	int result;
	pthread_mutex_lock(&vibration_worker_lock);
	created=vibration_worker_created;
	page_active=vibration_worker_page_active;
	if(created){
		vibration_worker_paused=true;
		vibration_worker_wake_locked();
		pthread_cond_signal(&vibration_worker_cond);
	}
	pthread_mutex_unlock(&vibration_worker_lock);
	if(created)vibration_worker_wait_idle();
	if(vibration_ensure_bus()<0){
		result=-1;
		goto restore_worker;
	}
	{
		bool seen=false;
		result=vibration_scan(false,&seen);
		if(result<0){
			if(vibration.active)vibration_session_release();
		}else if(vibration.active&&!seen)vibration_session_release();
	}
	vibration_update_error();
restore_worker:
	if(created){
		pthread_mutex_lock(&vibration_worker_lock);
		vibration_worker_paused=!page_active;
		vibration_worker_wake_locked();
		pthread_cond_signal(&vibration_worker_cond);
		pthread_mutex_unlock(&vibration_worker_lock);
	}
	vibration_snapshot_publish();
	return result;
}

int settings_vibration_activate(void){
	bool already=settings_vibration_active()&&!settings_vibration_scanning();
	bool created,page_active,suspended;
	pthread_mutex_lock(&vibration_worker_lock);
	created=vibration_worker_created;
	page_active=vibration_worker_page_active;
	suspended=vibration_worker_suspend;
	pthread_mutex_unlock(&vibration_worker_lock);
	if(already&&created&&page_active&&!suspended)return 0;
	if(!created&&vibration_worker_start()<0)return -1;
	return vibration_worker_schedule(true,true,false);
}

void settings_vibration_suspend(void){
	pthread_mutex_lock(&vibration_worker_lock);
	vibration_worker_page_active=false;
	vibration_worker_paused=true;
	if(vibration_worker_created&&!vibration_worker_shutdown){
		vibration_worker_suspend=true;
		vibration_worker_open=false;
		vibration_worker_scan=false;
		vibration_worker_poll_pending=false;
		vibration_snapshot_publish_locked();
		vibration_worker_wake_locked();
		pthread_cond_signal(&vibration_worker_cond);
	}
	pthread_mutex_unlock(&vibration_worker_lock);
}

bool settings_vibration_scanning(void){
	bool scanning;
	pthread_mutex_lock(&vibration_worker_lock);
	scanning=vibration_public.scanning||vibration_worker_scan||
		vibration_worker_open||vibration_worker_suspend;
	pthread_mutex_unlock(&vibration_worker_lock);
	return scanning;
}

uint64_t settings_vibration_worker_wakeups(void){
	uint64_t wakeups;
	pthread_mutex_lock(&vibration_worker_lock);
	wakeups=vibration_worker_wakeup_count;
	pthread_mutex_unlock(&vibration_worker_lock);
	return wakeups;
}

int settings_vibration_fd(void){
	int fd;
	pthread_mutex_lock(&vibration_worker_lock);
	fd=vibration_notify_fd;
	pthread_mutex_unlock(&vibration_worker_lock);
	return fd;
}

int settings_vibration_poll(void){
	eventfd_t count;
	bool changed;
	pthread_mutex_lock(&vibration_worker_lock);
	if(vibration_notify_fd>=0)(void)eventfd_read(vibration_notify_fd,&count);
	changed=vibration_public_generation!=vibration_public_reported;
	if(changed)vibration_public_reported=vibration_public_generation;
	pthread_mutex_unlock(&vibration_worker_lock);
	return changed?1:0;
}

static vibration_snapshot vibration_snapshot_read(void){
	vibration_snapshot result;
	pthread_mutex_lock(&vibration_worker_lock);
	result=vibration_public;
	pthread_mutex_unlock(&vibration_worker_lock);
	return result;
}

bool settings_vibration_available(void){
	return vibration_snapshot_read().available;
}

bool settings_vibration_active(void){
	return vibration_snapshot_read().active;
}

int settings_vibration_error(void){
	return vibration_snapshot_read().error;
}

int settings_vibration_probe_error(void){
	return vibration_snapshot_read().probe_error;
}

int settings_vibration_open_error(void){
	return vibration_snapshot_read().open_error;
}

int settings_vibration_operation_error(void){
	return vibration_snapshot_read().operation_error;
}

const char*settings_vibration_device_name(void){
	vibration_snapshot snapshot=vibration_snapshot_read();
	vibration_copy(vibration_public_name,sizeof(vibration_public_name),
		snapshot.name);
	return vibration_public_name;
}

unsigned settings_vibration_intensity(void){
	return vibration_snapshot_read().intensity;
}

int settings_vibration_set_intensity(unsigned intensity){
	if(!vibration_ui_operation_begin())return -1;
	if(!vibration_intensity_policy||
	   !vibration_intensity_policy(vibration_intensity_policy_opaque,intensity)){
		vibration_ui_operation_end();
		errno=EACCES;
		return -1;
	}
	if(!intensity||intensity>100U){
		vibration_ui_operation_end();
		errno=EINVAL;
		return -1;
	}
	vibration.intensity=intensity;
	vibration_snapshot_publish();
	vibration_ui_operation_end();
	return 0;
}

static uint16_t vibration_magnitude(unsigned percent){
	if(!percent||percent>100U)return 0;
	return (uint16_t)((uint32_t)percent*UINT16_MAX/100U);
}

static int vibration_call(const char*name,ipcbus_writer*writer,
	ipcbus_result*reply){
	int status;
	if(ipcbus_call_method_writer(vibration.session_bus,vibration.session,name,
	   writer,reply)<0)return -1;
	status=reply->status;
	if(status>=0)return 0;
	errno=-status;
	return -1;
}

static int vibration_pulse(uint16_t duration_ms,unsigned percent){
	ipcbus_writer writer;
	ipcbus_result reply={.timeout_ms=VIBRATION_TIMEOUT_MS};
	uint16_t magnitude;
	int r;
	if(!vibration.active){errno=ENODEV;return -1;}
	if(!duration_ms||!percent||percent>100U){errno=EINVAL;return -1;}
	magnitude=vibration_magnitude(percent);
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"type");ipcbus_write_int(&writer,FF_RUMBLE);
	ipcbus_write_key(&writer,"direction");ipcbus_write_int(&writer,0);
	if(vibration.effect>=0){
		ipcbus_write_key(&writer,"id");ipcbus_write_int(&writer,vibration.effect);
	}
	ipcbus_write_key(&writer,"replay");ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"length_ms");ipcbus_write_int(&writer,duration_ms);
	ipcbus_write_key(&writer,"delay_ms");ipcbus_write_int(&writer,0);
	ipcbus_write_map_end(&writer);
	ipcbus_write_key(&writer,"parameters");ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"strong");ipcbus_write_int(&writer,magnitude);
	ipcbus_write_key(&writer,"weak");ipcbus_write_int(&writer,magnitude);
	ipcbus_write_map_end(&writer);
	ipcbus_write_map_end(&writer);
	if(writer.error){
		r=writer.error;
		ipcbus_writer_fini(&writer);
		vibration_failed(r);
		return -1;
	}
	if(vibration_call("UploadEffect",&writer,&reply)<0){
		r=errno;
		ipcbus_writer_fini(&writer);
		ipcbus_result_release(vibration.session_bus,&reply);
		if(r!=EAGAIN)vibration_failed(r);
		errno=r;
		return -1;
	}
	{
		int64_t id;
		if(!ipcbus_view_int(ipcbus_view_get(reply.value,"id"),&id)||id<0){
			ipcbus_writer_fini(&writer);
			ipcbus_result_release(vibration.session_bus,&reply);
			vibration_failed(EBADMSG);
			return -1;
		}
		vibration.effect=id;
	}
	ipcbus_writer_fini(&writer);
	ipcbus_result_release(vibration.session_bus,&reply);
	if(vibration_foreground_check&&!vibration_foreground_check()){
		vibration_failed(ECANCELED);
		return -1;
	}
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"id");ipcbus_write_int(&writer,vibration.effect);
	ipcbus_write_key(&writer,"count");ipcbus_write_int(&writer,1);
	ipcbus_write_map_end(&writer);
	if(writer.error){
		r=writer.error;
		ipcbus_writer_fini(&writer);
		vibration_failed(r);
		return -1;
	}
	memset(&reply,0,sizeof(reply));
	reply.timeout_ms=VIBRATION_TIMEOUT_MS;
	r=vibration_call("PlayEffect",&writer,&reply);
	{
		int saved=errno;
		ipcbus_writer_fini(&writer);
		ipcbus_result_release(vibration.session_bus,&reply);
		if(r<0){
			if(saved!=EAGAIN)vibration_failed(saved);
			errno=saved;
			return -1;
		}
	}
	vibration.operation_error=0;
	vibration.open_error=0;
	vibration_update_error();
	vibration_snapshot_publish();
	return 0;
}

int settings_vibration_play_single(void){
	if(!vibration_ui_operation_begin())return -1;
	if(!vibration.active){
		vibration_ui_operation_end();
		errno=ENODEV;
		return -1;
	}
	vibration.pattern_active=false;
	vibration.pattern_step=0;
	vibration.pattern_next=0;
	int r=vibration_pulse(VIBRATION_SINGLE_MS,vibration.intensity);
	vibration_ui_operation_end();
	return r;
}

static int vibration_tick(uint64_t now_ms);

int settings_vibration_play_pattern(uint64_t now_ms){
	if(!vibration_ui_operation_begin())return -1;
	if(!vibration.active){
		vibration_ui_operation_end();
		errno=ENODEV;
		return -1;
	}
	vibration.pattern_active=true;
	vibration.pattern_step=0;
	vibration.pattern_next=now_ms;
	int r=vibration_tick(now_ms);
	vibration_ui_operation_end();
	return r;
}

static int vibration_tick(uint64_t now_ms){
	const vibration_pattern_step*step;
	unsigned percent;
	int r;
	if(!vibration.pattern_active)return 0;
	if(!vibration.active){
		vibration.pattern_active=false;
		errno=ENODEV;
		return -1;
	}
	if((int64_t)(now_ms-vibration.pattern_next)<0)return 1;
	step=&vibration_pattern[vibration.pattern_step];
	percent=(vibration.intensity*step->percent+50U)/100U;
	if(!percent)percent=1;
	if((r=vibration_pulse(step->duration_ms,percent))<0){
		if(errno==EAGAIN){
			vibration.pattern_next=now_ms+20U;
			return 1;
		}
		vibration.pattern_active=false;
		return r;
	}
	vibration.pattern_step++;
	if(vibration.pattern_step>=sizeof(vibration_pattern)/sizeof(vibration_pattern[0])){
		vibration.pattern_active=false;
		vibration.pattern_next=0;
		return 0;
	}else vibration.pattern_next=now_ms+step->duration_ms+step->gap_ms;
	return 1;
}

int settings_vibration_tick(uint64_t now_ms){
	int r;
	if(!vibration_ui_operation_begin())return 1;
	r=vibration_tick(now_ms);
	vibration_ui_operation_end();
	return r;
}

uint64_t settings_vibration_now_ms(void){
	struct timespec now;
	if(clock_gettime(CLOCK_MONOTONIC,&now)<0)return 0;
	return (uint64_t)now.tv_sec*1000U+(uint64_t)now.tv_nsec/1000000U;
}
