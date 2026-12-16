/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef DNSD_H
#define DNSD_H

#include<arpa/inet.h>
#include<net/if.h>
#include<poll.h>
#include<signal.h>
#include<stdbool.h>
#include<stdint.h>
#include<sys/socket.h>
#include"../shared/network.h"

#define DNSD_BUS_PATH "/system/network/Dns"
#define DNSD_CONTROL DNSD_BUS_PATH "/Control"
#define DNSD_EVENTS DNSD_BUS_PATH "/Events"
#define DNSD_NAME_MAX 256U
#define DNSD_PACKET_MAX 4096U
#define DNSD_MAX_LINKS 16U
#define DNSD_MAX_SERVERS 8U
#define DNSD_MAX_SEARCH 6U
#define DNSD_MAX_DOMAINS 8U
#define DNSD_MAX_LISTENERS 16U
#define DNSD_MAX_SUBNETS 4U
#define DNSD_MAX_LOCAL 512U
#define DNSD_CACHE_ENTRIES 1024U
#define DNSD_CACHE_BYTES (4U*1024U*1024U)
#define DNSD_CACHE_PACKET 8192U
#define DNSD_MAX_INFLIGHT 256U
#define DNSD_MAX_INFLIGHT_UID 32U
#define DNSD_MAX_INFLIGHT_ROOT 64U
#define DNSD_SOURCE_LIMIT 8U
#define DNSD_HOSTS_LIMIT 65536U
#define DNSD_JOB_TOTAL_MS 10000U

#define DNS_TYPE_A 1U
#define DNS_TYPE_CNAME 5U
#define DNS_TYPE_SOA 6U
#define DNS_TYPE_PTR 12U
#define DNS_TYPE_MX 15U
#define DNS_TYPE_TXT 16U
#define DNS_TYPE_AAAA 28U
#define DNS_TYPE_SRV 33U
#define DNS_TYPE_OPT 41U
#define DNS_TYPE_ANY 255U
#define DNS_CLASS_IN 1U

typedef struct dnsd dnsd;

typedef struct dnsd_server{
	int family;
	uint8_t address[16];
	uint16_t port;
	char text[INET6_ADDRSTRLEN];
}dnsd_server;

typedef struct dnsd_subnet{
	unsigned prefix;
	uint32_t network;
	uint32_t broadcast;
}dnsd_subnet;

typedef struct dnsd_link{
	char id[NETD_ID_MAX];
	char interface[IFNAMSIZ];
	unsigned incarnation;
	unsigned priority;
	unsigned metric;
	dnsd_server servers[DNSD_MAX_SERVERS];
	size_t nservers;
	char search[DNSD_MAX_SEARCH][DNSD_NAME_MAX];
	size_t nsearch;
	char domains[DNSD_MAX_DOMAINS][DNSD_NAME_MAX];
	size_t ndomains;
	char local_domains[DNSD_MAX_DOMAINS][DNSD_NAME_MAX];
	size_t nlocal_domains;
	dnsd_subnet subnets[DNSD_MAX_SUBNETS];
	size_t nsubnets;
	bool default_route;
	uint64_t scope;
}dnsd_link;

typedef struct dnsd_listener{
	int family;
	uint8_t address[16];
	uint16_t port;
	char text[INET6_ADDRSTRLEN];
	bool loopback;
	char link[NETD_ID_MAX];
	int udp;
	int tcp;
}dnsd_listener;

typedef struct dnsd_cache_entry{
	bool used;
	char name[DNSD_NAME_MAX];
	uint16_t type;
	uint16_t class_;
	uint64_t scope;
	uint64_t generation;
	uint64_t stored_ms;
	uint64_t expire_ms;
	uint64_t last_ms;
	uint32_t ttl;
	size_t length;
	uint8_t*packet;
}dnsd_cache_entry;

typedef struct dnsd_tcp_client{
	bool used;
	bool closing;
	int fd;
	struct dnsd_job*job;
	char link[NETD_ID_MAX];
	uint8_t address[16];
	int family;
	uint64_t last_ms;
	uint8_t input[2+DNSD_PACKET_MAX];
	size_t input_length;
	uint8_t output[2+DNSD_PACKET_MAX];
	size_t output_length;
	size_t output_offset;
}dnsd_tcp_client;

typedef struct dnsd_uid_inflight{
	bool used;
	uid_t uid;
	unsigned count;
}dnsd_uid_inflight;

typedef struct dnsd_source_inflight{
	bool used;
	int family;
	uint8_t address[16];
	unsigned count;
}dnsd_source_inflight;

