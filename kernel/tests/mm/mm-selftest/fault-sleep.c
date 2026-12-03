/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include "mm-selftest-private.h"

#include<kernel/core/irq.h>
#include<kernel/task/signal.h>

extern void user_context_exec(cpu_context*context,uintn_t entry,uintn_t stack);

#if defined(__aarch64__)||defined(__x86_64__)||(defined(__riscv)&&__riscv_xlen==64)
static bool fault_check(bool ok,const char*what){
	check(ok,what);
	return ok;
}

typedef struct fault_sleep_fixture{
	mm_struct*mm;
	cpu_context context;
	completion entered,release;
	bool user_exception,unlocked,handed_off,resumed;
	bool irq_masked;
	unsigned reads;
}fault_sleep_fixture;

static __attribute__((noinline)) int fault_read(file*handle,void*buffer,size_t length,size_t*done,off_t*position){
	fault_sleep_fixture*fixture=handle->private;
	task*current=task_current();
	off_t offset=file_io_offset(handle,position);
	fixture->irq_masked=!irq_enabled();
	might_sleep();
	fixture->user_exception=current&&current->scope==TASK_USER&&current->user_frame;
	fixture->unlocked=spinlock_trylock(&fixture->mm->lock)==0;
	if(fixture->unlocked)spinlock_unlock(&fixture->mm->lock);
	fixture->reads++;
	complete(&fixture->entered);
	if(wait_for_completion_timeout(&fixture->release,2000))return ETIMEDOUT;
	fixture->resumed=fixture->handed_off;
	if(offset<0||(uint64_t)offset>=PAGE_SIZE)return EIO;
	*done=MIN(length,PAGE_SIZE-(size_t)offset);
	memset(buffer,0x5a,*done);
	file_io_advance(handle,position,*done);
	return 0;
}

static int fault_size(file*handle,size_t*size){
	(void)handle;
	*size=PAGE_SIZE;
	return 0;
}

static const file_operations fault_ops={.read=fault_read,.get_size=fault_size,.positional_io=true};

static int fault_user_entry(void*arg){
	fault_sleep_fixture*fixture=arg;
	task*current=task_current();
	current->scope=TASK_USER;
	current->mm=mm_ref(fixture->mm);
	if(!(current->signals=signal_state_new()))return ENOMEM;
	mm_activate(current->mm);
	arch_task_switch_user_tls(current);
	arch_user_return(&fixture->context);
}

__attribute__((noinline)) void test_user_fault_sleep_context(void){
#if defined(__aarch64__)
	const char*architecture="arm64";
	const uint32_t program[]={0xd2a60001,0x39400020,0xd2800ba8,0xd4000001};
#elif defined(__x86_64__)
	const char*architecture="x86_64";
	const uint8_t program[]={0xb8,0,0,0,0x30,0x0f,0xb6,0x38,0xb8,60,0,0,0,0x0f,0x05};
#else
	const char*architecture="riscv64";
	const uint32_t program[]={0x300005b7,0x0005c503,0x05d00893,0x00000073};
#endif
	fault_sleep_fixture*fixture=zalloc(sizeof(*fixture));
	size_t failures_before=failed;
	file*backing=file_new();
	task*child=NULL;
	unsigned before;
	int code=-1;
	if(!fault_check(fixture&&backing,"allocate a real user fault sleep fixture"))goto out;
	if(!fault_check((fixture->mm=mm_new())!=NULL,"allocate the faulting process address space"))goto out;
	backing->type=FILE_NORMAL,backing->flags=FILE_READ;
	backing->ops=&fault_ops,backing->private=fixture;
	completion_init(&fixture->entered,"user-file-fault-entered");
	completion_init(&fixture->release,"user-file-fault-release");
	if(!fault_check(!mm_map_area(fixture->mm,0x30000000,PAGE_SIZE,VM_READ,VM_PRIVATE,backing,0)&&
		!mm_map_area(fixture->mm,0x31000000,PAGE_SIZE,VM_READ|VM_WRITE|VM_EXEC,VM_PRIVATE|VM_ANON,NULL,0)&&
		!mm_map_area(fixture->mm,0x32000000,PAGE_SIZE,VM_READ|VM_WRITE,VM_PRIVATE|VM_ANON,NULL,0)&&
		!mm_write_user(fixture->mm,0x31000000,program,sizeof(program)),
		"map a nonresident file and an executable userspace load/exit probe"))goto out;
	before=might_sleep_warning_count();
	log_debug("file fault sleep probe: locked");
	spinlock_lock(&fixture->mm->lock);
	might_sleep();
	spinlock_unlock(&fixture->mm->lock);
	log_debug("file fault sleep probe: unlocked");
#if defined(CONFIG_DEBUG_ATOMIC_SLEEP)
	check(might_sleep_warning_count()==before+1,"locked-I/O context warns exactly once");
#else
	check(might_sleep_warning_count()==before,"disabled detector leaves the locked-I/O control quiet");
#endif
	arch_task_init_context(&fixture->context);
	user_context_exec(&fixture->context,0x31000000,0x32000000+PAGE_SIZE-16);
	before=might_sleep_warning_count();
	child=task_create_ex("user-file-fault",fault_user_entry,fixture,TASK_PRIORITY_DEFAULT,false);
	if(!fault_check(child!=NULL,"create the userspace fault probe"))goto out;
	if(task_start(child)){task_free(child);child=NULL;check(false,"start the user fault probe");goto out;}
	if(fault_check(!wait_for_completion_timeout(&fixture->entered,2000),"real exception reaches the blocking file reader")){
		check(fixture->user_exception&&fixture->unlocked&&fixture->irq_masked,
			"IRQ-masked user exception drops mm->lock before file I/O");
		bool lock_free=spinlock_trylock(&fixture->mm->lock)==0;
		check(lock_free&&!fixture->resumed,"another task runs and acquires mm->lock while the fault waits");
		if(lock_free)spinlock_unlock(&fixture->mm->lock);
		fixture->handed_off=true;
	}
	complete(&fixture->release);
	check(!task_join(child,&code)&&code==0x5a&&fixture->resumed&&fixture->reads==1,
		"fault resumes the user load with correct file data and exits");
	child=NULL;
	check(might_sleep_warning_count()==before,"sleeping in a real user fault produces no atomic warning");
	if(failed==failures_before)
		log_info("real user file fault sleep/handoff/resumption verified on %s",architecture);
out:
	if(child){complete_all(&fixture->release);task_join(child,NULL);}
	file_unref(backing);
	if(fixture){mm_unref(fixture->mm);free(fixture);}
}
#else
void test_user_fault_sleep_context(void){
	log_info("user fault sleep proof requires arm64, x86_64 or riscv64");
}
#endif
