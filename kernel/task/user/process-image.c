/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"user-private.h"
#include<kernel/security/security.h>
#include<kernel/security/commoncap.h>
#include<kernel/task/exec.h>
#include<kernel/task/perm.h>
#include<kernel/task/restart.h>
#include<kernel/ns/nsproxy.h>
#include<kernel/ns/capable.h>

static int exec_role_validate(task *t, const exec_image *image)
{
	if (!t)
		return EINVAL;
	if ((t->aux_role_pending == AUX_ROLE_SERVICE ||
		t->aux_role_pending == AUX_ROLE_ACCESSIBILITY) && !image->kifs_ino)
		return EPERM;
	return 0;
}

static void exec_role_clear(task *t)
{
	t->aux_role = AUX_ROLE_NONE;
	t->aux_role_pending = AUX_ROLE_NONE;
	t->aux_role_instance = 0;
	t->aux_role_service_uid = 0;
	t->aux_role_service_gid = 0;
	t->aux_role_image = 0;
	t->aux_role_unit[0] = 0;
	t->aux_role_grant_admin = false;
	t->aux_role_grant_accessibility = false;
	t->aux_service_grants = 0;
	t->aux_role_pending_grants = 0;
}

static bool exec_role_credentials_valid(const task *t)
{
	return t->uid == t->aux_role_service_uid &&
		t->euid == t->aux_role_service_uid &&
		t->suid == t->aux_role_service_uid &&
		t->gid == t->aux_role_service_gid &&
		t->egid == t->aux_role_service_gid &&
		t->sgid == t->aux_role_service_gid;
}

static void exec_role_install(task *t, const exec_image *image)
{
	uint8_t role;

	if(t->uid||t->euid||t->suid){
		if(t->aux_role==AUX_ROLE_ADMIN)t->aux_role=AUX_ROLE_NONE;
		if(t->aux_role_pending==AUX_ROLE_ADMIN)t->aux_role_pending=AUX_ROLE_NONE;
		t->aux_role_grant_admin=false;
		if(t->aux_role_pending!=AUX_ROLE_SERVICE)
			t->aux_role_pending_grants=0;
		if(t->aux_role_pending!=AUX_ROLE_SERVICE)
			t->aux_role_grant_accessibility=false;
	}
	/* no_new_privs and SECBIT_NOROOT mean root keeps nothing across exec. */
	if (t->no_new_privs || (t->securebits & SECBIT_NOROOT)) {
		if (t->aux_role == AUX_ROLE_ADMIN)
			t->aux_role = AUX_ROLE_NONE;
		if (t->aux_role_pending == AUX_ROLE_ADMIN)
			t->aux_role_pending = AUX_ROLE_NONE;
	}
	role = t->aux_role_pending;
	if (role) {
		if (role == AUX_ROLE_ACCESSIBILITY &&
			(!image->kifs_ino || !t->aux_role_image ||
			 image->kifs_ino != t->aux_role_image)) {
			exec_role_clear(t);
			return;
		}
		if ((role == AUX_ROLE_SERVICE || role == AUX_ROLE_ACCESSIBILITY) &&
			!exec_role_credentials_valid(t)) {
			exec_role_clear(t);
			return;
		}
		t->aux_role = role;
		t->aux_role_image =
			(role == AUX_ROLE_SERVICE || role == AUX_ROLE_MANAGER ||
			 role == AUX_ROLE_ACCESSIBILITY) ? image->kifs_ino : 0;
		t->aux_role_pending = AUX_ROLE_NONE;
		t->aux_service_grants = role == AUX_ROLE_SERVICE ?
			t->aux_role_pending_grants : 0;
		t->aux_role_pending_grants = 0;
		if (role != AUX_ROLE_SERVICE && role != AUX_ROLE_ACCESSIBILITY)
			t->aux_role_unit[0] = 0;
		if (role != AUX_ROLE_SERVICE && role != AUX_ROLE_ACCESSIBILITY) {
			t->aux_role_service_uid = 0;
			t->aux_role_service_gid = 0;
		}
		if (role != AUX_ROLE_SERVICE)
			t->aux_role_grant_admin = false;
		if (role != AUX_ROLE_SERVICE)
			t->aux_role_grant_accessibility = false;
		/* Service grants are for this image only; children must not inherit them. */
		if (role == AUX_ROLE_SERVICE) {
			t->cap_ambient = 0;
			t->cap_inheritable = 0;
		}
		return;
	}
	if (t->aux_role == AUX_ROLE_MANAGER && image->kifs_ino &&
		t->aux_role_image == image->kifs_ino)
		return;
	if (t->aux_role == AUX_ROLE_ACCESSIBILITY && t->aux_role_instance &&
		image->kifs_ino && t->aux_role_image == image->kifs_ino)
		return;
	/* A root shell stays admin for what it runs; giving up root ended it above. */
	if (t->aux_role == AUX_ROLE_ADMIN && !t->uid && !t->euid && !t->suid)
		return;
	t->aux_role = AUX_ROLE_NONE;
	t->aux_role_instance = 0;
	t->aux_role_service_uid = 0;
	t->aux_role_service_gid = 0;
	t->aux_role_image = 0;
	t->aux_role_unit[0] = 0;
	t->aux_role_grant_admin = false;
	t->aux_role_grant_accessibility = false;
	t->aux_service_grants = 0;
	t->aux_role_pending_grants = 0;
}

