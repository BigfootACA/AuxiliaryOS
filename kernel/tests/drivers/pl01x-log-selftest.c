/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "pl01x-log-test"
#include<defines.h>
#include<errno.h>
#include<libfdt.h>
#include<stdio.h>
#include<string.h>
#include<kernel/core/driver.h>
#include<kernel/core/fdt.h>
#include<kernel/core/cmdline.h>
#include<kernel/core/boot.h>
#include<kernel/core/kernel.h>
#include<kernel/core/log.h>
#include<kernel/core/of.h>
#include<kernel/core/panic.h>
#include<kernel/core/spinlock.h>
#include<kernel/firmware/acpi-input.h>
#include<kernel/soc/cpu.h>
#include<kernel/task/handoff.h>
#include<kernel/task/task-api.h>
#include<kernel/tests/selftest.h>
#include<kernel/time/timer.h>
#include<platform.h>
#include"../../drivers/serial/pl01x-private.h"

static device pl01x_test_dev;
static struct pl01x_port pl01x_test_port;
static uint32_t pl01x_test_regs[64];
static struct acpi_device pl01x_test_acpi;
static struct acpi_serial_info pl01x_test_pnp;
static device_mem pl01x_test_mem;
static uint64_t pl01x_dt_storage[1024];
static unsigned passed,failed;

struct pl01x_panic_state{
	volatile bool ready,go,stop,done,violation;
};
static struct pl01x_panic_state pl01x_panic_state;

struct pl01x_lock_state{
	volatile bool ready,stop,done,timed_out;
	uint64_t max_ticks;
};
struct pl01x_panic_transition_state{
	volatile bool ready,begin,triggered,stop,done,armed,observed_wait,observed_abort;
	volatile bool forced_release;
	bool use_panic_stop;
	ssize_t result;
	size_t length;
	char marker[64];
};
struct pl01x_handoff_state{
	volatile bool ready,done;
	unsigned updates;
	uint64_t hold_ticks;
};
struct pl01x_uart_state{
	volatile bool ready,stop,done,stalled,resume,recovered;
	volatile unsigned stall_after;
	unsigned delay_ms;
	unsigned captured;
	char buffer[512];
};
struct pl01x_writer_state{
	unsigned index;
	device*dev;
	volatile bool done;
	ssize_t result;
};
struct pl01x_baud_state{
	volatile bool entered,done;
	int result;
};
#define PL01X_TEST_DR_EMPTY 0xffffffffU
#define PL01X_TEST_WRITERS  4U
static struct pl01x_lock_state pl01x_lock_state;
static struct pl01x_panic_transition_state pl01x_panic_transition_state;
static struct pl01x_handoff_state pl01x_handoff_state;
static struct pl01x_uart_state pl01x_uart_state;
static struct pl01x_writer_state pl01x_writers[PL01X_TEST_WRITERS];
static struct pl01x_baud_state pl01x_baud_state;
static volatile bool pl01x_writers_go,pl01x_writers_abort;
static volatile unsigned pl01x_writers_ready,pl01x_writers_active;
static volatile unsigned pl01x_writers_call_ready;
static volatile unsigned pl01x_writers_max_active;
static const char*const pl01x_writer_lines[PL01X_TEST_WRITERS]={
	"PL01X-NWRITER-0\r\n"
	"................................................................"
	"................................................................\r\n",
	"PL01X-NWRITER-1\r\n"
	"................................................................"
	"................................................................\r\n",
	"PL01X-NWRITER-2\r\n"
	"................................................................"
	"................................................................\r\n",
	"PL01X-NWRITER-3\r\n"
	"................................................................"
	"................................................................\r\n",
};

static void pl01x_line_deadline_check(int target);
static void pl01x_drain_deadline_checks(void);

static bool check(bool ok,const char*message){
	if(ok)passed++;
	else failed++,log_error("FAIL: %s",message);
	return ok;
}

static void reset_port(uint32_t cr,uint32_t fr){
	memset(&pl01x_test_port,0,sizeof(pl01x_test_port));
	memset(&pl01x_test_dev,0,sizeof(pl01x_test_dev));
	memset(pl01x_test_regs,0,sizeof(pl01x_test_regs));
	pl01x_test_port.base=(uintn_t)(uintptr_t)pl01x_test_regs;
	pl01x_test_port.pl011=true;
	pl01x_test_port.mem32=true;
	pl01x_test_port.cr_valid=true;
	pl01x_test_port.fifo_depth=PL01X_FIFO_OLD;
	pl01x_test_port.baud_rate=115200U;
	pl01x_test_port.counter_frequency=pl01x_counter_frequency();
	spinlock_init(&pl01x_test_port.tx_lock);
	spinlock_init(&pl01x_test_port.control_lock);
	spinlock_init(&pl01x_test_port.rx_lock);
	spinlock_init(&pl01x_test_dev.lock);
	spinlock_init(&pl01x_test_dev.tx_lock);
	mutex_init(&pl01x_test_port.configuration_lock,"pl01x-log-test");
	strlcpy(pl01x_test_dev.id,"pl01x-log-selftest",sizeof(pl01x_test_dev.id));
	pl01x_test_dev.data=&pl01x_test_port;
	pl01x_test_regs[UART011_CR/4]=cr;
	pl01x_test_regs[UART011_LCRH/4]=3U<<UART01X_LCRH_WLEN_SHIFT;
	pl01x_test_regs[UART01X_FR/4]=fr;
}

static void fake_acpi(uint32_t ib,uint32_t fb,uint32_t baud){
	pl01x_test_pnp=(struct acpi_serial_info){
		.interface_type=0x03U,
		.uart_clock=24000000U,
		.size=sizeof(uint32_t),
		.valid=true,
	};
	pl01x_test_acpi=(struct acpi_device){.data=&pl01x_test_pnp};
	pl01x_test_dev.acpi=&pl01x_test_acpi;
	pl01x_test_port.baud_rate=baud;
	pl01x_test_regs[UART011_CR/4]=UART01X_CR_UARTEN|UART011_CR_TXE;
	pl01x_test_regs[UART011_IBRD/4]=ib;
	pl01x_test_regs[UART011_FBRD/4]=fb;
}

static void dt_regs(uint32_t ib,uint32_t fb,uint32_t fr){
	memset(pl01x_test_regs,0,sizeof(pl01x_test_regs));
	pl01x_test_regs[UART011_CR/4]=UART01X_CR_UARTEN|UART011_CR_TXE;
	pl01x_test_regs[UART011_LCRH/4]=UART01X_LCRH_FEN|
		((8U-5U)<<UART01X_LCRH_WLEN_SHIFT);
	pl01x_test_regs[UART011_IBRD/4]=ib;
	pl01x_test_regs[UART011_FBRD/4]=fb;
	pl01x_test_regs[UART01X_FR/4]=fr;
}

static bool pl01x_dt_build(fdt*tree_out,bool clock_frequency,
	bool clock_provider,uint32_t reg_width,int*node_out){
	fdt tree=(fdt)pl01x_dt_storage;
	memset(pl01x_dt_storage,0,sizeof(pl01x_dt_storage));
	if(fdt_create_empty_tree(tree,sizeof(pl01x_dt_storage)))return false;
	if(fdt_setprop_u32(tree,0,"#address-cells",1U)||
		fdt_setprop_u32(tree,0,"#size-cells",1U))return false;
	int node=fdt_add_subnode(tree,0,"uart@9000000");
	if(node<0||
		fdt_setprop_string(tree,node,"compatible","arm,pl011")||
		fdt_setprop_u32(tree,node,"current-speed",100U)||
		fdt_setprop_u32(tree,node,"fifo-size",PL01X_FIFO_OLD)||
		fdt_setprop_u32(tree,node,"reg-io-width",reg_width))return false;
	if(clock_frequency&&fdt_setprop_u32(tree,node,"clock-frequency",24000000U))
		return false;
	if(clock_provider){
		int provider=fdt_add_subnode(tree,0,"clk");
		fdt32_t clocks[2]={cpu_to_fdt32(0x1234U),cpu_to_fdt32(0U)};
		if(provider<0||
			fdt_setprop_u32(tree,provider,"phandle",0x1234U)||
			fdt_setprop_u32(tree,provider,"#clock-cells",1U)||
			fdt_setprop_string(tree,node,"clock-names","uartclk")||
			fdt_setprop(tree,node,"clocks",clocks,sizeof(clocks)))return false;
	}
	*tree_out=tree;
	*node_out=node;
	return true;
}

static int pl01x_acpi_probe_seed(const driver*drv,uint8_t interface_type,
	uint32_t size,uint32_t baud,uint32_t cr,uint32_t lcr,uint32_t ib,uint32_t fb){
	reset_port(cr,UART01X_FR_TXFE|UART01X_FR_RXFE);
	pl01x_test_regs[UART011_LCRH/4]=lcr;
	pl01x_test_regs[UART011_IBRD/4]=ib;
	pl01x_test_regs[UART011_FBRD/4]=fb;
	memset(&pl01x_test_mem,0,sizeof(pl01x_test_mem));
	pl01x_test_mem.base=pl01x_test_mem.real=(uint64_t)(uintptr_t)pl01x_test_regs;
	pl01x_test_mem.length=PL011_REG_END;
	pl01x_test_dev.res=&pl01x_test_mem;
	pl01x_test_dev.driver=drv;
	pl01x_test_dev.probe_running=true;
	pl01x_test_pnp=(struct acpi_serial_info){
		.interface_type=interface_type,
		.baud=baud,
		.uart_clock=24000000U,
		.size=size,
		.valid=true,
	};
	pl01x_test_acpi=(struct acpi_device){.data=&pl01x_test_pnp};
	pl01x_test_dev.acpi=&pl01x_test_acpi;
	int result=drv->probe(&pl01x_test_dev);
	pl01x_test_dev.probe_running=false;
	return result;
}

static int pl01x_acpi_probe(const driver*drv,uint8_t interface_type,uint32_t size){
	return pl01x_acpi_probe_seed(drv,interface_type,size,0,
		UART01X_CR_UARTEN|UART011_CR_TXE,
		3U<<UART01X_LCRH_WLEN_SHIFT,0,0);
}

static fdt pl01x_timer_tree_build(fdt*tree_out,uint32_t frequency){
	fdt tree=(fdt)pl01x_dt_storage;
	memset(pl01x_dt_storage,0,sizeof(pl01x_dt_storage));
	if(fdt_create_empty_tree(tree,sizeof(pl01x_dt_storage)))return NULL;
	int node=fdt_add_subnode(tree,0,"timer");
	if(node<0||
		fdt_setprop_string(tree,node,"compatible","arm,armv8-timer")||
		fdt_setprop_u32(tree,node,"clock-frequency",frequency))return NULL;
	*tree_out=tree;
	return tree;
}

static of_match*pl01x_pl011_match(const driver*drv){
	if(!drv||!drv->of)return NULL;
	for(of_match*match=drv->of;match->compatible;match++)
		if(!strcmp(match->compatible,"arm,pl011"))return match;
	return NULL;
}

