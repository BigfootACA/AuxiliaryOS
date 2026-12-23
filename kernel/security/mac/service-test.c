// SPDX-License-Identifier: LGPL-3.0-or-later
#include <defines.h>
#include <sys/types.h>
#include <stdio.h>
#include <kernel/core/log.h>
#include <kernel/ipc/ipcbus.h>
#include <kernel/ns/capable.h>
#include <kernel/task/task-api.h>
#include <kernel/tests/selftest.h>
#include "mac-private.h"

static uint32_t type_sid(const char *type)
{
	char context[96];
	uint32_t sid=0;
	snprintf(context,sizeof(context),"system_u:system_r:%s:s0",type);
	mac_context_to_sid(context,&sid);
	return sid;
}

static int mac_services_test(void)
{
	static const struct {
		const char *source,*target,*class,*permission;
		bool allow;
	} checks[]={
		{"kernel_t","init_t","process","transition",true},
		{"init_t","netd_t","process","transition",true},
		{"init_t","sshd_t","process","transition",true},
		{"init_t","httpd_t","process","transition",true},
		{"init_t","confd_t","process","transition",true},
		{"init_t","logd_t","process","transition",true},
		{"user_t","netd_t","process","transition",false},
		{"httpd_t","netd_t","process","transition",false},
		{"confd_t","confd_t","tcp_socket","create",false},
		{"confd_t","confd_t","alg_socket","accept",true},
		{"confd_t","confd_t","socket","accept",false},
		{"confd_t","confd_t","capability","sys_admin",false},
		{"logd_t","logd_t","capability","sys_admin",false},
		{"confd_t","file_t","sock_file","write",true},
		{"confd_t","file_t","sock_file","read",false},
		{"storaged_t","file_t","file","execute_no_trans",false},
		{"confd_t","security_t","security","load_policy",true},
		{"netd_t","security_t","security","load_policy",false},
		{"netd_t","netd_t","udp_socket","bind",true},
		{"dhcpd_t","dhcpd_t","packet_socket","create",true},
		{"dhcpd_t","dhcpd_t","tcp_socket","listen",false},
		{"dnsd_t","init_t","tcp_socket","accept",true},
		{"dnsd_t","dnsd_t","packet_socket","create",false},
		{"netd_t","sshd_store_t","file","read",false},
		{"sshd_t","sshd_store_t","file","read",true},
		{"sshd_t","sshd_t","tcp_socket","listen",true},
		{"sshd_t","sshd_t","alg_socket","accept",true},
		{"sshd_t","logd_t","unix_stream_socket","write",true},
		{"sshd_t","user_t","process","dyntransition",true},
		{"user_t","service_status_t","ipcbus_method","call",true},
		{"user_t","service_status_t","ipcbus_property","write",false},
		{"kernel_t","bus_t","ipcbus_channel","send",true},
		{"user_t","bus_t","ipcbus_channel","send",false},
		{"sshd_t","confd_store_t","file","read",false},
		{"httpd_t","httpd_content_t","file","read",true},
		{"httpd_t","httpd_content_t","file","write",false},
		{"httpd_t","exec_t","file","execute_no_trans",false},
		{"kernel_t","adb_shell_t","process","transition",true},
		{"init_t","adb_shell_t","process","transition",false},
		{"adb_shell_t","confd_store_t","file","read",false},
		{"adb_shell_t","security_t","security","setenforce",false},
		{"logd_t","confd_store_t","file","read",false},
		{"init_t","confd_store_t","file","read",false},
		{"init_t","confd_store_t","file","relabelfrom",false},
	};
	bool valid=mac_active_serial()!=0;
	for(size_t i=0;i<ARRAY_SIZE(checks);i++){
		uint32_t from=type_sid(checks[i].source),to=type_sid(checks[i].target);
		if(from&&to&&mac_allowed(from,to,checks[i].class,checks[i].permission)==checks[i].allow)continue;
		log_error("MAC services: %s %s:%s %s expected %s",checks[i].source,checks[i].target,
			checks[i].class,checks[i].permission,checks[i].allow?"allow":"deny");
		valid=false;
	}
	if(!valid)return EINVAL;
	log_info("MAC service policy passed (%zu decisions)",ARRAY_SIZE(checks));
	return 0;
}

REGISTER_DRIVER_SELFTEST(mac_services,"mac-services","MAC services",mac_services_test,SELFTEST_EXPLICIT);

static int test_context(ipcbus_kcall *call,void *private)
{
	(void)private;
	struct task *actor=task_current();
	if(!actor||!actor->mm||actor->mm!=ipcbus_kcall_mm(call)||security_capable(actor,NS_CAP_SYS_PTRACE))return -EACCES;
	int64_t pid;
	if(!ipcbus_view_int(ipcbus_kcall_request(call),&pid)||pid<=0||pid>INT32_MAX)return -EINVAL;
	struct task *target=task_find_get(pid);
	if(!target)return -ESRCH;
	char label[MAC_CONTEXT_MAX];
	size_t size=sizeof(label);
	sched_lock_acquire();
	uint32_t sid=mac_task_sid(target);
	sched_lock_release();
	task_put(target);
	int error=mac_sid_to_context(sid,label,&size);
	if(error)return -error;
	ipcbus_writer writer;
	ipcbus_writer_init(&writer,NULL,0);
	const void *data;
	size_t length;
	error=ipcbus_write_string(&writer,label);
	if(!error)error=ipcbus_writer_finish(&writer,&data,&length);
	if(!error)error=ipcbus_kcall_reply(call,data,length);
	ipcbus_writer_fini(&writer);
	return -error;
}

static int mac_service_labels_test(void)
{
	ipcbus_kmethod *method;
	return ipcbus_kmethod_create_group("/kernel/test/mac-services","Context",0,0,0500,test_context,NULL,&method);
}

REGISTER_DRIVER_SELFTEST(mac_service_labels,"mac-service-labels","MAC service labels",
	mac_service_labels_test,SELFTEST_EXPLICIT);