static void image_context(cpu_context*ctx,const exec_image*image,bool execve){
	(void)execve;
	user_context_exec(ctx,image->entry,image->stack);
#if defined(HAVE_cpu_context_aarch64)
	/* Linux execve enters EL0 with every general register zeroed; argc/argv
	 * are only on the stack. Images built in the kernel still pass args. */
	if(!execve||image->type==EXEC_EFI)for(size_t i=0;i<ARRAY_SIZE(image->args);i++)
		ctx->arm64.gregs[i]=image->args[i];
	ctx->arm64.lr=image->return_address;
#elif defined(HAVE_cpu_context_arm)
	for(size_t i=0;i<4;i++)ctx->arm.gregs[i]=image->args[i];
	ctx->arm.lr=image->return_address;
#elif defined(HAVE_cpu_context_x86_64)
	ctx->x86_64.rdi=image->args[0];
	ctx->x86_64.rsi=image->args[1];
	ctx->x86_64.rdx=image->args[2];
	ctx->x86_64.rcx=image->args[3];
	ctx->x86_64.r8=image->args[4];
	ctx->x86_64.r9=image->args[5];
#elif defined(HAVE_cpu_context_riscv)
	for(size_t i=0;i<ARRAY_SIZE(image->args);i++)
		ctx->riscv.gregs[10+i]=image->args[i];
	ctx->riscv.gregs[1]=image->return_address;
#endif
}

static char*flatten_strings(char*const strings[],size_t*length){
	size_t total=0,len,at=0;
	char*out;
	if(unlikely(!length))EPRET(EINVAL);
	if(strings)for(size_t i=0;strings[i];i++){
		len=strlen(strings[i])+1;
		if(unlikely(len>SIZE_MAX-total))EPRET(E2BIG);
		total+=len;
	}
	out=kvmalloc(total?:1);
	if(unlikely(!out))return NULL;
	if(strings)for(size_t i=0;strings[i];i++){
		len=strlen(strings[i])+1;
		memcpy(out+at,strings[i],len);
		at+=len;
	}
	if(!total)out[0]=0;
	*length=total;
	return out;
}

static int exec_unshare_prepare(task*t,fd_table**files,signal_handlers**handlers){
	int r;
	*files=NULL;
	*handlers=NULL;
	if(unlikely(!t||!t->files||!t->signals))RET(EINVAL);
	if(unlikely(!(*files=fdtable_new())))return ENOMEM;
	if((r=signal_state_handlers_prepare(t->signals,handlers))!=0){
		fdtable_unref(*files);
		*files=NULL;
		return r;
	}
	return 0;
}

static void exec_unshare_discard(fd_table*files,signal_handlers*handlers){
	if(files)fdtable_unref(files);
	if(handlers)signal_state_handlers_discard(handlers);
}

static void exec_unshare_install(task*t,fd_table*files,signal_handlers*handlers){
	fdtable_install(&t->files,files);
	signal_state_handlers_install(t->signals,handlers);
}

int task_exec_unshare(task*t){
	fd_table*files=NULL;
	signal_handlers*handlers=NULL;
	int r;
	if((r=exec_unshare_prepare(t,&files,&handlers))!=0)return r;
	exec_unshare_install(t,files,handlers);
	return 0;
}

/*
 * Whether t shares what would let others reach into a program it runs:
 * its descriptors or its signal handlers with another process, or its
 * address space with threads that go on running the old one.
 */