static int pl01x_dt_probe(fdt*tree,int node,const driver*drv){
	reset_port(UART01X_CR_UARTEN|UART011_CR_TXE,
		UART01X_FR_TXFE|UART01X_FR_RXFE);
	dt_regs(15000U,0U,UART01X_FR_TXFE|UART01X_FR_RXFE);
	memset(&pl01x_test_mem,0,sizeof(pl01x_test_mem));
	pl01x_test_mem.base=pl01x_test_mem.real=(uint64_t)(uintptr_t)pl01x_test_regs;
	pl01x_test_mem.length=PL011_REG_END;
	pl01x_test_dev.res=&pl01x_test_mem;
	pl01x_test_dev.driver=drv;
	pl01x_test_dev.probe_running=true;
	pl01x_test_dev.of=(of_node){
		.match=pl01x_pl011_match(drv),
		.fdt=tree,
		.node=node,
	};
	return drv->probe(&pl01x_test_dev);
}

static int pl01x_panic_worker(void*arg){
	struct pl01x_panic_state*state=arg;
	uint32_t first=0;
	__atomic_store_n(&state->ready,true,__ATOMIC_RELEASE);
	while(!__atomic_load_n(&state->go,__ATOMIC_ACQUIRE)){
		if(__atomic_load_n(&state->stop,__ATOMIC_ACQUIRE))goto out;
		cpu_relax();
	}
	for(unsigned i=0;i<10000000&&!first;i++){
		if(__atomic_load_n(&state->stop,__ATOMIC_ACQUIRE))goto out;
		first=__atomic_load_n(&pl01x_test_regs[UART01X_DR/4],__ATOMIC_ACQUIRE);
		if(!first)cpu_relax();
	}
	if(first!='p'){
		__atomic_store_n(&state->violation,true,__ATOMIC_RELEASE);
	}else for(unsigned i=0;i<200000;i++){
		if(__atomic_load_n(&state->stop,__ATOMIC_ACQUIRE))goto out;
		if(__atomic_load_n(&pl01x_test_regs[UART01X_DR/4],__ATOMIC_ACQUIRE)!='p'){
			__atomic_store_n(&state->violation,true,__ATOMIC_RELEASE);
			break;
		}
		cpu_relax();
	}
	__atomic_store_n(&pl01x_test_regs[UART01X_FR/4],
		UART01X_FR_TXFE,__ATOMIC_RELEASE);
out:
	__atomic_store_n(&state->done,true,__ATOMIC_RELEASE);
	return 0;
}

static int pl01x_other_cpu(void){
	cpu*current=cpu_get_current();
	unsigned self=current?(unsigned)current->index:(unsigned)cpu_get_number();
	for(unsigned i=0;i<ARRAYLEN(cpus_virt_map);i++){
		cpu*c=cpus_virt_map[i];
		if(c&&c->status==CPU_RUNNING&&i!=self)return (int)i;
	}
	return -1;
}

static int pl01x_pin_current_cpu(void){
	cpu*current=cpu_get_current();
	task*self=task_current();
	int index=current?(int)current->index:(int)cpu_get_number();
	if(self&&index>=0)(void)task_bind_cpu(self,index);
	return index;
}

static void pl01x_unpin_current_cpu(int index){
	task*self=task_current();
	(void)index;
	if(self)(void)task_bind_cpu(self,-1);
}

static device*pl01x_boot_device(void){
	size_t count=0;
	device**devices=device_bus_snapshot(&count);
	device*found=NULL;
	if(!devices)return NULL;
	for(size_t i=0;i<count;i++){
		device*dev=devices[i];
		if(dev&&dev->driver&&!strcmp(dev->driver->id,"arm-pl01x")){
			found=dev;
			break;
		}
	}
	device_bus_snapshot_put(devices,count);
	return found;
}

static device*pl01x_boot_console_device(void){
	size_t count=0;
	device**devices=device_bus_snapshot(&count);
	device*found=NULL;
	if(!devices)return NULL;
	for(size_t i=0;i<count;i++){
		device*dev=devices[i];
		if(dev&&dev->driver&&dev->status==DEVICE_STARTED&&
			!strcmp(dev->driver->id,"arm-pl01x")&&
			boot_serial_console_selected(dev)){
			found=dev;
			break;
		}
	}
	device_bus_snapshot_put(devices,count);
	return found;
}

static uint64_t pl01x_test_counter_read(void){
#if defined(__aarch64__)
	return arm_read_cntpct();
#else
	return timer_read_tick();
#endif
}

static void pl01x_test_tx_owner_set(void){
	cpu*c=cpu_get_current();
	__atomic_store_n(&pl01x_test_port.tx_lock.cpu,
		c?c->index:UINTN_MAX,__ATOMIC_RELEASE);
}

static void pl01x_test_tx_owner_clear(void){
	__atomic_store_n(&pl01x_test_port.tx_lock.cpu,
		UINTN_MAX,__ATOMIC_RELEASE);
}

static uint64_t pl01x_test_ms_ticks(uint64_t ms){
	uint64_t frequency=pl01x_counter_frequency();
	if(!frequency)return 0;
	if(ms>(UINT64_MAX-999U)/frequency)return UINT64_MAX;
	return (frequency*ms+999U)/1000U;
}

static int pl01x_lock_worker(void*arg){
	struct pl01x_lock_state*state=arg;
	uintn_t flags=spinlock_lock_irqsave(&pl01x_test_port.tx_lock);
	pl01x_test_tx_owner_set();
	uint64_t now=pl01x_test_counter_read();
	uint64_t release_at=now+state->max_ticks;
	__atomic_store_n(&state->ready,true,__ATOMIC_RELEASE);
	while(!__atomic_load_n(&state->stop,__ATOMIC_ACQUIRE)&&
		(!state->max_ticks||pl01x_test_counter_read()<release_at))
		cpu_relax();
	__atomic_store_n(&state->timed_out,
		!__atomic_load_n(&state->stop,__ATOMIC_ACQUIRE)&&
		state->max_ticks&&pl01x_test_counter_read()>=release_at,
		__ATOMIC_RELEASE);
	pl01x_test_tx_unlock_irqrestore(&pl01x_test_port,flags);
	__atomic_store_n(&state->done,true,__ATOMIC_RELEASE);
	return 0;
}

static bool pl01x_start_lock_worker(uint64_t max_ticks,int target){
	task*worker;
	memset(&pl01x_lock_state,0,sizeof(pl01x_lock_state));
	pl01x_lock_state.max_ticks=max_ticks;
	worker=task_create_kernel_ex("pl01x-lock-worker",pl01x_lock_worker,
		&pl01x_lock_state,TASK_PRIORITY_DEFAULT,true);
	if(!worker||task_bind_cpu(worker,target)||task_start(worker)){
		if(worker)task_free(worker);
		return false;
	}
	for(unsigned i=0;i<1000&&
		!__atomic_load_n(&pl01x_lock_state.ready,__ATOMIC_ACQUIRE);i++)
		task_msleep(1);
	if(!__atomic_load_n(&pl01x_lock_state.ready,__ATOMIC_ACQUIRE)){
		__atomic_store_n(&pl01x_lock_state.stop,true,__ATOMIC_RELEASE);
		return false;
	}
	return true;
}

static void pl01x_stop_lock_worker(void){
	if(!__atomic_load_n(&pl01x_lock_state.ready,__ATOMIC_ACQUIRE))return;
	__atomic_store_n(&pl01x_lock_state.stop,true,__ATOMIC_RELEASE);
	for(unsigned i=0;i<5000&&
		!__atomic_load_n(&pl01x_lock_state.done,__ATOMIC_ACQUIRE);i++)
		task_msleep(1);
}

static int pl01x_handoff_worker(void*arg){
	struct pl01x_handoff_state*state=arg;
	uintn_t flags=spinlock_lock_irqsave(&pl01x_test_port.tx_lock);
	pl01x_test_tx_owner_set();
	for(unsigned i=0;i<state->updates;i++){
		uint64_t until=pl01x_test_counter_read()+state->hold_ticks;
		if(!i)__atomic_store_n(&state->ready,true,__ATOMIC_RELEASE);
		while(pl01x_test_counter_read()<until)cpu_relax();
	}
	pl01x_test_tx_unlock_irqrestore(&pl01x_test_port,flags);
	__atomic_store_n(&state->done,true,__ATOMIC_RELEASE);
	return 0;
}

static bool pl01x_start_handoff_worker(unsigned updates,uint64_t hold_ticks,int target){
	task*worker;
	memset(&pl01x_handoff_state,0,sizeof(pl01x_handoff_state));
	pl01x_handoff_state.updates=updates;
	pl01x_handoff_state.hold_ticks=hold_ticks;
	worker=task_create_kernel_ex("pl01x-handoff-worker",pl01x_handoff_worker,
		&pl01x_handoff_state,TASK_PRIORITY_DEFAULT,true);
	if(!worker||task_bind_cpu(worker,target)||task_start(worker)){
		if(worker)task_free(worker);
		return false;
	}
	for(unsigned i=0;i<1000&&
		!__atomic_load_n(&pl01x_handoff_state.ready,__ATOMIC_ACQUIRE);i++)
		task_msleep(1);
	return __atomic_load_n(&pl01x_handoff_state.ready,__ATOMIC_ACQUIRE);
}

