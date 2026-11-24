/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<gui/motion-adapter.h>
#include<errno.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>

#define NS_PER_MS 1000000ULL
#define CHECK(x) do{if(!(x)){fprintf(stderr,"FAIL %s line %d: %s\n",test_name,__LINE__,#x);failures++;}}while(0)

enum callback_action{CALLBACK_NONE,CALLBACK_REENTER,CALLBACK_DESTROY,CALLBACK_FORGET};
struct fixture{
	gui_motion_adapter*adapter;
	uint64_t life[9],cookie,sequence;
	unsigned requests,cancels,closes,applies,pending,finished,snapped,direct,cancelled;
	int32_t value,cancel_value,first_cancel_value;
	enum callback_action on_sample;
	struct gui_motion_action replacement;
};
static unsigned failures;
static const char*test_name;
extern int gui_motion_adapter_test(int argc,char**argv);

static void request(void*opaque,uint64_t cookie){
	struct fixture*f=opaque;
	CHECK(!f->cookie&&cookie);f->cookie=cookie;f->requests++;
}
static void cancel_request(void*opaque,uint64_t cookie){
	struct fixture*f=opaque;
	CHECK(f->cookie==cookie||!f->cookie);f->cookie=0;f->cancels++;
}
static void close_clock(void*opaque){
	struct fixture*f=opaque;
	CHECK(!f->cookie&&!f->closes);
	f->closes++;
}
static bool live(void*opaque,uint64_t owner,uint64_t life){
	struct fixture*f=opaque;
	return owner&&owner<sizeof(f->life)/sizeof(*f->life)&&f->life[owner]==life;
}
static void apply(void*opaque,uint64_t owner,int32_t value,enum gui_motion_event event){
	struct fixture*f=opaque;
	CHECK(owner);
	if(event!=GUI_MOTION_CANCELLED){
		f->value=value;
		f->applies++;
	}
	else{
		if(!f->cancelled)f->first_cancel_value=value;
		f->cancelled++;
		f->cancel_value=value;
	}
	if(event==GUI_MOTION_FINISHED)f->finished++;
	if(event==GUI_MOTION_SNAP_TO_END)f->snapped++;
	if(event==GUI_MOTION_DIRECT)f->direct++;
	if(event!=GUI_MOTION_SAMPLE)return;
	f->pending++;
	enum callback_action action=f->on_sample;
	f->on_sample=CALLBACK_NONE;
	switch(action){
	case CALLBACK_NONE:break;
	case CALLBACK_REENTER:
		gui_motion_adapter_cancel(f->adapter,f->replacement.key);
		CHECK(gui_motion_adapter_start(f->adapter,&f->replacement)==0);
		CHECK(gui_motion_adapter_follow(f->adapter,f->replacement.key,f->cancel_value,f->replacement.to)==0);
		break;
	case CALLBACK_DESTROY:{
		gui_motion_adapter*adapter=f->adapter;
		f->adapter=NULL;
		gui_motion_adapter_destroy(adapter);
		break;
	}
	case CALLBACK_FORGET:
		gui_motion_adapter_forget(f->adapter,owner,f->life[owner]);
		break;
	}
}
static const struct gui_motion_adapter_ops ops={request,cancel_request,live,apply,close_clock};

