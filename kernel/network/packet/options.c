/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * AF_PACKET socket options and multicast memberships.
 */

#define TAG "packet-options"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stddef.h>
#include<stdint.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<sys/socket.h>
#include<linux/if_packet.h>
#include<kernel/net/netdevice.h>
#include<kernel/net/socket.h>
#include<kernel/mm/vma.h>
#include "packet.h"

static int packet_option_read_int(const socket_buffer*value,int*out){
	if(!value||!out||value->length<sizeof(*out))RET(EINVAL);
	return socket_buffer_read(value,0,out,sizeof(*out));
}

static int packet_option_write(socket_buffer*value,socklen_t*length,const void*data,size_t size){
	size_t copy;
	if(!value||!length||(!data&&size))RET(EINVAL);
	copy=MIN((size_t)*length,size);
	if(copy&&socket_buffer_write(value,0,data,copy)!=0)RET(EFAULT);
	*length=(socklen_t)copy;
	return 0;
}

static bool packet_membership_equal(const struct packet_mreq*first,const struct packet_mreq*second){
	return first->mr_ifindex==second->mr_ifindex&&first->mr_type==second->mr_type&&
		first->mr_alen==second->mr_alen&&!memcmp(first->mr_address,second->mr_address,first->mr_alen);
}

static int packet_membership_change(packet_endpoint*endpoint,const socket_buffer*value,bool add){
	struct packet_mreq request;
	packet_membership**at,*membership=NULL;
	net_device*dev=NULL,*membership_dev;
	uintn_t dev_flags;
	uint32_t flag;
	int rollback,r=0;
	bool restore=false,existing;
	if(value->length<sizeof(request))RET(EINVAL);
	if(socket_buffer_read(value,0,&request,sizeof(request))!=0)RET(EFAULT);
	if(request.mr_ifindex<=0||request.mr_alen>sizeof(request.mr_address))RET(EINVAL);
	if(request.mr_type>PACKET_MR_UNICAST)RET(EINVAL);
	flag=packet_membership_flag(request.mr_type);
	if(add&&!flag)RET(EOPNOTSUPP);
	if(add){
		dev=netdev_get_by_index((uint32_t)request.mr_ifindex);
		if(!dev)return errno?:ENODEV;
	}
	if((r=mutex_lock(&endpoint->control_lock))!=0)goto fail;
	spinlock_lock(&endpoint->lock);
	for(at=&endpoint->memberships;*at;at=&(*at)->next)
		if(packet_membership_equal(&(*at)->request,&request)&&(!add||(*at)->dev==dev))break;
	existing=*at!=NULL;
	if(endpoint->closed)r=EBADF;
	if(add){
		if(!r&&existing){
			if((*at)->refs==UINT_MAX)r=EOVERFLOW;
			else (*at)->refs++;
		}
	}else if(!r&&*at){
		if((*at)->refs>1)(*at)->refs--;
		else{
			membership=*at;
			*at=membership->next;
			membership->next=NULL;
		}
	}
	spinlock_unlock(&endpoint->lock);
	if(r||(add&&existing)||(!add&&!membership))goto unlock;
	if(add){
		membership=zalloc(sizeof(*membership));
		if(!membership){
			r=ENOMEM;
			goto unlock;
		}
		membership->dev=dev;
		dev=NULL;
		membership->request=request;
		membership->refs=1;
		if((r=netdev_change_rx_mode(membership->dev,flag,1))!=0)goto unlock;
		membership_dev=membership->dev;
		spinlock_lock(&endpoint->lock);
		if(endpoint->closed)r=EBADF;
		else{
			dev_flags=spinlock_lock_irqsave(&membership_dev->lock);
			if(!membership_dev->registered)r=ENODEV;
			else{
				membership->next=endpoint->memberships;
				endpoint->memberships=membership;
				membership=NULL;
			}
			spinlock_unlock_irqrestore(&membership_dev->lock,dev_flags);
		}
		spinlock_unlock(&endpoint->lock);
		if(r){
			rollback=netdev_change_rx_mode(membership->dev,flag,-1);
			if(rollback&&r==EBADF)r=rollback;
		}
	}else if(flag&&(r=netdev_change_rx_mode(membership->dev,flag,-1))!=0){
		if(r==ENODEV)r=0;
		else{
			membership_dev=membership->dev;
			spinlock_lock(&endpoint->lock);
			dev_flags=spinlock_lock_irqsave(&membership_dev->lock);
			restore=!endpoint->closed&&membership_dev->registered;
			if(restore){
				membership->next=endpoint->memberships;
				endpoint->memberships=membership;
				membership=NULL;
			}
			spinlock_unlock_irqrestore(&membership_dev->lock,dev_flags);
			spinlock_unlock(&endpoint->lock);
			if(!restore)r=0;
		}
	}
	unlock:
	mutex_unlock(&endpoint->control_lock);
	fail:
	if(dev)netdev_put(dev);
	if(membership){
		netdev_put(membership->dev);
		free(membership);
	}
	if(r)return SETERR(r);
	return 0;
}

