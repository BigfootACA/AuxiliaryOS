/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<sys/stat.h>
#include<unistd.h>
#include"../netd/netd.h"
#include"tests.h"

static void init_netd(netd*n){
	memset(n,0,sizeof(*n));
	n->bus=-1;
	n->state_prop=-1;
	strlcpy(n->epoch,"0123456789abcdef0123456789abcdef",sizeof(n->epoch));
}

static int dhcp_event(netd*n,int bus,const char*kind,const char*link,
	int64_t lease_id,uint64_t generation){
	ipcbus_writer w;
	const void*data;
	size_t length;
	int r;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"kind");ipcbus_write_string(&w,kind);
	ipcbus_write_key(&w,"link");ipcbus_write_string(&w,link);
	ipcbus_write_key(&w,"lease_id");ipcbus_write_int(&w,lease_id);
	ipcbus_write_key(&w,"client_generation");ipcbus_write_int(&w,generation);
	ipcbus_write_map_end(&w);
	r=ipcbus_writer_finish(&w,&data,&length);
	if(!r)r=netd_dhcp_handle_event(n,bus,
		ipcbus_view_root(data,length,NULL));
	ipcbus_writer_fini(&w);
	return r;
}

static int expired_event(netd*n,int bus,const char*link){
	return dhcp_event(n,bus,"expired",link,4,0);
}

static int test_event(void){
	static netd n;
	struct test_result r={0};
	init_netd(&n);
	n.nconnections=1;
	strlcpy(n.connections[0].link,"l1_1",sizeof(n.connections[0].link));
	strlcpy(n.connections[0].state,"connected",
		sizeof(n.connections[0].state));
	n.connections[0].operation_prop=-1;
	n.connections[0].lease=cJSON_CreateObject();
	test_check(&r,expired_event(&n,7,"l1_1")==0&&
		n.connections[0].lease&&!strcmp(n.connections[0].state,"connected"),
		"ignore a failure for a connection without a DHCP client");
	n.connections[0].dhcp_started=true;
	/* The old client's error was queued when its replacement started. */
	n.connections[0].dhcp_generation=2;
	test_check(&r,dhcp_event(&n,7,"error","l1_1",4,1)==0&&
		n.connections[0].lease&&n.connections[0].dhcp_started&&
		!strcmp(n.connections[0].state,"connected"),
		"keep the new lease after a replaced client's error");
	n.connections[0].dhcp_generation=0;
	test_check(&r,expired_event(&n,7,"unknown")==0&&
		n.connections[0].lease,"ignore an event for an unknown link");
	test_check(&r,expired_event(&n,7,"l1_1")==0&&
		!n.connections[0].lease&&!n.connections[0].dhcp_started,
		"withdraw a connection when its lease expires");
	return (int)r.failed;
}

static bool operation_is(netd*n,const char*path,const char*expected){
	ipcbus_result result={0};
	const char*state;
	bool matches=false;
	if(ipcbus_read_property(n->bus,path,"State",&result)<0)return false;
	state=ipcbus_view_string(ipcbus_view_get(result.value,"state"),NULL);
	matches=state&&!strcmp(state,expected);
	ipcbus_result_release(n->bus,&result);
	return matches;
}

static int renew_test_init(netd*n,netd_connection**connection){
	init_netd(n);
	if((n->bus=ipcbus_create())<0)return errno;
	n->nconnections=1;
	*connection=&n->connections[0];
	strlcpy((*connection)->id,"c00000001",sizeof((*connection)->id));
	strlcpy((*connection)->link,"l1_1",sizeof((*connection)->link));
	strlcpy((*connection)->state,"connected",sizeof((*connection)->state));
	(*connection)->state_prop=(*connection)->events=
		(*connection)->operation_prop=-1;
	(*connection)->dhcp_started=true;
	return 0;
}

static int begin_pending_renew(netd*n,netd_connection*c){
	char path[NETD_PATH_MAX];
	int r=netd_operation(n,c->id,"running",path,sizeof(path));
	if(r)return r;
	strlcpy(c->operation,path,sizeof(c->operation));
	c->renew_pending=true;
	return 0;
}