static struct gui_motion_frame frame(struct fixture*f,uint64_t sequence,uint64_t time){
	f->sequence=sequence;
	return (struct gui_motion_frame){
		.output=7,.generation=3,.sequence=sequence,.frame_time_ns=time,
		.source=GUI_MOTION_SOFTWARE,.connected=true,
	};
}
static void grant(struct fixture*f,uint64_t sequence,uint64_t time){
	struct gui_motion_frame g=frame(f,sequence,time);
	uint64_t cookie=f->cookie;
	f->cookie=0;
	gui_motion_adapter_grant(f->adapter,cookie,&g,time);
}
static void presented(struct fixture*f){
	gui_motion_adapter_presented(f->adapter,f->sequence,true);
	f->pending=0;
}
static struct gui_motion_key key(struct fixture*f,uint64_t owner,uint64_t scene){
	return (struct gui_motion_key){.owner=owner,.life=f->life[owner],.group=1,.scene=scene};
}
static void setup(struct fixture*f){
	f->adapter=gui_motion_adapter_create(7,3,&ops,f);
	CHECK(f->adapter);
	for(unsigned i=1;i<=8;i++)f->life[i]=gui_motion_adapter_bind(f->adapter,i);
	gui_motion_adapter_set_mode(f->adapter,GUI_MOTION_FULL);
}
static void timeline(void){
	struct fixture f={0};
	struct gui_motion_action action={
		.key={0},.token=GUI_MOTION_PANEL_IN,.from=-100,.to=0,
	};
	setup(&f);action.key=key(&f,1,1);
	CHECK(gui_motion_adapter_start(f.adapter,&action)==0);
	CHECK(f.requests==1&&gui_motion_adapter_pending(f.adapter)==0);
	grant(&f,1,0);CHECK(f.value==-100&&f.pending==1);presented(&f);
	grant(&f,2,110*NS_PER_MS);CHECK(f.value>-100&&f.value<0);presented(&f);
	grant(&f,3,220*NS_PER_MS);CHECK(f.value==0);presented(&f);
	CHECK(!f.cookie&&f.cancels==0);
	gui_motion_adapter_destroy(f.adapter);
}
static void follow_cancel_reenter(void){
	struct fixture f={0};
	struct gui_motion_action action={.token=GUI_MOTION_PANEL_IN,.from=-100,.to=0};
	setup(&f);action.key=key(&f,1,2);
	CHECK(gui_motion_adapter_follow(f.adapter,action.key,-100,-64)==0);
	CHECK(gui_motion_adapter_follow(f.adapter,action.key,-100,-40)==0);
	CHECK(f.requests==1&&!f.applies);
	grant(&f,1,9*NS_PER_MS);presented(&f);
	CHECK(f.value==-40&&!f.cookie);
	CHECK(gui_motion_adapter_follow(f.adapter,action.key,-40,-40)==0&&!f.cookie);
	action.from=-40;action.settle_distance=100;
	CHECK(gui_motion_adapter_start(f.adapter,&action)==0);
	grant(&f,2,10*NS_PER_MS);presented(&f);
	grant(&f,3,54*NS_PER_MS);presented(&f);
	int32_t visible=f.value;
	CHECK(visible>-40&&visible<0);
	action.from=0;action.to=-100;action.token=GUI_MOTION_PANEL_OUT;
	CHECK(gui_motion_adapter_start(f.adapter,&action)==0);
	grant(&f,4,55*NS_PER_MS);
	CHECK(f.value==visible);
	presented(&f);
	uint64_t stale=f.cookie;
	gui_motion_adapter_cancel(f.adapter,action.key);
	CHECK(!f.cookie&&f.cancels==1);
	struct gui_motion_frame late=frame(&f,5,56*NS_PER_MS);
	gui_motion_adapter_grant(f.adapter,stale,&late,late.frame_time_ns);
	CHECK(f.value==visible&&!gui_motion_adapter_pending(f.adapter));
	action.from=visible;action.to=20;action.key.scene=3;
	CHECK(gui_motion_adapter_start(f.adapter,&action)==0);
	grant(&f,6,57*NS_PER_MS);presented(&f);
	CHECK(f.value==visible&&f.cookie);
	gui_motion_adapter_set_mode(f.adapter,GUI_MOTION_REDUCED);
	CHECK(f.value==20&&!f.cookie&&f.cancels==2);
	gui_motion_adapter_destroy(f.adapter);
}
static void reduced_and_budget(void){
	struct fixture f={0};
	struct gui_motion_action action={.token=GUI_MOTION_PANEL_IN,.from=-10,.to=10};
	setup(&f);gui_motion_adapter_set_mode(f.adapter,GUI_MOTION_REDUCED);
	action.key=key(&f,1,4);
	CHECK(gui_motion_adapter_start(f.adapter,&action)==0&&f.value==10&&!f.cookie);
	action.token=GUI_MOTION_POPUP_IN;action.local_opacity=true;action.from=0;action.to=255;
	CHECK(gui_motion_adapter_start(f.adapter,&action)==0&&f.requests==1);
	grant(&f,3,0);presented(&f);
	grant(&f,4,79*NS_PER_MS);presented(&f);
	CHECK(f.cookie&&!f.finished);
	grant(&f,5,80*NS_PER_MS);presented(&f);
	CHECK(f.value==255&&!f.cookie&&f.finished==1);
	CHECK(gui_motion_adapter_follow(f.adapter,action.key,255,100)==0&&f.value==255&&!f.cookie);
	gui_motion_adapter_set_mode(f.adapter,GUI_MOTION_FULL);
	unsigned requests=f.requests;
	for(unsigned i=1;i<=8;i++){
		struct gui_motion_action many={.key=key(&f,i,10+i),.token=GUI_MOTION_PANEL_IN,.from=0,.to=100};
		CHECK(gui_motion_adapter_start(f.adapter,&many)==0);
	}
	{
		struct gui_motion_action full={.key=key(&f,1,99),.token=GUI_MOTION_PANEL_IN,.from=0,.to=100};
		full.key.group=2;
		CHECK(gui_motion_adapter_start(f.adapter,&full)<0);
	}
	CHECK(f.requests==requests+1);
	grant(&f,6,100*NS_PER_MS);
	CHECK(gui_motion_adapter_pending(f.adapter)==8&&!f.cookie&&f.requests==requests+1);
	presented(&f);
	CHECK(f.cookie&&f.requests==requests+2);
	gui_motion_adapter_destroy(f.adapter);
}

