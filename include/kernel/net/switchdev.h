/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Linux-compatible switchdev control-plane API.
 */

#ifndef _KERNEL_NET_SWITCHDEV_H
#define _KERNEL_NET_SWITCHDEV_H

#include<defines.h>
#include<errno.h>
#include<stdint.h>
#include<stdbool.h>
#include<kernel/net/netdevice.h>

#ifdef __cplusplus
extern "C"{
#endif

#define SWITCHDEV_F_NO_RECURSE      BIT(0)
#define SWITCHDEV_F_SKIP_EOPNOTSUPP BIT(1)
#define SWITCHDEV_F_DEFER           BIT(2)
#define SWITCHDEV_F_NO_FOREIGN      BIT(3)
#define SWITCHDEV_NOTIFIERS_MAX     32

typedef enum switchdev_attr_id switchdev_attr_id;
typedef enum switchdev_obj_id switchdev_obj_id;
typedef enum switchdev_notifier_type switchdev_notifier_type;
typedef struct switchdev_attr switchdev_attr;
typedef struct switchdev_obj switchdev_obj;
typedef struct switchdev_obj_port_vlan switchdev_obj_port_vlan;
typedef struct switchdev_obj_port_mdb switchdev_obj_port_mdb;
typedef struct switchdev_notifier_info switchdev_notifier_info;
typedef struct switchdev_notifier_fdb_info switchdev_notifier_fdb_info;
typedef struct switchdev_notifier_port_obj_info switchdev_notifier_port_obj_info;
typedef struct switchdev_notifier_port_attr_info switchdev_notifier_port_attr_info;
typedef struct switchdev_notifier switchdev_notifier;

enum switchdev_attr_id{
	SWITCHDEV_ATTR_ID_UNDEFINED,
	SWITCHDEV_ATTR_ID_PORT_STP_STATE,
	SWITCHDEV_ATTR_ID_PORT_BRIDGE_FLAGS,
	SWITCHDEV_ATTR_ID_PORT_PRE_BRIDGE_FLAGS,
	SWITCHDEV_ATTR_ID_PORT_MROUTER,
	SWITCHDEV_ATTR_ID_BRIDGE_AGEING_TIME,
	SWITCHDEV_ATTR_ID_BRIDGE_VLAN_FILTERING,
	SWITCHDEV_ATTR_ID_BRIDGE_VLAN_PROTOCOL,
};

typedef struct switchdev_brport_flags{
	unsigned long val;
	unsigned long mask;
}switchdev_brport_flags;

struct switchdev_attr{
	net_device*orig_dev;
	switchdev_attr_id id;
	uint32_t flags;
	void*complete_priv;
	void(*complete)(net_device*dev,int error,void*private);
	union{
		uint8_t stp_state;
		switchdev_brport_flags brport_flags;
		bool mrouter;
		uint64_t ageing_time;
		bool vlan_filtering;
		uint16_t vlan_protocol;
	}u;
};

enum switchdev_obj_id{
	SWITCHDEV_OBJ_ID_UNDEFINED,
	SWITCHDEV_OBJ_ID_PORT_VLAN,
	SWITCHDEV_OBJ_ID_PORT_MDB,
	SWITCHDEV_OBJ_ID_HOST_MDB,
};

struct switchdev_obj{
	net_device*orig_dev;
	switchdev_obj_id id;
	uint32_t flags;
	void*complete_priv;
	void(*complete)(net_device*dev,int error,void*private);
};

struct switchdev_obj_port_vlan{
	switchdev_obj obj;
	uint16_t flags;
	uint16_t vid;
	bool changed;
};

#define SWITCHDEV_OBJ_PORT_VLAN(_obj) \
	container_of((_obj),switchdev_obj_port_vlan,obj)

struct switchdev_obj_port_mdb{
	switchdev_obj obj;
	uint8_t addr[6];
	uint16_t vid;
};

#define SWITCHDEV_OBJ_PORT_MDB(_obj) \
	container_of((_obj),switchdev_obj_port_mdb,obj)

enum switchdev_notifier_type{
	SWITCHDEV_FDB_ADD_TO_BRIDGE=1,
	SWITCHDEV_FDB_DEL_TO_BRIDGE,
	SWITCHDEV_FDB_ADD_TO_DEVICE,
	SWITCHDEV_FDB_DEL_TO_DEVICE,
	SWITCHDEV_FDB_OFFLOADED,
	SWITCHDEV_FDB_FLUSH_TO_BRIDGE,
	SWITCHDEV_PORT_OBJ_ADD,
	SWITCHDEV_PORT_OBJ_DEL,
	SWITCHDEV_PORT_ATTR_SET,
};

struct switchdev_notifier_info{
	net_device*dev;
	const void*context;
};

struct switchdev_notifier_fdb_info{
	switchdev_notifier_info info;
	const uint8_t*addr;
	uint16_t vid;
	bool added_by_user;
	bool is_local;
	bool locked;
	bool offloaded;
};

struct switchdev_notifier_port_obj_info{
	switchdev_notifier_info info;
	const switchdev_obj*obj;
	bool handled;
};

struct switchdev_notifier_port_attr_info{
	switchdev_notifier_info info;
	const switchdev_attr*attr;
	bool handled;
};

typedef int(*switchdev_notifier_fn)(
	switchdev_notifier*notifier,
	unsigned long event,
	net_device*dev,
	switchdev_notifier_info*info
);

struct switchdev_notifier{
	switchdev_notifier_fn notify;
	switchdev_notifier*next;
	unsigned active;
	bool registered;
	bool blocking;
};

static inline bool switchdev_fdb_is_dynamically_learned(
	const switchdev_notifier_fdb_info*info
){
	return info&&!info->added_by_user&&!info->is_local;
}

extern int register_switchdev_notifier(switchdev_notifier*notifier);
extern int unregister_switchdev_notifier(switchdev_notifier*notifier);
extern int register_switchdev_blocking_notifier(switchdev_notifier*notifier);
extern int unregister_switchdev_blocking_notifier(switchdev_notifier*notifier);
extern int call_switchdev_notifiers(
	unsigned long event,net_device*dev,switchdev_notifier_info*info
);
extern int call_switchdev_blocking_notifiers(
	unsigned long event,net_device*dev,switchdev_notifier_info*info
);
extern int switchdev_port_attr_set(net_device*dev,const switchdev_attr*attr);
extern int switchdev_port_obj_add(net_device*dev,const switchdev_obj*obj);
extern int switchdev_port_obj_del(net_device*dev,const switchdev_obj*obj);
extern int switchdev_handle_port_attr_set(
	net_device*dev,switchdev_notifier_port_attr_info*info,
	bool(*check_cb)(const net_device*dev),
	int(*set_cb)(net_device*dev,const void*context,const switchdev_attr*attr)
);
extern int switchdev_handle_port_obj_add(
	net_device*dev,switchdev_notifier_port_obj_info*info,
	bool(*check_cb)(const net_device*dev),
	int(*add_cb)(net_device*dev,const void*context,const switchdev_obj*obj)
);
extern int switchdev_handle_port_obj_del(
	net_device*dev,switchdev_notifier_port_obj_info*info,
	bool(*check_cb)(const net_device*dev),
	int(*del_cb)(net_device*dev,const void*context,const switchdev_obj*obj)
);

#ifdef __cplusplus
}
#endif
#endif
