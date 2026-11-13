/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef NETTOOLS_HTTPD_H
#define NETTOOLS_HTTPD_H

#include"nettools.h"
#include<ipcbus.h>
#include<aux-log.h>
#include<gui/mime.h>
#include<poll.h>
#include<signal.h>
#include<sys/resource.h>
#include<sys/socket.h>
#include<sys/stat.h>
#include<sys/types.h>
#include<sys/wait.h>
#include<time.h>

#define HTTPD_CONFIG_PATH "/network/httpd"
#define HTTPD_BUS_PATH "/system/network/Httpd"
#define HTTPD_APPLY_RESULT_PROPERTY "ApplyResult"
#define HTTPD_MAX_LISTENERS 8U
#define HTTPD_MAX_LISTENER_ADDRS 16U
#define HTTPD_MAX_ROUTES 64U
#define HTTPD_MAX_HEADERS 64U
#define HTTPD_MAX_PERMISSIONS 32U
#define HTTPD_MAX_CONNECTIONS 64U
#define HTTPD_ACCEPT_BURST 32U
#define HTTPD_MAX_ADDRESS 128U
#define HTTPD_MAX_PATH 1024U
#define HTTPD_MAX_FILE 4096U
#define HTTPD_MAX_TOKEN 256U
#define HTTPD_MAX_METHODS 16U
#define HTTPD_MAX_AUTH 64U
#define HTTPD_DEFAULT_CONNECTIONS 16U
#define HTTPD_DEFAULT_ADDRESS_CONNECTIONS 4U
#define HTTPD_DEFAULT_REQUESTS 100U
#define HTTPD_DEFAULT_PORT 8080U
#define HTTPD_DEFAULT_SCRIPT_UID 65534U
#define HTTPD_DEFAULT_SCRIPT_GID 65534U
#define HTTPD_SCRIPT_APP_UID_MIN 100000U
#define HTTPD_SCRIPT_APP_UID_MAX 199999U
#define HTTPD_DEFAULT_REQUEST 1048576U
#define HTTPD_DEFAULT_BODY 1048576U
#define HTTPD_DEFAULT_HEADER 16384U
#define HTTPD_DEFAULT_METADATA 16384U
#define HTTPD_DEFAULT_CHUNKS 1024U
#define HTTPD_DEFAULT_TRAILERS 64U
#define HTTPD_DEFAULT_RESPONSE 8388608U
#define HTTPD_DEFAULT_TIMEOUT 10000U
#define HTTPD_DEFAULT_KEEPALIVE 5000U
#define HTTPD_DEFAULT_WRITE_TOTAL 60000U
#define HTTPD_DEFAULT_SCRIPT_TIMEOUT 1000U
#define HTTPD_DEFAULT_SCRIPT_MEMORY (64U*1024U*1024U)
#define HTTPD_MAX_SCRIPT_TIMEOUT 2000U
#define HTTPD_AUTH_CLIENTS 32U
#define HTTPD_AUTH_FAILURES 2U
#define HTTPD_AUTH_BUDGETS 16U
#define HTTPD_AUTH_VERIFY_BUDGET 12U
#define HTTPD_AUTH_CACHE_TTL 5000U
#define HTTPD_AUTH_WINDOW 60000U

typedef struct httpd_header{
	char name[HTTPD_MAX_TOKEN];
	char value[HTTPD_MAX_PATH];
}httpd_header;

typedef struct httpd_request{
	char method[32];
	char target[HTTPD_MAX_PATH];
	char path[HTTPD_MAX_PATH];
	char version[4];
	httpd_header headers[HTTPD_MAX_HEADERS];
	size_t header_count;
	unsigned char*body;
	size_t body_length;
	bool keepalive,head,expect_continue;
}httpd_request;

typedef struct httpd_auth{
	char type[16];
	char user[HTTPD_MAX_AUTH];
	char password[HTTPD_MAX_AUTH];
	char token[HTTPD_MAX_AUTH];
	char secret[HTTPD_MAX_PATH];
	bool enabled;
}httpd_auth;

typedef struct httpd_route{
	char path[HTTPD_MAX_PATH];
	bool prefix;
	bool is_static;
	char root[HTTPD_MAX_FILE];
	char index[HTTPD_MAX_FILE];
	char engine[16];
	char file[HTTPD_MAX_FILE];
	char methods[HTTPD_MAX_METHODS][16];
	size_t method_count;
	char permissions[HTTPD_MAX_PERMISSIONS][HTTPD_MAX_PATH];
	size_t permission_count;
	httpd_header headers[HTTPD_MAX_HEADERS];
	size_t header_count;
	char cors[HTTPD_MAX_PATH];
	httpd_auth auth;
	uint64_t timeout_ms,memory_bytes,max_response;
	uid_t uid;
	gid_t gid;
	bool set_uid,set_gid,chunked,trusted;
}httpd_route;

typedef struct httpd_listen{
	char address[HTTPD_MAX_ADDRESS];
	uint16_t port;
	struct sockaddr_storage addresses[HTTPD_MAX_LISTENER_ADDRS];
	socklen_t address_lengths[HTTPD_MAX_LISTENER_ADDRS];
	size_t address_count;
}httpd_listen;

typedef struct httpd_config{
	unsigned refs;
	httpd_listen listeners[HTTPD_MAX_LISTENERS];
	size_t listener_count;
	httpd_route routes[HTTPD_MAX_ROUTES];
	size_t route_count;
	httpd_auth auth;
	gui_mime_database mime;
	bool have_mime;
	size_t max_connections,max_address_connections,max_requests;
	size_t max_request,max_body,max_header,max_metadata;
	size_t max_chunks,max_trailers,max_response,header_count;
	uint64_t timeout_ms,keepalive_ms,write_timeout_ms,write_total_timeout_ms;
}httpd_config;

typedef struct httpd_server httpd_server;
typedef struct httpd_connection httpd_connection;

httpd_config*httpd_config_load(int bus);
void httpd_config_ref(httpd_config*config);
void httpd_config_unref(httpd_config*config);
const httpd_route*httpd_route_find(
	const httpd_config*config,const char*path,const char*version,
	bool*path_matched
);
bool httpd_route_allows(const httpd_route*route,const char*method);
int httpd_route_authorized(
	int bus,const httpd_route*route,const httpd_auth*policy,
	const httpd_request*request,const char*tag,const char**challenge,bool*authorized
);
void httpd_config_log(const httpd_config*config,const char*what);
int httpd_request_value(const httpd_request*request,const char*route,const char*remote,
	ipcbus_value**out);

int httpd_script(
	const httpd_route*route,const httpd_config*config,const httpd_request*request,
	const char*query,const char*remote,
	ipcbus_value**response,uint64_t*deadline
);

void httpd_free_request(httpd_request*request);

#endif