static void cadence(void){
	static const unsigned rates[]={60,90,120};
	int32_t values[3][7];
	for(unsigned i=0;i<3;i++){
		struct fixture f={0};
		setup(&f);
		struct gui_motion_action action={
			.key=key(&f,1,1),.token=GUI_MOTION_PANEL_OUT,.from=10000,.to=0,
		};
		CHECK(gui_motion_adapter_start(f.adapter,&action)==0);
		unsigned n=0;
		for(;f.cookie&&n<rates[i];n++){
			uint64_t ns=1000000000ULL*n/rates[i];
			grant(&f,n+1,ns);
			CHECK(gui_motion_adapter_pending(f.adapter)==1);
			if(!(n%(rates[i]/30))&&n/(rates[i]/30)<6)values[i][n/(rates[i]/30)]=f.value;
			presented(&f);
		}
		CHECK(f.value==0&&!f.cookie&&n==1+(180U*rates[i]+999U)/1000U);
		values[i][6]=f.value;
		unsigned requests=f.requests,applies=f.applies;
		for(unsigned j=0;j<10*rates[i];j++)
			grant(&f,n+j+1,1000000000ULL*(n+j)/rates[i]);
		CHECK(f.requests==requests&&f.applies==applies&&!f.cookie);
		gui_motion_adapter_destroy(f.adapter);
	}
	for(unsigned i=0;i<7;i++)CHECK(values[0][i]==values[1][i]&&values[1][i]==values[2][i]);
}

static void clockless(void){
	const struct gui_motion_adapter_ops idle={.live=live,.apply=apply};
	struct fixture f={0};
	f.adapter=gui_motion_adapter_create(0,0,&idle,&f);
	CHECK(f.adapter);
	f.life[1]=gui_motion_adapter_bind(f.adapter,1);
	struct gui_motion_action action={
		.key=key(&f,1,1),.token=GUI_MOTION_PANEL_IN,.from=0,.to=100,
	};
	gui_motion_adapter_set_mode(f.adapter,GUI_MOTION_FULL);
	CHECK(gui_motion_adapter_follow(f.adapter,action.key,0,50)==0);
	CHECK(f.value==50&&f.direct==1&&!f.snapped&&!f.finished);
	CHECK(gui_motion_adapter_follow(f.adapter,action.key,50,50)==0&&f.direct==1);
	CHECK(gui_motion_adapter_follow(f.adapter,action.key,50,35)==0&&f.value==35&&f.direct==2);
	CHECK(gui_motion_adapter_start(f.adapter,&action)==0&&f.value==100&&f.snapped==1);
	gui_motion_adapter_set_mode(f.adapter,GUI_MOTION_REDUCED);
	CHECK(gui_motion_adapter_follow(f.adapter,action.key,100,50)==0&&f.value==100&&f.direct==2);
	CHECK(!gui_motion_adapter_cookie(f.adapter)&&!gui_motion_adapter_pending(f.adapter));
	gui_motion_adapter_destroy(f.adapter);
}

