/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"emulated-input.h"
#include<errno.h>
#include<ipcbus.h>
#include<limits.h>
#include<linux/input-event-codes.h>
#include<pthread.h>
#include<signal.h>
#include<stdatomic.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<poll.h>
#include<sys/capability.h>
#include<sys/eventfd.h>
#include<sys/prctl.h>
#include<time.h>
#include<unistd.h>

/* ------------------------------------------------------------ expansion */

static int step_push(emulated_input_step*steps,size_t capacity,size_t*count,
	enum emulated_input_op op,int32_t x,int32_t y,unsigned ms){
	if(*count>=capacity){
		errno=E2BIG;
		return -1;
	}
	steps[(*count)++]=(emulated_input_step){.op=op,.x=x,.y=y,.ms=ms};
	return 0;
}

int emulated_input_expand_tap(emulated_input_step*steps,size_t capacity,
	int32_t x,int32_t y){
	size_t count=0;
	if(!steps){
		errno=EINVAL;
		return -1;
	}
	if(step_push(steps,capacity,&count,EMULATED_INPUT_OP_DOWN,x,y,0)||
	   step_push(steps,capacity,&count,EMULATED_INPUT_OP_WAIT,0,0,
		EMULATED_INPUT_TAP_MS)||
	   step_push(steps,capacity,&count,EMULATED_INPUT_OP_UP,0,0,0))return -1;
	return (int)count;
}

int emulated_input_expand_swipe(emulated_input_step*steps,size_t capacity,
	int32_t x1,int32_t y1,int32_t x2,int32_t y2,unsigned ms){
	size_t count=0;
	unsigned moves;
	if(!steps||ms<EMULATED_INPUT_FRAME_MS||ms>EMULATED_INPUT_SWIPE_MAX_MS){
		errno=EINVAL;
		return -1;
	}
	moves=ms/EMULATED_INPUT_FRAME_MS;
	if(step_push(steps,capacity,&count,EMULATED_INPUT_OP_DOWN,x1,y1,0))return -1;
	for(unsigned index=1;index<=moves;index++){
		int32_t x=(int32_t)(x1+((int64_t)x2-x1)*index/moves);
		int32_t y=(int32_t)(y1+((int64_t)y2-y1)*index/moves);
		if(step_push(steps,capacity,&count,EMULATED_INPUT_OP_WAIT,0,0,
			EMULATED_INPUT_FRAME_MS)||
		   step_push(steps,capacity,&count,EMULATED_INPUT_OP_MOVE,x,y,0))
			return -1;
	}
	if(step_push(steps,capacity,&count,EMULATED_INPUT_OP_UP,0,0,0))return -1;
	return (int)count;
}

/* -------------------------------------------------------------- parsing */

/* Comma separated integers, nothing else; returns how many, or -1. */
static int parse_numbers(const char*text,int64_t*values,size_t capacity){
	size_t count=0;
	if(!text||!text[0]){
		errno=EINVAL;
		return -1;
	}
	for(;;){
		char*end;
		long long value;
		if(count>=capacity||!(text[0]=='-'||(text[0]>='0'&&text[0]<='9')))
			goto invalid;
		errno=0;
		value=strtoll(text,&end,10);
		if(errno||end==text||value<INT32_MIN||value>INT32_MAX)goto invalid;
		values[count++]=value;
		if(!*end)return (int)count;
		if(*end!=',')goto invalid;
		text=end+1;
	}
invalid:
	errno=EINVAL;
	return -1;
}

int emulated_input_parse_tap(const char*text,int32_t*x,int32_t*y){
	int64_t values[2];
	if(!x||!y||parse_numbers(text,values,2)!=2){
		errno=EINVAL;
		return -1;
	}
	*x=(int32_t)values[0];
	*y=(int32_t)values[1];
	return 0;
}