static int packet_filter_change(packet_endpoint*endpoint,
	const socket_buffer*value,bool detach){
	struct sock_filter filter[PACKET_FILTER_MAX];
	struct sock_fprog program={0};
	size_t length=0;
	int r=0;
	if(!detach){
		if(value->length<sizeof(program)||
		   socket_buffer_read(value,0,&program,sizeof(program)))
			RET(EFAULT);
		if(program.len>PACKET_FILTER_MAX)RET(E2BIG);
		if(program.len&&!program.filter)RET(EFAULT);
		length=(size_t)program.len*sizeof(*filter);
		if(length){
			int copy=value->mm?mm_copy_from_user(value->mm,filter,
				(uintn_t)(uintptr_t)program.filter,length):
				(memcpy(filter,program.filter,length),0);
			if(copy)RET(EFAULT);
		}
	}
	spinlock_lock(&endpoint->lock);
	if(endpoint->closed)r=EBADF;
	else if(detach||!program.len)endpoint->filter_len=0;
	else{
		memcpy(endpoint->filter,filter,length);
		endpoint->filter_len=program.len;
	}
	spinlock_unlock(&endpoint->lock);
	if(r)return SETERR(r);
	return 0;
}

int packet_setsockopt(socket*sock,int level,int option,const socket_buffer*value){
	packet_endpoint*endpoint=sock?sock->private:NULL;
	int number,r;
	bool integer_option;
	if(!endpoint||!value)RET(EINVAL);
	if(level==SOL_SOCKET&&(option==SO_ATTACH_FILTER||
	   option==SO_DETACH_FILTER))
		return packet_filter_change(endpoint,value,
			option==SO_DETACH_FILTER);
	if(level!=SOL_PACKET)RET(ENOPROTOOPT);
	if(option==PACKET_ADD_MEMBERSHIP||option==PACKET_DROP_MEMBERSHIP)
		return packet_membership_change(endpoint,value,option==PACKET_ADD_MEMBERSHIP);
	switch(option){
		case PACKET_RECV_OUTPUT:
		case PACKET_RX_RING:
		case PACKET_TX_RING:
		case PACKET_VNET_HDR:
		case PACKET_VNET_HDR_SZ:
		case PACKET_TX_TIMESTAMP:
		case PACKET_TIMESTAMP:
		case PACKET_FANOUT:
		case PACKET_FANOUT_DATA:
		case PACKET_TX_HAS_OFF:
		case PACKET_ROLLOVER_STATS:
			RET(EOPNOTSUPP);
		default:break;
	}
	integer_option=option==PACKET_COPY_THRESH||option==PACKET_VERSION||option==PACKET_RESERVE;
	integer_option=integer_option||option==PACKET_LOSS||option==PACKET_IGNORE_OUTGOING||option==PACKET_QDISC_BYPASS;
	if(integer_option&&value->length!=sizeof(int))RET(EINVAL);
	CHKRET(packet_option_read_int(value,&number));
	spinlock_lock(&endpoint->lock);
	if(endpoint->closed)r=EBADF;
	else switch(option){
		case PACKET_AUXDATA:
			endpoint->auxdata=number!=0;
			r=0;
			break;
		case PACKET_ORIGDEV:
			endpoint->origdev=number!=0;
			r=0;
			break;
		case PACKET_COPY_THRESH:
			if(number<0)r=EINVAL;
			else{
				endpoint->copy_threshold=(uint32_t)number;
				r=0;
			}
			break;
		case PACKET_VERSION:
			if(number<TPACKET_V1||number>TPACKET_V3)r=EINVAL;
			else{
				endpoint->version=(uint8_t)number;
				r=0;
			}
			break;
		case PACKET_RESERVE:
			if(number<0)r=EINVAL;
			else{
				endpoint->reserve=(uint32_t)number;
				r=0;
			}
			break;
		case PACKET_LOSS:
			endpoint->loss=number!=0;
			r=0;
			break;
		case PACKET_IGNORE_OUTGOING:
			if(number<0||number>1)r=EINVAL;
			else{
				endpoint->ignore_outgoing=number!=0;
				r=0;
			}
			break;
		case PACKET_QDISC_BYPASS:
			endpoint->qdisc_bypass=number!=0;
			r=0;
			break;
		default:r=ENOPROTOOPT;break;
	}
	spinlock_unlock(&endpoint->lock);
	if(r)return SETERR(r);
	return 0;
}

