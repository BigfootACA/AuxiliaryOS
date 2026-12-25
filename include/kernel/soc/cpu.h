#ifndef _KERNEL_DRIVER_CPU_H
#define _KERNEL_DRIVER_CPU_H
#ifndef _ASM_FILE
#include<kernel/task/task.h>
#endif
#define CPU_STATUS_INVALID  0x00
#define CPU_STATUS_STOPPED  0x01
#define CPU_STATUS_STARTING 0x02
#define CPU_STATUS_RUNNING  0x03
#define CPU_STATUS_FAILED   0x04
#define CPU_STATUS_SUSPEND  0x05
/* The IPI API addresses one 64-bit logical CPU mask. */
#define CPU_MAX_COUNT U(64)
#if !defined(_ASM_FILE)
typedef struct cpu cpu;
typedef struct cpu_ops cpu_ops;
struct cpu_powerdown;
typedef enum cpu_status cpu_status;
enum cpu_status{
	CPU_INVALID  = CPU_STATUS_INVALID,
	CPU_STOPPED  = CPU_STATUS_STOPPED,
	CPU_STARTING = CPU_STATUS_STARTING,
	CPU_RUNNING  = CPU_STATUS_RUNNING,
	CPU_FAILED   = CPU_STATUS_FAILED,
	CPU_SUSPEND  = CPU_STATUS_SUSPEND,
};
extern void cpus_init_boot(void);
extern void cpus_init_secondary(cpu*cpu);
extern int cpus_probe_fdt(void);
extern int cpus_start_all(void);
/* Acknowledge secondary startup, then notify listeners from the caller's context. */
extern int cpu_start(cpu*c);
extern cpu_ops*cpu_ops_lookup(const char*name);
#if defined(PAGE_SIZE)
extern cpu *cpus_phys_map[PAGE_SIZE / sizeof(cpu *)] cdecl_attr(aligned(PAGE_SIZE));
extern cpu *cpus_virt_map[PAGE_SIZE / sizeof(cpu *)] cdecl_attr(aligned(PAGE_SIZE));
extern cpu*cpu_get_current(void);
extern cpu*arch_get_cpu_pointer(void);
extern void arch_set_cpu_pointer(cpu*c);
extern void cpu_atomic_enter(void);
extern void cpu_atomic_exit(void);
#if defined(HAVE_uintn_t)
extern cpu*cpu_get_by_id(uintn_t cpu_id,cpu**map);
extern cpu*cpus_alloc_cpu(uintn_t cpu_id);
#endif
#if defined(HAVE_size_t)
extern int cpu_alloc_stack(cpu*cpu,size_t length);
extern int cpu_set_stack(cpu*cpu,void*stack,size_t length);
#endif
#endif
struct cpu_ops{
	char name[40];
	int(*cpu_init)(cpu*);
	int(*cpu_on)(cpu*);
	int(*cpu_off)(cpu*);
	/* Snapshot everything needed for irreversible local shutdown. */
	int(*prepare_powerdown)(cpu*,struct cpu_powerdown*);
};
#if defined(HAVE_size_t)&&defined(HAVE_uintn_t)
struct cpu{
	uintn_t index;
	void*stack_virt_start;
	void*stack_phys_start;
	void*stack_virt_mem;
	void*stack_phys_mem;
	size_t stack_size;
	uint64_t cpu_id;
	cpu_status status;
	task*task;
	runnable_t*todo;
	/* Lowest address of the stack in use, NULL while it is not known. */
	void*stack_limit;
	/* That of the stack a task switch is about to move to. */
	void*stack_next_limit;
	#if defined(HAVE_of_node)
	of_node of;
	#else
	char of[24];
	#endif
	char ops[40];
	/* The frame an interrupt being handled here broke into, NULL outside one: where a profiler's sample was. */
	struct cpu_context*irq_frame;
	/* Spinlocks and irq_save() sections open on this CPU: nonzero means the code here must not block. */
	unsigned atomic_depth;
	/* Spinlocks held by the current task. */
	unsigned spinlock_depth;
	/* Explicit irq_save() sections open on this CPU. */
	unsigned irq_save_depth;
	/* Published NUMA node for lock-free scheduler placement. */
	int numa_nid;
};
#define HAVE_cpu
#endif
#endif
#if __SIZEOF_POINTER__ == 4
#define CPU_OFF_INDEX            0x00
#define CPU_LEN_INDEX            0x04
#define CPU_OFF_STACK_VIRT_START 0x04
#define CPU_LEN_STACK_VIRT_START 0x04
#define CPU_OFF_STACK_PHYS_START 0x08
#define CPU_LEN_STACK_PHYS_START 0x04
#define CPU_OFF_STACK_VIRT_MEM   0x0C
#define CPU_LEN_STACK_VIRT_MEM   0x04
#define CPU_OFF_STACK_PHYS_MEM   0x10
#define CPU_LEN_STACK_PHYS_MEM   0x04
#define CPU_OFF_STACK_SIZE       0x14
#define CPU_LEN_STACK_SIZE       0x04
#define CPU_OFF_CPU_ID           0x18
#define CPU_LEN_CPU_ID           0x08
#define CPU_OFF_STATUS           0x20
#define CPU_LEN_STATUS           0x04
#define CPU_OFF_TASK             0x24
#define CPU_OFF_STACK_LIMIT      0x2C
#define CPU_OFF_STACK_NEXT_LIMIT 0x30
#elif __SIZEOF_POINTER__ == 8
#define CPU_OFF_INDEX            0x00
#define CPU_LEN_INDEX            0x08
#define CPU_OFF_STACK_VIRT_START 0x08
#define CPU_LEN_STACK_VIRT_START 0x08
#define CPU_OFF_STACK_PHYS_START 0x10
#define CPU_LEN_STACK_PHYS_START 0x08
#define CPU_OFF_STACK_VIRT_MEM   0x18
#define CPU_LEN_STACK_VIRT_MEM   0x08
#define CPU_OFF_STACK_PHYS_MEM   0x20
#define CPU_LEN_STACK_PHYS_MEM   0x08
#define CPU_OFF_STACK_SIZE       0x28
#define CPU_LEN_STACK_SIZE       0x08
#define CPU_OFF_CPU_ID           0x30
#define CPU_LEN_CPU_ID           0x08
#define CPU_OFF_STATUS           0x38
#define CPU_LEN_STATUS           0x04
#define CPU_OFF_TASK             0x40
#define CPU_OFF_STACK_LIMIT      0x50
#define CPU_OFF_STACK_NEXT_LIMIT 0x58
#else
#error unsupported pointer size
#endif
#if !defined(_ASM_FILE)&&defined(HAVE_cpu)&&defined(offsetof)&&defined(static_assert)
static_assert(offsetof(cpu,index)            == CPU_OFF_INDEX,            "cpu.index offset mismatch");
static_assert(offsetof(cpu,stack_virt_start) == CPU_OFF_STACK_VIRT_START, "cpu.stack_virt_start offset mismatch");
static_assert(offsetof(cpu,stack_phys_start) == CPU_OFF_STACK_PHYS_START, "cpu.stack_phys_start offset mismatch");
static_assert(offsetof(cpu,stack_virt_mem)   == CPU_OFF_STACK_VIRT_MEM,   "cpu.stack_virt_mem offset mismatch");
static_assert(offsetof(cpu,stack_phys_mem)   == CPU_OFF_STACK_PHYS_MEM,   "cpu.stack_phys_mem offset mismatch");
static_assert(offsetof(cpu,stack_size)       == CPU_OFF_STACK_SIZE,       "cpu.stack_size offset mismatch");
static_assert(offsetof(cpu,status)           == CPU_OFF_STATUS,           "cpu.status offset mismatch");
static_assert(offsetof(cpu,task)             == CPU_OFF_TASK,             "cpu.task offset mismatch");
static_assert(offsetof(cpu,stack_limit)      == CPU_OFF_STACK_LIMIT,      "cpu.stack_limit offset mismatch");
static_assert(offsetof(cpu,stack_next_limit) == CPU_OFF_STACK_NEXT_LIMIT, "cpu.stack_next_limit offset mismatch");
static_assert(offsetof(cpu,cpu_id)          == CPU_OFF_CPU_ID,           "cpu.cpu_id offset mismatch");
#endif
#if defined(INITDATA)
#define REGISTER_CPU_ONLINE(_func) INITDATA(_func,INITDATA_CPU_ONLINE,_func)
#define REGISTER_CPU_OPS(_key) \
	static const cpu_ops cpu_ops_##_key;\
	INITDATA(cpu_ops_##_key,INITDATA_CPU_OPS,&cpu_ops_##_key);\
	static const cpu_ops cpu_ops_##_key=
#endif
#endif
