/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * AF_INET6 dual-stack transport regression tests.
 */

#define TAG "dualstack-selftest"
#include<defines.h>
#include<kernel/tests/selftest.h>
#include<assert.h>
#include<errno.h>
#include<stddef.h>
#include<stdint.h>
#include<stdbool.h>
#include<string.h>
#include<sys/socket.h>
#include<netinet/in.h>
#include<kernel/core/cmdline.h>
#include<kernel/fs/filesystem.h>
#include<kernel/core/log.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/net/socket.h>
#include"dualstack-selftest-private.h"

static int dualstack_udp_selftest(void){
	static const char payload[]="dual-stack UDP";
	static const struct in6_addr any=IN6ADDR_ANY_INIT;
	uint32_t loopback=htonl(INADDR_LOOPBACK);
	file*listener6=NULL,*sender4=NULL,*conflict4=NULL;
	file*only6=NULL,*isolated4=NULL,*mapped_only6=NULL;
	file*listener4=NULL,*sender6=NULL;
	socket_address address,local,peer;
	socket_iovec send_iov,receive_iov;
	socket_message send_message,receive_message;
	uint8_t control[CMSG_SPACE(sizeof(struct in6_pktinfo))]={0};
	char output[sizeof(payload)]={0};
	in_port_t port=0;
	in_port_t connected_port=0;
	size_t sent=0,received=0;
	int enabled=1,only=-1,failed=0;

	#define check(expr,desc) do{ \
		if(!(expr)){ \
			log_error("FAIL: UDP %s",desc); \
			failed++; \
		} \
	}while(0)

	check(socket_create_file(
		AF_INET6,SOCK_DGRAM|SOCK_NONBLOCK,0,&listener6
	)==0,"create a default IPv6 listener");
	if(listener6){
		check(dualstack_v6only_get(
			socket_from_file(listener6),&only
		)==0&&only==0,"default IPV6_V6ONLY to zero");
		check(dualstack_v6only_set(socket_from_file(listener6),0)==0,"accept an explicit IPV6_V6ONLY zero");
		{
			socket_buffer option={
				.address=(uintn_t)&enabled,
				.length=sizeof(enabled),
			};
			check(socket_setsockopt(
				socket_from_file(listener6),SOL_IPV6,IPV6_RECVPKTINFO,&option
			)==0&&socket_setsockopt(
				socket_from_file(listener6),SOL_IPV6,IPV6_RECVHOPLIMIT,&option
			)==0,"enable IPv6 ancillary receive options");
		}
		dualstack_address6(&address,&any,0);
		check(socket_bind(socket_from_file(listener6),&address)==0,"bind the dual-stack wildcard");
		check(socket_getname(
			socket_from_file(listener6),&local,false
		)==0&&(port=dualstack_address_port(&local))!=0,
			"allocate a dual-stack wildcard port");
		if(port){
			check(socket_create_file(
				AF_INET,SOCK_DGRAM|SOCK_NONBLOCK,0,&conflict4
			)==0,"create a conflicting IPv4 socket");
			if(conflict4){
				dualstack_address4(&address,0,port);
				check(socket_bind(
					socket_from_file(conflict4),&address
				)==EADDRINUSE,"reserve IPv4 space for a dual-stack bind");
			}
			check(socket_create_file(
				AF_INET,SOCK_DGRAM|SOCK_NONBLOCK,0,&sender4
			)==0,"create an IPv4 sender");
			if(sender4){
				dualstack_address4(&address,loopback,port);
				send_iov=(socket_iovec){
					.base=(uintn_t)payload,
					.length=sizeof(payload),
				};
				send_message=(socket_message){
					.iov=&send_iov,
					.iov_count=1,
					.length=sizeof(payload),
					.name=address,
					.has_name=true,
					.flags=MSG_DONTWAIT,
				};
				check(socket_sendmsg(
					socket_from_file(sender4),&send_message,&sent
				)==0&&sent==sizeof(payload),
					"send IPv4 to an IPv6 wildcard listener");
				receive_iov=(socket_iovec){
					.base=(uintn_t)output,
					.length=sizeof(output),
				};
				receive_message=(socket_message){
					.iov=&receive_iov,
					.iov_count=1,
					.length=sizeof(output),
					.control={
						.address=(uintn_t)control,
						.length=sizeof(control),
					},
					.has_name=true,
					.flags=MSG_DONTWAIT,
				};
				check(socket_recvmsg(
					socket_from_file(listener6),&receive_message,&received
				)==0&&received==sizeof(payload)&&
					!memcmp(output,payload,sizeof(payload))&&
					dualstack_address_is_mapped(
						&receive_message.name,loopback
					)&&dualstack_mapped_pktinfo_valid(
						control,receive_message.control_length,loopback
					)&&!(receive_message.result_flags&MSG_CTRUNC),
					"receive IPv4 with mapped IPv6 address and packet info");
			}
		}
	}

	check(socket_create_file(
		AF_INET6,SOCK_DGRAM|SOCK_NONBLOCK,0,&only6
	)==0,"create an IPv6-only socket");
	if(only6){
		check(dualstack_v6only_set(socket_from_file(only6),1)==0,"enable IPV6_V6ONLY");
		dualstack_address6(&address,&any,0);
		port=0;
		check(
			socket_bind(socket_from_file(only6),&address)==0&&socket_getname(socket_from_file(only6),&local,false)==0&&
			(port=dualstack_address_port(&local))!=0,
			"bind an IPv6-only wildcard"
		);
		if(port){
			check(socket_create_file(
				AF_INET,SOCK_DGRAM|SOCK_NONBLOCK,0,&isolated4
			)==0,"create an isolated IPv4 socket");
			if(isolated4){
				dualstack_address4(&address,0,port);
				check(socket_bind(
					socket_from_file(isolated4),&address
				)==0,"keep IPv6-only and IPv4 port spaces isolated");
			}
		}
	}
	check(socket_create_file(
		AF_INET6,SOCK_DGRAM|SOCK_NONBLOCK,0,&mapped_only6
	)==0,"create an IPv6-only mapped-bind socket");
	if(mapped_only6){
		check(dualstack_v6only_set(socket_from_file(mapped_only6),1)==0,"enable mapped-bind IPV6_V6ONLY");
		dualstack_address_mapped(&address,loopback,0);
		check(socket_bind(
			socket_from_file(mapped_only6),&address
		)==EINVAL,"reject mapped binds on IPv6-only sockets");
	}

	check(socket_create_file(
		AF_INET,SOCK_DGRAM|SOCK_NONBLOCK,0,&listener4
	)==0&&socket_create_file(
		AF_INET6,SOCK_DGRAM|SOCK_NONBLOCK,0,&sender6
	)==0,"create a mapped IPv6 sender and IPv4 receiver");
	if(listener4&&sender6){
		dualstack_address4(&address,loopback,0);
		port=0;
		check(
			socket_bind(socket_from_file(listener4),&address)==0&&socket_getname(socket_from_file(listener4),&local,false)==0&&
			(port=dualstack_address_port(&local))!=0,
			"bind an IPv4 UDP receiver"
		);
		if(port){
			dualstack_address_mapped(&address,loopback,port);
			check(socket_connect(
				socket_from_file(sender6),&address,0
			)==0,"connect IPv6 UDP through an IPv4-mapped address");
			check(socket_getname(
				socket_from_file(sender6),&local,false
			)==0&&dualstack_address_is_mapped(&local,loopback)&&
				(connected_port=dualstack_address_port(&local))!=0&&
				socket_getname(
					socket_from_file(sender6),&peer,true
				)==0&&dualstack_address_is_mapped(&peer,loopback),
				"report mapped local and peer UDP addresses");
			sent=0;
			check(file_write(
				sender6,payload,sizeof(payload),&sent
			)==0&&sent==sizeof(payload),"transmit mapped IPv6 UDP");
			memzero(output,sizeof(output)),received=0;
			check(file_read(
				listener4,output,sizeof(output),&received
			)==0&&received==sizeof(payload)&&
				!memcmp(output,payload,sizeof(payload)),
				"deliver mapped IPv6 UDP through IPv4");
			dualstack_address_unspec(&address);
			check(
				socket_connect(socket_from_file(sender6),&address,0)==0&&
				socket_getname(socket_from_file(sender6),&local,false)==0&&
				dualstack_address_port(&local)==connected_port&&
				socket_getname(socket_from_file(sender6),&peer,true)==ENOTCONN,
				"disconnect UDP without releasing the local port"
			);
		}
	}

	if(sender6)file_unref(sender6);
	if(listener4)file_unref(listener4);
	if(mapped_only6)file_unref(mapped_only6);
	if(isolated4)file_unref(isolated4);
	if(only6)file_unref(only6);
	if(sender4)file_unref(sender4);
	if(conflict4)file_unref(conflict4);
	if(listener6)file_unref(listener6);
	#undef check
	return failed?EIO:0;
}

