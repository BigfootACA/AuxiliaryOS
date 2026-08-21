/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#define TAG "can-raw-options"
#include<defines.h>
#include<errno.h>
#include<stddef.h>
#include<stdint.h>
#include<stdlib.h>
#include<string.h>
#include<sys/socket.h>
#include<kernel/net/can.h>

static int can_option_read_int(const socket_buffer*value,int*result){
	if(!value||!result||value->length<sizeof(*result))RET(EINVAL);
	return socket_buffer_read(value,0,result,sizeof(*result));
}

static int can_option_write(
	socket_buffer*value,socklen_t*length,const void*data,size_t size
){
	size_t copy;
	if(!value||!length||(!data&&size))RET(EINVAL);
	copy=MIN((size_t)*length,size);
	if(copy&&socket_buffer_write(value,0,data,copy)!=0)RET(EFAULT);
	*length=(socklen_t)copy;
	return 0;
}

int can_raw_setsockopt(
	socket*sock,int level,int option,const socket_buffer*value
){
	can_raw_endpoint*endpoint=sock?sock->private:NULL;
	can_raw_filter*filters=NULL;
	size_t count;
	int number,r=0;
	if(!endpoint||!value)RET(EINVAL);
	if(level!=SOL_CAN_RAW)RET(ENOPROTOOPT);
	if(option==CAN_RAW_FILTER){
		if(value->length%sizeof(struct can_filter))RET(EINVAL);
		count=value->length/sizeof(struct can_filter);
		if(count>CAN_RAW_FILTER_MAX)RET(ENOSPC);
		if(count){
			filters=zalloc(count*sizeof(*filters));
			if(!filters)RET(ENOMEM);
			for(size_t i=0;i<count;i++)if(socket_buffer_read(
				value,i*sizeof(struct can_filter),&filters[i].filter,
				sizeof(filters[i].filter)
			)!=0){
				free(filters);
				RET(EFAULT);
			}
		}
		spinlock_lock(&endpoint->lock);
		if(endpoint->closed)r=EBADF;
		else{
			free(endpoint->filters);
			endpoint->filters=filters;
			endpoint->filter_count=count;
			filters=NULL;
		}
		spinlock_unlock(&endpoint->lock);
		free(filters);
		if(r)return SETERR(r);
		return 0;
	}
	if(option==CAN_RAW_ERR_FILTER){
		if(value->length<sizeof(uint32_t))RET(EINVAL);
		if(socket_buffer_read(value,0,&number,sizeof(uint32_t))!=0)RET(EFAULT);
		spinlock_lock(&endpoint->lock);
		if(endpoint->closed)r=EBADF;
		else endpoint->error_filter=(uint32_t)number&CAN_ERR_MASK;
		spinlock_unlock(&endpoint->lock);
		if(r)return SETERR(r);
		return 0;
	}
	if(option!=CAN_RAW_LOOPBACK&&option!=CAN_RAW_RECV_OWN_MSGS&&
		option!=CAN_RAW_FD_FRAMES&&option!=CAN_RAW_JOIN_FILTERS)
		RET(ENOPROTOOPT);
	CHKRET(can_option_read_int(value,&number));
	if(number!=0&&number!=1)RET(EINVAL);
	spinlock_lock(&endpoint->lock);
	if(endpoint->closed)r=EBADF;
	else if(option==CAN_RAW_LOOPBACK)endpoint->loopback=number!=0;
	else if(option==CAN_RAW_RECV_OWN_MSGS)endpoint->recv_own_msgs=number!=0;
	else if(option==CAN_RAW_FD_FRAMES)endpoint->fd_frames=number!=0;
	else endpoint->join_filters=number!=0;
	spinlock_unlock(&endpoint->lock);
	if(r)return SETERR(r);
	return 0;
}

int can_raw_getsockopt(
	socket*sock,int level,int option,socket_buffer*value,socklen_t*length
){
	can_raw_endpoint*endpoint=sock?sock->private:NULL;
	can_raw_filter*filters;
	size_t count,size;
	uint32_t error_filter;
	int number;
	if(!endpoint||!value||!length)RET(EINVAL);
	if(level!=SOL_CAN_RAW)RET(ENOPROTOOPT);
	if(option==CAN_RAW_FILTER){
		spinlock_lock(&endpoint->lock);
		count=endpoint->filter_count;
		size=count*sizeof(struct can_filter);
		if(endpoint->closed){
			spinlock_unlock(&endpoint->lock);
			RET(EBADF);
		}
		if(*length<size){
			*length=(socklen_t)size;
			spinlock_unlock(&endpoint->lock);
			RET(ERANGE);
		}
		filters=endpoint->filters;
		for(size_t i=0;i<count;i++)if(socket_buffer_write(
			value,i*sizeof(struct can_filter),&filters[i].filter,
			sizeof(filters[i].filter)
		)!=0){
			spinlock_unlock(&endpoint->lock);
			RET(EFAULT);
		}
		spinlock_unlock(&endpoint->lock);
		*length=(socklen_t)size;
		return 0;
	}
	spinlock_lock(&endpoint->lock);
	if(option==CAN_RAW_ERR_FILTER)error_filter=endpoint->error_filter;
	else if(option==CAN_RAW_LOOPBACK)number=endpoint->loopback;
	else if(option==CAN_RAW_RECV_OWN_MSGS)number=endpoint->recv_own_msgs;
	else if(option==CAN_RAW_FD_FRAMES)number=endpoint->fd_frames;
	else if(option==CAN_RAW_JOIN_FILTERS)number=endpoint->join_filters;
	else{
		spinlock_unlock(&endpoint->lock);
		RET(ENOPROTOOPT);
	}
	spinlock_unlock(&endpoint->lock);
	if(option==CAN_RAW_ERR_FILTER)
		return can_option_write(value,length,&error_filter,sizeof(error_filter));
	return can_option_write(value,length,&number,sizeof(number));
}