int emulated_input_parse_swipe(const char*text,int32_t*x1,int32_t*y1,
	int32_t*x2,int32_t*y2,unsigned*ms){
	int64_t values[5];
	int count;
	if(!x1||!y1||!x2||!y2||!ms)goto invalid;
	count=parse_numbers(text,values,5);
	if(count!=4&&count!=5)goto invalid;
	if(count==5&&(values[4]<(int64_t)EMULATED_INPUT_FRAME_MS||
	   values[4]>(int64_t)EMULATED_INPUT_SWIPE_MAX_MS))goto invalid;
	*x1=(int32_t)values[0];
	*y1=(int32_t)values[1];
	*x2=(int32_t)values[2];
	*y2=(int32_t)values[3];
	*ms=count==5?(unsigned)values[4]:EMULATED_INPUT_SWIPE_DEFAULT_MS;
	return 0;
invalid:
	errno=EINVAL;
	return -1;
}

/* --------------------------------------------------------------- frames */

void emulated_input_touch_state_init(emulated_input_touch_state*state){
	if(state)*state=(emulated_input_touch_state){.last_slot=UINT_MAX};
}

static bool event_push(emulated_input_event*events,size_t capacity,size_t*count,
	uint16_t type,uint16_t code,int32_t value){
	if(*count>=capacity)return false;
	events[(*count)++]=(emulated_input_event){type,code,value};
	return true;
}

int emulated_input_step_events(const emulated_input_touch_caps*caps,
	emulated_input_touch_state*state,const emulated_input_step*step,
	emulated_input_event*events,size_t capacity){
	size_t count=0;
	unsigned slot;
	bool multitouch,touching;
	uint16_t x_code,y_code;
	if(!caps||!state||!step||!events){
		errno=EINVAL;
		return -1;
	}
	if(step->op==EMULATED_INPUT_OP_WAIT)return 0;
	multitouch=caps->multitouch;
	slot=step->slot;
	/* A single touch pad has the one finger, and a slotless device too. */
	if(slot>(multitouch&&caps->has_slot?(unsigned)caps->slot_max:0U)||
	   slot>=EMULATED_INPUT_SLOT_MAX){
		errno=EINVAL;
		return -1;
	}
	if(step->op!=EMULATED_INPUT_OP_UP&&
	   (step->x<caps->x_min||step->x>caps->x_max||
	    step->y<caps->y_min||step->y>caps->y_max)){
		errno=EINVAL;
		return -1;
	}
	if((step->op==EMULATED_INPUT_OP_DOWN)==!!(state->held&(1U<<slot))){
		errno=EINVAL;
		return -1;
	}
	x_code=multitouch?ABS_MT_POSITION_X:ABS_X;
	y_code=multitouch?ABS_MT_POSITION_Y:ABS_Y;
	/* Every frame names its slot, whatever the last one addressed. */
	if(multitouch&&caps->has_slot){
		if(!event_push(events,capacity,&count,EV_ABS,ABS_MT_SLOT,(int32_t)slot))
			goto full;
		state->last_slot=slot;
	}
	switch(step->op){
	case EMULATED_INPUT_OP_DOWN:
		if(multitouch&&caps->has_tracking_id){
			int32_t id=(int32_t)(state->next_id%
				(unsigned)(caps->tracking_max>0?caps->tracking_max+1:1));
			state->next_id++;
			if(!event_push(events,capacity,&count,EV_ABS,ABS_MT_TRACKING_ID,id))
				goto full;
		}
		if(!event_push(events,capacity,&count,EV_ABS,x_code,step->x)||
		   !event_push(events,capacity,&count,EV_ABS,y_code,step->y))goto full;
		touching=!state->held;
		state->held|=1U<<slot;
		if(touching&&caps->has_touch_key&&
		   !event_push(events,capacity,&count,EV_KEY,BTN_TOUCH,1))goto full;
		break;
	case EMULATED_INPUT_OP_MOVE:
		if(!event_push(events,capacity,&count,EV_ABS,x_code,step->x)||
		   !event_push(events,capacity,&count,EV_ABS,y_code,step->y))goto full;
		break;
	case EMULATED_INPUT_OP_UP:
		if(multitouch&&caps->has_tracking_id&&
		   !event_push(events,capacity,&count,EV_ABS,ABS_MT_TRACKING_ID,-1))
			goto full;
		state->held&=~(1U<<slot);
		if(!state->held&&caps->has_touch_key&&
		   !event_push(events,capacity,&count,EV_KEY,BTN_TOUCH,0))goto full;
		break;
	default:
		errno=EINVAL;
		return -1;
	}
	if(!event_push(events,capacity,&count,EV_SYN,SYN_REPORT,0))goto full;
	return (int)count;
full:
	errno=E2BIG;
	return -1;
}