static bool shares_state_locked(task*t){
	/* Only compared, so no reference: a listed task keeps its signal state, and t its table. */
	signal_handlers*handlers=t->signals?__atomic_load_n(&t->signals->handlers,__ATOMIC_ACQUIRE):NULL;
	bool shared=false;
	list*l;
	/*
	 * Who shares them, living, not how many references there are: a
	 * thread that ended and was joined holds its references until it is
	 * reaped, and would make a process alone look shared.
	 */
	if((l=list_first(sched_tasks)))do{
		container_val(o,l,task,all);
		if(o==t||o->state==TASK_ZOMBIE||o->state==TASK_DEAD)continue;
		signal_handlers*other=o->signals?__atomic_load_n(&o->signals->handlers,__ATOMIC_ACQUIRE):NULL;
		if(o->tgid==t->tgid||(t->fs&&o->fs==t->fs)||(t->files&&o->files==t->files)||(handlers&&other==handlers))shared=true;
	}while(!shared&&(l=list_next(l)));
	return shared;
}

static bool shares_state(task*t){
	bool shared;
	sched_lock_acquire();
	shared=shares_state_locked(t);
	sched_lock_release();
	return shared;
}

/*
 * A set-user-id or set-group-id program runs as its owner or group, unless
 * what it would run in is shared with what goes on as before; the saved
 * ids follow the effective ones either way, as POSIX has it, so a process
 * that gave up root for a while does not hand it to what it runs.
 */
static int exec_prepare_ids(task*t,const exec_image*image,struct security_cred*next){
	sched_lock_acquire();
	struct security_cred old=security_cred_read(t);
	exec_image effective_image=*image;
	uint64_t new_permitted=0;
	bool effective=false;
	bool shared=shares_state_locked(t);
	bool file_caps=image->has_file_caps;
	*next=old;
	if((image->set_uid||image->set_gid)&&shared){
		log_info("task %"FMT_64": %s shares its state, set-id ignored",(int64_t)t->pid,t->name?:"?");
		effective_image.set_uid=effective_image.set_gid=false;
	}else if ((image->set_uid || image->set_gid) && t->no_new_privs){
		log_info("task %" FMT_64
			 ": %s cannot gain privileges, set-id ignored",
			 (int64_t)t->pid, t->name ?: "?");
		effective_image.set_uid=effective_image.set_gid=false;
	}else{
		if(image->set_uid)next->euid=image->uid;
		if(image->set_gid)next->egid=image->gid;
	}
	next->suid=next->euid;
	next->sgid=next->egid;
	int result=security_cred_duplicate(next,&old);
	if(!result){
		result=security_bprm_creds_for_exec(t,&effective_image);
		if(!result){
			if(image->has_setid||image->set_uid||image->set_gid||file_caps)next->ambient=0;
			if(file_caps){
				new_permitted=(next->bounding&image->file_caps.permitted)|
					(next->inheritable&image->file_caps.inheritable);
				effective=image->file_caps.effective;
			}
			if(!(next->securebits&SECBIT_NOROOT)&&
			   !(file_caps&&next->uid&&!next->euid)&&(!next->uid||!next->euid)){
				new_permitted=next->bounding|next->inheritable;
				if(!next->euid)effective=true;
			}
			next->permitted=new_permitted|next->ambient;
			next->effective=effective?next->permitted:next->ambient;
			if(next->no_new_privs||shared){
				next->permitted&=old.permitted;
				next->effective&=next->permitted;
			}
			next->ambient&=next->permitted&next->inheritable;
			next->securebits&=~SECBIT_KEEP_CAPS;
			next->keep_caps=false;
		}
		if(!result)result=security_bprm_creds_from_file(next,&old,&effective_image);
		if(!result)result=security_bprm_check_security(t,&effective_image,next);
		if(result)security_cred_abort(next);
	}
	sched_lock_release();
	return result;
}

// next as the checks take it, asked of a copy of the task that has it already
static int exec_next_cred(const task*t,const struct security_cred*next,perm_cred*cred){
	task*after=malloc(sizeof(*after));
	if(!after)return ENOMEM;
	memcpy(after,t,sizeof(*after));
	security_cred_install(after,next);
	after->cred_security=next->security;
	perm_cred_task(cred,after);
	free(after);
	return 0;
}

