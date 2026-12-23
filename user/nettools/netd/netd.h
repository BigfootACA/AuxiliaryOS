/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef NETD_H
#define NETD_H

#include<signal.h>
#include<arpa/inet.h>
#include<net/if.h>
#include<sys/types.h>
#include"../shared/network.h"

typedef struct netd netd;
typedef struct netd_connection netd_connection;

typedef struct netd_kernel{
	unsigned ifindex;
	unsigned incarnation;
}netd_kernel;

#define NETD_MAX_OWNERS 32U
#define NETD_MAX_CONNECTION_REFS 8U
#define NETD_MAX_WIFI 32U
#define NETD_WIFI_SECURITY_MAX 5U
#define NETD_WIFI_SSID_MAX 32U
#define NETD_WIFI_CREDENTIAL_MAX 255U
#define NETD_SECRET_PATH "/var/lib/netd/secrets"
#define NETD_WIFI_SECRET_PATH NETD_SECRET_PATH "/wifi"
#define NETD_SECRET_KEY_PATH "/var/lib/netd/secret.key"
#define NETD_WIFI_SECRET_MAX 2048U
#define NETD_MAX_EPHEMERAL_SECRETS 16U
#define NETD_DNS_SOCKET_MAX 8U
#define NETD_VALIDATE_HOST_MAX 253U
#define NETD_VALIDATE_PATH_MAX 128U
#define NETD_VALIDATE_PORTAL_MAX 256U
#define NETD_VALIDATE_HEADER_MAX 2048U
#define NETD_VALIDATE_PACKET_MAX 512U
#define NETD_VALIDATE_STATE_MAX 24U
#define NETD_PROPERTY_CACHE_MAX 256U

typedef struct netd_property_cache{
	int handle;
	uint64_t hash;
	bool valid;
}netd_property_cache;

typedef struct netd_probe_url{
	char host[NETD_VALIDATE_HOST_MAX+1];
	char path[NETD_VALIDATE_PATH_MAX+1];
	uint16_t port;
	bool numeric;
}netd_probe_url;

typedef struct netd_probe_http{
	unsigned status;
	char location[NETD_VALIDATE_PORTAL_MAX+1];
	bool has_location;
}netd_probe_http;

typedef struct netd_validator{
	int fd;
	bool fd_valid;
	bool active;
#ifdef CONFIG_SELFTEST
	bool fail_dns_socket;
#endif
	unsigned conn;
	uint64_t generation;
	unsigned resolver;
	unsigned resolver_count;
	int step;
	uint64_t deadline;
	uint64_t finish_ms;
	netd_probe_url url;
	uint32_t address;
	uint32_t address6[4];
	unsigned portal_type;
	char portal_location[NETD_VALIDATE_PORTAL_MAX+1];
	bool dns_ok;
	uint16_t dns_id;
	unsigned char tx[NETD_VALIDATE_PACKET_MAX];
	size_t tx_len,tx_done;
	unsigned char rx[(NETD_VALIDATE_HEADER_MAX>NETD_VALIDATE_PACKET_MAX?
		NETD_VALIDATE_HEADER_MAX:NETD_VALIDATE_PACKET_MAX)+1];
	size_t rx_len;
}netd_validator;

typedef struct netd_dns_socket{
	bool used;
	char address[INET6_ADDRSTRLEN];
	uint16_t port;
	int udp;
	int tcp;
}netd_dns_socket;

typedef struct netd_ephemeral_secret{
	bool used;
	char profile[NETD_ID_MAX];
	char type[16];
	uint8_t value[NETD_WIFI_CREDENTIAL_MAX];
	size_t length;
}netd_ephemeral_secret;

