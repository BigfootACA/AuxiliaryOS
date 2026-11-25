/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"../../../network/tcp/tcp-private.h"
#include<kernel/ns/capable.h>
#include<kernel/net/net_namespace.h>
#undef TAG
#define TAG "network-selftest"
#include"network-selftest-private.h"
#include<kernel/fs/filesystem.h>
#include<kernel/net/ipv4.h>
#include<kernel/net/ipv6.h>
#include<kernel/net/netdevice.h>
#include<kernel/task/task-api.h>

static int tcp_bind_test_xmit(net_device*dev,const void*packet,size_t length){
	(void)dev;(void)packet;(void)length;
	return 0;
}

static int tcp_bind_device_test(void){
	/* Scope/address changes intentionally enforce stronger constraints than Linux. */
	static const net_device_ops ops={.start_xmit=tcp_bind_test_xmit};
	net_device*first=netdev_alloc(0,"reuseif0",&ops),*second=netdev_alloc(0,"reuseif1",&ops);
	bool registered_first=false,registered_second=false;
	int failed=0,one=1;
	socket_buffer option={.address=(uintn_t)&one,.length=sizeof(one)};
	#define check(condition,message) NETWORK_SELFTEST_CHECK(failed,condition,message)
	if(!first||!second)goto out;
	registered_first=netdev_register(first)==0;
	registered_second=netdev_register(second)==0;
	if(!registered_first||!registered_second){check(false,"register TCP interface-binding fixtures");goto out;}
	check(!ipv4_address_add(first,htonl(0xc0000264),htonl(0xffffff00),htonl(0xc00002ff)),
		"configure a local address owned only by the first TCP test interface");
	struct in6_addr link={.s6_addr={0xfe,0x80,0,0,0,0,0,0,0,0,0,0,0,0,0,1}};
	check(!ipv6_address_add(first,&link,64,0),"configure a scoped IPv6 interface fixture");
	for(int listening=0;listening<2;listening++){
		file*bound=NULL;
		struct sockaddr_in local={.sin_family=AF_INET,.sin_addr={.s_addr=htonl(0xc0000264)}};
		socket_address address={.length=sizeof(local)};
		memcpy(address.data,&local,sizeof(local));
		if(socket_create_file(AF_INET,SOCK_STREAM,0,&bound))continue;
		socket*sock=socket_from_file(bound);
		check(!socket_bind(sock,&address)&&(!listening||!socket_listen(sock,1)),"bind the interface-local TCP endpoint");
		check(tcp_set_bound_ifindex(sock,second->ifindex)==EADDRNOTAVAIL&&
			!sock->bound_ifindex,"TCP rejects moving a bound local address onto another interface");
		file_unref(bound);
	}
	{
		file*bound=NULL;
		struct sockaddr_in6 local={.sin6_family=AF_INET6,.sin6_addr=link,.sin6_scope_id=first->ifindex};
		socket_address address={.length=sizeof(local)};
		memcpy(address.data,&local,sizeof(local));
		if(!socket_create_file(AF_INET6,SOCK_STREAM,0,&bound)){
			socket*sock=socket_from_file(bound);
			check(!socket_bind(sock,&address),"bind TCP using an IPv6 scope ID");
			check(tcp_set_bound_ifindex(sock,second->ifindex)==EINVAL,
				"TCP device changes reject a conflicting IPv6 bind scope");
			check(!tcp_set_bound_ifindex(sock,0)&&
				((tcp_endpoint*)sock->private)->bound_ifindex==first->ifindex,
				"clearing the TCP socket device preserves the bind-time IPv6 scope");
		}
		file_unref(bound);
	}
	for(int options=0;options<3;options++)
	for(int listening=0;listening<2;listening++){
		file*old=NULL,*fresh=NULL;
		struct sockaddr_in local={.sin_family=AF_INET};
		socket_address address={.length=sizeof(local)};
		memcpy(address.data,&local,sizeof(local));
		if(socket_create_file(AF_INET,SOCK_STREAM,0,&old)||socket_create_file(AF_INET,SOCK_STREAM,0,&fresh))goto next;
		socket*owner=socket_from_file(old),*candidate=socket_from_file(fresh);
		tcp_endpoint*endpoint=owner->private,*new_endpoint=candidate->private;
		endpoint->creator_uid=owner->creator_uid=1003;
		new_endpoint->creator_uid=candidate->creator_uid=1004;
		if(options){
			int name=options==1?SO_REUSEADDR:SO_REUSEPORT;
			check(!socket_setsockopt(owner,SOL_SOCKET,name,&option)&&
				!socket_setsockopt(candidate,SOL_SOCKET,name,&option),"configure cross-UID device-expansion reuse options");
		}
		check(!tcp_set_bound_ifindex(owner,first->ifindex)&&!socket_bind(owner,&address)&&
			!socket_getname(owner,&address,false)&&!tcp_set_bound_ifindex(candidate,second->ifindex)&&
			!socket_bind(candidate,&address)&&(!listening||!socket_listen(candidate,1)),
			"bind different owners on disjoint TCP interfaces");
		int result=tcp_set_bound_ifindex(candidate,0);
		check(options==1?!result:result==EADDRINUSE,
			"clearing a TCP device rechecks competing owners with current reuse rules");
		next:
		file_unref(fresh);file_unref(old);
	}
	out:
	if(registered_second)check(!netdev_unregister(second),"remove the second TCP test interface");
	if(registered_first)check(!netdev_unregister(first),"remove the first TCP test interface");
	netdev_put(second);netdev_put(first);
	#undef check
	return failed?EIO:0;
}