static int pl01x_uart_worker(void*arg){
	struct pl01x_uart_state*state=arg;
	bool recovered_pending=false;
	__atomic_store_n(&pl01x_test_regs[UART01X_FR/4],
		UART01X_FR_BUSY,__ATOMIC_RELEASE);
	__atomic_store_n(&pl01x_test_regs[UART01X_DR/4],PL01X_TEST_DR_EMPTY,__ATOMIC_RELEASE);
	__atomic_store_n(&state->ready,true,__ATOMIC_RELEASE);
	while(!__atomic_load_n(&state->stop,__ATOMIC_ACQUIRE)){
		uint32_t byte=__atomic_load_n(&pl01x_test_regs[UART01X_DR/4],__ATOMIC_ACQUIRE);
		unsigned stall_after;
		uint64_t until;
		if(byte==PL01X_TEST_DR_EMPTY){
			cpu_relax();
			continue;
		}
		stall_after=__atomic_load_n(&state->stall_after,__ATOMIC_ACQUIRE);
		if(stall_after&&state->captured>=stall_after){
			__atomic_store_n(&pl01x_test_regs[UART01X_FR/4],
				UART01X_FR_TXFF,__ATOMIC_RELEASE);
			__atomic_store_n(&state->stalled,true,__ATOMIC_RELEASE);
			while(!__atomic_load_n(&state->resume,__ATOMIC_ACQUIRE)&&
				!__atomic_load_n(&state->stop,__ATOMIC_ACQUIRE))
				cpu_relax();
			__atomic_store_n(&state->resume,false,__ATOMIC_RELEASE);
			__atomic_store_n(&state->stalled,false,__ATOMIC_RELEASE);
			if(__atomic_load_n(&state->stop,__ATOMIC_ACQUIRE))break;
			__atomic_store_n(&state->stall_after,0U,__ATOMIC_RELEASE);
			recovered_pending=true;
		}
		if(state->captured<sizeof(state->buffer)-1)
			state->buffer[state->captured++]=(char)(byte&0xffU);
		__atomic_store_n(&pl01x_test_regs[UART01X_FR/4],
			UART01X_FR_BUSY|UART01X_FR_TXFF,__ATOMIC_RELEASE);
		__atomic_store_n(&pl01x_test_regs[UART01X_DR/4],PL01X_TEST_DR_EMPTY,__ATOMIC_RELEASE);
		until=pl01x_test_counter_read()+pl01x_test_ms_ticks(state->delay_ms?:1U);
		while(!__atomic_load_n(&state->stop,__ATOMIC_ACQUIRE)&&
			pl01x_test_counter_read()<until)
			cpu_relax();
		__atomic_store_n(&pl01x_test_regs[UART01X_FR/4],
			UART01X_FR_TXFE,__ATOMIC_RELEASE);
		if(recovered_pending){
			__atomic_store_n(&state->recovered,true,__ATOMIC_RELEASE);
			recovered_pending=false;
		}
	}
	state->buffer[state->captured<sizeof(state->buffer)?
		state->captured:sizeof(state->buffer)-1]=0;
	__atomic_store_n(&pl01x_test_regs[UART01X_FR/4],UART01X_FR_TXFE,__ATOMIC_RELEASE);
	__atomic_store_n(&state->done,true,__ATOMIC_RELEASE);
	return 0;
}

static bool pl01x_start_uart_worker(unsigned stall_after,unsigned delay_ms,int target){
	task*worker;
	memset(&pl01x_uart_state,0,sizeof(pl01x_uart_state));
	pl01x_uart_state.stall_after=stall_after;
	pl01x_uart_state.delay_ms=delay_ms;
	worker=task_create_kernel_ex("pl01x-uart-worker",pl01x_uart_worker,
		&pl01x_uart_state,TASK_PRIORITY_DEFAULT,true);
	if(!worker||task_bind_cpu(worker,target)||task_start(worker)){
		if(worker)task_free(worker);
		return false;
	}
	for(unsigned i=0;i<1000&&
		!__atomic_load_n(&pl01x_uart_state.ready,__ATOMIC_ACQUIRE);i++)
		task_msleep(1);
	if(!__atomic_load_n(&pl01x_uart_state.ready,__ATOMIC_ACQUIRE)){
		__atomic_store_n(&pl01x_uart_state.stop,true,__ATOMIC_RELEASE);
		return false;
	}
	return true;
}

static void pl01x_stop_uart_worker(void){
	if(!__atomic_load_n(&pl01x_uart_state.ready,__ATOMIC_ACQUIRE))return;
	__atomic_store_n(&pl01x_uart_state.stop,true,__ATOMIC_RELEASE);
	for(unsigned i=0;i<5000&&
		!__atomic_load_n(&pl01x_uart_state.done,__ATOMIC_ACQUIRE);i++)
		task_msleep(1);
	pl01x_test_regs[UART01X_FR/4]=UART01X_FR_TXFE;
}

static int pl01x_writer_worker(void*arg){
	struct pl01x_writer_state*state=arg;
	const char*line=pl01x_writer_lines[state->index];
	__atomic_add_fetch(&pl01x_writers_ready,1U,__ATOMIC_ACQ_REL);
	while(!__atomic_load_n(&pl01x_writers_go,__ATOMIC_ACQUIRE))task_msleep(1);
	if(__atomic_load_n(&pl01x_writers_abort,__ATOMIC_ACQUIRE)){
		state->result=-EAGAIN;
		__atomic_store_n(&state->done,true,__ATOMIC_RELEASE);
		return 0;
	}
	unsigned active=__atomic_add_fetch(&pl01x_writers_active,1,__ATOMIC_ACQ_REL);
	unsigned seen=__atomic_load_n(&pl01x_writers_max_active,__ATOMIC_ACQUIRE);
	while(active>seen&&!__atomic_compare_exchange_n(
		&pl01x_writers_max_active,&seen,active,false,
		__ATOMIC_ACQ_REL,__ATOMIC_ACQUIRE)){}
	__atomic_add_fetch(&pl01x_writers_call_ready,1U,__ATOMIC_ACQ_REL);
	for(unsigned wait=0;wait<5000&&
		__atomic_load_n(&pl01x_writers_call_ready,__ATOMIC_ACQUIRE)<
			PL01X_TEST_WRITERS;wait++)
		task_msleep(1);
	if(__atomic_load_n(&pl01x_writers_call_ready,__ATOMIC_ACQUIRE)<
		PL01X_TEST_WRITERS){
		state->result=-EAGAIN;
		__atomic_sub_fetch(&pl01x_writers_active,1,__ATOMIC_ACQ_REL);
		__atomic_store_n(&state->done,true,__ATOMIC_RELEASE);
		return 0;
	}
	state->result=pl01x_log_write(state->dev,line,strlen(line));
	__atomic_sub_fetch(&pl01x_writers_active,1,__ATOMIC_ACQ_REL);
	__atomic_store_n(&state->done,true,__ATOMIC_RELEASE);
	return 0;
}

static void pl01x_panic_checks(void){
	ssize_t r;
	uint64_t start,elapsed;
	int target;
	task*worker;
	reset_port(UART01X_CR_UARTEN|UART011_CR_TXE,UART01X_FR_TXFE);
	pl01x_test_port.test_fake_tx=true;
	kern_panic_test_force(true);
	r=pl01x_log_write(&pl01x_test_dev,"panic",5);
	kern_panic_test_force(false);
	check(r==-EAGAIN&&pl01x_test_port.log_dropped==5&&
		pl01x_test_port.log_drop_pending==5,
		"panic counts accepted but unconfirmed bytes as dropped");

#if !defined(__aarch64__)
	reset_port(UART01X_CR_UARTEN|UART011_CR_TXE,UART01X_FR_TXFF);
	kern_panic_test_force(true);
	start=timer_read_milliseconds();
	r=pl01x_log_write(&pl01x_test_dev,"panic",5);
	elapsed=timer_read_milliseconds()-start;
	kern_panic_test_force(false);
	check(r==-EAGAIN&&pl01x_test_port.log_dropped==5&&elapsed<100,
		"non-arm panic wait expires immediately and counts drops");
	reset_port(UART01X_CR_UARTEN|UART011_CR_TXE,UART01X_FR_TXFE);
	kern_panic_test_force(true);
	r=pl01x_log_write(&pl01x_test_dev,"panic",5);
	kern_panic_test_force(false);
	check(r==5,"non-arm panic flush succeeds when TX is already complete");
	return;
#endif

	reset_port(UART01X_CR_UARTEN|UART011_CR_TXE,UART01X_FR_TXFF);
	kern_panic_test_force(true);
	start=timer_read_milliseconds();
	r=pl01x_log_write(&pl01x_test_dev,"panic",5);
	elapsed=timer_read_milliseconds()-start;
	kern_panic_test_force(false);
	check(r==-EAGAIN&&pl01x_test_port.log_dropped==5&&
		elapsed>=10&&elapsed<500,
		"panic flush waits for TXFF instead of stopping immediately");

	reset_port(UART01X_CR_UARTEN|UART011_CR_TXE,0);
	kern_panic_test_force(true);
	start=timer_read_milliseconds();
	r=pl01x_log_write(&pl01x_test_dev,"panic",5);
	elapsed=timer_read_milliseconds()-start;
	kern_panic_test_force(false);
	check(r==-EAGAIN&&pl01x_test_port.log_dropped==5&&
		elapsed>=10&&elapsed<500,
		"panic flush waits for TXFE completion and counts drops");

	reset_port(UART01X_CR_UARTEN|UART011_CR_TXE,UART01X_FR_TXFE);
	kern_panic_test_force(true);
	start=timer_read_milliseconds();
	r=pl01x_log_write(&pl01x_test_dev,"panic",5);
	elapsed=timer_read_milliseconds()-start;
	kern_panic_test_force(false);
	check(r==5&&pl01x_test_port.log_dropped==0&&elapsed<100,
		"panic flush delivers all bytes when the UART is ready");

	target=pl01x_other_cpu();
	if(target<0){
		log_debug("PL01x panic completion worker skipped: one CPU");
		return;
	}
	reset_port(UART01X_CR_UARTEN|UART011_CR_TXE,0);
	pl01x_test_regs[UART01X_DR/4]=0;
	pl01x_test_port.baud_rate=300U;
	pl01x_test_port.fifo_depth=1024U;
	memset(&pl01x_panic_state,0,sizeof(pl01x_panic_state));
	worker=task_create_kernel_ex("pl01x-panic-worker",pl01x_panic_worker,
		&pl01x_panic_state,TASK_PRIORITY_DEFAULT,true);
	if(!worker||task_bind_cpu(worker,target)||task_start(worker)){
		if(worker)task_free(worker);
		check(false,"start the panic completion worker");
		return;
	}
	for(unsigned i=0;i<1000&&
		!__atomic_load_n(&pl01x_panic_state.ready,__ATOMIC_ACQUIRE);i++)
		task_msleep(1);
	if(!__atomic_load_n(&pl01x_panic_state.ready,__ATOMIC_ACQUIRE)){
		__atomic_store_n(&pl01x_panic_state.stop,true,__ATOMIC_RELEASE);
		check(false,"panic completion worker became ready");
		return;
	}
	kern_panic_test_force(true);
	__atomic_store_n(&pl01x_panic_state.go,true,__ATOMIC_RELEASE);
	r=pl01x_log_write(&pl01x_test_dev,"panic",5);
	kern_panic_test_force(false);
	for(unsigned i=0;i<5000&&
		!__atomic_load_n(&pl01x_panic_state.done,__ATOMIC_ACQUIRE);i++)
		task_msleep(1);
	if(!__atomic_load_n(&pl01x_panic_state.done,__ATOMIC_ACQUIRE))
		__atomic_store_n(&pl01x_panic_state.stop,true,__ATOMIC_RELEASE);
	check(r==5&&!__atomic_load_n(&pl01x_panic_state.violation,__ATOMIC_ACQUIRE)&&
		pl01x_test_regs[UART01X_FR/4]==UART01X_FR_TXFE,
		"panic flush waits synchronously for completion");
}

