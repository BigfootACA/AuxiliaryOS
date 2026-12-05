/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_UEFI_PROVIDER_NETWORK_PRIVATE_H
#define KERNEL_UEFI_PROVIDER_NETWORK_PRIVATE_H

#include"../provider-private.h"
#include"../../domain/event-private.h"
#include<kernel/net/netdevice.h>
#include<kernel/net/cfg80211.h>
#include<kernel/net/ipv4.h>
#include<kernel/net/socket.h>
#include<kernel/fs/filesystem.h>
#include<kernel/mm/memory.h>
#include<kernel/task/handoff.h>
#include<kernel/firmware/efi-protocol.h>
#include<kernel/ns/capable.h>
#include<net/if_arp.h>
#include<net/route.h>
#include<linux/if_ether.h>
#include<efi/protocols/simple_network.h>
#include<efi/protocols/adapter_information.h>
#include<efi/protocols/ip4_config2.h>
#include<efi/protocols/ip6_config.h>
#include<efi/protocols/ip4.h>
#include<efi/protocols/udp4.h>
#include <efi/protocols/dns4.h>
#include <efi/protocols/dhcp4.h>
#include "packet.h"
#include<efi/protocols/tcp4.h>
#include<efi/protocols/arp.h>
#include<efi/protocols/vlan_config.h>
#include<efi/protocols/device_path.h>
#include<efi/efi_string.h>

#define EFI_NET_NIC_MAX 16U
#define EFI_NET_RX_SLOTS 64U
#define EFI_NET_FRAME_MAX 2048U
#define EFI_NET_IO_MAX 65536U
#define EFI_NET_DNS_MAX 8U
#define EFI_NET_VLAN_MAX 16U
#define EFI_NET_FRAGMENT_MAX 16U
#define EFI_NET_ETH_HEADER 14U
#define EFI_NET_WORKER_IDLE_MS 10U
#define EFI_NET_IP6_NOTIFY_MS 100U