#ifdef CONFIG_FULL_SELFTEST
static int tcp_listen_autoport_test(void){
	int failed=0,one=1;
	socket_buffer option={.address=(uintn_t)&one,.length=sizeof(one)};
	#define check(condition,message) NETWORK_SELFTEST_CHECK(failed,condition,message)
	for(int family=AF_INET;family<=AF_INET6;family+=AF_INET6-AF_INET)
		for(int reuse=1;reuse<=3;reuse++)
		for(int different=0;different<2;different++)
		for(int exhausted=0;exhausted<2;exhausted++)
		for(int mode=0;mode<3;mode++){
			file*old=NULL,*fresh=NULL;
			socket_address address={0},selected={0};
			struct sockaddr_in ipv4={.sin_family=AF_INET};
			struct sockaddr_in6 ipv6={.sin6_family=AF_INET6};
			address.length=family==AF_INET?sizeof(ipv4):sizeof(ipv6);
			memcpy(address.data,family==AF_INET?(void*)&ipv4:(void*)&ipv6,address.length);
			check(!socket_create_file(family,SOCK_STREAM,IPPROTO_TCP,&old)&&
				!socket_create_file(family,SOCK_STREAM,IPPROTO_TCP,&fresh),"create listen automatic-port test sockets");
			if(!old||!fresh)goto next;
			for(int bit=1;bit<=2;bit++)if(reuse&bit){
				int name=bit==1?SO_REUSEADDR:SO_REUSEPORT;
				check(!socket_setsockopt(socket_from_file(old),SOL_SOCKET,name,&option)&&
					!socket_setsockopt(socket_from_file(fresh),SOL_SOCKET,name,&option),"set automatic listener reuse options");
			}
			check(!socket_bind(socket_from_file(old),&address)&&
				!socket_getname(socket_from_file(old),&address,false),"reserve the automatic listener's first port candidate");
			tcp_endpoint*occupied=socket_from_file(old)->private;
			tcp_endpoint*listener=socket_from_file(fresh)->private;
			occupied->creator_uid=socket_from_file(old)->creator_uid=1003;
			listener->creator_uid=socket_from_file(fresh)->creator_uid=different?1004:1003;
			listener->test_ephemeral_first=ntohs(occupied->flow.local.port);
			listener->test_ephemeral_attempts=exhausted?1:0;
			int result;
			if(mode==0)result=socket_listen(socket_from_file(fresh),1);
			else if(mode==1){
				memzero(address.data,address.length);
				((struct sockaddr*)address.data)->sa_family=family;
				result=socket_bind(socket_from_file(fresh),&address);
			}else{
				if(family==AF_INET){ipv4.sin_addr.s_addr=htonl(INADDR_LOOPBACK);ipv4.sin_port=htons(9);}
				else{ipv6.sin6_addr.s6_addr[15]=1;ipv6.sin6_port=htons(9);}
				memcpy(address.data,family==AF_INET?(void*)&ipv4:(void*)&ipv6,address.length);
				result=socket_connect(socket_from_file(fresh),&address,SOCK_NONBLOCK);
			}
			check(exhausted?result==EADDRINUSE&&!listener->bound:
				(!result||result==EINPROGRESS||result==ECONNREFUSED)&&
				!socket_getname(socket_from_file(fresh),&selected,false)&&
				listener->flow.local.port!=occupied->flow.local.port,
				"automatic TCP bind, connect and listen skip a reusable occupied candidate");
			if(mode==2)tcp_endpoint_abort(listener,0);
			next:
			file_unref(fresh);file_unref(old);
		}
	#undef check
	return failed?EIO:0;
}
#endif

