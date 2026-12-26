/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<gui/window-client.h>
#include<gui/bus.h>
#include<gui/utf8.h>
#include<errno.h>
#include<limits.h>
#include<linux/input-event-codes.h>
#include<poll.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<time.h>
#include<unistd.h>
#include<sys/eventfd.h>
#include<sys/mman.h>

#define GUI_WINDOW_ROOT "/kernel/window"
/* Text up to this goes in the message; longer is shared. */
#define GUI_WINDOW_INLINE_TEXT_MAX WINDOW_CLIPBOARD_BLOB_MAX_SIZE
#define GUI_WINDOW_SCRATCH_ALIGN (64U*1024U)
/* How often, a millisecond apart, a lookup by id is tried again. */
#define GUI_WINDOW_QUERY_RETRIES 40U

static bool gui_window_utf8_valid(const char*text,size_t length);

/* --------------------------------------------------------- the bus */

/* An output whose events this process hears, and the clients it hands them to. */
typedef struct gui_window_listener gui_window_listener;
struct gui_window_listener{
	gui_window_listener*next;
	char path[GUI_WINDOW_PATH_MAX];
	int bus;
	int subscription;
	gui_window_client*clients;
	gui_eink_output eink;
};

static void gui_window_client_eink_retire_state(gui_window_client*client);
static void gui_window_client_eink_cancel_state(gui_window_client*client);

static gui_window_listener*gui_window_listeners;
static const gui_window_client_ops gui_window_default_ops;
static const gui_window_client_ops*gui_window_output_transport;
static void*gui_window_output_opaque;

static void gui_window_activity_lock(gui_window_client*client){
	if(client&&client->activity_lock_ready)(void)pthread_mutex_lock(&client->activity_lock);
}

static void gui_window_activity_unlock(gui_window_client*client){
	if(client&&client->activity_lock_ready)(void)pthread_mutex_unlock(&client->activity_lock);
}

static uint64_t gui_window_now_ms(void){
	struct timespec now;
	clock_gettime(CLOCK_MONOTONIC,&now);
	return (uint64_t)now.tv_sec*1000U+(uint64_t)now.tv_nsec/1000000U;
}

static int gui_window_bus_call(
	void*opaque,const char*path,const char*method,ipcbus_writer*args,gui_window_answer*answer
){
	int bus;
	(void)opaque;
	if((bus=gui_bus())<0)return -1;
	if(ipcbus_call_method_writer(bus,path,method,args,&answer->result)<0)return -1;
	answer->held=true;
	answer->value=answer->result.value;
	if(answer->result.status<0){errno=-answer->result.status;return -1;}
	return 0;
}

static int gui_window_bus_send(void*opaque,const char*path,const char*method,ipcbus_writer*args){
	int bus;
	(void)opaque;
	if((bus=gui_bus())<0)return -1;
	return ipcbus_call_method_oneway_writer(bus,path,method,args);
}

static int gui_window_bus_read_property(
	void*opaque,const char*path,const char*name,gui_window_answer*answer
){
	int bus;
	(void)opaque;
	if((bus=gui_bus())<0)return -1;
	if(ipcbus_read_property(bus,path,name,&answer->result)<0)return -1;
	answer->held=true;
	answer->value=answer->result.value;
	if(answer->result.status<0){
		errno=-answer->result.status;
		return -1;
	}
	return 0;
}

static void gui_window_bus_release(void*opaque,gui_window_answer*answer){
	(void)opaque;
	ipcbus_result_release(gui_bus_current(),&answer->result);
}

static void gui_window_bus_events(int bus,int sub,const ipcbus_message*message,void*userdata){
	gui_window_listener*listener=userdata;
	const void*events;
	size_t length;
	int64_t id;
	(void)bus,(void)sub;
	switch(message->type){
	case IPCBUS_MSG_EVENT:
		if(ipcbus_view_int(ipcbus_view_get(message->value,"client"),&id)){
			events=ipcbus_view_blob(ipcbus_view_get(message->value,"events"),&length);
			if(!events||length%sizeof(struct window_event))return;
			for(gui_window_client*client=listener->clients;client;client=client->listen_next)
				if(client->id&&client->id==id)gui_window_client_deliver(client,events,length/sizeof(struct window_event));
			break;
		}
		/* Output events, including controller commit completion, are shared. */
		events=ipcbus_view_blob(ipcbus_view_get(message->value,"event"),&length);
		if(!events||length%sizeof(struct window_event))return;
		for(gui_window_client*client=listener->clients;client;client=client->listen_next)
			gui_window_client_deliver(client,events,length/sizeof(struct window_event));
		break;
	case IPCBUS_MSG_LOST:
		for(gui_window_client*client=listener->clients;client;client=client->listen_next)
			gui_window_client_deliver_lost(client),client->ui_probe_changed=true,
			client->ui_event_lost=true;
		break;
	case IPCBUS_MSG_HANGUP:
		for(gui_window_client*client=listener->clients;client;client=client->listen_next){
			gui_window_activity_lock(client);
			client->display_endpoint_id=0,client->display_endpoint_valid=false;
			client->hangup=true,client->ui_probe_changed=true;
			if(client->activity)client->activity_lost=true;
			gui_window_client_eink_retire_state(client);
			gui_window_activity_unlock(client);
		}
		break;
	default:break;
	}
}

static void gui_window_bus_probe(int bus,int sub,const ipcbus_message*message,void*userdata){
	gui_window_client*client=userdata;
	(void)bus,(void)sub;
	if(client&&message&&(message->type==IPCBUS_MSG_CHANGED||
		message->type==IPCBUS_MSG_LOST||message->type==IPCBUS_MSG_UP||
		message->type==IPCBUS_MSG_HANGUP))client->ui_probe_changed=true;
}

static int gui_window_client_watch_probe(gui_window_client*client){
	char path[GUI_WINDOW_PATH_MAX+32];
	int length;
	if(!client||client->ops!=&gui_window_default_ops)return 0;
	length=snprintf(path,sizeof(path),"%s/client-%u",client->path,client->id);
	if(length<0||(size_t)length>=sizeof(path)){errno=ENAMETOOLONG;return -1;}
	client->probe_subscription=ipcbus_watch_property(
		gui_bus_current(),path,"UiProbe",gui_window_bus_probe,client
	);
	return client->probe_subscription<0?-1:0;
}

static int gui_window_bus_listen(void*opaque,gui_window_client*client){
	gui_window_listener*listener;
	int bus;
	(void)opaque;
	if((bus=gui_bus())<0)return -1;
	for(listener=gui_window_listeners;listener;listener=listener->next)
		if(listener->bus==bus&&!strcmp(listener->path,client->path))break;
	if(!listener){
		if(!(listener=calloc(1,sizeof(*listener))))return -1;
		strlcpy(listener->path,client->path,sizeof(listener->path));
		listener->bus=bus;
		if((listener->subscription=ipcbus_subscribe(bus,client->path,"Events",gui_window_bus_events,listener))<0){
			int saved=errno;
			free(listener);
			errno=saved;
			return -1;
		}
		listener->next=gui_window_listeners;
		gui_window_listeners=listener;
	}
	client->listen_next=listener->clients;
	listener->clients=client;
	client->eink_output=&listener->eink;
	return 0;
}

static void gui_window_bus_unlisten(void*opaque,gui_window_client*client){
	(void)opaque;
	for(gui_window_listener**link=&gui_window_listeners;*link;link=&(*link)->next){
		gui_window_listener*listener=*link;
		for(gui_window_client**entry=&listener->clients;*entry;entry=&(*entry)->listen_next){
			if(*entry!=client)continue;
			*entry=client->listen_next;
			client->listen_next=NULL;
			if(!listener->clients){
				/* A forked child's listener names the parent's connection, which it must leave alone. */
				if(listener->bus==gui_bus_current()){
					(void)ipcbus_close(listener->subscription);
				}
				*link=listener->next;
				for(gui_window_client*entry=listener->clients;entry;entry=entry->listen_next)
					entry->eink_output=NULL;
				free(listener);
			}
			return;
		}
	}
}

static void*gui_window_bus_map(void*opaque,const ipcbus_shm_ref*ref){
	void*address;
	(void)opaque;
	if(ipcbus_shm_map(ref,true,&address)<0)return MAP_FAILED;
	return address;
}

static int gui_window_bus_unmap(void*opaque,const ipcbus_shm_ref*ref,void*address){
	(void)opaque;
	return ipcbus_shm_unmap(ref,address);
}

/*
 * Waits on the process's bus, dispatching what arrives on it: the window's
 * events as well as everything else. That something was served ends the
 * wait, so the caller's loop draws what it changed. A ready wake_fd ends it
 * too and is left for its owner to read, as is the interrupt fd.
 */
static int gui_window_interrupt_event=-1;

int gui_window_interrupt_open(void){
	if(gui_window_interrupt_event<0)gui_window_interrupt_event=eventfd(0,EFD_CLOEXEC|EFD_NONBLOCK);
	return gui_window_interrupt_event<0?-1:0;
}

int gui_window_interrupt_fd(void){
	return gui_window_interrupt_event;
}

void gui_window_interrupt(void){
	int saved=errno;
	if(gui_window_interrupt_event>=0)(void)eventfd_write(gui_window_interrupt_event,1);
	errno=saved;
}

void gui_window_interrupt_clear(void){
	eventfd_t count;
	if(gui_window_interrupt_event>=0)(void)eventfd_read(gui_window_interrupt_event,&count);
}

static int gui_window_bus_wait_wake(void*opaque,int wake_fd,int interrupt_fd,int timeout_ms,bool*woken){
	uint64_t deadline=timeout_ms>0?gui_window_now_ms()+(uint64_t)timeout_ms:0;
	(void)opaque;
	for(;;){
		struct pollfd ready[3]={
			{.fd=gui_bus_current(),.events=POLLIN},
			{.fd=wake_fd,.events=POLLIN},
			{.fd=interrupt_fd,.events=POLLIN},
		};
		int left=timeout_ms,served;
		if(ready[0].fd<0){errno=ENOTCONN;return -1;}
		if(timeout_ms>0){
			uint64_t now=gui_window_now_ms();
			left=now>=deadline?0:(int)(deadline-now);
		}
		if(poll(ready,3,gui_bus_wait_limit(left))<0)return -1;
		if((ready[0].revents|ready[1].revents|ready[2].revents)&POLLNVAL){errno=EBADF;return -1;}
		if(woken&&(ready[1].revents|ready[2].revents))*woken=true;
		if((served=gui_bus_dispatch())<0)return -1;
		if(served>0)return 1;
		if(!left||(ready[1].revents|ready[2].revents))return 0;
	}
}

static int gui_window_bus_wait(void*opaque,int timeout_ms){
	return gui_window_bus_wait_wake(opaque,-1,-1,timeout_ms,NULL);
}

static const gui_window_client_ops gui_window_default_ops={
	.call=gui_window_bus_call,
	.send=gui_window_bus_send,
	.read_property=gui_window_bus_read_property,
	.release=gui_window_bus_release,
	.listen=gui_window_bus_listen,
	.unlisten=gui_window_bus_unlisten,
	.map=gui_window_bus_map,
	.unmap=gui_window_bus_unmap,
	.wait=gui_window_bus_wait,
	.wait_wake=gui_window_bus_wait_wake,
};

static bool gui_window_ops_valid(const gui_window_client_ops*ops){
	return ops&&ops->call&&ops->send&&ops->listen&&ops->unlisten&&ops->map&&ops->unmap&&ops->wait;
}

/* What a transport must have to be taken: one that sleeps through the interrupt is refused. */
static int gui_window_ops_check(const gui_window_client_ops*ops){
	if(!gui_window_ops_valid(ops)){errno=EINVAL;return -1;}
	if(!ops->wait_wake){errno=ENOTSUP;return -1;}
	return 0;
}

/* ------------------------------------------------------- answers */

int gui_window_args_view(ipcbus_writer*args,ipcbus_view*view){
	/* A test's transport reads one call at a time. */
	static ipcbus_fdset fds;
	const void*data;
	size_t length;
	int r;
	if(!args||!view){errno=EINVAL;return -1;}
	if((r=ipcbus_writer_finish(args,&data,&length))!=0){errno=r;return -1;}
	fds=(ipcbus_fdset){.fds=args->fds,.count=args->nfds};
	*view=ipcbus_view_root(data,length,&fds);
	return 0;
}

ipcbus_writer*gui_window_answer_begin(gui_window_answer*answer){
	if(!answer||answer->written||!(answer->writer=malloc(sizeof(*answer->writer))))return NULL;
	ipcbus_writer_init(answer->writer,NULL,0);
	ipcbus_write_map_begin(answer->writer);
	answer->written=true;
	return answer->writer;
}

int gui_window_answer_finish(gui_window_answer*answer){
	const void*data;
	size_t length;
	int r;
	if(!answer||!answer->written){errno=EINVAL;return -1;}
	ipcbus_write_map_end(answer->writer);
	if((r=ipcbus_writer_finish(answer->writer,&data,&length))!=0){errno=r;return -1;}
	answer->fds=(ipcbus_fdset){.fds=answer->writer->fds,.count=answer->writer->nfds};
	answer->value=ipcbus_view_root(data,length,&answer->fds);
	return 0;
}

void gui_window_answer_release(gui_window_client*client,gui_window_answer*answer){
	if(answer->written){
		/* What the answer shared and nobody took goes with it, as a message's would. */
		for(uint32_t index=0;index<answer->fds.count;index++)
			if(!(answer->fds.taken&(UINT32_C(1)<<index)))(void)close(answer->fds.fds[index]);
		ipcbus_writer_fini(answer->writer);
		free(answer->writer);
		answer->writer=NULL;
	}else if(answer->held&&client->ops->release)client->ops->release(client->opaque,answer);
	answer->written=answer->held=false;
	answer->value=(ipcbus_view){0};
}

static bool gui_window_get_uint(ipcbus_view map,const char*key,uint64_t maximum,uint64_t*value){
	int64_t number;
	if(!ipcbus_view_int(ipcbus_view_get(map,key),&number)||number<0||(uint64_t)number>maximum)return false;
	*value=(uint64_t)number;
	return true;
}

static bool gui_window_get_u32(ipcbus_view map,const char*key,uint32_t*value){
	uint64_t number;
	if(!gui_window_get_uint(map,key,UINT32_MAX,&number))return false;
	*value=(uint32_t)number;
	return true;
}

static bool gui_window_get_s32(ipcbus_view map,const char*key,int32_t*value){
	int64_t number;
	if(!ipcbus_view_int(ipcbus_view_get(map,key),&number)||number<INT32_MIN||number>INT32_MAX)return false;
	*value=(int32_t)number;
	return true;
}

static bool gui_window_get_int(ipcbus_view map,const char*key,int64_t*value){
	return ipcbus_view_int(ipcbus_view_get(map,key),value);
}

static bool gui_window_get_bool(ipcbus_view map,const char*key,bool*value){
	return ipcbus_view_bool(ipcbus_view_get(map,key),value);
}

static bool gui_window_get_string(ipcbus_view map,const char*key,char*value,size_t capacity){
	size_t length;
	const char*text=ipcbus_view_string(ipcbus_view_get(map,key),&length);
	if(!text||length>=capacity)return false;
	memcpy(value,text,length+1);
	return true;
}

static bool gui_window_parse_ui_probe(ipcbus_view value,void*result){
	gui_window_ui_probe*probe=result;
	return gui_window_get_uint(value,"attachment",UINT64_MAX,&probe->attachment)&&
		gui_window_get_uint(value,"revision",UINT64_MAX,&probe->revision)&&
		gui_window_get_uint(value,"serial",UINT64_MAX,&probe->serial)&&
		gui_window_get_uint(value,"dueNs",UINT64_MAX,&probe->due_ns)&&
		gui_window_get_u32(value,"state",&probe->state);
}

/* ---------------------------------------------------------- calls */

/* Starts a call's arguments: a MAP naming the client, the rest to follow. */
static void gui_window_args(gui_window_client*client,ipcbus_writer*args){
	ipcbus_writer_init(args,NULL,0);
	ipcbus_write_map_begin(args);
	if(client&&client->id){
		ipcbus_write_key(args,"client");
		ipcbus_write_int(args,client->id);
	}
}

static void gui_window_arg_int(ipcbus_writer*args,const char*key,int64_t value){
	ipcbus_write_key(args,key);
	ipcbus_write_int(args,value);
}

static void gui_window_arg_bool(ipcbus_writer*args,const char*key,bool value){
	ipcbus_write_key(args,key);
	ipcbus_write_bool(args,value);
}

/*
 * Calls method with the arguments begun with gui_window_args, which it
 * frees: 0, or -1 and errno. With answer, what came back, a failure's too,
 * is kept there until gui_window_answer_release.
 */
int gui_window_client_call_writer(
	gui_window_client*client,const char*method,ipcbus_writer*args,gui_window_answer*answer
){
	gui_window_answer none;
	gui_window_answer*target=answer?answer:&none;
	int r,saved;
	target->value=(ipcbus_view){0};
	target->writer=NULL;
	target->written=target->held=false;
	target->result=(ipcbus_result){0};
	ipcbus_write_map_end(args);
	if(args->error){
		errno=args->error;
		ipcbus_writer_fini(args);
		return -1;
	}
	r=client->ops->call(client->opaque,client->path,method,args,target);
	saved=errno;
	ipcbus_writer_fini(args);
	if(!answer)gui_window_answer_release(client,&none);
	errno=saved;
	return r;
}

static int gui_window_call(
	gui_window_client*client,const char*method,ipcbus_writer*args,gui_window_answer*answer
){
	return gui_window_client_call_writer(client,method,args,answer);
}

static int gui_window_call_open(
	gui_window_client*client,const char*method,ipcbus_writer*args,gui_window_answer*answer
){
	if(!gui_window_client_is_open(client)){
		ipcbus_writer_fini(args);
		errno=EBADF;
		return -1;
	}
	return gui_window_client_call_writer(client,method,args,answer);
}

/* A call that only says whether it worked. */
static int gui_window_call_plain(gui_window_client*client,const char*method,ipcbus_writer*args){
	return gui_window_call_open(client,method,args,NULL);
}

int gui_window_client_ui_probe(gui_window_client*client,gui_window_ui_probe*probe){
	gui_window_ui_probe parsed={0};
	ipcbus_writer args;
	gui_window_answer answer;
	if(!client||!probe){errno=EINVAL;return -1;}
	if(!gui_window_client_is_open(client)){errno=EBADF;return -1;}
	if(client->ops==&gui_window_default_ops){
		gui_window_args(client,&args);
		if(gui_window_call_open(client,"UiProbe",&args,&answer)<0)return -1;
		if(!gui_window_parse_ui_probe(answer.value,&parsed)){
			gui_window_answer_release(client,&answer);errno=EPROTO;return -1;
		}
		gui_window_answer_release(client,&answer);
	}else{
		gui_window_args(client,&args);
		if(gui_window_call_open(client,"UiProbe",&args,&answer)<0)return -1;
		if(!gui_window_parse_ui_probe(answer.value,&parsed)){
			gui_window_answer_release(client,&answer);errno=EPROTO;return -1;
		}
		gui_window_answer_release(client,&answer);
	}
	client->ui_probe=parsed,client->ui_probe_valid=true,client->ui_probe_changed=false;
	*probe=parsed;
	return 0;
}

int gui_window_client_ui_checkpoint(
	gui_window_client*client,uint64_t attachment,uint64_t serial,uint64_t*revision
){
	ipcbus_writer args;
	gui_window_answer answer;
	uint64_t value;
	if(!client){errno=EINVAL;return -1;}
	gui_window_args(client,&args);
	gui_window_arg_int(&args,"attachment",(int64_t)attachment);
	gui_window_arg_int(&args,"serial",(int64_t)serial);
	if(gui_window_call_open(client,"UiCheckpoint",&args,&answer)<0)return -1;
	if(!gui_window_get_uint(answer.value,"revision",UINT64_MAX,&value)){
		gui_window_answer_release(client,&answer);
		errno=EPROTO;
		return -1;
	}
	gui_window_answer_release(client,&answer);
	client->ui_probe.revision=value,client->ui_probe.state=WINDOW_UI_PROBE_ACKED;
	client->ui_probe.due_ns=0,client->ui_probe_valid=true;
	if(revision)*revision=value;
	return 0;
}

/* A call whose answer's MAP is read by parse; EPROTO when it does not read. */
static int gui_window_call_parse(
	gui_window_client*client,const char*method,ipcbus_writer*args,
	bool(*parse)(ipcbus_view value,void*result),void*result
){
	gui_window_answer answer;
	int r;
	if((r=gui_window_call_open(client,method,args,&answer))==0&&!parse(answer.value,result)){
		errno=EPROTO;
		r=-1;
	}
	gui_window_answer_release(client,&answer);
	return r;
}

