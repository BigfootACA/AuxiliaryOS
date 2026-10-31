/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef DHCPD_H
#define DHCPD_H

#include<arpa/inet.h>
#include<linux/filter.h>
#include<net/if.h>
#include<signal.h>
#include<sys/types.h>
#include"../shared/network.h"

struct dhcpd;

#define DHCPD_BUS_PATH "/system/network/Dhcp"
#define DHCPD_CONTROL DHCPD_BUS_PATH "/Control"
#define DHCPD_EVENTS DHCPD_BUS_PATH "/Events"
#define DHCPD_PARENT_CHILD "/system/network/Children/dhcpd"
#define DHCPD_MAX_CLIENTS 128U
#define DHCPD_MAX_OPTIONS 64U
#define DHCPD_PACKET_MAX 4096U
#define DHCPD_LEASE_INFINITE 0xffffffffU
#define DHCPD_LEASE_MAX_MS ((uint64_t)UINT32_MAX*1000U)
#define DHCPD_MIN_LEASE_MS 10000U

extern const struct sock_filter dhcp_reply_filter[];
extern int dhcpd_drop_privileges(void);
extern int dhcpd_store_prepare(void);
extern const unsigned dhcp_reply_filter_len;

enum dhcp_message{
	DHCP_DISCOVER=1,
	DHCP_OFFER=2,
	DHCP_REQUEST=3,
	DHCP_DECLINE=4,
	DHCP_ACK=5,
	DHCP_NAK=6,
	DHCP_RELEASE=7,
	DHCP_INFORM=8,
};

typedef struct dhcp_option{
	uint8_t code;
	const uint8_t*data;
	size_t length;
}dhcp_option;

typedef ssize_t(*dhcp_receive_func)(void*private,void*buffer,size_t length);

typedef struct dhcp_packet{
	uint8_t op,htype,hlen;
	uint32_t xid;
	uint16_t flags;
	uint32_t ciaddr,yiaddr,siaddr,giaddr;
	uint8_t chaddr[16];
	char sname[64],file[128];
	dhcp_option options[DHCPD_MAX_OPTIONS];
	size_t count;
}dhcp_packet;

typedef struct dhcp_lease{
	uint32_t id;
	char address[INET_ADDRSTRLEN];
	uint32_t address_raw;
	uint32_t server_raw;
	unsigned prefix;
	char broadcast[INET_ADDRSTRLEN];
	char server[INET_ADDRSTRLEN];
	char routers[8][INET_ADDRSTRLEN];
	size_t nrouters;
	char dns[8][INET_ADDRSTRLEN];
	size_t ndns;
	char domain[256];
	char search[6][256];
	size_t nsearch;
	char ntp[8][INET_ADDRSTRLEN];
	size_t nntp;
	char routes[32][64];
	char gateways[32][INET_ADDRSTRLEN];
	size_t nroutes;
	unsigned mtu;
	uint64_t acquired_ms;
	uint64_t renew_ms;
	uint64_t rebind_ms;
	uint64_t expire_ms;
	bool infinite;
}dhcp_lease;

typedef struct dhcp_client{
	struct dhcpd*owner;
	char link[NETD_ID_MAX];
	unsigned ifindex;
	unsigned incarnation;
	uint8_t hardware[16];
	size_t hardware_len;
	unsigned mtu;
	unsigned timeout_ms;
	uint64_t config_generation;
	char state[24];
	char last_error[128];
	uint32_t xid;
	uint32_t selected_server;
	uint32_t offered;
	uint32_t requested;
	uint64_t deadline;
	unsigned attempts;
	unsigned renew_attempts;
	int socket;
	int state_prop;
	int events;
	dhcp_lease lease;
	dhcp_lease previous;
	bool lease_valid;
	bool had_lease;
	bool started;
	bool probing;
	unsigned probe_count;
	uint64_t probe_deadline;
	uint64_t apply_deadline;
	uint32_t apply_lease_id;
	char apply_event[16];
	int arp_socket;
	bool worker,worker_running,worker_stop;
	struct coro_fd*packet;
}dhcp_client;

