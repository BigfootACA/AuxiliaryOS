/* SPDX-License-Identifier: GPL-2.0-only */
#define TAG "net-bus-sockets"
#include<kernel/ns/capable.h>
#include<kernel/mm/shmem.h>
#include<kernel/net/tcp.h>
#include<kernel/net/udp.h>
#include<netinet/in.h>
#include<stdio.h>
#include"network-bus.h"

static void net_bus_write_endpoint(ipcbus_writer*w,const char*key,
	const inet_endpoint_address*endpoint){
	char text[64];
	ipcbus_write_key(w,key);
	ipcbus_write_map_begin(w);
	ipcbus_write_key(w,"address");
	if(endpoint->address.family==AF_INET6)
		net_bus_format_ipv6((const struct in6_addr*)
			endpoint->address.addr.v6,text,sizeof(text));
	else net_bus_format_ipv4(endpoint->address.addr.v4,
		text,sizeof(text));
	ipcbus_write_string(w,text);
	ipcbus_write_key(w,"port");
	ipcbus_write_int(w,ntohs(endpoint->port));
	if(endpoint->ifindex){
		ipcbus_write_key(w,"link_ifindex");
		ipcbus_write_int(w,endpoint->ifindex);
	}
	ipcbus_write_map_end(w);
}

static void net_bus_write_socket(ipcbus_writer*w,const inet_flow*flow,
	const char*protocol,const char*state,uint64_t inode,
	size_t tx_queue,size_t rx_queue,pid_t pid,uid_t uid,
	bool processes,bool remote){
	ipcbus_write_map_begin(w);
	ipcbus_write_key(w,"family");
	ipcbus_write_int(w,flow->local.address.family);
	ipcbus_write_key(w,"protocol");
	ipcbus_write_string(w,protocol);
	net_bus_write_endpoint(w,"local",&flow->local);
	if(flow->remote.address.family&&remote){
		net_bus_write_endpoint(w,"remote",&flow->remote);
	}
	ipcbus_write_key(w,"state");
	ipcbus_write_string(w,state);
	ipcbus_write_key(w,"tx_queue");
	ipcbus_write_int(w,MIN(tx_queue,(size_t)INT64_MAX));
	ipcbus_write_key(w,"rx_queue");
	ipcbus_write_int(w,MIN(rx_queue,(size_t)INT64_MAX));
	ipcbus_write_key(w,"inode");
	ipcbus_write_int(w,MIN(inode,(uint64_t)INT64_MAX));
	if(processes){
		ipcbus_write_key(w,"uid");
		ipcbus_write_int(w,uid);
		ipcbus_write_key(w,"pid");
		ipcbus_write_int(w,pid);
	}
	ipcbus_write_map_end(w);
}