/* ---------------------------------------------------------- events */

void gui_window_client_deliver(
	gui_window_client*client,const struct window_event*events,size_t count
){
	if(!client||!events)return;
	gui_window_activity_lock(client);
	if(!client->events){gui_window_activity_unlock(client);return;}
	for(size_t index=0;index<count;index++){
		struct window_event event;
		unsigned tail;
		memcpy(&event,(const uint8_t*)events+index*sizeof(event),sizeof(event));
		if(event.flags&WINDOW_EVENT_FRAME_LOST)client->frame_lost=true;
		/* DESTROYED is terminal: late or forged lifecycle events never enter the queue. */
		if(event.type==WINDOW_EVENT_ACTIVITY&&client->activity==WINDOW_ACTIVITY_DESTROYED)continue;
		if(client->event_count==GUI_WINDOW_EVENT_QUEUE){
			const struct window_event*dropped=&client->events[client->event_head];
			if(dropped->type==WINDOW_EVENT_ACTIVITY)client->activity_lost=true;
			if(dropped->type==WINDOW_EVENT_FRAME_OPPORTUNITY&&
				(!client->frame_pending||(dropped->frame==client->frame_clock_generation&&
				dropped->cookie==client->frame_request_cookie)||
				((dropped->flags&WINDOW_EVENT_FRAME_CLOCK_CHANGED)&&
				dropped->frame>client->frame_clock_generation)))client->frame_lost=true;
			client->event_head=(client->event_head+1U)%GUI_WINDOW_EVENT_QUEUE;
			client->event_count--;
			client->event_overflow=true;
		}
		/* The first event kept after a loss says so, for the client to resynchronize. */
		if(client->event_overflow&&event.type!=WINDOW_EVENT_ACTIVITY){
			event.flags|=WINDOW_EVENT_OVERFLOW;
			client->event_overflow=false;
		}
		tail=(client->event_head+client->event_count)%GUI_WINDOW_EVENT_QUEUE;
		client->events[tail]=event;
		client->event_count++;
	}
	gui_window_activity_unlock(client);
}

static struct window_event gui_window_lost_event(const gui_window_client*client){
	return (struct window_event){
		.version=WINDOW_ABI_VERSION,
		.type=WINDOW_EVENT_CONFIGURE,
		.flags=WINDOW_EVENT_OVERFLOW|WINDOW_EVENT_CONFIGURE_BUFFER_CHANGED,
		.window_id=client->info_valid?client->info.id:WINDOW_UAPI_ID_AUTO,
	};
}

void gui_window_client_deliver_lost(gui_window_client*client){
	struct window_event event;
	if(!client)return;
	gui_window_activity_lock(client);
	client->display_endpoint_id=0,client->display_endpoint_valid=false;
	if(client->activity&&client->activity!=WINDOW_ACTIVITY_DESTROYED)client->activity_lost=true;
	gui_window_client_eink_retire_state(client);
	event=gui_window_lost_event(client);
	event.flags|=WINDOW_EVENT_FRAME_LOST;
	gui_window_client_deliver(client,&event,1);
	client->ui_probe_changed=true;
	gui_window_activity_unlock(client);
}

bool gui_window_client_has_events(const gui_window_client*client){
	bool result;
	if(!client)return false;
	gui_window_activity_lock((gui_window_client*)client);
	result=!client->activity_pending&&(client->event_count||client->event_overflow||
		client->activity_lost||client->activity_replay||client->hangup);
	gui_window_activity_unlock((gui_window_client*)client);
	return result;
}

int gui_window_client_poll_fd(const gui_window_client*client){
	if(!client||client->ops!=&gui_window_default_ops)return -1;
	return gui_bus_current();
}

/* ------------------------------------------------------ the client */

static void gui_window_activity_clear_replay(gui_window_client*client){
	free(client->activity_replay);
	client->activity_replay=NULL;
	client->activity_replay_start=0,client->activity_replay_next=0;
	client->activity_replay_end=0,client->activity_replay_count=0;
	client->activity_replay_generation=0;
}

static uint64_t gui_window_activity_next_generation(gui_window_client*client){
	if(++client->activity_generation==0)++client->activity_generation;
	return client->activity_generation;
}

static uint64_t gui_window_activity_next_token(gui_window_client*client){
	if(++client->activity_event_token==0)++client->activity_event_token;
	return client->activity_event_token;
}

static void gui_window_activity_reset(gui_window_client*client){
	gui_window_activity_clear_replay(client);
	client->activity_generation=gui_window_activity_next_generation(client);
	client->activity_watch=-1,client->activity_revision=0;
	client->activity_window=0,client->activity=0;
	client->activity_lost=false,client->activity_pending=false,client->activity_reset=false;
	client->activity_pending_generation=0,client->activity_pending_token=0;
	client->activity_pending_replay=false;
}

static void gui_window_client_reset_state(gui_window_client*client){
	client->path[0]=0,client->id=0;
	gui_window_activity_reset(client);
	client->frame_pending=false;
	client->frame_lost=false;
	client->frame_clock_generation=0;
	client->frame_request_cookie=0;
	client->display_endpoint_id=0,client->display_endpoint_valid=false;
	client->listening=false;
	client->caps_valid=false,client->created=false,client->info_valid=false;
	client->manager_claimed=false;
	client->accessibility_claimed=false;
	client->mapping_stale=false;
	client->hangup=false;
	client->caps=(gui_window_caps){0};
	client->info=(gui_window_info){0};
	client->mapped_info=(gui_window_info){0};
	client->buffer=(ipcbus_shm_ref){.fd=-1};
	client->mapped=(ipcbus_shm_ref){.fd=-1};
	client->mapping=NULL,client->mapping_size=0;
	client->scratch=(ipcbus_shm_ref){.fd=-1};
	client->scratch_mapping=NULL;
	client->events=NULL;
	client->event_head=client->event_count=0;
	client->event_overflow=false;
	client->ui_probe_changed=false;
	client->ui_event_lost=false;
	client->ui_probe=(gui_window_ui_probe){0};
	client->ui_probe_valid=false;
	client->probe_subscription=-1;
	client->listen_next=NULL;
	client->eink_output=NULL;
	client->eink_damage=(gui_rect){0};
	client->eink_damage_valid=false;
	client->eink_damage_full=false;
}

static void gui_window_client_eink_clear_damage(gui_window_client*client){
	client->eink_damage=(gui_rect){0};
	client->eink_damage_valid=false;
	client->eink_damage_full=false;
}

static void gui_window_client_eink_retire_state(gui_window_client*client){
	if(!client||!client->eink_output||!client->eink_output->enabled)return;
	/* A window can disappear while the output history remains in force. */
	gui_window_client_eink_cancel_state(client);
}

static void gui_window_client_eink_cancel_state(gui_window_client*client){
	ipcbus_writer args;
	if(!client||!client->eink_output||!client->eink_output->enabled)return;
	if(client->eink_output->state.pending&&client->eink_output->pending_owner&&
		client->eink_output->pending_owner!=client)return;
	if(client->eink_output->state.pending&&client->id){
		gui_window_args(client,&args);
		gui_window_arg_int(&args,"cookie",
			(int64_t)client->eink_output->state.pending_cookie);
		(void)gui_window_call(client,"CancelPresent",&args,NULL);
	}
	(void)gui_eink_cancel(&client->eink_output->policy,&client->eink_output->state);
	client->eink_output->pending_owner=NULL;
	gui_window_client_eink_clear_damage(client);
}

static int gui_window_client_eink_reconfigure(gui_window_client*client){
	if(!client->eink_output||!client->eink_output->enabled)return 0;
	/* A resize retires only the in-flight request; output ghosting history stays. */
	gui_window_client_eink_cancel_state(client);
	gui_window_client_eink_clear_damage(client);
	return 0;
}

static int gui_window_client_eink_merge_damage(
	gui_window_client*client,const gui_rect*rect
){
	uint64_t right,bottom,old_right,old_bottom;
	if(!client->eink_output||!client->eink_output->enabled)return 0;
	if(client->eink_output->state.pending){
		errno=EBUSY;
		return -1;
	}
	if(gui_eink_merge(&client->eink_output->policy,&client->eink_output->state)<0)return -1;
	if(!rect){
		client->eink_damage=(gui_rect){
			0,0,client->eink_output->policy.width,client->eink_output->policy.height
		};
		client->eink_damage_valid=true;
		client->eink_damage_full=true;
		return 0;
	}
	if(!client->eink_damage_valid){
		client->eink_damage=*rect;
		client->eink_damage_valid=true;
		return 0;
	}
	if(client->eink_damage_full)return 0;
	right=(uint64_t)rect->x+rect->width;
	bottom=(uint64_t)rect->y+rect->height;
	old_right=(uint64_t)client->eink_damage.x+client->eink_damage.width;
	old_bottom=(uint64_t)client->eink_damage.y+client->eink_damage.height;
	if(rect->x<client->eink_damage.x)client->eink_damage.x=rect->x;
	if(rect->y<client->eink_damage.y)client->eink_damage.y=rect->y;
	if(right>old_right)old_right=right;
	if(bottom>old_bottom)old_bottom=bottom;
	client->eink_damage.width=(uint32_t)(old_right-client->eink_damage.x);
	client->eink_damage.height=(uint32_t)(old_bottom-client->eink_damage.y);
	return 0;
}

void gui_window_client_init(gui_window_client*client){
	pthread_mutexattr_t attr;
	int r;
	bool attr_ready=false;
	if(!client)return;
	*client=(gui_window_client){.ops=&gui_window_default_ops};
	r=pthread_mutexattr_init(&attr);
	attr_ready=!r;
	if(!r)r=pthread_mutexattr_settype(&attr,PTHREAD_MUTEX_RECURSIVE);
	if(!r)r=pthread_mutex_init(&client->activity_lock,&attr);
	if(!r)client->activity_lock_ready=true;
	if(attr_ready)pthread_mutexattr_destroy(&attr);
	gui_window_client_reset_state(client);
}

int gui_window_client_set_ops(
	gui_window_client*client,const gui_window_client_ops*ops,void*opaque
){
	if(!client){errno=EINVAL;return -1;}
	if(gui_window_ops_check(ops)<0)return -1;
	gui_window_activity_lock(client);
	if(client->id||client->mapping){gui_window_activity_unlock(client);errno=EBUSY;return -1;}
	client->ops=ops,client->opaque=opaque;
	gui_window_client_reset_state(client);
	gui_window_activity_unlock(client);
	return 0;
}

bool gui_window_client_is_open(const gui_window_client*client){
	return client&&gui_window_ops_valid(client->ops)&&client->id;
}

int gui_window_client_resolve_display_endpoint(
	gui_window_client*client,uint64_t*endpoint_id
){
	gui_window_answer answer={0};
	int64_t value;
	if(!client||!endpoint_id){errno=EINVAL;return -1;}
	if(!gui_window_client_is_open(client)){errno=EBADF;return -1;}
	client->display_endpoint_id=0,client->display_endpoint_valid=false;
	if(!client->ops->read_property){errno=ENOTSUP;return -1;}
	if(client->ops->read_property(
		client->opaque,client->path,"DisplayEndpointId",&answer
	)<0){
		gui_window_answer_release(client,&answer);
		return -1;
	}
	if(!ipcbus_view_int(answer.value,&value)||value<=0){
		gui_window_answer_release(client,&answer);
		errno=EPROTO;
		return -1;
	}
	client->display_endpoint_id=(uint64_t)value;
	client->display_endpoint_valid=true;
	*endpoint_id=client->display_endpoint_id;
	gui_window_answer_release(client,&answer);
	return 0;
}

static int gui_window_client_require_window(gui_window_client*client){
	if(!gui_window_client_is_open(client)){errno=EBADF;return -1;}
	if(!client->created){errno=ENODEV;return -1;}
	return 0;
}

int gui_window_output_path(unsigned output,char*path,size_t capacity){
	int length;
	if(!path||!capacity){errno=EINVAL;return -1;}
	if(output>WINDOW_OUTPUT_INDEX_MAX){errno=ERANGE;return -1;}
	length=snprintf(path,capacity,GUI_WINDOW_ROOT "/%u",output);
	if(length<0||(size_t)length>=capacity){errno=ENAMETOOLONG;return -1;}
	return 0;
}

static bool gui_window_array_u32(ipcbus_view array,size_t index,uint32_t*value){
	int64_t number;
	if(!ipcbus_view_int(ipcbus_view_at(array,index),&number)||
		number<0||number>UINT32_MAX)return false;
	*value=(uint32_t)number;
	return true;
}

static bool gui_window_parse_safe_area(ipcbus_view value,gui_safe_area*area){
	ipcbus_view clip=ipcbus_view_get(value,"clip");
	ipcbus_view cutouts=ipcbus_view_get(value,"cutoutRects");
	ipcbus_view corners=ipcbus_view_get(value,"cornerRadii");
	size_t count;
	gui_safe_area_clear(area);
	if(ipcbus_view_is_null(clip))area->clip.kind=GUI_CLIP_UNKNOWN;
	else if(ipcbus_view_type(clip)!=IPCBUS_TYPE_MAP)return false;
	else{
		char kind[8];
		ipcbus_view geometry;
		if(!gui_window_get_string(clip,"kind",kind,sizeof(kind)))return false;
		if(!strcmp(kind,"rect")){
			geometry=ipcbus_view_get(clip,"rect");
			if(ipcbus_view_type(geometry)!=IPCBUS_TYPE_MAP||
				!gui_window_get_u32(geometry,"x",&area->clip.x)||
				!gui_window_get_u32(geometry,"y",&area->clip.y)||
				!gui_window_get_u32(geometry,"width",&area->clip.width)||
				!gui_window_get_u32(geometry,"height",&area->clip.height)||
				!area->clip.width||!area->clip.height)return false;
			area->clip.kind=GUI_CLIP_RECT;
		}else if(!strcmp(kind,"circle")){
			geometry=ipcbus_view_get(clip,"center");
			if(ipcbus_view_type(geometry)!=IPCBUS_TYPE_MAP||
				!gui_window_get_u32(geometry,"x",&area->clip.cx)||
				!gui_window_get_u32(geometry,"y",&area->clip.cy)||
				!gui_window_get_u32(clip,"radius",&area->clip.radius)||
				!area->clip.radius)return false;
			area->clip.kind=GUI_CLIP_CIRCLE;
		}else return false;
	}
	if(ipcbus_view_type(cutouts)!=IPCBUS_TYPE_ARRAY||
		ipcbus_view_type(corners)!=IPCBUS_TYPE_ARRAY)return false;
	count=ipcbus_view_count(cutouts);
	if(count%4||count/4>GUI_SAFE_AREA_MAX_CUTOUTS||
		ipcbus_view_count(corners)!=GUI_SAFE_AREA_CORNER_COUNT)return false;
	area->cutout_count=(uint32_t)(count/4);
	for(size_t index=0;index<area->cutout_count;index++){
		gui_cutout*cutout=&area->cutouts[index];
		if(!gui_window_array_u32(cutouts,index*4,&cutout->x)||
			!gui_window_array_u32(cutouts,index*4+1,&cutout->y)||
			!gui_window_array_u32(cutouts,index*4+2,&cutout->width)||
			!gui_window_array_u32(cutouts,index*4+3,&cutout->height)||
			!cutout->width||!cutout->height)return false;
	}
	for(size_t index=0;index<GUI_SAFE_AREA_CORNER_COUNT;index++)
		if(!gui_window_array_u32(corners,index,&area->corner_radius[index]))return false;
	return true;
}

static bool gui_window_parse_caps(ipcbus_view value,void*result){
	gui_window_caps*caps=result;
	bool eink=false;
	bool valid=gui_window_get_u32(value,"features",&caps->features)&&
		gui_window_get_u32(value,"output",&caps->output_index)&&
		gui_window_get_u32(value,"formats",&caps->supported_formats)&&
		gui_window_get_u32(value,"format",&caps->preferred_format)&&
		gui_window_get_u32(value,"width",&caps->width)&&
		gui_window_get_u32(value,"height",&caps->height)&&
		(!ipcbus_view_get(value,"rotation").at||gui_window_get_u32(value,"rotation",&caps->rotation))&&
		gui_window_get_uint(value,"generation",UINT64_MAX,&caps->output_generation)&&
		gui_window_get_u32(value,"widthMm",&caps->width_mm)&&
		gui_window_get_u32(value,"heightMm",&caps->height_mm)&&
		gui_window_get_u32(value,"dpiX",&caps->dpi_x)&&
		gui_window_get_u32(value,"dpiY",&caps->dpi_y)&&
		(!ipcbus_view_get(value,"eink").at||
			ipcbus_view_bool(ipcbus_view_get(value,"eink"),&eink));
	if(!valid)return false;
	caps->eink=eink;
	if(!gui_window_get_u32(value,"formFactor",&caps->form_factor))
		caps->form_factor=WINDOW_FORM_FACTOR_UNKNOWN;
	if((caps->features&WINDOW_FEATURE_SAFE_AREA)&&
		!gui_window_parse_safe_area(value,&caps->safe_area))return false;
	return (!ipcbus_view_get(value,"refreshHz").at||
		gui_window_get_u32(value,"refreshHz",&caps->refresh_hz))&&
		(!ipcbus_view_get(value,"updateMs").at||gui_window_get_u32(value,"updateMs",&caps->update_ms))&&
		(!ipcbus_view_get(value,"partialLimit").at||gui_window_get_u32(value,"partialLimit",&caps->partial_limit))&&
		(!ipcbus_view_get(value,"waveformModes").at||gui_window_get_u32(value,"waveformModes",&caps->waveform_modes))&&
		(!ipcbus_view_get(value,"temperatureSupported").at||
			gui_window_get_bool(value,"temperatureSupported",&caps->temperature_supported))&&
		(!ipcbus_view_get(value,"temperatureMillidegrees").at||
			gui_window_get_s32(value,"temperatureMillidegrees",&caps->temperature_millidegrees));
}

static int gui_window_client_read_output_policy(gui_window_client*client){
	ipcbus_result result={0};
	int bus;
	bool capable=false;
	uint32_t refresh=0,update=0,limit=0;
	if(!client||client->ops!=&gui_window_default_ops||!client->eink_output)return 0;
	if((bus=gui_bus())<0)return -1;
	/* Older display outputs have no E-ink policy property. */
	if(ipcbus_read_property(bus,client->path,"Capabilities",&result)<0)return 0;
	if(result.status<0){ipcbus_result_release(bus,&result);return 0;}
	if(!ipcbus_view_bool(ipcbus_view_get(result.value,"eink"),&capable)||
		!gui_window_get_u32(result.value,"refreshHz",&refresh)||
		!gui_window_get_u32(result.value,"updateMs",&update)||
		!gui_window_get_u32(result.value,"partialLimit",&limit)){
		ipcbus_result_release(bus,&result);return 0;
	}
	ipcbus_result_release(bus,&result);
	if(!client->eink_output->policy.width&&gui_eink_output_init(client->eink_output,client->caps.width,client->caps.height,capable)<0)return -1;
	client->eink_output->capable=capable;
	client->eink_output->policy.refresh_hz=refresh;
	client->eink_output->policy.update_ms=update;
	client->eink_output->policy.partial_limit=limit;
	return 0;
}

int gui_window_client_get_caps(gui_window_client*client,gui_window_caps*caps){
	gui_window_caps result={0};
	ipcbus_writer args;
	gui_window_args(client,&args);
	if(gui_window_call_parse(client,"Caps",&args,gui_window_parse_caps,&result)<0)return -1;
	client->caps=result,client->caps_valid=true;
	if(gui_window_client_read_output_policy(client)<0)return -1;
	if(client->eink_output&&!client->eink_output->policy.width){
		if(gui_eink_output_init(client->eink_output,result.width,result.height,result.eink)<0)return -1;
		client->eink_output->policy.refresh_hz=result.refresh_hz?:GUI_EINK_DEFAULT_REFRESH_HZ;
		client->eink_output->policy.update_ms=result.update_ms?:GUI_EINK_DEFAULT_UPDATE_MS;
		client->eink_output->policy.partial_limit=result.partial_limit?:GUI_EINK_DEFAULT_PARTIAL_LIMIT;
	}
	if(caps)*caps=result;
	return 0;
}

int gui_window_caps_dpi(const gui_window_caps*caps,uint32_t*dpi){
	if(!caps||!dpi){errno=EINVAL;return -1;}
	if(!(caps->features&WINDOW_FEATURE_PHYSICAL_SIZE)||!caps->dpi_x||!caps->dpi_y){errno=ENODATA;return -1;}
	/* One density for both axes: square pixels differ only by rounding. */
	*dpi=(caps->dpi_x+caps->dpi_y+1U)/2U;
	return 0;
}