static void pl01x_writer_checks(int target){
	task*workers[PL01X_TEST_WRITERS];
	cpu*current=cpu_get_current();
	unsigned self=current?(unsigned)current->index:(unsigned)cpu_get_number();
	unsigned cpus[2]={0,0},ncpus=0;
	bool ok=true;
	device*dev=pl01x_boot_device();
	serial_driver*drv=dev?(serial_driver*)dev->driver:NULL;
	uint64_t dropped_before=drv&&drv->log_dropped?drv->log_dropped(dev):0;
	for(unsigned i=0;i<ARRAYLEN(cpus_virt_map)&&ncpus<2;i++){
		cpu*c=cpus_virt_map[i];
		if(c&&c->status==CPU_RUNNING)cpus[ncpus++]=i;
	}
	if(ncpus<2){
		check(false,"need two CPUs for writer contention");
		return;
	}
	if(!dev||!drv||!drv->log_dropped){
		check(false,"find boot PL01x device for writer contention");
		return;
	}
	memset(pl01x_writers,0,sizeof(pl01x_writers));
	__atomic_store_n(&pl01x_writers_go,false,__ATOMIC_RELEASE);
	__atomic_store_n(&pl01x_writers_abort,false,__ATOMIC_RELEASE);
	__atomic_store_n(&pl01x_writers_ready,0U,__ATOMIC_RELEASE);
	__atomic_store_n(&pl01x_writers_active,0U,__ATOMIC_RELEASE);
	__atomic_store_n(&pl01x_writers_call_ready,0U,__ATOMIC_RELEASE);
	__atomic_store_n(&pl01x_writers_max_active,0U,__ATOMIC_RELEASE);
	log_debug("PL01x writer setup: self=%u target=%d cpu0=%u cpu1=%u\n",
		self,target,cpus[0],cpus[1]);
	unsigned started=0;
	for(unsigned i=0;i<PL01X_TEST_WRITERS;i++){
		pl01x_writers[i].index=i;
		pl01x_writers[i].dev=dev;
		workers[i]=task_create_kernel_ex("pl01x-writer",pl01x_writer_worker,
			&pl01x_writers[i],TASK_PRIORITY_DEFAULT,true);
		int bind_rc=workers[i]?task_bind_cpu(workers[i],cpus[i%2]):-1;
		int start_rc=!bind_rc&&workers[i]?task_start(workers[i]):-1;
		log_debug("PL01x writer %u: cpu=%u bind=%d start=%d\n",
			i,cpus[i%2],bind_rc,start_rc);
		if(!workers[i]||bind_rc||start_rc){
			if(workers[i])task_free(workers[i]);
			ok=false;
			break;
		}
		started++;
	}
	for(unsigned wait=0;ok&&wait<1000&&
		__atomic_load_n(&pl01x_writers_ready,__ATOMIC_ACQUIRE)<started;wait++)
		task_msleep(1);
	if(__atomic_load_n(&pl01x_writers_ready,__ATOMIC_ACQUIRE)<started)ok=false;
	if(!ok)__atomic_store_n(&pl01x_writers_abort,true,__ATOMIC_RELEASE);
	__atomic_store_n(&pl01x_writers_go,true,__ATOMIC_RELEASE);
	if(ok){
		for(unsigned i=0;i<started;i++){
			for(unsigned wait=0;wait<5000&&
				!__atomic_load_n(&pl01x_writers[i].done,__ATOMIC_ACQUIRE);wait++)
				task_msleep(1);
			if(!__atomic_load_n(&pl01x_writers[i].done,__ATOMIC_ACQUIRE))ok=false;
		}
	}else{
		for(unsigned i=0;i<started;i++)
			for(unsigned wait=0;wait<1000&&
				!__atomic_load_n(&pl01x_writers[i].done,__ATOMIC_ACQUIRE);wait++)
				task_msleep(1);
	}
	if(ok){
		for(unsigned i=0;i<PL01X_TEST_WRITERS;i++){
			const char*line=pl01x_writer_lines[i];
			if(pl01x_writers[i].result!=(ssize_t)strlen(line))ok=false;
		}
		if(drv->log_dropped(dev)!=dropped_before)ok=false;
		if(cmdline_lookup("pl01x_require_writer_overlap")>=0&&
			__atomic_load_n(&pl01x_writers_max_active,__ATOMIC_ACQUIRE)<2)ok=false;
	}
	log_debug("PL01x writer test: max_active=%u dropped=%llu "
		"results=%d,%d,%d,%d done=%d,%d,%d,%d\n",
		__atomic_load_n(&pl01x_writers_max_active,__ATOMIC_ACQUIRE),
		(unsigned long long)(drv->log_dropped(dev)-dropped_before),
		(int)pl01x_writers[0].result,(int)pl01x_writers[1].result,
		(int)pl01x_writers[2].result,(int)pl01x_writers[3].result,
		(int)pl01x_writers[0].done,(int)pl01x_writers[1].done,
		(int)pl01x_writers[2].done,(int)pl01x_writers[3].done);
	check(ok,"N writers deliver full lines without drops");
}

static void pl01x_notice_log_mismatch(const char*expected){
	unsigned diff=0;
	char got_hex[sizeof(pl01x_uart_state.buffer)*2+1];
	char expected_hex[sizeof(pl01x_uart_state.buffer)*2+1];
	while(diff<pl01x_uart_state.captured&&diff<strlen(expected)&&
		pl01x_uart_state.buffer[diff]==expected[diff])diff++;
	for(unsigned i=0;i<pl01x_uart_state.captured;i++)
		snprintf(got_hex+i*2,3,"%02x",(unsigned char)pl01x_uart_state.buffer[i]);
	for(unsigned i=0;i<strlen(expected);i++)
		snprintf(expected_hex+i*2,3,"%02x",(unsigned char)expected[i]);
	got_hex[pl01x_uart_state.captured*2]=0;
	expected_hex[strlen(expected)*2]=0;
	log_debug("PL01x notice test: captured=%u expected=%u diff=%u "
		"got=%s expected=%s\n",pl01x_uart_state.captured,
		(unsigned)strlen(expected),diff,got_hex,expected_hex);
}

static void pl01x_notice_checks(int target){
	ssize_t r1,r2,r3;
	const char*expected="\r\n7 bytes dropped\r\nok1\r\n6 bytes dropped\r\nok2";
	reset_port(UART01X_CR_UARTEN|UART011_CR_TXE,UART01X_FR_BUSY);
	pl01x_test_port.test_fake_tx=true;
	pl01x_test_port.baud_rate=300U;
	pl01x_test_port.log_dropped=7;
	pl01x_test_port.log_drop_pending=7;
	if(!pl01x_start_uart_worker(5,1,target)){
		check(false,"start notice UART worker");
		return;
	}
	r1=pl01x_log_write(&pl01x_test_dev,"line1",5);
	log_debug("PL01x notice partial: sent=%u captured=%u dr=%02x fr=%02x\n",
		(unsigned)pl01x_test_port.drop_notice_sent,
		pl01x_uart_state.captured,
		pl01x_test_regs[UART01X_DR/4]&0xffU,
		pl01x_test_regs[UART01X_FR/4]&0xffU);
	check(r1==0&&pl01x_test_port.log_dropped==13&&
		pl01x_test_port.log_drop_pending==13&&
		pl01x_test_port.tx_stalled,
		"partial notice counts its unconfirmed FIFO byte as dropped");
	for(unsigned i=0;i<1000&&
		!__atomic_load_n(&pl01x_uart_state.stalled,__ATOMIC_ACQUIRE);i++)
		task_msleep(1);
	if(!__atomic_load_n(&pl01x_uart_state.stalled,__ATOMIC_ACQUIRE)){
		log_debug("PL01x notice test: captured=%u stalled=%u done=%u\n",
			pl01x_uart_state.captured,
			(unsigned)__atomic_load_n(&pl01x_uart_state.stalled,__ATOMIC_ACQUIRE),
			(unsigned)__atomic_load_n(&pl01x_uart_state.done,__ATOMIC_ACQUIRE));
		pl01x_stop_uart_worker();
		check(false,"notice UART worker reached the stall point");
		return;
	}
	__atomic_store_n(&pl01x_uart_state.resume,true,__ATOMIC_RELEASE);
	for(unsigned i=0;i<1000&&
		!__atomic_load_n(&pl01x_uart_state.recovered,__ATOMIC_ACQUIRE);i++)
		task_msleep(1);
	if(!__atomic_load_n(&pl01x_uart_state.recovered,__ATOMIC_ACQUIRE)){
		pl01x_stop_uart_worker();
		check(false,"notice UART worker completed the accepted byte on recovery");
		return;
	}
	__atomic_store_n(&pl01x_test_port.tx_probe_after,0ULL,__ATOMIC_RELEASE);
	r2=pl01x_log_write(&pl01x_test_dev,"ok1",3);
	r3=pl01x_log_write(&pl01x_test_dev,"ok2",3);
	pl01x_stop_uart_worker();
	check(r2==3&&r3==3&&pl01x_test_port.log_dropped==13&&
		pl01x_test_port.log_drop_pending==0,
		"partial notice resumes and accounts remaining drops");
	if(pl01x_uart_state.captured!=strlen(expected)||
		memcmp(pl01x_uart_state.buffer,expected,strlen(expected)))
		pl01x_notice_log_mismatch(expected);
	check(pl01x_uart_state.captured==strlen(expected)&&
		!memcmp(pl01x_uart_state.buffer,expected,strlen(expected)),
		"drop notice resumes without repeating sent bytes");
}

static void pl01x_final_newline_check(int target){
	const char*expected="line\n\r\n1 bytes dropped\r\nok";
	ssize_t failed_line,recovered_line;
	(void)target;
	reset_port(UART01X_CR_UARTEN|UART011_CR_TXE,UART01X_FR_TXFE);
	pl01x_test_port.test_tx_capture=true;
	pl01x_test_port.test_tx_stall_after=5U;
	pl01x_test_port.fifo_depth=1U;
	failed_line=pl01x_log_write(&pl01x_test_dev,"line\n",5);
	check(failed_line==4&&pl01x_test_port.log_dropped==1&&
		pl01x_test_port.log_drop_pending==1&&pl01x_test_port.tx_stalled,
		"unconfirmed final newline is counted as dropped");
	pl01x_test_port.test_tx_stall_after=0;
	__atomic_store_n(&pl01x_test_regs[UART01X_FR/4],
		UART01X_FR_TXFE,__ATOMIC_RELEASE);
	__atomic_store_n(&pl01x_test_port.tx_probe_after,0ULL,__ATOMIC_RELEASE);
	recovered_line=pl01x_log_write(&pl01x_test_dev,"ok",2);
	check(recovered_line==2&&pl01x_test_port.log_dropped==1&&
		pl01x_test_port.log_drop_pending==0,
		"recovery reports the final-newline loss before the next line");
	check(pl01x_test_port.test_tx_length==strlen(expected)&&
		!memcmp(pl01x_test_port.test_tx_bytes,expected,strlen(expected)),
		"final-newline failure produces a visible drop notice");
}