typedef enum efi_net_method {
	EFI_NET_SNP_START,
	EFI_NET_SNP_STOP,
	EFI_NET_SNP_INITIALIZE,
	EFI_NET_SNP_RESET,
	EFI_NET_SNP_SHUTDOWN,
	EFI_NET_SNP_RECEIVE_FILTERS,
	EFI_NET_SNP_STATION_ADDRESS,
	EFI_NET_SNP_STATISTICS,
	EFI_NET_SNP_MCAST_IP_TO_MAC,
	EFI_NET_SNP_NVDATA,
	EFI_NET_SNP_GET_STATUS,
	EFI_NET_SNP_TRANSMIT,
	EFI_NET_SNP_RECEIVE,
	EFI_NET_ADAPTER_GET_INFORMATION,
	EFI_NET_ADAPTER_SET_INFORMATION,
	EFI_NET_ADAPTER_GET_SUPPORTED_TYPES,
	EFI_NET_CONFIG_SET_DATA,
	EFI_NET_CONFIG_GET_DATA,
	EFI_NET_CONFIG_REGISTER_NOTIFY,
	EFI_NET_CONFIG_UNREGISTER_NOTIFY,
	EFI_NET_BINDING_CREATE_CHILD,
	EFI_NET_BINDING_DESTROY_CHILD,
	EFI_NET_IP4_GET_MODE_DATA,
	EFI_NET_IP4_CONFIGURE,
	EFI_NET_IP4_GROUPS,
	EFI_NET_IP4_ROUTES,
	EFI_NET_IP4_TRANSMIT,
	EFI_NET_IP4_RECEIVE,
	EFI_NET_IP4_CANCEL,
	EFI_NET_IP4_POLL,
	EFI_NET_UDP4_GET_MODE_DATA,
	EFI_NET_UDP4_CONFIGURE,
	EFI_NET_UDP4_GROUPS,
	EFI_NET_UDP4_ROUTES,
	EFI_NET_UDP4_TRANSMIT,
	EFI_NET_UDP4_RECEIVE,
	EFI_NET_UDP4_CANCEL,
	EFI_NET_UDP4_POLL,
	EFI_NET_TCP4_GET_MODE_DATA,
	EFI_NET_TCP4_CONFIGURE,
	EFI_NET_TCP4_ROUTES,
	EFI_NET_TCP4_CONNECT,
	EFI_NET_TCP4_ACCEPT,
	EFI_NET_TCP4_TRANSMIT,
	EFI_NET_TCP4_RECEIVE,
	EFI_NET_TCP4_CLOSE,
	EFI_NET_TCP4_CANCEL,
	EFI_NET_TCP4_POLL,
	EFI_NET_ARP_CONFIGURE,
	EFI_NET_ARP_ADD,
	EFI_NET_ARP_FIND,
	EFI_NET_ARP_DELETE,
	EFI_NET_ARP_FLUSH,
	EFI_NET_ARP_REQUEST,
	EFI_NET_ARP_CANCEL,
	EFI_NET_DNS4_GET_MODE_DATA,
	EFI_NET_DNS4_CONFIGURE,
	EFI_NET_DNS4_HOST_NAME_TO_IP,
	EFI_NET_DNS4_IP_TO_HOST_NAME,
	EFI_NET_DNS4_GENERAL_LOOKUP,
	EFI_NET_DNS4_UPDATE_CACHE,
	EFI_NET_DNS4_POLL,
	EFI_NET_DNS4_CANCEL,
	EFI_NET_MNP_GET_MODE_DATA,
	EFI_NET_MNP_CONFIGURE,
	EFI_NET_MNP_MCAST_IP_TO_MAC,
	EFI_NET_MNP_GROUPS,
	EFI_NET_MNP_TRANSMIT,
	EFI_NET_MNP_RECEIVE,
	EFI_NET_MNP_CANCEL,
	EFI_NET_MNP_POLL,
	EFI_NET_DHCP4_GET_MODE_DATA,
	EFI_NET_DHCP4_CONFIGURE,
	EFI_NET_DHCP4_START,
	EFI_NET_DHCP4_RENEW_REBIND,
	EFI_NET_DHCP4_RELEASE,
	EFI_NET_DHCP4_STOP,
	EFI_NET_DHCP4_BUILD,
	EFI_NET_DHCP4_TRANSMIT_RECEIVE,
	EFI_NET_DHCP4_PARSE,
	EFI_NET_VLAN_SET,
	EFI_NET_VLAN_FIND,
	EFI_NET_VLAN_REMOVE,
	EFI_NET_IP6_CONFIG_SET,
	EFI_NET_IP6_CONFIG_GET,
	EFI_NET_IP6_CONFIG_REGISTER,
	EFI_NET_IP6_CONFIG_UNREGISTER,
	EFI_NET_METHOD_COUNT,
} efi_net_method;

typedef enum efi_net_child_kind {
	EFI_NET_CHILD_IP4,
	EFI_NET_CHILD_UDP4,
	EFI_NET_CHILD_TCP4,
	EFI_NET_CHILD_ARP,
	EFI_NET_CHILD_DNS4,
	EFI_NET_CHILD_MNP,
	EFI_NET_CHILD_DHCP4,
} efi_net_child_kind;

typedef enum efi_net_request_kind{
	EFI_NET_REQUEST_NONE,
	EFI_NET_REQUEST_TRANSMIT,
	EFI_NET_REQUEST_RECEIVE,
	EFI_NET_REQUEST_CONNECT,
	EFI_NET_REQUEST_ACCEPT,
	EFI_NET_REQUEST_CLOSE,
}efi_net_request_kind;

struct efi_net_request_queue;
struct efi_net_state;

typedef struct efi_net_request{
	list node;
	struct efi_net_request_queue*queue;
	efi_net_request_kind kind;
	uintn_t token;
	uintn_t data;
	uintn_t buffer;
	uint32_t address;
	uint16_t port;
	int flags;
	size_t length;
	size_t offset;
	void*scratch;
	size_t scratch_length;
	efi_domain_event*event;
	uintn_t event_handle;
	bool active;
	bool published;
	bool retry;
	int error;
}efi_net_request;