int gui_window_caps_safe_area(const gui_window_caps*caps,gui_safe_area*area){
	if(!caps||!area){errno=EINVAL;return -1;}
	if(!(caps->features&WINDOW_FEATURE_SAFE_AREA)){errno=ENODATA;return -1;}
	*area=caps->safe_area;
	return 0;
}

/* A call on output N with no client of its own: for what its object answers anyone. */
static int gui_window_output_call(
	unsigned output,const char*method,ipcbus_writer*args,bool(*parse)(ipcbus_view value,void*result),void*result
){
	gui_window_client client;
	int r;
	gui_window_client_init(&client);
	if(gui_window_output_transport&&gui_window_client_set_ops(
		&client,gui_window_output_transport,gui_window_output_opaque
	)<0){
		ipcbus_writer_fini(args);
		return -1;
	}
	if(gui_window_output_path(output,client.path,sizeof(client.path))<0){
		ipcbus_writer_fini(args);
		return -1;
	}
	if(!parse)return gui_window_call(&client,method,args,NULL);
	{
		gui_window_answer answer;
		if((r=gui_window_call(&client,method,args,&answer))==0&&!parse(answer.value,result)){
			errno=EPROTO;
			r=-1;
		}
		gui_window_answer_release(&client,&answer);
	}
	return r;
}

int gui_window_output_set_transport(const gui_window_client_ops*ops,void*opaque){
	if(ops&&gui_window_ops_check(ops)<0)return -1;
	gui_window_output_transport=ops;
	gui_window_output_opaque=opaque;
	return 0;
}

int gui_window_output_caps(unsigned output,gui_window_caps*caps){
	ipcbus_writer args;
	if(!caps){errno=EINVAL;return -1;}
	*caps=(gui_window_caps){0};
	gui_window_args(NULL,&args);
	return gui_window_output_call(output,"Caps",&args,gui_window_parse_caps,caps);
}

static bool gui_window_parse_brightness(ipcbus_view value,void*result){
	uint32_t*levels=result;
	return gui_window_get_u32(value,"level",&levels[0])&&
		gui_window_get_u32(value,"maximum",&levels[1])&&levels[1]&&levels[0]<=levels[1];
}

int gui_window_output_panel_brightness(unsigned output,uint32_t*level,uint32_t*maximum){
	ipcbus_writer args;
	uint32_t levels[2]={0};
	if(!level||!maximum){errno=EINVAL;return -1;}
	gui_window_args(NULL,&args);
	if(gui_window_output_call(output,"PanelBrightness",&args,gui_window_parse_brightness,levels)<0)
		return -1;
	*level=levels[0],*maximum=levels[1];
	return 0;
}

int gui_window_output_set_panel_brightness(unsigned output,uint32_t level){
	ipcbus_writer args;
	gui_window_args(NULL,&args);
	ipcbus_write_key(&args,"level");
	ipcbus_write_int(&args,level);
	return gui_window_output_call(output,"PanelBrightness",&args,NULL,NULL);
}

int gui_window_output_set_panel_power(unsigned output,bool on){
	ipcbus_writer args;
	gui_window_args(NULL,&args);
	ipcbus_write_key(&args,"on");
	ipcbus_write_bool(&args,on);
	return gui_window_output_call(output,"PanelPower",&args,NULL,NULL);
}

int gui_window_output_dpi(unsigned output,uint32_t*dpi){
	gui_window_caps caps;
	if(!dpi){errno=EINVAL;return -1;}
	if(gui_window_output_caps(output,&caps)<0)return -1;
	return gui_window_caps_dpi(&caps,dpi);
}


static void gui_window_args_boot_logo(ipcbus_writer*args,uint32_t flags,int64_t x,int64_t y,uint32_t size){
	if(flags&WINDOW_BOOT_LOGO_REVEAL)gui_window_arg_bool(args,"reveal",true);
	if(flags&WINDOW_BOOT_LOGO_EXIT){
		gui_window_arg_bool(args,"exit",true);
		gui_window_arg_int(args,"x",x);
		gui_window_arg_int(args,"y",y);
		gui_window_arg_int(args,"size",size);
	}
	if(flags&WINDOW_BOOT_LOGO_DONE)gui_window_arg_bool(args,"done",true);
}

int gui_window_output_boot_logo(unsigned output,uint32_t flags,int64_t x,int64_t y,uint32_t size){
	ipcbus_writer args;
	if(flags&~(WINDOW_BOOT_LOGO_EXIT|WINDOW_BOOT_LOGO_DONE|WINDOW_BOOT_LOGO_REVEAL)){errno=EINVAL;return -1;}
	gui_window_args(NULL,&args);
	gui_window_args_boot_logo(&args,flags,x,y,size);
	return gui_window_output_call(output,"BootLogo",&args,NULL,NULL);
}

int gui_window_client_boot_logo(
	gui_window_client*client,uint32_t flags,int64_t x,int64_t y,uint32_t size
){
	ipcbus_writer args;
	if(flags&~(WINDOW_BOOT_LOGO_EXIT|WINDOW_BOOT_LOGO_DONE|WINDOW_BOOT_LOGO_REVEAL)){errno=EINVAL;return -1;}
	gui_window_args(client,&args);
	gui_window_args_boot_logo(&args,flags,x,y,size);
	return gui_window_call_plain(client,"BootLogo",&args);
}

static bool gui_window_parse_open(ipcbus_view value,void*result){
	return gui_window_get_u32(value,"client",result)&&*(uint32_t*)result;
}

/* Gives back what the client keeps open, the output's side aside. */
static void gui_window_client_drop(gui_window_client*client){
	if(client->activity_watch>=0)(void)ipcbus_close(client->activity_watch);
	gui_window_client_eink_retire_state(client);
	if(client->buffer.fd>=0)(void)close(client->buffer.fd);
	if(client->scratch_mapping)(void)munmap(client->scratch_mapping,(size_t)client->scratch.size);
	if(client->scratch.fd>=0)(void)close(client->scratch.fd);
	if(client->probe_subscription>=0&&client->ops==&gui_window_default_ops)
		(void)ipcbus_close(client->probe_subscription);
	if(client->listening)client->ops->unlisten(client->opaque,client);
	free(client->events);
	gui_window_client_reset_state(client);
}

int gui_window_client_open_path(gui_window_client*client,const char*path){
	gui_window_answer answer;
	ipcbus_writer args;
	uint32_t id=0;
	int saved;
	if(!client||!path||!path[0]){errno=EINVAL;return -1;}
	if(gui_window_ops_check(client->ops)<0)return -1;
	gui_window_activity_lock(client);
	if(client->id){gui_window_activity_unlock(client);errno=EBUSY;return -1;}
	if(strlen(path)>=sizeof(client->path)){gui_window_activity_unlock(client);errno=ENAMETOOLONG;return -1;}
	gui_window_client_reset_state(client);
	strlcpy(client->path,path,sizeof(client->path));
	if(!(client->events=calloc(GUI_WINDOW_EVENT_QUEUE,sizeof(*client->events))))goto fail;
	/* Heard before the client exists, so that none of its events comes too early. */
	if(client->ops->listen(client->opaque,client)<0)goto fail;
	client->listening=true;
	gui_window_args(NULL,&args);
	if(gui_window_call(client,"Open",&args,&answer)<0){
		gui_window_answer_release(client,&answer);
		goto fail;
	}
	if(!gui_window_parse_open(answer.value,&id)){
		gui_window_answer_release(client,&answer);
		errno=EPROTO;
		goto fail;
	}
	gui_window_answer_release(client,&answer);
	client->id=id;
	if(gui_window_client_watch_probe(client)==0&&gui_window_client_get_caps(client,NULL)==0){
		gui_window_activity_unlock(client);
		return 0;
	}
	saved=errno;
	(void)gui_window_client_close(client);
	gui_window_activity_unlock(client);
	errno=saved;
	return -1;
fail:
	saved=errno;
	gui_window_client_drop(client);
	gui_window_activity_unlock(client);
	errno=saved;
	return -1;
}

int gui_window_client_open(gui_window_client*client,unsigned output){
	char path[GUI_WINDOW_PATH_MAX];
	if(gui_window_output_path(output,path,sizeof(path))<0)return -1;
	return gui_window_client_open_path(client,path);
}

int gui_window_client_unmap(gui_window_client*client){
	if(!client||!gui_window_ops_valid(client->ops)){errno=EINVAL;return -1;}
	if(!client->mapping)return 0;
	if(client->ops->unmap(client->opaque,&client->mapped,client->mapping)<0)return -1;
	client->mapping=NULL,client->mapping_size=0;
	client->mapped=(ipcbus_shm_ref){.fd=-1};
	client->mapped_info=(gui_window_info){0};
	client->mapping_stale=false;
	return 0;
}

/* The buffer last shared is no longer the window's: the next map asks for the current one. */
static void gui_window_client_forget_buffer(gui_window_client*client){
	if(client->buffer.fd>=0)(void)close(client->buffer.fd);
	client->buffer=(ipcbus_shm_ref){.fd=-1};
}

/* Keeps the buffer an answer shared: the window's pixels from now on. */
static int gui_window_client_take_buffer(gui_window_client*client,ipcbus_view value){
	ipcbus_shm_ref ref;
	if(ipcbus_view_take_shm(ipcbus_view_get(value,"pixels"),&ref)<0){errno=EPROTO;return -1;}
	if(!ref.writable||!ref.size||ref.size>SIZE_MAX){
		(void)close(ref.fd);
		errno=EPROTO;
		return -1;
	}
	gui_window_client_forget_buffer(client);
	client->buffer=ref;
	return 0;
}

int gui_window_client_close(gui_window_client*client){
	int saved=0;
	if(!client||!gui_window_ops_valid(client->ops)){errno=EINVAL;return -1;}
	gui_window_activity_lock(client);
	if(client->mapping&&gui_window_client_unmap(client)<0)saved=errno;
	if(client->id){
		ipcbus_writer args;
		gui_window_args(client,&args);
		/* The output closes it on its own once the process has gone; gone already, nothing is left to do. */
		if(gui_window_call(client,"Close",&args,NULL)<0&&errno!=ENOENT&&!client->hangup&&!saved)saved=errno;
	}
	gui_window_client_drop(client);
	gui_window_activity_unlock(client);
	if(saved){errno=saved;return -1;}
	return 0;
}

static bool gui_window_parse_info(ipcbus_view value,void*result){
	gui_window_info*info=result;
	(void)gui_window_get_uint(value,"birth",INT64_MAX,&info->birth);
	bool visible,no_input,no_keyboard_focus;
	uint64_t schema;
	uint64_t capabilities;
	char mode[16];
	ipcbus_view navigation=ipcbus_view_get(value,"Navigation");
	ipcbus_view exclusions=ipcbus_view_get(value,"GestureExclusion");
	bool secure_input=false;
	ipcbus_view secure_view;
	info->focused=false;
	ipcbus_view focused=ipcbus_view_get(value,"focused");
	if(focused.at&&!ipcbus_view_bool(focused,&info->focused))return false;
	secure_view=ipcbus_view_get(value,"secureInput");
	if(secure_view.at&&!ipcbus_view_bool(secure_view,&secure_input))return false;
	if(!gui_window_get_u32(value,"id",&info->id)||
		!gui_window_get_u32(value,"desktop",&info->desktop_id)||
		!gui_window_get_int(value,"x",&info->x)||
		!gui_window_get_int(value,"y",&info->y)||
		!gui_window_get_u32(value,"width",&info->width)||
		!gui_window_get_u32(value,"height",&info->height)||
		!gui_window_get_u32(value,"frameWidth",&info->frame_width)||
		!gui_window_get_u32(value,"frameHeight",&info->frame_height)||
		!gui_window_get_u32(value,"border",&info->border_width)||
		!gui_window_get_u32(value,"format",&info->format)||
		!gui_window_get_u32(value,"borderArgb",&info->border_argb)||
		!gui_window_get_u32(value,"opacity",&info->opacity)||
		!gui_window_get_s32(value,"z",&info->z)||
		!gui_window_get_uint(value,"stride",UINT64_MAX,&info->stride)||
		!gui_window_get_uint(value,"size",UINT64_MAX,&info->buffer_size)||
		!gui_window_get_uint(value,"mapSize",UINT64_MAX,&info->map_size)||
		!gui_window_get_uint(value,"generation",UINT64_MAX,&info->generation)||
		!gui_window_get_uint(value,"capabilities",UINT32_MAX,&capabilities)||
		!gui_window_get_uint(value,"frame",UINT64_MAX,&info->frame)||
		!gui_window_get_bool(value,"visible",&visible)||
		!gui_window_get_bool(value,"noInput",&no_input)||
		!gui_window_get_bool(value,"noKeyboardFocus",&no_keyboard_focus)||
		!gui_window_get_uint(navigation,"schema",UINT32_MAX,&schema)||schema!=1||
		!gui_window_get_uint(navigation,"epoch",UINT64_MAX,&info->navigation_epoch)||
		!gui_window_get_uint(navigation,"revision",UINT64_MAX,&info->navigation_revision)||
		!gui_window_get_string(navigation,"mode",mode,sizeof(mode))||
		!gui_window_get_bool(navigation,"immersive",&info->navigation_immersive)||
		!gui_window_get_bool(navigation,"handleVisible",&info->navigation_handle_visible)||
		!gui_window_get_bool(navigation,"backHandler",&info->navigation_back_handler)||
		!gui_window_get_uint(exclusions,"schema",UINT32_MAX,&schema)||schema!=1||
		!gui_window_get_uint(exclusions,"epoch",UINT64_MAX,&info->gesture_exclusion_epoch)||
		!gui_window_get_uint(exclusions,"revision",UINT64_MAX,&info->gesture_exclusion_revision))return false;
	if(!strcmp(mode,"buttons"))info->navigation_mode=WINDOW_NAVIGATION_MODE_BUTTONS;
	else if(!strcmp(mode,"gestures"))info->navigation_mode=WINDOW_NAVIGATION_MODE_GESTURES;
	else return false;
	info->capabilities=(uint32_t)capabilities;
	info->flags=(visible?WINDOW_CREATE_VISIBLE:0)|(no_input?WINDOW_CREATE_NO_INPUT:0)|
		(no_keyboard_focus?WINDOW_CREATE_NO_KEYBOARD_FOCUS:0)|
		(secure_input?WINDOW_CREATE_SECURE_INPUT:0);
	return true;
}

int gui_window_client_get_info(gui_window_client*client,gui_window_info*info){
	gui_window_info result={0};
	ipcbus_writer args;
	if(gui_window_client_require_window(client)<0)return -1;
	gui_window_args(client,&args);
	if(gui_window_call_parse(client,"Info",&args,gui_window_parse_info,&result)<0)return -1;
	client->info=result,client->info_valid=true;
	if(info)*info=result;
	return 0;
}

int gui_window_client_configuration_path(
	gui_window_client*client,char*path,size_t capacity
){
	const char*prefix=GUI_WINDOW_ROOT "/";
	const char*text;
	char*end;
	unsigned long output;
	int length;
	if(!client||!path||!capacity||!client->path[0]||
		strncmp(client->path,prefix,strlen(prefix))){errno=EINVAL;return -1;}
	text=client->path+strlen(prefix);
	errno=0;
	output=strtoul(text,&end,10);
	if(errno||end==text||*end||output>WINDOW_OUTPUT_INDEX_MAX||
		!client->id||!client->created||!client->info.id){errno=EINVAL;return -1;}
	length=snprintf(path,capacity,"/desktop/wm/%lu/windows/%u",output,client->info.id);
	if(length<0||(size_t)length>=capacity){errno=ENAMETOOLONG;return -1;}
	return 0;
}

int gui_window_client_get_configuration(
	gui_window_client*client,gui_window_configuration*configuration
){
	char path[IPCBUS_PATH_MAX];
	int bus;
	if(!client||!configuration||!gui_window_client_is_open(client)){errno=EBADF;return -1;}
	if(gui_window_client_configuration_path(client,path,sizeof(path))<0)return -1;
	if((bus=gui_bus())<0)return -1;
	return gui_window_configuration_read(bus,path,configuration);
}

int gui_window_client_watch_configuration(
	gui_window_client*client,ipcbus_event_cb callback,void*userdata
){
	char path[IPCBUS_PATH_MAX];
	int bus;
	if(!client||!callback||!gui_window_client_is_open(client)){errno=EBADF;return -1;}
	if(gui_window_client_configuration_path(client,path,sizeof(path))<0)return -1;
	if((bus=gui_bus())<0)return -1;
	return gui_window_configuration_watch(bus,path,callback,userdata);
}

static bool gui_window_format_supported(
	const gui_window_client*client,uint32_t format
){
	if(!format||format>=32)return false;
	if(!client->caps_valid)return true;
	return (client->caps.supported_formats&WINDOW_FORMAT_BIT(format))!=0;
}

static void gui_window_activity_path(const gui_window_client*client,char path[GUI_WINDOW_PATH_MAX+24U]){
	snprintf(path,GUI_WINDOW_PATH_MAX+24U,WINDOW_ACTIVITY_PATH,client->path,client->id);
}

static bool gui_window_activity_value(ipcbus_view value,uint64_t*revision,uint32_t*state){
	return gui_window_get_uint(value,"revision",INT64_MAX,revision)&&*revision&&
		gui_window_get_u32(value,"state",state)&&*state>=WINDOW_ACTIVITY_CREATED&&*state<=WINDOW_ACTIVITY_DESTROYED;
}

static struct window_event gui_window_activity_event(const gui_window_client*client){
	return (struct window_event){
		.version=WINDOW_ABI_VERSION,.type=WINDOW_EVENT_ACTIVITY,.window_id=client->activity_window,
		.flags=WINDOW_EVENT_HAS_TARGET,.activity={.client=client->id},
	};
}

static void gui_window_activity_changed(int bus,int watch,const ipcbus_message*message,void*userdata){
	gui_window_client*client=userdata;
	struct window_event event;
	uint64_t revision;
	uint32_t state;
	(void)bus;
	gui_window_activity_lock(client);
	if(watch!=client->activity_watch||!client->activity||client->activity==WINDOW_ACTIVITY_DESTROYED)
		goto out;
	event=gui_window_activity_event(client);
	if(message->type==IPCBUS_MSG_CHANGED&&gui_window_activity_value(message->value,&revision,&state)){
		if(revision<=client->activity_revision||revision<=client->activity_replay_end)goto out;
		event.activity.revision=revision,event.activity.state=state;
		gui_window_client_deliver(client,&event,1);
	}else if(message->type==IPCBUS_MSG_LOST||message->type==IPCBUS_MSG_HANGUP){
		if(message->type==IPCBUS_MSG_HANGUP&&!client->activity_pending)
			gui_window_activity_clear_replay(client);
		client->activity_lost=true;
	}
out:
	gui_window_activity_unlock(client);
}

/* Replay the missing tail, or explicitly invalidate every local render resource. */
static int gui_window_activity_recover(gui_window_client*client,struct window_event*event){
	char path[GUI_WINDOW_PATH_MAX+24U];
	ipcbus_result reply={0};
	const uint8_t*history;
	size_t count=0;
	uint64_t revision=0,missing;
	enum window_activity_state from=client->activity_revision?client->activity:0;
	uint32_t state=WINDOW_ACTIVITY_DESTROYED;
	int bus=gui_bus_current(),r,out=0;
	if(client->hangup)goto reset;
	gui_window_activity_path(client,path);
	r=ipcbus_read_property(bus,path,WINDOW_ACTIVITY_PROPERTY,&reply)<0?-errno:reply.status;
	if(r==-ENOENT)goto reset;
	if(r<0)goto out;
	history=ipcbus_view_blob(ipcbus_view_get(reply.value,"history"),&count);
	if(!gui_window_activity_value(reply.value,&revision,&state)||!history||!count||
		count>WINDOW_ACTIVITY_HISTORY||count>revision||history[count-1]!=state){
		r=-EPROTO;
		goto out;
	}
	if(revision<=client->activity_revision)goto out;
	missing=revision-client->activity_revision;
	if(missing>count)goto reset;
	history+=count-(size_t)missing;
	for(size_t i=0;i<(size_t)missing;i++){
		if(!window_activity_can_transition(from,history[i])){r=-EPROTO;goto out;}
		from=history[i];
	}
	if(client->activity_replay){r=-EPROTO;goto out;}
	if(!(client->activity_replay=malloc((size_t)missing)))goto reset;
	memcpy(client->activity_replay,history,(size_t)missing);
	client->activity_generation=gui_window_activity_next_generation(client);
	client->activity_replay_generation=client->activity_generation;
	client->activity_replay_start=client->activity_revision+1;
	client->activity_replay_next=client->activity_replay_start;
	client->activity_replay_end=revision,client->activity_replay_count=(size_t)missing;
	goto out;
reset:
	gui_window_activity_clear_replay(client);
	client->activity_replay_generation=0;
	(void)gui_window_activity_next_generation(client);
	*event=gui_window_activity_event(client);
	event->flags|=WINDOW_EVENT_OVERFLOW;
	event->activity.revision=revision,event->activity.state=state;
	r=0,out=1;
out:
	ipcbus_result_release(bus,&reply);
	if(r<0){errno=-r;return -1;}
	return out;
}