static void pl01x_notice_final_byte_check(int target){
	const char*first="\r\n1 bytes dropped\r\n";
	const char*expected="\r\n1 bytes dropped\r\n\r\n3 bytes dropped\r\nok";
	ssize_t first_line,next_line;
	reset_port(UART01X_CR_UARTEN|UART011_CR_TXE,UART01X_FR_TXFE);
	pl01x_test_port.test_fake_tx=true;
	pl01x_test_port.baud_rate=300U;
	pl01x_test_port.fifo_depth=1U;
	pl01x_test_port.log_dropped=1;
	pl01x_test_port.log_drop_pending=1;
	if(!pl01x_start_uart_worker(strlen(first)-1U,1U,target)){
		check(false,"start final-notice-byte UART worker");
		return;
	}
	first_line=pl01x_log_write(&pl01x_test_dev,"no",2);
	check(first_line==0&&pl01x_test_port.log_dropped==4&&
		pl01x_test_port.log_drop_pending==3&&pl01x_test_port.tx_stalled,
		"unconfirmed notice byte and skipped line are counted");
	for(unsigned i=0;i<1000&&
		!__atomic_load_n(&pl01x_uart_state.stalled,__ATOMIC_ACQUIRE);i++)
		task_msleep(1);
	if(!__atomic_load_n(&pl01x_uart_state.stalled,__ATOMIC_ACQUIRE)){
		pl01x_stop_uart_worker();
		check(false,"final-notice-byte worker reached the stall point");
		return;
	}
	__atomic_store_n(&pl01x_uart_state.resume,true,__ATOMIC_RELEASE);
	for(unsigned i=0;i<1000&&
		!__atomic_load_n(&pl01x_uart_state.recovered,__ATOMIC_ACQUIRE);i++)
		task_msleep(1);
	if(!__atomic_load_n(&pl01x_uart_state.recovered,__ATOMIC_ACQUIRE)){
		pl01x_stop_uart_worker();
		check(false,"final-notice-byte worker recovered");
		return;
	}
	__atomic_store_n(&pl01x_test_port.tx_probe_after,0ULL,__ATOMIC_RELEASE);
	next_line=pl01x_log_write(&pl01x_test_dev,"ok",2);
	pl01x_stop_uart_worker();
	check(next_line==2&&pl01x_test_port.log_drop_pending==0&&
		pl01x_test_port.log_dropped==4,
		"notice recovery preserves drop accounting");
	check(pl01x_uart_state.captured==strlen(expected)&&
		!memcmp(pl01x_uart_state.buffer,expected,strlen(expected)),
		"notice recovery does not retransmit an uncertain byte");
}

static void pl01x_sbsa_baud_checks(const driver*drv){
	const uint8_t interfaces[]={0x0dU,0x0eU};
	const uint32_t cr=UART01X_CR_UARTEN|UART011_CR_TXE;
	const uint32_t lcr=0U;
	for(unsigned i=0;i<ARRAYLEN(interfaces);i++){
		int r=pl01x_acpi_probe_seed(drv,interfaces[i],sizeof(uint32_t),
			115200U,cr,lcr,156U,16U);
		check(r==0&&!pl01x_test_port.cr_valid&&
			pl01x_test_port.baud_rate==115200U,
			"SBSA interface probe preserves firmware baud");
		pl01x_test_port.baud_rate=300U;
		pl01x_test_port.fifo_depth=1U;
		pl01x_test_regs[UART01X_FR/4]=UART01X_FR_TXFE|UART01X_FR_TXFF;
		uint64_t start=timer_read_milliseconds();
		ssize_t sent=pl01x_log_write(&pl01x_test_dev,"x",1);
		uint64_t elapsed=timer_read_milliseconds()-start;
		check(sent==0&&pl01x_test_port.log_dropped==1&&
			elapsed>=85&&elapsed<500,
			"SBSA frame deadline uses conservative 8N1 timing");
		pl01x_test_regs[UART011_CR/4]=cr;
		pl01x_test_regs[UART011_LCRH/4]=lcr;
		pl01x_test_regs[UART011_IBRD/4]=156U;
		pl01x_test_regs[UART011_FBRD/4]=16U;
		pl01x_test_port.baud_rate=115200U;
		r=pl01x_initialize_baud(&pl01x_test_dev);
		check(r==ENOTSUP&&pl01x_test_port.baud_rate==115200U,
			"SBSA baud refresh preserves firmware baud");
	}
	int r=pl01x_acpi_probe_seed(drv,0x03U,sizeof(uint8_t),115200U,
		cr,lcr,156U,16U);
	check(r==0&&!pl01x_test_port.cr_valid&&
		pl01x_test_port.baud_rate==115200U,
		"PL011 8-bit access does not validate UARTCR");
}

static void pl01x_panic_lock_check(int target){
	ssize_t r;
	reset_port(UART01X_CR_UARTEN|UART011_CR_TXE,UART01X_FR_TXFE|UART01X_FR_RXFE);
	pl01x_test_port.baud_rate=9600U;
	if(!pl01x_start_lock_worker(pl01x_test_ms_ticks(500),target)){
		check(false,"start panic lock holder");
		return;
	}
	kern_panic_test_force(true);
	r=pl01x_log_write(&pl01x_test_dev,"fail",4);
	kern_panic_test_force(false);
	pl01x_stop_lock_worker();
	check(r==-EAGAIN&&pl01x_test_port.log_dropped==4&&
		pl01x_test_port.log_drop_pending==4&&!pl01x_test_port.tx_stalled,
		"panic trylock failure counts dropped bytes");
}

static bool pl01x_panic_transition_flush(
	log_level level,const char*str,size_t len,void*data
){
	struct pl01x_panic_transition_state*state=data;
	(void)level;
	if(!state||!__atomic_load_n(&state->armed,__ATOMIC_ACQUIRE)||
		!strstr(str,state->marker))return true;
	__atomic_store_n(&state->armed,false,__ATOMIC_RELEASE);
	state->length=len;
	__atomic_store_n(&state->begin,true,__ATOMIC_RELEASE);
	state->result=pl01x_log_write(&pl01x_test_dev,str,len);
	return state->result==(ssize_t)len;
}

static int pl01x_panic_transition_worker(void*arg){
	struct pl01x_panic_transition_state*state=arg;
	uint64_t wait_start,wait_limit,release_start,release_limit;
	unsigned wait_fallback=100000000U,release_fallback=100000000U;
	uintn_t flags=spinlock_lock_irqsave(&pl01x_test_port.tx_lock);
	pl01x_test_tx_owner_set();
	__atomic_store_n(&state->ready,true,__ATOMIC_RELEASE);
	while(!__atomic_load_n(&state->begin,__ATOMIC_ACQUIRE)&&
		!__atomic_load_n(&state->stop,__ATOMIC_ACQUIRE))cpu_relax();
	wait_start=pl01x_test_counter_read();
	wait_limit=pl01x_test_ms_ticks(500U);
	while(wait_fallback--&&
		!__atomic_load_n(&state->stop,__ATOMIC_ACQUIRE)&&
		(!wait_limit||pl01x_test_counter_read()-wait_start<wait_limit)){
		if(!__atomic_load_n(&state->triggered,__ATOMIC_ACQUIRE)&&
			__atomic_load_n(&pl01x_test_port.test_tx_lock_waiting,
				__ATOMIC_ACQUIRE)){
			__atomic_store_n(&state->observed_wait,true,__ATOMIC_RELEASE);
			if(state->use_panic_stop){
				/* Keep this trigger local: global panic_stop freezes peers. */
				__atomic_store_n(&pl01x_test_port.test_panic_stop,true,
					__ATOMIC_RELEASE);
			}else kern_panic_test_force(true);
			__atomic_store_n(&state->triggered,true,__ATOMIC_RELEASE);
		}
		if(__atomic_load_n(&state->triggered,__ATOMIC_ACQUIRE)&&
			__atomic_load_n(&pl01x_test_port.test_tx_abort_seen,__ATOMIC_ACQUIRE)){
			__atomic_store_n(&state->observed_abort,true,__ATOMIC_RELEASE);
			if(state->use_panic_stop)
				__atomic_store_n(&pl01x_test_port.test_panic_stop,false,
					__ATOMIC_RELEASE);
			break;
		}
		cpu_relax();
	}
	release_start=pl01x_test_counter_read();
	release_limit=pl01x_test_ms_ticks(1000U);
	while(release_fallback--&&
		!__atomic_load_n(&state->stop,__ATOMIC_ACQUIRE)&&
		(!release_limit||
			pl01x_test_counter_read()-release_start<release_limit))cpu_relax();
	if(!__atomic_load_n(&state->stop,__ATOMIC_ACQUIRE))
		__atomic_store_n(&state->forced_release,true,__ATOMIC_RELEASE);
	pl01x_test_tx_unlock_irqrestore(&pl01x_test_port,flags);
	__atomic_store_n(&state->done,true,__ATOMIC_RELEASE);
	return 0;
}