static void sleep_ms(unsigned ms){
	struct timespec delay={.tv_sec=ms/1000U,.tv_nsec=(long)(ms%1000U)*1000000L};
	while(nanosleep(&delay,&delay)<0&&errno==EINTR);
}

int emulated_input_gesture_run(emulated_input_client*client,
	const emulated_input_touch_caps*caps,const emulated_input_step*steps,
	size_t count,bool(*alive)(void*opaque),void*opaque){
	emulated_input_touch_state state;
	emulated_input_event events[EMULATED_INPUT_STEP_EVENTS_MAX];
	if(!client||!caps||(!steps&&count)){
		errno=EINVAL;
		return -1;
	}
	uint64_t total=0;
	/* No finger is held longer than the cap, however the script is written. */
	for(size_t index=0;index<count;index++)
		if(steps[index].op==EMULATED_INPUT_OP_WAIT){
			total+=steps[index].ms;
			if(steps[index].ms>EMULATED_INPUT_WAIT_MAX_MS||
			   total>EMULATED_INPUT_GESTURE_MAX_MS){
				errno=EINVAL;
				return -1;
			}
		}
	emulated_input_touch_state_init(&state);
	for(size_t index=0;index<count;index++){
		int length;
		if(alive&&!alive(opaque)){
			errno=ECANCELED;
			return -1;
		}
		if(steps[index].op==EMULATED_INPUT_OP_WAIT){
			sleep_ms(steps[index].ms);
			continue;
		}
		length=emulated_input_step_events(caps,&state,&steps[index],events,
			sizeof(events)/sizeof(events[0]));
		if(length<0||emulated_input_client_send(client,events,(size_t)length)<0)
			return -1;
	}
	return 0;
}

/* -------------------------------------------------------------- service */

static bool view_int32(ipcbus_view value,int32_t*out){
	int64_t number;
	if(!ipcbus_view_int(value,&number)||number<INT32_MIN||number>INT32_MAX)
		return false;
	*out=(int32_t)number;
	return true;
}

/* An array of exactly count integers, or of count..count+1 when optional is set. */
static bool view_numbers(ipcbus_view array,int32_t*out,size_t count,
	size_t optional,size_t*got){
	size_t length=ipcbus_view_count(array);
	if(!array.at||ipcbus_view_type(array)!=IPCBUS_TYPE_ARRAY||length<count||
	   length>count+optional)return false;
	for(size_t index=0;index<length;index++)
		if(!view_int32(ipcbus_view_at(array,index),&out[index]))return false;
	*got=length;
	return true;
}

static int parse_step(ipcbus_view item,emulated_input_step*step){
	const char*op=ipcbus_view_string(ipcbus_view_get(item,"op"),NULL);
	ipcbus_view value;
	int32_t number;
	*step=(emulated_input_step){0};
	if(!item.at||ipcbus_view_type(item)!=IPCBUS_TYPE_MAP||!op)return EINVAL;
	value=ipcbus_view_get(item,"slot");
	if(value.at){
		if(!view_int32(value,&number)||number<0||
		   number>=(int32_t)EMULATED_INPUT_SLOT_MAX)return EINVAL;
		step->slot=(unsigned)number;
	}
	if(!strcmp(op,"down")||!strcmp(op,"move")){
		step->op=op[0]=='d'?EMULATED_INPUT_OP_DOWN:EMULATED_INPUT_OP_MOVE;
		if(!view_int32(ipcbus_view_get(item,"x"),&step->x)||
		   !view_int32(ipcbus_view_get(item,"y"),&step->y))return EINVAL;
	}else if(!strcmp(op,"up"))step->op=EMULATED_INPUT_OP_UP;
	else if(!strcmp(op,"wait")){
		step->op=EMULATED_INPUT_OP_WAIT;
		if(!view_int32(ipcbus_view_get(item,"ms"),&number)||number<0||
		   (unsigned)number>EMULATED_INPUT_WAIT_MAX_MS)return EINVAL;
		step->ms=(unsigned)number;
	}else return EINVAL;
	return 0;
}