int gui_window_client_create(
	gui_window_client*client,const gui_window_create_options*options,uint32_t*id
){
	gui_window_answer answer;
	ipcbus_writer args;
	uint32_t created=0;
	bool activity;
	int r;
	if(!options){errno=EINVAL;return -1;}
	if(!gui_window_client_is_open(client)){errno=EBADF;return -1;}
	gui_window_activity_lock(client);
	if(client->created){gui_window_activity_unlock(client);errno=EBUSY;return -1;}
	activity=(options->flags&WINDOW_CREATE_ACTIVITY)!=0;
	if(activity&&(options->flags&WINDOW_CREATE_VISIBLE)){gui_window_activity_unlock(client);errno=EINVAL;return -1;}
	if(activity&&client->ops!=&gui_window_default_ops){gui_window_activity_unlock(client);errno=ENOTSUP;return -1;}
	if(!options->width||!options->height||options->opacity>UINT8_MAX||
		(options->flags&~WINDOW_CREATE_FLAGS)||!gui_window_format_supported(client,options->format)){
		gui_window_activity_unlock(client);
		errno=EINVAL;
		return -1;
	}
	gui_window_args(client,&args);
	gui_window_arg_int(&args,"width",options->width);
	gui_window_arg_int(&args,"height",options->height);
	gui_window_arg_int(&args,"format",options->format);
	if(options->application&&options->application[0]){
		ipcbus_write_key(&args,"application");
		ipcbus_write_string(&args,options->application);
	}
	gui_window_arg_int(&args,"x",options->x);
	gui_window_arg_int(&args,"y",options->y);
	gui_window_arg_int(&args,"desktop",options->desktop_id);
	gui_window_arg_int(&args,"id",options->id);
	gui_window_arg_int(&args,"border",options->border_width);
	gui_window_arg_int(&args,"borderArgb",options->border_argb);
	gui_window_arg_int(&args,"opacity",options->opacity);
	gui_window_arg_bool(&args,"monitorUi",options->monitor_ui);
	gui_window_arg_int(&args,"capabilities",options->capabilities);
	gui_window_arg_bool(&args,"visible",(options->flags&WINDOW_CREATE_VISIBLE)!=0);
	gui_window_arg_bool(&args,"uncached",(options->flags&WINDOW_CREATE_UNCACHED)!=0);
	gui_window_arg_bool(&args,"noInput",(options->flags&WINDOW_CREATE_NO_INPUT)!=0);
	gui_window_arg_bool(&args,"noKeyboardFocus",(options->flags&WINDOW_CREATE_NO_KEYBOARD_FOCUS)!=0);
	if(activity)gui_window_arg_bool(&args,"activity",true);
	if(options->role)gui_window_arg_int(&args,"role",options->role);
	gui_window_arg_bool(&args,"secureInput",(options->flags&WINDOW_CREATE_SECURE_INPUT)!=0);
	gui_window_arg_int(&args,"cookie",(int64_t)options->cookie);
	if((r=gui_window_call(client,"Create",&args,&answer))==0){
		if(!gui_window_get_u32(answer.value,"id",&created)){errno=EPROTO;r=-1;}
		else if(!activity)r=gui_window_client_take_buffer(client,answer.value);
	}
	gui_window_answer_release(client,&answer);
	if(r<0){gui_window_activity_unlock(client);return -1;}
	client->created=true,client->info_valid=false;
	if(client->activity_watch>=0)(void)ipcbus_close(client->activity_watch);
	gui_window_activity_reset(client);
	if(activity){
		char path[GUI_WINDOW_PATH_MAX+24U];
		gui_window_activity_path(client,path);
		client->activity=WINDOW_ACTIVITY_CREATED;
		client->activity_window=created;
		client->activity_watch=ipcbus_watch_property(
			gui_bus_current(),path,WINDOW_ACTIVITY_PROPERTY,gui_window_activity_changed,client
		);
		if(client->activity_watch<0){
			int saved=errno;
			(void)gui_window_client_destroy(client);
			gui_window_activity_unlock(client);
			errno=saved;
			return -1;
		}
	}
	if(id)*id=created;
	r=gui_window_client_get_info(client,NULL);
	gui_window_activity_unlock(client);
	return r;
}

/* The window's current buffer, asked for when the one last shared went stale. */
static int gui_window_client_fetch_buffer(gui_window_client*client){
	gui_window_answer answer;
	ipcbus_writer args;
	int r;
	gui_window_args(client,&args);
	if((r=gui_window_call(client,"Buffer",&args,&answer))==0)r=gui_window_client_take_buffer(client,answer.value);
	gui_window_answer_release(client,&answer);
	client->info_valid=false;
	return r;
}

int gui_window_client_map(gui_window_client*client){
	void*address;
	if(gui_window_client_require_window(client)<0)return -1;
	if(client->mapping){errno=EALREADY;return -1;}
	if(client->buffer.fd<0&&gui_window_client_fetch_buffer(client)<0)return -1;
	if(!client->info_valid&&gui_window_client_get_info(client,NULL)<0)return -1;
	/* The manager may have stopped or resized the window after Buffer. */
	if(client->activity&&(!client->info.stride||client->info.map_size!=client->buffer.size)){
		gui_window_client_forget_buffer(client);
		errno=EAGAIN;
		return -1;
	}
	address=client->ops->map(client->opaque,&client->buffer);
	if(address==MAP_FAILED)return -1;
	if(!address){errno=ENOMEM;return -1;}
	client->mapping=address,client->mapping_size=(size_t)client->buffer.size;
	client->mapped=client->buffer;
	client->mapped_info=client->info;
	client->mapping_stale=false;
	return 0;
}

int gui_window_client_remap(gui_window_client*client){
	if(gui_window_client_require_window(client)<0)return -1;
	if(gui_window_client_unmap(client)<0)return -1;
	gui_window_client_forget_buffer(client);
	client->info_valid=false;
	return gui_window_client_map(client);
}

/*
 * A manager can resize a window between its creation and the client's first
 * frame, and with it the window gets a new buffer. A client that draws before
 * it has read the configure event out of its queue therefore draws where
 * nobody looks any more. Comparing the live geometry against the one the
 * current mapping was made for catches that without touching the event
 * queue. An explicit invalidation also needs a fresh buffer at equal size.
 */
int gui_window_client_sync_mapping(gui_window_client*client){
	gui_window_info info;
	if(gui_window_client_require_window(client)<0)return -1;
	if(!client->mapping)return 0;
	if(gui_window_client_get_info(client,&info)<0)return -1;
	if(!client->mapping_stale&&info.width==client->mapped_info.width&&
		info.height==client->mapped_info.height&&
		info.stride==client->mapped_info.stride&&
		info.map_size==client->mapped_info.map_size)return 0;
	return gui_window_client_remap(client);
}

void*gui_window_client_pixels(const gui_window_client*client){
	return client?client->mapping:NULL;
}

size_t gui_window_client_mapping_size(const gui_window_client*client){
	return client?client->mapping_size:0;
}

bool gui_window_client_event_replaces_buffer(
	const gui_window_client*client,const struct window_event*event
){
	if(!event||event->version!=WINDOW_ABI_VERSION||
		event->type!=WINDOW_EVENT_CONFIGURE)return false;
	if(!client||!client->caps_valid||
		!(client->caps.features&WINDOW_FEATURE_CONFIGURE_BUFFER_EVENTS))return true;
	/* A dropped event may have been the one that carried the new buffer. */
	if(event->flags&WINDOW_EVENT_OVERFLOW)return true;
	return (event->flags&WINDOW_EVENT_CONFIGURE_BUFFER_CHANGED)!=0;
}

int gui_window_client_destroy(gui_window_client*client){
	ipcbus_writer args;
	if(gui_window_client_require_window(client)<0)return -1;
	gui_window_activity_lock(client);
	gui_window_args(client,&args);
	if(gui_window_call(client,"Destroy",&args,NULL)<0){gui_window_activity_unlock(client);return -1;}
	gui_window_client_eink_retire_state(client);
	(void)gui_window_client_unmap(client);
	gui_window_client_forget_buffer(client);
	client->created=false,client->info_valid=false;
	client->info=(gui_window_info){0};
	gui_window_activity_unlock(client);
	return 0;
}

/* A call that changes the window's state, which is then read afresh. */
static int gui_window_client_change(gui_window_client*client,const char*method,ipcbus_writer*args,uint64_t cookie){
	gui_window_arg_int(args,"cookie",(int64_t)cookie);
	if(gui_window_call(client,method,args,NULL)<0)return -1;
	client->info_valid=false;
	return 0;
}

int gui_window_client_move(
	gui_window_client*client,int64_t x,int64_t y,uint64_t cookie
){
	ipcbus_writer args;
	if(gui_window_client_require_window(client)<0)return -1;
	gui_window_args(client,&args);
	gui_window_arg_int(&args,"x",x);
	gui_window_arg_int(&args,"y",y);
	return gui_window_client_change(client,"Move",&args,cookie);
}

int gui_window_client_resize(
	gui_window_client*client,uint32_t width,uint32_t height,uint64_t cookie
){
	gui_window_answer answer;
	ipcbus_writer args;
	bool mapped;
	int r;
	if(gui_window_client_require_window(client)<0)return -1;
	if(!width||!height){errno=EINVAL;return -1;}
	gui_window_args(client,&args);
	gui_window_arg_int(&args,"width",width);
	gui_window_arg_int(&args,"height",height);
	gui_window_arg_int(&args,"cookie",(int64_t)cookie);
	if((r=gui_window_call(client,"Resize",&args,&answer))==0&&!client->activity)
		r=gui_window_client_take_buffer(client,answer.value);
	gui_window_answer_release(client,&answer);
	client->info_valid=false;
	if(r<0)return -1;
	if(client->activity){
		client->mapping_stale=true;
		return 0;
	}
	/* The old pixels stay readable until the next frame: the new buffer replaces them. */
	mapped=client->mapping!=NULL;
	if(mapped&&gui_window_client_unmap(client)<0)return -1;
	if(gui_window_client_get_info(client,NULL)<0)return -1;
	if(mapped&&gui_window_client_map(client)<0)return -1;
	if(client->eink_output&&client->eink_output->enabled&&
		gui_window_client_eink_reconfigure(client)<0)return -1;
	return 0;
}

int gui_window_client_set_border(
	gui_window_client*client,uint32_t width,uint32_t argb,uint64_t cookie
){
	ipcbus_writer args;
	if(gui_window_client_require_window(client)<0)return -1;
	gui_window_args(client,&args);
	gui_window_arg_int(&args,"width",width);
	gui_window_arg_int(&args,"argb",argb);
	return gui_window_client_change(client,"SetBorder",&args,cookie);
}

int gui_window_client_set_visible(
	gui_window_client*client,bool visible,uint64_t cookie
){
	ipcbus_writer args;
	if(gui_window_client_require_window(client)<0)return -1;
	gui_window_args(client,&args);
	gui_window_arg_bool(&args,"visible",visible);
	return gui_window_client_change(client,"SetVisible",&args,cookie);
}

int gui_window_client_set_secure_input(
	gui_window_client*client,bool secure,uint64_t cookie
){
	ipcbus_writer args;
	if(gui_window_client_require_window(client)<0)return -1;
	gui_window_args(client,&args);
	gui_window_arg_bool(&args,"secure",secure);
	return gui_window_client_change(client,"SetSecureInput",&args,cookie);
}

int gui_window_client_set_opacity_deferred(
	gui_window_client *client, uint8_t opacity, bool defer, uint64_t cookie
)
{
	ipcbus_writer args;

	if (gui_window_client_require_window(client) < 0)
		return -1;
	gui_window_args(client, &args);
	gui_window_arg_int(&args, "opacity", opacity);
	if (defer)
		gui_window_arg_bool(&args, "defer", true);
	return gui_window_client_change(client, "SetOpacity", &args, cookie);
}

int gui_window_client_set_opacity(
	gui_window_client*client,uint8_t opacity,uint64_t cookie
){
	return gui_window_client_set_opacity_deferred(client, opacity, false, cookie);
}

int gui_window_client_restack(
	gui_window_client*client,uint32_t operation,uint64_t cookie
){
	ipcbus_writer args;
	if(operation!=WINDOW_RESTACK_RAISE&&operation!=WINDOW_RESTACK_LOWER){errno=EINVAL;return -1;}
	if(gui_window_client_require_window(client)<0)return -1;
	gui_window_args(client,&args);
	gui_window_arg_bool(&args,"raise",operation==WINDOW_RESTACK_RAISE);
	return gui_window_client_change(client,"Restack",&args,cookie);
}

/* A rectangle of the window as a call's x, y, width and height; none for all of it. */
static int gui_window_args_rect(ipcbus_writer*args,const gui_rect*rect){
	if(!rect)return 0;
	if(rect->x<0||rect->y<0||rect->x>UINT32_MAX||rect->y>UINT32_MAX||!rect->width||!rect->height){
		errno=EINVAL;
		return -1;
	}
	gui_window_arg_int(args,"x",rect->x);
	gui_window_arg_int(args,"y",rect->y);
	gui_window_arg_int(args,"width",rect->width);
	gui_window_arg_int(args,"height",rect->height);
	return 0;
}

int gui_window_client_damage_bo(
	gui_window_client*client,const gui_rect*rect,uint32_t bo,uint64_t cookie
){
	ipcbus_writer args;
	int saved;
	if(gui_window_client_require_window(client)<0)return -1;
	if(client->mapping_stale){errno=EAGAIN;return -1;}
	/* A provider cannot retract a wave already sent to the panel. */
	if(client->eink_output&&client->eink_output->enabled&&
		client->eink_output->state.pending){
		errno=EBUSY;
		return -1;
	}
	gui_window_args(client,&args);
	if(gui_window_args_rect(&args,rect)<0){
		ipcbus_writer_fini(&args);
		return -1;
	}
	if(bo)gui_window_arg_int(&args,"bo",(int64_t)bo);
	gui_window_arg_int(&args,"cookie",(int64_t)cookie);
	if(gui_window_call(client,"Damage",&args,NULL)==0){
		if(gui_window_client_eink_merge_damage(client,rect)<0)return -1;
		return 0;
	}
	saved=errno;
	/* A rectangle out of a window that shrank meanwhile: the buffer drawn is not the window's any more. */
	if(saved==EINVAL&&client->mapping){
		const gui_window_info mapped=client->mapped_info;
		client->info_valid=false;
		if(gui_window_client_get_info(client,NULL)==0&&(
			client->info.width!=mapped.width||client->info.height!=mapped.height||
			client->info.format!=mapped.format||client->info.stride!=mapped.stride||
			client->info.buffer_size!=mapped.buffer_size||client->info.map_size!=mapped.map_size
		)){
			client->mapping_stale=true;
			errno=EAGAIN;
			return -1;
		}
	}
	errno=saved;
	return -1;
}

int gui_window_client_damage(
	gui_window_client*client,const gui_rect*rect,uint64_t cookie
){
	return gui_window_client_damage_bo(client,rect,0,cookie);
}

typedef struct gui_window_present_result{
	uint64_t frame;
	uint64_t generation;
}gui_window_present_result;

static bool gui_window_parse_present(ipcbus_view value,void*result){
	gui_window_present_result*present=result;
	ipcbus_view generation=ipcbus_view_get(value,"generation");
	if(!gui_window_get_uint(value,"frame",UINT64_MAX,&present->frame))return false;
	present->generation=0;
	return !generation.at||gui_window_get_uint(value,"generation",UINT64_MAX,
		&present->generation);
}

static bool gui_window_parse_frame_request(ipcbus_view value,void*result){
	return gui_window_get_uint(value,"generation",UINT64_MAX,result);
}

int gui_window_client_present(
	gui_window_client*client,bool upload_full,uint64_t cookie,uint64_t*frame
){
	ipcbus_writer args;
	gui_window_present_result present={0};
	uint64_t requested_frame=0;
	bool force_full=upload_full;
	struct timespec now;
	if(gui_window_client_require_window(client)<0)return -1;
	if(client->mapping_stale){errno=EAGAIN;return -1;}
	if(client->eink_output&&client->eink_output->enabled){
		clock_gettime(CLOCK_MONOTONIC,&now);
		if(!client->eink_damage_valid){
			client->eink_damage=(gui_rect){
				0,0,client->eink_output->policy.width,client->eink_output->policy.height
			};
			client->eink_damage_valid=true;
			client->eink_damage_full=true;
		}
		force_full|=client->eink_damage_full||
			gui_eink_full_refresh_due(
				&client->eink_output->policy,&client->eink_output->state
			);
		if(force_full){
			client->eink_damage=(gui_rect){
				0,0,client->eink_output->policy.width,
				client->eink_output->policy.height
			};
			client->eink_damage_valid=true;
			client->eink_damage_full=true;
		}
		requested_frame=client->info.frame+1;
		if (requested_frame <= client->eink_output->state.submitted)
			requested_frame = client->eink_output->state.submitted + 1;
		if(gui_eink_begin(&client->eink_output->policy,&client->eink_output->state,
			client->eink_damage.x,client->eink_damage.y,client->eink_damage.width,
			client->eink_damage.height,force_full,requested_frame,
			(uint64_t)now.tv_sec*1000U+(uint64_t)now.tv_nsec/1000000U)<0){
			int saved=errno;
			/* EBUSY is an in-flight provider request; EAGAIN is pacing. */
			if(saved!=EBUSY&&saved!=EAGAIN)gui_window_client_eink_cancel_state(client);
			errno=saved;
			return -1;
		}
		client->eink_output->state.pending_cookie=cookie;
		client->eink_output->pending_owner=client;
	}
	gui_window_args(client,&args);
	if(force_full)gui_window_arg_bool(&args,"full",true);
	gui_window_arg_int(&args,"cookie",(int64_t)cookie);
	if(gui_window_call_parse(client,"Present",&args,gui_window_parse_present,&present)<0){
		/* A rejected request must not leave its merged damage queued. */
		int saved=errno;
		gui_window_client_eink_cancel_state(client);
		errno=saved;
		return -1;
	}
	if(client->eink_output&&client->eink_output->enabled&&present.frame!=requested_frame){
		gui_window_client_eink_retire_state(client);
		errno=ESTALE;
		return -1;
	}
	if(client->eink_output&&client->eink_output->enabled){
		if(!present.generation){
			gui_window_client_eink_retire_state(client);
			errno=EPROTO;
			return -1;
		}
		client->eink_output->state.pending_generation=present.generation;
		gui_window_client_eink_clear_damage(client);
	}
	if(frame)*frame=present.frame;
	if(client->info_valid)client->info.frame=present.frame;
	if(client->eink_output&&client->eink_output->enabled){
		/* Present is submitted; only the output commit event completes it. */
		errno=EINPROGRESS;
		return -1;
	}
	return 0;
}

int gui_window_client_set_output_eink(
	gui_window_client*client,bool enabled
){
	if(!client||!gui_window_client_is_open(client)){errno=EINVAL;return -1;}
	if(!client->eink_output){errno=ENODEV;return -1;}
	if(enabled&&!client->eink_output->capable){errno=EOPNOTSUPP;return -1;}
	if(!enabled){
		gui_window_client_eink_retire_state(client);
		client->eink_output->enabled=false;
		return 0;
	}
	if(!client->info_valid&&gui_window_client_get_info(client,NULL)<0)return -1;
	if(!client->eink_output->policy.width&&
		gui_eink_output_init(client->eink_output,client->info.width,client->info.height,true)<0)return -1;
	gui_window_client_eink_retire_state(client);
	client->eink_output->enabled=true;
	return 0;
}

int gui_window_client_request_frame(
	gui_window_client*client,uint64_t generation,uint64_t cookie,
	uint64_t earliest_ns,uint64_t*accepted_generation
){
	ipcbus_writer args;
	uint64_t accepted=0;
	if(!gui_window_client_is_open(client)){errno=EBADF;return -1;}
	if(!client->created&&!client->manager_claimed){errno=ENODEV;return -1;}
	if(client->frame_pending){errno=EALREADY;return -1;}
	client->frame_lost=false;
	gui_window_args(client,&args);
	gui_window_arg_int(&args,"generation",(int64_t)generation);
	gui_window_arg_int(&args,"cookie",(int64_t)cookie);
	if(earliest_ns)gui_window_arg_int(&args,"earliestNs",(int64_t)earliest_ns);
	if(gui_window_call_parse(client,"RequestFrame",&args,&gui_window_parse_frame_request,&accepted)<0)return -1;
	client->frame_pending=true;
	client->frame_clock_generation=accepted;
	client->frame_request_cookie=cookie;
	if(accepted_generation)*accepted_generation=accepted;
	return 0;
}

