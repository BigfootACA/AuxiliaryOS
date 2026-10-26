/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"../../../network/tcp/tcp-private.h"
#undef TAG
#define TAG "network-selftest"
#include"network-selftest-private.h"

int network_selftest_tcp_bind(void){
	static const int states[]={TCP_ESTABLISHED,TCP_FIN_WAIT1,TCP_FIN_WAIT2,TCP_TIME_WAIT};
	int failed=0,one=1;
	socket_buffer option={.address=(uintn_t)&one,.length=sizeof(one)};
	#define check(condition,message) NETWORK_SELFTEST_CHECK(failed,condition,message)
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
	return failed?EIO:0;
}
