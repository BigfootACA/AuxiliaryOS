/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef SCRIPT_H
#define SCRIPT_H
#include<stdio.h>
#include<ipcbus.h>
#include<initdata.h>

#define SCRIPT_ARGS 8
#define SCRIPT_DEPTH 32
#define SCRIPT_API_GROUPS_MAX 32U
typedef struct script script;
typedef struct script_object script_object;
typedef struct script_callback script_callback;
typedef struct script_event script_event;
typedef struct script_api script_api;
/* Package-local script loader used by the sandboxed app host. */
typedef int(*script_import_fn)(script*owner,const char*path,void*opaque);
typedef struct script_api_group {
	const script_api *apis;
	size_t count;
	void *data;
} script_api_group;
typedef struct script_value{
	ipcbus_value*value;
	script_object*object;
	script_callback*callback;
}script_value;

struct script_callback{
	unsigned refs;
	void*data;
	int(*invoke)(script_callback*,const ipcbus_value*);
	int(*invoke_result)(script_callback*,const ipcbus_value*,ipcbus_value**);
	void(*release)(script_callback*);
};
struct script_object{
	unsigned refs;
	script*owner;
	script_object*next;
	int kind,fd;
	bool active,held;
	int64_t due;
	script_callback*callback;
	ipcbus_shm_ref memory;
	void*native;
	void(*native_release)(void*);
};
/* An application operation reachable through the same sys.call as the built-ins. */
struct script_api{
	const char*name;
	/*
	 * s string, i integer, b boolean, a array, o native object, c callback,
	 * f callback or null, v any. A trailing ? makes the final argument optional.
	 * A leading ! marks a call that may wait for a disk, the network or another
	 * program: it fails with EDEADLK in a callback that has to answer in time.
	 */
	const char*args;
	/* v value, o native object or - for no result. */
	char result;
	int(*call)(script*,script_value*,size_t,script_value*);
};
struct script{
	int bus;
	bool running,failed,interactive;
	bool restricted;
	/* When a callback that has to answer in time is stopped, or 0. */
	int64_t deadline;
	script_object*objects;
	script_event*head,*tail;
	const script_api*app_apis;
	size_t app_api_count;
	void*app_data;
	script_api_group extra_apis[SCRIPT_API_GROUPS_MAX];
	size_t extra_api_count;
	void *call_data;
	script_import_fn import_script;
	void*import_data;
	void*engine;
};
typedef struct script_engine{
	const char*name;
	int(*init)(script*);
	int(*eval)(script*,const char*,size_t,const char*,bool);
	int(*jobs)(script*);
	void(*destroy)(script*);
}script_engine;
typedef struct script_backend{
	const char*name;
	const char*const*aliases;
	size_t alias_count;
	unsigned capabilities;
	const script_engine*engine;
	const script_api*apis;
	size_t api_count;
}script_backend;

#ifdef SCRIPT_TEST
bool script_test_wrap(script*s);
bool script_test_fail_alloc(script*s);
void script_test_set_fail_alloc(script*s,bool fail);
void script_test_set_fail_wrap(script*s,bool fail);
unsigned script_test_wrap_failures(script*s);
void script_test_discard(script*s);
#endif
#define SCRIPT_BACKEND_JOBS      (1U<<0)
#define SCRIPT_BACKEND_NATIVE    (1U<<1)
#define SCRIPT_BACKEND_SANDBOXED (1U<<2)
#define SCRIPT_BACKEND_SOURCE    (1U<<3)
#define SCRIPT_BACKEND_BINARY    (1U<<4)
#define REGISTER_SCRIPT_BACKEND(_name,_backend) \
	USER_INITDATA(script_backend_##_name,USER_INITDATA_SCRIPT_BACKEND,&(_backend))
#define REGISTER_SCRIPT_API(_name,_api) \
	USER_INITDATA(script_api_##_name,USER_INITDATA_SCRIPT_API,&(_api))
extern const script_engine script_js,script_lua,script_c;
#ifdef CONFIG_SCRIPT_MICROPYTHON
extern const script_engine script_python;
#endif
extern const script_engine script_wasm;
extern const script_backend*script_backend_find(const char*name);
extern void script_value_free(script_value*v);
extern int script_write(const ipcbus_value*v,FILE*out);
extern int script_print(const script_value*args,size_t n,FILE*out);
extern void script_result_discard(script_value*v);
extern void script_object_ref(script_object*o);
extern void script_object_unref(script_object*o);
extern script_object*script_object_native(script*s,void*data,void(*release)(void*));
extern void*script_object_native_data(script_object*o);
extern script_object *script_timer_create(
	script *s, int64_t ms, script_callback *cb
);
extern void script_timer_cancel(script_object *o);
/* When script_step has something to do, in CLOCK_MONOTONIC ms: 0 for now, -1 for never. */
extern int64_t script_next_due(const script *s);
extern void script_set_app_apis(
	script*s,const script_api*apis,size_t count,void*data
);
extern int script_add_app_apis(
	script *s, const script_api *apis, size_t count, void *data
);
extern void script_clear_extra_apis(script *s);
extern void script_set_restricted(script*s,bool restricted);
extern void*script_app_data(script*s);
extern void *script_call_data(script *s);
extern void script_callback_ref(script_callback*c);
extern void script_callback_unref(script_callback*c);
extern int script_callback_invoke_result(
	script_callback*c,const ipcbus_value*value,ipcbus_value**result
);
/*
 * The same with ETIMEDOUT after timeout_ms. JavaScript and Lua code is stopped
 * then; a native call is waited for.
 */
extern int script_callback_invoke_timed(
	script*s,script_callback*c,const ipcbus_value*value,ipcbus_value**result,int timeout_ms
);
extern bool script_overdue(const script*s);
/* What a script is told of a call that failed with error. */
extern const char*script_error_text(const script*s,int error);
extern int script_call(script*s,const char*name,size_t n,script_value*a,script_value*out);
extern int script_import(script*s,const char*path);
/* Runs one nonblocking turn: jobs, due timers, at most max_events queued events and one poll. */
extern int script_step(script*s,const script_engine*engine,int timeout_ms,size_t max_events);
extern int script_loop(script*s,const script_engine*engine);
extern void script_shutdown(script*s);
extern bool script_serializable(const ipcbus_value*v,unsigned depth);
extern ipcbus_value*script_tree_at(const ipcbus_value*v,size_t i);
extern void script_tree_free(ipcbus_value*v);
extern int script_tree_append(ipcbus_value*v,ipcbus_value*item);
extern int script_tree_set(ipcbus_value*v,const char*key,ipcbus_value*item);
extern ipcbus_value*script_tree_import(ipcbus_view view);
extern ipcbus_value*script_tree_clone(const ipcbus_value*v);
extern ipcbus_value*script_object_value(script_object*o);
extern script_object*script_object_import(script*s,const ipcbus_value*v);
#endif