int gui_window_client_cancel_frame(gui_window_client*client,uint64_t cookie){
	ipcbus_writer args;
	if(!gui_window_client_is_open(client)){errno=EBADF;return -1;}
	if(!client->created&&!client->manager_claimed){errno=ENODEV;return -1;}
	gui_window_args(client,&args);
	gui_window_arg_int(&args,"cookie",(int64_t)cookie);
	if(gui_window_call_plain(client,"CancelFrame",&args)<0)return -1;
	if(client->frame_pending&&client->frame_request_cookie==cookie){
		client->frame_pending=false;
		client->frame_request_cookie=0;
	}
	return 0;
}
void gui_window_client_eink_retire(gui_window_client*client){
	if(!client||!client->eink_output||!client->eink_output->enabled)return;
	gui_window_client_eink_cancel_state(client);
	(void)gui_eink_retire(&client->eink_output->policy,&client->eink_output->state);
}

void gui_window_client_eink_cancel(gui_window_client*client){
	gui_window_client_eink_cancel_state(client);
}

int gui_window_client_blit2d_fill(
	gui_window_client*client,const gui_rect*rect,uint32_t argb,uint64_t cookie
){
	ipcbus_writer args;
	if(gui_window_client_require_window(client)<0)return -1;
	if(!(client->caps.features&WINDOW_FEATURE_BLIT2D)){errno=ENOTSUP;return -1;}
	gui_window_args(client,&args);
	if(gui_window_args_rect(&args,rect)<0){
		ipcbus_writer_fini(&args);
		return -1;
	}
	gui_window_arg_int(&args,"argb",argb);
	gui_window_arg_int(&args,"cookie",(int64_t)cookie);
	return gui_window_call(client,"Blit2dFill",&args,NULL);
}

static bool gui_window_parse_blit2d(ipcbus_view value,void*result){
	gui_window_blit2d_status*status=result;
	return gui_window_get_bool(value,"available",&status->available)&&
		gui_window_get_string(value,"engine",status->engine,sizeof(status->engine));
}

int gui_window_client_blit2d_status(
	gui_window_client*client,gui_window_blit2d_status*status
){
	ipcbus_writer args;
	if(!status){errno=EINVAL;return -1;}
	if(!gui_window_client_is_open(client)){errno=EBADF;return -1;}
	if(!client->caps_valid&&gui_window_client_get_caps(client,NULL)<0)return -1;
	if(!(client->caps.features&WINDOW_FEATURE_BLIT2D)){errno=ENOTSUP;return -1;}
	*status=(gui_window_blit2d_status){0};
	gui_window_args(client,&args);
	return gui_window_call_parse(client,"Blit2dStatus",&args,gui_window_parse_blit2d,status);
}

static void gui_window_client_cancel_frame_demand(gui_window_client*client){
	ipcbus_writer args;
	uint64_t cookie;
	if(!client||!client->frame_pending)return;
	cookie=client->frame_request_cookie;
	if(cookie&&gui_window_client_is_open(client)){
		gui_window_args(client,&args);
		gui_window_arg_int(&args,"cookie",(int64_t)cookie);
		(void)gui_window_call_plain(client,"CancelFrame",&args);
	}
	client->frame_pending=false;
	client->frame_request_cookie=0;
}

static int gui_window_client_apply_event(
	gui_window_client*client,struct window_event*event,bool replay
){
	if(event->type==WINDOW_EVENT_ACTIVITY){
		bool overflow=(event->flags&WINDOW_EVENT_OVERFLOW)!=0;
		if(overflow||!window_activity_draws(event->activity.state)){
			if(gui_window_client_unmap(client)<0)return -1;
			gui_window_client_forget_buffer(client);
		}
		client->activity=event->activity.state;
		client->activity_revision=event->activity.revision;
		client->activity_pending=true,client->activity_reset=overflow;
		event->serial=gui_window_activity_next_token(client);
		client->activity_pending_generation=replay?client->activity_replay_generation:client->activity_generation;
		client->activity_pending_token=event->serial;
		client->activity_pending_replay=replay;
		client->frame_pending=false;
		client->frame_request_cookie=0;
		client->frame_clock_generation=0;
		client->info_valid=false;
		if(client->activity==WINDOW_ACTIVITY_DESTROYED){
			client->created=false;
			client->info=(gui_window_info){0};
			/* No configure, frame, or destroy event remains meaningful after terminal. */
			client->event_head=client->event_count=0;
			client->event_overflow=false;
		}
	}else if(event->type==WINDOW_EVENT_CONFIGURE){
		client->info_valid=false;
		if(gui_window_client_event_replaces_buffer(client,event)){
			client->mapping_stale=true;
			gui_window_client_forget_buffer(client);
		}
	}
	else if(event->type==WINDOW_EVENT_UI_PROBE){
		client->ui_probe=(gui_window_ui_probe){
			.attachment=event->ui.attachment,
			.serial=event->ui.serial,
			.revision=event->ui.revision,
			.state=WINDOW_UI_PROBE_PENDING,
		};
		client->ui_probe_valid=true;
		client->ui_probe_changed=false;
	}
	else if(event->type==WINDOW_EVENT_FRAME_OPPORTUNITY){
		if(event->flags&WINDOW_EVENT_FRAME_CLOCK_CHANGED){
			client->frame_pending=false;
			client->frame_request_cookie=0;
			client->frame_clock_generation=event->frame;
		}else if(client->frame_pending&&event->frame==client->frame_clock_generation&&
			event->cookie==client->frame_request_cookie){
			client->frame_pending=false;
			client->frame_request_cookie=0;
		}else return 0;
	}
	else if(event->type==WINDOW_EVENT_FRAME&&client->info_valid)client->info.frame=event->frame;
	else if(event->type==WINDOW_EVENT_COMMIT_DONE&&client->eink_output&&
		client->eink_output->enabled&&client->eink_output->state.pending){
		struct timespec now;
		clock_gettime(CLOCK_MONOTONIC,&now);
		if (client->eink_output->pending_owner != client)
			return 1;
		if (event->cookie != client->eink_output->state.pending_cookie ||
			event->serial != client->eink_output->state.pending_generation ||
			event->frame != client->eink_output->state.submitted)
			return 1;
		else if(event->flags&WINDOW_EVENT_COMMIT_FAILED)
			gui_window_client_eink_retire_state(client);
		else if(gui_eink_complete_event(&client->eink_output->policy,
			&client->eink_output->state,
			(event->flags&WINDOW_EVENT_COMMIT_FULL)!=0,
			(uint64_t)now.tv_sec*1000U+(uint64_t)now.tv_nsec/1000000U)==0)
			client->eink_output->pending_owner=NULL;
		if(!client->eink_output->state.pending)
			gui_window_client_eink_clear_damage(client);
	}
	else if(event->type==WINDOW_EVENT_DESTROYED){
		/* The pixels stay mapped until the client lets them go. */
		gui_window_client_eink_retire_state(client);
		client->created=false,client->info_valid=false;
		client->info=(gui_window_info){0};
		gui_window_client_forget_buffer(client);
	}
	return 1;
}

/*
 * Alt+Tab belongs to the window manager, which only observes the global copy
 * of every key and cannot stop delivery. Drop the Tab here so switching
 * windows does not also type into the focused application. The manager's own
 * global copies keep the flag and pass straight through.
 */
static bool gui_window_client_reserved_key(
	gui_window_client*client,const struct window_event*event
){
	if(event->flags&WINDOW_EVENT_GLOBAL)return false;
	if(event->type==WINDOW_EVENT_KEYBOARD_FOCUS_OUT||
		event->type==WINDOW_EVENT_KEYBOARD_RESET){
		client->alt_held=false;
		return false;
	}
	if(event->type!=WINDOW_EVENT_KEYBOARD_KEY)return false;
	switch(event->input.input_code){
	case KEY_LEFTALT:
	case KEY_RIGHTALT:
		client->alt_held=event->input.input_value!=0;
		return false;
	case KEY_TAB:return client->alt_held;
	default:return false;
	}
}

static bool gui_window_event_is_activity_input(uint32_t type){
	switch(type){
	case WINDOW_EVENT_KEYBOARD_FOCUS_IN:
	case WINDOW_EVENT_KEYBOARD_FOCUS_OUT:
	case WINDOW_EVENT_KEYBOARD_KEY:
	case WINDOW_EVENT_KEYBOARD_RESET:
	case WINDOW_EVENT_POINTER_ENTER:
	case WINDOW_EVENT_POINTER_LEAVE:
	case WINDOW_EVENT_POINTER_MOTION:
	case WINDOW_EVENT_POINTER_BUTTON:
	case WINDOW_EVENT_POINTER_AXIS:
	case WINDOW_EVENT_POINTER_CANCEL:
	case WINDOW_EVENT_TOUCH_DOWN:
	case WINDOW_EVENT_TOUCH_MOTION:
	case WINDOW_EVENT_TOUCH_UP:
	case WINDOW_EVENT_TOUCH_CANCEL:
		return true;
	default:return false;
	}
}

/* The oldest event queued: 1, 0 with none, -1 and errno. */
static int gui_window_client_pop_event(gui_window_client*client,struct window_event*event){
	if(client->frame_lost){
		client->frame_lost=false;
		gui_window_client_cancel_frame_demand(client);
	}
	for(;;){
		int r;
		if(client->hangup&&client->activity&&client->activity!=WINDOW_ACTIVITY_DESTROYED){
			gui_window_activity_clear_replay(client);
			client->activity_lost=true;
		}
		if(client->activity_replay){
			/* Loss during replay is handled once this snapshot is exhausted. */
			uint64_t next=client->activity_replay_next;
			uint64_t start=client->activity_replay_start;
			size_t index;
			if(client->activity_revision+1!=next||next<start||next>client->activity_replay_end||
				next-start>client->activity_replay_count){
				gui_window_activity_clear_replay(client);
				client->activity_lost=true;
				continue;
			}
			index=(size_t)(next-start);
			*event=gui_window_activity_event(client);
			event->activity.revision=next;
			event->activity.state=client->activity_replay[index];
			r=gui_window_client_apply_event(client,event,true);
			return r;
		}
		if(client->activity_lost){
			client->activity_lost=false;
			if(client->activity==WINDOW_ACTIVITY_DESTROYED)continue;
			r=gui_window_activity_recover(client,event);
			if(r>0)r=gui_window_client_apply_event(client,event,false);
			if(r<0)client->activity_lost=true;
			if(r)return r;
			continue;
		}
		if(!client->event_count){
			if(!client->event_overflow)break;
			client->event_overflow=false;
			*event=gui_window_lost_event(client);
			return gui_window_client_apply_event(client,event,false);
		}
		*event=client->events[client->event_head];
		client->event_head=(client->event_head+1U)%GUI_WINDOW_EVENT_QUEUE;
		client->event_count--;
		if(event->version!=WINDOW_ABI_VERSION){errno=EPROTO;return -1;}
		if(event->type==WINDOW_EVENT_ACTIVITY){
			enum window_activity_state from=client->activity_revision?client->activity:0;
			if(!client->activity||client->activity==WINDOW_ACTIVITY_DESTROYED||
				event->activity.client!=client->id||event->window_id!=client->activity_window||
				event->activity.revision<=client->activity_revision)continue;
			if(event->activity.revision!=client->activity_revision+1||(event->flags&WINDOW_EVENT_OVERFLOW)||
				!window_activity_can_transition(from,event->activity.state)){
				client->activity_lost=true;
				continue;
			}
		}else if(event->type==WINDOW_EVENT_DESTROYED&&client->activity&&
			client->activity!=WINDOW_ACTIVITY_DESTROYED){
			client->activity_lost=true;
			continue;
		}
		if(client->activity&&!(event->flags&WINDOW_EVENT_GLOBAL)&&event->cookie&&
			event->cookie!=client->activity_revision&&
			gui_window_event_is_activity_input(event->type))
			continue;
		if((r=gui_window_client_apply_event(client,event,false))!=0){
			if(r<0&&event->type==WINDOW_EVENT_ACTIVITY)client->activity_lost=true;
			return r;
		}
	}
	if(client->hangup){
		gui_window_client_eink_retire_state(client);
		errno=EPIPE;
		return -1;
	}
	return 0;
}

int gui_window_client_next_event(
	gui_window_client*client,struct window_event*event
){
	int result;
	if(!event){errno=EINVAL;return -1;}
	gui_window_activity_lock(client);
	if(!gui_window_client_is_open(client)){
		gui_window_activity_unlock(client);
		errno=EBADF;
		return -1;
	}
	if(client->activity_pending){gui_window_activity_unlock(client);return 0;}
	if(!client->event_count&&!client->event_overflow&&!client->activity_lost&&
		!client->activity_replay&&client->ui_probe_changed){
		gui_window_ui_probe probe;
		if(gui_window_client_ui_probe(client,&probe)==0&&probe.state==WINDOW_UI_PROBE_PENDING){
			*event=(struct window_event){
				.version=WINDOW_ABI_VERSION,
				.type=WINDOW_EVENT_UI_PROBE,
				.window_id=client->info_valid?client->info.id:WINDOW_UAPI_ID_AUTO,
				.ui={.attachment=probe.attachment,.serial=probe.serial,.revision=probe.revision},
			};
			gui_window_activity_unlock(client);
			return 1;
		}
	}
	/* What has come and waits to be dispatched is the client's too. */
	if(!gui_window_client_has_events(client)&&client->ops->wait(client->opaque,0)<0&&errno!=EINTR){
		gui_window_activity_unlock(client);
		return -1;
	}
	while((result=gui_window_client_pop_event(client,event))>0)
		if(!gui_window_client_reserved_key(client,event)){
			gui_window_activity_unlock(client);
			return result;
		}
	gui_window_activity_unlock(client);
	return result;
}

int gui_window_client_ack_activity(gui_window_client*client,const struct window_event*event){
	ipcbus_writer args;
	int r;
	if(!client||!event||event->type!=WINDOW_EVENT_ACTIVITY){
		errno=EINVAL;
		return -1;
	}
	gui_window_activity_lock(client);
	if(!gui_window_client_is_open(client)){
		gui_window_activity_unlock(client);
		errno=EINVAL;
		return -1;
	}
	if(!client->activity_pending||event->activity.client!=client->id||event->window_id!=client->activity_window||
		event->activity.revision!=client->activity_revision||event->activity.state!=client->activity||
		!!(event->flags&WINDOW_EVENT_OVERFLOW)!=client->activity_reset||
		event->serial!=client->activity_pending_token||!client->activity_pending_generation||
		client->activity_pending_generation!=(client->activity_pending_replay?
		client->activity_replay_generation:client->activity_generation)){
		gui_window_activity_unlock(client);
		errno=ESTALE;
		return -1;
	}
	/* A vanished output has no owner left to acknowledge. */
	if(!client->activity_revision){
		client->activity_pending=false,client->activity_reset=false;
		client->activity_pending_generation=0,client->activity_pending_token=0;
		client->activity_pending_replay=false;
		gui_window_activity_unlock(client);
		return 0;
	}
	do{
		gui_window_args(client,&args);
		gui_window_arg_int(&args,"revision",(int64_t)client->activity_revision);
		if(client->activity_reset)gui_window_arg_bool(&args,"reset",true);
		r=gui_window_call_plain(client,"AcknowledgeActivity",&args);
	}while(r<0&&errno==EINTR);
	if(!r||errno==ENOENT||errno==ENODEV){
		if(client->activity_pending_replay){
			client->activity_replay_next=client->activity_revision+1;
			if(client->activity_replay_next>client->activity_replay_end)
				gui_window_activity_clear_replay(client);
		}
		client->activity_pending=false,client->activity_reset=false;
		client->activity_pending_generation=0,client->activity_pending_token=0;
		client->activity_pending_replay=false;
	}
	gui_window_activity_unlock(client);
	return r;
}

static int gui_window_client_wait_transport(
	gui_window_client*client,int wake_fd,int interrupt_fd,int timeout_ms,bool*woken
){
	/* Waiting without it would sleep through what the caller waits for. */
	if(wake_fd>=0&&!client->ops->wait_wake){errno=ENOTSUP;return -1;}
	return client->ops->wait_wake&&(wake_fd>=0||interrupt_fd>=0)?
		client->ops->wait_wake(client->opaque,wake_fd,interrupt_fd,timeout_ms,woken):
		client->ops->wait(client->opaque,timeout_ms);
}

int gui_window_client_wait_ready(
	gui_window_client*client,int wake_fd,int timeout_ms,bool*woken
){
	if(!woken||timeout_ms<-1){errno=EINVAL;return -1;}
	*woken=false;
	if(!gui_window_client_is_open(client)){errno=EBADF;return -1;}
	if(gui_window_client_has_events(client))return 1;
	return gui_window_client_wait_transport(
		client,wake_fd,gui_window_interrupt_event,timeout_ms,woken
	);
}

static int gui_window_client_wait_fds(
	gui_window_client*client,struct window_event*event,int wake_fd,int interrupt_fd,
	int timeout_ms,bool*woken
){
	int result;
	if(!event||!woken||timeout_ms<-1){errno=EINVAL;return -1;}
	*woken=false;
	if((result=gui_window_client_next_event(client,event))!=0)return result;
	gui_window_activity_lock(client);
	result=client->activity_pending;
	gui_window_activity_unlock(client);
	if(result)return 0;
	do result=gui_window_client_wait_transport(client,wake_fd,interrupt_fd,timeout_ms,woken);
	while(result<0&&errno==EINTR);
	if(result<=0)return result;
	return gui_window_client_next_event(client,event);
}

int gui_window_client_wait_event_wake(
	gui_window_client*client,struct window_event*event,int wake_fd,int timeout_ms,bool*woken
){
	return gui_window_client_wait_fds(
		client,event,wake_fd,gui_window_interrupt_event,timeout_ms,woken
	);
}

int gui_window_client_wait_event(
	gui_window_client*client,struct window_event*event,int timeout_ms
){
	bool woken;
	return gui_window_client_wait_fds(client,event,-1,-1,timeout_ms,&woken);
}

static bool gui_window_parse_desktop(ipcbus_view value,void*result){
	gui_window_desktop*desktop=result;
	return gui_window_get_u32(value,"id",&desktop->id)&&
		gui_window_get_u32(value,"windows",&desktop->window_count)&&
		gui_window_get_uint(value,"generation",UINT64_MAX,&desktop->generation)&&
		gui_window_get_bool(value,"active",&desktop->active);
}

/* A desktop call naming it by key, its state answered into desktop when there is one. */
static int gui_window_client_desktop_call(
	gui_window_client*client,const char*method,const char*key,uint32_t value,gui_window_desktop*desktop
){
	gui_window_desktop result={0};
	ipcbus_writer args;
	gui_window_args(client,&args);
	gui_window_arg_int(&args,key,value);
	if(!desktop)return gui_window_call_plain(client,method,&args);
	if(gui_window_call_parse(client,method,&args,gui_window_parse_desktop,&result)<0)return -1;
	*desktop=result;
	return 0;
}

int gui_window_client_desktop_create(
	gui_window_client*client,uint32_t requested,gui_window_desktop*desktop
){
	gui_window_desktop result;
	return gui_window_client_desktop_call(client,"DesktopCreate","id",requested,desktop?desktop:&result);
}

int gui_window_client_desktop_destroy(gui_window_client*client,uint32_t id){
	return gui_window_client_desktop_call(client,"DesktopDestroy","id",id,NULL);
}

int gui_window_client_desktop_get(
	gui_window_client*client,uint32_t id,gui_window_desktop*desktop
){
	if(!desktop){errno=EINVAL;return -1;}
	return gui_window_client_desktop_call(client,"DesktopGet","id",id,desktop);
}

int gui_window_client_desktop_get_index(
	gui_window_client*client,uint32_t index,gui_window_desktop*desktop
){
	if(!desktop){errno=EINVAL;return -1;}
	return gui_window_client_desktop_call(client,"DesktopGet","index",index,desktop);
}

int gui_window_client_desktop_activate(gui_window_client*client,uint32_t id){
	return gui_window_client_desktop_call(client,"DesktopActivate","id",id,NULL);
}

int gui_window_client_set_desktop(gui_window_client*client,uint32_t id){
	if(gui_window_client_require_window(client)<0)return -1;
	if(gui_window_client_desktop_call(client,"SetDesktop","desktop",id,NULL)<0)return -1;
	client->info_valid=false;
	return 0;
}