static void pl01x_panic_transition_check(int target,bool use_panic_stop){
	struct pl01x_panic_transition_state*state=&pl01x_panic_transition_state;
	log_backend*backend;
	task*worker;
	uint64_t start,elapsed;
	int unregistered;
	bool transition_ok;
	reset_port(UART01X_CR_UARTEN|UART011_CR_TXE,UART01X_FR_TXFE);
	memset(state,0,sizeof(*state));
	state->use_panic_stop=use_panic_stop;
	snprintf(state->marker,sizeof(state->marker),"pl01x-panic-transition-%s-%llu",
		use_panic_stop?"stop":"entry",(unsigned long long)timer_read_tick());
	backend=log_register_flush_cb_no_replay_panic_safe("pl01x-panic-transition",
		LOG_EMERG,pl01x_panic_transition_flush,state);
	if(!backend){
		check(false,"register panic-transition logger backend");
		return;
	}
	worker=task_create_kernel_ex("pl01x-panic-transition",
		pl01x_panic_transition_worker,state,TASK_PRIORITY_DEFAULT,true);
	if(!worker||task_bind_cpu(worker,target)||task_start(worker)){
		if(worker)task_free(worker);
		(void)log_unregister_flush_cb(backend);
		check(false,"start panic-transition lock holder");
		return;
	}
	for(unsigned wait=0;wait<1000&&
		!__atomic_load_n(&state->ready,__ATOMIC_ACQUIRE);wait++)task_msleep(1);
	if(!__atomic_load_n(&state->ready,__ATOMIC_ACQUIRE)){
		__atomic_store_n(&state->stop,true,__ATOMIC_RELEASE);
		for(unsigned wait=0;wait<5000&&
			!__atomic_load_n(&state->done,__ATOMIC_ACQUIRE);wait++)task_msleep(1);
		(void)log_unregister_flush_cb(backend);
		check(false,"panic-transition lock holder became ready");
		return;
	}
	__atomic_store_n(&state->armed,true,__ATOMIC_RELEASE);
	start=timer_read_milliseconds();
	log_emerg("PL01x panic transition test %s",state->marker);
	elapsed=timer_read_milliseconds()-start;
	__atomic_store_n(&state->armed,false,__ATOMIC_RELEASE);
	kern_panic_test_force(false);
	__atomic_store_n(&pl01x_test_port.test_panic_stop,false,__ATOMIC_RELEASE);
	__atomic_store_n(&state->stop,true,__ATOMIC_RELEASE);
	for(unsigned wait=0;wait<5000&&
		!__atomic_load_n(&state->done,__ATOMIC_ACQUIRE);wait++)task_msleep(1);
	unregistered=log_unregister_flush_cb(backend);
	transition_ok=__atomic_load_n(&state->triggered,__ATOMIC_ACQUIRE)&&
		__atomic_load_n(&state->observed_wait,__ATOMIC_ACQUIRE)&&
		__atomic_load_n(&state->observed_abort,__ATOMIC_ACQUIRE)&&
		__atomic_load_n(&state->done,__ATOMIC_ACQUIRE)&&state->result==0&&
		!__atomic_load_n(&panic_stop,__ATOMIC_ACQUIRE)&&
		!__atomic_load_n(&pl01x_test_port.test_panic_stop,__ATOMIC_ACQUIRE)&&
		!__atomic_load_n(&state->forced_release,__ATOMIC_ACQUIRE)&&
		state->length&&pl01x_test_port.log_dropped==state->length&&
		pl01x_test_port.log_drop_pending==state->length&&
		!pl01x_test_port.tx_stalled&&elapsed<200U&&!unregistered;
	if(!transition_ok)log_error(
		"PL01x panic transition %s state: trigger=%u wait=%u abort=%u done=%u "
		"forced=%u ret=%lld len=%zu dropped=%llu pending=%llu stalled=%u "
		"elapsed=%llu unregister=%d",
		use_panic_stop?"stop":"entry",
		(unsigned)__atomic_load_n(&state->triggered,__ATOMIC_ACQUIRE),
		(unsigned)__atomic_load_n(&state->observed_wait,__ATOMIC_ACQUIRE),
		(unsigned)__atomic_load_n(&state->observed_abort,__ATOMIC_ACQUIRE),
		(unsigned)__atomic_load_n(&state->done,__ATOMIC_ACQUIRE),
		(unsigned)__atomic_load_n(&state->forced_release,__ATOMIC_ACQUIRE),
		(long long)state->result,state->length,
		(unsigned long long)pl01x_test_port.log_dropped,
		(unsigned long long)pl01x_test_port.log_drop_pending,
		(unsigned)pl01x_test_port.tx_stalled,
		(unsigned long long)elapsed,unregistered
	);
	check(transition_ok,
		use_panic_stop?
			"panic_stop transition aborts logger wait and releases emit lock":
			"panic transition aborts logger wait and releases emit lock");
}

static int pl01x_baud_init_worker(void*arg){
	struct pl01x_baud_state*state=arg;
	__atomic_store_n(&state->entered,true,__ATOMIC_RELEASE);
	state->result=pl01x_initialize_baud(&pl01x_test_dev);
	__atomic_store_n(&state->done,true,__ATOMIC_RELEASE);
	return 0;
}

static void pl01x_baud_lock_check(int target){
	task*worker;
	bool entered,completed_while_locked;
	reset_port(UART01X_CR_UARTEN|UART011_CR_TXE,UART01X_FR_TXFE|UART01X_FR_RXFE);
	fake_acpi(156U,16U,115200U);
	memset(&pl01x_baud_state,0,sizeof(pl01x_baud_state));
	mutex_lock(&pl01x_test_port.configuration_lock);
	worker=task_create_kernel_ex("pl01x-baud-worker",pl01x_baud_init_worker,
		&pl01x_baud_state,TASK_PRIORITY_DEFAULT,true);
	if(!worker||task_bind_cpu(worker,target)||task_start(worker)){
		if(worker)task_free(worker);
		mutex_unlock(&pl01x_test_port.configuration_lock);
		check(false,"start baud initialization worker");
		return;
	}
	for(unsigned i=0;i<1000&&
		!__atomic_load_n(&pl01x_baud_state.entered,__ATOMIC_ACQUIRE);i++)
		task_msleep(1);
	entered=__atomic_load_n(&pl01x_baud_state.entered,__ATOMIC_ACQUIRE);
	task_msleep(30);
	completed_while_locked=__atomic_load_n(&pl01x_baud_state.done,__ATOMIC_ACQUIRE);
	mutex_unlock(&pl01x_test_port.configuration_lock);
	for(unsigned i=0;i<1000&&
		!__atomic_load_n(&pl01x_baud_state.done,__ATOMIC_ACQUIRE);i++)
		task_msleep(1);
	check(entered&&!completed_while_locked&&
		__atomic_load_n(&pl01x_baud_state.done,__ATOMIC_ACQUIRE)&&
		pl01x_baud_state.result==0&&pl01x_test_port.baud_rate==9600U,
		"baud refresh serializes with configuration updates");
}

static void pl01x_handoff_checks(int target){
	ssize_t ret;
	uint64_t start,elapsed;
	static const char line[]="handoff";
	reset_port(UART01X_CR_UARTEN|UART011_CR_TXE,UART01X_FR_TXFE);
	pl01x_test_port.baud_rate=115200U;
	pl01x_test_port.test_tx_capture=true;
	if(!pl01x_start_handoff_worker(2U,pl01x_test_ms_ticks(50U),target)){
		check(false,"start repeated lock-estimate handoff worker");
		return;
	}
	start=timer_read_milliseconds();
	ret=pl01x_log_write(&pl01x_test_dev,"handoff",7);
	elapsed=timer_read_milliseconds()-start;
	for(unsigned i=0;i<1000&&
		!__atomic_load_n(&pl01x_handoff_state.done,__ATOMIC_ACQUIRE);i++)
		task_msleep(1);
	check(__atomic_load_n(&pl01x_handoff_state.done,__ATOMIC_ACQUIRE)&&
		ret==(ssize_t)sizeof(line)-1&&pl01x_test_port.log_dropped==0&&
		pl01x_test_port.test_tx_length==sizeof(line)-1&&
		!memcmp(pl01x_test_port.test_tx_bytes,line,sizeof(line)-1)&&
		/* Allow KVM host scheduling delay after the 50 ms spin deadline. */
		pl01x_test_port.test_tx_lock_spin_ticks<=pl01x_test_ms_ticks(150U)&&
		elapsed<1000,
		"bounded lock spin preserves the line across repeated hold estimates");
}

static void pl01x_lock_wait_bound_check(int target){
	static const char line[]="bounded\r\n";
	uint64_t start,elapsed;
	ssize_t ret;
	reset_port(UART01X_CR_UARTEN|UART011_CR_TXE,UART01X_FR_TXFE);
	pl01x_test_port.baud_rate=PL01X_MIN_BAUD;
	pl01x_test_port.test_tx_capture=true;
	if(!pl01x_start_lock_worker(pl01x_test_ms_ticks(100U),target)){
		check(false,"start full-ring PL01x lock holder");
		return;
	}
	start=timer_read_milliseconds();
	ret=pl01x_log_write(&pl01x_test_dev,line,sizeof(line)-1);
	elapsed=timer_read_milliseconds()-start;
	pl01x_stop_lock_worker();
	check(__atomic_load_n(&pl01x_lock_state.done,__ATOMIC_ACQUIRE)&&
		__atomic_load_n(&pl01x_lock_state.timed_out,__ATOMIC_ACQUIRE)&&
		ret==(ssize_t)sizeof(line)-1&&!pl01x_test_port.log_dropped&&
		pl01x_test_port.test_tx_length==sizeof(line)-1&&
		!memcmp(pl01x_test_port.test_tx_bytes,line,sizeof(line)-1)&&
		pl01x_test_port.test_tx_lock_spin_ticks<=pl01x_test_ms_ticks(150U)&&
		elapsed>=50U&&elapsed<1000U,
		"300-baud lock handoff delivers the line within the bounded wait");
}

static void pl01x_lock_wait_never_releases_check(int target){
	static const char expected[]="\r\n7 bytes dropped\r\nnext";
	uint64_t start,elapsed;
	ssize_t ret,next;
	reset_port(UART01X_CR_UARTEN|UART011_CR_TXE,UART01X_FR_TXFE);
	pl01x_test_port.baud_rate=PL01X_MIN_BAUD;
	if(!pl01x_start_lock_worker(0,target)){
		check(false,"start never-releasing PL01x lock holder");
		return;
	}
	start=timer_read_milliseconds();
	ret=pl01x_log_write(&pl01x_test_dev,"blocked",7);
	elapsed=timer_read_milliseconds()-start;
	pl01x_stop_lock_worker();
	pl01x_test_port.test_tx_capture=true;
	__atomic_store_n(&pl01x_test_port.tx_probe_after,0ULL,__ATOMIC_RELEASE);
	next=pl01x_log_write(&pl01x_test_dev,"next",4);
	check(ret==0&&elapsed>=(uint64_t)PL01X_TX_LOCK_WAIT_MS&&
		elapsed<1000U&&pl01x_test_port.log_dropped==7&&
		pl01x_test_port.log_drop_pending==0&&next==4&&
		pl01x_test_port.test_tx_length==sizeof(expected)-1&&
		!memcmp(pl01x_test_port.test_tx_bytes,expected,sizeof(expected)-1),
		"never-releasing owner drops once and later emits one visible notice");
}

static void pl01x_same_cpu_lock_check(void){
	uintn_t flags;
	uint64_t start,elapsed;
	ssize_t ret;
	reset_port(UART01X_CR_UARTEN|UART011_CR_TXE,UART01X_FR_TXFE);
	flags=spinlock_lock_irqsave(&pl01x_test_port.tx_lock);
	pl01x_test_tx_owner_set();
	start=timer_read_milliseconds();
	ret=pl01x_log_write(&pl01x_test_dev,"same",4);
	elapsed=timer_read_milliseconds()-start;
	pl01x_test_tx_owner_clear();
	spinlock_unlock_irqrestore(&pl01x_test_port.tx_lock,flags);
	check(ret==0&&pl01x_test_port.log_dropped==4&&
		pl01x_test_port.log_drop_pending==4&&!pl01x_test_port.tx_stalled&&
		elapsed<100U,
		"same-CPU owner is rejected without stalling the port");
}

