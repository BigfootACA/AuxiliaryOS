/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef _RESOLV_H
#define _RESOLV_H

#include<stddef.h>
#include<stdint.h>
#include<netdb.h>
#include<netinet/in.h>

#define NS_PACKETSZ 512
#define NS_MAXDNAME 1025

#define C_IN 1

#define T_A     1
#define T_NS    2
#define T_CNAME 5
#define T_SOA   6
#define T_PTR   12
#define T_MX    15
#define T_TXT   16
#define T_AAAA  28
#define T_SRV   33
#define T_ANY   255

#define RESOLV_MAX_NAMESERVERS 3
#define RESOLV_MAX_ADDRESSES   16
#define RESOLV_MAX_CNAMES      4
#define RESOLV_NAME_MAX        255

struct resolv_cname{
	char owner[RESOLV_NAME_MAX+1];
	char target[RESOLV_NAME_MAX+1];
};

struct resolv_answer{
	/* Kept for source compatibility with IPv4-only callers. */
	struct sockaddr_in server;
	struct sockaddr_storage server_address;
	char canonical_name[RESOLV_NAME_MAX+1];
	struct resolv_cname cnames[RESOLV_MAX_CNAMES];
	size_t cname_count;
	struct in_addr addresses[RESOLV_MAX_ADDRESSES];
	size_t address_count;
	struct in6_addr addresses6[RESOLV_MAX_ADDRESSES];
	size_t address6_count;
	uint32_t ttl;
	int authoritative;
};

#ifdef USER
extern int dn_expand(
	const unsigned char *message,const unsigned char *end,
	const unsigned char *compressed,char *expanded,int length
);
extern int res_query(
	const char *name,int class_,int type,unsigned char *answer,int answer_length
);
extern int res_query_server(
	const char *name,int class_,int type,unsigned char *answer,int answer_length,
	const struct sockaddr_in *server
);
extern int res_query_server_ex(
	const char *name,int class_,int type,unsigned char *answer,int answer_length,
	const struct sockaddr_storage *server
);
extern int resolv_get_nameservers(
	struct sockaddr_in *servers,size_t capacity
);
extern int resolv_get_nameservers_ex(
	struct sockaddr_storage *servers,size_t capacity
);
extern int resolv_lookup_a(
	const char *name,const struct sockaddr_in *server,
	struct resolv_answer *answer
);
extern int resolv_lookup_aaaa(
	const char *name,const struct sockaddr_in *server,
	struct resolv_answer *answer
);
extern int resolv_lookup_a_ex(
	const char *name,const struct sockaddr_storage *server,
	struct resolv_answer *answer
);
extern int resolv_lookup_aaaa_ex(
	const char *name,const struct sockaddr_storage *server,
	struct resolv_answer *answer
);
extern int resolv_lookup_ptr(
	struct in_addr address,const struct sockaddr_in *server,
	char *host,size_t host_length,struct sockaddr_in *used_server
);
extern int resolv_lookup_ptr_ex(
	int family,const void *address,const struct sockaddr_storage *server,
	char *host,size_t host_length,struct sockaddr_storage *used_server
);
#endif

#endif