int gui_window_client_set_title(gui_window_client*client,const char*title){
	ipcbus_writer args;
	if(!title){errno=EINVAL;return -1;}
	if(!gui_window_client_is_open(client)){errno=EBADF;return -1;}
	if(strlen(title)>=WINDOW_TITLE_MAX){errno=ENAMETOOLONG;return -1;}
	if(!gui_window_utf8_valid(title,strlen(title))){errno=EILSEQ;return -1;}
	gui_window_args(client,&args);
	ipcbus_write_key(&args,"title");
	ipcbus_write_string(&args,title);
	return gui_window_call_plain(client,"SetTitle",&args);
}

int gui_window_client_set_solid(gui_window_client*client,const uint32_t*argb){
	ipcbus_writer args;
	if(gui_window_client_require_window(client)<0)return -1;
	gui_window_args(client,&args);
	/* The buffer that is meant: not one the output has made since. */
	gui_window_arg_int(&args,"generation",(int64_t)client->info.generation);
	ipcbus_write_key(&args,"argb");
	if(argb)ipcbus_write_int(&args,*argb);
	else ipcbus_write_null(&args);
	return gui_window_call_plain(client,"SetSolid",&args);
}

int gui_window_client_set_keyboard_focusable(gui_window_client*client,bool focusable){
	ipcbus_writer args;
	if(!gui_window_client_is_open(client)){errno=EBADF;return -1;}
	gui_window_args(client,&args);
	ipcbus_write_key(&args,"focusable");
	ipcbus_write_bool(&args,focusable);
	return gui_window_call_plain(client,"SetKeyboardFocusable",&args);
}

int gui_window_client_take_keyboard_focus(gui_window_client*client){
	ipcbus_writer args;
	if(!gui_window_client_is_open(client)){errno=EBADF;return -1;}
	gui_window_args(client,&args);
	ipcbus_write_key(&args,"focusable");
	ipcbus_write_bool(&args,true);
	ipcbus_write_key(&args,"take");
	ipcbus_write_bool(&args,true);
	return gui_window_call_plain(client,"SetKeyboardFocusable",&args);
}

int gui_window_client_set_gesture_exclusion(
	gui_window_client*client,const window_gesture_exclusion*rects,size_t count,
	uint64_t expected_epoch,uint64_t expected_revision
){
	gui_window_info info;
	ipcbus_writer args;
	if(count>WINDOW_GESTURE_EXCLUSION_MAX||(count&&!rects))return errno=EINVAL,-1;
	if(gui_window_client_require_window(client)<0)return -1;
	if(client->info_valid)info=client->info;
	else if(gui_window_client_get_info(client,&info)<0)return -1;
	for(size_t index=0;index<count;index++){
		const window_gesture_exclusion*rect=&rects[index];
		if(rect->x<0||rect->y<0||!rect->width||!rect->height||
			(uint64_t)rect->x>info.width||(uint64_t)rect->y>info.height||
			rect->width>info.width-(uint64_t)rect->x||
			rect->height>info.height-(uint64_t)rect->y)return errno=EINVAL,-1;
	}
	gui_window_args(client,&args);
	gui_window_arg_int(&args,"schema",1);
	gui_window_arg_int(&args,"expectedEpoch",(int64_t)expected_epoch);
	gui_window_arg_int(&args,"expectedRevision",(int64_t)expected_revision);
	ipcbus_write_key(&args,"regions");
	ipcbus_write_blob(&args,rects,count*sizeof(*rects));
	return gui_window_call_plain(client,"SetGestureExclusion",&args);
}

int gui_window_client_set_navigation(
	gui_window_client*client,bool immersive,bool handle_visible,bool back_handler,
	uint64_t expected_epoch,uint64_t expected_revision
){
	ipcbus_writer args;
	if(gui_window_client_require_window(client)<0)return -1;
	gui_window_args(client,&args);
	gui_window_arg_int(&args,"schema",1);
	gui_window_arg_int(&args,"expectedEpoch",(int64_t)expected_epoch);
	gui_window_arg_int(&args,"expectedRevision",(int64_t)expected_revision);
	gui_window_arg_bool(&args,"immersive",immersive);
	gui_window_arg_bool(&args,"handleVisible",handle_visible);
	gui_window_arg_bool(&args,"backHandler",back_handler);
	return gui_window_call_plain(client,"SetNavigation",&args);
}

int gui_window_client_complete_back(
	gui_window_client*client,uint64_t expected_epoch,uint64_t gesture,
	uint64_t revision,bool consumed
){
	ipcbus_writer args;
	if(gui_window_client_require_window(client)<0||!gesture){errno=EINVAL;return -1;}
	gui_window_args(client,&args);
	gui_window_arg_int(&args,"schema",1);
	gui_window_arg_int(&args,"expectedEpoch",(int64_t)expected_epoch);
	gui_window_arg_int(&args,"gesture",(int64_t)gesture);
	gui_window_arg_int(&args,"revision",(int64_t)revision);
	gui_window_arg_bool(&args,"consumed",consumed);
	return gui_window_call_plain(client,"CompleteBack",&args);
}

int gui_window_client_keep_open(gui_window_client*client){
	ipcbus_writer args;
	if(gui_window_client_require_window(client)<0)return -1;
	gui_window_args(client,&args);
	return gui_window_call_plain(client,"KeepOpen",&args);
}

/* ---------------------------------------------------- shared space */

/*
 * Space at least size bytes long that the output copies into, kept for the
 * next time: the client's scratch memory, mapped at *address.
 */
static int gui_window_client_scratch(gui_window_client*client,size_t size,void**address){
	void*mapping;
	size_t capacity;
	int fd;
	if(!size){errno=EINVAL;return -1;}
	if(client->scratch.fd>=0&&client->scratch.size>=size){
		*address=client->scratch_mapping;
		return 0;
	}
	if(size>SIZE_MAX-GUI_WINDOW_SCRATCH_ALIGN){errno=EOVERFLOW;return -1;}
	capacity=(size+GUI_WINDOW_SCRATCH_ALIGN-1U)/GUI_WINDOW_SCRATCH_ALIGN*GUI_WINDOW_SCRATCH_ALIGN;
	if((fd=ipcbus_shm_create("gui-window-scratch",capacity,&mapping))<0)return -1;
	if(client->scratch_mapping)(void)munmap(client->scratch_mapping,(size_t)client->scratch.size);
	if(client->scratch.fd>=0)(void)close(client->scratch.fd);
	client->scratch=(ipcbus_shm_ref){.fd=fd,.size=capacity,.writable=true};
	client->scratch_mapping=mapping;
	*address=mapping;
	return 0;
}

/* The scratch memory from offset as a writable argument of size bytes. */
static void gui_window_arg_scratch(
	gui_window_client*client,ipcbus_writer*args,const char*key,uint64_t offset,uint64_t size
){
	ipcbus_write_key(args,key);
	ipcbus_write_shm(args,client->scratch.fd,offset,size,true);
}

/* ------------------------------------------------------- clipboard */

static int gui_window_client_require_clipboard(gui_window_client*client){
	if(!gui_window_client_is_open(client)){errno=EBADF;return -1;}
	if(client->caps_valid&&!(client->caps.features&WINDOW_FEATURE_CLIPBOARD)){
		errno=ENOTSUP;
		return -1;
	}
	return 0;
}

static bool gui_window_parse_generation(ipcbus_view value,void*result){
	return gui_window_get_uint(value,"generation",UINT64_MAX,result)&&*(uint64_t*)result;
}

int gui_window_client_clipboard_set_text(
	gui_window_client*client,const char*text,size_t length,uint64_t*generation
){
	ipcbus_writer args;
	uint64_t result=0;
	if(length>WINDOW_CLIPBOARD_MAX_SIZE){errno=E2BIG;return -1;}
	if(length&&!text){errno=EINVAL;return -1;}
	if(gui_window_client_require_clipboard(client)<0)return -1;
	if(length>GUI_WINDOW_INLINE_TEXT_MAX){
		void*shared;
		if(gui_window_client_scratch(client,length,&shared)<0)return -1;
		memcpy(shared,text,length);
		gui_window_args(client,&args);
		ipcbus_write_key(&args,"text");
		ipcbus_write_shm(&args,client->scratch.fd,0,length,false);
	}else{
		gui_window_args(client,&args);
		ipcbus_write_key(&args,"text");
		ipcbus_write_blob(&args,text,length);
	}
	if(gui_window_call_parse(client,"ClipboardSet",&args,gui_window_parse_generation,&result)<0)return -1;
	if(generation)*generation=result;
	return 0;
}

static bool gui_window_parse_clipboard_status(ipcbus_view value,void*result){
	gui_window_clipboard_status*status=result;
	bool owned;
	if(!gui_window_get_uint(value,"generation",UINT64_MAX,&status->generation)||
		!gui_window_get_uint(value,"length",WINDOW_CLIPBOARD_MAX_SIZE,&status->length)||
		!gui_window_get_u32(value,"format",&status->format)||
		!gui_window_get_bool(value,"owned",&owned)||
		!gui_window_get_u32(value,"ownerWindow",&status->owner_window_id)||
		!gui_window_get_s32(value,"ownerPid",&status->owner_pid)||!status->generation)return false;
	status->flags=owned?WINDOW_CLIPBOARD_STATUS_OWNED:0;
	if(owned)return status->format==WINDOW_CLIPBOARD_FORMAT_UTF8;
	return status->format==WINDOW_CLIPBOARD_FORMAT_NONE&&!status->length&&
		status->owner_window_id==WINDOW_UAPI_ID_AUTO&&!status->owner_pid;
}

int gui_window_client_clipboard_query(
	gui_window_client*client,gui_window_clipboard_status*status
){
	gui_window_clipboard_status result={0};
	ipcbus_writer args;
	if(!status){errno=EINVAL;return -1;}
	if(gui_window_client_require_clipboard(client)<0)return -1;
	gui_window_args(client,&args);
	if(gui_window_call_parse(client,"ClipboardQuery",&args,gui_window_parse_clipboard_status,&result)<0)return -1;
	*status=result;
	return 0;
}

static bool gui_window_parse_clipboard_read(ipcbus_view value,gui_window_clipboard_read*read,size_t capacity){
	if(!gui_window_get_uint(value,"generation",UINT64_MAX,&read->generation)||
		!gui_window_get_uint(value,"length",WINDOW_CLIPBOARD_MAX_SIZE,&read->length)||
		!gui_window_get_u32(value,"format",&read->format)||
		!gui_window_get_uint(value,"copied",read->length,&read->copied)||
		read->copied>capacity||!read->generation)return false;
	if(read->format==WINDOW_CLIPBOARD_FORMAT_NONE)return !read->length&&!read->copied;
	return read->format==WINDOW_CLIPBOARD_FORMAT_UTF8;
}

int gui_window_client_clipboard_read_text(
	gui_window_client*client,uint64_t generation,char*text,size_t capacity,
	bool truncate,gui_window_clipboard_read*result
){
	gui_window_clipboard_read read={0};
	gui_window_answer answer;
	ipcbus_writer args;
	void*shared=NULL;
	int r,saved=0;
	if(capacity>WINDOW_CLIPBOARD_MAX_SIZE){errno=E2BIG;return -1;}
	if(capacity&&!text){errno=EINVAL;return -1;}
	if(gui_window_client_require_clipboard(client)<0)return -1;
	if(capacity&&gui_window_client_scratch(client,capacity,&shared)<0)return -1;
	gui_window_args(client,&args);
	if(generation)gui_window_arg_int(&args,"generation",(int64_t)generation);
	if(truncate)gui_window_arg_bool(&args,"truncate",true);
	if(capacity)gui_window_arg_scratch(client,&args,"text",0,capacity);
	/* Its length and generation come with what failed too, to try again with. */
	if((r=gui_window_call(client,"ClipboardRead",&args,&answer))<0){
		saved=errno;
		if(saved!=ENOSPC&&saved!=EAGAIN&&saved!=ENODATA){
			gui_window_answer_release(client,&answer);
			errno=saved;
			return -1;
		}
	}
	if(!gui_window_parse_clipboard_read(answer.value,&read,capacity)){
		gui_window_answer_release(client,&answer);
		errno=EPROTO;
		return -1;
	}
	gui_window_answer_release(client,&answer);
	if(!r&&read.copied)memcpy(text,shared,(size_t)read.copied);
	if(result)*result=read;
	if(saved){errno=saved;return -1;}
	return 0;
}

/* --------------------------------------------------------- manager */

static bool gui_window_parse_manager(ipcbus_view value,void*result){
	gui_window_manager_status*status=result;
	bool claimed,locked,placed,visible;
	if(!gui_window_get_bool(value,"claimed",&claimed)||
		!gui_window_get_bool(value,"locked",&locked)||
		!gui_window_get_uint(value,"generation",UINT64_MAX,&status->generation)||
		!gui_window_get_u32(value,"windows",&status->window_count)||
		!gui_window_get_u32(value,"focused",&status->focused_id)||
		!gui_window_get_uint(value,"focusSerial",INT64_MAX,&status->focus_serial)||
		!gui_window_get_int(value,"pointerX",&status->pointer_x)||
		!gui_window_get_int(value,"pointerY",&status->pointer_y)||
		!gui_window_get_bool(value,"pointerPlaced",&placed)||
		!gui_window_get_bool(value,"pointerVisible",&visible))return false;
	if(!gui_window_get_u32(value,"keyboards",&status->keyboards))status->keyboards=0;
	status->flags=(claimed?WINDOW_MANAGER_CLAIMED:0)|(placed?WINDOW_MANAGER_POINTER:0)|
		(visible?WINDOW_MANAGER_POINTER_VISIBLE:0)|(locked?WINDOW_MANAGER_LOCKED:0);
	return true;
}

static int gui_window_client_manager_call(
	gui_window_client*client,const char*method,gui_window_manager_status*status
){
	gui_window_manager_status result={0};
	ipcbus_writer args;
	if(!gui_window_client_is_open(client)){errno=EBADF;return -1;}
	gui_window_args(client,&args);
	if(gui_window_call_parse(client,method,&args,gui_window_parse_manager,&result)<0)return -1;
	client->manager_claimed=(result.flags&WINDOW_MANAGER_CLAIMED)!=0;
	if(status)*status=result;
	return 0;
}

int gui_window_client_manager_claim(
	gui_window_client*client,gui_window_manager_status*status
){
	return gui_window_client_manager_call(client,"ManagerClaim",status);
}

int gui_window_client_manager_release(gui_window_client*client){
	ipcbus_writer args;
	if(!gui_window_client_is_open(client)){errno=EBADF;return -1;}
	gui_window_args(client,&args);
	if(gui_window_call_plain(client,"ManagerRelease",&args)<0)return -1;
	client->manager_claimed=false;
	return 0;
}

int gui_window_client_manager_status(
	gui_window_client*client,gui_window_manager_status*status
){
	if(!status){errno=EINVAL;return -1;}
	return gui_window_client_manager_call(client,"ManagerStatus",status);
}

int gui_window_client_manager_gesture_regions(
	gui_window_client*client,const wm_gesture_rect*regions,size_t count,
	bool provisional
){
	ipcbus_writer args;
	if(!gui_window_client_is_open(client)||count>WM_GESTURE_EXCLUSION_MAX||
		(count&&!regions)){errno=EINVAL;return -1;}
	gui_window_args(client,&args);
	ipcbus_write_key(&args,"regions");
	ipcbus_write_blob(&args,regions,count*sizeof(*regions));
	ipcbus_write_key(&args,"provisional");
	ipcbus_write_bool(&args,provisional);
	return gui_window_call_plain(client,"ManagerGestureRegions",&args);
}

int gui_window_client_manager_resolve_gesture(
	gui_window_client*client,uint64_t gesture,bool claim
){
	ipcbus_writer args;
	if(!gui_window_client_is_open(client)||!gesture){errno=EINVAL;return -1;}
	gui_window_args(client,&args);
	ipcbus_write_key(&args,"gesture");
	ipcbus_write_int(&args,(int64_t)gesture);
	ipcbus_write_key(&args,"claim");
	ipcbus_write_bool(&args,claim);
	return gui_window_call_plain(client,"ManagerResolveGesture",&args);
}

static bool gui_window_parse_manager_window(ipcbus_view value,void*result){
	gui_window_manager_window*window=result;
	ipcbus_view probe=ipcbus_view_get(value,"uiProbe");
	ipcbus_view application=ipcbus_view_get(value,"application");
	bool visible,focused,manager,opaque=false,no_input=false;
	uint32_t activity=0;
	uint64_t exclusion_revision,navigation_revision;
	uint64_t schema,capabilities;
	char mode[16];
	bool navigation_immersive,navigation_handle_visible,navigation_back_handler;
	ipcbus_view navigation=ipcbus_view_get(value,"Navigation");
	ipcbus_view exclusions=ipcbus_view_get(value,"GestureExclusion");
	window->birth=0;
	window->role=WINDOW_ROLE_NONE;
	if(!gui_window_get_u32(value,"index",&window->index)||
		!gui_window_get_u32(value,"id",&window->id)||
		!gui_window_get_u32(value,"client",&window->client_id)||
		!gui_window_get_u32(value,"desktop",&window->desktop_id)||
		!gui_window_get_s32(value,"pid",&window->owner_pid)||
		!gui_window_get_s32(value,"ownerTgid",&window->owner_tgid)||
		!gui_window_get_s32(value,"ownerSid",&window->owner_sid)||
		!gui_window_get_u32(value,"ownerUid",&window->owner_uid)||
		!gui_window_get_u32(value,"ownerGid",&window->owner_gid)||
		!gui_window_get_bool(value,"noKeyboardFocus",&window->no_keyboard_focus)||
		!gui_window_get_uint(value,"ownerBus",INT64_MAX,&window->owner_bus)||
		!gui_window_get_uint(value,"birth",INT64_MAX,&window->birth)||
		!gui_window_get_int(value,"x",&window->x)||
		!gui_window_get_int(value,"y",&window->y)||
		!gui_window_get_s32(value,"z",&window->z)||
		!gui_window_get_u32(value,"width",&window->width)||
		!gui_window_get_u32(value,"height",&window->height)||
		!gui_window_get_u32(value,"border",&window->border_width)||
		!gui_window_get_u32(value,"format",&window->format)||
		!gui_window_get_u32(value,"opacity",&window->opacity)||
		!gui_window_get_uint(value,"generation",UINT64_MAX,&window->generation)||
		!gui_window_get_uint(value,"capabilities",UINT32_MAX,&capabilities)||
		!gui_window_get_uint(value,"frame",UINT64_MAX,&window->frame)||
		!gui_window_get_string(value,"title",window->title,sizeof(window->title))||
		!gui_window_get_bool(value,"visible",&visible)||
		!gui_window_get_bool(value,"focused",&focused)||
		!gui_window_get_bool(value,"manager",&manager))return false;
	if(ipcbus_view_get(value,"activity").at&&!gui_window_get_u32(value,"activity",&activity))return false;
	if(ipcbus_view_get(value,"opaque").at&&!gui_window_get_bool(value,"opaque",&opaque))return false;
	if(ipcbus_view_get(value,"noInput").at&&!gui_window_get_bool(value,"noInput",&no_input))return false;
	if(ipcbus_view_get(value,"activityClient").at&&
		!gui_window_get_u32(value,"activityClient",&window->activity_client))return false;
	if(ipcbus_view_get(value,"activityRevision").at&&
		!gui_window_get_uint(value,"activityRevision",UINT64_MAX,&window->activity_revision))return false;
	if(ipcbus_view_get(value,"activityAck").at&&
		!gui_window_get_uint(value,"activityAck",UINT64_MAX,&window->activity_ack))return false;
	window->activity=activity;
	if(application.at&&!gui_window_get_string(value,"application",
		window->application,sizeof(window->application)))return false;
	if(!gui_window_get_uint(value,"birth",UINT64_MAX,&window->birth))window->birth=window->id;
	if(!gui_window_get_u32(value,"role",&window->role))window->role=WINDOW_ROLE_NONE;
	window->flags=(visible?WINDOW_STATE_VISIBLE:0)|(focused?WINDOW_STATE_FOCUSED:0)|
		(manager?WINDOW_STATE_MANAGER:0)|(opaque?WINDOW_STATE_OPAQUE:0)|(no_input?WINDOW_STATE_NO_INPUT:0);
	if(probe.at){
		if(!gui_window_parse_ui_probe(probe,&window->ui_probe))return false;
		window->ui_probe_valid=true;
	}
	if(!gui_window_get_uint(exclusions,"schema",UINT32_MAX,&schema)||schema!=1||
		!gui_window_get_uint(exclusions,"epoch",UINT64_MAX,&window->gesture_exclusion_epoch)||
		!gui_window_get_uint(exclusions,"revision",UINT64_MAX,&exclusion_revision)||
		!gui_window_get_uint(navigation,"schema",UINT32_MAX,&schema)||schema!=1||
		!gui_window_get_uint(navigation,"epoch",UINT64_MAX,&window->navigation_epoch)||
		!gui_window_get_uint(navigation,"revision",UINT64_MAX,&navigation_revision)||
		!gui_window_get_string(navigation,"mode",mode,sizeof(mode))||
		!gui_window_get_bool(navigation,"immersive",&navigation_immersive)||
		!gui_window_get_bool(navigation,"handleVisible",&navigation_handle_visible)||
		!gui_window_get_bool(navigation,"backHandler",&navigation_back_handler))return false;
	window->gesture_exclusion_revision=exclusion_revision;
	window->capabilities=(uint32_t)capabilities;
	window->navigation_revision=navigation_revision;
	if(!strcmp(mode,"buttons"))window->navigation_mode=WINDOW_NAVIGATION_MODE_BUTTONS;
	else if(!strcmp(mode,"gestures"))window->navigation_mode=WINDOW_NAVIGATION_MODE_GESTURES;
	else return false;
	window->navigation_immersive=navigation_immersive;
	window->navigation_handle_visible=navigation_handle_visible;
	window->navigation_back_handler=navigation_back_handler;
	return true;
}

