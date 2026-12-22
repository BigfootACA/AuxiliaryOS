/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "pinned-protection-test"
#include<kernel/mm/pinned.h>
#include<kernel/mm/page.h>
#include<kernel/mm/vma.h>
#include<kernel/mm/notifier.h>
#include<kernel/mm/mempolicy.h>
#include<kernel/core/log.h>
#include<kernel/tests/selftest.h>
#include<kernel/task/signal.h>
#include<kernel/task/syscall.h>
#include<kernel/task/task-api.h>
#include<kernel/task/task.h>
#include<kernel/task/fd.h>
#include<kernel/ns/capable.h>
#include<kernel/ns/namespace.h>
#include<kernel/ns/nsfs.h>
#include<kernel/ns/user.h>
#include<errno.h>
#include<string.h>

#define PR_AUX_SET_EXEC_ROLE 0x415801

static unsigned passed,failed;

typedef struct protect_observer{
	unsigned starts;
	unsigned ends;
	bool reject;
	bool reject_unmap;
}protect_observer;

static bool check(bool success,const char*description){
	if(success)passed++;
	else{
		failed++;
		log_error("FAIL: %s",description);
	}
	return success;
}

static int notify_start(mm_notifier*subscription,const mm_invalidation*range){
	protect_observer*observer=subscription->private;
	if(range->event==MM_INVALIDATE_UNMAP)return observer->reject_unmap?EBUSY:0;
	if(range->event!=MM_INVALIDATE_PROTECT)return 0;
	observer->starts++;
	return observer->reject?EBUSY:0;
}

static void notify_end(mm_notifier*subscription,const mm_invalidation*range){
	protect_observer*observer=subscription->private;
	if(range->event==MM_INVALIDATE_PROTECT)observer->ends++;
}

static const mm_notifier_ops observer_ops={.start=notify_start,.end=notify_end};

typedef struct revoke_syscall_state{
	intn_t result;
	uint8_t role;
	bool fatal;
	unsigned kind;
}revoke_syscall_state;

enum{
	REVOKE_IDS,
	REVOKE_GROUPS,
	REVOKE_CAPSET,
	REVOKE_ROLE,
	REVOKE_UNSHARE,
	REVOKE_SETNS,
	REVOKE_CLONE,
};

static int revoke_syscall_worker(void*arg){
	revoke_syscall_state*state=arg;
	task*self=task_current();
	static const uint32_t cap_version=0x20080522U;
	struct{uint32_t version;int32_t pid;}header={0};
	struct{uint32_t effective,permitted,inheritable;}caps[2]={{0}};
	fd_table*old_files=self?self->files:NULL,*files=NULL;
	file*handle=NULL;
	cpu_context clone_context={0},*old_trap=NULL;
	uintn_t cap_args=VIRT_USER_MMAP_BASE+64;
	int fd=-1;
	self->aux_role=AUX_ROLE_MANAGER;
	switch(state->kind){
	case REVOKE_IDS:
		state->result=syscall_dispatch(SYS_setuid,0,0,0,0,0,0);
		break;
	case REVOKE_GROUPS:
		state->result=syscall_dispatch(SYS_setgroups,0,0,0,0,0,0);
		break;
	case REVOKE_CAPSET:
		header.version=cap_version;
		caps[0].effective=caps[0].permitted=(uint32_t)NS_CAP_FULL;
		caps[1].effective=caps[1].permitted=(uint32_t)(NS_CAP_FULL>>32);
		if(mm_copy_to_user(self->mm,cap_args,&header,sizeof(header))||
			mm_copy_to_user(self->mm,cap_args+sizeof(header),caps,sizeof(caps)))
			state->result=-EFAULT;
		else state->result=syscall_dispatch(SYS_capset,cap_args,
			cap_args+sizeof(header),0,0,0,0);
		break;
	case REVOKE_ROLE:
		state->result=syscall_dispatch(SYS_prctl,PR_AUX_SET_EXEC_ROLE,
			AUX_ROLE_NONE,0,0,0,0);
		break;
	case REVOKE_UNSHARE:
		state->result=syscall_dispatch(SYS_unshare,CLONE_NEWUSER,0,0,0,0,0);
		break;
	case REVOKE_SETNS:
		files=fdtable_new();
		if(!files||nsfs_file_open(ns_initial(NS_USER),&handle))state->result=-ENOMEM;
		else{
			self->files=files;
			if((fd=fd_install(handle,0,0))<0)state->result=fd;
			else{
				handle=NULL;
				state->result=syscall_dispatch(SYS_setns,(uintn_t)fd,CLONE_NEWUSER,0,0,0,0);
				fd_close(fd);
			}
		}
		self->files=old_files;
		if(handle)file_unref(handle);
		if(files)fdtable_unref(files);
		break;
	case REVOKE_CLONE:
		old_trap=self->trap_ctx;
		self->trap_ctx=&clone_context;
		state->result=syscall_dispatch(SYS_clone,CLONE_NEWUSER|SIGCHLD,0,0,0,0,0);
		self->trap_ctx=old_trap;
		break;
	default:
		state->result=-EINVAL;
		break;
	}
	state->role=self->aux_role;
	state->fatal=signal_pending_fatal(self);
	return 0;
}

