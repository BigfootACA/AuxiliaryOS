/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef KERNEL_STORAGE_RPMB_H
#define KERNEL_STORAGE_RPMB_H

#include<kernel/task/sync.h>
#include<stddef.h>
#include<stdint.h>
#include<stdbool.h>

#define RPMB_FRAME_SIZE 512U
#define RPMB_MAX_FRAMES 128U
#define RPMB_REQ_COUNTER 2U
#define RPMB_REQ_READ 4U

typedef struct rpmb_reader{
	mutex lock;
	int(*submit)(void*data,bool send,void*buffer,size_t size);
	void*data;
}rpmb_reader;

typedef struct rpmb_info{
	uint32_t blocks_512,reliable_write_count;
}rpmb_info;

typedef struct rpmb_device{
	rpmb_reader reader;
	int(*get_info)(void*data,rpmb_info*info);
	struct rpmb_device*next;
	unsigned users;
	bool registered;
}rpmb_device;

extern int rpmb_reader_init(rpmb_reader*reader,int(*submit)(void*,bool,void*,size_t),void*data);
extern int rpmb_readonly_validate(const void*request,size_t request_size,size_t response_size);
extern int rpmb_ufs_readonly_validate(const uint8_t*cdb,unsigned cdb_size,bool send,const void*data,size_t size);
extern int rpmb_readonly_route(rpmb_reader*reader,const void*request,size_t request_size,void*response,size_t response_size);
extern int rpmb_device_register(rpmb_device*dev);
extern int rpmb_device_unregister(rpmb_device*dev);
extern rpmb_device*rpmb_device_get(void);
extern void rpmb_device_put(rpmb_device*dev);
extern int rpmb_device_info(rpmb_device*dev,rpmb_info*info);

#endif
