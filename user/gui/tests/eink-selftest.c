/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<gui/eink.h>
#include<errno.h>
#include<stdio.h>
#include<string.h>

static unsigned failures;

static void check(bool condition,const char*message){
	if(condition)return;
	failures++;
	printf("FAIL: %s\n",message);
}

static void test_policy(void){
	gui_eink_policy policy;
	gui_eink_state state={0},immediate={0};
	check(gui_eink_policy_init(&policy,800,600)==0&&policy.refresh_hz==1&&
		policy.partial_limit==3&&policy.update_ms==120&&!policy.animations,
		"E-ink defaults use a slow update clock, bounded partial updates, and no animation");
	check(gui_eink_policy_init(&policy,0,600)<0&&errno==EINVAL,
		"invalid output geometry is rejected");
	check(gui_eink_begin(&policy,&state,0,0,100,100,false,1,1000)==0&&state.pending,
		"bounded damage starts a partial update");
	check(gui_eink_complete(&policy,&state,1119)<0&&errno==EAGAIN,
		"completion before the waveform interval is rejected");
	check(gui_eink_complete(&policy,&state,1120)==0&&state.completed==1&&
		state.partial_updates==1,"partial completion is reported after the waveform interval");
	check(gui_eink_begin(&policy,&state,0,0,801,100,false,2,2000)<0&&errno==EINVAL,
		"damage outside the output is rejected");
	check(gui_eink_begin(&policy,&state,0,0,800,600,false,2,2000)<0&&errno==EAGAIN,
		"the refresh cap rejects an update before the next period");
	check(gui_eink_begin(&policy,&state,0,0,800,600,true,2,2120)==0&&
		gui_eink_complete(&policy,&state,2240)==0&&state.full_updates==1&&
		state.partial_updates==0,"a full refresh clears the partial update budget");
	check(gui_eink_begin(&policy,&state,0,0,100,100,false,3,3239)<0&&errno==EAGAIN,
		"the refresh cap applies before full refresh completion boundary");
	check(gui_eink_begin(&policy,&state,0,0,100,100,false,3,2000)<0&&errno==ESTALE,
		"backward timestamps cannot bypass the refresh cap");
	check(gui_eink_begin(&policy,&state,0,0,100,100,false,3,3240)==0&&
		state.pending,"partial updates resume at the next refresh period");
	check(gui_eink_begin(&policy,&state,0,0,100,100,false,4,3240)<0&&errno==EBUSY,
		"a second update cannot overlap a pending waveform");
	check(gui_eink_note_present(&policy,&state,false,4,3241)<0&&errno==ESTALE,
		"a note cannot bypass a pending update");
	check(gui_eink_complete(&policy,&state,3360)==0&&state.partial_updates==1,
		"the pending partial update completes once");
	check(gui_eink_begin(&policy,&state,0,0,799,600,true,5,4241)<0&&errno==EINVAL,
		"a full refresh must cover the complete output");
	check(gui_eink_begin(&policy,&state,0,0,100,100,false,5,4360)==0&&
		gui_eink_complete(&policy,&state,4480)==0&&state.partial_updates==2,
		"a second partial update consumes another ghosting budget slot");
	check(gui_eink_begin(&policy,&state,0,0,100,100,false,6,5480)==0&&
		gui_eink_complete(&policy,&state,5600)==0&&state.partial_updates==3,
		"a third partial update reaches the ghosting budget");
	check(gui_eink_full_refresh_due(&policy,&state)&&
		gui_eink_begin(&policy,&state,0,0,100,100,false,7,6600)<0&&errno==EAGAIN,
		"the ghosting budget forces a full refresh");
	check(gui_eink_begin(&policy,&state,0,0,800,600,true,7,6600)==0&&
		gui_eink_complete(&policy,&state,6720)==0&&state.partial_updates==0&&
		state.full_updates==2,"a forced full refresh clears ghosting state");
	check(gui_eink_note_present(&policy,&state,false,8,3000)<0&&errno==ESTALE,
		"backward timestamps cannot bypass a completed refresh");
	check(gui_eink_note_present(&policy,&immediate,false,1,0)==0&&
		immediate.submitted==1&&immediate.completed==1&&
		immediate.partial_updates==1,
		"an immediate partial present records submission and completion together");
	check(gui_eink_note_present(&policy,&immediate,false,2,999)<0&&errno==EAGAIN,
		"an immediate present still observes the refresh cap");
	check(gui_eink_note_present(&policy,&immediate, true,2,1000)==0&&
		immediate.full_updates==1&&immediate.partial_updates==0,
		"an immediate full present clears the partial update budget");
}

int main(void){
	test_policy();
	if(failures){
		printf("ff-eink: %u failure(s)\n",failures);
		return 1;
	}
	puts("ff-eink: all checks passed");
	return 0;
}