static int dualstack_tcp_selftest(void){
	static const char payload[]="dual-stack TCP";
	static const struct in6_addr any=IN6ADDR_ANY_INIT;
	uint32_t loopback=htonl(INADDR_LOOPBACK);
	file*listener6=NULL,*client4=NULL,*accepted6=NULL,*conflict4=NULL;
	file*only6=NULL,*isolated4=NULL,*mapped_only6=NULL;
	file*listener4=NULL,*client6=NULL,*accepted4=NULL;
	socket_address address,local,peer;
	in_port_t port=0;
	char output[sizeof(payload)]={0};
	size_t sent=0,received=0;
	int only=-1,failed=0;

	#define check(expr,desc) do{ \
		if(!(expr)){ \
			log_error("FAIL: TCP %s",desc); \
			failed++; \
		} \
	}while(0)

	check(socket_create_file(
		AF_INET6,SOCK_STREAM|SOCK_NONBLOCK,0,&listener6
	)==0,"create a default IPv6 listener");
	if(listener6){
		check(dualstack_v6only_get(
			socket_from_file(listener6),&only
		)==0&&only==0,"default IPV6_V6ONLY to zero");
		check(dualstack_v6only_set(socket_from_file(listener6),0)==0,"accept an explicit IPV6_V6ONLY zero");
		dualstack_address6(&address,&any,0);
		check(
			socket_bind(socket_from_file(listener6),&address)==0&&socket_listen(socket_from_file(listener6),4)==0&&
			socket_getname(socket_from_file(listener6),&local,false)==0&&(port=dualstack_address_port(&local))!=0,
			"listen on an IPv6 dual-stack wildcard"
		);
		if(port){
			check(socket_create_file(
				AF_INET,SOCK_STREAM|SOCK_NONBLOCK,0,&conflict4
			)==0,"create a conflicting IPv4 stream socket");
			if(conflict4){
				dualstack_address4(&address,0,port);
				check(socket_bind(
					socket_from_file(conflict4),&address
				)==EADDRINUSE,"reserve IPv4 TCP space for dual-stack listen");
			}
			check(socket_create_file(
				AF_INET,SOCK_STREAM|SOCK_NONBLOCK,0,&client4
			)==0,"create an IPv4 TCP client");
			if(client4){
				dualstack_address4(&address,loopback,port);
				check(socket_connect(
					socket_from_file(client4),&address,SOCK_NONBLOCK
				)==0,"connect IPv4 to an IPv6 wildcard listener");
				check(socket_accept(
					socket_from_file(listener6),SOCK_NONBLOCK,
					&peer,&accepted6
				)==0&&dualstack_address_is_mapped(&peer,loopback),
					"accept IPv4 with an IPv4-mapped peer address");
				if(accepted6){
					check(socket_getname(
						socket_from_file(accepted6),&local,false
					)==0&&dualstack_address_is_mapped(&local,loopback)&&
						socket_getname(
							socket_from_file(accepted6),&peer,true
						)==0&&dualstack_address_is_mapped(&peer,loopback),
						"report mapped addresses on an accepted socket");
					check(file_write(
						client4,payload,sizeof(payload),&sent
					)==0&&sent==sizeof(payload),
						"send TCP data to the dual-stack listener");
					check(file_read(
						accepted6,output,sizeof(output),&received
					)==0&&received==sizeof(payload)&&
						!memcmp(output,payload,sizeof(payload)),
						"receive TCP data on the dual-stack listener");
				}
			}
		}
	}

	check(socket_create_file(
		AF_INET6,SOCK_STREAM|SOCK_NONBLOCK,0,&only6
	)==0,"create an IPv6-only stream socket");
	if(only6){
		check(dualstack_v6only_set(socket_from_file(only6),1)==0,"enable TCP IPV6_V6ONLY");
		dualstack_address6(&address,&any,0);
		port=0;
		check(
			socket_bind(socket_from_file(only6),&address)==0&&socket_listen(socket_from_file(only6),1)==0&&
			socket_getname(socket_from_file(only6),&local,false)==0&&(port=dualstack_address_port(&local))!=0,
			"listen on an IPv6-only wildcard"
		);
		if(port){
			check(socket_create_file(
				AF_INET,SOCK_STREAM|SOCK_NONBLOCK,0,&isolated4
			)==0,"create an isolated IPv4 stream socket");
			if(isolated4){
				dualstack_address4(&address,0,port);
				check(socket_bind(
					socket_from_file(isolated4),&address
				)==0,"keep IPv6-only and IPv4 TCP binds isolated");
			}
		}
	}
	check(socket_create_file(
		AF_INET6,SOCK_STREAM|SOCK_NONBLOCK,0,&mapped_only6
	)==0,"create an IPv6-only mapped TCP socket");
	if(mapped_only6){
		check(dualstack_v6only_set(socket_from_file(mapped_only6),1)==0,"enable mapped TCP IPV6_V6ONLY");
		dualstack_address_mapped(&address,loopback,0);
		check(socket_bind(
			socket_from_file(mapped_only6),&address
		)==EINVAL,"reject mapped TCP binds on IPv6-only sockets");
	}

	check(socket_create_file(
		AF_INET,SOCK_STREAM|SOCK_NONBLOCK,0,&listener4
	)==0&&socket_create_file(
		AF_INET6,SOCK_STREAM|SOCK_NONBLOCK,0,&client6
	)==0,"create an IPv4 listener and mapped IPv6 TCP client");
	if(listener4&&client6){
		dualstack_address4(&address,loopback,0);
		port=0;
		check(
			socket_bind(socket_from_file(listener4),&address)==0&&socket_listen(socket_from_file(listener4),1)==0&&
			socket_getname(socket_from_file(listener4),&local,false)==0&&(port=dualstack_address_port(&local))!=0,
			"listen on IPv4 for a mapped IPv6 client"
		);
		if(port){
			dualstack_address_mapped(&address,loopback,port);
			check(socket_connect(
				socket_from_file(client6),&address,SOCK_NONBLOCK
			)==0,"connect IPv6 TCP through an IPv4-mapped address");
			check(socket_getname(
				socket_from_file(client6),&local,false
			)==0&&dualstack_address_is_mapped(&local,loopback)&&
				socket_getname(
					socket_from_file(client6),&peer,true
				)==0&&dualstack_address_is_mapped(&peer,loopback),
				"report mapped addresses on an active TCP socket");
			check(socket_accept(
				socket_from_file(listener4),SOCK_NONBLOCK,
				&peer,&accepted4
			)==0,"accept the mapped IPv6 client through IPv4");
		}
	}

	if(accepted4)file_unref(accepted4);
	if(client6)file_unref(client6);
	if(listener4)file_unref(listener4);
	if(mapped_only6)file_unref(mapped_only6);
	if(isolated4)file_unref(isolated4);
	if(only6)file_unref(only6);
	if(accepted6)file_unref(accepted6);
	if(client4)file_unref(client4);
	if(conflict4)file_unref(conflict4);
	if(listener6)file_unref(listener6);
	#undef check
	return failed?EIO:0;
}

static int dualstack_selftest(void){
	int udp,tcp;
	udp=dualstack_udp_selftest();
	tcp=dualstack_tcp_selftest();
	if(udp||tcp)log_error("FAIL: dual-stack transport self test");
	else log_info("dual-stack transport self test passed");
	return udp?:tcp;
}

REGISTER_DRIVER_SELFTEST(dualstack,"dualstack","dual-stack transport self test",dualstack_selftest,SELFTEST_DEFAULT);