/*
 * One of {"tap":[x,y]}, {"swipe":[x1,y1,x2,y2[,ms]]} or {"steps":[...]},
 * and optionally {"device":"/kernel/input/N"}. Returns the step count.
 */
static int parse_request(ipcbus_view request,emulated_input_step*steps,
	const char**device){
	ipcbus_view tap=ipcbus_view_get(request,"tap");
	ipcbus_view swipe=ipcbus_view_get(request,"swipe");
	ipcbus_view list=ipcbus_view_get(request,"steps");
	ipcbus_view named=ipcbus_view_get(request,"device");
	int32_t values[5];
	size_t got;
	int count;
	if(!request.at||ipcbus_view_type(request)!=IPCBUS_TYPE_MAP||
	   !!tap.at+!!swipe.at+!!list.at!=1)return -EINVAL;
	*device=NULL;
	if(named.at&&!(*device=ipcbus_view_string(named,NULL)))return -EINVAL;
	if(tap.at){
		if(!view_numbers(tap,values,2,0,&got))return -EINVAL;
		count=emulated_input_expand_tap(steps,EMULATED_INPUT_STEP_MAX,values[0],
			values[1]);
	}else if(swipe.at){
		unsigned ms=EMULATED_INPUT_SWIPE_DEFAULT_MS;
		if(!view_numbers(swipe,values,4,1,&got))return -EINVAL;
		if(got==5){
			if(values[4]<(int32_t)EMULATED_INPUT_FRAME_MS||
			   values[4]>(int32_t)EMULATED_INPUT_SWIPE_MAX_MS)return -EINVAL;
			ms=(unsigned)values[4];
		}
		count=emulated_input_expand_swipe(steps,EMULATED_INPUT_STEP_MAX,
			values[0],values[1],values[2],values[3],ms);
	}else{
		size_t length=ipcbus_view_count(list);
		if(ipcbus_view_type(list)!=IPCBUS_TYPE_ARRAY||!length||
		   length>EMULATED_INPUT_STEP_MAX)return -EINVAL;
		for(size_t index=0;index<length;index++){
			int r=parse_step(ipcbus_view_at(list,index),&steps[index]);
			if(r)return -r;
		}
		count=(int)length;
	}
	return count<0?-errno:count;
}

bool emulated_input_gesture_caller_allowed(uint32_t uid,unsigned role,
	bool admin_capable){
	/*
	 * Mode 0700 on the method already keeps out everyone but root. A shell has
	 * no role, or the admin one. A service is a root process too, and may
	 * script touch with CAP_SYS_ADMIN, as the method declares no capability of
	 * its own. The manager and accessibility roles may not.
	 */
	if(uid)return false;
	switch(role){
		case AUX_ROLE_NONE:case AUX_ROLE_ADMIN:return true;
		case AUX_ROLE_SERVICE:return admin_capable;
		default:return false;
	}
}

/* The caller of the call at hand is still there, so the gesture goes on. */
static bool gesture_peer_alive(void*opaque){
	const ipcbus_message*message=opaque;
	return !message->tgid||kill(message->tgid,0)==0||errno!=ESRCH;
}

static int32_t gesture_failed(ipcbus_call*call,int error){
	char message[96];
	snprintf(message,sizeof(message),"Gesture: %s",strerror(error));
	(void)ipcbus_reply_error(call,-error,"org.auxos.EmulatedInput.Error",message);
	return 0;
}