typedef struct netd_wifi{
	netd*netd;
	char id[NETD_ID_MAX];
	char link[NETD_ID_MAX];
	char path[NETD_PATH_MAX];
	char phy[NETD_PATH_MAX];
	char ifname[IFNAMSIZ];
	char security[NETD_WIFI_SECURITY_MAX][16];
	size_t nsecurity;
	char state[24];
	char authentication[24];
	char last_error[128];
	uint8_t ssid[NETD_WIFI_SSID_MAX];
	size_t ssid_len;
	uint8_t bssid[6];
	size_t bssid_len;
	char scan_operation[NETD_PATH_MAX];
	int64_t frequency;
	int64_t signal_mbm;
	int64_t scan_cookie;
	int64_t scan_generation;
	int64_t sequence;
	bool present;
	bool authorized;
	bool scanning;
	bool blocked_soft;
	bool blocked_hard;
	uint64_t state_hash;
	bool state_hash_valid;
	int info_prop,state_prop,events,state_watch;
	int scan,scan_results,join,connect,disconnect,forget,set_credential,set_blocked;
}netd_wifi;

typedef struct netd_owner{
	bool used;
	uint64_t bus;
	pid_t tgid;
	int pidfd;
}netd_owner;

typedef struct netd_connection_ref{
	bool used;
	unsigned owner;
	unsigned count;
}netd_connection_ref;

typedef struct netd_link{
	netd*netd;
	char id[NETD_ID_MAX];
	char name[IFNAMSIZ];
	char kind[24];
	netd_kernel kernel;
	uint8_t hardware[32];
	size_t hardware_len;
	bool present;
	bool snapshot_was_present;
	bool state_changed;
	bool managed;
	bool inhibited;
	bool admin_up;
	bool carrier;
	bool usb;
	unsigned mtu;
	uint64_t rx_bytes;
	uint64_t tx_bytes;
	cJSON*addresses;
	cJSON*routes;
	cJSON*neighbours;
	cJSON*ra_dns;
	char connection[NETD_ID_MAX];
	int info_prop,state_prop,events;
	int set_link,neighbours_call,set_neighbour,delete_neighbour;
}netd_link;

typedef struct netd_profile{
	char id[NETD_ID_MAX];
	char name[NETD_NAME_MAX];
	char type[16];
	bool autoconnect;
	int priority;
	unsigned owner;
	bool ephemeral;
	cJSON*value;
	int summary_prop,events;
}netd_profile;

struct netd_connection{
	netd*netd;
	char id[NETD_ID_MAX];
	char profile[NETD_ID_MAX];
	char link[NETD_ID_MAX];
	uint64_t generation;
	char state[24];
	char stage[24];
	char reason[64];
	bool default4;
	bool default6;
	bool eligible4;
	bool eligible6;
	bool autoconnect;
	bool configured;
	bool kernel_applied;
	bool link_configured;
	bool ipv6_configured;
	bool ra_default;
	unsigned route_metric;
	unsigned route_priority;
	uint64_t ipv6_network_hash;
	uint64_t applied_network_hash;
	bool dhcp_started;
	/* Names the DHCP client of the last StartClient; its events echo it. */
	uint64_t dhcp_generation;
	bool renew_pending;
	bool wifi_started;
	uint64_t wifi_retry_ms;
	unsigned wifi_attempts;
	unsigned references;
	netd_connection_ref refs[NETD_MAX_CONNECTION_REFS];
	uint64_t started_ms;
	char last_error[128];
	char operation[NETD_PATH_MAX];
	int operation_prop;
	cJSON*lease;
	uint64_t lease_expire_ms;
	uint64_t lease_acquired_ms;
	uint32_t lease_applied_id;
	uint64_t lease_applied_hash;
	int lease_mtu;
	unsigned saved_mtu;
	int state_prop,events;
	char validation[NETD_VALIDATE_STATE_MAX];
	char portal_url[NETD_VALIDATE_PORTAL_MAX+1];
	uint64_t validate_network_hash;
	uint64_t validate_due_ms;
	uint64_t validated_ms;
};

extern uint64_t netd_json_hash(const cJSON*value);
extern int netd_set_property(netd*n,int handle,const cJSON*value);

typedef struct netd_service{
	bool available;
	bool ready;
	bool configured;
	pid_t pid;
	uint64_t config_generation;
	uint64_t config_hash;
	bool ping_pending;
	uint64_t ping_due_ms;
	char last_error[128];
}netd_service;