int exec_image_cred(const exec_image*image,perm_cred*cred){
	task*t=task_current();
	struct security_cred next={0};
	if(!t||!image||!cred)return EINVAL;
	int r=exec_prepare_ids(t,image,&next);
	if(r)return r;
	r=exec_next_cred(t,&next,cred);
	security_cred_abort(&next);
	return r;
}

static int exec_confirm(const task*t,const exec_image*image,const struct security_cred*next){
	perm_cred cred;
	if(!image->binding||!image->binding->ops||!image->binding->ops->confirm)return 0;
	int r=exec_next_cred(t,next,&cred);
	return r?:image->binding->ops->confirm(image->binding,&cred);
}

static bool exec_set_ids(task*t,const exec_image*image,struct security_cred*next){
	struct security_cred old=security_cred_read(t);
	security_bprm_committing_creds(t);
	security_cred_commit(t,next);
	security_bprm_committed_creds(t);
	t->fsuid=t->euid;
	t->fsgid=t->egid;
	struct security_cred current=security_cred_read(t);
	bool changed=current.euid!=old.euid||current.egid!=old.egid||
		(current.permitted&~old.permitted)!=0;
	bool split=old.euid!=old.uid||old.egid!=old.gid;
	bool secure=image->caps_secure||image->role_secure||
		(current.effective&~old.effective)!=0;
	if(changed||secure)t->pdeath_signal=0;
	return image->nondumpable||image->mm->nondumpable||split||changed;
}

/*
 * Body of a user task, still running in the kernel. It builds the address
 * space, loads the image, and then leaves for user mode.
 */
int user_task_entry(void*arg){
	int r;
	struct security_cred next_creds={0};
	bool creds_ready=false;
	char*task_cmdline=NULL;
	task_environment*old_environ=NULL;
	size_t task_cmdline_len=0;
	exec_image image={0};
	cpu_context context;
	mm_struct*mm=NULL;
	file*root=NULL;
	task*t=task_current();
	user_start_info*info=arg;
	if(unlikely(!t||!info)){
		user_start_info_free(info);
		return -EINVAL;
	}
	if(info->cwd){
		task_set_cwd(t,info->cwd);
		file_unref(info->cwd);
		info->cwd=NULL;
	}
	exec_request request={
		.path=info->path,.argv=info->argv,.envp=info->envp,
		.format=info->format,.context=info->context,
		.file_flags=info->file_flags,
		.format_flags=info->format_flags,
	};
	if(info->prepared){
		image=info->image;
		memzero(&info->image,sizeof(info->image));
		r=0;
	}else if(info->image_file)r=exec_image_prepare_file(info->image_file,&request,&image);
	else r=exec_image_prepare_request(&request,&image);
	if(unlikely(r!=0)){
		log_error("cannot load %s: %s",info->path,strerror(r));
		goto fail;
	}
	r = exec_role_validate(t, &image);
	if (r)
		goto fail;
	if((r=exec_prepare_ids(t,&image,&next_creds)))goto fail;
	creds_ready=true;
	if((r=exec_confirm(t,&image,&next_creds)))goto fail;
	mm=image.mm;
	task_cmdline=flatten_strings(info->argv,&task_cmdline_len);
	if(unlikely(!task_cmdline)){
		r=SETERR(errno?:ENOMEM);
		log_error("cannot preserve the process command line: %s",strerr);
		goto fail;
	}
	// the trampoline a signal handler returns through, one page below the stack
	if(image.type!=EXEC_EFI&&unlikely((r=signal_setup_mm(mm))!=0)){
		log_error("cannot place the signal page: %s",strerror(r));
		goto fail;
	}
	t->user_entry=image.entry;
	t->user_stack=image.stack;
	t->user_tls=0;
#if defined(__aarch64__)
	arch_task_sve_disable(t);
#endif
	t->scope=TASK_USER;
	t->flags=0;
	/*
	 * A process created from scratch has no parent to inherit descriptors
	 * from, so it gets a fresh table with the three standard streams
	 * attached to the console. A forked child never reaches here: it takes
	 * a copy of its parent's table instead.
	 */
	t->files=fdtable_new();
	if(unlikely(!t->files)){
		r=SETERR(ENOMEM);
		log_error("cannot create a descriptor table: %s",strerr);
		goto fail;
	}
	if(info->inherit_stdio){
		for(size_t i=0;i<ARRAY_SIZE(info->stdio);i++)if(info->stdio[i]){
			if((r=fd_install_at(i,info->stdio[i],0))<0){
				r=-r;
				goto fail;
			}
			info->stdio[i]=NULL;
		}
	}else if(unlikely((r=fd_open_std())!=0))log_warn("cannot open the standard streams: %s",strerror(r));
	if(unlikely((r=file_open(NULL,&root,"/",FILE_PATH|FILE_DIR))!=0)){
		log_error("cannot open the filesystem root: %s",strerror(r));
		goto fail;
	}
	file*existing=task_get_root(t);
	if(existing)file_unref(existing);
	else task_set_root(t,root);
	existing=task_get_cwd(t);
	if(existing)file_unref(existing);
	else task_set_cwd(t,root);
	file_unref(root);
	signal_state*signals=signal_state_new();
	if(unlikely(!signals)){
		r=SETERR(ENOMEM);
		log_error("cannot create the signal state: %s",strerr);
		goto fail;
	}
	// from here on it takes signals, which who started it may be waiting for
	__atomic_store_n(&t->signals,signals,__ATOMIC_RELEASE);
	wait_queue_wake_all(&task_child_wait);
	if((r=exec_task_adopt(t,&image)))goto fail;
	log_verb("%s entry 0x%"FMT_HN" stack 0x%"FMT_HN,info->path,image.entry,image.stack);
	sched_lock_acquire();
	mm->nondumpable=exec_set_ids(t,&image,&next_creds);
	t->generation++;
	exec_role_install(t,&image);
	mm->nondumpable|=t->aux_role!=AUX_ROLE_NONE;
	t->mm=mm;
	old_environ=t->environ;
	t->cmdline=task_cmdline,t->cmdline_len=task_cmdline_len;
	t->environ=info->environ;
	info->environ=NULL;
	sched_lock_release();
	task_cmdline=NULL;
	task_environment_put(old_environ);
	mm_dump(mm);
	user_start_info_free(info);
	/*
	 * Install the address space on this cpu before leaving. The scheduler
	 * does this on every switch, but nothing has switched since t->mm was
	 * set, so the first entry has to do it itself.
	 */
	mm_activate(mm);
	arch_task_switch_user_tls(t);
	arch_task_init_context(&context);
	image_context(&context,&image,false);
	exec_task_resume(t,&context);
	arch_user_return(&context);
fail:
	if(creds_ready)security_cred_abort(&next_creds);
	if(t)t->exec_error=r;
	kvfree(task_cmdline);
	if(t&&t->mm==mm)t->mm=NULL;
	exec_image_discard(&image);
	user_start_info_free(info);
	return r;
}