static int test_renew_generation(void){
	static netd n;
	struct test_result r={0};
	netd_connection*c;
	if(renew_test_init(&n,&c))return 1;
	n.generation=30;
	test_check(&r,!begin_pending_renew(&n,c),
		"create a pending DHCP renewal operation");
	c->kernel_applied=true;
	test_check(&r,!netd_operation_finish(&n,c,"done",NULL),
		"finish the applied DHCP renewal");
	test_check(&r,n.generation==31,
		"advance the renewal generation before operation completion");
	(void)ipcbus_destroy(n.bus);
	return (int)r.failed;
}
static void check_retry(struct test_result*r,netd*n,netd_connection*c,
	const char*name){
	char previous[NETD_PATH_MAX],operation[NETD_PATH_MAX];
	int status;
	strlcpy(previous,c->operation,sizeof(previous));
	c->dhcp_started=true;
	status=netd_connection_renew(n,c,operation,sizeof(operation));
	test_check(r,status!=EBUSY&&operation[0]&&
		strcmp(previous,operation)&&!strcmp(c->operation,operation),name);
	test_check(r,!c->renew_pending&&operation_is(n,operation,"failed"),
		"a retry publishes its own terminal operation state");
}

static int test_daemon_renew_failure(bool restart){
	static netd n;
	struct test_result r={0};
	netd_connection*c;
	if(renew_test_init(&n,&c))return 1;
	n.dhcpd.available=true;
	n.dhcpd.pid=123;
	test_check(&r,!begin_pending_renew(&n,c),
		"create an accepted DHCP renewal operation");
	if(restart)
		netd_service_ping_update(&n,&n.dhcpd,"dhcpd",0,124);
	else
		netd_service_ping_update(&n,&n.dhcpd,"dhcpd",ENOENT,0);
	test_check(&r,!c->renew_pending&&operation_is(&n,c->operation,"failed"),
		restart?"fail a pending renew when dhcpd restarts":
		"fail a pending renew when dhcpd disappears");
	check_retry(&r,&n,c,"allow another Renew after a daemon failure");
	(void)ipcbus_destroy(n.bus);
	return (int)r.failed;
}

static int test_renew_carrier_loss(void){
	static netd n;
	struct test_result result={0};
	netd_connection*connection;
	if(renew_test_init(&n,&connection))return 1;
	n.nlinks=n.nprofiles=1;
	netd_link*link=&n.links[0];
	strlcpy(link->id,connection->link,sizeof(link->id));
	link->present=true;
	strlcpy(connection->profile,"p1",sizeof(connection->profile));
	strlcpy(n.profiles[0].id,connection->profile,sizeof(n.profiles[0].id));
	n.profiles[0].value=cJSON_Parse("{\"network\":{\"dhcp\":true,\"dhcp_client\":{\"timeout_ms\":1000}}}");
	if(!n.profiles[0].value||begin_pending_renew(&n,connection)){
		test_check(&result,false,"prepare pending renewal for carrier loss");
		goto done;
	}
	connection->kernel_applied=true;
	char original[NETD_PATH_MAX];
	strlcpy(original,connection->operation,sizeof(original));
	test_check(&result,!netd_apply_connection(&n,connection,false)&&!connection->dhcp_started&&
		!connection->renew_pending&&operation_is(&n,original,"failed"),
		"carrier loss terminates the running renewal");
	usleep(1100000);
	test_check(&result,!netd_apply_connection(&n,connection,false)&&
		!connection->renew_pending&&operation_is(&n,original,"failed"),
		"renewal stays terminal beyond the DHCP timeout while carrier is down");
	link->carrier=true;
	check_retry(&result,&n,connection,"accept a new renewal after carrier recovery");
	test_check(&result,operation_is(&n,original,"failed"),
		"recovery preserves the original renewal result");
done:
	cJSON_Delete(n.profiles[0].value);
	ipcbus_destroy(n.bus);
	return (int)result.failed;
}