struct dnsd{
	int bus;
	volatile sig_atomic_t stop;
	uint64_t config_generation;
	uint64_t generation;
	uint64_t started_ms;
	bool configured;
	bool ready;
	bool conf4;
	bool conf6;
	bool dns_ready;
	char config_state[24];
	char state[24];
	char last_error[128];
	unsigned ndots;
	unsigned timeout_ms;
	unsigned attempts;
	uint64_t max_ttl;
	uint64_t max_negative_ttl;
	size_t max_entries;
	size_t max_bytes;
	dnsd_link links[DNSD_MAX_LINKS];
	size_t nlinks;
	dnsd_listener listeners[DNSD_MAX_LISTENERS];
	size_t nlisteners;
	cJSON*local;
	cJSON*static_records;
	cJSON*hosts;
	dnsd_cache_entry cache[DNSD_CACHE_ENTRIES];
	size_t ncache;
	size_t cache_bytes;
	uint64_t hits;
	uint64_t misses;
	unsigned inflight;
	dnsd_uid_inflight uid_inflight[32];
	size_t nuid_inflight;
	dnsd_source_inflight source_inflight[32];
	size_t nsource_inflight;
	struct dnsd_job*jobs;
	struct dnsd_job*udp_jobs[DNSD_MAX_INFLIGHT];
	size_t nudp_jobs;
	dnsd_tcp_client tcp[DNSD_MAX_LISTENERS*2];
	size_t ntcp;
	int state_prop,generation_prop;
	int events,control_events;
	int control_configure,control_leases,control_shutdown;
	int resolve,query,get_config,flush;
};

typedef struct dns_question{
	uint16_t id;
	uint16_t flags;
	char name[DNSD_NAME_MAX];
	uint16_t type;
	uint16_t class_;
	size_t question_end;
}dns_question;

typedef enum dnsd_job_state{
	DNSD_JOB_IDLE=0,
	DNSD_JOB_UDP,
	DNSD_JOB_TCP_CONNECT,
	DNSD_JOB_TCP_WRITE,
	DNSD_JOB_TCP_READ_PREFIX,
	DNSD_JOB_TCP_READ_BODY,
}dnsd_job_state;

typedef struct dnsd_request{
	const char*name;
	uint16_t type;
	uint16_t class_;
	const char*link;
	bool search;
	uid_t uid;
	bool privileged;
	uint16_t client_id;
	uint16_t client_flags;
	int source_family;
	const uint8_t*source;
}dnsd_request;

typedef struct dnsd_job{
	bool used;
	dnsd*d;
	void(*done)(dnsd*d,struct dnsd_job*job,int result,void*user);
	void*user;
	uid_t uid;
	bool has_source;
	int source_family;
	uint8_t source_address[16];
	char link_id[NETD_ID_MAX];
	bool fixed_link;
	char candidates[DNSD_MAX_SEARCH+1][DNSD_NAME_MAX];
	size_t ncandidates;
	size_t candidate;
	dns_question question;
	uint16_t client_flags;
	uint64_t started_ms;
	uint64_t generation;
	uint8_t out[DNSD_PACKET_MAX];
	size_t out_length;
	uint8_t negative[DNSD_PACKET_MAX];
	size_t negative_length;
	uint32_t negative_ttl;
	char negative_source[24];
	uint32_t ttl;
	char source[24];
	dnsd_link link;
	bool have_link;
	unsigned attempt;
	size_t server;
	bool edns;
	int fd;
	dnsd_job_state state;
	uint64_t deadline;
	uint8_t query[DNSD_PACKET_MAX];
	size_t query_length;
	uint8_t reply[DNSD_PACKET_MAX];
	size_t reply_length;
	uint64_t finish_ms;
	struct sockaddr_storage target;
	socklen_t target_length;
	size_t tcp_used;
	uint16_t tcp_length;
}dnsd_job;

typedef struct dns_rr{
	char owner[DNSD_NAME_MAX];
	uint16_t type;
	uint16_t class_;
	uint32_t ttl;
	uint8_t*ttl_at;
	const uint8_t*data;
	size_t length;
	size_t next;
}dns_rr;

typedef struct dns_local_record{
	const char*name;
	uint16_t type;
	uint16_t class_;
	uint32_t ttl;
	const cJSON*data;
	const char*source;
	const char*link;
	uint64_t valid_until_ms;
}dns_local_record;

extern int dns_wire_name(const uint8_t*packet,size_t length,size_t offset,
	char*out,size_t capacity,size_t*next);
extern int dns_wire_encode_name(const char*name,uint8_t*out,size_t capacity,
	size_t*length);
extern int dns_wire_question(const uint8_t*packet,size_t length,
	dns_question*question);
extern int dns_wire_udp_size(const uint8_t*packet,size_t length,size_t*maximum);
extern int dns_wire_response(const uint8_t*query,size_t query_length,
	const uint8_t*response,size_t length,dns_question*question);
extern int dns_wire_records(const uint8_t*packet,size_t length,dns_rr*records,
	size_t capacity,size_t*count);
extern int dns_wire_ttl(const uint8_t*packet,size_t length,bool*negative,
	uint32_t*ttl);
extern int dns_wire_rcode(const uint8_t*packet,size_t length,
	uint16_t*rcode);
extern int dns_wire_tcp_frame(const uint8_t*data,size_t length,size_t maximum,
	size_t*frame);
extern int dns_wire_age(uint8_t*packet,size_t length,uint64_t elapsed_ms);
extern int dns_wire_limit(uint8_t*packet,size_t length,uint32_t maximum);
extern int dns_wire_truncate(uint8_t*packet,size_t length,size_t maximum,
	size_t*out_length);
