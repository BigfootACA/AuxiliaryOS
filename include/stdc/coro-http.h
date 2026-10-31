/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef _CORO_HTTP_H
#define _CORO_HTTP_H
#include<coro.h>

typedef int(*coro_http_handler)(coro_fd*client,const struct sockaddr*peer,
	socklen_t peer_length,void*context);
typedef struct coro_http_config{
	const char*name;
	size_t max_clients;
	size_t stack_size;
	void*context;
	coro_http_handler handle;
}coro_http_config;

/*
 * Run an accept loop using the caller-owned listener. Each connection is
 * handled in a bounded, guarded-stack coroutine. The adapter owns and closes
 * accepted descriptors, waits for every handler on return, and returns 0 when
 * its own scope is cancelled. A nonzero handler result closes only that
 * connection. The future httpd parser supplies handle() after its merge.
 */
extern int coro_http_serve(coro_fd*listener,const coro_http_config*http,
	coro_deadline deadline);
#endif