static struct gui_motion_action shade(const struct fixture*f){
	return (struct gui_motion_action){
		.key={.owner=1,.life=f->life[1],.group=1,.scene=1},
		.token=GUI_MOTION_PANEL_IN,.from=0,.to=10000,
	};
}

static void invalid_and_expired(void){
	struct fixture f={0};
	setup(&f);
	struct gui_motion_action action=shade(&f);
	CHECK(gui_motion_adapter_start(f.adapter,&action)==0);
	grant(&f,5,100*NS_PER_MS);
	presented(&f);
	uint64_t cookie=f.cookie;
	unsigned requests=f.requests;
	struct gui_motion_frame good=frame(&f,6,130*NS_PER_MS);
	good.deadline_ns=145*NS_PER_MS;
	for(unsigned i=0;i<12;i++){
		struct gui_motion_frame bad=good;
		uint64_t ticket=cookie;
		uint64_t received=good.frame_time_ns;
		switch(i){
		case 0:ticket--;break;
		case 1:bad.output++;break;
		case 2:bad.generation--;break;
		case 3:bad.sequence=5;break;
		case 4:bad.sequence=4;break;
		case 5:bad.frame_time_ns=99*NS_PER_MS;break;
		case 6:bad.source=GUI_MOTION_NO_SOURCE;break;
		case 7:bad.timing_valid=true;break;
		case 8:bad.source=GUI_MOTION_SOFTWARE+1;break;
		case 9:bad.source=GUI_MOTION_VBLANK;break;
		case 10:bad.deadline_ns=bad.frame_time_ns;break;
		case 11:received--;break;
		}
		gui_motion_adapter_grant(f.adapter,ticket,&bad,received);
		CHECK(f.applies==1&&f.value==0&&f.cookie==cookie&&f.requests==requests);
		CHECK(!f.cancels&&!f.finished&&!gui_motion_adapter_pending(f.adapter));
	}
	f.cookie=0;
	gui_motion_adapter_grant(f.adapter,cookie,&good,good.deadline_ns);
	CHECK(f.applies==1&&f.value==0&&!gui_motion_adapter_pending(f.adapter)&&!f.finished&&!f.cancels);
	CHECK(f.cookie&&f.cookie!=cookie&&f.requests==requests+1);
	gui_motion_adapter_grant(f.adapter,cookie,&good,good.frame_time_ns);
	CHECK(f.applies==1&&!gui_motion_adapter_pending(f.adapter));
	grant(&f,7,150*NS_PER_MS);
	CHECK(f.value>0&&f.value<action.to&&gui_motion_adapter_pending(f.adapter)==1);
	presented(&f);
	gui_motion_adapter_destroy(f.adapter);
}

