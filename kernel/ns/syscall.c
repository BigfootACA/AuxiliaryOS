/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * Linux namespace syscalls: unshare, setns and clone3.
 */
#include<defines.h>
#include<errno.h>
#include<stdint.h>
#include<stdbool.h>
#include<string.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/task/syscall.h>
#include<kernel/task/signal.h>
#include<kernel/fs/filesystem.h>
#include<kernel/task/fd.h>
#include<kernel/task/context.h>
#include<kernel/mm/vma.h>
#include<kernel/ns/namespace.h>
#include<kernel/ns/nsproxy.h>
#include<kernel/ns/nsfs.h>
#include<kernel/ns/capable.h>
#include<kernel/security/security.h>
#include<kernel/ns/pid.h>
#include<kernel/ns/mnt.h>
#include<kernel/task/fs.h>
#include"../task/task.h"
#undef TAG
#define TAG "ns"

static intn_t sys_unshare(uintn_t flags,uintn_t a1,uintn_t a2,uintn_t a3,uintn_t a4,uintn_t a5){
	task*tsk=task_current();
	nsproxy*proxy=NULL;
	fs_context*fsc=NULL;
	uint64_t nsflags=flags&(CLONE_NEWNS|CLONE_NEWCGROUP|CLONE_NEWUTS|
		CLONE_NEWIPC|CLONE_NEWUSER|CLONE_NEWPID|CLONE_NEWNET|CLONE_NEWTIME);
	int r;
	(void)a1;(void)a2;(void)a3;(void)a4;(void)a5;
	if(!tsk||!tsk->mm)return -ESRCH;
	/* Linux shares no fs_context across a new mount namespace. */
	if(flags&CLONE_NEWNS)flags|=CLONE_FS;
	if(flags&~(uintn_t)(CLONE_FS|CLONE_NEWNS|CLONE_NEWCGROUP|CLONE_NEWUTS|
		CLONE_NEWIPC|CLONE_NEWUSER|CLONE_NEWPID|CLONE_NEWNET|CLONE_NEWTIME))
		return -EINVAL;
	if((r=ns_flags_supported(nsflags))!=0)return -r;
	if((nsflags&CLONE_NEWUSER)&&!task_is_single_threaded(tsk))return -EINVAL;
	/* usersns: namespace-local; creation is checked in the target namespace. */
	if(nsflags&&!ns_capable(NULL,NS_CAP_SYS_ADMIN))return -EPERM;
	if((r=security_namespace_unshare(flags)))return -r;
	if(flags&CLONE_FS){
		fs_context*old=task_fs_get(tsk);
		fsc=fs_context_clone(old);
		fs_context_put(old);
		if(!fsc)return -ENOMEM;
	}
	if((r=nsproxy_prepare(tsk->nsproxy,nsflags,&proxy))!=0){
		fs_context_put(fsc);
		return -r;
	}
	if(fsc&&(nsflags&CLONE_NEWNS)){
		mnt_namespace*ns=proxy->ns[NS_MNT]?
			container_of(proxy->ns[NS_MNT],mnt_namespace,ns):NULL;
		if(!ns)r=ENOENT;
		else r=mnt_ns_rebind_fs(ns,fsc);
		if(r){
			fs_context_put(fsc);
			nsproxy_put(proxy);
			return -r;
		}
	}
	if(fsc&&(r=task_fs_install(tsk,fsc))!=0){
		fs_context_put(fsc);
		nsproxy_put(proxy);
		return -r;
	}
	if((r=task_nsproxy_install(tsk,proxy))!=0){
		nsproxy_put(proxy);
		return -r;
	}
	if (nsflags & CLONE_NEWUSER) {
		tsk->aux_role = AUX_ROLE_NONE;
		tsk->aux_role_instance = 0;
		tsk->aux_role_service_uid = 0;
		tsk->aux_role_service_gid = 0;
		tsk->aux_role_pending = false;
		tsk->aux_role_grant_admin = false;
		tsk->aux_role_grant_accessibility = false;
		tsk->aux_service_grants = 0;
		tsk->aux_role_pending_grants = 0;
		tsk->aux_role_unit[0] = 0;
		r=mm_revoke_cred_mappings(tsk->mm);
		if(r){
			log_warn("credential mapping revoke failed after user namespace change: %s",strerror(r));
			signal_send_process(tsk,SIGKILL,SI_KERNEL,0);
			return -r;
		}
	}
	return 0;
}

static intn_t sys_setns(uintn_t fd,uintn_t nstype,uintn_t a2,uintn_t a3,uintn_t a4,uintn_t a5){
	task*tsk=task_current();
	nsproxy*proxy=NULL;
	ns_common*ns;
	file*fo;
	const namespace_type*type;
	int r;
	(void)a2;(void)a3;(void)a4;(void)a5;
	if(!tsk||!tsk->mm)return -ESRCH;
	if(!(fo=fd_get_inflight((int)fd)))return -EBADF;
	if(!nsfs_file_is(fo)){
		file_fd_unref(fo);
		file_unref(fo);
		return -EINVAL;
	}
	if(!(ns=nsfs_file_get_ns(fo))){
		file_fd_unref(fo);
		file_unref(fo);
		return -EINVAL;
	}
	file_fd_unref(fo);
	file_unref(fo);
	type=ns->type;
	if(!type||!type->enabled){
		ns_put(ns);
		return -EINVAL;
	}
	if(nstype&&nstype!=type->clone_flag){
		ns_put(ns);
		return -EINVAL;
	}
	if(!ns_capable(ns,NS_CAP_SYS_ADMIN)){
		ns_put(ns);
		return -EPERM;
	}
	if(type->index==NS_PID){
		pid_namespace*active=pid_ns_active_get(tsk);
		bool valid=pid_ns_is_descendant(container_of(ns,pid_namespace,ns),active);
		pid_ns_put(active);
		if(!valid){
			ns_put(ns);
			return -EINVAL;
		}
	}
	if(type->index==NS_TIME&&!task_is_single_threaded(tsk)){
		ns_put(ns);
		return -EUSERS;
	}
	if(type->index==NS_USER&&!task_is_single_threaded(tsk)){
		ns_put(ns);
		return -EINVAL;
	}
	if((r=security_namespace_install(type->clone_flag))!=0){
		ns_put(ns);
		return -r;
	}
	if((r=nsproxy_replace(tsk->nsproxy,type->index,ns,&proxy))!=0){
		ns_put(ns);
		return -r;
	}
	ns_put(ns);
	if((r=task_nsproxy_install(tsk,proxy))!=0){
		nsproxy_put(proxy);
		return -r;
	}
	if (type->index == NS_USER) {
		tsk->aux_role = AUX_ROLE_NONE;
		tsk->aux_role_instance = 0;
		tsk->aux_role_service_uid = 0;
		tsk->aux_role_service_gid = 0;
		tsk->aux_role_pending = false;
		tsk->aux_role_grant_admin = false;
		tsk->aux_role_grant_accessibility = false;
		tsk->aux_service_grants = 0;
		tsk->aux_role_pending_grants = 0;
		tsk->aux_role_unit[0] = 0;
		r=mm_revoke_cred_mappings(tsk->mm);
		if(r){
			log_warn("credential mapping revoke failed after user namespace change: %s",strerror(r));
			signal_send_process(tsk,SIGKILL,SI_KERNEL,0);
			return -r;
		}
	}
	return 0;
}

REGISTER_SYSCALL(unshare,SYS_unshare,"unshare",sys_unshare);
REGISTER_SYSCALL(setns,SYS_setns,"setns",sys_setns);