static void pl01x_contention_checks(void){
	static const uint32_t bauds[3]={300U,9600U,115200U};
	int target=pl01x_other_cpu();
	if(target<0){
		log_debug("PL01x contention checks skipped: one CPU");
		return;
	}
	if(!pl01x_test_ms_ticks(1)){
		log_debug("PL01x contention checks skipped: no counter frequency");
		return;
	}
	for(unsigned i=0;i<ARRAYLEN(bauds);i++){
		uint32_t baud=bauds[i];
		uint64_t within_start,within_elapsed,beyond_start,beyond_elapsed;
		ssize_t within_ret,beyond_ret;
		bool beyond_timed_out,beyond_released;
		const char*within_msg=baud==300U?
			"contention 300 release within hold+F delivers the line":
			(baud==9600U?
			"contention 9600 release within hold+F delivers the line":
			"contention 115200 release within hold+F delivers the line");
		const char*beyond_msg=baud==300U?
			"contention 300 beyond owner wait drops within the bound":
			(baud==9600U?
				"contention 9600 beyond owner wait drops within the bound":
				"contention 115200 beyond owner wait drops within the bound");

		reset_port(UART01X_CR_UARTEN|UART011_CR_TXE,UART01X_FR_TXFE);
		pl01x_test_port.baud_rate=baud;
		if(!pl01x_start_lock_worker(pl01x_test_ms_ticks(100),target)){
			check(false,"start contention lock holder");
			return;
		}
		within_start=timer_read_milliseconds();
		within_ret=pl01x_log_write(&pl01x_test_dev,"within\r\n",8);
		within_elapsed=timer_read_milliseconds()-within_start;
		pl01x_stop_lock_worker();
		check(within_ret==8&&pl01x_test_port.log_dropped==0&&
			within_elapsed<4000,
			within_msg);

		reset_port(UART01X_CR_UARTEN|UART011_CR_TXE,UART01X_FR_TXFE);
		pl01x_test_port.baud_rate=baud;
		if(!pl01x_start_lock_worker(pl01x_test_ms_ticks(600),target)){
			check(false,"start contention lock holder");
			return;
		}
		beyond_start=timer_read_milliseconds();
		beyond_ret=pl01x_log_write(&pl01x_test_dev,"beyond\r\n",8);
		beyond_elapsed=timer_read_milliseconds()-beyond_start;
		for(unsigned wait=0;wait<1000&&
			!__atomic_load_n(&pl01x_lock_state.done,__ATOMIC_ACQUIRE);wait++)
			task_msleep(1);
		beyond_timed_out=__atomic_load_n(&pl01x_lock_state.timed_out,__ATOMIC_ACQUIRE);
		beyond_released=__atomic_load_n(&pl01x_lock_state.done,__ATOMIC_ACQUIRE);
		pl01x_stop_lock_worker();
		log_debug("PL01x contention test: baud=%u within_ret=%d "
			"within_ms=%llu beyond_ret=%d beyond_ms=%llu beyond_timeout=%d\n",
			baud,(int)within_ret,(unsigned long long)within_elapsed,
			(int)beyond_ret,(unsigned long long)beyond_elapsed,
			(int)beyond_timed_out);
		check(beyond_ret==0&&pl01x_test_port.log_dropped==8&&
			pl01x_test_port.log_drop_pending==8&&pl01x_test_port.tx_stalled&&
			beyond_timed_out&&beyond_released&&beyond_elapsed<1500,
			beyond_msg);
	}
	pl01x_lock_wait_bound_check(target);
	pl01x_lock_wait_never_releases_check(target);
	pl01x_same_cpu_lock_check();
	pl01x_handoff_checks(target);
	pl01x_writer_checks(target);
	pl01x_baud_lock_check(target);
	pl01x_notice_checks(target);
	pl01x_final_newline_check(target);
	pl01x_notice_final_byte_check(target);
	pl01x_panic_lock_check(target);
	pl01x_panic_transition_check(target,false);
	pl01x_panic_transition_check(target,true);
	pl01x_line_deadline_check(target);
}

static void pl01x_line_deadline_check(int target){
	ssize_t ret;
	uint64_t start,elapsed;
	reset_port(UART01X_CR_UARTEN|UART011_CR_TXE,UART01X_FR_TXFE);
	pl01x_test_port.baud_rate=115200U;
	pl01x_test_regs[UART011_LCRH/4]=(3U<<UART01X_LCRH_WLEN_SHIFT);
	if(!pl01x_start_uart_worker(0,10U,target)){
		check(false,"start slow UART worker for line deadline");
		return;
	}
	start=timer_read_milliseconds();
	ret=pl01x_log_write(&pl01x_test_dev,"limit!",6);
	elapsed=timer_read_milliseconds()-start;
	pl01x_stop_uart_worker();
	log_debug("PL01x line cap test: ret=%d dropped=%llu elapsed_ms=%llu\n",
		(int)ret,(unsigned long long)pl01x_test_port.log_dropped,
		(unsigned long long)elapsed);
	check(ret<6&&pl01x_test_port.log_dropped>0&&
		pl01x_test_port.tx_stalled&&elapsed>=10&&elapsed<1000,
		"line deadline caps cumulative per-byte progress waits");
}

static void pl01x_drain_deadline_checks(void){
	const driver*drv=driver_find_by_id("arm-pl01x");
	serial_driver*serial=(serial_driver*)drv;
	int ret,retry;
	uint64_t start,elapsed,probe_after;
	if(!serial||!serial->tx_drain){
		check(false,"find PL01x drain callback");
		return;
	}
	reset_port(UART01X_CR_UARTEN|UART011_CR_TXE,UART01X_FR_TXFF);
	pl01x_test_dev.driver=drv;
	serial_ring_put(&pl01x_test_port.tx,'a');
	serial_ring_put(&pl01x_test_port.tx,'b');
	serial_ring_put(&pl01x_test_port.tx,'c');
	start=timer_read_milliseconds();
	ret=serial->tx_drain(&pl01x_test_dev);
	elapsed=timer_read_milliseconds()-start;
	check(ret==ETIMEDOUT&&pl01x_test_port.tx.head-pl01x_test_port.tx.tail==3&&
		elapsed>=10&&elapsed<500,
		"TX drain returns by deadline and preserves unwritten ring bytes");

	reset_port(UART01X_CR_UARTEN|UART011_CR_TXE,
		UART01X_FR_TXFE|UART01X_FR_BUSY);
	pl01x_test_dev.driver=drv;
	start=timer_read_milliseconds();
	ret=serial->tx_drain(&pl01x_test_dev);
	elapsed=timer_read_milliseconds()-start;
	check(ret==ETIMEDOUT&&elapsed>=10&&elapsed<500,
		"TX drain bounds BUSY wait with IRQs disabled");

	reset_port(UART01X_CR_UARTEN|UART011_CR_TXE,UART01X_FR_TXFF);
	pl01x_test_dev.driver=drv;
	start=timer_read_milliseconds();
	ret=serial->putc(&pl01x_test_dev,false,'x');
	elapsed=timer_read_milliseconds()-start;
	probe_after=__atomic_load_n(&pl01x_test_port.tx_probe_after,__ATOMIC_ACQUIRE);
	check(ret==-ETIMEDOUT&&pl01x_test_port.tx_stalled&&probe_after&&
		elapsed>=10&&elapsed<500,
		"polled putc reports a TXFF timeout");
	start=timer_read_milliseconds();
	retry=serial->putc(&pl01x_test_dev,false,'y');
	elapsed=timer_read_milliseconds()-start;
	check(retry==-EAGAIN&&elapsed<100&&
		__atomic_load_n(&pl01x_test_port.tx_probe_after,__ATOMIC_ACQUIRE)==probe_after&&
		pl01x_test_regs[UART01X_DR/4]==0,
		"polled putc retry honors the stall-probe interval");
}

static void pl01x_early_clocksource_check(fdt tree){
	uint64_t frequency=pl01x_counter_frequency_from(0,tree);
	uint64_t start,elapsed;
	ssize_t ret;
	if(!tree||frequency!=62500000U){
		check(false,"build a DT clock for early counter fallback");
		return;
	}
	reset_port(UART01X_CR_UARTEN|UART011_CR_TXE,UART01X_FR_TXFF);
	pl01x_test_port.counter_frequency=frequency;
	__atomic_store_n(&pl01x_test_port.test_counter_unavailable,true,
		__ATOMIC_RELEASE);
	start=timer_read_milliseconds();
	ret=pl01x_log_write(&pl01x_test_dev,"early",5);
	elapsed=timer_read_milliseconds()-start;
	__atomic_store_n(&pl01x_test_port.test_counter_unavailable,false,
		__ATOMIC_RELEASE);
	check(ret==0&&pl01x_test_port.log_dropped==5&&
		pl01x_test_port.log_drop_pending==5&&pl01x_test_port.tx_stalled&&
		elapsed<1000,
		"DT baud with no clocksource uses finite non-panic fallback");
}

static void pl01x_boot_defer_check(void){
	size_t count=0;
	device**devices=device_bus_snapshot(&count);
	bool found=false,clean=false;
	if(!devices){
		check(false,"snapshot devices for PL01x defer state");
		return;
	}
	clean=true;
	for(size_t i=0;i<count;i++){
		device*dev=devices[i];
		if(!dev||!dev->driver||strcmp(dev->driver->id,"arm-pl01x"))continue;
		found=true;
		if(dev->defer_reason||dev->defer_node.fdt)clean=false;
	}
	device_bus_snapshot_put(devices,count);
	check(found&&clean,"boot PL01x device leaves no stale defer reason");
}

static void pl01x_fatal_tx_check(void){
	device*console;
	if(cmdline_lookup("pl01x_fatal_tx")<0)return;
	console=pl01x_boot_console_device();
	if(!console){
		check(false,"find boot-console PL01x device for fatal TX");
		return;
	}
	log_info("PL01x fatal TX selftest armed");
	__atomic_store_n(&pl01x_test_fault_tx,true,__ATOMIC_RELEASE);
	(void)serial_call_putc(console,false,'!');
	check(false,"fatal exception in boot-console putc reaches panic");
}

