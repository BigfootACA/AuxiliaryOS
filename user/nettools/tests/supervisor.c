/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<sys/wait.h>
#include<sys/stat.h>
#include"../netd/netd.h"
#include"tests.h"

static void init_netd(netd*n){
	netd_child*child;
	memset(n,0,sizeof(*n));
	child=&n->children[NETD_CHILD_DHCPD];
	n->bus=-1;
	n->state_prop=-1;
	child->state_prop=-1;
	strlcpy(n->epoch,"0123456789abcdef0123456789abcdef",sizeof(n->epoch));
	strlcpy(child->epoch,n->epoch,sizeof(child->epoch));
	child->generation=7;
	child->last_exit=-1;
	child->last_signal=-1;
}

static int test_child_exit(void){
	static netd n;
	struct test_result r={0};
	uint64_t before;
	netd_child*child;
	init_netd(&n);
	child=&n.children[NETD_CHILD_DHCPD];
	before=net_now_ms();
	child->pid=1001;
	strlcpy(child->state,"registered",sizeof(child->state));
	netd_child_exited(&n,1<<8);
	test_check(&r,child->pid==0&&child->last_exit==1,
		"reap and record the tracked child exit");
	test_check(&r,!strcmp(child->state,"backoff")&&
		child->restart_count==1&&child->restart_deadline>before,
		"enter bounded restart backoff after a child exit");
	for(unsigned i=2;i<=5;i++){
		child->pid=1000+i;
		netd_child_exited(&n,1<<8);
	}
	test_check(&r,child->restart_count==5&&
		!strcmp(child->state,"failed")&&child->window_crashes>=5,
		"stop restarting after five crashes in one window");
	return (int)r.failed;
}

static int test_stop_and_ready(void){
	static netd n;
	struct test_result r={0};
	netd_child*child;
	init_netd(&n);
	child=&n.children[NETD_CHILD_DHCPD];
	child->pid=2001;
	child->stop_requested=true;
	netd_child_exited(&n,0);
	test_check(&r,!strcmp(child->state,"stopped")&&
		!child->stop_requested,"record a requested stop without retrying");
	child->pid=2002;
	child->stop_requested=true;
	child->restart_requested=true;
	netd_child_exited(&n,0);
	test_check(&r,!strcmp(child->state,"backoff")&&
		!child->restart_requested,"allow an explicit restart after stopping");
	child->pid=2003;
	strlcpy(child->state,"ready",sizeof(child->state));
	child->ready_since=net_now_ms()-61000;
	child->restart_count=3;
	child->window_crashes=4;
	netd_supervisor_poll(&n,0);
	test_check(&r,child->restart_count==0&&child->window_crashes==0,
		"reset the crash budget after a minute of readiness");
	return (int)r.failed;
}

static int expired_event(netd*n,int bus,const char*epoch,uint64_t generation){
	ipcbus_writer w;
	const void*data;
	size_t length;
	int r;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"epoch");ipcbus_write_string(&w,epoch);
	ipcbus_write_key(&w,"generation");ipcbus_write_int(&w,generation);
	ipcbus_write_key(&w,"kind");ipcbus_write_string(&w,"expired");
	ipcbus_write_key(&w,"link");ipcbus_write_string(&w,"l1_1");
	ipcbus_write_key(&w,"lease_id");ipcbus_write_int(&w,4);
	ipcbus_write_map_end(&w);
	r=ipcbus_writer_finish(&w,&data,&length);
	if(!r)r=netd_dhcp_handle_event(n,bus,
		ipcbus_view_root(data,length,NULL));
	ipcbus_writer_fini(&w);
	return r;
}

static int test_event_generation(void){
	static netd n;
	struct test_result r={0};
	netd_child*child;
	init_netd(&n);
	child=&n.children[NETD_CHILD_DHCPD];
	child->bus=7;
	n.nconnections=1;
	strlcpy(n.connections[0].link,"l1_1",sizeof(n.connections[0].link));
	strlcpy(n.connections[0].state,"connected",
		sizeof(n.connections[0].state));
	n.connections[0].lease=cJSON_CreateObject();
	n.connections[0].dhcp_started=true;
	test_check(&r,expired_event(&n,7,"ffffffffffffffffffffffffffffffff",7)==0&&
		n.connections[0].lease,"ignore an event from an old manager epoch");
	test_check(&r,expired_event(&n,7,n.epoch,8)==0&&
		n.connections[0].lease,"ignore an event from an old child generation");
	child->bus=8;
	test_check(&r,expired_event(&n,7,n.epoch,7)==0&&
		n.connections[0].lease,
		"ignore an event from another child bus");
	child->bus=7;
	test_check(&r,expired_event(&n,7,n.epoch,7)==0&&
		!n.connections[0].lease&&!n.connections[0].dhcp_started,
		"accept expiry only from the current child generation");
	return (int)r.failed;
}

