/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * Grab transitions of the input core: every change of a device's grab is one
 * edge with its own sequence and state, delivered to every connected handler
 * in order, including implicit releases (docs/design/panel-input-binding.md
 * section 3.2).
 */

#define TAG "input-grab-test"
#include<defines.h>
#include<errno.h>
#include<stdint.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/core/log.h>
#include<kernel/interaction/input/input.h>
#include<kernel/task/task.h>
#include<kernel/tests/selftest.h>

#define LOG 1024
typedef struct edge_record{uint64_t seq;bool grabbed;uint32_t lost;}edge_record;
typedef struct handler_state{
	edge_record edges[LOG];
	unsigned count;
	unsigned events;
	uint64_t last_event_seq;
	input_event_data last_event;
	bool disconnected;
	unsigned edges_before_disconnect;
	/* Transitions made from inside the callback for one seq (handoff tests). */
	uint64_t nested_at;
	unsigned nested;
}handler_state;

static unsigned passed,failed;
static input_dev*device;
static handler_state state_a,state_b;
static input_handler handler_a,handler_b;

static bool check(bool ok,const char*name){
	if(ok)passed++;
	else{failed++;log_error("FAIL: %s",name);}
	return ok;
}

static bool match(input_dev*dev,void*data){(void)data;return dev==device;}

static void record(handler_state*s,uint64_t seq,bool grabbed,uint32_t lost){
	if(s->count<LOG)s->edges[s->count]=(edge_record){seq,grabbed,lost};
	s->count++;
}

static void grab_changed(input_dev*dev,uint64_t seq,bool grabbed,uint32_t lost,void*data){
	handler_state*s=data;
	record(s,seq,grabbed,lost);
	if(s->nested_at!=seq)return;
	/* Alternate releases and grabs by A while this drainer is mid-delivery. */
	for(unsigned i=0;i<s->nested;i++){
		if(dev->grab)input_release_device(dev,&handler_a);
		else input_grab_device(dev,&handler_a);
	}
}

static void event_a(input_dev*dev,unsigned type,unsigned code,int value,void*data){
	(void)dev;(void)type;(void)code;(void)value;
	((handler_state*)data)->events++;
}

static void event_b(input_dev*dev,const input_event_data*event,uint64_t grab_seq,void*data){
	handler_state*s=data;
	(void)dev;
	s->events++,s->last_event_seq=grab_seq,s->last_event=*event;
}

/* Another key goes down before the handler after this one is told of the injected one. */
static void event_between(input_dev*dev,unsigned type,unsigned code,int value,void*data){
	bool*done=data;
	(void)type;(void)code;(void)value;
	if(*done)return;
	*done=true;
	input_event(dev,EV_KEY,KEY_Q,1);
}

/* Only called by a core that ignores event_seq. */
static void event_b_plain(input_dev*dev,unsigned type,unsigned code,int value,void*data){
	(void)dev;(void)type;(void)code;(void)value;
	((handler_state*)data)->events++;
}

static void disconnect(input_dev*dev,void*data){
	handler_state*s=data;
	(void)dev;
	s->disconnected=true,s->edges_before_disconnect=s->count;
}

static bool ascending(const handler_state*s,unsigned from){
	for(unsigned i=from+1;i<s->count&&i<LOG;i++)if(s->edges[i].seq<=s->edges[i-1].seq)return false;
	return true;
}

/* The second caller of the handover test. */
static int contender(void*arg){
	(void)arg;
	for(int i=0;i<100;i++)
		if(!input_grab_device(device,&handler_a))(void)input_release_device(device,&handler_a);
	return 0;
}

static int make_device(void){
	device=zalloc(sizeof(*device));
	if(!device)return ENOMEM;
	device->name="input-grab-test";
	int r=input_set_capability(device,EV_KEY,KEY_A);
	if(!r)r=input_set_capability(device,EV_KEY,KEY_Q);
	if(!r)r=input_register_device(device);
	return r;
}

