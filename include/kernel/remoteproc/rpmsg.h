/* SPDX-License-Identifier: BSD-3-Clause */
/* Remote processor messaging API, derived from Linux include/linux/rpmsg.h. */

#ifndef _KERNEL_RPMSG_H
#define _KERNEL_RPMSG_H

#include<defines.h>
#include<limits.h>
#include<stdbool.h>
#include<stddef.h>
#include<stdint.h>

typedef struct device device;
typedef union of_node of_node;
typedef struct of_match of_match;
typedef struct rpmsg_device rpmsg_device;
typedef struct rpmsg_driver rpmsg_driver;
typedef struct rpmsg_endpoint rpmsg_endpoint;
typedef struct rpmsg_device_ops rpmsg_device_ops;
typedef struct rpmsg_endpoint_ops rpmsg_endpoint_ops;

#define RPMSG_NAME_SIZE 32U
#define RPMSG_ADDR_ANY UINT32_MAX

typedef struct rpmsg_channel_info{
	char name[RPMSG_NAME_SIZE];
	uint32_t src;
	uint32_t dst;
}rpmsg_channel_info;

typedef struct rpmsg_device_id{
	char name[RPMSG_NAME_SIZE];
}rpmsg_device_id;

typedef int(*rpmsg_rx_callback)(
	rpmsg_device*rpdev,const void*data,size_t length,void*private,
	uint32_t source
);
typedef int(*rpmsg_flow_callback)(rpmsg_device*rpdev,void*private,bool enable);

struct rpmsg_endpoint_ops{
	void(*quiesce)(rpmsg_endpoint*endpoint);
	void(*destroy_ept)(rpmsg_endpoint*endpoint);
	int(*send)(rpmsg_endpoint*endpoint,const void*data,size_t length);
	int(*sendto)(
		rpmsg_endpoint*endpoint,const void*data,size_t length,
		uint32_t destination
	);
	int(*trysend)(rpmsg_endpoint*endpoint,const void*data,size_t length);
	int(*trysendto)(
		rpmsg_endpoint*endpoint,const void*data,size_t length,
		uint32_t destination
	);
	int(*set_flow_control)(
		rpmsg_endpoint*endpoint,bool pause,uint32_t destination
	);
	int(*get_mtu)(rpmsg_endpoint*endpoint,size_t*mtu);
};

struct rpmsg_endpoint{
	rpmsg_device*rpdev;
	rpmsg_rx_callback callback;
	rpmsg_flow_callback flow_callback;
	void*private;
	uint32_t address;
	const rpmsg_endpoint_ops*ops;
};

struct rpmsg_device_ops{
	rpmsg_endpoint*(*create_ept)(
		rpmsg_device*rpdev,rpmsg_rx_callback callback,void*private,
		const rpmsg_channel_info*channel
	);
	int(*announce_create)(rpmsg_device*rpdev);
	int(*announce_destroy)(rpmsg_device*rpdev);
};

struct rpmsg_device{
	device*parent;
	of_node*of;
	rpmsg_device_id id;
	uint32_t src;
	uint32_t dst;
	rpmsg_endpoint*endpoint;
	const rpmsg_device_ops*ops;
	void*transport_private;
	/* Owned by the bound consumer, cleared only after its callbacks drain. */
	void*driver_private;
	rpmsg_driver*driver;
	rpmsg_device*next;
	const rpmsg_driver*last_failed_driver;
	bool announce;
	bool little_endian;
	bool registered;
	bool binding;
	bool removing;
};

struct rpmsg_driver{
	const char*name;
	const rpmsg_device_id*id_table;
	/* Optional fallback for channels described only by their OF node. */
	const of_match*of;
	int(*probe)(rpmsg_device*rpdev);
	void(*remove)(rpmsg_device*rpdev);
	rpmsg_rx_callback callback;
	rpmsg_flow_callback flow_control;
	rpmsg_driver*next;
	bool registered;
};

extern int rpmsg_driver_register(rpmsg_driver*driver);
extern int rpmsg_driver_unregister(rpmsg_driver*driver);
extern int rpmsg_device_register(rpmsg_device*rpdev);
extern int rpmsg_device_unregister(rpmsg_device*rpdev);
extern rpmsg_device*rpmsg_device_find(
	device*parent,const rpmsg_channel_info*channel
);

extern rpmsg_endpoint*rpmsg_create_ept(
	rpmsg_device*rpdev,rpmsg_rx_callback callback,void*private,
	const rpmsg_channel_info*channel
);
extern void rpmsg_destroy_ept(rpmsg_endpoint*endpoint);
extern int rpmsg_send(rpmsg_endpoint*endpoint,const void*data,size_t length);
extern int rpmsg_sendto(
	rpmsg_endpoint*endpoint,const void*data,size_t length,uint32_t destination
);
extern int rpmsg_trysend(rpmsg_endpoint*endpoint,const void*data,size_t length);
extern int rpmsg_trysendto(
	rpmsg_endpoint*endpoint,const void*data,size_t length,uint32_t destination
);
extern int rpmsg_set_flow_control(
	rpmsg_endpoint*endpoint,bool pause,uint32_t destination
);
extern int rpmsg_get_mtu(rpmsg_endpoint*endpoint,size_t*mtu);

#if defined(KERNEL_CONSTRUCTOR)
#define REGISTER_RPMSG_DRIVER(_driver) \
	static void CONCATENATE(register_rpmsg_driver_,_driver)(void){ \
		(void)rpmsg_driver_register(&(_driver)); \
	} \
	KERNEL_CONSTRUCTOR(CONCATENATE(register_rpmsg_driver_,_driver))
#endif

#endif