typedef struct efi_net_request_queue{
	list*pending;
	struct efi_net_state*state;
}efi_net_request_queue;

typedef struct efi_net_rx_buffer{
	list node;
	uintn_t pool;
	uintn_t event;
	efi_domain_event*signal;
}efi_net_rx_buffer;

typedef struct efi_net_rx_slot{
	uint16_t length;
	uint8_t data[EFI_NET_FRAME_MAX];
}efi_net_rx_slot;

typedef struct efi_net_nic_pool{
	efi_simple_network_protocol snp;
	efi_simple_network_mode mode;
	efi_adapter_information_protocol adapter;
	efi_ip4_config2_protocol config;
	efi_ip6_config_protocol ip6_config;
	efi_service_binding_protocol ip4_binding;
	efi_service_binding_protocol udp4_binding;
	efi_service_binding_protocol tcp4_binding;
	efi_service_binding_protocol arp_binding;
	efi_service_binding_protocol dns4_binding;
	efi_service_binding_protocol mnp_binding;
	efi_service_binding_protocol dhcp4_binding;
	efi_vlan_config_protocol vlan;
	efi_device_path_protocol path[32];
}efi_net_nic_pool;

typedef struct efi_net_child_pool{
	union{
		efi_ip4_protocol ip4;
		efi_udp4_protocol udp4;
		efi_tcp4_protocol tcp4;
		efi_arp_protocol arp;
		efi_dns4_protocol dns4;
		efi_managed_network_protocol mnp;
		efi_dhcp4_protocol dhcp4;
	};
}efi_net_child_pool;

struct efi_net_state;
struct efi_net_nic;

typedef struct efi_net_child{
	list node;
	struct efi_net_nic*nic;
	task*owner;
	efi_net_child_kind kind;
	uintn_t backing;
	uintn_t handle;
	struct file*file;
	socket*sock;
	bool configured;
	bool passive;
	bool closed;
	bool connecting;
	uint32_t station_address;
	uint32_t remote_address;
	uint16_t station_port;
	uint16_t remote_port;
	efi_ip4_config_data ip4_config;
	efi_udp4_config_data udp4_config;
	efi_tcp4_config_data tcp4_config;
	efi_tcp4_option tcp4_option;
	efi_arp_config_data arp_config;
	efi_dns4_config_data dns4_config;
	uint32_t dns4_server;
	efi_managed_network_config_data mnp_config;
	efi_dhcp4_config_data dhcp4_config;
	efi_net_dhcp_reply dhcp4_lease;
	uint32_t dhcp4_state;
	uint32_t dhcp4_xid;
	uint32_t dhcp4_attempts;
	uint64_t dhcp4_retry_at;
	uint64_t dhcp4_expiry;
	uint64_t dhcp4_renew_at;
	uint64_t dhcp4_rebind_at;
	bool dhcp4_sync;
	uint8_t dhcp4_server_mac[ETH_ALEN];
	bool dhcp4_server_mac_valid;
	efi_status dhcp4_result;
	efi_domain_event *dhcp4_event;
	efi_domain_event *dhcp4_tx_event;
	uintn_t dhcp4_tx_token;
	uint64_t dhcp4_tx_deadline;
	uintn_t dhcp4_tx_reply;
	uint8_t dhcp4_reply_packet[1024];
	size_t dhcp4_reply_length;
	efi_ip4_route_table route[IPV4_ROUTE_MAX];
	size_t route_count;
	uint32_t arp_pending_address;
	uintn_t arp_hardware_address;
	uintn_t arp_event_handle;
	efi_domain_event*arp_event;
	bool arp_pending;
	uint32_t arp_attempts;
	uint64_t arp_retry_at;
#ifdef CONFIG_SELFTEST
	unsigned test_rx_failure;
	socket *test_dhcp4_socket;
#endif
	efi_net_request_queue rx_queue;
	efi_net_request_queue tx_queue;
	efi_net_request_queue connect_queue;
	efi_net_request_queue accept_queue;
	efi_net_request_queue close_queue;
	list*rx_buffers;
	unsigned refs;
}efi_net_child;

