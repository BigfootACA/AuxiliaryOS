/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<gui/motion.h>
#include<ipcbus-value.h>
#include<stdio.h>

#define MS 1000000ULL
#define CHECK(x) do{if(!(x)){printf("FAIL motion line %d: %s\n",__LINE__,#x);failures++;}}while(0)
static unsigned failures;
struct fixture{
	gui_motion_timeline*t;
	uint64_t cookie,track,seq;
	unsigned post,cancel,samples,done,snap,stop,dead;
	int32_t value;
	bool first_live,drop_second,remove_sibling;
};
static void post(void*ctx,uint64_t cookie){
	struct fixture*f=ctx;
	CHECK(cookie&&!f->cookie);
	f->cookie=cookie;
	f->post++;
}
static void cancel(void*ctx,uint64_t cookie){
	struct fixture*f=ctx;
	CHECK(cookie==f->cookie);
	f->cookie=0;
	f->cancel++;
}
static bool live(void*ctx,uint64_t owner,uint64_t life){
	struct fixture*f=ctx;
	return life==1&&(owner==1?f->first_live:owner==2&&!f->drop_second);
}
static void notify(void*ctx,struct gui_motion_key key,uint64_t track,enum gui_motion_event event,
	int32_t value,const struct gui_motion_frame*frame){
	struct fixture*f=ctx;
	if(!live(ctx,key.owner,key.life))f->dead++;
	f->value=value;
	switch(event){
	case GUI_MOTION_SAMPLE:
		CHECK(frame&&frame->sequence);
		f->track=track;
		f->seq=frame->sequence;
		f->samples++;
		if(f->remove_sibling)f->drop_second=true;
		break;
	case GUI_MOTION_FINISHED:f->done++;break;
	case GUI_MOTION_CANCELLED:f->stop++;break;
	case GUI_MOTION_SNAP_TO_END:f->snap++;break;
	}
}
static const struct gui_motion_ops ops={post,cancel,live,notify};
static void setup(struct fixture*f){
	f->first_live=true;
	f->t=gui_motion_create(7,3,&ops,f);
	CHECK(f->t);
	gui_motion_set_mode(f->t,GUI_MOTION_FULL);
}
static struct gui_motion_action action(void){
	return (struct gui_motion_action){.key={1,1,2,4},.token=GUI_MOTION_BOOT_MENU,.from=0,.to=300};
}
static struct gui_motion_frame frame(uint64_t seq,uint64_t time){
	return (struct gui_motion_frame){.output=7,.generation=3,.sequence=seq,
		.frame_time_ns=time,.source=GUI_MOTION_SOFTWARE};
}
static void pulse(struct fixture*f,uint64_t seq,uint64_t time){
	uint64_t cookie=f->cookie;
	struct gui_motion_frame g=frame(seq,time);
	f->cookie=0;
	gui_motion_grant(f->t,cookie,&g);
}
static void ack(struct fixture*f,bool ok){
	gui_motion_presented(f->t,f->track,f->seq,ok);
}
static void sampler(void){
	const unsigned ms[]={0,25,75,100};
	const int values[]={0,64,191,255};
	int32_t v;
	for(unsigned i=0;i<4;i++)
		CHECK(gui_motion_sample(GUI_MOTION_LINEAR,0,255,ms[i]*MS,100*MS,&v)&&v==values[i]);
	/* Independent points: evaluate x(t), y(t) at known t=1/2. */
	CHECK(gui_motion_sample(GUI_MOTION_STANDARD,0,1000,200,1000,&v)&&v==500);
	CHECK(gui_motion_sample(GUI_MOTION_ENTER,0,1000,125,1000,&v)&&v==500);
	CHECK(gui_motion_sample(GUI_MOTION_EXIT,0,1000,6125,10000,&v)&&v==500);
	CHECK(gui_motion_sample(GUI_MOTION_EMPHASIZED,0,10000,18125,100000,&v)&&v==7625);
	CHECK(gui_motion_sample(GUI_MOTION_LINEAR,INT32_MIN,INT32_MAX,UINT64_MAX,0,&v)&&v==INT32_MAX);
	CHECK(!gui_motion_sample((enum gui_motion_curve)-1,0,1,0,1,&v));
	CHECK(!gui_motion_spec(GUI_MOTION_TOKEN_COUNT));
	for(unsigned i=0;i<GUI_MOTION_TOKEN_COUNT;i++)CHECK(gui_motion_spec(i)->ms>0);
	/* Feed exact rational x(k/10) and compare against independent integer y(k/10). */
	static const unsigned xy[][4]={{20,0,0,100},{0,0,0,100},{30,0,100,100},{5,70,10,100}};
	for(unsigned i=0;i<4;i++)for(unsigned k=1;k<10;k++){
		unsigned j=10-k,b=3*j*j*k,c=3*j*k*k,d=100*k*k*k;
		unsigned x=b*xy[i][0]+c*xy[i][2]+d,y=b*xy[i][1]+c*xy[i][3]+d;
		int expected=(int)((255*y+50000)/100000);
		CHECK(gui_motion_sample(GUI_MOTION_STANDARD+i,0,255,x,100000,&v)&&
			v>=expected-1&&v<=expected+1);
	}
}
static void reverse_and_idle(void){
	struct fixture f={0};
	struct gui_motion_action a=action();
	uint64_t epoch=1000*MS;
	setup(&f);
	CHECK(gui_motion_start(f.t,&a)==0);
	CHECK(f.cookie&&f.post==1&&!f.samples);
	pulse(&f,1,epoch);CHECK(f.value==0);ack(&f,true);
	pulse(&f,3,epoch+75*MS);CHECK(f.value==150);ack(&f,true);
	pulse(&f,4,epoch+120*MS);CHECK(f.value==240);
	uint64_t old_track=f.track;
	a.from=300;a.to=0;
	CHECK(gui_motion_start(f.t,&a)==0);
	gui_motion_presented(f.t,old_track,4,true);
	CHECK(f.stop==1&&!f.done);
	pulse(&f,5,epoch+125*MS);CHECK(f.value==150);ack(&f,true);
	pulse(&f,6,epoch+165*MS);CHECK(f.value==75);ack(&f,true);
	pulse(&f,9,epoch+205*MS);CHECK(f.value==0);ack(&f,true);ack(&f,true);
	CHECK(f.samples==6&&f.done==1&&!f.cookie);
	unsigned posts=f.post;
	for(unsigned i=1;i<=1200;i++)pulse(&f,9+i,epoch+205*MS+i*10000000000ULL/1200);
	CHECK(f.samples==6&&f.post==posts&&!f.cookie&&f.done==1);
	gui_motion_destroy(f.t);
}
static void invalid_grants(void){
	struct fixture f={0};
	struct gui_motion_action a=action();
	setup(&f);
	CHECK(gui_motion_start(f.t,&a)==0);
	pulse(&f,8,UINT64_MAX-75*MS);ack(&f,true);
	struct gui_motion_frame g=frame(9,UINT64_MAX);
	uint64_t cookie=f.cookie;
	g.output++;gui_motion_grant(f.t,cookie,&g);g.output--;
	CHECK(f.samples==1);
	g.generation--;gui_motion_grant(f.t,cookie,&g);g.generation++;
	CHECK(f.samples==1);
	gui_motion_grant(f.t,cookie-1,&g);
	g.sequence--;gui_motion_grant(f.t,cookie,&g);g.sequence++;
	CHECK(f.samples==1);
	g.timing_valid=true;gui_motion_grant(f.t,cookie,&g);g.timing_valid=false;
	CHECK(f.samples==1);
	g.source=GUI_MOTION_NO_SOURCE;gui_motion_grant(f.t,cookie,&g);g.source=GUI_MOTION_SOFTWARE;
	g.frame_time_ns-=76*MS;gui_motion_grant(f.t,cookie,&g);
	CHECK(f.cookie==cookie&&f.samples==1);
	pulse(&f,10,UINT64_MAX);CHECK(f.value==150);ack(&f,true);
	cookie=f.cookie;
	gui_motion_cancel(f.t,a.key);gui_motion_cancel(f.t,a.key);
	gui_motion_grant(f.t,cookie,&g);
	CHECK(f.cancel==1&&f.stop==1&&f.done==0&&f.samples==2&&!f.cookie);
	gui_motion_destroy(f.t);
}
static void policy_and_life(void){
	struct fixture f={0};
	struct gui_motion_action a=action();
	setup(&f);
	CHECK(gui_motion_start(f.t,&a)==0);
	pulse(&f,1,0);ack(&f,true);
	gui_motion_set_mode(f.t,GUI_MOTION_REDUCED);
	CHECK(f.snap==1&&f.value==a.to&&!f.cookie&&f.samples==1&&f.cancel==1);
	gui_motion_set_mode(f.t,GUI_MOTION_FULL);
	CHECK(f.post==2);
	gui_motion_set_mode(f.t,GUI_MOTION_REDUCED);
	a.token=GUI_MOTION_POPUP_IN;a.local_opacity=true;
	CHECK(gui_motion_start(f.t,&a)==0);
	pulse(&f,2,100*MS);ack(&f,true);
	gui_motion_set_mode(f.t,GUI_MOTION_OFF);
	CHECK(f.snap==2&&!f.cookie&&f.cancel==2);
	CHECK(gui_motion_start(f.t,&a)==0&&f.snap==3&&!f.cookie);
	gui_motion_set_mode(f.t,GUI_MOTION_FULL);
	CHECK(gui_motion_start(f.t,&a)==0);
	a.key.owner=2;
	CHECK(gui_motion_start(f.t,&a)==0);
	unsigned prev=f.samples;
	f.first_live=false;
	pulse(&f,3,101*MS);ack(&f,true);
	CHECK(f.samples==prev+1&&!f.dead);
	gui_motion_forget(f.t,2,1);
	CHECK(!f.cookie&&!f.dead&&f.stop==0);
	gui_motion_destroy(f.t);
}
static void reduced_fade(void){
	struct fixture f={0};
	struct gui_motion_action a=action();
	setup(&f);
	gui_motion_set_mode(f.t,GUI_MOTION_REDUCED);
	a.token=GUI_MOTION_POPUP_IN;
	CHECK(gui_motion_start(f.t,&a)==0&&f.snap==1&&!f.cookie);
	a.local_opacity=true;
	CHECK(gui_motion_start(f.t,&a)==0);
	pulse(&f,1,5*MS);ack(&f,true);
	struct gui_motion_frame g=frame(2,85*MS);
	uint64_t cookie=f.cookie;
	f.cookie=0;g.source=GUI_MOTION_TE;g.timing_valid=true;
	gui_motion_grant(f.t,cookie,&g);ack(&f,true);
	CHECK(f.value==a.to&&f.done==1&&f.samples==2&&!f.cookie);
	gui_motion_destroy(f.t);
}
static void config_policy(void){
	ipcbus_value*c=ipcbus_value_map(),*p=ipcbus_value_map(),*a=ipcbus_value_map();
	CHECK(gui_motion_policy(NULL)==GUI_MOTION_OFF);
	ipcbus_value_set(c,"appearance",a);ipcbus_value_set(c,"presentation",p);
	ipcbus_value_set(c,"pending",ipcbus_value_bool(false));
	ipcbus_value_set(c,"locked",ipcbus_value_bool(false));
	ipcbus_value_set(p,"enabled",ipcbus_value_bool(true));
	ipcbus_value_set(p,"animationAllowed",ipcbus_value_bool(true));
	CHECK(gui_motion_policy(c)==GUI_MOTION_OFF);
	ipcbus_value_set(a,"reducedMotion",ipcbus_value_bool(false));
	CHECK(gui_motion_policy(c)==GUI_MOTION_FULL);
	ipcbus_value_set(c,"desktopType",ipcbus_value_string("E-ink"));
	CHECK(gui_motion_policy(c)==GUI_MOTION_OFF);
	ipcbus_value_set(c,"desktopType",ipcbus_value_string("Desktop"));
	ipcbus_value_set(a,"reducedMotion",ipcbus_value_bool(true));
	CHECK(gui_motion_policy(c)==GUI_MOTION_REDUCED);
	ipcbus_value_set(c,"pending",ipcbus_value_bool(true));
	CHECK(gui_motion_policy(c)==GUI_MOTION_OFF);
	ipcbus_value_set(c,"pending",ipcbus_value_bool(false));
	ipcbus_value_set(p,"animationAllowed",ipcbus_value_bool(false));
	CHECK(gui_motion_policy(c)==GUI_MOTION_OFF);
	ipcbus_value_free(c);
}
static void shared_frame(void){
	struct fixture f={0};
	struct gui_motion_action a=action();
	setup(&f);
	CHECK(gui_motion_start(f.t,&a)==0);
	a.key.owner=2;
	CHECK(gui_motion_start(f.t,&a)==0&&f.post==1);
	f.remove_sibling=true;
	pulse(&f,1,0);ack(&f,true);
	CHECK(f.samples==1&&f.dead==0);
	pulse(&f,2,150*MS);ack(&f,false);
	CHECK(f.samples==2&&f.done==0&&f.cookie);
	pulse(&f,4,300*MS);ack(&f,true);
	CHECK(f.done==1&&f.value==300&&!f.cookie);
	gui_motion_destroy(f.t);
}
static void elapsed_time(void){
	struct fixture slow={0},fast={0};
	struct gui_motion_action a=action();
	uint64_t epoch=1000*MS;
	setup(&slow);setup(&fast);
	CHECK(gui_motion_start(slow.t,&a)==0&&gui_motion_start(fast.t,&a)==0);
	for(unsigned i=0;i<=9;i++){
		uint64_t time=epoch+i*1000000000ULL/60;
		pulse(&slow,1+i,time);ack(&slow,true);
		if(i){
			pulse(&fast,2*i,epoch+(2*i-1)*1000000000ULL/120);
			ack(&fast,true);
		}
		pulse(&fast,2*i+1,time);ack(&fast,true);
		CHECK(slow.value==fast.value);
	}
	CHECK(slow.done==1&&fast.done==1&&slow.samples==10&&fast.samples==19);
	CHECK(!slow.cookie&&!fast.cookie);
	gui_motion_destroy(slow.t);gui_motion_destroy(fast.t);
}
static void replace_scene(void){
	struct fixture f={0};
	struct gui_motion_action a=action();
	setup(&f);
	CHECK(gui_motion_start(f.t,&a)==0);
	pulse(&f,1,0);ack(&f,true);
	pulse(&f,2,75*MS);ack(&f,true);
	struct gui_motion_key old=a.key;
	a.key.scene++;a.from=40;a.to=140;
	CHECK(gui_motion_start(f.t,&a)==0&&f.stop==1);
	gui_motion_cancel(f.t,old);
	pulse(&f,3,80*MS);CHECK(f.value==40);ack(&f,true);
	pulse(&f,4,230*MS);ack(&f,true);
	CHECK(f.value==140&&f.done==1&&!f.cookie);
	a.from=a.to;
	CHECK(gui_motion_start(f.t,&a)==0&&f.snap==1&&!f.cookie);
	gui_motion_destroy(f.t);
}
int gui_motion_timeline_test(int argc,char**argv){
	(void)argc;(void)argv;
	sampler();reverse_and_idle();invalid_grants();policy_and_life();config_policy();shared_frame();
	elapsed_time();replace_scene();reduced_fade();
	if(failures)return 1;
	puts("gui-motion-timeline passed");
	return 0;
}