static int32_t gesture_on_call(int bus,ipcbus_call*call,
	const ipcbus_message*message,void*opaque){
	emulated_input_step*steps=NULL;
	emulated_input_client client={.bus=-1};
	emulated_input_touch_caps caps;
	ipcbus_writer writer;
	const char*device;
	int count,error=0;
	(void)bus;(void)opaque;
	if(!call)return 0;
	/* Mode 0700 admits root alone; the role rule is applied on top of it. */
	if(!emulated_input_gesture_caller_allowed(message->uid,message->role,
	   ipcbus_peer_capable(message,CAP_SYS_ADMIN)))
		return gesture_failed(call,EACCES);
	if(!(steps=calloc(EMULATED_INPUT_STEP_MAX,sizeof(*steps))))
		return gesture_failed(call,ENOMEM);
	count=parse_request(message->value,steps,&device);
	if(count<0){
		error=-count;
		goto out;
	}
	if(emulated_input_client_open_touch(&client,device,&caps)<0||
	   emulated_input_gesture_run(&client,&caps,steps,(size_t)count,
		   gesture_peer_alive,(void*)message)<0){
		error=errno?errno:EIO;
		goto out;
	}
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"device");
	ipcbus_write_string(&writer,client.device);
	ipcbus_write_key(&writer,"steps");
	ipcbus_write_int(&writer,count);
	ipcbus_write_map_end(&writer);
	(void)ipcbus_reply_writer(call,0,&writer);
	ipcbus_writer_fini(&writer);
out:
	/* Closing the session lifts anything a failed script left down. */
	emulated_input_client_close(&client);
	free(steps);
	return error?gesture_failed(call,error):0;
}

static struct{
	int bus;
	/* Written once to end the wait; the server sleeps on it and the bus alone. */
	int wake;
	pthread_t thread;
	atomic_bool stop;
	atomic_uint wakeups;
	bool running;
}gesture_server={.bus=-1,.wake=-1};

unsigned emulated_input_gesture_server_wakeups(void){
	return atomic_load(&gesture_server.wakeups);
}

static void*gesture_server_main(void*opaque){
	struct pollfd fds[2]={
		{.fd=gesture_server.bus,.events=POLLIN},
		{.fd=gesture_server.wake,.events=POLLIN},
	};
	(void)opaque;
	while(!atomic_load(&gesture_server.stop)){
		atomic_fetch_add(&gesture_server.wakeups,1);
		/* Until a call arrives, or an answer is overdue, or stop: no timer. */
		if(poll(fds,2,ipcbus_timeout(gesture_server.bus))<0){
			if(errno==EINTR)continue;
			break;
		}
		if(fds[1].revents)break;
		if(ipcbus_poll(gesture_server.bus,0)<0&&errno!=EAGAIN&&errno!=EINTR)break;
	}
	return NULL;
}

int emulated_input_gesture_server_start(const char*path,int bus){
	int method;
	if(gesture_server.running||!path){
		errno=gesture_server.running?EBUSY:EINVAL;
		return -1;
	}
	if((gesture_server.bus=bus>=0?bus:ipcbus_create())<0)return -1;
	if((method=ipcbus_create_method(gesture_server.bus,
	   path,EMULATED_INPUT_GESTURE_METHOD,
	   gesture_on_call,NULL))<0||ipcbus_chmod(method,0700)<0)goto fail;
	atomic_store(&gesture_server.stop,false);
	atomic_store(&gesture_server.wakeups,0);
	if((gesture_server.wake=eventfd(0,EFD_CLOEXEC))<0)goto fail;
	if((errno=pthread_create(&gesture_server.thread,NULL,gesture_server_main,
	   NULL)))goto fail;
	gesture_server.running=true;
	return 0;
fail:
	{
		int saved=errno;
		if(gesture_server.wake>=0)close(gesture_server.wake);
		gesture_server.wake=-1;
		ipcbus_destroy(gesture_server.bus);
		gesture_server.bus=-1;
		errno=saved;
	}
	return -1;
}