static int test_lease_validation(void){
	static netd n;
	static const char*const invalid[]={
		"{\"address\":\"127.0.0.1\",\"prefix\":24}",
		"{\"address\":\"224.0.0.1\",\"prefix\":24}",
		"{\"address\":\"240.0.0.1\",\"prefix\":24}",
		"{\"address\":\"192.0.2.0\",\"prefix\":24}",
		"{\"address\":\"192.0.2.10\",\"prefix\":0}",
		"{\"address\":\"192.0.2.10\",\"prefix\":24,\"server\":\"bad\"}",
		"{\"address\":\"192.0.2.10\",\"prefix\":24,"
		"\"routers\":[\"192.0.2.1\",\"bad\"]}",
		"{\"address\":\"192.0.2.10\",\"prefix\":24,\"routers\":\"192.0.2.1\"}",
		"{\"address\":\"192.0.2.10\",\"prefix\":24,\"dns\":[\"224.0.0.1\"]}",
		"{\"address\":\"192.0.2.10\",\"prefix\":24,"
		"\"routes\":[{\"destination\":\"192.0.2.1/24\","
		"\"gateway\":\"192.0.2.1\"}]}",
		"{\"address\":\"192.0.2.10\",\"prefix\":24,"
		"\"routes\":[{\"destination\":\"0.0.0.1/8\","
		"\"gateway\":\"192.0.2.1\"}]}",
		"{\"address\":\"192.0.2.10\",\"prefix\":24,"
		"\"routes\":[{\"destination\":\"127.0.0.0/8\","
		"\"gateway\":\"192.0.2.1\"}]}",
		"{\"address\":\"192.0.2.10\",\"prefix\":24,"
		"\"routes\":[{\"destination\":\"224.0.0.0/4\","
		"\"gateway\":\"192.0.2.1\"}]}",
		"{\"address\":\"192.0.2.10\",\"prefix\":24,"
		"\"routes\":[{\"destination\":\"192.0.2.0/24\","
		"\"gateway\":\"224.0.0.1\"}]}",
		"{\"address\":\"192.0.2.10\",\"prefix\":24,"
		"\"routes\":[{\"destination\":\"192.0.2.0/24\",\"gateway\":4}]}",
		"{\"address\":\"192.0.2.10\",\"prefix\":24,"
		"\"routes\":[{\"destination\":\"default\","
		"\"gateway\":\"192.0.2.1\"}]}",
	};
	static const char*const valid[]={
		"{\"address\":\"192.0.2.10\",\"prefix\":24}",
		"{\"address\":\"192.0.2.0\",\"prefix\":31}",
		"{\"address\":\"192.0.2.10\",\"prefix\":32,"
		"\"server\":\"192.0.2.1\",\"routers\":[\"192.0.2.1\"],"
		"\"dns\":[\"192.0.2.2\"],\"ntp\":[\"192.0.2.3\"],"
		"\"routes\":[{\"destination\":\"198.51.100.0/24\","
		"\"gateway\":\"192.0.2.1\"},"
		"{\"destination\":\"0.0.0.0/1\","
		"\"gateway\":\"192.0.2.1\"},"
		"{\"destination\":\"0.0.0.0/7\","
		"\"gateway\":\"192.0.2.1\"},"
		"{\"destination\":\"0.0.0.0/0\","
		"\"gateway\":\"192.0.2.1\"}]}",
	};
	struct test_result r={0};
	cJSON*lease,*network;
	init_netd(&n);
	n.nprofiles=1;
	strlcpy(n.profiles[0].id,"p1",sizeof(n.profiles[0].id));
	n.profiles[0].value=cJSON_CreateObject();
	network=cJSON_CreateObject();
	cJSON_AddBoolToObject(network,"dhcp",true);
	cJSON_AddItemToObject(n.profiles[0].value,"network",network);
	n.nconnections=1;
	strlcpy(n.connections[0].profile,"p1",sizeof(n.connections[0].profile));
	lease=cJSON_CreateObject();
	cJSON_AddStringToObject(lease,"address","192.0.2.10");
	cJSON_AddNumberToObject(lease,"prefix",24);
	test_check(&r,netd_lease_valid(lease)&&
		netd_connection_dhcp(&n,&n.connections[0]),
		"accept a valid lease for a DHCP connection");
	cJSON_ReplaceItemInObject(lease,"address",
		cJSON_CreateString("192.0.2.10/24"));
	test_check(&r,!netd_lease_valid(lease),
		"reject a lease address that embeds a prefix");
	cJSON_ReplaceItemInObject(lease,"address",cJSON_CreateString("::1"));
	test_check(&r,!netd_lease_valid(lease),
		"reject a non-IPv4 lease address");
	cJSON_ReplaceItemInObject(lease,"address",cJSON_CreateString("192.0.2.10"));
	cJSON_ReplaceItemInObject(lease,"prefix",cJSON_CreateNumber(33));
	test_check(&r,!netd_lease_valid(lease),"reject a lease prefix above 32");
	cJSON_DeleteItemFromObject(lease,"prefix");
	test_check(&r,!netd_lease_valid(lease),"reject a lease without a prefix");
	cJSON_AddNumberToObject(lease,"prefix",24);
	for(size_t i=0;i<ARRAY_SIZE(invalid);i++){
		cJSON*parsed=cJSON_Parse(invalid[i]);
		test_check(&r,!parsed||!netd_lease_valid(parsed),
			"reject malformed lease addresses, servers and routes");
		cJSON_Delete(parsed);
	}
	for(size_t i=0;i<ARRAY_SIZE(valid);i++){
		cJSON*parsed=cJSON_Parse(valid[i]);
		test_check(&r,parsed&&netd_lease_valid(parsed),
			"accept validated lease addresses, servers and routes");
		cJSON_Delete(parsed);
	}
	cJSON_ReplaceItemInObject(n.profiles[0].value,"network",
		cJSON_Parse("{\"dhcp\":false}"));
	test_check(&r,!netd_connection_dhcp(&n,&n.connections[0]),
		"reject a lease report for a static connection");
	cJSON_Delete(lease);
	cJSON_Delete(n.profiles[0].value);
	return (int)r.failed;
}