struct netd{
	int bus;
	int epoll;
	int signal_fd;
	int timer_fd;
	int startup_fd;
	volatile sig_atomic_t stop;
	char epoch[NETD_EPOCH_MAX];
	uint64_t generation;
	uint64_t config_revision;
	cJSON*config;
	cJSON*operations;
	bool config_valid;
	bool ready;
	bool degraded;
	bool online4;
	bool online6;
	bool dns_ready;
	bool dns_backed_up;
	bool dns_written;
	char dns_text[4096];
	char last_error[128];
	netd_kernel owner_saved;
	netd_kernel owner;
	char owner_id[NETD_ID_MAX];
	char secret_root[NETD_PATH_MAX];
	char secret_key[NETD_PATH_MAX];
	netd_link links[NETD_MAX_LINKS];
	size_t nlinks;
	netd_profile profiles[NETD_MAX_PROFILES];
	size_t nprofiles;
	netd_connection connections[NETD_MAX_CONNECTIONS];
	size_t nconnections;
	netd_owner owners[NETD_MAX_OWNERS];
	unsigned next_connection;
	unsigned next_operation;
	uint64_t last_dhcp_generation;
	netd_service dhcpd;
	uint64_t tether_dhcp_revision;
	int64_t tether_retry_ms;
	int tether_error;
	char tether_id[NETD_ID_MAX];
	netd_service dnsd;
	netd_service modemd;
	int modemd_watch;
	unsigned modem_generation;
	bool modem_ping_again;
	netd_dns_socket dns_sockets[NETD_DNS_SOCKET_MAX];
	netd_wifi wifi[NETD_MAX_WIFI];
	size_t nwifi;
	netd_ephemeral_secret secrets[NETD_MAX_EPHEMERAL_SECRETS];
	netd_validator validator;
	unsigned validate_next;
	uint64_t validate_not_before;
	int root_events,dhcp_events,dhcp_sub,kernel_sub;
	int version_prop,epoch_prop,generation_prop,state_prop,cap_prop;
	int links_items,links_events,profiles_items,profiles_events;
	int connections_items,connections_events,operations_items;
	int modems_items,modems_events;
	int dhcp_state,wifi_items,wifi_events;
	netd_property_cache property_cache[NETD_PROPERTY_CACHE_MAX];
	uint64_t wifi_items_hash;
	bool wifi_items_hash_valid;
	uint64_t resnapshot_deadline;
	uint64_t resnapshot_backoff_ms;
};

extern void netd_generation(netd*n);
extern void netd_event(netd*n,const char*kind,const char*path,
	const char*operation,const char*error);
extern int netd_publish_state(netd*n);
extern int netd_publish_links(netd*n);
extern int netd_publish_profiles(netd*n);
extern int netd_publish_connections(netd*n);
extern int netd_publish_network(netd*n);
extern cJSON*netd_root_state_json(netd*n);
extern cJSON*netd_link_state_json(netd*n,netd_link*link);
extern cJSON*netd_connection_state_json(netd*n,netd_connection*connection);
extern cJSON*netd_profile_summary_json(netd*n,netd_profile*profile);
extern netd_link*netd_link_find(netd*n,const char*id);
extern netd_link*netd_link_resolve(netd*n,const char*id_or_name);
extern netd_link*netd_link_find_kernel(netd*n,unsigned ifindex,
	unsigned incarnation);
