/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * A bounded HTTP/1.1 client for userland services.
 *
 * One request, one response, no redirects and no resume: the caller keeps
 * the limits and sees every byte the server sent. TLS uses the system trust
 * store unless the request names another bundle.
 *
 * The whole request shares one deadline: the name lookup, the connection,
 * the handshake, the header block and the body all have to finish inside
 * it. The client reaches only the public addresses; the caller may name
 * the addresses it allows besides them.
 */

#ifndef _HTTP_H
#define _HTTP_H
#include<stddef.h>
#include<stdint.h>

#define HTTP_HEADER_MAX 32U
#define HTTP_URL_MAX 2048U
#define HTTP_BODY_MAX (4U*1024U*1024U)
#define HTTP_CA_BUNDLE "/etc/ssl/certs/ca-certificates.crt"
/* The whole request, from the lookup of the name to the last byte. */
#define HTTP_TIMEOUT_MAX 30000U
#define HTTP_TIMEOUT_DEFAULT 30000U
#define HTTP_ADDRESS_MAX 32U

typedef struct http_header{
	const char*name;
	const char*value;
}http_header;

typedef struct http_request{
	/* NULL is GET. */
	const char*method;
	const char*url;
	http_header*headers;
	size_t header_count;
	const void*body;
	size_t body_length;
	/* NULL is the system trust store. */
	const char*ca_file;
	/* Zero takes the default, more than the maximum takes the maximum. */
	uint32_t timeout_ms;
	/* The addresses the caller allows besides the public ones. */
	const char*const*allowed_addresses;
	size_t allowed_address_count;
	/* Zero takes the default. */
	size_t max_body;
}http_request;

typedef struct http_response{
	unsigned status;
	char*body;
	size_t body_length;
	http_header headers[HTTP_HEADER_MAX];
	size_t header_count;
}http_response;

/*
 * Sends one request and reads the response. The response body is a NUL
 * terminated buffer the caller frees with http_response_free(). A status
 * outside 2xx is not an error: the body says what the server answered.
 */
extern int http_perform(const http_request*request,http_response*response);
extern void http_response_free(http_response*response);
/* The value of a header, or NULL when the response did not carry it. */
extern const char*http_response_header(const http_response*response,const char*name);
#endif