static int pl01x_log_selftest(void){
	ssize_t r;
	int e;
	uint64_t start,elapsed,before;
	uint64_t arch_freq,freq;
	int pinned_cpu;
	const driver*drv;
	int node=-1;
	fdt tree=NULL;
	bool stale;
	unsigned i;
	serial_configuration req,actual;

	passed=failed=0;
#if !defined(__aarch64__)
	{
		uint64_t spins=1;
		kern_panic_test_force(true);
		bool expired=pl01x_tx_expired(0,&spins);
		kern_panic_test_force(false);
		log_debug("PL01x non-arm panic deadline check: %s",
			expired?"expired":"stuck");
		check(expired,"panic deadline expires without an architectural counter");
		if(failed)return EIO;
	}
#endif
	if(!pl01x_boot_device())return ENODEV;
	pinned_cpu=pl01x_pin_current_cpu();
	pl01x_fatal_tx_check();
	check(pl01x_frame_bits_from_lcrh(3U<<UART01X_LCRH_WLEN_SHIFT)==10U&&
		pl01x_frame_bits_from_lcrh((2U<<UART01X_LCRH_WLEN_SHIFT)|
			UART01X_LCRH_PEN)==10U&&
		pl01x_frame_bits_from_lcrh((3U<<UART01X_LCRH_WLEN_SHIFT)|
			UART01X_LCRH_PEN|UART01X_LCRH_STP2)==12U&&
		pl01x_frame_bits_from_lcrh(0U)==7U,
		"frame timing uses configured data, parity and stop bits");
	{
		uint64_t spins=1;
		bool first=pl01x_tx_expired(UINT64_MAX,&spins);
		bool second=pl01x_tx_expired(UINT64_MAX,&spins);
		check(!first&&second,
			"saturated deadline uses the finite spin fallback");
	}
	reset_port(UART011_CR_TXE,UART01X_FR_TXFE);
	r=pl01x_log_write(&pl01x_test_dev,"abcd",4);
	check(r==0&&pl01x_test_port.log_dropped==4&&
		pl01x_test_port.log_drop_pending==4&&
		pl01x_test_regs[UART01X_DR/4]==0&&!pl01x_test_port.tx_stalled,
		"disabled UARTEN is rejected before writing");
	reset_port(UART01X_CR_UARTEN,UART01X_FR_TXFE);
	r=pl01x_log_write(&pl01x_test_dev,"txe",3);
	check(r==0&&pl01x_test_port.log_dropped==3&&
		pl01x_test_regs[UART01X_DR/4]==0,
		"UARTEN without TXE is rejected before writing");

	reset_port(UART01X_CR_UARTEN|UART011_CR_TXE,0);
	start=timer_read_milliseconds();
	r=pl01x_log_write(&pl01x_test_dev,"wxyz",4);
	elapsed=timer_read_milliseconds()-start;
	check(r==0&&pl01x_test_port.log_dropped==4&&
		pl01x_test_port.log_drop_pending==4&&
		pl01x_test_regs[UART01X_DR/4]=='w'&&
		pl01x_test_port.tx_stalled&&pl01x_test_port.tx_probe_after&&
		elapsed>=10&&elapsed<200,
		"missing TXFE times out at the 20ms floor and latches stalled");

	before=pl01x_test_port.log_dropped;
	start=timer_read_milliseconds();
	r=0;
	for(i=0;i<100;i++){
		ssize_t value=pl01x_log_write(&pl01x_test_dev,"x",1);
		if(value!=0){r=value;break;}
	}
	elapsed=timer_read_milliseconds()-start;
	check(r==0&&pl01x_test_port.log_dropped==before+100&&
		pl01x_test_port.log_drop_pending==before+100&&
		pl01x_test_port.tx_stalled&&elapsed<500,
		"stalled flushes drop in O(1) until the next probe");

	pl01x_test_regs[UART01X_FR/4]=UART01X_FR_TXFE;
	__atomic_store_n(&pl01x_test_port.tx_probe_after,0ULL,__ATOMIC_RELEASE);
	r=pl01x_log_write(&pl01x_test_dev,"ok",2);
	check(r==2&&!pl01x_test_port.tx_stalled&&
		pl01x_test_port.tx_probe_after==0&&
		pl01x_test_port.log_drop_pending==0&&
		pl01x_test_port.log_dropped==before+100,
		"recovery reports pending drops and clears the stalled latch");

	reset_port(UART01X_CR_UARTEN|UART011_CR_TXE,
		UART01X_FR_TXFE|UART01X_FR_BUSY);
	pl01x_test_port.baud_rate=300U;
	pl01x_test_port.tx_stalled=true;
	pl01x_test_port.tx_probe_after=0;
	start=timer_read_milliseconds();
	r=pl01x_log_write(&pl01x_test_dev,"abcd",4);
	elapsed=timer_read_milliseconds()-start;
	check(r==0&&pl01x_test_port.tx_stalled&&
		pl01x_test_port.log_dropped==4&&elapsed>=80&&elapsed<400,
		"stalled probe threshold is max(20ms, 3 frames)");
	start=timer_read_milliseconds();
	r=pl01x_log_write(&pl01x_test_dev,"x",1);
	elapsed=timer_read_milliseconds()-start;
	check(r==0&&pl01x_test_port.log_dropped==5&&elapsed<80,
		"failed probe backs off before the next stalled probe");

	reset_port(UART01X_CR_UARTEN|UART011_CR_TXE,UART01X_FR_TXFE);
	fake_acpi(0xffffU,0x3fU,115200U);
	e=pl01x_initialize_baud(&pl01x_test_dev);
	check(e==0&&pl01x_test_port.baud_rate==22U,
		"configuration accepts a baud below 300");
	pl01x_test_regs[UART01X_FR/4]=UART01X_FR_TXFE|UART01X_FR_BUSY;
	start=timer_read_milliseconds();
	r=pl01x_log_write(&pl01x_test_dev,"abcd",4);
	elapsed=timer_read_milliseconds()-start;
	check(r==0&&pl01x_test_port.log_dropped==4&&
		elapsed>=80&&elapsed<400,
		"log timing clamps a sub-300 baud rate to 300");

	reset_port(UART01X_CR_UARTEN|UART011_CR_TXE,
		UART01X_FR_TXFE|UART01X_FR_BUSY);
	r=pl01x_log_write(&pl01x_test_dev,"busy",4);
	check(r==0&&pl01x_test_port.log_dropped==4&&pl01x_test_port.tx_stalled,
		"BUSY with TXFE still times out");

	reset_port(UART01X_CR_UARTEN|UART011_CR_TXE,UART01X_FR_TXFF);
	pl01x_test_port.tx_stalled=true;
	r=pl01x_log_write(&pl01x_test_dev,"held",4);
	check(r==0&&pl01x_test_port.log_dropped==4&&
		pl01x_test_port.tx_stalled&&
		pl01x_test_port.test_tx_unstall_count==0,
		"stalled recovery waits for BUSY and TXFF to clear");

	reset_port(UART01X_CR_UARTEN|UART011_CR_TXE,UART01X_FR_TXFF);
	r=pl01x_log_write(&pl01x_test_dev,"full",4);
	check(r==0&&pl01x_test_port.log_dropped==4&&pl01x_test_port.tx_stalled,
		"full FIFO times out and latches stalled");

	reset_port(UART01X_CR_UARTEN|UART011_CR_TXE,UART01X_FR_TXFE);
	fake_acpi(156U,16U,115200U);
	e=pl01x_initialize_baud(&pl01x_test_dev);
	check(e==0&&pl01x_test_port.baud_rate==9600U,
		"valid divisor refreshes the active baud");

	drv=driver_find_by_id("arm-pl01x");
	tree=NULL;
	e=1;
	if(drv&&pl01x_dt_build(&tree,true,false,4U,&node))
		e=pl01x_dt_probe(&tree,node,drv);
	pl01x_test_dev.probe_running=false;
	check(drv&&tree&&e==0&&pl01x_test_port.pl011&&
		pl01x_test_port.mem32&&pl01x_test_port.fifo_depth==PL01X_FIFO_OLD&&
		pl01x_test_port.baud_rate==100U&&
		pl01x_test_port.counter_frequency!=0,
		"DT probe reads current-speed, fifo-size and clock-frequency");

	if(drv&&tree){
		pl01x_test_dev.status=DEVICE_STARTED;
		dt_regs(156U,16U,UART01X_FR_TXFE|UART01X_FR_RXFE);
		req=(serial_configuration){.baud_rate=100U};
		actual=(serial_configuration){0};
		e=pl01x_set_configuration(&pl01x_test_dev,&req,&actual);
		check(e==0&&actual.baud_rate==100U&&
			pl01x_test_port.baud_rate==100U,
			"DT clock configuration writes and reads a sub-300 baud rate");
	}

	tree=NULL;
	e=1;
	if(drv&&pl01x_dt_build(&tree,true,false,1U,&node))
		e=pl01x_dt_probe(&tree,node,drv);
	pl01x_test_dev.probe_running=false;
	pl01x_test_regs[UART011_CR/4]=0;
	pl01x_test_regs[UART01X_FR/4]=UART01X_FR_TXFE;
	r=pl01x_log_write(&pl01x_test_dev,"8bit",4);
	check(drv&&tree&&e==0&&!pl01x_test_port.mem32&&
		!pl01x_test_port.cr_valid&&r==4&&
		!pl01x_test_port.log_dropped&&
		(pl01x_test_regs[UART01X_DR/4]&0xffU)=='t',
		"8-bit PL011 register access does not require UARTCR");

	if(drv)pl01x_sbsa_baud_checks(drv);
	e=drv?pl01x_acpi_probe(drv,0x0eU,sizeof(uint32_t)):ENODEV;
	pl01x_test_regs[UART011_CR/4]=0;
	pl01x_test_regs[UART01X_FR/4]=UART01X_FR_TXFE;
	r=pl01x_log_write(&pl01x_test_dev,"sbsa",4);
	check(drv&&e==0&&!pl01x_test_port.cr_valid&&r==4&&
		!pl01x_test_port.log_dropped&&
		pl01x_test_regs[UART01X_DR/4]=='a',
		"SBSA SPCR UART does not require PL011 UARTCR");
	e=drv?pl01x_acpi_probe(drv,0x03U,sizeof(uint32_t)):ENODEV;
	check(drv&&e==0&&pl01x_test_port.cr_valid,
		"ACPI PL011 interface type validates UARTCR");

	tree=NULL;
	e=1;
	stale=true;
	if(drv&&pl01x_dt_build(&tree,false,true,4U,&node)){
		e=pl01x_dt_probe(&tree,node,drv);
		stale=pl01x_test_dev.defer_reason!=NULL||
			pl01x_test_dev.defer_node.fdt!=NULL;
		pl01x_test_dev.probe_running=false;
	}
	check(drv&&tree&&e==0&&!stale,
		"successful probe clears a stale clock defer reason");

#if defined(__aarch64__)
	arch_freq=arm_read_cntfrq();
#else
	arch_freq=0;
#endif
	freq=pl01x_counter_frequency();
	check(arch_freq?freq==arch_freq:freq!=0,
		"counter frequency uses CNTFRQ when present");
	fdt timer_tree=NULL;
	uint64_t fallback=0;
	if(pl01x_timer_tree_build(&timer_tree,62500000U))
		fallback=pl01x_counter_frequency_from(0,timer_tree);
	log_debug("PL01x counter fallback check: dt=62500000 fallback=%llu",
		(unsigned long long)fallback);
	check(fallback==62500000U,
		"zero CNTFRQ uses the DT timer clock-frequency fallback");
	pl01x_early_clocksource_check(timer_tree);
	check(pl01x_counter_frequency_from(50000000U,timer_tree)==50000000U,
		"nonzero counter frequency is used directly");
	log_debug("PL01x counter check: cntfrq=%llu freq=%llu",
		(unsigned long long)arch_freq,(unsigned long long)freq);

	pl01x_contention_checks();
	pl01x_panic_checks();
	log_debug("PL01x drain deadline checks begin");
	pl01x_drain_deadline_checks();
	log_debug("PL01x drain deadline checks done");
	pl01x_boot_defer_check();
	pl01x_unpin_current_cpu(pinned_cpu);
	log_info("PL01x log self test done: %u passed, %u failed",passed,failed);
	return failed?1:0;
}

REGISTER_DRIVER_SELFTEST(pl01x_log,"pl01x-log",
	"PL01x log timeout and UART enable checks",pl01x_log_selftest,SELFTEST_ALLOW_ENODEV);