extern netd_connection*netd_connection_find(netd*n,const char*id);
extern netd_connection*netd_connection_by_link(netd*n,const char*link);
extern netd_profile*netd_profile_find(netd*n,const char*id);
extern cJSON*netd_profile_for_link(netd*n,netd_link*link);
extern int netd_link_create_objects(netd*n,netd_link*link);
extern int netd_link_set_kind(netd*n,netd_link*link,const char*kind);
#ifdef CONFIG_SELFTEST
extern void netd_link_test_fail_state_writes(bool fail);
extern void netd_link_test_fail_state_create(bool fail);
extern int netd_link_test_publish_state(netd*n,netd_link*link);
extern int netd_link_test_parse(netd*n,ipcbus_view value);
#endif
extern int netd_profile_create_objects(netd*n,netd_profile*profile);
extern int netd_connection_create_objects(netd*n,netd_connection*connection);
extern int netd_snapshot(netd*n);
extern int netd_subscribe_kernel(netd*n,const char*path);
extern int netd_reconcile(netd*n);
extern int netd_link_refresh_carrier(netd*n,netd_link*link);
extern int netd_dhcp_link_down(netd*n,netd_connection*connection);
extern int netd_apply_connection(netd*n,netd_connection*connection,bool carrier_checked);
extern int netd_manual_connection(netd*n,netd_link*link,cJSON*network,
	char*operation,size_t size);
extern int netd_withdraw_connection(netd*n,netd_connection*connection);
extern int netd_start_connection(netd*n,netd_profile*profile,netd_link*link,
	bool automatic,char*operation,size_t size);
extern int netd_stop_connection(netd*n,netd_connection*connection,bool inhibit,
	char*operation,size_t size);
extern bool netd_network_covers(const cJSON*existing,const cJSON*requested);
extern bool netd_route_is_default(const char*destination);
extern bool netd_route_covers_default(const char*destination);
extern int netd_write_routes(ipcbus_writer*w,const cJSON*routes,
	bool never_default,int metric,unsigned priority,uint64_t valid);
extern bool netd_dhcp_use_routes(const cJSON*network);
extern bool netd_dhcp_use_mtu(const cJSON*network);
extern unsigned netd_mtu_restore(const cJSON*network,unsigned saved);
extern unsigned netd_lease_mtu_target(const cJSON*network,const cJSON*lease,
	int lease_mtu,unsigned saved_mtu,unsigned link_mtu,
	int*next_lease_mtu,unsigned*next_saved_mtu);
extern int netd_apply_lease_mtu(netd*n,netd_connection*connection,
	netd_link*link,const cJSON*network);
extern int netd_mtu_state_load(const char*link,int*lease_mtu,
	unsigned*saved_mtu);
extern int netd_mtu_state_save(const char*link,int lease_mtu,
	unsigned saved_mtu);
extern int netd_mtu_state_clear(const char*link);
extern void netd_mtu_state_set_path(const char*path);
extern int netd_operation(netd*n,const char*connection,const char*state,
	char*path,size_t size);
extern int netd_operation_action(netd*n,const char*action,const char*target,
	const char*state,char*path,size_t size);
extern int netd_operation_action_result(netd*n,const char*action,
	const char*target,const char*state,const cJSON*result,char*path,
	size_t size);
extern int netd_operation_finish(netd*n,netd_connection*connection,
	const char*state,const char*error);
extern void netd_profiles_reload(netd*n);

extern int netd_config_load(netd*n);
extern int netd_config_default(cJSON**out);
extern int netd_config_validate(netd*n,cJSON*value,char*error,size_t size);
extern int netd_config_commit(netd*n,cJSON*value,bool persist,char*error,
	size_t size);
extern int netd_profile_add(netd*n,const cJSON*value,bool persist,int expected,
	cJSON**result,char*error,size_t size);
extern int netd_profile_update(netd*n,const char*id,const cJSON*value,
	int expected,bool apply,char*error,size_t size);
extern int netd_profile_delete(netd*n,const char*id,int expected,
	bool disconnect,bool persist,char*error,size_t size);
extern int netd_profile_own(netd*n,const char*id,unsigned owner);
extern int netd_owner_get(netd*n,uint64_t bus,pid_t tgid,unsigned*owner);
extern bool netd_owner_find(netd*n,uint64_t bus,pid_t tgid,unsigned*owner);
extern int netd_connection_ref_add(netd*n,netd_connection*c,unsigned owner);
extern unsigned netd_connection_ref_release(netd*n,netd_connection*c,
	unsigned owner);
extern unsigned netd_connection_ref_release_owner(netd*n,netd_connection*c,
	unsigned owner);