static void gui_window_args_target(ipcbus_writer*args,bool by_id,uint32_t index,uint32_t id);

int gui_window_client_manager_gesture_exclusion(
	gui_window_client*client,uint32_t flags,uint32_t index,uint32_t id,
	uint64_t generation,window_gesture_exclusion*rects,size_t*count,
	uint64_t*epoch,uint64_t*revision
){
	gui_window_answer answer;
	ipcbus_writer args;
	ipcbus_view blob;
	const void*data;
	size_t length,capacity;
	int r;
	if(!count||flags&~WINDOW_QUERY_BY_ID||(*count&&!rects)){
		errno=EINVAL;return -1;
	}
	if(epoch)*epoch=0;
	if(revision)*revision=0;
	capacity=*count;
	*count=0;
	if(!gui_window_client_is_open(client)){errno=EBADF;return -1;}
	gui_window_args(client,&args);
	gui_window_args_target(&args,(flags&WINDOW_QUERY_BY_ID)!=0,index,id);
	if(generation)gui_window_arg_int(&args,"generation",(int64_t)generation);
	if((r=gui_window_call_open(client,"ManagerWindow",&args,&answer))<0)return -1;
	{
		ipcbus_view map=ipcbus_view_get(answer.value,"GestureExclusion");
		uint64_t value;
		if(epoch&&gui_window_get_uint(map,"epoch",UINT64_MAX,&value))*epoch=value;
		if(revision&&gui_window_get_uint(map,"revision",UINT64_MAX,&value))*revision=value;
		blob=ipcbus_view_get(map,"effectiveRects");
	}
	data=blob.at?ipcbus_view_blob(blob,&length):NULL;
	if(!blob.at)length=0;
	if(length%sizeof(*rects)||length/sizeof(*rects)>WINDOW_GESTURE_EXCLUSION_MAX){
		errno=EPROTO;r=-1;
	}else if(length/sizeof(*rects)>capacity){
		*count=length/sizeof(*rects);errno=ENOSPC;r=-1;
	}else{
		if(length)memcpy(rects,data,length);
		*count=length/sizeof(*rects);
	}
	gui_window_answer_release(client,&answer);
	return r;
}

int gui_window_client_manager_back(
	gui_window_client*client,uint32_t window,uint64_t gesture,uint64_t revision,
	uint32_t action,uint32_t progress,uint32_t edge
){
	ipcbus_writer args;
	if(!gui_window_client_is_open(client)||!window||window==WINDOW_UAPI_ID_AUTO||
		!gesture||!revision||
		action<WINDOW_GESTURE_ACTION_BACK_BEGIN||action>WINDOW_GESTURE_ACTION_BACK_COMMIT||
		progress>1000){errno=EINVAL;return -1;}
	if(edge<WINDOW_GESTURE_EDGE_LEFT||edge>WINDOW_GESTURE_EDGE_RIGHT){errno=EINVAL;return -1;}
	gui_window_args(client,&args);
	ipcbus_write_key(&args,"window");ipcbus_write_int(&args,window);
	ipcbus_write_key(&args,"gesture");ipcbus_write_int(&args,(int64_t)gesture);
	ipcbus_write_key(&args,"revision");ipcbus_write_int(&args,(int64_t)revision);
	ipcbus_write_key(&args,"action");ipcbus_write_int(&args,action);
	ipcbus_write_key(&args,"progress");ipcbus_write_int(&args,progress);
	ipcbus_write_key(&args,"edge");ipcbus_write_int(&args,edge);
	return gui_window_call_plain(client,"ManagerBack",&args);
}

/* Names a window of the scene by its id with by_id, else by its place. */
static void gui_window_args_target(ipcbus_writer*args,bool by_id,uint32_t index,uint32_t id){
	if(by_id)gui_window_arg_int(args,"id",id);
	else gui_window_arg_int(args,"index",index);
}

static int gui_window_query_window(
	gui_window_client*client,uint32_t flags,uint32_t index,uint32_t id,
	uint64_t generation,gui_window_manager_window*window
){
	gui_window_manager_window result={0};
	gui_window_manager_status status;
	ipcbus_writer args;
	uint64_t birth=0;
	if(!window||flags&~WINDOW_QUERY_BY_ID){errno=EINVAL;return -1;}
	if(!gui_window_client_is_open(client)){errno=EBADF;return -1;}
	if((flags&WINDOW_QUERY_BY_ID)&&client->manager_target_id==id)birth=client->manager_target_birth;
	if(!generation&&!birth){
		if(gui_window_client_manager_status(client,&status)<0)return -1;
		generation=status.generation;
	}
	gui_window_args(client,&args);
	gui_window_args_target(&args,(flags&WINDOW_QUERY_BY_ID)!=0,index,id);
	if(generation)gui_window_arg_int(&args,"generation",(int64_t)generation);
	if(birth)gui_window_arg_int(&args,"birth",(int64_t)birth);
	if(gui_window_call_parse(client,"ManagerWindow",&args,gui_window_parse_manager_window,&result)<0)return -1;
	*window=result;
	return 0;
}

int gui_window_client_manager_window(
	gui_window_client*client,uint32_t flags,uint32_t index,uint32_t id,
	uint64_t generation,gui_window_manager_window*window
){
	/* A scene the caller did not name may move while its window is read, or the window be in use: ask again. */
	for(unsigned tries=0;;tries++){
		int r=gui_window_query_window(client,flags,index,id,generation,window);
		if(!r||errno!=EAGAIN||generation||!(flags&WINDOW_QUERY_BY_ID)||
			tries>=GUI_WINDOW_QUERY_RETRIES)return r;
		usleep(1000);
	}
}

static int gui_window_target_birth(gui_window_client*client,uint32_t id,uint64_t generation,uint64_t*birth){
	gui_window_manager_window target;
	if(client->manager_target_id==id&&client->manager_target_birth){
		*birth=client->manager_target_birth;
		return 0;
	}
	/* Whoever makes the action tries it again as a whole. */
	if(gui_window_query_window(client,WINDOW_QUERY_BY_ID,0,id,generation,&target)<0)return -1;
	if(!target.birth){errno=EPROTO;return -1;}
	*birth=target.birth;
	return 0;
}

/* Begins a manager action on window id; its own arguments follow, and gui_window_manager_act makes it. */
static int gui_window_manager_action(
	gui_window_client*client,ipcbus_writer*args,const char*action,uint32_t id,uint64_t cookie
){
	uint64_t birth;
	bool input_action=!strcmp(action,"injectKey")||!strcmp(action,"imeArm")||
		!strcmp(action,"imeDisarm")||!strcmp(action,"imeKey");
	if(!input_action&&gui_window_target_birth(client,id,0,&birth)<0)return -1;
	gui_window_args(client,args);
	ipcbus_write_key(args,"action");
	ipcbus_write_string(args,action);
	gui_window_arg_int(args,"id",id);
	if(!input_action)gui_window_arg_int(args,"birth",(int64_t)birth);
	if(cookie)gui_window_arg_int(args,"cookie",(int64_t)cookie);
	return 0;
}

static int gui_window_manager_act(gui_window_client*client,ipcbus_writer*args){
	return gui_window_call_plain(client,"ManagerAction",args);
}

/* The size of an image of width by height in format, stride without padding. */
static int gui_window_image_size(uint32_t width,uint32_t height,uint32_t format,uint64_t*size){
	unsigned bytes;
	switch(format){
	case WINDOW_FORMAT_RGB565:case WINDOW_FORMAT_BGR565:bytes=2;break;
	case WINDOW_FORMAT_RGB888:case WINDOW_FORMAT_BGR888:bytes=3;break;
	case WINDOW_FORMAT_ARGB8888:case WINDOW_FORMAT_ABGR8888:
	case WINDOW_FORMAT_BGRA8888:case WINDOW_FORMAT_RGBA8888:bytes=4;break;
	default:errno=ENOTSUP;return -1;
	}
	*size=(uint64_t)width*height*bytes;
	return 0;
}

/* A snapshot into the shared memory fd names, capacity bytes from its start; expected is its size. */
static int gui_window_client_snapshot_into(
	gui_window_client*client,uint32_t id,uint64_t generation,
	uint32_t width,uint32_t height,uint32_t format,int fd,size_t capacity,
	uint64_t*expected,gui_window_snapshot*result
){
	gui_window_snapshot snapshot={.id=id,.format=format,.width=width,.height=height};
	gui_window_answer answer;
	ipcbus_writer args;
	uint64_t stride=0,birth;
	void*shared;
	int r;
	if(!id||id==WINDOW_UAPI_ID_AUTO||!width||!height){errno=EINVAL;return -1;}
	if(width>WINDOW_MANAGER_SNAPSHOT_MAX_WIDTH||height>WINDOW_MANAGER_SNAPSHOT_MAX_HEIGHT||
		(uint64_t)width*height>WINDOW_MANAGER_SNAPSHOT_MAX_PIXELS){errno=E2BIG;return -1;}
	if(gui_window_image_size(width,height,format,expected)<0)return -1;
	if(*expected>capacity){errno=ENOSPC;return -1;}
	if(!gui_window_client_is_open(client)){errno=EBADF;return -1;}
	if(client->caps_valid&&!(client->caps.features&WINDOW_FEATURE_MANAGER_SNAPSHOT)){
		errno=ENOTSUP;
		return -1;
	}
	if(gui_window_target_birth(client,id,generation,&birth)<0)return -1;
	if(fd<0&&gui_window_client_scratch(client,(size_t)*expected,&shared)<0)return -1;
	gui_window_args(client,&args);
	gui_window_arg_int(&args,"id",id);
	gui_window_arg_int(&args,"width",width);
	gui_window_arg_int(&args,"height",height);
	gui_window_arg_int(&args,"format",format);
	if(generation)gui_window_arg_int(&args,"generation",(int64_t)generation);
	gui_window_arg_int(&args,"birth",(int64_t)birth);
	ipcbus_write_key(&args,"pixels");
	ipcbus_write_shm(&args,fd>=0?fd:client->scratch.fd,0,*expected,true);
	if((r=gui_window_call_open(client,"ManagerSnapshot",&args,&answer))==0&&(
		!gui_window_get_uint(answer.value,"stride",UINT32_MAX,&stride)||
		!gui_window_get_uint(answer.value,"copied",*expected,&snapshot.copied)||
		!gui_window_get_uint(answer.value,"frame",UINT64_MAX,&snapshot.frame)||
		!gui_window_get_uint(answer.value,"generation",UINT64_MAX,&snapshot.generation)||
		stride!=*expected/height||snapshot.copied!=*expected
	)){
		errno=EPROTO;
		r=-1;
	}
	gui_window_answer_release(client,&answer);
	if(r<0)return -1;
	snapshot.stride=(uint32_t)stride;
	if(result)*result=snapshot;
	return 0;
}

int gui_window_client_manager_snapshot(
	gui_window_client*client,uint32_t id,uint64_t generation,
	uint32_t width,uint32_t height,uint32_t format,void*buffer,size_t capacity,
	gui_window_snapshot*result
){
	uint64_t expected;
	if(!buffer){errno=EINVAL;return -1;}
	if(gui_window_client_snapshot_into(
		client,id,generation,width,height,format,-1,capacity,&expected,result
	)<0)return -1;
	memcpy(buffer,client->scratch_mapping,(size_t)expected);
	return 0;
}

int gui_window_client_manager_snapshot_shared(
	gui_window_client*client,uint32_t id,uint64_t generation,
	uint32_t width,uint32_t height,uint32_t format,int fd,size_t capacity,
	gui_window_snapshot*result
){
	uint64_t expected;
	if(fd<0){errno=EBADF;return -1;}
	return gui_window_client_snapshot_into(
		client,id,generation,width,height,format,fd,capacity,&expected,result
	);
}

/* The output into the shared memory fd names, capacity bytes; with fd -1 only its size. */
static int gui_window_client_capture_into(
	gui_window_client*client,uint32_t format,int fd,size_t capacity,gui_window_capture*result
){
	gui_window_capture capture={.format=format};
	gui_window_answer answer;
	ipcbus_writer args;
	uint64_t size=0;
	int r;
	if(!result){errno=EINVAL;return -1;}
	if(!gui_window_client_is_open(client)){errno=EBADF;return -1;}
	if(client->caps_valid&&!(client->caps.features&WINDOW_FEATURE_MANAGER_CAPTURE)){
		errno=ENOTSUP;
		return -1;
	}
	if(fd>=0&&!capacity){errno=ENOSPC;return -1;}
	gui_window_args(client,&args);
	gui_window_arg_int(&args,"format",format);
	if(fd>=0){
		ipcbus_write_key(&args,"pixels");
		ipcbus_write_shm(&args,fd,0,capacity,true);
	}
	if((r=gui_window_call_open(client,"ManagerCapture",&args,&answer))==0){
		if(!gui_window_get_u32(answer.value,"width",&capture.width)||
			!gui_window_get_u32(answer.value,"height",&capture.height)||
			!gui_window_get_u32(answer.value,"stride",&capture.stride)||
			!capture.width||!capture.height||capture.stride<capture.width){errno=EPROTO;r=-1;}
		else{
			size=(uint64_t)capture.stride*capture.height;
			if(fd>=0&&(!gui_window_get_uint(answer.value,"copied",UINT64_MAX,&capture.copied)||
				capture.copied!=size||size>capacity)){errno=EPROTO;r=-1;}
		}
	}
	gui_window_answer_release(client,&answer);
	if(r<0)return -1;
	*result=capture;
	return 0;
}

int gui_window_client_manager_capture(
	gui_window_client*client,uint32_t format,void*buffer,size_t capacity,
	gui_window_capture*result
){
	void*shared;
	if(!buffer)return gui_window_client_capture_into(client,format,-1,0,result);
	if(!gui_window_client_is_open(client)){errno=EBADF;return -1;}
	if(!capacity){errno=ENOSPC;return -1;}
	if(gui_window_client_scratch(client,capacity,&shared)<0)return -1;
	if(gui_window_client_capture_into(client,format,client->scratch.fd,capacity,result)<0)return -1;
	memcpy(buffer,shared,(size_t)result->copied);
	return 0;
}

int gui_window_client_manager_capture_shared(
	gui_window_client*client,uint32_t format,int fd,size_t capacity,gui_window_capture*result
){
	if(fd<0){errno=EBADF;return -1;}
	return gui_window_client_capture_into(client,format,fd,capacity,result);
}

int gui_window_client_manager_activate(
	gui_window_client*client,uint32_t id,bool activate_desktop,uint64_t cookie
){
	ipcbus_writer args;
	if(gui_window_manager_action(client,&args,"activate",id,cookie)<0)return -1;
	gui_window_arg_bool(&args,"desktop",activate_desktop);
	return gui_window_manager_act(client,&args);
}

int gui_window_client_manager_focus(
	gui_window_client*client,uint32_t id,bool activate_desktop,uint64_t cookie
){
	ipcbus_writer args;
	if(gui_window_manager_action(client,&args,"focus",id,cookie)<0)return -1;
	gui_window_arg_bool(&args,"desktop",activate_desktop);
	return gui_window_manager_act(client,&args);
}

int gui_window_client_manager_activity(
	gui_window_client*client,uint32_t id,uint64_t generation,bool visible,bool focused
){
	ipcbus_writer args;
	if(gui_window_manager_action(client,&args,"activity",id,0)<0)return -1;
	gui_window_arg_int(&args,"generation",(int64_t)generation);
	gui_window_arg_bool(&args,"visible",visible);
	gui_window_arg_bool(&args,"focused",focused);
	return gui_window_manager_act(client,&args);
}

int gui_window_client_manager_move(
	gui_window_client*client,uint32_t id,int64_t x,int64_t y,uint64_t cookie
){
	return gui_window_client_manager_move_deferred(client,id,x,y,cookie,false);
}

int gui_window_client_manager_set_modal(gui_window_client*client,uint32_t id,bool modal,uint64_t cookie){
	ipcbus_writer args;
	if(gui_window_manager_action(client,&args,"setModal",id,cookie)<0)return -1;
	gui_window_arg_bool(&args,"modal",modal);
	return gui_window_manager_act(client,&args);
}

int gui_window_client_manager_set_locked(gui_window_client*client,uint32_t id,bool locked,uint64_t cookie){
	ipcbus_writer args;
	if(gui_window_manager_action(client,&args,"setLocked",id,cookie)<0)return -1;
	gui_window_arg_bool(&args,"locked",locked);
	return gui_window_manager_act(client,&args);
}

int gui_window_client_manager_set_cursor(gui_window_client*client,uint32_t id,bool cursor,uint64_t cookie){
	ipcbus_writer args;
	if(gui_window_manager_action(client,&args,"setCursor",id,cookie)<0)return -1;
	gui_window_arg_bool(&args,"cursor",cursor);
	return gui_window_manager_act(client,&args);
}

int gui_window_client_manager_move_deferred(
	gui_window_client*client,uint32_t id,int64_t x,int64_t y,uint64_t cookie,
	bool defer
){
	ipcbus_writer args;
	if(gui_window_manager_action(client,&args,"move",id,cookie)<0)return -1;
	gui_window_arg_int(&args,"x",x);
	gui_window_arg_int(&args,"y",y);
	if(defer)gui_window_arg_bool(&args,"defer",true);
	return gui_window_manager_act(client,&args);
}

int gui_window_client_manager_move_opacity(
	gui_window_client*client,uint32_t id,int64_t x,int64_t y,uint8_t opacity,
	uint64_t cookie,bool defer
){
	ipcbus_writer args;
	if(gui_window_manager_action(client,&args,"move",id,cookie)<0)return -1;
	gui_window_arg_int(&args,"x",x);
	gui_window_arg_int(&args,"y",y);
	gui_window_arg_int(&args,"opacity",opacity);
	if(defer)gui_window_arg_bool(&args,"defer",true);
	return gui_window_manager_act(client,&args);
}

int gui_window_client_manager_transform(
	gui_window_client*client,uint32_t id,int64_t x,int64_t y,
	uint32_t width,uint32_t height,uint8_t opacity,uint32_t corner_radius,
	uint64_t cookie,bool defer
){
	ipcbus_writer args;
	if(gui_window_manager_action(client,&args,"move",id,cookie)<0)return -1;
	gui_window_arg_int(&args,"x",x);
	gui_window_arg_int(&args,"y",y);
	gui_window_arg_int(&args,"opacity",opacity);
	gui_window_arg_int(&args,"radius",corner_radius);
	if(width&&height){
		gui_window_arg_int(&args,"width",width);
		gui_window_arg_int(&args,"height",height);
	}
	if(defer)gui_window_arg_bool(&args,"defer",true);
	return gui_window_manager_act(client,&args);
}

int gui_window_client_manager_resize(
	gui_window_client*client,uint32_t id,uint32_t width,uint32_t height,
	uint64_t cookie
){
	ipcbus_writer args;
	if(!width||!height){errno=EINVAL;return -1;}
	if(gui_window_manager_action(client,&args,"resize",id,cookie)<0)return -1;
	gui_window_arg_int(&args,"width",width);
	gui_window_arg_int(&args,"height",height);
	return gui_window_manager_act(client,&args);
}

int gui_window_client_manager_set_border(
	gui_window_client*client,uint32_t id,uint32_t width,uint32_t argb,
	uint64_t cookie
){
	ipcbus_writer args;
	if(gui_window_manager_action(client,&args,"setBorder",id,cookie)<0)return -1;
	gui_window_arg_int(&args,"width",width);
	gui_window_arg_int(&args,"argb",argb);
	return gui_window_manager_act(client,&args);
}

int gui_window_client_manager_set_opacity(
	gui_window_client*client,uint32_t id,uint8_t opacity,uint64_t cookie
){
	ipcbus_writer args;
	if(gui_window_manager_action(client,&args,"setOpacity",id,cookie)<0)return -1;
	gui_window_arg_int(&args,"opacity",opacity);
	return gui_window_manager_act(client,&args);
}