static int tcp_reuseport_released_time_wait_test(void)
{
	task *current = task_current();
	uid_t saved_uid = current ? current->euid : 0;
	int failed = 0, one = 1;
	file *listener = NULL, *client = NULL, *accepted = NULL;
	file *same_uid = NULL, *different_uid = NULL;
	tcp_endpoint *retired = NULL;
	struct sockaddr_in local = {
		.sin_family = AF_INET,
		.sin_addr = { .s_addr = htonl(INADDR_LOOPBACK) },
	};
	socket_address address = { .length = sizeof(local) };
	socket_address retired_address = { .length = sizeof(local) };
	socket_buffer option = {
		.address = (uintn_t)&one,
		.length = sizeof(one),
	};
	#define check(condition, message) NETWORK_SELFTEST_CHECK(failed, condition, message)
	memcpy(address.data, &local, sizeof(local));
	if (!current)
		goto out;
	current->euid = 1003;
	check(
		socket_create_file(AF_INET, SOCK_STREAM, IPPROTO_TCP, &listener) == 0 &&
		socket_create_file(AF_INET, SOCK_STREAM, IPPROTO_TCP, &client) == 0,
		"create uid A TCP listener and client"
	);
	if (!listener || !client)
		goto out;
	check(
		socket_setsockopt(
			socket_from_file(listener), SOL_SOCKET, SO_REUSEPORT, &option
		) == 0 &&
		socket_setsockopt(
			socket_from_file(client), SOL_SOCKET, SO_REUSEPORT, &option
		) == 0 &&
		socket_bind(socket_from_file(listener), &address) == 0 &&
		socket_listen(socket_from_file(listener), 1) == 0 &&
		socket_getname(socket_from_file(listener), &address, false) == 0,
		"bind and listen with TCP reuse ownership from uid A"
	);
	check(
		socket_connect(socket_from_file(client), &address, SOCK_NONBLOCK) == 0 &&
		socket_accept(socket_from_file(listener), SOCK_NONBLOCK, NULL, &accepted) == 0,
		"connect and accept the uid A TCP flow"
	);
	check(
		accepted &&
		socket_getname(socket_from_file(client), &retired_address, false) == 0,
		"record the active uid A local endpoint"
	);
	if (client && socket_from_file(client)->private) {
		retired = tcp_endpoint_get(socket_from_file(client)->private);
		file_unref(client);
		client = NULL;
	}
	if (accepted) {
		file_unref(accepted);
		accepted = NULL;
	}
	if (listener) {
		file_unref(listener);
		listener = NULL;
	}
	if (!retired)
		goto out;
	spinlock_lock(&retired->lock);
	check(
		retired->state == TCP_TIME_WAIT && retired->owner == NULL,
		"tcp_release leaves the active uid A flow in orphan TIME_WAIT"
	);
	spinlock_unlock(&retired->lock);
	check(
		socket_create_file(AF_INET, SOCK_STREAM, IPPROTO_TCP, &same_uid) == 0,
		"create a same-UID replacement TCP socket"
	);
	if (same_uid) {
		check(
			socket_setsockopt(
				socket_from_file(same_uid), SOL_SOCKET, SO_REUSEPORT, &option
			) == 0 &&
			socket_bind(socket_from_file(same_uid), &retired_address) == 0,
			"allow uid A to reuse its orphan TIME_WAIT endpoint"
		);
		file_unref(same_uid);
		same_uid = NULL;
	}
	current->euid = 1004;
	check(
		socket_create_file(AF_INET, SOCK_STREAM, IPPROTO_TCP, &different_uid) == 0,
		"create a uid B replacement TCP socket"
	);
	if (different_uid)
		check(
			socket_setsockopt(
				socket_from_file(different_uid), SOL_SOCKET, SO_REUSEPORT, &option
			) == 0 &&
			socket_bind(
				socket_from_file(different_uid), &retired_address
			) == EADDRINUSE,
			"reject uid B from reusing uid A's orphan TIME_WAIT endpoint"
		);
out:
	if (different_uid)
		file_unref(different_uid);
	if (same_uid)
		file_unref(same_uid);
	if (accepted)
		file_unref(accepted);
	if (client)
		file_unref(client);
	if (listener)
		file_unref(listener);
	if (retired)
		tcp_endpoint_put(retired);
	if (current)
		current->euid = saved_uid;
	#undef check
	return failed ? EIO : 0;
}

