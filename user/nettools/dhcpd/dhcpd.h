/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef DHCPD_H
#define DHCPD_H

#include<arpa/inet.h>
#include<linux/filter.h>
#include<net/if.h>
#include<poll.h>
#include<signal.h>
#include<sys/types.h>
#include"../shared/network.h"

struct dhcpd;

#define DHCPD_BUS_PATH "/system/network/Dhcp"
#define DHCPD_CONTROL DHCPD_BUS_PATH "/Control"
#define DHCPD_EVENTS DHCPD_BUS_PATH "/Events"
#define DHCPD_MAX_CLIENTS 128U
#define DHCPD_MAX_OPTIONS 64U
#define DHCPD_PACKET_MAX 4096U
#define DHCPD_LEASE_INFINITE 0xffffffffU
#define DHCPD_LEASE_MAX_MS ((uint64_t)UINT32_MAX*1000U)
#define DHCPD_MIN_LEASE_MS 10000U

extern const struct sock_filter dhcp_reply_filter[];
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
	/* The controller's name for this client, echoed in its events. */
	uint64_t client_generation;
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


typedef struct dhcpd dhcpd;

#define DHCPD_MAX_SERVERS 8U
#define DHCPD_MAX_POOL 256U
#define DHCPD_MAX_RESERVATIONS 64U
#define DHCPD_MAX_PROBES 16U
#define DHCPD_OFFER_MS 30000U
#define DHCPD_DECLINE_MS 600000U
#define DHCPD_SERVER_STORE "/var/lib/netd/dhcp/servers.json"

typedef enum dhcp_lease_state{
	DHCP_ADDRESS_FREE=0,
	DHCP_ADDRESS_PROBING,
	DHCP_ADDRESS_OFFERED,
	DHCP_ADDRESS_BOUND,
	DHCP_ADDRESS_DECLINED,
}dhcp_lease_state;

typedef struct dhcp_reservation{
	uint32_t address;
	uint8_t hardware[16];
	size_t hardware_len;
	uint8_t client_id[255];
	size_t client_id_len;
	char hostname[64];
}dhcp_reservation;

typedef struct dhcp_server_config{
	char id[NETD_ID_MAX];
	char link[NETD_ID_MAX];
	unsigned ifindex;
	unsigned incarnation;
	uint32_t address;
	unsigned prefix;
	uint32_t broadcast;
	uint32_t pool_start;
	uint32_t pool_end;
	uint32_t lease_seconds;
	bool authoritative;
	bool dns_listen;
	bool has_router;
	uint32_t router;
	uint32_t dns[8];
	size_t ndns;
	char domain[256];
	uint32_t ntp[8];
	size_t nntp;
	unsigned mtu;
	dhcp_reservation reservations[DHCPD_MAX_RESERVATIONS];
	size_t nreservations;
}dhcp_server_config;

typedef struct dhcp_server_lease{
	uint32_t address;
	dhcp_lease_state state;
	uint8_t hardware[16];
	size_t hardware_len;
	uint8_t client_id[255];
	size_t client_id_len;
	char hostname[64];
	uint64_t acquired_ms;
	uint64_t expire_ms;
	uint64_t offered_ms;
	bool durable;
}dhcp_server_lease;

typedef struct dhcp_pending_offer{
	bool used;
	unsigned probes;
	uint64_t next_probe;
	uint32_t xid;
	uint32_t requested;
	uint16_t flags;
	uint8_t hardware[16];
	size_t hardware_len;
	uint8_t client_id[255];
	size_t client_id_len;
	char hostname[64];
	unsigned lease;
}dhcp_pending_offer;