typedef void(*efi_net_child_call_hook)(void*);
extern void efi_net_test_set_child_call_hook(efi_net_child_call_hook hook,void*data);
typedef void(*efi_net_nic_removal_hook)(void*,struct efi_net_nic*);
extern void efi_net_test_set_nic_removal_hook(efi_net_nic_removal_hook hook,void*data);
typedef void(*efi_net_request_hook)(efi_net_request*);
extern efi_net_request_hook efi_net_request_begin_hook;
extern void*efi_net_request_begin_hook_data;
extern void efi_net_test_set_request_begin_hook(efi_net_request_hook hook,void*data);
extern void efi_net_test_set_dhcp4_sync_wait_hook(
	void(*hook)(efi_net_child *child)
);
extern void efi_net_test_set_dhcp4_packet_hook(
	void *(*alloc_hook)(size_t), void (*free_hook)(void *)
);

typedef struct efi_net_notify{
	efi_domain_event*event;
	uintn_t handle;
	bool active;
}efi_net_notify;

typedef struct efi_net_ip6_notify{
	list node;
	efi_domain_event*event;
	uintn_t handle;
}efi_net_ip6_notify;

typedef enum efi_ip6_config_copy_step{
	EFI_IP6_CONFIG_COPY_SIZE,
	EFI_IP6_CONFIG_COPY_DATA,
}efi_ip6_config_copy_step;
typedef void(*efi_ip6_config_copy_hook)(void*context,efi_ip6_config_copy_step step);
#ifdef CONFIG_SELFTEST
extern void efi_net_ip6_config_set_test_copy_hook(efi_ip6_config_copy_hook hook,void*context);
#endif

typedef struct efi_net_nic{
	list node;
	struct efi_net_state*state;
	net_device*dev;
	uint32_t ifindex;
	uint32_t incarnation;
	uint32_t owner;
	char name[NETDEV_NAME_LEN];
	unsigned refs;
	bool wireless;
	bool started;
	bool initialized;
	bool dying;
	uintn_t backing;
	uintn_t handle;
	uintn_t snp_interface;
	uintn_t adapter_interface;
	uintn_t config_interface;
	uintn_t ip6_config_interface;
	uintn_t vlan_interface;
	uintn_t path_interface;
	uintn_t wait_handle;
	efi_domain_event*wait_event;
	spinlock rx_lock;
	efi_net_rx_slot*rx_slots;
	unsigned rx_head;
	unsigned rx_tail;
	unsigned rx_count;
	uint32_t receive_filter;
	uintn_t recycled_buffer;
	bool recycled_valid;
	efi_simple_network_mode mode;
	uint8_t mac[6];
	uint8_t permanent_mac[6];
	list*children;
	uint32_t policy;
	uint32_t manual_address[IPV4_ADDRESS_MAX];
	uint32_t manual_netmask[IPV4_ADDRESS_MAX];
	size_t manual_count;
	efi_ip4_route_table gateway[IPV4_ROUTE_MAX];
	size_t gateway_count;
	efi_ipv4_address dns[EFI_NET_DNS_MAX];
	size_t dns_count;
	efi_net_notify notify[efi_ip4_config2_data_type_maximum];
	list*ip6_notify[efi_ip6_config_maximum];
	uint64_t ip6_signature[efi_ip6_config_maximum];
	bool ip6_signature_valid[efi_ip6_config_maximum];
	uint16_t vlan_id[EFI_NET_VLAN_MAX];
	uint8_t vlan_priority[EFI_NET_VLAN_MAX];
	bool vlan_owned[EFI_NET_VLAN_MAX];
	char vlan_name[EFI_NET_VLAN_MAX][NETDEV_NAME_LEN];
	size_t vlan_count;
#ifdef CONFIG_SELFTEST
	void(*test_route_resize)(struct efi_net_nic*nic);
	void(*test_route_fill)(struct efi_net_nic*nic,efi_ip4_route_table*out,size_t capacity);
#endif
}efi_net_nic;