static void loss(void){
	for(unsigned i=0;i<4;i++){
		struct fixture f={0};
		setup(&f);
		struct gui_motion_action action=shade(&f);
		CHECK(gui_motion_adapter_start(f.adapter,&action)==0);
		grant(&f,1,100*NS_PER_MS);
		presented(&f);
		uint64_t cookie=f.cookie;
		struct gui_motion_frame g=frame(&f,2,120*NS_PER_MS);
		if(i==0)g.connected=false;
		if(i==1)g.error=EIO;
		if(i==2)g.error=ETIMEDOUT;
		if(i<3)gui_motion_adapter_grant(f.adapter,cookie,&g,g.frame_time_ns);
		else gui_motion_adapter_lost(f.adapter);
		CHECK(f.cancels==1&&f.closes==1&&!f.cookie&&!gui_motion_adapter_cookie(f.adapter));
		CHECK(f.snapped==1&&f.value==action.to&&!f.finished&&!gui_motion_adapter_pending(f.adapter));
		gui_motion_adapter_lost(f.adapter);
		gui_motion_adapter_set_mode(f.adapter,GUI_MOTION_FULL);
		CHECK(gui_motion_adapter_start(f.adapter,&action)==-ENODEV);
		CHECK(gui_motion_adapter_follow(f.adapter,action.key,10000,0)==-ENODEV);
		g.connected=true;g.error=0;
		gui_motion_adapter_grant(f.adapter,cookie,&g,g.frame_time_ns);
		CHECK(f.requests==2&&f.applies==2&&!gui_motion_adapter_pending(f.adapter));
		gui_motion_adapter_destroy(f.adapter);
		CHECK(f.closes==1);
	}

	struct fixture f={0};
	setup(&f);
	struct gui_motion_action action=shade(&f);
	CHECK(gui_motion_adapter_start(f.adapter,&action)==0);
	grant(&f,1,100*NS_PER_MS);
	CHECK(gui_motion_adapter_pending(f.adapter)==1&&!f.cookie);
	gui_motion_adapter_lost(f.adapter);
	gui_motion_adapter_presented(f.adapter,1,true);
	CHECK(!gui_motion_adapter_pending(f.adapter)&&f.closes==1&&!f.cancels&&!f.finished);
	gui_motion_adapter_destroy(f.adapter);
}

static void revoke_and_reject(void){
	struct fixture f={0};
	setup(&f);
	struct gui_motion_action action=shade(&f);
	CHECK(gui_motion_adapter_start(f.adapter,&action)==0);
	grant(&f,1,100*NS_PER_MS);presented(&f);
	grant(&f,2,155*NS_PER_MS);presented(&f);
	int32_t accepted=f.value;
	grant(&f,3,320*NS_PER_MS);
	CHECK(f.value==action.to&&!f.finished&&gui_motion_adapter_pending(f.adapter)==1);
	gui_motion_adapter_presented(f.adapter,3,false);
	CHECK(!f.finished&&f.cookie&&!gui_motion_adapter_pending(f.adapter));
	action.from=10000;action.to=0;action.token=GUI_MOTION_PANEL_OUT;
	CHECK(gui_motion_adapter_start(f.adapter,&action)==0);
	CHECK(f.cancel_value==accepted);
	grant(&f,4,325*NS_PER_MS);
	CHECK(f.value==accepted&&gui_motion_adapter_pending(f.adapter)==1);
	f.on_sample=CALLBACK_FORGET;
	presented(&f);
	grant(&f,5,350*NS_PER_MS);
	CHECK(!gui_motion_adapter_pending(f.adapter)&&!f.cookie&&!f.finished);
	CHECK(gui_motion_adapter_start(f.adapter,&action)==-ESTALE);
	f.life[1]=gui_motion_adapter_bind(f.adapter,1);
	CHECK(f.life[1]&&f.life[1]!=action.key.life);
	action=shade(&f);
	CHECK(gui_motion_adapter_start(f.adapter,&action)==0);
	grant(&f,6,360*NS_PER_MS);
	gui_motion_adapter_presented(f.adapter,5,true);
	CHECK(gui_motion_adapter_pending(f.adapter)==1&&!f.cookie&&!f.finished);
	presented(&f);
	grant(&f,7,580*NS_PER_MS);
	presented(&f);
	CHECK(f.finished==1&&f.value==action.to&&!f.cookie);
	/* A revoked owner with a live request must not receive a late sample. */
	action=shade(&f);
	CHECK(gui_motion_adapter_start(f.adapter,&action)==0);
	uint64_t stale=f.cookie;
	gui_motion_adapter_forget(f.adapter,1,f.life[1]);
	CHECK(stale&&!f.cookie&&f.cancels==1);
	unsigned applies=f.applies;
	struct gui_motion_frame late=frame(&f,8,600*NS_PER_MS);
	gui_motion_adapter_grant(f.adapter,stale,&late,late.frame_time_ns);
	CHECK(f.applies==applies&&f.finished==1&&!gui_motion_adapter_pending(f.adapter));
	gui_motion_adapter_destroy(f.adapter);
}

