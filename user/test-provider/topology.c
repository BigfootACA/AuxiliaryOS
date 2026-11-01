// SPDX-License-Identifier: LGPL-3.0-or-later
#include<errno.h>
#include<stdlib.h>
#include<string.h>
#include"provider.h"

struct topology_provider{
	int angle;
	bool known,connected,docked,pending_dock;
	uint64_t dock_since;
	unsigned posture;
};

static int topology_configure(struct test_provider*provider,ipcbus_view args){
	struct topology_provider*state=provider->data;
	(void)args;
	*state=(struct topology_provider){.angle=-1,.connected=true};
	return 1;
}

static int topology_inject(struct test_provider*provider,ipcbus_view args){
	struct topology_provider*data=provider->data,next=*data;
	bool connected,docked;
	int64_t angle;
	if(!ipcbus_view_bool(ipcbus_view_get(args,"connected"),&connected)||
		!ipcbus_view_bool(ipcbus_view_get(args,"dock"),&docked)||
		!test_provider_integer(args,"angle",-1,180,&angle))return -EINVAL;
	next.connected=connected;
	next.known=connected&&angle>=0;
	if(!next.known){next.angle=-1;next.posture=0;}
	else{
		next.angle=(int)angle;
		if(angle<=15)next.posture=1;
		else if(angle>=170)next.posture=3;
		else if(angle>=30&&angle<=155)next.posture=2;
	}
	if(!connected){
		next.docked=false;
		next.pending_dock=false;
		next.dock_since=provider->time_ms;
	}else{
		if(docked!=next.pending_dock){
			next.pending_dock=docked;
			next.dock_since=provider->time_ms;
		}
		if(provider->time_ms-next.dock_since>=200)next.docked=next.pending_dock;
	}
	bool changed=next.known!=data->known||next.connected!=data->connected||
		next.docked!=data->docked||next.posture!=data->posture;
	if(!changed&&next.known&&abs(next.angle-data->angle)>=3)changed=true;
	if(!changed)next.angle=data->angle;
	*data=next;
	return changed?1:0;
}

static void topology_write(struct test_provider*provider,ipcbus_writer*writer){
	struct topology_provider*state=provider->data;
	const char*posture="unknown";
	if(state->posture==1)posture="folded";
	else if(state->posture==2)posture="tabletop";
	else if(state->posture==3)posture="flat";
	test_provider_bool(writer,"connected",state->connected);
	test_provider_bool(writer,"known",state->known);
	test_provider_int(writer,"angle",state->angle);
	test_provider_text(writer,"posture",posture);
	test_provider_bool(writer,"dock",state->docked);
	ipcbus_write_key(writer,"regions");
	ipcbus_write_array_begin(writer);
	if(state->posture==2){
		for(int index=0;index<2;index++){
			ipcbus_write_map_begin(writer);
			test_provider_int(writer,"x",0);
			test_provider_int(writer,"y",index?410:0);
			test_provider_int(writer,"width",800);
			test_provider_int(writer,"height",390);
			ipcbus_write_map_end(writer);
		}
	}
	ipcbus_write_array_end(writer);
}

static void topology_revoke(struct test_provider*provider){
	struct topology_provider*state=provider->data;
	*state=(struct topology_provider){.angle=-1};
}

static const struct test_provider_ops topology_ops={
	.name="topology",.size=sizeof(struct topology_provider),
	.configure=topology_configure,.inject=topology_inject,
	.write=topology_write,.revoke=topology_revoke,
};
USER_INITDATA(test_topology,USER_INITDATA_TEST_PROVIDER,&topology_ops);