typedef struct efi_net_state{
	efi_domain*domain;
	task*owner;
	uintn_t stubs;
	list*nics;
	list *mnp_orphans;
	size_t mnp_rx_count;
	mutex lock;
	spinlock nic_lock;
	net_packet_handler handler;
	bool handler_registered;
	bool quiescing;
	bool removed;
	spinlock worker_lock;
	spinlock teardown_guard_lock;
	wait_queue worker_wait;
	task*worker;
	bool worker_present;
	bool worker_stopping;
	bool worker_pending;
	unsigned ip6_notify_count;
	uintn_t*teardown_guards;
	size_t teardown_guard_count;
	size_t teardown_guard_limit;
	bool teardown_guard_overflow;
}efi_net_state;

extern void efi_net_nic_destroy(efi_domain*domain,efi_net_state*state,efi_net_nic*nic);
extern int efi_net_nic_create(
	efi_domain*domain,efi_net_state*state,const net_device_info*info,
	efi_net_nic**output
);
extern int efi_net_nic_update(efi_net_nic*nic,const net_device_info*info);
extern void efi_net_children_clear(efi_domain*domain,efi_net_nic*nic);
extern void efi_net_nic_put(efi_domain*domain,efi_net_state*state,efi_net_nic*nic);
extern void efi_net_children_abort(efi_domain*domain,efi_net_nic*nic,task*owner);
extern bool efi_net_capable(efi_net_state*state,uint32_t capability);
extern int efi_net_receive(
	net_device*dev,uint16_t protocol,const void*packet,size_t length,
	const net_packet_info*info,void*private
);
extern void efi_net_config_cleanup(efi_domain*domain,efi_net_nic*nic);
extern efi_status efi_net_snp(efi_domain*domain,efi_net_nic*nic,unsigned method,const uint64_t*args);
extern efi_status efi_net_adapter(efi_domain*domain,efi_net_nic*nic,unsigned method,const uint64_t*args);
extern efi_status efi_net_config(efi_domain*domain,efi_net_nic*nic,unsigned method,const uint64_t*args);
extern efi_status efi_net_ip6_config(efi_domain*domain,efi_net_nic*nic,unsigned method,const uint64_t*args);
extern void efi_net_ip6_config_refresh(efi_domain*domain,efi_net_nic*nic);
extern efi_status efi_net_ip4(efi_domain*domain,efi_net_child*child,unsigned method,const uint64_t*args);
extern efi_status efi_net_udp4(efi_domain*domain,efi_net_child*child,unsigned method,const uint64_t*args);
extern efi_status efi_net_dns4(efi_domain *domain, efi_net_child *child,
			       unsigned method, const uint64_t *args);
extern bool efi_net_dhcp4_dns(efi_net_nic *nic, efi_ipv4_address *server);
extern efi_status efi_net_mnp(efi_domain *domain, efi_net_child *child,
			      unsigned method, const uint64_t *args);
extern efi_status efi_net_dhcp4(efi_domain *domain, efi_net_child *child,
				unsigned method, const uint64_t *args);
