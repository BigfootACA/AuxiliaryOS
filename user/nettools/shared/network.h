/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef NETTOOLS_NETWORK_H
#define NETTOOLS_NETWORK_H

#include<defines.h>
#include<ipcbus.h>
#include<cJSON.h>

#define NETD_BUS_PATH "/system/network"
#define NETD_CONFIG_PATH "/network/config"
#define NETD_STATE_PATH "/var/lib/netd"
#define NETD_CONFIG_FILE NETD_STATE_PATH "/config.json"
#define NETD_KERNEL_BUS "/kernel/network"
#define NETD_EPOCH_MAX 64U
#define NETD_ID_MAX 64U
#define NETD_NAME_MAX 128U
#define NETD_PATH_MAX 256U
#define NETD_MAX_LINKS 128U
#define NETD_MAX_PROFILES 128U
#define NETD_MAX_CONNECTIONS 128U
#define NETD_MAX_ADDRESSES 32U
#define NETD_MAX_ROUTES 32U
/* The otherwise-unprivileged user the DHCP daemon runs as. */
#define NETD_DHCP_UID 993U
#define NETD_DHCP_GID 993U
/* The otherwise-unprivileged user the DNS daemon runs as. */
#define NETD_DNS_UID 992U
#define NETD_DNS_GID 992U
/* The otherwise-unprivileged user the modem daemon runs as. */
#define NETD_MODEM_UID 991U
#define NETD_MODEM_GID 991U

typedef struct netd_strings{
	char**items;
	size_t count;
}netd_strings;

extern uint64_t net_now_ms(void);
extern bool net_policy_caller(ipcbus_call*call);
extern int net_wait_fd(int fd,short events,int timeout_ms);
extern int net_read_regular(const char*path,void*buffer,size_t capacity,
	size_t*length);
extern int net_write_atomic(const char*path,const void*data,size_t length,
	mode_t mode);
extern int net_parse_hardware(const char*text,uint8_t*mac,size_t capacity);
extern int net_format_mac(const uint8_t*mac,size_t length,char*text,
	size_t size);
extern int net_hex_decode(const char*text,uint8_t*out,size_t capacity,
	size_t*length);
extern char*net_hex_encode(const void*data,size_t length);
extern bool net_string_array(ipcbus_view view,netd_strings*out);
extern void net_strings_free(netd_strings*strings);
extern bool net_view_key_allowed(ipcbus_view view,const char*const*keys,
	size_t count);
extern int net_json_write(ipcbus_writer*w,const cJSON*value);
extern int net_json_to_bus(const cJSON*value,ipcbus_value**out);
extern int net_bus_to_json(ipcbus_view value,cJSON**out);
extern const char*net_json_string(const cJSON*object,const char*key,
	const char*fallback);
extern int net_json_int(const cJSON*object,const char*key,int fallback,
	int min,int max);
extern int64_t net_json_i64(const cJSON*object,const char*key,
	int64_t fallback,int64_t min,int64_t max);
extern bool net_json_bool(const cJSON*object,const char*key,bool fallback);
extern bool net_ipv4_unicast(uint32_t address);
extern bool net_ipv4_usable(uint32_t address,unsigned prefix);
extern cJSON*net_json_load(const char*text,size_t length);
extern char*net_json_print(const cJSON*value,size_t*length);
extern int net_bus_call(int bus,const char*path,const char*name,
	const ipcbus_value*args,ipcbus_value**result);
extern int net_bus_call_writer(int bus,const char*path,const char*name,
	ipcbus_writer*w,ipcbus_value**result);
extern int net_bus_publish(int channel,const cJSON*value);
extern int net_bus_chmod(int handle,mode_t mode);
extern int net_bus_property(int bus,const char*path,const char*name,
	const cJSON*value);
extern int net_bus_property_writer(int bus,const char*path,const char*name,
	ipcbus_writer*w);
extern const char*net_error_name(int error);
extern int net_tool_snapshot(int bus,cJSON**out);
extern cJSON*net_snapshot_link(cJSON*root,const char*name);
extern int net_tool_find_link(int bus,const char*name,cJSON**root,cJSON**link);
extern int net_tool_edit(int bus,cJSON*arguments,cJSON**result);
extern cJSON*net_link_addresses(cJSON*link);
extern cJSON*net_link_routes(cJSON*link);
extern cJSON*net_link_address_specs(cJSON*link);
extern cJSON*net_link_route_specs(cJSON*link);
extern cJSON*net_link_edit_args(cJSON*link);

#endif