extern void netd_connection_ref_clear(netd*n,netd_connection*c);
extern void netd_owner_gone(netd*n,unsigned owner);
extern void netd_owner_reap(netd*n);
extern int netd_policy_set(netd*n,const cJSON*value,int expected,char*error,
	size_t size);
extern int netd_dns_build(netd*n,char*text,size_t capacity,size_t*length);
extern int netd_dns_write(netd*n);
extern void netd_dns_restore(netd*n);
extern int netd_route_policy(netd*n);
extern unsigned netd_profile_metric(netd*n,netd_profile*p,netd_link*link);
extern cJSON*netd_connection_dns(netd*n,netd_connection*connection);

extern int netd_dhcp_configure(netd*n);
extern int netd_dns_configure(netd*n);
extern void netd_dns_add_lease_json(cJSON*local,const cJSON*leases,
	const char*domain,const char*link,uint64_t now);
extern cJSON*netd_dns_bus_json(const void*data,size_t size);
extern void netd_dns_sockets_close(netd*n);
extern int netd_dns_set(netd*n,const cJSON*value,int expected,char*error,
	size_t size);
extern int netd_dns_flush(netd*n,const char*name,const char*link,
	cJSON**out);
extern int netd_dhcp_start_client(netd*n,netd_connection*connection);
extern int netd_dhcp_stop_client(netd*n,netd_connection*connection,bool release);
extern int netd_dhcp_renew_client(netd*n,netd_connection*connection);
extern int netd_connection_renew(netd*n,netd_connection*connection,
	char*operation,size_t size);
extern int netd_dhcp_handle_event(netd*n,int bus,ipcbus_view event);
extern int netd_subscribe_dhcp(netd*n);
extern int netd_dhcp_server_write(netd*n,ipcbus_writer*w);
extern void netd_tether_reconcile(netd*n);
extern bool netd_dhcp_server_self_uplink(netd*n,const cJSON*server);
extern cJSON*netd_dhcp_servers_json(netd*n);
extern int netd_dhcp_configure_server(netd*n,const cJSON*value,int expected,
	char*error,size_t size);
extern int netd_dhcp_disable_server(netd*n,const char*id,int expected,
	char*error,size_t size);
extern bool netd_connection_dhcp(netd*n,netd_connection*connection);
extern bool netd_lease_valid(const cJSON*lease);
extern int netd_service_poll(netd*n);
extern int netd_service_refresh(netd*n);
extern int netd_service_watch_modem(netd*n);
extern void netd_service_ping_update(netd*n,netd_service*service,
	const char*name,int error,pid_t pid);
#ifdef CONFIG_SELFTEST
extern int netd_test_service_ping(netd*n,const ipcbus_message*msg);
#endif
extern int netd_wifi_init(netd*n);
extern int netd_wifi_poll(netd*n);
extern netd_wifi*netd_wifi_find(netd*n,const char*id);
extern netd_wifi*netd_wifi_by_link(netd*n,const char*link);
extern int netd_wifi_connect(netd*n,netd_wifi*wifi,const char*profile);
extern int netd_wifi_disconnect(netd*n,netd_wifi*wifi);
extern int64_t netd_wifi_profile_signal(netd*n,netd_wifi*wifi,
	const cJSON*profile);
extern bool netd_wifi_authorized(netd*n,netd_wifi*wifi);
extern int netd_wifi_blocked(netd*n,netd_wifi*wifi);
extern int netd_wifi_join(netd*n,netd_wifi*w,ipcbus_call*call,const ipcbus_message*msg);
extern int netd_wifi_method(netd*n,netd_wifi*wifi,const char*name,
	ipcbus_call*call,const ipcbus_message*msg);
extern cJSON*netd_wifi_state_json(netd*n,netd_wifi*wifi);
/* The security a profile names, as the kernel connect request takes it. */
extern const char*netd_wifi_kernel_security(const char*security);
extern int netd_secret_save(netd*n,const char*profile,const char*type,
	const void*data,size_t length,bool persist);
extern int netd_secret_load(netd*n,const char*profile,char*type,size_t size,
	void*data,size_t capacity,size_t*length);