extern int dns_wire_query(const char*name,uint16_t type,uint16_t class_,
	uint16_t id,uint8_t*out,size_t capacity,size_t*length);
extern int dns_wire_query_edns(const char*name,uint16_t type,uint16_t class_,
	uint16_t id,uint16_t size,uint8_t*out,size_t capacity,size_t*length);
extern int dns_wire_answer(const uint8_t*query,size_t query_length,
	const dns_local_record*records,size_t count,uint8_t rcode,uint8_t*out,
	size_t capacity,size_t*length);
extern bool dns_wire_name_equal(const char*a,const char*b);

extern int dnsd_cache_lookup(dnsd*d,const char*name,uint16_t type,
	uint16_t class_,uint64_t scope,uint64_t generation,uint8_t*out,
	size_t capacity,size_t*length);
extern int dnsd_cache_store(dnsd*d,const char*name,uint16_t type,
	uint16_t class_,uint64_t scope,uint64_t generation,
	const uint8_t*packet,size_t length,uint64_t now);
extern size_t dnsd_cache_flush(dnsd*d,const char*name,const char*link);
extern void dnsd_cache_clear(dnsd*d);

extern int dnsd_forward(dnsd*d,const dnsd_link*link,const char*name,
	uint16_t type,uint16_t class_,uint8_t*out,size_t capacity,
	size_t*length,uint32_t*ttl,uint64_t now);
extern dnsd_link*dnsd_select_link(dnsd*d,const char*name);
extern bool dnsd_domain_match(const char*name,const char*domain,
	size_t*score);
extern int dnsd_query(dnsd*d,const char*name,uint16_t type,uint16_t class_,
	const char*link,bool search,uid_t uid,uint8_t*out,size_t capacity,
	size_t*length,uint32_t*ttl,char*source,size_t source_size,
	uint64_t generation);
extern int dnsd_query_packet(dnsd*d,const dns_question*question,
	const char*link,uid_t uid,uint8_t*out,size_t capacity,size_t*length,
	uint32_t*ttl,char*source,size_t source_size);
extern int dnsd_query_start(dnsd*d,const dnsd_request*request,
	void(*done)(dnsd*d,dnsd_job*job,int result,void*user),void*user,
	dnsd_job**out);
extern int dnsd_job_fds(dnsd*d,struct pollfd*fds,size_t capacity,
	size_t*count);
extern int dnsd_job_data(dnsd*d,int fd,short revents,uint64_t now);
extern int dnsd_job_poll(dnsd*d,uint64_t now);
extern uint64_t dnsd_job_next_deadline(dnsd*d);
extern void dnsd_job_cancel(dnsd*d,dnsd_job*job);
extern void dnsd_job_fail(dnsd*d,dnsd_job*job,int result);
extern void dnsd_job_close_all(dnsd*d);
extern int dnsd_job_error_answer(dnsd_job*job,uint8_t rcode,uint8_t*out,
	size_t capacity,size_t*length);
extern int dnsd_forward_udp_start(dnsd_job*job,uint64_t now);
extern int dnsd_forward_tcp_start(dnsd_job*job,uint64_t now);
extern int dnsd_forward_udp_data(dnsd_job*job,short revents);
extern int dnsd_forward_tcp_data(dnsd_job*job,short revents);

extern int dnsd_local_lookup(dnsd*d,const char*name,uint16_t type,
	dns_local_record*records,size_t capacity,size_t*count,bool*zone,
	uint64_t now);
extern int dnsd_hosts_load(dnsd*d,const char*path);
extern int dnsd_local_rebuild(dnsd*d);
extern int dnsd_local_set(dnsd*d,ipcbus_view records,uint64_t now);
extern int dnsd_local_static_set(dnsd*d,ipcbus_view records);
extern int dnsd_local_add_json(dnsd*d,const cJSON*record,const char*source,
	const char*link,uint64_t valid_until_ms);
extern cJSON*dnsd_resolve_json(dnsd*d,const char*name,uint16_t type,
	const uint8_t*packet,size_t length,const char*source,uint64_t now);
extern int dnsd_canonical(const uint8_t*packet,size_t length,char*name,
	size_t size);
extern int dnsd_publish(dnsd*d,const char*kind,const char*message);
extern int dnsd_listener_update(dnsd*d,ipcbus_view listeners,
	ipcbus_view sockets,char*error,size_t size);
extern int dnsd_listener_inherit(dnsd*d);
extern int dnsd_listener_poll(dnsd*d,uint64_t now);
extern int dnsd_listener_fds(dnsd*d,struct pollfd*fds,size_t capacity,
	size_t*count);
extern int dnsd_listener_data(dnsd*d,int fd,short revents,uint64_t now);
extern void dnsd_listener_close(dnsd*d);
extern int dnsd_forward_validate(const dnsd_server*server,char*error,
	size_t size);
extern void dnsd_test_set_socket_error(int error);
extern size_t dnsd_test_socket_allocations(void);
extern void dnsd_test_reset_wait_calls(void);
extern size_t dnsd_test_wait_calls(void);
extern void dnsd_test_job_accept(dnsd_job *job, uint64_t now);
extern int dnsd_main(int argc,char**argv);

#endif