int net_bus_sockets(ipcbus_kcall*call,void*priv){
	ipcbus_view request=ipcbus_kcall_request(call);
	const char*protocol=net_bus_arg_string(request,"protocol",NULL);
	ipcbus_writer data,reply;
	const void*encoded;
	size_t length;
	file*fo=NULL;
	shmem_kmapping*map=NULL;
	void*address=NULL;
	int64_t family=0;
	bool all=true,tcp=true,udp=true;
	bool processes=false;
	uid_t caller=0,peer=0;
	gid_t caller_gid=0;
	int64_t request_uid=-1;
	int r;
	ipcbus_kcall_creds(call,&caller,&caller_gid);
	(void)caller_gid;
	peer=caller;
	if(ipcbus_view_get(request,"uid").at){
		if(!net_bus_arg_int(request,"uid",0,UINT32_MAX,&request_uid))
			return -EINVAL;
		if((uid_t)request_uid!=caller&&!ipcbus_kcall_capable(call,NS_CAP_SYS_PTRACE))return -EACCES;
		peer=(uid_t)request_uid;
	}
	if(ipcbus_view_get(request,"processes").at&&
	   !net_bus_arg_bool(request,"processes",&processes))return -EINVAL;
	if(processes&&!ipcbus_kcall_capable(call,NS_CAP_SYS_PTRACE))return -EACCES;
	(void)priv;
	if(ipcbus_view_get(request,"family").at&&
	   !net_bus_arg_int(request,"family",0,AF_INET6,&family))
		return -EINVAL;
	if(protocol&&strcmp(protocol,"all")){
		if(!strcmp(protocol,"tcp"))all=false,udp=false;
		else if(!strcmp(protocol,"udp"))all=false,tcp=false;
		else return -EINVAL;
	}
	ipcbus_writer_init(&data,NULL,0);
	ipcbus_write_array_begin(&data);
	if(tcp){
		sa_family_t families[2]={AF_INET,AF_INET6};
		for(size_t f=0;f<2;f++)if(!family||family==families[f]){
			tcp_socket_info*rows=NULL;
			size_t total=0,count=0;
			if(!tcp_socket_snapshot(families[f],NULL,0,NULL,&total)&&
			   total&&(rows=calloc(total,sizeof(*rows)))&&
			   !tcp_socket_snapshot(families[f],rows,total,&count,
				NULL)){
				char state[8];
				for(size_t i=0;i<count;i++){
					snprintf(state,sizeof(state),"%u",
						rows[i].state);
					net_bus_write_socket(&data,&rows[i].flow,
						"tcp",state,rows[i].inode,
						rows[i].transmit_queue,
						rows[i].receive_queue,rows[i].pid,
						rows[i].uid,processes,
						socket_snapshot_remote_visible(
							processes,rows[i].uid,peer));
				}
			}
			free(rows);
		}
	}
	if(udp){
		sa_family_t families[2]={AF_INET,AF_INET6};
		for(size_t f=0;f<2;f++)if(!family||family==families[f]){
			udp_socket_info*rows=NULL;
			size_t total=0,count=0;
			if(!udp_socket_snapshot(families[f],NULL,0,NULL,&total)&&
			   total&&(rows=calloc(total,sizeof(*rows)))&&
			   !udp_socket_snapshot(families[f],rows,total,&count,
				NULL)){
				char state[8];
				for(size_t i=0;i<count;i++){
					snprintf(state,sizeof(state),"%u",
						rows[i].state);
					net_bus_write_socket(&data,&rows[i].flow,
						"udp",state,rows[i].inode,
						rows[i].transmit_queue,
						rows[i].receive_queue,rows[i].pid,
						rows[i].uid,processes,
						socket_snapshot_remote_visible(
							processes,rows[i].uid,peer));
				}
			}
			free(rows);
		}
	}
	ipcbus_write_array_end(&data);
	if((r=ipcbus_writer_finish(&data,&encoded,&length)))goto out;
	if((r=shmem_file_create("network-sockets",length,
		FILE_READ|FILE_WRITE,&fo)))goto out;
	shmem_allow_sealing(fo);
	if((r=shmem_add_seals(fo,SHMEM_SEAL_SHRINK|SHMEM_SEAL_GROW|
		SHMEM_SEAL_SEAL)))goto out;
	if((r=shmem_kmap(fo,0,length,true,&map,&address)))goto out;
	memcpy(address,encoded,length);
	shmem_kunmap(map);
	map=NULL;
	ipcbus_writer_init(&reply,NULL,0);
	ipcbus_write_map_begin(&reply);
	ipcbus_write_key(&reply,"data");
	ipcbus_write_shm(&reply,0,0,length,false);
	ipcbus_write_key(&reply,"size");
	ipcbus_write_int(&reply,length);
	ipcbus_write_key(&reply,"version");
	ipcbus_write_int(&reply,1);
	ipcbus_write_map_end(&reply);
	if(!(r=ipcbus_writer_finish(&reply,&encoded,&length)))
		r=ipcbus_kcall_reply_files(call,encoded,length,&fo,1);
	ipcbus_writer_fini(&reply);
out:
	if(map)shmem_kunmap(map);
	if(fo)file_unref(fo);
	ipcbus_writer_fini(&data);
	(void)all;
	return net_bus_status(r);
}