static int test_dhcp_failure_renew(const char*kind){
	static netd n;
	struct test_result r={0};
	netd_connection*c;
	char event_name[80],failure_name[96],retry_name[96];
	if(renew_test_init(&n,&c))return 1;
	snprintf(event_name,sizeof(event_name),"handle a DHCP %s event",kind);
	snprintf(failure_name,sizeof(failure_name),
		"finish a pending renew as failed after DHCP %s",kind);
	snprintf(retry_name,sizeof(retry_name),
		"allow another Renew after DHCP %s",kind);
	test_check(&r,!begin_pending_renew(&n,c),
		"create an accepted DHCP renewal operation");
	test_check(&r,!dhcp_event(&n,n.bus,kind,c->link,4,c->dhcp_generation),event_name);
	test_check(&r,!c->renew_pending&&operation_is(&n,c->operation,"failed"),
		failure_name);
	check_retry(&r,&n,c,retry_name);
	(void)ipcbus_destroy(n.bus);
	return (int)r.failed;
}

static int test_async_ping_failure(void){
	static const struct{
		int error,status,expected;
	}cases[]={
		{ETIMEDOUT,0,ETIMEDOUT},
		{ECANCELED,0,ECANCELED},
		{0,-EACCES,EACCES},
	};
	static netd n;
	struct test_result r={0};
	for(size_t i=0;i<ARRAY_SIZE(cases);i++){
		netd_connection*c;
		ipcbus_result state={0};
		ipcbus_message msg={.type=IPCBUS_MSG_REPLY,
			.error=cases[i].error,.status=cases[i].status};
		char expected[128];
		if(renew_test_init(&n,&c))return (int)r.failed+1;
		n.dhcpd.available=true;
		n.dhcpd.ping_pending=true;
		int setup=begin_pending_renew(&n,c);
		uint64_t before=net_now_ms();
		if(!setup)setup=netd_test_service_ping(&n,&msg);
		uint64_t after=net_now_ms();
		snprintf(expected,sizeof(expected),"dhcpd unavailable: %s",
			strerror(cases[i].expected));
		test_check(&r,!setup&&!strcmp(n.dhcpd.last_error,expected)&&
			!n.dhcpd.available&&!n.dhcpd.ping_pending&&
			n.dhcpd.ping_due_ms>=before+2000&&
			n.dhcpd.ping_due_ms<=after+2000,
			"async Ping preserves errno text and retries on the failure cadence");
		const char*message=NULL;
		if(!setup&&!ipcbus_read_property(n.bus,c->operation,"State",&state))
			message=ipcbus_view_string(ipcbus_view_get(
				ipcbus_view_get(state.value,"error"),"message"),NULL);
		test_check(&r,!c->renew_pending&&message&&
			!strcmp(message,strerror(cases[i].expected)),
			"a failed async Ping publishes the exact renewal error");
		ipcbus_result_release(n.bus,&state);
		(void)ipcbus_destroy(n.bus);
	}
	return (int)r.failed;
}

static int modem_pings;

static int32_t fake_modem_ping(int bus,ipcbus_call*call,
	const ipcbus_message*msg,void*data){
	ipcbus_writer w;
	int r;
	(void)bus;(void)msg;(void)data;
	modem_pings++;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"pid");
	ipcbus_write_int(&w,getpid());
	ipcbus_write_map_end(&w);
	r=w.error?-w.error:ipcbus_reply_writer(call,0,&w)<0?-errno:0;
	ipcbus_writer_fini(&w);
	return r;
}

static int test_modem_idle(void){
	static netd n;
	struct test_result r={0};
	int method=-1;
	uint64_t end;
	init_netd(&n);
	if((n.bus=ipcbus_create())<0)return 1;
	method=ipcbus_create_method(n.bus,NETD_BUS_PATH "/Modem/Control","Ping",
		fake_modem_ping,NULL);
	test_check(&r,method>=0,"publish the modem control fixture");
	if(method>=0){
		modem_pings=0;
		end=net_now_ms()+1500;
		while(net_now_ms()<end){
			(void)netd_service_refresh(&n);
			while(ipcbus_poll(n.bus,0)>0);
			usleep(20000);
		}
		test_check(&r,modem_pings==0,
			"idle netd never pings the modem helper");
		ipcbus_close(method);
	}
	(void)ipcbus_destroy(n.bus);
	return (int)r.failed;
}

