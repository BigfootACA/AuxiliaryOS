// SPDX-License-Identifier: LGPL-3.0-or-later
#include<errno.h>
#include<string.h>
#include"provider.h"

struct policy_provider{
	unsigned driving,requested,effective,battery,thermal,requested_hz,refresh_hz;
	uint64_t limits_revision;
	bool connected;
};

static void policy_effective(struct policy_provider*state){
	unsigned cap=state->thermal>=2||state->battery<=5?0:
		state->thermal||state->battery<20?1:2;
	state->effective=state->requested<cap?state->requested:cap;
	unsigned refresh=cap==0?30:cap==1?60:120;
	state->refresh_hz=state->requested_hz<refresh?state->requested_hz:refresh;
	if(!state->connected)state->driving=0;
}

static int policy_configure(struct test_provider*provider,ipcbus_view args){
	struct policy_provider*state=provider->data;
	(void)args;
	*state=(struct policy_provider){.battery=100,.requested=2,.requested_hz=120,.connected=true,.limits_revision=1};
	policy_effective(state);
	return 1;
}

static int policy_inject(struct test_provider*provider,ipcbus_view args){
	struct policy_provider*state=provider->data,next=*state;
	int64_t battery,thermal,profile,refresh;
	bool connected;
	if(!test_provider_integer(args,"battery",0,100,&battery)||
		!test_provider_integer(args,"thermal",0,2,&thermal)||
		!test_provider_integer(args,"requestedProfile",0,2,&profile)||
		!test_provider_integer(args,"requestedHz",1,240,&refresh)||
		!ipcbus_view_bool(ipcbus_view_get(args,"connected"),&connected))return -EINVAL;
	if(test_provider_string(args,"driving","unknown"))next.driving=0;
	else if(test_provider_string(args,"driving","parked"))next.driving=1;
	else if(test_provider_string(args,"driving","moving"))next.driving=2;
	else return -EINVAL;
	next.battery=(unsigned)battery;
	next.thermal=(unsigned)thermal;
	next.requested=(unsigned)profile;
	next.requested_hz=(unsigned)refresh;
	next.connected=connected;
	if(next.battery!=state->battery||next.thermal!=state->thermal||next.requested_hz!=state->requested_hz)
		next.limits_revision++;
	policy_effective(&next);
	bool changed=next.driving!=state->driving||next.requested!=state->requested||
		next.connected!=state->connected||next.limits_revision!=state->limits_revision;
	*state=next;
	return changed?1:0;
}

static void policy_write(struct test_provider*provider,ipcbus_writer*writer){
	struct policy_provider*state=provider->data;
	test_provider_text(writer,"driving",state->driving==1?"parked":state->driving==2?"moving":"unknown");
	test_provider_bool(writer,"restricted",!provider->active||state->driving!=1);
	test_provider_bool(writer,"connected",state->connected);
	test_provider_int(writer,"battery",state->battery);
	test_provider_int(writer,"thermal",state->thermal);
	test_provider_int(writer,"requestedProfile",state->requested);
	test_provider_int(writer,"effectiveProfile",state->effective);
	test_provider_int(writer,"refreshCapHz",state->refresh_hz);
	test_provider_int(writer,"limitsRevision",(int64_t)state->limits_revision);
	test_provider_text(writer,"reason",!state->connected?"missing-signal":
		state->thermal>=2?"thermal":state->battery<=5?"battery":
		state->thermal?"thermal":state->battery<20?"battery":"requested");
}

static void policy_revoke(struct test_provider*provider){
	struct policy_provider*state=provider->data;
	state->connected=false;
	state->driving=0;
}

static const struct test_provider_ops policy_ops={
	.name="policy",.size=sizeof(struct policy_provider),
	.configure=policy_configure,.inject=policy_inject,.write=policy_write,.revoke=policy_revoke,
};
USER_INITDATA(test_policy,USER_INITDATA_TEST_PROVIDER,&policy_ops);
