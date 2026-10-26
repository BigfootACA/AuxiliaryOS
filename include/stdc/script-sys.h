/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef SCRIPT_SYS_H
#define SCRIPT_SYS_H
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>

#define SYS_ABI_VERSION 1
/* Handles are opaque and context-bound; copying a pointer does not retain it. */
typedef struct sys_context sys_context;
typedef struct sys_value sys_value;
typedef enum sys_type{
	SYS_INVALID,SYS_NULL,SYS_BOOL,SYS_INTEGER,SYS_NUMBER,SYS_STRING,
	SYS_BUFFER,SYS_ARRAY,SYS_MAP,SYS_RESOURCE,SYS_CALLBACK
}sys_type;
typedef int(*sys_function)(sys_context*,sys_value*,void*);

/*
 * Only the event-loop thread may call this API. Callbacks and destructors may
 * reenter it synchronously; starting a nested event loop is unsupported.
 * Inputs (including callback events) are borrowed. Each constructed/returned
 * handle owns one reference; retain/drop acquire/release references. Do not
 * drop a borrowed reference or use a handle after its last drop. Bytes/keys
 * live until their owner is changed or
 * dropped. Containers copy inputs; at/get return independent owned handles.
 * Callback userdata transfers only on success; destroy runs once on release.
 * Context teardown releases all handles; constructors/call then fail EINVAL,
 * but inspection and drop remain available to destructors.
 * Pointer failures return NULL and set errno. Status failures return -errno;
 * errno is unspecified for status calls and on success. call clears *out on
 * failure. Count returns 0 for empty values; invalid handles set EINVAL.
 * Key returns NULL with EINVAL when absent or invalid.
 * Check version and size before using any function pointers.
 */
typedef struct sys_api_v1{
	unsigned version;
	size_t size;
	int(*call)(sys_context*,const char*,size_t,sys_value*const*,sys_value**);
	sys_value*(*null)(sys_context*);
	sys_value*(*boolean)(sys_context*,bool);
	sys_value*(*integer)(sys_context*,int64_t);
	sys_value*(*number)(sys_context*,double);
	sys_value*(*string)(sys_context*,const char*,size_t);
	sys_value*(*buffer)(sys_context*,const void*,size_t);
	sys_value*(*array)(sys_context*);
	sys_value*(*map)(sys_context*);
	sys_value*(*callback)(sys_context*,sys_function,void*,void(*)(void*));
	int(*retain)(sys_context*,sys_value*);
	int(*drop)(sys_context*,sys_value*);
	sys_type(*type)(sys_context*,const sys_value*);
	int(*as_bool)(sys_context*,const sys_value*,bool*);
	int(*as_integer)(sys_context*,const sys_value*,int64_t*);
	int(*as_number)(sys_context*,const sys_value*,double*);
	int(*bytes)(sys_context*,const sys_value*,const void**,size_t*);
	size_t(*count)(sys_context*,const sys_value*);
	sys_value*(*at)(sys_context*,const sys_value*,size_t);
	sys_value*(*get)(sys_context*,const sys_value*,const char*);
	const char*(*key)(sys_context*,const sys_value*,size_t);
	int(*append)(sys_context*,sys_value*,const sys_value*);
	int(*set)(sys_context*,sys_value*,const char*,const sys_value*);
}sys_api_v1;

extern const sys_api_v1 sys;
extern int script_main(sys_context*);
#endif