static void callback_reentry(void){
	struct fixture f={0};
	setup(&f);
	struct gui_motion_action action=shade(&f);
	CHECK(gui_motion_adapter_start(f.adapter,&action)==0);
	grant(&f,1,100*NS_PER_MS);presented(&f);
	grant(&f,2,150*NS_PER_MS);presented(&f);
	int32_t accepted=f.value;
	f.replacement=action;
	f.replacement.to=2000;
	f.on_sample=CALLBACK_REENTER;
	grant(&f,3,180*NS_PER_MS);
	CHECK(f.cancelled==2&&f.first_cancel_value==accepted&&accepted>0&&f.cancel_value==0&&f.cookie);
	CHECK(!gui_motion_adapter_pending(f.adapter));
	grant(&f,4,190*NS_PER_MS);
	CHECK(f.value==2000&&gui_motion_adapter_pending(f.adapter)==1);
	presented(&f);
	CHECK(f.finished==1&&!f.cookie);
	gui_motion_adapter_destroy(f.adapter);
}

static void callback_destroy(void){
	struct fixture f={0};
	setup(&f);
	struct gui_motion_action action=shade(&f),second=action;
	second.key=key(&f,2,1);
	CHECK(gui_motion_adapter_start(f.adapter,&action)==0);
	CHECK(gui_motion_adapter_start(f.adapter,&second)==0);
	f.on_sample=CALLBACK_DESTROY;
	grant(&f,1,100*NS_PER_MS);
	CHECK(!f.adapter&&f.applies==1&&f.requests==1&&f.closes==1&&!f.cookie&&!f.finished);
}

static void reduced_effects(void){
	static const enum gui_motion_token effects[]={
		GUI_MOTION_PANEL_IN,GUI_MOTION_PANEL_OUT,GUI_MOTION_PAGE_PUSH,GUI_MOTION_PAGE_POP,GUI_MOTION_FEEDBACK,
	};
	struct fixture f={0};
	setup(&f);
	gui_motion_adapter_set_mode(f.adapter,GUI_MOTION_REDUCED);
	for(unsigned i=0;i<sizeof(effects)/sizeof(*effects);i++){
		struct gui_motion_action action=shade(&f);
		action.token=effects[i];
		CHECK(gui_motion_adapter_start(f.adapter,&action)==0);
		CHECK(f.value==action.to&&f.snapped==i+1&&!f.requests&&!gui_motion_adapter_pending(f.adapter));
	}
	gui_motion_adapter_destroy(f.adapter);
}

int gui_motion_adapter_test(int argc,char**argv){
	static const struct {const char*name;void(*run)(void);} cases[]={
		{"timeline",timeline},{"follow-cancel-reenter",follow_cancel_reenter},{"reduced-budget",reduced_and_budget},
		{"cadence",cadence},{"clockless",clockless},{"invalid-expired",invalid_and_expired},{"provider-loss",loss},
		{"revoke-reject",revoke_and_reject},{"callback-reentry",callback_reentry},{"callback-destroy",callback_destroy},
		{"reduced-effects",reduced_effects},
	};
	/* The kernel passes --test when this applet is the guest init. */
	const char*filter=argc>1&&strcmp(argv[1],"--test")?argv[1]:NULL;
	bool selected=false;
	for(unsigned i=0;i<sizeof(cases)/sizeof(*cases);i++){
		if(filter&&strcmp(filter,cases[i].name))continue;
		test_name=cases[i].name;
		cases[i].run();
		selected=true;
	}
	if(!selected)return 2;
	if(failures)return 1;
	puts("desktop-motion-panel passed");
	return 0;
}
