/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"../httpd.h"
static uint64_t reload_generation;
static unsigned listen_observe,fail_listen_at,fail_restore_at;
static bool restore_failure_used,restore_result_barrier;
static bool io_observe;
extern void httpd_test_listener_bound(uint64_t generation,unsigned index);
extern void httpd_test_listener_started(uint64_t generation,unsigned index,bool barrier);
extern bool httpd_test_listener_fail(uint64_t generation,unsigned index,unsigned fail_at);
extern bool httpd_test_listener_restore_fail(uint64_t generation,unsigned index);
extern void httpd_test_startup_result(bool accepted,int error);
extern void httpd_test_applied(uint64_t generation,bool accepted,int error);
extern void httpd_test_accepted(int fd,const char*address);
extern void httpd_test_dispatch(const char*path);
extern void httpd_test_served(const char*path);
extern void httpd_test_body_wait(const char*path);
static void reload_snapshot(const ipcbus_value*value){
	int64_t generation=0;
	int64_t fail=0;
	int64_t restore=0;
	bool observe=false;
	(void)ipcbus_value_as_int(ipcbus_value_get(value,"selftest_generation"),&generation);
	(void)ipcbus_value_as_int(ipcbus_value_get(value,"selftest_fail_listen"),&fail);
	(void)ipcbus_value_as_int(ipcbus_value_get(value,"selftest_fail_restore"),&restore);
	(void)ipcbus_value_as_bool(ipcbus_value_get(value,"selftest_listen_observe"),&observe);
	(void)ipcbus_value_as_bool(ipcbus_value_get(value,"selftest_io_observe"),&io_observe);
	reload_generation=(uint64_t)generation;
	listen_observe=observe;
	fail_listen_at=fail>0&&fail<=HTTPD_MAX_LISTENERS?(unsigned)fail:0;
	if(!restore)restore_failure_used=false;
	fail_restore_at=restore>0&&!restore_failure_used&&
		restore<=HTTPD_MAX_LISTENERS?(unsigned)restore:0;
}
#define HTTPD_SELFTEST_CONFIG(value) reload_snapshot(value)
#define HTTPD_SELFTEST_LISTENER_BOUND(index) \
	if(listen_observe||fail_listen_at)httpd_test_listener_bound(reload_generation,index)
#define HTTPD_SELFTEST_LISTENER_STARTED(index) \
	if(listen_observe||fail_listen_at)httpd_test_listener_started( \
		reload_generation,index,fail_listen_at&&(index)==0)
#define HTTPD_SELFTEST_LISTENER_FAIL(index) \
	httpd_test_listener_fail(reload_generation,index,fail_listen_at)
#define HTTPD_SELFTEST_LISTENER_RESTORE_FAIL(index) \
	httpd_test_listener_restore_fail(reload_generation,index)
#define HTTPD_SELFTEST_STARTUP_RESULT(accepted,error) \
	httpd_test_startup_result(accepted,error)
#define HTTPD_SELFTEST_APPLIED(accepted,error) \
	httpd_test_applied(reload_generation,accepted,error)
#define HTTPD_SELFTEST_ACCEPTED(connection) \
	if(io_observe)httpd_test_accepted((connection)->fd,(connection)->client)
#define HTTPD_SELFTEST_DISPATCH(connection) \
	if(io_observe)httpd_test_dispatch((connection)->request.path)
#define HTTPD_SELFTEST_SERVED(connection) \
	if(io_observe)httpd_test_served((connection)->request.path)
#define HTTPD_SELFTEST_BODY_WAIT(connection) \
	if(io_observe)httpd_test_body_wait((connection)->request.path)
#define HTTPD_LISTENER_RETRY_DELAY_MS 20000U
#include"../httpd.c"

bool httpd_test_listener_restore_fail(uint64_t generation,unsigned index){
	(void)generation;
	if(!fail_restore_at||index+1U!=fail_restore_at)return false;
	fail_restore_at=0;
	restore_failure_used=true;
	restore_result_barrier=true;
	errno=EADDRINUSE;
	return true;
}

bool httpd_test_take_restore_result_barrier(void){
	bool barrier=restore_result_barrier;
	restore_result_barrier=false;
	return barrier;
}

static unsigned write_retry_attempts;

static ssize_t httpd_test_write_probe(
	httpd_connection*connection,const void*buffer,size_t size
){
	(void)connection;(void)buffer;
	write_retry_attempts++;
	return size?1:0;
}

bool httpd_test_write_deadline_retry(void){
	static httpd_config config;
	static httpd_connection connection;
	static unsigned char output='x';
	bool (*write_connection)(httpd_connection*,httpd_server*,bool)=
		(bool(*)(httpd_connection*,httpd_server*,bool))(uintptr_t)connection_write;
	memset(&config,0,sizeof(config));
	memset(&connection,0,sizeof(connection));
	config.write_timeout_ms=1000;
	config.write_total_timeout_ms=2000;
	connection.fd=-1;
	connection.transport_write=httpd_test_write_probe;
	connection.config=&config;
	connection.state=CONN_WRITE;
	connection.response.body_fd=-1;
	connection.output=&output;
	connection.output_length=1;
	connection.write_deadline=monotonic_ms()-1U;
	write_retry_attempts=0;
	bool served=write_connection(&connection,NULL,true);
	return served&&write_retry_attempts==1&&connection.output_offset==1&&
		connection.state==CONN_WRITE;
}