static int test_route_defaults(void){
	struct test_result r={0};
	test_check(&r,netd_route_is_default("default")&&
		netd_route_is_default("0.0.0.0/0")&&
		netd_route_is_default("0.0.0.0/1")&&
		netd_route_is_default("128.0.0.0/1"),
		"treat IPv4 default splits as default routes");
	test_check(&r,netd_route_is_default("::/0")&&
		netd_route_is_default("::/1")&&
		netd_route_is_default("8000::/1"),
		"treat IPv6 default splits as default routes");
	test_check(&r,!netd_route_is_default("192.0.2.0/24")&&
		!netd_route_is_default("128.0.0.0/2")&&
		!netd_route_is_default("0.0.0.0/2")&&
		!netd_route_is_default("1.0.0.0/1")&&
		!netd_route_is_default("default/0")&&
		!netd_route_is_default("0.0.0.0/0x"),
		"keep ordinary and malformed routes out of the default set");
	return (int)r.failed;
}

static int test_mtu_restore(void){
	struct test_result r={0};
	cJSON*network=cJSON_CreateObject();
	test_check(&r,!netd_mtu_restore(network,0),
		"leave the MTU alone without a saved value");
	test_check(&r,netd_mtu_restore(network,9000)==9000,
		"restore the MTU from before the lease");
	cJSON_AddNumberToObject(network,"mtu",1500);
	test_check(&r,netd_mtu_restore(network,9000)==1500,
		"prefer the configured interface MTU");
	cJSON_ReplaceItemInObject(network,"mtu",cJSON_CreateNumber(0));
	test_check(&r,netd_mtu_restore(network,9000)==9000,
		"ignore an invalid configured MTU when restoring");
	cJSON_Delete(network);
	return (int)r.failed;
}