static int test_apply_renew_failure(void){
	static netd n;
	struct test_result r={0};
	netd_connection*c;
	cJSON*state;
	char path[NETD_PATH_MAX];
	if(renew_test_init(&n,&c))return 1;
	n.nprofiles=1;
	strlcpy(n.profiles[0].id,"p1",sizeof(n.profiles[0].id));
	strlcpy(c->profile,"p1",sizeof(c->profile));
	n.profiles[0].value=cJSON_Parse("{\"network\":{\"dhcp\":true}}");
	state=cJSON_Parse("{\"lease\":{\"id\":4,\"address\":\"192.0.2.10\",\"prefix\":24}}");
	snprintf(path,sizeof(path),NETD_BUS_PATH "/Dhcp/Clients/%s",c->link);
	if(!n.profiles[0].value||!state||
	   net_bus_property(n.bus,path,"State",state)<0){
		cJSON_Delete(state);cJSON_Delete(n.profiles[0].value);
		(void)ipcbus_destroy(n.bus);
		return 1;
	}
	cJSON_Delete(state);
	test_check(&r,!begin_pending_renew(&n,c),
		"create an accepted DHCP renewal operation");
	test_check(&r,!dhcp_event(&n,n.bus,"renewed",c->link,4,c->dhcp_generation),
		"handle a DHCP renewal lease event");
	test_check(&r,!c->renew_pending&&operation_is(&n,c->operation,"failed"),
		"finish a pending renew as failed after lease apply rollback");
	check_retry(&r,&n,c,"allow another Renew after lease apply rollback");
	cJSON_Delete(n.profiles[0].value);
	(void)ipcbus_destroy(n.bus);
	return (int)r.failed;
}

static int set_test_link(netd*n,const netd_link*link,const char*path,bool up){
	ipcbus_value*args=ipcbus_value_map(),*kernel=ipcbus_value_map();
	int r;
	ipcbus_value_set(kernel,"ifindex",ipcbus_value_int(link->kernel.ifindex));
	ipcbus_value_set(kernel,"incarnation",ipcbus_value_int(link->kernel.incarnation));
	ipcbus_value_set(args,"kernel",kernel);
	ipcbus_value_set(args,"up",ipcbus_value_bool(up));
	r=net_bus_call(n->bus,path,"SetLink",args,NULL);
	ipcbus_value_free(args);
	return r;
}