static void syscall_revoke_failure_test(mm_struct*mm,unsigned kind,bool fatal){
	revoke_syscall_state state={.kind=kind};
	task*worker=task_create_kernel_ex("cred-revoke-syscall",
		revoke_syscall_worker,&state,TASK_PRIORITY_DEFAULT,false);
	if(!check(worker!=NULL,"create a task for the credential syscall failure test"))return;
	worker->signals=signal_state_new();
	worker->mm=mm_ref(mm);
	worker->uid=worker->euid=worker->suid=0;
	worker->gid=worker->egid=worker->sgid=0;
	worker->cap_effective=worker->cap_permitted=NS_CAP_FULL;
	worker->tgid=worker->pid;
	if(!worker->signals||task_start(worker)){
		task_free(worker);
		check(false,"start the credential syscall failure task");
		return;
	}
	int code=0;
	check(!task_join(worker,&code),"join the credential syscall failure task");
	check(state.result==-EBUSY&&state.fatal==fatal,
		"each credential revoke caller returns EBUSY with its failure policy");
}

static void permission_tests(
	mm_struct*mm,uintn_t base,protect_observer*observer,mempolicy_t*policy
){
	uint32_t rights=UINT32_MAX;
	bool changed=true;
	check(
		!mm_get_pinned_protection(mm,base+13,3*PAGE_SIZE-26,&rights)&&rights==(VM_READ|VM_WRITE|VM_EXEC),
		"byte-granular query accepts unaligned boundaries across a populated pinned span"
	);
	check(
		!mm_update_pinned_protection(mm,base+PAGE_SIZE,PAGE_SIZE,0,VM_WRITE,&changed)&&
		changed&&policy->refs==4,
		"boundary splits retain a policy reference for every pinned VMA"
	);
	check(
		!mm_get_pinned_protection(mm,base+PAGE_SIZE,PAGE_SIZE,&rights)&&rights==(VM_READ|VM_EXEC),
		"masked write revocation preserves execute and read rights"
	);
	rights=UINT32_MAX;
	check(mm_get_pinned_protection(mm,base,3*PAGE_SIZE,&rights)==EXDEV&&rights==UINT32_MAX,"mixed queries fail without changing the output");
	check(
		!mm_update_pinned_protection(mm,base,3*PAGE_SIZE,0,VM_EXEC,&changed)&&changed,
		"masked updates span differently protected VMAs in one transaction"
	);
	check(
		!mm_get_pinned_protection(mm,base,PAGE_SIZE,&rights)&&rights==(VM_READ|VM_WRITE)&&
		!mm_get_pinned_protection(mm,base+PAGE_SIZE,PAGE_SIZE,&rights)&&rights==VM_READ,
		"clearing execute does not accidentally restore a middle page's write permission"
	);
	unsigned starts=observer->starts,ends=observer->ends;
	check(
		!mm_update_pinned_protection(mm,base,3*PAGE_SIZE,0,VM_EXEC,&changed)&&!changed&&observer->starts==starts&&observer->ends==ends,
		"a validated no-op emits no invalidation callbacks"
	);
	observer->reject=true;
	check(
		mm_update_pinned_protection(mm,base,3*PAGE_SIZE,VM_EXEC,0,&changed)==EBUSY&&!changed&&
		!mm_get_pinned_protection(mm,base+PAGE_SIZE,PAGE_SIZE,&rights)&&rights==VM_READ,
		"a rejected notifier preserves all original rights and reports no committed mutation"
	);
	observer->reject=false;
	uint32_t value=0x12345678,readback=0;
	check(mm_copy_to_user(mm,base+PAGE_SIZE,&value,sizeof(value))==EFAULT,"failed transactions cannot revive a readonly page");
	check(
		mm_update_pinned_protection(mm,base,3*PAGE_SIZE,0,VM_READ,&changed)==ENOTSUP&&!changed&&
		!mm_get_pinned_protection(mm,base,PAGE_SIZE,&rights)&&rights==(VM_READ|VM_WRITE),
		"an unrepresentable write-only result rejects the complete mixed span before mutation"
	);
	check(!mm_update_pinned_protection(mm,base,3*PAGE_SIZE,VM_WRITE|VM_EXEC,0,&changed)&&changed,"restore all pages without changing their backing");
	check(
		mm_update_pinned_protection(mm,base,5*PAGE_SIZE,0,VM_WRITE,&changed)==ENOENT&&!changed&&
		!mm_copy_to_user(mm,base,&value,sizeof(value)),"a protection request crossing a hole cannot modify its valid prefix"
	);
	check(
		!mm_update_pinned_protection(mm,base,PAGE_SIZE,0,VM_READ|VM_WRITE|VM_EXEC,&changed)&&changed,
		"revoke every access permission while retaining populated pinned backing"
	);
	check(
		!mm_get_pinned_protection(mm,base,PAGE_SIZE,&rights)&&!rights&&
		mm_copy_from_user(mm,&readback,base,sizeof(readback))==EFAULT&&mm_copy_to_user(mm,base,&value,sizeof(value))==EFAULT,
		"no-access mappings deny user copies and remain queryable"
	);
	check(
		!mm_update_pinned_protection(mm,base,PAGE_SIZE,VM_READ|VM_WRITE,0,&changed)&&changed&&
		!mm_copy_from_user(mm,&readback,base,sizeof(readback))&&readback==value,
		"restoring a no-access page preserves its original physical data"
	);
	check(
		mm_update_pinned_protection(mm,base,PAGE_SIZE,VM_WRITE,VM_WRITE,&changed)==EINVAL&&!changed,
		"overlapping set and clear masks are invalid"
	);
	check(mm_update_pinned_protection(mm,base+1,PAGE_SIZE,0,VM_WRITE,&changed)==EINVAL&&!changed,"masked mutations require exact page boundaries");
	check(mm_update_pinned_protection(mm,UINTN_MAX-PAGE_SIZE+1,2*PAGE_SIZE,0,VM_WRITE,&changed)==EINVAL&&!changed,"wrapped mutation bounds fail safely");
	check(mm_get_pinned_protection(mm,base,0,&rights)==EINVAL&&mm_get_pinned_protection(mm,base,PAGE_SIZE,NULL)==EINVAL,"queries validate length and output");
}