struct network_selftest_tcp_bind_kernel {
	file *sockfile;
	int result;
};

static int network_selftest_tcp_bind_kernel_worker(void *context)
{
	struct network_selftest_tcp_bind_kernel *test = context;
	struct sockaddr_in local = {
		.sin_family = AF_INET,
		.sin_addr = { .s_addr = htonl(INADDR_LOOPBACK) },
		.sin_port = htons(654),
	};
	socket_address address = { .length = sizeof(local) };

	memcpy(address.data, &local, sizeof(local));
	test->result = socket_bind(socket_from_file(test->sockfile), &address);
	return 0;
}

int network_selftest_tcp_bind(void)
{
	static const int states[] = {
		TCP_ESTABLISHED, TCP_FIN_WAIT1, TCP_FIN_WAIT2, TCP_TIME_WAIT
	};
	int failed = 0, one = 1;
	socket_buffer option = {
		.address = (uintn_t)&one,
		.length = sizeof(one),
	};
	#define check(condition,message) NETWORK_SELFTEST_CHECK(failed,condition,message)
	{
		struct network_selftest_tcp_bind_kernel kernel_test = {0};
		struct sockaddr_in local = {
			.sin_family = AF_INET,
			.sin_addr = { .s_addr = htonl(INADDR_LOOPBACK) },
			.sin_port = htons(654),
		};
		socket_address address = { .length = sizeof(local) };
		task *worker = NULL;
		file *kernel_socket = NULL, *user_socket = NULL;

		memcpy(address.data, &local, sizeof(local));
		check(!socket_create_file(AF_INET, SOCK_STREAM, IPPROTO_TCP,
					  &kernel_socket) &&
		      !socket_create_file(AF_INET, SOCK_STREAM, IPPROTO_TCP,
					  &user_socket),
			"create privileged-port bind test sockets");
		if (kernel_socket && user_socket) {
			task *current = task_current();
			uid_t saved_euid = current ? current->euid : 0;
			uint64_t saved_caps = current ? current->cap_effective : 0;
			task_scope saved_scope = current ? current->scope : TASK_KERN;

			if (current) {
				current->scope = TASK_USER;
				current->euid = 1000;
				current->cap_effective &=
					~(1ULL << NS_CAP_NET_BIND_SERVICE);
			}
			check(socket_bind(socket_from_file(user_socket), &address) ==
			      EACCES,
				"reject a user privileged TCP bind without capability");
			if (current) {
				current->cap_effective = saved_caps;
				current->euid = saved_euid;
				current->scope = saved_scope;
			}
			worker = task_create_kernel_ex("tcp-bind-privileged",
				network_selftest_tcp_bind_kernel_worker,
				&kernel_test, TASK_PRIORITY_DEFAULT, false);
			check(worker != NULL, "create a privileged TCP bind worker");
			kernel_test.sockfile = kernel_socket;
			if (worker && !task_start(worker)) {
				while (task_join(worker, NULL) == EINTR)
					;
				worker = NULL;
				check(!kernel_test.result,
					"allow a kernel-thread privileged TCP bind");
			} else if (worker) {
				task_free(worker);
				worker = NULL;
			}
		}
		if (worker)
			while (task_join(worker, NULL) == EINTR)
				;
		file_unref(user_socket);
		file_unref(kernel_socket);
	}
	{
		struct net limited = { .unprivileged_port_start = 2000 };
		struct net open = { .unprivileged_port_start = 0 };
		struct sockaddr_in local = {
			.sin_family = AF_INET,
			.sin_addr = { .s_addr = htonl(INADDR_LOOPBACK) },
			.sin_port = htons(1500),
		};
		socket_address address = { .length = sizeof(local) };
		task *current = task_current();
		uid_t saved_euid = current ? current->euid : 0;
		uint64_t saved_caps = current ? current->cap_effective : 0;
		task_scope saved_scope = current ? current->scope : TASK_KERN;
		file *limited_socket = NULL, *open_socket = NULL;
		net *saved_net;

		memcpy(address.data, &local, sizeof(local));
		check(!socket_create_file(AF_INET, SOCK_STREAM, IPPROTO_TCP,
					  &limited_socket) &&
		      !socket_create_file(AF_INET, SOCK_STREAM, IPPROTO_TCP,
					  &open_socket),
			"create per-net privileged bind test sockets");
		if (current) {
			current->scope = TASK_USER;
			current->euid = 1000;
			current->cap_effective &=
				~(1ULL << NS_CAP_NET_BIND_SERVICE);
		}
		if (limited_socket) {
			socket *sock = socket_from_file(limited_socket);

			saved_net = sock->net;
			sock->net = &limited;
			check(socket_bind(sock, &address) == EACCES,
			      "reject a port below the per-net privileged start");
			sock->net = saved_net;
		}
		if (open_socket) {
			socket *sock = socket_from_file(open_socket);

			saved_net = sock->net;
			sock->net = &open;
			check(!socket_bind(sock, &address),
			      "allow a low port when the per-net start is zero");
			sock->net = saved_net;
		}
		if (current) {
			current->cap_effective = saved_caps;
			current->euid = saved_euid;
			current->scope = saved_scope;
		}
		file_unref(open_socket);
		file_unref(limited_socket);
	}
	for(unsigned i=0;i<ARRAY_SIZE(states);i++){
		file*old=NULL,*fresh=NULL,*competing=NULL;
		struct sockaddr_in local={.sin_family=AF_INET,.sin_addr={.s_addr=htonl(INADDR_LOOPBACK)}};
		socket_address address={.length=sizeof(local)};
		tcp_endpoint*endpoint=NULL;
		check(!socket_create_file(AF_INET,SOCK_STREAM,IPPROTO_TCP,&old)&&
			!socket_create_file(AF_INET,SOCK_STREAM,IPPROTO_TCP,&fresh)&&
			!socket_create_file(AF_INET,SOCK_STREAM,IPPROTO_TCP,&competing),"create TCP reuse test sockets");
		if(!old||!fresh||!competing)goto next;
		check(!socket_setsockopt(socket_from_file(old),SOL_SOCKET,SO_REUSEADDR,&option)&&
			!socket_setsockopt(socket_from_file(fresh),SOL_SOCKET,SO_REUSEADDR,&option)&&
			!socket_setsockopt(socket_from_file(competing),SOL_SOCKET,SO_REUSEADDR,&option),
			"enable TCP reuse through the socket API");
		memcpy(address.data,&local,sizeof(local));
		check(!socket_bind(socket_from_file(old),&address),"bind the retiring TCP endpoint");
		check(!socket_getname(socket_from_file(old),&address,false),"resolve the reused TCP port");
		endpoint=socket_from_file(old)->private;
		spinlock_lock(&endpoint->lock);endpoint->state=states[i];spinlock_unlock(&endpoint->lock);
		int zero=0;
		socket_buffer disabled={.address=(uintn_t)&zero,.length=sizeof(zero)};
		check(!socket_setsockopt(socket_from_file(competing),SOL_SOCKET,SO_REUSEADDR,&disabled)&&
			socket_bind(socket_from_file(competing),&address)==EADDRINUSE&&
			!socket_setsockopt(socket_from_file(competing),SOL_SOCKET,SO_REUSEADDR,&option),
			"both TCP endpoints must opt into address reuse");
		check(!socket_bind(socket_from_file(fresh),&address)&&!socket_listen(socket_from_file(fresh),1),
			"re-listen beside a reusable established, FIN_WAIT or TIME_WAIT endpoint");
		check(socket_bind(socket_from_file(competing),&address)==EADDRINUSE,
			"SO_REUSEADDR cannot displace a listening socket");
		check(!socket_shutdown(socket_from_file(fresh),SHUT_RDWR)&&
			!socket_bind(socket_from_file(competing),&address)&&!socket_listen(socket_from_file(competing),1),
			"re-listen after listener shutdown while the old connection remains");
	next:
		if(endpoint){spinlock_lock(&endpoint->lock);endpoint->state=TCP_CLOSE;spinlock_unlock(&endpoint->lock);}
		file_unref(competing);file_unref(fresh);file_unref(old);
	}
	#undef check
#ifdef CONFIG_FULL_SELFTEST
	if(tcp_listen_autoport_test())failed++;
#endif
	if (tcp_reuseport_released_time_wait_test())
		failed++;
	if(tcp_bind_device_test())failed++;
	return failed?EIO:0;
}