static int test_carrier_dhcp_batch(bool dhcp_first){
	static netd n;
	struct test_result r={0};
	netd_connection*c;
	netd_link*link=NULL;
	cJSON*state=NULL;
	ipcbus_value*bound=NULL;
	const char*events_path="/test/netd-carrier-dhcp";
	char path[NETD_PATH_MAX],client_path[NETD_PATH_MAX];
	int kernel_events=-1,dhcp_events=-1,client_state=-1;
	bool restore=false;
	if(renew_test_init(&n,&c))return 1;
	n.kernel_sub=n.dhcp_sub=-1;
	if(netd_snapshot(&n))goto setup_failed;
	for(size_t i=0;i<n.nlinks;i++)if(!strcmp(n.links[i].kind,"loopback")){
		link=&n.links[i];break;
	}
	if(!link||!link->carrier||!link->admin_up)goto setup_failed;
	snprintf(path,sizeof(path),NETD_KERNEL_BUS"/Links/%s",link->id);
	strlcpy(c->link,link->id,sizeof(c->link));
	strlcpy(c->profile,"p1",sizeof(c->profile));
	n.nprofiles=1;
	strlcpy(n.profiles[0].id,c->profile,sizeof(n.profiles[0].id));
	n.profiles[0].value=cJSON_Parse("{\"network\":{\"dhcp\":true}}");
	c->kernel_applied=c->default4=!dhcp_first;
	state=cJSON_Parse("{\"lease\":{\"id\":4,\"address\":\"192.0.2.10\",\"prefix\":24,\"infinite\":true}}");
	bound=ipcbus_value_map();
	if(!state||!bound||!n.profiles[0].value)goto setup_failed;
	snprintf(client_path,sizeof(client_path),NETD_BUS_PATH"/Dhcp/Clients/%s",c->link);
	client_state=net_bus_property(n.bus,client_path,"State",state);
	kernel_events=ipcbus_create_channel(n.bus,events_path,"Events");
	dhcp_events=ipcbus_create_channel(n.bus,NETD_BUS_PATH"/Dhcp","Events");
	n.dhcpd.available=true;
	if(client_state<0||kernel_events<0||dhcp_events<0||
	   netd_subscribe_kernel(&n,events_path)||netd_subscribe_dhcp(&n)||
	   n.dhcp_sub<0||ipcbus_poll(n.bus,0)<0)goto setup_failed;
	n.dhcpd.available=false;
	n.resnapshot_deadline=0;
	if(set_test_link(&n,link,path,false))goto setup_failed;
	restore=true;
	ipcbus_value_set(bound,"kind",ipcbus_value_string("bound"));
	ipcbus_value_set(bound,"link",ipcbus_value_string(c->link));
	ipcbus_value_set(bound,"lease_id",ipcbus_value_int(4));
	if(ipcbus_send_channel(dhcp_first?dhcp_events:kernel_events,dhcp_first?bound:NULL)||
	   ipcbus_send_channel(dhcp_first?kernel_events:dhcp_events,dhcp_first?NULL:bound))
		goto setup_failed;
	test_check(&r,link->carrier&&ipcbus_poll(n.bus,0)==2&&n.resnapshot_deadline,
		"dispatch the carrier and DHCP events in one poll with a stale snapshot");
	test_check(&r,!c->link_configured&&!c->ipv6_configured&&
		!c->lease_applied_id&&!c->kernel_applied&&!c->default4&&!c->dhcp_started,
		dhcp_first?"DHCP first in the batch cannot configure a down link":
		"carrier first in the batch withdraws the old lease without reapplying");
	goto done;
setup_failed:
	test_check(&r,false,"prepare the same-batch carrier and DHCP event fixture");
done:
	if(restore)test_check(&r,!set_test_link(&n,link,path,true),"restore the test link");
	cJSON_Delete(c->lease);
	cJSON_Delete(n.profiles[0].value);
	cJSON_Delete(state);
	ipcbus_value_free(bound);
	for(size_t i=0;i<n.nlinks;i++){
		cJSON_Delete(n.links[i].addresses);cJSON_Delete(n.links[i].routes);
		cJSON_Delete(n.links[i].neighbours);cJSON_Delete(n.links[i].ra_dns);
	}
	(void)ipcbus_destroy(n.bus);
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

int test_service(void){
	int failed=0;
	failed+=test_event();
	failed+=test_daemon_renew_failure(false);
	failed+=test_daemon_renew_failure(true);
	failed+=test_async_ping_failure();
	failed+=test_modem_idle();
	failed+=test_dhcp_failure_renew("expired");
	failed+=test_dhcp_failure_renew("nak");
	failed+=test_dhcp_failure_renew("error");
	failed+=test_apply_renew_failure();
	failed+=test_carrier_dhcp_batch(false);
	failed+=test_carrier_dhcp_batch(true);
	failed+=test_renew_generation();
	failed+=test_renew_carrier_loss();
	failed+=test_lease_validation();
	failed+=test_route_defaults();
	failed+=test_mtu_restore();
	failed+=test_lease_mtu();
	failed+=test_lease_mtu_apply();
	failed+=test_mtu_persistence();
	printf("nettools service test: %s\n",failed?"failed":"passed");
	return failed;
}