int packet_getsockopt(socket*sock,int level,int option,socket_buffer*value,socklen_t*length){
	packet_endpoint*endpoint=sock?sock->private:NULL;
	struct tpacket_stats_v3 stats3={0};
	struct tpacket_stats stats={0};
	uint8_t version;
	int number=0,r=0;
	if(!endpoint||!value||!length)RET(EINVAL);
	if(level!=SOL_PACKET)RET(ENOPROTOOPT);
	if(option==PACKET_HDRLEN){
		CHKRET(packet_option_read_int(value,&number));
		switch(number){
			case TPACKET_V1:number=TPACKET_HDRLEN;break;
			case TPACKET_V2:number=TPACKET2_HDRLEN;break;
			case TPACKET_V3:number=TPACKET3_HDRLEN;break;
			default:RET(EINVAL);
		}
		return packet_option_write(value,length,&number,sizeof(number));
	}
	spinlock_lock(&endpoint->lock);
	version=endpoint->version;
	if(endpoint->closed)r=EBADF;
	else switch(option){
		case PACKET_STATISTICS:
			if(endpoint->version==TPACKET_V3){
				stats3.tp_packets=endpoint->packets;
				stats3.tp_drops=endpoint->drops;
			}else{
				stats.tp_packets=endpoint->packets;
				stats.tp_drops=endpoint->drops;
			}
			endpoint->packets=0;
			endpoint->drops=0;
			break;
		case PACKET_AUXDATA:number=endpoint->auxdata;break;
		case PACKET_ORIGDEV:number=endpoint->origdev;break;
		case PACKET_COPY_THRESH:number=(int)endpoint->copy_threshold;break;
		case PACKET_VERSION:number=endpoint->version;break;
		case PACKET_RESERVE:number=(int)endpoint->reserve;break;
		case PACKET_LOSS:number=endpoint->loss;break;
		case PACKET_IGNORE_OUTGOING:number=endpoint->ignore_outgoing;break;
		case PACKET_QDISC_BYPASS:number=endpoint->qdisc_bypass;break;
		default:r=ENOPROTOOPT;break;
	}
	spinlock_unlock(&endpoint->lock);
	if(r)return SETERR(r);
	if(option==PACKET_STATISTICS){
		if(version==TPACKET_V3)return packet_option_write(value,length,&stats3,sizeof(stats3));
		return packet_option_write(value,length,&stats,sizeof(stats));
	}
	return packet_option_write(value,length,&number,sizeof(number));
}