static void policy_merge_test(void){
	mm_struct*mm=mm_new();
	mm_pinned_region*memory=mm_pinned_alloc(1);
	mempolicy_t*first=mempolicy_create(MPOL_LOCAL,0,NULL);
	mempolicy_t*second=mempolicy_create(MPOL_LOCAL,0,NULL);
	bool bound=false;
	if(!check(mm&&memory&&first&&second,
		"create adjacent pinned policy fixtures"))goto done;
	uintn_t base=mm_pinned_phys(memory);
	if(!check(!mm_map_pinned(
		mm,base,memory,0,2*PAGE_SIZE,VM_READ|VM_WRITE
	),"map pinned pages for policy merge checks"))goto done;
	int first_bind=mempolicy_bind_vma(mm,base,PAGE_SIZE,first);
	int second_bind=first_bind?EINVAL:
		mempolicy_bind_vma(mm,base+PAGE_SIZE,PAGE_SIZE,second);
	if(!check(!first_bind&&!second_bind,
		"bind distinct policies to adjacent pinned pages"))goto done;
	bound=true;
	check(!mm_protect_pinned(mm,base,2*PAGE_SIZE,VM_READ),
		"protect adjacent pinned VMAs with distinct policies");
	mempolicy_t*actual_first=NULL,*actual_second=NULL;
	int first_error=mempolicy_vma_get(mm,base,&actual_first);
	int second_error=mempolicy_vma_get(mm,base+PAGE_SIZE,&actual_second);
	check(!first_error&&actual_first==first&&
		!second_error&&actual_second==second,
		"protection merging preserves distinct adjacent policies");
	mempolicy_put(actual_first);
	mempolicy_put(actual_second);
done:
	mm_unref(mm);
	if(bound){
		unsigned int first_refs=first->refs,second_refs=second->refs;
		check(first_refs==1&&second_refs==1,
			"pinned VMA teardown releases each policy reference");
		for(unsigned int i=0;i<first_refs;i++)mempolicy_put(first);
		for(unsigned int i=0;i<second_refs;i++)mempolicy_put(second);
	}else{
		mempolicy_put(first);
		mempolicy_put(second);
	}
	mm_pinned_unref(memory);
}

