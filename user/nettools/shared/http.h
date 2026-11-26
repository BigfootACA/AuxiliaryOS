/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef NETTOOLS_SHARED_HTTP_H
#define NETTOOLS_SHARED_HTTP_H

#include<stdbool.h>
#include<stddef.h>
#include<stdint.h>
#include<sys/socket.h>
#include<sys/types.h>
#include<mbedtls/ctr_drbg.h>
#include<mbedtls/entropy.h>
#include<mbedtls/ssl.h>
#include<mbedtls/x509_crt.h>

#define HTTP_BUFFER_SIZE 8192U
#define HTTP_HEADER_LIMIT (64U*1024U)
#define HTTP_URL_LIMIT 2048U
#define HTTP_BODY_LIMIT (128U*1024U*1024U)
#define HTTP_RESOLVE_MAX 16U
#define HTTP_ETAG_LIMIT 256U

typedef struct http_url{
	char*host;
	char*path;
	uint16_t port;
	bool tls;
	bool ipv6_literal;
}http_url;

typedef struct http_tls{
	mbedtls_entropy_context entropy;
	mbedtls_ctr_drbg_context drbg;
	mbedtls_x509_crt ca;
	mbedtls_ssl_config config;
	bool initialized;
	bool ready;
	bool psa_ready;
}http_tls;

typedef struct http_address{
	struct sockaddr_storage address;
	socklen_t length;
}http_address;

typedef bool(*http_cancel_fn)(void*userdata);

typedef int(*http_resolver_fn)(const char*host,const char*service,int family,
	http_address*addresses,size_t*count,void*userdata);

typedef struct http_options{
	const char*ca_file;
	const char*user_agent;
	const char*const*headers;
	size_t header_count;
	uint32_t connect_timeout;
	uint32_t read_timeout;
	uint64_t deadline_ms;
	int family;
	bool(*address_allowed)(const struct sockaddr*address,socklen_t length,void*userdata);
	void*address_userdata;
	bool no_check_certificate;
	bool server_response;
	uint64_t body_limit;
	http_resolver_fn resolver;
	void*resolver_userdata;
}http_options;

typedef struct http_connection{
	int fd;
	uint32_t timeout;
	uint64_t deadline_ms;
	mbedtls_ssl_context ssl;
	bool tls;
}http_connection;

typedef struct http_reader{
	http_connection*connection;
	unsigned char data[HTTP_BUFFER_SIZE];
	char line[HTTP_BUFFER_SIZE];
	size_t offset;
	size_t length;
	http_cancel_fn cancelled;
	void*cancel_userdata;
}http_reader;

typedef struct http_request{
	const char*method;
	const unsigned char*body;
	size_t body_length;
	bool has_range;
	uint64_t range_start;
	const char*if_range;
	uint64_t body_limit;
}http_request;

typedef struct http_response{
	char*location;
	char*etag;
	bool etag_weak;
	char*last_modified;
	char*content_encoding;
	uint64_t content_length;
	uint64_t content_range_start;
	uint64_t content_range_end;
	uint64_t content_range_total;
	unsigned status;
	bool chunked;
	bool have_content_length;
	bool have_content_range;
	bool content_range_satisfied;
	bool content_range_total_known;
	bool have_transfer_encoding;
	bool have_content_encoding;
}http_response;

extern uint64_t http_now_ms(void);
extern int http_url_parse(const char*text,http_url*url);
extern void http_url_free(http_url*url);
extern int http_url_origin(const http_url*url,char**origin);
extern int http_redirect_url(const http_url*base,const char*location,http_url*redirect);
extern bool http_url_same_origin(const http_url*first,const http_url*second);
extern bool http_etag_valid(const char*text,bool strong);
extern int http_resolve_default(const char*host,const char*service,int family,
	http_address*addresses,size_t*count,void*userdata);

extern int http_connection_open(http_connection*connection,const http_url*url,
	const http_options*options,http_tls*tls);
extern void http_connection_close(http_connection*connection);
extern ssize_t http_connection_read(http_connection*connection,void*buffer,size_t length);
extern int http_connection_write(http_connection*connection,const void*buffer,size_t length);
extern void http_tls_free(http_tls*tls);

extern int http_request_send(http_connection*connection,const http_url*url,
	const http_options*options,const http_request*request);
extern int http_response_read(http_reader*reader,http_response*response,
	const http_options*options);
extern void http_response_free(http_response*response);
extern int http_response_validate(const http_response*response,
	const http_request*request,bool strict);

extern int http_write_all(int fd,const void*buffer,size_t length);
extern int http_write_all_cancel(int fd,const void*buffer,size_t length,
	http_cancel_fn cancelled,void*userdata);
extern int http_copy_exact(http_reader*reader,int output,uint64_t length);
extern int http_copy_chunked(http_reader*reader,int output,const http_options*options);
extern int http_copy_to_eof(http_reader*reader,int output);

#endif