static int test_lease_mtu(void){
	struct test_result r={0};
	cJSON*network=cJSON_CreateObject();
	cJSON*lease=cJSON_CreateObject();
	unsigned saved=0,next_saved=0;
	int active=0,next_lease=0;
	cJSON_AddNumberToObject(lease,"mtu",9000);
	test_check(&r,netd_lease_mtu_target(network,lease,active,saved,1500,
		&next_lease,&next_saved)==9000&&next_lease==9000&&
		next_saved==1500,
		"apply a lease MTU and remember the link MTU");
	active=next_lease;saved=next_saved;
	cJSON_DeleteItemFromObject(lease,"mtu");
	test_check(&r,netd_lease_mtu_target(network,lease,active,saved,9000,
		&next_lease,&next_saved)==1500&&!next_lease&&!next_saved,
		"restore the saved MTU when a renewal drops the option");
	active=0;saved=0;next_lease=-1;next_saved=1;
	test_check(&r,!netd_lease_mtu_target(network,lease,active,saved,9000,
		&next_lease,&next_saved)&&!next_lease&&!next_saved,
		"never ask a device to take an MTU no lease set");
	active=0;saved=0;
	cJSON_AddNumberToObject(lease,"mtu",9000);
	test_check(&r,netd_lease_mtu_target(network,lease,active,saved,9000,
		&next_lease,&next_saved)==9000&&next_lease==9000&&
		next_saved==9000,
		"record the current MTU when a lease repeats it after a restart");
	active=9000;saved=1500;
	cJSON_DeleteItemFromObject(lease,"mtu");
	test_check(&r,netd_lease_mtu_target(network,lease,active,saved,9000,
		&next_lease,&next_saved)==1500&&!next_lease&&!next_saved,
		"restore the persisted MTU after a restart");
	active=0;saved=0;
	cJSON_AddNumberToObject(network,"mtu",1400);
	cJSON_AddNumberToObject(lease,"mtu",9000);
	test_check(&r,netd_lease_mtu_target(network,lease,active,saved,1500,
		&next_lease,&next_saved)==9000&&next_saved==1500,
		"prefer a lease MTU over the configured MTU");
	active=next_lease;saved=next_saved;
	cJSON_DeleteItemFromObject(lease,"mtu");
	test_check(&r,netd_lease_mtu_target(network,lease,active,saved,9000,
		&next_lease,&next_saved)==1400&&!next_lease&&!next_saved,
		"restore the configured MTU when the lease drops its own");
	cJSON_Delete(lease);
	cJSON_Delete(network);
	return (int)r.failed;
}

static int test_lease_mtu_apply(void){
	struct test_result r={0};
	static netd n;
	static netd_link link;
	static netd_connection connection;
	cJSON*network=cJSON_CreateObject();
	cJSON*lease=cJSON_CreateObject();
	init_netd(&n);
	strlcpy(link.id,"mtu-apply",sizeof(link.id));
	link.mtu=9000;
	cJSON_AddNumberToObject(lease,"mtu",9000);
	connection.lease=lease;
	connection.lease_mtu=9000;
	connection.saved_mtu=1500;
	test_check(&r,!netd_apply_lease_mtu(&n,&connection,&link,network),
		"renewing the same lease MTU makes no SetLink call");
	link.mtu=1500;
	connection.lease_mtu=0;
	connection.saved_mtu=0;
	test_check(&r,netd_apply_lease_mtu(&n,&connection,&link,network),
		"a changed lease MTU still reaches SetLink");
	cJSON_Delete(lease);
	cJSON_Delete(network);
	return (int)r.failed;
}

static int test_mtu_persistence(void){
	static const char state[]="/run/netd/mtu-selftest.json";
	struct test_result r={0};
	struct stat info;
	int lease=0;
	unsigned saved=0;
	netd_mtu_state_set_path(state);
	(void)netd_mtu_state_clear("mtu-test0");
	(void)netd_mtu_state_clear("mtu-test1");
	test_check(&r,!netd_mtu_state_load("mtu-test0",&lease,&saved)&&
		!lease&&!saved,
		"ignore missing saved lease MTU state");
	test_check(&r,!netd_mtu_state_save("mtu-test0",1400,9000)&&
		!lstat(state,&info)&&
		!netd_mtu_state_load("mtu-test0",&lease,&saved)&&
		lease==1400&&saved==9000,
		"persist the lease MTU and its predecessor to the test path");
	test_check(&r,!netd_mtu_state_save("mtu-test1",1300,9000)&&
		!netd_mtu_state_load("mtu-test0",&lease,&saved)&&
		lease==1400&&saved==9000,
		"keep other links' saved MTU when persisting");
	test_check(&r,!netd_mtu_state_clear("mtu-test0")&&
		!netd_mtu_state_load("mtu-test0",&lease,&saved)&&
		!lease&&!saved,
		"forget the saved MTU after restoring it");
	test_check(&r,!netd_mtu_state_clear("mtu-test1")&&
		lstat(state,&info)<0&&errno==ENOENT,
		"remove the test state file once no link is recorded");
	netd_mtu_state_set_path(NULL);
	return (int)r.failed;
}

int test_supervisor(void){
	int failed=0;
	failed+=test_child_exit();
	failed+=test_stop_and_ready();
	failed+=test_event_generation();
	failed+=test_lease_validation();
	failed+=test_route_defaults();
	failed+=test_mtu_restore();
	failed+=test_lease_mtu();
	failed+=test_lease_mtu_apply();
	failed+=test_mtu_persistence();
	printf("nettools supervisor test: %s\n",failed?"failed":"passed");
	return failed;
}