extern void efi_net_dhcp4_abort(efi_domain *domain, efi_net_child *child);
extern efi_status efi_net_tcp4(efi_domain*domain,efi_net_child*child,unsigned method,const uint64_t*args);
extern efi_status efi_net_arp(efi_domain*domain,efi_net_child*child,unsigned method,const uint64_t*args);
extern efi_status efi_net_vlan(efi_domain*domain,efi_net_nic*nic,unsigned method,const uint64_t*args);
extern void efi_net_vlan_cleanup(efi_net_nic*nic);
extern bool efi_net_vlan_owned(efi_net_nic*nic,uint16_t vlan_id);
extern efi_status efi_net_create_child(efi_domain*domain,efi_net_nic*nic,efi_net_child_kind kind,uint64_t address);
extern efi_status efi_net_destroy_child(efi_domain*domain,efi_net_nic*nic,uint64_t handle);
extern efi_net_child*efi_net_child_get(efi_net_state*state,uintn_t address);
extern void efi_net_child_put(efi_domain*domain,efi_net_state*state,efi_net_child*child);
extern efi_status efi_net_protocol(efi_domain*domain,efi_net_child*child,unsigned method,const uint64_t*args);
extern int efi_net_worker_start(efi_net_state*state);
extern void efi_net_worker_stop(efi_net_state*state);
extern void efi_net_wake(efi_net_state*state);
extern uint32_t efi_net_process(efi_net_state *state);
extern void efi_net_child_pump(efi_net_child*child);
extern void efi_net_ip4_pump(efi_net_child*child);
extern void efi_net_udp4_pump(efi_net_child*child);
extern void efi_net_dns4_pump(efi_net_child *child);
extern void efi_net_mnp_pump(efi_net_child *child);
extern void efi_net_dhcp4_pump(efi_net_child *child);
extern void efi_net_tcp4_pump(efi_net_child*child);
extern void efi_net_arp_pump(efi_net_child*child);
extern efi_net_request*efi_net_request_head(efi_net_request_queue*queue);
extern bool efi_net_request_pending(efi_net_request_queue*queue);
extern void efi_net_request_complete(efi_domain*domain,efi_net_request*request,efi_status status);
extern efi_status efi_net_test_route_snapshot(
	efi_net_nic*nic,efi_ip4_route_table*out,size_t capacity
);
extern void efi_net_request_abort_all(efi_domain*domain,efi_net_request_queue*queue,efi_status status);
extern efi_status efi_net_request_begin(
	efi_domain*domain,efi_net_request_queue*queue,efi_net_request_kind kind,
	uintn_t token,uintn_t data,uintn_t buffer,size_t length,efi_net_request**created
);
extern void efi_net_request_publish(efi_net_request*request);
extern bool efi_net_request_retry(efi_net_request_queue*queue);
extern efi_status efi_net_rx_alloc(
	efi_domain*domain,efi_net_child*child,size_t size,
	uintn_t*pool,uintn_t*signal
);
extern size_t efi_net_mnp_delivered_count(efi_net_state*state);
extern efi_status efi_net_mnp_deliver(
	efi_domain*domain,efi_net_child*child,size_t size,uintn_t*pool,
	uintn_t*event
);
extern efi_status efi_net_test_ip4_rx_build(
	efi_domain*domain,efi_net_child*child,uintn_t token,const uint8_t*packet,size_t length
);
extern void efi_net_rx_recycle(efi_domain*domain,efi_net_child*child);
extern void efi_net_rx_discard(efi_domain*domain,efi_net_child*child,uintn_t pool);
extern void efi_net_rx_clear(efi_domain*domain,efi_net_child*child);
extern void efi_net_mnp_orphans_recycle(efi_domain *domain,
					  efi_net_state *state, bool force);
extern efi_status efi_net_tcp_add_child(
	efi_domain*domain,efi_net_nic*nic,struct file*file,task*owner,
	uint32_t remote_address,uint16_t remote_port,uintn_t*handle
);
extern efi_status efi_net_errno(int error);
extern int efi_net_ifindex_socket(socket*sock,uint32_t ifindex);
extern bool efi_net_mac_unicast(const uint8_t*mac);
extern size_t efi_net_route_list(
	efi_net_nic*nic,efi_ip4_route_table*out,size_t capacity
);
/* written is bounded by capacity; total includes uncopied routes. */
extern efi_status efi_net_route_snapshot(
	efi_net_nic*nic,efi_ip4_route_table*out,size_t capacity,size_t*written,size_t*total
);
extern efi_status efi_net_route_pool(efi_domain*domain,efi_net_nic*nic,uintn_t*pool,size_t*count);
extern efi_status efi_net_route_change(efi_net_child*child,const ipv4_route_info*route,bool remove);

static inline uintn_t efi_net_stub(efi_net_state*state,unsigned method){
	return state->stubs+(uintn_t)method*EFI_PROVIDER_STUB_SIZE;
}

#endif
