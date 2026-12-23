/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include <defines.h>
#include <errno.h>
#include <string.h>
#include <kernel/core/log.h>
#include <kernel/fs/filesystem.h>
#include <kernel/fs/pipe.h>
#include <kernel/task/task-api.h>
#include <kernel/task/exec.h>
#include <kernel/task/signal.h>
#include "mac-private.h"
#include "../../ipc/ipcbus/ipcbus-private.h"

#ifdef MAC_POLICY_TEST_KEY
static int install(const char *policy,const char *signature,int *status)
{
	char *arguments[]={"confctl","policy","install",(char*)policy,(char*)signature,NULL};
	char *environment[]={"PATH=/bin",NULL};
	task *child=user_task_create_args("mac-policy-client","/kifs/bin/confctl",arguments,environment);
	if(!child)return ENOMEM;
	int error=task_start(child);
	if(error){user_task_discard(child);return error;}
	return task_join(child,status);
}

static void update_result(const char *name,int error,int status)
{
	log_info("MAC policy %s: join=%d status=%d serial=%llu generation=%llu",name,error,status,
		(unsigned long long)mac_active_serial(),(unsigned long long)mac_active_generation());
}

static int start_verifier(task **out)
{
	*out=NULL;
	file *reader=NULL,*writer=NULL,*console=NULL;
	int error=pipe_create(&reader,&writer,0);
	if(error)return error;
	error=file_open(NULL,&console,"/dev/console",FILE_WRITE);
	if(error){file_unref(reader);file_unref(writer);return error;}
	char *arguments[]={"confd",NULL};
	char *environment[]={"PATH=/bin","CONFD_NAMESPACE_DIR=/tmp/mac-confd","ESYSMGR_STARTUP_FD=1",NULL};
	task *daemon=user_task_create_args("mac-confd","/kifs/bin/confd",arguments,environment);
	if(!daemon){file_unref(reader);file_unref(writer);file_unref(console);return ENOMEM;}
	daemon->aux_role_pending=AUX_ROLE_SERVICE;
	strlcpy(daemon->aux_role_unit,"confd",sizeof(daemon->aux_role_unit));
	error=user_task_set_stdio(daemon,reader,writer,console);
	file_unref(console);
	if(!error)error=task_start(daemon);
	file_unref(writer);
	if(error){user_task_discard(daemon);file_unref(reader);return error;}
	*out=daemon;
	char ready[3];
	size_t received=0;
	error=file_read(reader,ready,sizeof(ready),&received);
	file_unref(reader);
	if(!error&&(received!=sizeof(ready)||memcmp(ready,"OK\n",3)))error=EIO;
	return error;
}

static int stop_verifier(task *daemon)
{
	int code=0;
	int stopped=signal_send_process(daemon,SIGTERM,SI_USER,0),joined=task_join(daemon,&code);
	if(stopped||joined||code)
		log_info("MAC policy daemon stop=%d join=%d status=%d",stopped,joined,code);
	return stopped||joined||code?EIO:0;
}

int mac_update_test(void)
{
	task *daemon=NULL;
	/* The manager gives confd its prefixes; confd_t may not take them itself. */
	int error=ipcbus_policy_set("/system/config",0,-1);
	if(!error)error=ipcbus_policy_set("/system/secrets",0,-1);
	if(!error)error=start_verifier(&daemon);
	int code=0;
	if(!error){
		error=install("/tmp/mac-fixtures/test-policy.bin","/tmp/mac-fixtures/test-policy.sig",&code);
		update_result("valid",error,code);
	}
	if(!error&&(code||mac_active_serial()!=10))error=EIO;
	uint64_t generation=mac_active_generation();
	if(!error){
		error=install("/tmp/mac-fixtures/test-tampered.bin","/tmp/mac-fixtures/test-policy.sig",&code);
		update_result("tampered",error,code);
	}
	if(!error&&(!code||mac_active_serial()!=10||mac_active_generation()!=generation))error=EIO;
	if(!error){
		error=install("/tmp/mac-fixtures/test-malformed.bin","/tmp/mac-fixtures/test-malformed.sig",&code);
		update_result("malformed",error,code);
	}
	if(!error&&(!code||mac_active_serial()!=10||mac_active_generation()!=generation))error=EIO;
	if(daemon){
		int stopped=stop_verifier(daemon);daemon=NULL;
		if(!error)error=stopped;
	}
	if(!error){
		error=start_verifier(&daemon);
		update_result("restore",error,0);
		if(!error&&(mac_active_serial()!=10||mac_active_generation()!=generation))error=EIO;
	}
	if(daemon){int stopped=stop_verifier(daemon);if(!error)error=stopped;}
	log_info("MAC signed update: %s",error?"FAIL":"PASS");
	return error;
}
#else
int mac_update_test(void) { return EOPNOTSUPP; }
#endif