static intn_t task_execve_common(
	const char*path,char*const argv[],char*const envp[],uint32_t file_flags,
	file*opened
){
	int r;
	struct security_cred next_creds={0};
	bool creds_ready=false;
	char*name,*oldname,*cmdline=NULL,*oldcmdline;
	task_environment*environ=NULL,*old_environ=NULL;
	size_t cmdline_len=0;
	const char*base;
	exec_image image={0};
	mm_struct*old,*mm=NULL,*exec_lock_mm=NULL;
	nsproxy*exec_namespaces=NULL;
	fd_table*exec_files=NULL;
	signal_handlers*exec_handlers=NULL;
	task*t=task_current();
	exec_request request={.path=path,.argv=argv,.envp=envp,.file_flags=file_flags};
	if(unlikely(!t||!t->mm||!t->trap_ctx||!path||!path[0])){
		if(opened)file_unref(opened);
		return -EINVAL;
	}
	if(unlikely((r=mutex_lock(&t->mm->exec_lock))!=0)){
		if(r==EINTR)syscall_restart_mark(SYSCALL_RESTART_NOINTR);
		if(opened)file_unref(opened);
		return -r;
	}
	exec_lock_mm=t->mm;
	/*
	 * Decided before the image is loaded and before its threads end: what it
	 * is told of its ids is what it gets, and an image run in a process that
	 * shared its state is not given ids it would not have had.
	 */
	request.no_set_id=shares_state(t);
	if (opened)
		r = exec_image_prepare_file(opened, &request, &image);
	else
		r = exec_image_prepare_request(&request, &image);
	if (opened) {
		file_unref(opened);
		opened = NULL;
	}
	if(unlikely(r!=0))goto fail;
	r = exec_role_validate(t, &image);
	if (r)
		goto fail;
	if((r=exec_prepare_ids(t,&image,&next_creds)))goto fail;
	creds_ready=true;
	if((r=exec_confirm(t,&image,&next_creds)))goto fail;
	mm=image.mm;
	if(image.type!=EXEC_EFI&&unlikely((r=signal_setup_mm(mm))!=0))goto fail;
	cmdline=flatten_strings(argv,&cmdline_len);
	if(unlikely(!cmdline)){
		r=SETERR(errno?:ENOMEM);
		goto fail;
	}
	environ=task_environment_new(envp);
	if(unlikely(!environ)){
		r=SETERR(errno?:ENOMEM);
		goto fail;
	}
	base=strrchr(path,'/');
	base=base&&base[1]?base+1:path;
	name=strndup(base,TASK_COMM_LEN-1);
	if(unlikely(!name)){
		r=SETERR(ENOMEM);
		goto fail;
	}
	if((r=exec_task_adopt(t,&image))){
		free(name);
		goto fail;
	}
	if((r=exec_unshare_prepare(t,&exec_files,&exec_handlers))!=0){
		exec_task_release(t);
		free(name);
		goto fail;
	}
	if((r=nsproxy_exec(t->nsproxy,&exec_namespaces))!=0){
		exec_unshare_discard(exec_files,exec_handlers);
		exec_task_release(t);
		free(name);
		goto fail;
	}
	signal_state_handlers_install(t->signals,exec_handlers);
	futex_task_exit(t);
	/*
	 * The other threads of this process are in the address space it is about
	 * to replace and have to be gone before it changes, as Linux's
	 * de_thread() has it. This fails only when the process is ending, and is
	 * the last thing that can.
	 */
	if((r=task_exec_kill_threads(t))){
		exec_unshare_discard(exec_files,NULL);
		exec_task_release(t);
		free(name);
		goto fail;
	}
	/* Only now: the threads that are gone no longer share the descriptors. */
	fdtable_install(&t->files,exec_files);
	task_nsproxy_install(t,exec_namespaces);
	exec_namespaces=NULL;
	// the new image runs with the ids it is given, now that the others are gone
	sched_lock_acquire();
	mm->nondumpable=exec_set_ids(t,&image,&next_creds);
	t->generation++;
	t->exec_id++;
	exec_role_install(t,&image);
	mm->nondumpable|=t->aux_role!=AUX_ROLE_NONE;
	old=t->mm;
	t->mm=mm;
	oldname=t->name;
	t->name=name;
	oldcmdline=t->cmdline;
	t->cmdline=cmdline,t->cmdline_len=cmdline_len;
	old_environ=t->environ;
	t->environ=environ;
	sched_lock_release();
	mutex_unlock(&exec_lock_mm->exec_lock);
	exec_lock_mm=NULL;
	t->user_entry=image.entry;
	t->user_stack=image.stack;
	t->user_tls=0;
#if defined(__aarch64__)
	arch_task_sve_disable(t);
#endif
	free(oldname);
	kvfree(oldcmdline);
	task_environment_put(old_environ);
	fdtable_close_exec(t->files);
	signal_state_exec(t->signals);
	/* The exec syscall returns into the new image, not to its old caller. */
	image_context(t->trap_ctx,&image,true);
	mm_activate(mm);
	arch_task_switch_user_tls(t);
	mm_unref(old);
	sched_lock_acquire();
	t->vfork_exec_done=true;
	wait_queue_wake_all_locked(&t->vfork);
	sched_lock_release();
	log_verbose("task %"FMT_64" exec %s at 0x%"FMT_HN,(int64_t)t->pid,path,image.entry);
	task_notify(TASK_EVENT_CHANGE,t);
	task_notify(TASK_EVENT_EXEC,t);
#if defined(__aarch64__)
	return image.type==EXEC_EFI?(intn_t)image.args[0]:0;
#else
	return (intn_t)image.args[0];
#endif
fail:
	if(creds_ready)security_cred_abort(&next_creds);
	if(exec_lock_mm)mutex_unlock(&exec_lock_mm->exec_lock);
	nsproxy_put(exec_namespaces);
	kvfree(cmdline);
	task_environment_put(environ);
	exec_image_discard(&image);
	return -r;
}

intn_t task_execve(
	const char*path,char*const argv[],char*const envp[],uint32_t file_flags
){
	return task_execve_common(path,argv,envp,file_flags,NULL);
}

intn_t task_execve_file(
	file*file,const char*path,
	char*const argv[],char*const envp[],uint32_t file_flags
){
	if(!file)return -EBADF;
	return task_execve_common(path,argv,envp,file_flags,file);
}