typedef struct dhcp_server{
	dhcp_server_config config;
	dhcp_server_lease leases[DHCPD_MAX_POOL];
	size_t nleases;
	dhcp_pending_offer pending[DHCPD_MAX_PROBES];
	size_t npending;
	int socket;
	int arp_socket;
	int state_prop;
	int events;
	int leases_method;
	uint64_t window_ms;
	unsigned window_allocations;
	struct{
		uint8_t hardware[6];
		uint64_t window_ms;
		unsigned allocations;
		bool used;
	}rates[64];
	bool running;
	bool configured;
	char last_error[128];
}dhcp_server;

extern int dhcp_server_configure(dhcpd*d,const ipcbus_view value,
	dhcp_server*server);
extern int dhcp_server_start(dhcpd*d,dhcp_server*server);
extern void dhcp_server_stop(dhcpd*d,dhcp_server*server,bool withdraw);
extern int dhcp_server_poll(dhcpd*d,dhcp_server*server,uint64_t now);
extern uint64_t dhcp_server_next_deadline(const dhcp_server*server);
extern int dhcp_server_receive(dhcpd*d,dhcp_server*server);
extern int dhcp_server_handle(dhcpd*d,dhcp_server*server,const uint8_t*data,
	size_t length,uint32_t source,uint32_t destination,uint64_t now);
extern int dhcp_server_fd(const dhcp_server*server);
extern int dhcp_server_probe_address(dhcp_server*server,uint32_t address);
extern int dhcp_server_lease_apply(dhcp_server*server,const uint8_t*hardware,
	size_t hardware_len,const uint8_t*client_id,size_t client_id_len,
	uint32_t address,uint32_t duration_ms,uint64_t now,const char*hostname);
extern dhcp_server_lease*dhcp_server_lease_find(dhcp_server*server,
	uint32_t address);
extern int dhcp_server_store_prepare(void);
extern int dhcp_server_store_set_path(const char*path);
extern int dhcp_server_store_save(dhcpd*d);
extern void dhcp_server_store_mark(dhcpd*d,uint64_t now);
extern int dhcp_server_store_flush(dhcpd*d,uint64_t now);
extern int dhcp_server_store_load(dhcpd*d);
extern void dhcp_server_publish(dhcpd*d,dhcp_server*server,const char*kind);
extern int dhcp_server_snapshot_leases(dhcp_server*server,ipcbus_call*call);
extern int dhcp_server_method_leases(int bus,ipcbus_call*call,
	const ipcbus_message*msg,void*data);
extern int dhcp_server_packet_parse(const uint8_t*data,size_t length,
	dhcp_packet*packet,uint32_t*source,uint32_t*destination);
extern int dhcp_server_packet_build(uint8_t*out,size_t capacity,size_t*length,
	const dhcp_server*server,const dhcp_packet*request,uint32_t yiaddr,
	uint32_t source,uint32_t destination,uint8_t type,uint32_t lease_seconds);
extern bool dhcp_server_owns(dhcp_server*server,uint32_t address);

typedef struct dhcpd{
	int bus;
	volatile sig_atomic_t stop;
	uint64_t config_generation;
	uint32_t next_lease_id;
	struct coro_scope*workers;
	dhcp_client clients[DHCPD_MAX_CLIENTS];
	size_t nclients;
	dhcp_server servers[DHCPD_MAX_SERVERS];
	size_t nservers;
	int control_shutdown;
	int control_configure;
	int control_start;
	int control_stop;
	int control_renew;
	int control_apply;
	int control_snapshot;
	int events;
	int control_events;
	int control_ping;
	bool store_dirty;
	uint64_t store_due_ms;
	int signal_fd;
	int timer_fd;
}dhcpd;

typedef struct dhcpd_watch{
	/* The bus, the signals and the timer come before the sockets. */
	struct pollfd fds[3+DHCPD_MAX_CLIENTS+DHCPD_MAX_SERVERS];
	size_t server_fd[DHCPD_MAX_SERVERS];
}dhcpd_watch;

extern int dhcpd_wait_open(dhcpd*d);
extern void dhcpd_wait_close(dhcpd*d);
extern int dhcpd_turn(dhcpd*d,dhcpd_watch*watch);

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