static void revoke_failure_test(void){
	mm_struct*mm=mm_new();
	mm_pinned_region*memory=mm_pinned_alloc(0);
	protect_observer observer={.reject_unmap=true};
	mm_notifier subscription={
		.ops=&observer_ops,.private=&observer,
		.start=VIRT_USER_MMAP_BASE,.end=VIRT_USER_MMAP_BASE+PAGE_SIZE,
	};
	uint32_t value=0x12345678,readback=0;
	if(check(mm&&memory,"create a credential revoke failure fixture")){
		check(!mm_map_pinned_flags(mm,VIRT_USER_MMAP_BASE,memory,0,PAGE_SIZE,
			VM_READ|VM_WRITE,VM_CRED_REVOKE)&&
			!mm_notifier_register(mm,&subscription),
			"map a credential-owned view and install a rejecting notifier");
		check(!mm_copy_to_user(mm,VIRT_USER_MMAP_BASE,&value,sizeof(value)),
			"populate the credential-owned view before revocation");
			mm_revoke_cred_test_set_error(EBUSY);
			bool userns_enabled=userns_test_set_enabled(true);
			for(unsigned kind=REVOKE_IDS;kind<=REVOKE_CLONE;kind++)
				syscall_revoke_failure_test(mm,kind,kind!=REVOKE_CLONE);
			userns_test_set_enabled(userns_enabled);
			mm_revoke_cred_test_set_error(0);
		check(mm_revoke_cred_mappings(mm)==EBUSY&&
			!mm_copy_from_user(mm,&readback,VIRT_USER_MMAP_BASE,sizeof(readback))&&
			readback==value,
			"a rejected notifier preserves the view and reports revoke failure");
		mm_notifier_unregister(&subscription);
	}
	mm_unref(mm);
	mm_pinned_unref(memory);
}

static int protection_selftest(void){
	passed=failed=0;
	revoke_failure_test();
	mm_struct*mm=mm_new();
	mm_pinned_region*memory=mm_pinned_alloc(2);
	mempolicy_t*policy=mempolicy_create(MPOL_LOCAL,0,NULL);
	if(check(mm&&memory&&policy,"create independent pinned permission fixtures")){
		uintn_t base=mm_pinned_phys(memory);
		protect_observer observer={0};
		mm_notifier subscription={
			.ops=&observer_ops,.private=&observer,
			.start=base,.end=base+4*PAGE_SIZE,
		};
		if(check(
			!mm_map_pinned(mm,base,memory,0,4*PAGE_SIZE,VM_READ|VM_WRITE|VM_EXEC)&&
			!mm_notifier_register(mm,&subscription),
			"map actual physical backing and install an invalidation observer"
		)&&check(!mempolicy_bind_vma(mm,base,4*PAGE_SIZE,policy),
			"bind a NUMA policy to the pinned mapping")){
			permission_tests(mm,base,&observer,policy);
			check(policy->refs==3,
				"remaining pinned VMAs retain their policy references");
		}
		mm_notifier_unregister(&subscription);
	}
	mm_unref(mm);
	unsigned int remaining_refs=policy?policy->refs:0;
	check(policy&&remaining_refs==1,
		"pinned mapping teardown releases each remaining policy reference");
	if(policy)for(unsigned int i=0;i<remaining_refs;i++)mempolicy_put(policy);
	mm_pinned_unref(memory);
	policy_merge_test();
	log_info("Pinned protection self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(pinned_protection,"pinned-protection","transactional masked pinned permissions",protection_selftest,SELFTEST_DEFAULT);