typedef struct dhcpd{
	int bus;
	volatile sig_atomic_t stop;
	char epoch[NETD_EPOCH_MAX];
	uint64_t child_generation;
	uint64_t config_generation;
	uint64_t heartbeat_deadline;
	pid_t controller_tgid;
	uint64_t controller_bus;
	bool ready_pending;
	uint32_t next_lease_id;
	struct coro_scope*workers;
	dhcp_client clients[DHCPD_MAX_CLIENTS];
	size_t nclients;
	int control_shutdown;
	int control_configure;
	int control_start;
	int control_stop;
	int control_renew;
	int control_apply;
	int control_snapshot;
	int events;
	int control_events;
	int parent_sub;
}dhcpd;

extern int dhcp_packet_build_request(dhcp_client*c,uint32_t type,
	uint32_t requested,uint32_t server,uint8_t*buffer,size_t capacity,
	size_t*length);
extern int dhcp_packet_parse(const uint8_t*data,size_t length,
	dhcp_client*c,dhcp_packet*packet);
extern const dhcp_option*dhcp_option_find(const dhcp_packet*packet,
	uint8_t code);
extern int dhcp_packet_message_type(const dhcp_packet*packet,uint8_t*type);
extern int dhcp_packet_server_id(const dhcp_packet*packet,uint32_t*server);
extern int dhcp_packet_lease_prefix(const dhcp_packet*packet,
	const dhcp_client*client,unsigned*prefix);
extern bool dhcp_address_unicast(uint32_t address);
extern bool dhcp_address_usable(uint32_t address,unsigned prefix);
extern int dhcp_options_apply(dhcpd*d,dhcp_client*c,const dhcp_packet*packet,
	dhcp_lease*lease);
extern int dhcp_options_apply_at(dhcpd*d,dhcp_client*c,
	const dhcp_packet*packet,dhcp_lease*lease,uint64_t now);
extern int dhcp_options_write_json(const dhcp_lease*lease,cJSON*lease_json);
extern int dhcp_client_worker_start(dhcpd*d,dhcp_client*c);
extern int dhcp_client_worker_stop(dhcpd*d,dhcp_client*c,bool release);
extern int dhcp_client_worker_kick(dhcp_client*c);
extern int dhcp_client_workers_close(dhcpd*d);
extern int dhcp_client_start(dhcpd*d,dhcp_client*c);
extern int dhcp_client_stop(dhcpd*d,dhcp_client*c,bool release);
extern int dhcp_client_release(dhcpd*d,dhcp_client*c);
extern int dhcp_client_renew(dhcp_client*c);
extern int dhcp_client_poll(dhcpd*d,dhcp_client*c,uint64_t now);
extern void dhcp_client_apply(dhcpd*d,dhcp_client*c,bool accepted,
	const char*error);
extern uint64_t dhcp_client_next_deadline(const dhcp_client*c);
extern int dhcp_client_receive(dhcpd*d,dhcp_client*c);
extern int dhcp_client_receive_burst(dhcpd*d,dhcp_client*c,
	dhcp_receive_func receive,void*private);
extern void dhcp_client_handle(dhcpd*d,dhcp_client*c,const dhcp_packet*packet,
	uint8_t type);
extern void dhcp_client_publish(dhcpd*d,dhcp_client*c,const char*kind);
extern int dhcp_lease_load(dhcp_client*c);
extern int dhcp_lease_restore(dhcp_client*c,const char*buffer,size_t length,
	uint64_t wall_ms,uint64_t now_ms);
extern int dhcp_lease_save(const dhcp_client*c);
extern int dhcp_lease_clear(const dhcp_client*c);
extern int dhcp_arp_open(dhcp_client*c);
extern int dhcp_arp_probe(dhcp_client*c,uint32_t address);
extern int dhcp_arp_check(dhcp_client*c,uint32_t address,bool*conflict);
extern void dhcp_arp_close(dhcp_client*c);
extern int dhcpd_main(int argc,char**argv);

#endif