void emulated_input_gesture_server_stop(void){
	if(!gesture_server.running)return;
	atomic_store(&gesture_server.stop,true);
	(void)eventfd_write(gesture_server.wake,1);
	pthread_join(gesture_server.thread,NULL);
	close(gesture_server.wake);
	gesture_server.wake=-1;
	ipcbus_destroy(gesture_server.bus);
	gesture_server.bus=-1;
	gesture_server.running=false;
}

/* --------------------------------------------------------- command line */

static int write_numbers(ipcbus_writer*writer,const char*key,
	const int32_t*values,size_t count){
	int r=ipcbus_write_key(writer,key);
	if(!r)r=ipcbus_write_array_begin(writer);
	for(size_t index=0;index<count&&!r;index++)
		r=ipcbus_write_int(writer,values[index]);
	if(!r)r=ipcbus_write_array_end(writer);
	return r;
}

static int gesture_call_once(const emulated_input_gesture_request*request,
	char*message,size_t size);

/*
 * A start is only queued by esysctl: the object may appear a moment after the
 * command returned. Until wait_ms is up, no object is a service still coming.
 */
int emulated_input_gesture_call(const emulated_input_gesture_request*request,
	char*message,size_t size){
	struct timespec started,now;
	clock_gettime(CLOCK_MONOTONIC,&started);
	for(;;){
		long elapsed;
		if(gesture_call_once(request,message,size)==0)return 0;
		if(!request||errno!=ENOENT||!request->wait_ms)return -1;
		clock_gettime(CLOCK_MONOTONIC,&now);
		elapsed=(long)(now.tv_sec-started.tv_sec)*1000L+
			(now.tv_nsec-started.tv_nsec)/1000000L;
		if(elapsed>=(long)request->wait_ms){
			errno=ENOENT;
			return -1;
		}
		sleep_ms(100);
	}
}

static int gesture_call_once(const emulated_input_gesture_request*request,
	char*message,size_t size){
	ipcbus_result result={0};
	ipcbus_writer writer;
	int32_t values[5];
	int bus,r,error=0;
	if(message&&size)message[0]=0;
	if(!request){
		errno=EINVAL;
		return -1;
	}
	if((bus=ipcbus_create())<0)return -1;
	/* A swipe takes up to its own length; leave room around it. */
	ipcbus_set_timeout(bus,(int)EMULATED_INPUT_SWIPE_MAX_MS+10000);
	ipcbus_writer_init(&writer,NULL,0);
	r=ipcbus_write_map_begin(&writer);
	if(!r&&request->device){
		r=ipcbus_write_key(&writer,"device");
		if(!r)r=ipcbus_write_string(&writer,request->device);
	}
	if(!r&&request->swipe){
		values[0]=request->x1;values[1]=request->y1;
		values[2]=request->x2;values[3]=request->y2;
		values[4]=(int32_t)request->ms;
		r=write_numbers(&writer,"swipe",values,5);
	}else if(!r){
		values[0]=request->x1;values[1]=request->y1;
		r=write_numbers(&writer,"tap",values,2);
	}
	if(!r)r=ipcbus_write_map_end(&writer);
	if(!r)r=ipcbus_call_method_writer(bus,
		request->service?request->service:EMULATED_INPUT_GESTURE_PATH,
		EMULATED_INPUT_GESTURE_METHOD,&writer,&result);
	ipcbus_writer_fini(&writer);
	if(r<0){
		error=errno?errno:EIO;
		goto out;
	}
	if(r){
		error=r;
		goto out;
	}
	if(result.status<0)error=-result.status;
	else if(result.flags&IPCBUS_MSGF_ERROR)error=result.status?result.status:EIO;
	if(error&&message&&size){
		const char*text=NULL;
		(void)ipcbus_error_name(result.value,result.flags,&text);
		if(text)snprintf(message,size,"%s",text);
	}
	ipcbus_result_release(bus,&result);
out:
	ipcbus_destroy(bus);
	if(error){
		errno=error;
		return -1;
	}
	return 0;
}