extern int netd_secret_remove(netd*n,const char*profile);
extern bool netd_secret_exists(netd*n,const char*profile);
extern int netd_prepare_state(void);
extern void netd_secret_set_path(netd*n,const char*path);
extern void netd_secret_set_key_path(netd*n,const char*path);

extern int netd_probe_parse_url(const char*text,netd_probe_url*url);
extern int netd_probe_parse_http(const void*data,size_t size,
	netd_probe_http*out);
extern int netd_probe_dns_build(const char*host,uint16_t id,void*buffer,
	size_t capacity,size_t*length);
extern int netd_probe_dns_parse(const void*data,size_t size,uint16_t id,
	const char*host,unsigned query_type,uint32_t*address4,uint32_t*address6);
extern bool netd_probe_redirect_resolved(const char*location,uint32_t address4,
	const uint32_t address6[4]);
extern bool netd_probe_redirect_allowed(const char*location);
extern void netd_validate_init(netd*n);
extern void netd_validate_stop(netd*n);
extern void netd_validate_tick(netd*n);
extern void netd_validate_dispatch(netd*n);
extern void netd_validate_wake(netd*n,int fd,short revents);
extern int netd_validate_poll_fd(netd*n,short*events);
extern int netd_validate_poll_timeout(netd*n,int maximum);
extern void netd_validate_connection_reset(netd*n,netd_connection*c);
extern void netd_validate_network_changed(netd*n,netd_connection*c);
extern void netd_validate_config_reset(netd*n);
#ifdef CONFIG_SELFTEST
extern void netd_validate_test_fail_dns_socket(netd*n,bool fail);
#endif

extern int netd_bus_init(netd*n);
extern int netd_call_reply(ipcbus_call*call,const cJSON*value);
extern int netd_call_view(ipcbus_call*call,ipcbus_view value);
extern int netd_call_error(ipcbus_call*call,int error,const char*message);
extern bool netd_admin(const ipcbus_message*msg);
extern bool netd_process_viewer(const ipcbus_message*msg);
extern int netd_method_StartVpn(int bus,ipcbus_call*call,const ipcbus_message*msg,void*data);
extern int netd_method_StopVpn(int bus,ipcbus_call*call,const ipcbus_message*msg,void*data);
extern int netd_method_VpnStatus(int bus,ipcbus_call*call,const ipcbus_message*msg,void*data);
extern int netd_method_snapshot(int bus,ipcbus_call*call,
	const ipcbus_message*msg,void*data);
extern int netd_link_method(netd*n,netd_link*link,const char*name,
	ipcbus_call*call,const ipcbus_message*msg);
extern int netd_connection_method(netd*n,netd_connection*connection,
	const char*name,ipcbus_call*call,const ipcbus_message*msg);
extern int netd_method_profile(int bus,ipcbus_call*call,
	const ipcbus_message*msg,void*data);
extern int netd_method_EditLink(int bus,ipcbus_call*call,
	const ipcbus_message*msg,void*data);
extern int netd_method_CreateLink(int bus,ipcbus_call*call,
	const ipcbus_message*msg,void*data);
extern int netd_method_DeleteLink(int bus,ipcbus_call*call,
	const ipcbus_message*msg,void*data);
extern int netd_method_SetMaster(int bus,ipcbus_call*call,
	const ipcbus_message*msg,void*data);
extern int netd_method_LinkFdb(int bus,ipcbus_call*call,
	const ipcbus_message*msg,void*data);
extern int netd_method_RouteGet(int bus,ipcbus_call*call,
	const ipcbus_message*msg,void*data);
extern int netd_method_SocketSnapshot(int bus,ipcbus_call*call,
	const ipcbus_message*msg,void*data);
extern int netd_method_RfkillList(int bus,ipcbus_call*call,
	const ipcbus_message*msg,void*data);
extern int netd_method_SetRfkill(int bus,ipcbus_call*call,
	const ipcbus_message*msg,void*data);
extern int netd_main(int argc,char**argv);
extern int netctl_main(int argc,char**argv);

#endif