int gui_window_client_manager_set_desktop(
	gui_window_client*client,uint32_t id,uint32_t desktop_id,uint64_t cookie
){
	ipcbus_writer args;
	if(gui_window_manager_action(client,&args,"setDesktop",id,cookie)<0)return -1;
	gui_window_arg_int(&args,"desktop",desktop_id);
	return gui_window_manager_act(client,&args);
}

int gui_window_client_manager_restack(
	gui_window_client*client,uint32_t id,uint32_t operation,uint64_t cookie
){
	ipcbus_writer args;
	if(operation!=WINDOW_RESTACK_RAISE&&operation!=WINDOW_RESTACK_LOWER){errno=EINVAL;return -1;}
	if(gui_window_manager_action(
		client,&args,operation==WINDOW_RESTACK_RAISE?"raise":"lower",id,cookie
	)<0)return -1;
	return gui_window_manager_act(client,&args);
}

int gui_window_client_manager_set_visible(
	gui_window_client*client,uint32_t id,bool visible,uint64_t cookie
){
	ipcbus_writer args;
	if(gui_window_manager_action(client,&args,"setVisible",id,cookie)<0)return -1;
	gui_window_arg_bool(&args,"visible",visible);
	return gui_window_manager_act(client,&args);
}

int gui_window_client_manager_close_window(
	gui_window_client*client,uint32_t id
){
	ipcbus_writer args;
	if(gui_window_manager_action(client,&args,"close",id,0)<0)return -1;
	return gui_window_manager_act(client,&args);
}

int gui_window_client_manager_request_close(
	gui_window_client*client,uint32_t id
){
	ipcbus_writer args;
	if(gui_window_manager_action(client,&args,"requestClose",id,0)<0)return -1;
	return gui_window_manager_act(client,&args);
}

int gui_window_client_manager_inject_key(
	gui_window_client*client,uint32_t window_id,uint64_t focus_serial,uint32_t keycode,bool pressed,
	uint64_t cookie
){
	ipcbus_writer args;
	if(gui_window_manager_action(client,&args,"injectKey",window_id,cookie)<0)return -1;
	gui_window_arg_int(&args,"focusSerial",focus_serial);
	gui_window_arg_int(&args,"code",keycode);
	gui_window_arg_bool(&args,"pressed",pressed);
	return gui_window_manager_act(client,&args);
}

static void gui_window_ime_target(
	ipcbus_writer*args,uint64_t focus_serial,uint64_t field,uint64_t generation
){
	gui_window_arg_int(args,"focusSerial",focus_serial);
	gui_window_arg_int(args,"field",field);
	gui_window_arg_int(args,"generation",generation);
}

int gui_window_client_manager_ime_arm(
	gui_window_client*client,uint32_t window_id,uint64_t focus_serial,
	uint64_t field,uint64_t generation,uint32_t overlay
){
	ipcbus_writer args;
	if(gui_window_manager_action(client,&args,"imeArm",window_id,0)<0)return -1;
	gui_window_ime_target(&args,focus_serial,field,generation);
	gui_window_arg_int(&args,"overlay",overlay);
	gui_window_arg_bool(&args,"ready",true);
	ipcbus_write_key(&args,"route");
	ipcbus_write_string(&args,"none");
	return gui_window_manager_act(client,&args);
}

int gui_window_client_manager_ime_disarm(
	gui_window_client*client,uint32_t window_id,uint64_t generation
){
	ipcbus_writer args;
	if(gui_window_manager_action(client,&args,"imeDisarm",window_id,0)<0)return -1;
	gui_window_arg_int(&args,"generation",generation);
	return gui_window_manager_act(client,&args);
}

int gui_window_client_manager_ime_key(
	gui_window_client*client,uint32_t window_id,uint64_t focus_serial,
	uint64_t field,uint64_t generation,uint32_t code,bool shift
){
	ipcbus_writer args;
	if(gui_window_manager_action(client,&args,"imeKey",window_id,0)<0)return -1;
	gui_window_ime_target(&args,focus_serial,field,generation);
	gui_window_arg_int(&args,"code",code);
	gui_window_arg_bool(&args,"shift",shift);
	return gui_window_manager_act(client,&args);
}

int gui_window_client_manager_send_input(
	gui_window_client*client,uint32_t window_id,uint32_t source_kind,
	uint16_t source_bustype,uint16_t source_vendor,uint16_t source_product,
	uint16_t source_version,uint16_t input_type,uint16_t input_code,
	int32_t input_value,uint64_t timestamp_ms,uint64_t sequence,uint64_t cookie
){
	ipcbus_writer args;
	if((source_kind!=WINDOW_INPUT_SOURCE_GAMEPAD&&
		source_kind!=WINDOW_INPUT_SOURCE_TOUCHSCREEN&&
		source_kind!=WINDOW_INPUT_SOURCE_TOUCHPAD)||
		(input_type!=EV_SYN&&input_type!=EV_KEY&&input_type!=EV_ABS&&
			input_type!=EV_REL)||
		timestamp_ms>INT64_MAX||sequence>INT64_MAX){errno=EINVAL;return -1;}
	if(input_type==EV_SYN&&(input_code>SYN_MAX||input_value!=0)){
		errno=EINVAL;
		return -1;
	}
	if(input_type==EV_KEY&&(input_code>KEY_MAX||input_value<0||input_value>2)){
		errno=EINVAL;
		return -1;
	}
	if(input_type==EV_ABS&&input_code>ABS_MAX){errno=EINVAL;return -1;}
	if(input_type==EV_REL&&(
		source_kind!=WINDOW_INPUT_SOURCE_TOUCHPAD||input_code>REL_MAX
	)){errno=EINVAL;return -1;}
	if(gui_window_manager_action(client,&args,"injectInput",window_id,cookie)<0)
		return -1;
	gui_window_arg_int(&args,"sourceKind",source_kind);
	gui_window_arg_int(&args,"sourceBustype",source_bustype);
	gui_window_arg_int(&args,"sourceVendor",source_vendor);
	gui_window_arg_int(&args,"sourceProduct",source_product);
	gui_window_arg_int(&args,"sourceVersion",source_version);
	gui_window_arg_int(&args,"inputType",input_type);
	gui_window_arg_int(&args,"inputCode",input_code);
	gui_window_arg_int(&args,"inputValue",input_value);
	gui_window_arg_int(&args,"timestampMs",(int64_t)timestamp_ms);
	gui_window_arg_int(&args,"sequence",(int64_t)sequence);
	return gui_window_manager_act(client,&args);
}

int gui_window_client_manager_cancel_touches(gui_window_client*client,uint32_t window_id,uint64_t cookie){
	ipcbus_writer args;
	if(gui_window_manager_action(client,&args,"cancelTouches",window_id,cookie)<0)return -1;
	return gui_window_manager_act(client,&args);
}

int gui_window_client_manager_touchpad(
	gui_window_client*client,uint16_t source_bustype,uint16_t source_vendor,
	uint16_t source_product,uint16_t source_version,bool grabbed
){
	ipcbus_writer args;
	if(!gui_window_client_is_open(client)){errno=EBADF;return -1;}
	gui_window_args(client,&args);
	gui_window_arg_int(&args,"sourceBustype",source_bustype);
	gui_window_arg_int(&args,"sourceVendor",source_vendor);
	gui_window_arg_int(&args,"sourceProduct",source_product);
	gui_window_arg_int(&args,"sourceVersion",source_version);
	gui_window_arg_bool(&args,"grabbed",grabbed);
	return gui_window_call_open(client,"ManagerTouchpad",&args,NULL);
}

/* --------------------------------------------------- accessibility */

static int gui_window_client_require_accessibility(gui_window_client*client){
	if(!gui_window_client_is_open(client)){errno=EBADF;return -1;}
	if(client->caps_valid&&!(client->caps.features&WINDOW_FEATURE_ACCESSIBILITY)){
		errno=ENOTSUP;
		return -1;
	}
	return 0;
}

static bool gui_window_utf8_valid(const char*text,size_t length){
	size_t offset=0;
	if(length&&!text)return false;
	while(offset<length){
		size_t used;
		uint32_t code;
		if(!text[offset]||gui_utf8_decode(text+offset,length-offset,&used,&code)<0)return false;
		offset+=used;
	}
	return true;
}

static int gui_window_accessibility_add_text(
	const char*value,size_t length,size_t*total
){
	if(length&&!value){errno=EINVAL;return -1;}
	if(length>UINT32_MAX||length>WINDOW_ACCESSIBILITY_TEXT_MAX||
		*total>WINDOW_ACCESSIBILITY_TEXT_MAX-length){
		errno=E2BIG;
		return -1;
	}
	*total+=length;
	return 0;
}

static int gui_window_accessibility_copy_text(
	char*text,size_t capacity,size_t*offset,const char*value,size_t length,
	uint32_t*start
){
	if(*offset>capacity||*offset>UINT32_MAX||length>capacity-*offset){errno=EOVERFLOW;return -1;}
	*start=(uint32_t)*offset;
	if(length)memcpy(text+*offset,value,length);
	*offset+=length;
	return 0;
}

int gui_window_client_accessibility_set(
	gui_window_client*client,const gui_accessibility_tree*tree,uint64_t*generation
){
	struct window_accessibility_node*packed_nodes=NULL;
	char*packed_text=NULL;
	ipcbus_writer args;
	size_t text_length=0,offset=0;
	uint64_t result=0;
	int r;
	if(!tree||tree->count>tree->capacity||tree->count>WINDOW_ACCESSIBILITY_NODE_MAX||
		(tree->count&&!tree->nodes)){errno=EINVAL;return -1;}
	if(gui_window_client_require_window(client)<0||
		gui_window_client_require_accessibility(client)<0)return -1;
	for(size_t index=0;index<tree->count;index++){
		const gui_accessibility_node*node=&tree->nodes[index];
		if(node->id==GUI_ACCESSIBILITY_ID_NONE||node->role>=GUI_ACCESSIBILITY_ROLE_COUNT||
			node->state&~UINT32_C(0x000003ff)||
			node->actions&~((UINT32_C(1)<<GUI_ACCESSIBILITY_ACTION_COUNT)-1U)||
			(node->numeric&&(node->value_minimum>node->value_maximum||
				node->value_now<node->value_minimum||node->value_now>node->value_maximum||
				node->value_step<=0))||
			(!node->numeric&&(node->value_now||node->value_minimum||node->value_maximum||node->value_step))){
			errno=EINVAL;
			return -1;
		}
		if((node->name_length&&(!node->name||
			!gui_window_utf8_valid(node->name,node->name_length)))||
			(node->value_length&&!gui_window_utf8_valid(node->value,node->value_length))||
			(node->description_length&&
				!gui_window_utf8_valid(node->description,node->description_length))){
			errno=EILSEQ;
			return -1;
		}
		if(gui_window_accessibility_add_text(node->name,node->name_length,&text_length)<0||
			gui_window_accessibility_add_text(node->value,node->value_length,&text_length)<0||
			gui_window_accessibility_add_text(
				node->description,node->description_length,&text_length
			)<0)return -1;
	}
	if(tree->count&&!(packed_nodes=calloc(tree->count,sizeof(*packed_nodes))))return -1;
	if(text_length&&!(packed_text=malloc(text_length))){free(packed_nodes);return -1;}
	for(size_t index=0;index<tree->count;index++){
		const gui_accessibility_node*source=&tree->nodes[index];
		struct window_accessibility_node*node=&packed_nodes[index];
		node->id=source->id,node->parent_id=source->parent_id;
		node->role=(uint32_t)source->role,node->state=source->state;
		node->actions=source->actions,node->flags=source->numeric?WINDOW_ACCESSIBILITY_NODE_NUMERIC:0;
		node->x=source->frame.x,node->y=source->frame.y;
		node->width=source->frame.width,node->height=source->frame.height;
		node->value_now=source->value_now,node->value_minimum=source->value_minimum;
		node->value_maximum=source->value_maximum,node->value_step=source->value_step;
		r=gui_window_accessibility_copy_text(
			packed_text,text_length,&offset,source->name,source->name_length,&node->name_offset
		);
		if(r<0)goto out;
		node->name_length=(uint32_t)source->name_length;
		r=gui_window_accessibility_copy_text(
			packed_text,text_length,&offset,source->value,source->value_length,&node->value_offset
		);
		if(r<0)goto out;
		node->value_length=(uint32_t)source->value_length;
		r=gui_window_accessibility_copy_text(
			packed_text,text_length,&offset,source->description,source->description_length,
			&node->description_offset
		);
		if(r<0)goto out;
		node->description_length=(uint32_t)source->description_length;
	}
	gui_window_args(client,&args);
	ipcbus_write_key(&args,"nodes");
	ipcbus_write_blob(&args,packed_nodes,tree->count*sizeof(*packed_nodes));
	ipcbus_write_key(&args,"text");
	ipcbus_write_blob(&args,packed_text,text_length);
	if((r=gui_window_call_parse(client,"AccessibilitySet",&args,gui_window_parse_generation,&result))==0&&generation)
		*generation=result;
out:
	free(packed_nodes);
	free(packed_text);
	return r;
}

static bool gui_window_parse_accessibility_status(ipcbus_view value,void*result){
	gui_window_accessibility_status*status=result;
	bool claimed;
	if(!gui_window_get_bool(value,"claimed",&claimed)||
		!gui_window_get_uint(value,"generation",UINT64_MAX,&status->generation)||
		!gui_window_get_u32(value,"windows",&status->window_count)||!status->generation)return false;
	status->flags=claimed?WINDOW_ACCESSIBILITY_OWNER_CLAIMED:0;
	return true;
}

static int gui_window_client_accessibility_owner(
	gui_window_client*client,const char*method,gui_window_accessibility_status*status
){
	gui_window_accessibility_status result={0};
	ipcbus_writer args;
	if(gui_window_client_require_accessibility(client)<0)return -1;
	gui_window_args(client,&args);
	if(gui_window_call_parse(client,method,&args,gui_window_parse_accessibility_status,&result)<0)return -1;
	client->accessibility_claimed=(result.flags&WINDOW_ACCESSIBILITY_OWNER_CLAIMED)!=0;
	if(status)*status=result;
	return 0;
}

int gui_window_client_accessibility_claim(
	gui_window_client*client,gui_window_accessibility_status*status
){
	return gui_window_client_accessibility_owner(client,"AccessibilityClaim",status);
}

int gui_window_client_accessibility_release(gui_window_client*client){
	ipcbus_writer args;
	if(gui_window_client_require_accessibility(client)<0)return -1;
	gui_window_args(client,&args);
	if(gui_window_call_plain(client,"AccessibilityRelease",&args)<0)return -1;
	client->accessibility_claimed=false;
	return 0;
}

int gui_window_client_accessibility_status(
	gui_window_client*client,gui_window_accessibility_status*status
){
	if(!status){errno=EINVAL;return -1;}
	return gui_window_client_accessibility_owner(client,"AccessibilityStatus",status);
}

static bool gui_window_parse_accessibility_window(ipcbus_view value,void*result){
	gui_window_accessibility_window*window=result;
	return gui_window_get_u32(value,"index",&window->index)&&
		gui_window_get_u32(value,"id",&window->id)&&
		gui_window_get_s32(value,"pid",&window->owner_pid)&&
		gui_window_get_uint(value,"generation",UINT64_MAX,&window->generation)&&
		gui_window_get_uint(value,"snapshotGeneration",UINT64_MAX,&window->snapshot_generation)&&
		gui_window_get_uint(value,"nodes",WINDOW_ACCESSIBILITY_NODE_MAX,&window->node_count)&&
		gui_window_get_uint(value,"textLength",WINDOW_ACCESSIBILITY_TEXT_MAX,&window->text_length)&&
		window->generation;
}

int gui_window_client_accessibility_window(
	gui_window_client*client,uint32_t flags,uint32_t index,uint32_t id,
	uint64_t generation,gui_window_accessibility_window*window
){
	gui_window_accessibility_window result={0};
	ipcbus_writer args;
	if(!window||flags&~WINDOW_ACCESSIBILITY_QUERY_BY_ID){errno=EINVAL;return -1;}
	if(gui_window_client_require_accessibility(client)<0)return -1;
	gui_window_args(client,&args);
	gui_window_args_target(&args,(flags&WINDOW_ACCESSIBILITY_QUERY_BY_ID)!=0,index,id);
	if(generation)gui_window_arg_int(&args,"generation",(int64_t)generation);
	if(gui_window_call_parse(
		client,"AccessibilityWindow",&args,gui_window_parse_accessibility_window,&result
	)<0)return -1;
	*window=result;
	return 0;
}

int gui_window_client_accessibility_read(
	gui_window_client*client,uint32_t flags,uint32_t id,
	uint64_t window_generation,uint64_t generation,
	struct window_accessibility_node*nodes,size_t node_capacity,char*text,
	size_t text_capacity,gui_window_accessibility_read*result
){
	gui_window_accessibility_read read={0};
	gui_window_answer answer;
	ipcbus_writer args;
	size_t node_bytes,text_offset;
	void*shared=NULL;
	int r,saved=0;
	if(!result||flags&~WINDOW_ACCESSIBILITY_QUERY_BY_ID||!window_generation||!generation||
		node_capacity>WINDOW_ACCESSIBILITY_NODE_MAX||text_capacity>WINDOW_ACCESSIBILITY_TEXT_MAX||
		(node_capacity&&!nodes)||(text_capacity&&!text)){errno=EINVAL;return -1;}
	if(gui_window_client_require_accessibility(client)<0)return -1;
	node_bytes=node_capacity*sizeof(*nodes);
	/* Both in the scratch memory, the text after the nodes. */
	text_offset=(node_bytes+7U)&~(size_t)7U;
	if((node_bytes||text_capacity)&&gui_window_client_scratch(client,text_offset+text_capacity,&shared)<0)return -1;
	gui_window_args(client,&args);
	gui_window_args_target(&args,(flags&WINDOW_ACCESSIBILITY_QUERY_BY_ID)!=0,id,id);
	gui_window_arg_int(&args,"windowGeneration",(int64_t)window_generation);
	gui_window_arg_int(&args,"generation",(int64_t)generation);
	if(node_bytes)gui_window_arg_scratch(client,&args,"nodes",0,node_bytes);
	if(text_capacity)gui_window_arg_scratch(client,&args,"text",text_offset,text_capacity);
	if((r=gui_window_call_open(client,"AccessibilityRead",&args,&answer))<0){
		saved=errno;
		if(saved!=ENOSPC&&saved!=EAGAIN){
			gui_window_answer_release(client,&answer);
			errno=saved;
			return -1;
		}
	}
	if(!gui_window_get_u32(answer.value,"id",&read.id)||
		!gui_window_get_uint(answer.value,"windowGeneration",UINT64_MAX,&read.window_generation)||
		!gui_window_get_uint(answer.value,"generation",UINT64_MAX,&read.generation)||
		!gui_window_get_uint(answer.value,"nodeCount",WINDOW_ACCESSIBILITY_NODE_MAX,&read.node_count)||
		!gui_window_get_uint(answer.value,"textLength",WINDOW_ACCESSIBILITY_TEXT_MAX,&read.text_length)||
		((flags&WINDOW_ACCESSIBILITY_QUERY_BY_ID)&&read.id!=id)||!read.generation){
		gui_window_answer_release(client,&answer);
		if(saved==EAGAIN){errno=saved;return -1;}
		errno=EPROTO;
		return -1;
	}
	gui_window_answer_release(client,&answer);
	if(!r){
		if(read.node_count)memcpy(nodes,shared,(size_t)read.node_count*sizeof(*nodes));
		if(read.text_length)memcpy(text,(uint8_t*)shared+text_offset,(size_t)read.text_length);
	}
	*result=read;
	if(saved){errno=saved;return -1;}
	return 0;
}

int gui_window_client_accessibility_action(
	gui_window_client*client,uint32_t id,uint64_t window_generation,
	uint64_t generation,uint64_t node_id,
	gui_accessibility_action action,int64_t value,uint64_t cookie
){
	ipcbus_writer args;
	if(action>=GUI_ACCESSIBILITY_ACTION_COUNT||!window_generation||!generation||!node_id){errno=EINVAL;return -1;}
	if(gui_window_client_require_accessibility(client)<0)return -1;
	gui_window_args(client,&args);
	gui_window_arg_int(&args,"id",id);
	gui_window_arg_int(&args,"windowGeneration",(int64_t)window_generation);
	gui_window_arg_int(&args,"generation",(int64_t)generation);
	gui_window_arg_int(&args,"node",(int64_t)node_id);
	gui_window_arg_int(&args,"action",(int64_t)action);
	gui_window_arg_int(&args,"value",value);
	gui_window_arg_int(&args,"cookie",(int64_t)cookie);
	return gui_window_call_plain(client,"AccessibilityAction",&args);
}