static int run_tests(void){
	passed=failed=0;
	memset(&state_a,0,sizeof(state_a));
	memset(&state_b,0,sizeof(state_b));
	handler_a=(input_handler){.match=match,.disconnect=disconnect,.event=event_a,.grab_changed=grab_changed,.data=&state_a};
	handler_b=(input_handler){.match=match,.disconnect=disconnect,.event=event_b_plain,.event_seq=event_b,
		.grab_changed=grab_changed,.data=&state_b};
	if(!check(!make_device(),"register the grab test device"))return EIO;
	static handler_state state_c;
	input_handler handler_c={.match=match,.event_seq=event_b,.data=&state_c};
	check(!input_register_handler(&handler_c),"a handler with only event_seq registers");
	input_unregister_handler(&handler_c);
	{
		/* Whichever of the two is called first, the injected key is told as injected. */
		bool pressed[2]={};
		input_handler between[2]={
			{.match=match,.event=event_between,.data=&pressed[0]},{.match=match,.event=event_between,.data=&pressed[1]},
		};
		pressed[1]=true;
		check(!input_register_handler(&between[0])&&!input_register_handler(&handler_c)&&
			!input_register_handler(&between[1]),"register handlers around one with event_seq");
		for(unsigned i=0;i<2;i++){
			state_c.events=0;
			pressed[0]=i!=0,pressed[1]=i==0;
			input_inject_event(device,&handler_c,EV_KEY,KEY_A,1);
			check(state_c.events==2,"the injected key and the one pressed meanwhile both arrive");
			bool injected=state_c.last_event.code==KEY_A;
			check(state_c.last_event.synthetic==injected&&state_c.last_event.value==1,
				"an event comes with its own origin, not that of the newest one");
			input_event(device,EV_KEY,KEY_A,0);
			input_event(device,EV_KEY,KEY_Q,0);
		}
		input_unregister_handler(&between[1]);
		input_unregister_handler(&handler_c);
		input_unregister_handler(&between[0]);
	}
	if(!check(!input_register_handler(&handler_a)&&!input_register_handler(&handler_b),"register two handlers"))return EIO;

	/* A grab is one edge, told to every connected handler. */
	check(!input_grab_device(device,&handler_a),"A grabs the device");
	check(state_a.count==1&&state_b.count==1&&state_a.edges[0].seq==1&&state_a.edges[0].grabbed&&
		state_b.edges[0].seq==1&&state_b.edges[0].grabbed&&!state_b.edges[0].lost,
		"both handlers, the grabber included, get edge 1 grabbed");
	input_event(device,EV_KEY,KEY_A,1);
	check(state_a.events==1&&state_b.events==0,"while grabbed only the grabber gets events");
	check(!input_release_device(device,&handler_a),"A releases the device");
	check(state_b.count==2&&state_b.edges[1].seq==2&&!state_b.edges[1].grabbed,"the release is edge 2, not grabbed");
	input_event(device,EV_KEY,KEY_A,0);
	check(state_b.events==1&&state_b.last_event_seq==2,"event_seq receives the grab_seq sampled at dispatch");

	/* Edges recorded while a drainer delivers are delivered by it, in order. */
	state_b.nested_at=3,state_b.nested=2;
	check(!input_grab_device(device,&handler_a),"A grabs again");
	check(state_b.count==5&&state_b.edges[2].seq==3&&state_b.edges[2].grabbed&&
		state_b.edges[3].seq==4&&!state_b.edges[3].grabbed&&
		state_b.edges[4].seq==5&&state_b.edges[4].grabbed&&ascending(&state_b,0),
		"edges recorded during delivery follow in seq order, each with its own state");
	check(state_a.count==state_b.count,"every connected handler sees every edge");

	/* More edges than the ring holds: the oldest is dropped and counted. */
	state_b.nested_at=6,state_b.nested=9;
	unsigned before=state_b.count;
	check(!input_release_device(device,&handler_a),"A releases while nine more transitions wait");
	uint32_t lost=0;
	for(unsigned i=before;i<state_b.count&&i<LOG;i++)lost+=state_b.edges[i].lost;
	check(state_b.count==before+1+8&&lost==1&&ascending(&state_b,0),
		"a full ring drops its oldest edge and reports it as lost");
	bool grabbed=device->grab!=NULL;
	check(state_b.count&&state_b.count<=LOG&&state_b.edges[state_b.count-1].grabbed==grabbed,
		"the last edge delivered matches the device's grab");
	state_b.nested_at=0;

	/*
	 * Two callers change the grab at once, so drains hand over between callers:
	 * every edge arrives exactly once, in seq order, the dropped ones counted.
	 */
	if(device->grab)(void)input_release_device(device,device->grab);
	{
		unsigned start=state_b.count;
		uint64_t first=device->grab_seq;
		task*second=task_create_kernel_ex("input-grab-contender",contender,NULL,TASK_PRIORITY_DEFAULT,false);
		bool started=second&&!task_start(second);
		check(started,"start a second caller");
		for(int i=0;i<100;i++)
			if(!input_grab_device(device,&handler_b))(void)input_release_device(device,&handler_b);
		int code=0;
		if(started)(void)task_join(second,&code);
		else if(second)task_free(second);
		uint64_t transitions=device->grab_seq-first,delivered=0;
		bool ordered=true;
		for(unsigned i=start;i<state_b.count&&i<LOG;i++){
			delivered+=1+state_b.edges[i].lost;
			if(i>start&&state_b.edges[i].seq!=state_b.edges[i-1].seq+1+state_b.edges[i].lost)ordered=false;
		}
		check(state_b.count<=LOG&&transitions>0&&delivered==transitions&&ordered,
			"edges from two callers arrive once each, in order, with drops counted");
	}
	if(device->grab)(void)input_release_device(device,device->grab);

	/* An implicit release, when the grabber unregisters, is an edge too. */
	if(!device->grab)input_grab_device(device,&handler_a);
	before=state_b.count;
	check(!input_unregister_handler(&handler_a),"unregister the grabbing handler");
	check(state_b.count==before+1&&!state_b.edges[before].grabbed&&!device->grab,
		"unregistering the grabber releases its grab through a transition");

	/* Device removal releases the grab before handlers are disconnected. */
	check(!input_grab_device(device,&handler_b),"B grabs the device");
	before=state_b.count;
	check(!input_unregister_device(device),"unregister the device");
	check(state_b.disconnected&&state_b.edges_before_disconnect==before+1&&!state_b.edges[before].grabbed,
		"device removal delivers the release before disconnect");
	input_unregister_handler(&handler_b);
	free(device);
	device=NULL;
	log_info("input grab self test: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(input_grab,"input-grab","input grab transitions",run_tests,SELFTEST_DEFAULT);
