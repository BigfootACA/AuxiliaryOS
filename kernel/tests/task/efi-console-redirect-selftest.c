/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "efi-console-redir-test"
#include"../../uefi/providers/console/console-private.h"
#include"../../uefi/providers/console/keyboard-route.h"
#include<kernel/core/driver.h>
#include<sys/stat.h>
#include<kernel/fs/filesystem.h>
#include<kernel/ns/capable.h>
#include<kernel/task/task.h>
#include<kernel/tty/serial.h>
#include<kernel/tty/tty.h>
#include<kernel/tests/selftest.h>

#define REDIR_INPUT_ROUNDS 6000U
#define REDIR_INPUT_POLL_MS 20U
#define REDIR_FAULT_ROUNDS 100U
#define REDIR_RESTORE_SPINS 150U
#define REDIR_FAKE_NAME_MAX 32U
#define REDIR_RACE_ROUNDS 150U
#define REDIR_RACE_HAMMER 400U
#define REDIR_RACE_SPINS 2000U
#define REDIR_AUTH_UID 1000U
#define REDIR_AUTH_OTHER_UID 2000U

typedef struct redir_capture{
	spinlock lock;
	uint8_t out[512];
	size_t out_len;
	bool removed;
}redir_capture;

typedef struct redir_backing{
	redir_capture*cap;
	spinlock lock;
	wait_queue rx_wait;
	uint8_t rx[256];
	unsigned rx_head;
	unsigned rx_count;
}redir_backing;

static unsigned passed,failed;

static uintn_t redir_alloc_page(efi_domain*domain);
static bool read_rounds(efi_domain*domain,uintn_t page,char*received,unsigned*length,unsigned rounds);

static void check(bool success,const char*description){
	if(success)passed++;
	else{
		failed++;
		log_error("FAIL: %s",description);
	}
}

static void redir_append(redir_backing*backing,const uint8_t*data,size_t length){
	redir_capture*cap=backing->cap;
	if(!cap)return;
	spinlock_lock(&cap->lock);
	size_t room=sizeof(cap->out)-cap->out_len;
	size_t copied=length<room?length:room;
	memcpy(cap->out+cap->out_len,data,copied);
	cap->out_len+=copied;
	spinlock_unlock(&cap->lock);
}

static int redir_getc(device*dev,bool nonblock,uint8_t*byte){
	redir_backing*backing=dev->data;
	int result=0;
	(void)nonblock;
	if(!backing)return -ENODEV;
	spinlock_lock(&backing->lock);
	if(!backing->rx_count)result=-EAGAIN;
	else{
		*byte=backing->rx[backing->rx_head];
		backing->rx_head=(backing->rx_head+1)%sizeof(backing->rx);
		backing->rx_count--;
		result=1;
	}
	spinlock_unlock(&backing->lock);
	return result;
}

static int redir_putc(device*dev,bool nonblock,uint8_t byte){
	redir_backing*backing=dev->data;
	(void)nonblock;
	if(!backing)return -ENODEV;
	redir_append(backing,&byte,1);
	return 1;
}

static ssize_t redir_write(device*dev,bool nonblock,uint8_t*data,size_t length,uint32_t flags){
	redir_backing*backing=dev->data;
	(void)nonblock;
	(void)flags;
	if(!backing)return -ENODEV;
	redir_append(backing,data,length);
	return (ssize_t)length;
}

static int redir_rx_wait(device*dev,bool nonblock){
	redir_backing*backing=dev->data;
	int r=0;
	if(!backing)return ENODEV;
	spinlock_lock(&backing->lock);
	while(!backing->rx_count&&__atomic_load_n(&dev->status,__ATOMIC_ACQUIRE)==DEVICE_STARTED){
		if(nonblock){
			r=EAGAIN;
			break;
		}
		r=wait_queue_wait_guarded(&backing->rx_wait,&backing->lock);
		if(r)break;
	}
	spinlock_unlock(&backing->lock);
	if(__atomic_load_n(&dev->status,__ATOMIC_ACQUIRE)!=DEVICE_STARTED)return ENODEV;
	return r;
}

static void redir_rx_cancel(device*dev){
	redir_backing*backing=dev->data;
	if(!backing)return;
	wait_queue_wake_all(&backing->rx_wait);
}

static int redir_remove(device*dev){
	redir_backing*backing=dev->data;
	if(!backing)return 0;
	spinlock_lock(&backing->cap->lock);
	backing->cap->removed=true;
	spinlock_unlock(&backing->cap->lock);
	dev->data=NULL;
	free(backing);
	return 0;
}

static const serial_driver redir_driver={
	.driver={
		.id="efi-console-redir-test-driver",
		.name="EFI console redirection test serial",
		.type=DRIVER_SERIAL,
		.data_size=sizeof(redir_backing),
		.remove=redir_remove,
	},
	.getc=redir_getc,
	.putc=redir_putc,
	.write=redir_write,
	.rx_event_wait=redir_rx_wait,
	.rx_event_cancel=redir_rx_cancel,
};

static int redir_find_port(const char*name,uint64_t*endpoint){
	size_t written=0,total=0;
	int r=tty_inventory_snapshot(NULL,0,&written,&total);
	if(r)return r;
	tty_record*records=total?calloc(total,sizeof(*records)):NULL;
	if(!records)return ENOMEM;
	r=tty_inventory_snapshot(records,total,&written,&total);
	*endpoint=0;
	if(!r)for(size_t i=0;i<written;i++)if(!strcmp(records[i].name,name)&&records[i].connected)
		*endpoint=records[i].id;
	free(records);
	if(r)return r;
	return *endpoint?0:ENOENT;
}

static int redir_record(const char*name,tty_record*record){
	size_t written=0,total=0;
	int r=tty_inventory_snapshot(NULL,0,&written,&total);
	if(r)return r;
	tty_record*records=total?calloc(total,sizeof(*records)):NULL;
	if(!records)return ENOMEM;
	r=tty_inventory_snapshot(records,total,&written,&total);
	if(!r){
		r=ENOENT;
		for(size_t i=0;i<written;i++)if(!strcmp(records[i].name,name)&&records[i].connected){
			*record=records[i];
			r=0;
			break;
		}
	}
	free(records);
	return r;
}

static int redir_port_create(const char*name,unsigned minor,redir_capture*cap,device**backend,uint64_t*endpoint){
	*cap=(redir_capture){0};
	spinlock_init(&cap->lock);
	device*dev=device_create_by_driver(&redir_driver.driver);
	if(!dev)return ENOMEM;
	redir_backing*backing=dev->data;
	backing->cap=cap;
	spinlock_init(&backing->lock);
	backing->rx_wait=(wait_queue)wait_queue_initiator("efi-redir-fake-rx");
	strlcpy(dev->id,name,sizeof(dev->id));
	__atomic_store_n(&dev->status,DEVICE_STARTED,__ATOMIC_RELEASE);
	int r=tty_register_port(name,252,minor,dev);
	if(r){
		free(backing);
		dev->data=NULL;
		device_mem_free_all(dev);
		free(dev);
		return r;
	}
	r=redir_find_port(name,endpoint);
	if(r){
		(void)driver_call_remove(dev);
		device_mem_free_all(dev);
		free(dev);
		return r;
	}
	*backend=dev;
	return 0;
}

static void redir_feed(device*dev,const char*text){
	if(!dev||!dev->data)return;
	redir_backing*backing=dev->data;
	spinlock_lock(&backing->lock);
	size_t length=strlen(text);
	for(size_t i=0;i<length&&backing->rx_count<sizeof(backing->rx);i++){
		unsigned tail=(backing->rx_head+backing->rx_count)%sizeof(backing->rx);
		backing->rx[tail]=(uint8_t)text[i];
		backing->rx_count++;
	}
	spinlock_unlock(&backing->lock);
	wait_queue_wake_all(&backing->rx_wait);
}

static bool redir_captured(redir_capture*cap,const char*text){
	bool found=false;
	size_t length=strlen(text);
	spinlock_lock(&cap->lock);
	for(size_t i=0;i+length<=cap->out_len;i++)if(!memcmp(cap->out+i,text,length)){
		found=true;
		break;
	}
	spinlock_unlock(&cap->lock);
	return found;
}

static void redir_port_destroy(device*dev){
	if(!dev)return;
	int r=EBUSY;
	for(unsigned spin=0;spin<REDIR_RESTORE_SPINS&&r;spin++){
		r=driver_call_remove(dev);
		if(r)task_msleep(20);
	}
	if(r){
		log_error("fake serial port removal did not settle: %s",strerror(r));
		return;
	}
	device_mem_free_all(dev);
	free(dev);
}

typedef struct redir_race_slot{
	efi_domain*domain;
	efi_domain*rival;
	struct redir_race_control*ctl;
	uint64_t endpoint;
	unsigned acquires;
	int rc;
	int error;
	bool done;
}redir_race_slot;

typedef struct redir_race_control{
	unsigned issued;
	unsigned arrived;
	unsigned proceed;
	unsigned released;
	unsigned rounds;
	unsigned exclusive;
	unsigned doubles;
	unsigned overlaps;
	bool stop;
}redir_race_control;

static int redir_race_select(redir_race_slot*slot,uint64_t endpoint){
	int r=efi_console_select(slot->domain,
		EFI_CONSOLE_SOURCE_STANDARD_INPUT,endpoint);
	if(r!=0&&r!=EBUSY&&r!=EAGAIN&&!slot->error)slot->error=r;
	return r;
}

static int redir_owner_hammer_task(void*arg){
	redir_race_slot*slot=arg;
	redir_race_control*ctl=slot->ctl;
	for(unsigned round=0;round<REDIR_RACE_HAMMER;round++){
		if(__atomic_load_n(&ctl->stop,__ATOMIC_ACQUIRE))break;
		if(!redir_race_select(slot,slot->endpoint)){
			slot->acquires++;
			(void)redir_race_select(slot,0);
		}
		task_yield();
	}
	__atomic_store_n(&slot->done,true,__ATOMIC_RELEASE);
	return 0;
}

static int redir_owner_round_task(void*arg){
	redir_race_slot*slot=arg;
	redir_race_control*ctl=slot->ctl;
	unsigned seen=0;
	for(;;){
		while(__atomic_load_n(&ctl->issued,__ATOMIC_ACQUIRE)==seen){
			if(__atomic_load_n(&ctl->stop,__ATOMIC_ACQUIRE))
				goto finished;
			task_yield();
		}
		seen++;
		slot->rc=redir_race_select(slot,slot->endpoint);
		__atomic_fetch_add(&ctl->arrived,1,__ATOMIC_SEQ_CST);
		while(__atomic_load_n(&ctl->proceed,__ATOMIC_SEQ_CST)<seen){
			if(__atomic_load_n(&ctl->stop,__ATOMIC_ACQUIRE))
				goto finished;
			task_yield();
		}
		(void)redir_race_select(slot,0);
		__atomic_fetch_add(&ctl->released,1,__ATOMIC_SEQ_CST);
	}
finished:
	__atomic_store_n(&slot->done,true,__ATOMIC_RELEASE);
	return 0;
}

static void redir_owner_race_join(task*workers[2]){
	for(unsigned i=0;i<2;i++)if(workers[i]){
		while(task_join(workers[i],NULL)==EINTR);
		workers[i]=NULL;
	}
}

static bool redir_owner_race_spawn(task*workers[2],int(*entry)(void*),
	redir_race_slot*slot_a,redir_race_slot*slot_b,const char*name){
	redir_race_slot*slots[2]={slot_a,slot_b};
	for(unsigned i=0;i<2;i++){
		workers[i]=task_create_kernel_ex(name,entry,slots[i],
			TASK_PRIORITY_DEFAULT,false);
		if(!workers[i])return false;
		if(task_start(workers[i]))return false;
	}
	return true;
}

static void owner_race_test(efi_domain*domain,efi_domain*other){
	redir_capture cap={0};
	device*dev=NULL;
	uint64_t id=0;
	redir_race_control ctl={0};
	redir_race_slot slot_a={0},slot_b={0};
	task*workers[2]={0};
	efi_console_source input=EFI_CONSOLE_SOURCE_STANDARD_INPUT;
	if(redir_port_create("tty-redir-fake-r",43,&cap,&dev,&id))return;
	slot_a=(redir_race_slot){
		.domain=domain,.rival=other,.ctl=&ctl,.endpoint=id,
	};
	slot_b=(redir_race_slot){
		.domain=other,.rival=domain,.ctl=&ctl,.endpoint=id,
	};
	if(!redir_owner_race_spawn(workers,redir_owner_hammer_task,&slot_a,
		&slot_b,"efi-redir-owner-hammer")){
		check(false,"spawn two hammer tasks racing one input endpoint");
		goto cleanup;
	}
	check(true,"spawn two hammer tasks racing one input endpoint");
	for(unsigned spin=0;spin<REDIR_RACE_SPINS;spin++){
		if(__atomic_load_n(&slot_a.done,__ATOMIC_ACQUIRE)&&
			__atomic_load_n(&slot_b.done,__ATOMIC_ACQUIRE))break;
		task_msleep(5);
	}
	check(__atomic_load_n(&slot_a.done,__ATOMIC_ACQUIRE)&&
		__atomic_load_n(&slot_b.done,__ATOMIC_ACQUIRE),
		"both hammer racers finish without wedging the owner table");
	check(!slot_a.error&&!slot_b.error,
		"the hammer only sees ownership results from the input select");
	check(slot_a.acquires>0&&slot_b.acquires>0,
		"each hammer racer wins the input port at least once");
	redir_owner_race_join(workers);
	check(!efi_console_select(domain,input,0)&&
		!efi_console_select(other,input,0)&&
		efi_console_bound(domain,input)==0&&
		efi_console_bound(other,input)==0,
		"both Runtimes sit back on the boot console after the hammer");
	ctl=(redir_race_control){0};
	slot_a=(redir_race_slot){
		.domain=domain,.rival=other,.ctl=&ctl,.endpoint=id,
	};
	slot_b=(redir_race_slot){
		.domain=other,.rival=domain,.ctl=&ctl,.endpoint=id,
	};
	if(!redir_owner_race_spawn(workers,redir_owner_round_task,&slot_a,
		&slot_b,"efi-redir-owner-round")){
		check(false,"spawn two barrier racers for one input endpoint");
		goto cleanup;
	}
	check(true,"spawn two barrier racers for one input endpoint");
	unsigned timed_out=0;
	for(unsigned round=0;round<REDIR_RACE_ROUNDS;round++){
		__atomic_store_n(&ctl.arrived,0,__ATOMIC_SEQ_CST);
		__atomic_store_n(&ctl.released,0,__ATOMIC_SEQ_CST);
		__atomic_store_n(&ctl.issued,round+1,__ATOMIC_SEQ_CST);
		unsigned spins=0;
		while(__atomic_load_n(&ctl.arrived,__ATOMIC_ACQUIRE)<2&&
			spins<REDIR_RACE_SPINS){task_msleep(2);spins++;}
		if(__atomic_load_n(&ctl.arrived,__ATOMIC_ACQUIRE)<2){
			timed_out++;
			break;
		}
		unsigned wins=0,rejects=0;
		if(slot_a.rc==0)wins++;
		if(slot_b.rc==0)wins++;
		if(slot_a.rc==EBUSY)rejects++;
		if(slot_b.rc==EBUSY)rejects++;
		if(wins==2)ctl.doubles++;
		if(wins==1&&rejects==1)ctl.exclusive++;
		if(efi_console_bound(domain,input)==id&&
			efi_console_bound(other,input)==id)ctl.overlaps++;
		ctl.rounds++;
		__atomic_store_n(&ctl.proceed,round+1,__ATOMIC_SEQ_CST);
		spins=0;
		while(__atomic_load_n(&ctl.released,__ATOMIC_ACQUIRE)<2&&
			spins<REDIR_RACE_SPINS){task_msleep(2);spins++;}
		if(__atomic_load_n(&ctl.released,__ATOMIC_ACQUIRE)<2){
			timed_out++;
			break;
		}
	}
	__atomic_store_n(&ctl.stop,true,__ATOMIC_RELEASE);
	redir_owner_race_join(workers);
	check(!timed_out&&ctl.rounds==REDIR_RACE_ROUNDS,
		"every concurrent acquire round settles without a racer stall");
	check(ctl.doubles==0,
		"one Runtime wins each concurrent acquire round");
	check(ctl.overlaps==0,
		"a rejected Runtime never shares the bound port");
	check(ctl.exclusive==REDIR_RACE_ROUNDS,
		"each round leaves exactly one owner and one rejection");
	check(!slot_a.error&&!slot_b.error,
		"the barrier rounds only saw ownership results from select");
cleanup:
	__atomic_store_n(&ctl.stop,true,__ATOMIC_RELEASE);
	for(unsigned spin=0;spin<REDIR_RACE_SPINS;spin++){
		if(__atomic_load_n(&slot_a.done,__ATOMIC_ACQUIRE)&&
			__atomic_load_n(&slot_b.done,__ATOMIC_ACQUIRE))break;
		task_msleep(2);
	}
	redir_owner_race_join(workers);
	(void)efi_console_select(domain,input,0);
	(void)efi_console_select(other,input,0);
	check(!efi_console_select(domain,input,id)&&
		efi_console_bound(domain,input)==id,
		"one Runtime still acquires the raced port after the races");
	check(efi_console_select(other,input,id)==EBUSY,
		"the other Runtime stays rejected while the port is owned");
	check(!efi_console_select(domain,input,0)&&
		!efi_console_select(other,input,id)&&
		!efi_console_select(other,input,0),
		"ownership transfers cleanly after the port is released");
	redir_port_destroy(dev);
}

static efi_domain*redir_route_target;
static bool redir_route_entered;
static bool redir_route_release;
static bool redir_route_abandon;

static void redir_route_gate(efi_domain*domain,efi_console_device*device){
	(void)device;
	if(domain!=redir_route_target)return;
	__atomic_store_n(&redir_route_entered,true,__ATOMIC_RELEASE);
	while(!__atomic_load_n(&redir_route_release,__ATOMIC_ACQUIRE)){
		if(__atomic_load_n(&redir_route_abandon,__ATOMIC_ACQUIRE))task_exit(0);
		task_msleep(1);
	}
}

typedef struct redir_route_call{
	efi_domain*source;
	efi_key_data key;
}redir_route_call;

static int redir_route_task(void*data){
	redir_route_call*call=data;
	efi_console_route_key(call->source,&call->key);
	return 0;
}

static void route_lifetime_test(efi_domain*source){
	redir_capture cap={0};
	device*dev=NULL;
	uint64_t id=0;
	char received[64];
	unsigned length=0;
	efi_domain*target=efi_domain_create(9,EFI_EXECUTION_EL0);
	task*route=NULL;
	uintn_t page=0;
	int destroyed=-1;
	if(!target||efi_execution_tables_create(target)||
		redir_port_create("tty-redir-route",46,&cap,&dev,&id)){
		check(false,"prepare cross-Runtime key routing fixture");
		goto done;
	}
	page=redir_alloc_page(target);
	check(page!=0&&!efi_console_select(target,EFI_CONSOLE_SOURCE_STANDARD_INPUT,id),
		"redirect the target Runtime before host key fan-out");
	if(!page)goto done;
	redir_route_call call={.source=source,.key={.key={.unicode_char=L'k'}}};
	redir_route_target=target;
	redir_route_entered=redir_route_release=redir_route_abandon=false;
	efi_console_test_route_hook=redir_route_gate;
	route=task_create_kernel_ex("efi-redir-route",redir_route_task,&call,
		TASK_PRIORITY_DEFAULT,false);
	if(!route||task_start(route)){
		check(false,"start a host key route during a target teardown");
		goto done;
	}
	for(unsigned spin=0;spin<REDIR_RACE_SPINS&&
		!__atomic_load_n(&redir_route_entered,__ATOMIC_ACQUIRE);spin++)task_msleep(1);
	bool entered=__atomic_load_n(&redir_route_entered,__ATOMIC_ACQUIRE);
	check(entered,
		"host key fan-out reaches the target's standard input");
	if(!entered){
		redir_route_release=true;
		while(task_join(route,NULL)==EINTR);
		route=NULL;
		goto done;
	}
	destroyed=efi_domain_destroy(target);
	check(destroyed==EBUSY,
		"a target being destroyed stays alive while host keys route to it");
	if(destroyed==EBUSY)redir_route_release=true;
	else if(!destroyed)redir_route_abandon=true;
	else redir_route_release=true;
	while(task_join(route,NULL)==EINTR);
	route=NULL;
	if(destroyed==EBUSY){
		check(read_rounds(target,page,received,&length,20)&&length==1&&received[0]=='k',
			"the routed key survives the refused target teardown");
		check(!efi_domain_destroy(target),"destroy the target after routing completes");
	}
	if(!destroyed)goto done;
done:
	if(route){
		redir_route_release=true;
		while(task_join(route,NULL)==EINTR);
	}
	efi_console_test_route_hook=NULL;
	redir_route_target=NULL;
	if(target){
		(void)efi_domain_destroy(target);
		efi_domain_unref(target);
	}
	redir_port_destroy(dev);
}

static void quiesce_recovery_test(efi_domain*domain,efi_domain*other,uintn_t page){
	efi_console_state*state=efi_provider_state(domain,EFI_PROVIDER_CONSOLE);
	redir_capture cap={0};
	device*dev=NULL;
	uint64_t id=0;
	char received[64];
	unsigned length=0;
	if(!state||redir_port_create("tty-redir-quiesce",47,&cap,&dev,&id))return;
	check(!efi_console_select(domain,EFI_CONSOLE_SOURCE_STANDARD_INPUT,id)&&
		efi_console_bound(domain,EFI_CONSOLE_SOURCE_STANDARD_INPUT)==id,
		"redirect ConIn before exercising a failed handoff");
	efi_console_quiesce(domain,state);
	mutex_lock_uninterruptible(&state->devices_lock);
	bool retained=state->standard_input->keys_rx&&
		state->standard_input->input_owner_endpoint==id;
	mutex_unlock(&state->devices_lock);
	check(retained,"console quiesce retains the input subscription and owner");
	int rival=efi_console_select(other,EFI_CONSOLE_SOURCE_STANDARD_INPUT,id);
	if(!rival)(void)efi_console_select(other,EFI_CONSOLE_SOURCE_STANDARD_INPUT,0);
	check(rival==EBUSY,"a failed handoff does not release the Runtime's input owner");
	(void)efi_providers_refresh(domain);
	redir_feed(dev,"resume\r");
	check(read_rounds(domain,page,received,&length,600)&&length==6&&!memcmp(received,"resume",6),
		"input resumes after a quiesced handoff is abandoned");
	check(!efi_console_select(domain,EFI_CONSOLE_SOURCE_STANDARD_INPUT,0),
		"release the retained input owner after the handoff test");
	redir_port_destroy(dev);
}

static efi_console_device*standard_of(efi_domain*domain,efi_console_source source){
	efi_console_state*state=efi_provider_state(domain,EFI_PROVIDER_CONSOLE);
	if(!state)return NULL;
	switch(source){
		case EFI_CONSOLE_SOURCE_STANDARD_INPUT:return state->standard_input;
		case EFI_CONSOLE_SOURCE_STANDARD_OUTPUT:return state->standard_output;
		case EFI_CONSOLE_SOURCE_STANDARD_ERROR:return state->standard_error;
		default:return NULL;
	}
}

static void redir_path(efi_domain*domain,efi_console_source source,uint64_t*endpoint,uint64_t*backend){
	*endpoint=*backend=0;
	efi_console_device*device=standard_of(domain,source);
	if(!device||!device->backing)return;
	efi_console_state*state=efi_provider_state(domain,EFI_PROVIDER_CONSOLE);
	mutex_lock_uninterruptible(&state->devices_lock);
	console_device_path path;
	efi_console_backing*backing=(void*)mm_phys_to_virt(device->backing);
	memcpy(&path,backing->path,sizeof(path));
	mutex_unlock(&state->devices_lock);
	*endpoint=path.endpoint;
	*backend=path.backend;
}

static efi_status call(efi_domain*domain,efi_console_method method,const uint64_t*args){
	return efi_provider_invoke(domain,EFI_PROVIDER_CONSOLE,method,args);
}

/*
 * Serial ports are the connected input and output endpoints whose backend
 * differs from the boot console: PL011 ttyAMA* first, then ns16550 ttyS*.
 */
static int find_ports(uint64_t*console,uint64_t*pl011,uint64_t*ns16550){
	size_t written=0,total=0;
	int r=tty_inventory_snapshot(NULL,0,&written,&total);
	if(r)return r;
	tty_record*records=total?calloc(total,sizeof(*records)):NULL;
	if(!records)return ENOMEM;
	r=tty_inventory_snapshot(records,total,&written,&total);
	if(r||written<total){
		free(records);
		return r?r:EAGAIN;
	}
	uint64_t console_backend=0;
	*console=*pl011=*ns16550=0;
	for(size_t i=0;i<written;i++)
		if(records[i].connected&&records[i].console){
			*console=records[i].id;
			console_backend=records[i].backend_id;
			break;
		}
	if(*console)for(size_t i=0;i<written;i++){
		tty_record*record=&records[i];
		if(!record->connected||!record->input||!record->output||record->backend_id==console_backend)continue;
		if(!*pl011&&!strncmp(record->name,"ttyAMA",6))*pl011=record->id;
		else if(!*ns16550&&!strncmp(record->name,"ttyS",4))*ns16550=record->id;
	}
	free(records);
	return *console&&*pl011?0:ENODEV;
}

static uintn_t redir_alloc_page(efi_domain*domain){
	uintn_t page=0;
	if(efi_domain_allocate_owned(domain,efi_bs_data,1,VM_READ|VM_WRITE,&page))return 0;
	return page;
}

static bool put_line(efi_domain*domain,uintn_t page,const char*ascii){
	char16 line[64];
	size_t i=0;
	for(;ascii[i]&&i+1<ARRAYLEN(line);i++)line[i]=ascii[i];
	line[i]=0;
	return !mm_copy_to_user(domain->mm,page,line,(i+1)*sizeof(char16));
}

static bool text_line(efi_domain*domain,efi_console_source source,uintn_t page,const char*line){
	efi_execution_tables*tables=(void*)mm_phys_to_virt(domain->tables);
	efi_simple_text_output_protocol*target=source==EFI_CONSOLE_SOURCE_STANDARD_ERROR?tables->system.con_stderr:tables->system.con_stdout;
	if(!put_line(domain,page,line))return false;
	uint64_t args[8]={(uintn_t)target,page};
	return call(domain,EFI_CONSOLE_TEXT_OUTPUT,args)==EFI_SUCCESS;
}

static bool read_rounds(efi_domain*domain,uintn_t page,char*received,unsigned*length,unsigned rounds){
	efi_execution_tables*tables=(void*)mm_phys_to_virt(domain->tables);
	uint64_t args[8]={(uintn_t)tables->system.con_stdin_handle,page+512};
	unsigned got=0;
	*length=0;
	for(unsigned round=0;round<rounds;round++){
		efi_input_key key={0};
		efi_status status=call(domain,EFI_CONSOLE_INPUT_READ,args);
		if(status==EFI_NOT_READY){
			task_msleep(REDIR_INPUT_POLL_MS);
			continue;
		}
		if(status!=EFI_SUCCESS)return false;
		if(mm_copy_from_user(domain->mm,&key,page+512,sizeof(key)))return false;
		if(key.unicode_char==CHAR_CARRIAGE_RETURN)break;
		if(key.scan_code||key.unicode_char<0x20||key.unicode_char>0x7F)return false;
		if(got<63)received[got++]=(char)key.unicode_char;
	}
	received[got]=0;
	*length=got;
	return got!=0;
}

static bool read_line(efi_domain*domain,uintn_t page,char*received,unsigned*length){
	return read_rounds(domain,page,received,length,REDIR_INPUT_ROUNDS);
}

static void input_read_ex_test(efi_domain*domain,uintn_t page){
	efi_console_state*console=efi_provider_state(domain,EFI_PROVIDER_CONSOLE);
	uint64_t args[8]={console->standard_input->input_ex_address,page+512};
	efi_key_data sentinel={.key={.scan_code=0x5a,.unicode_char=L'X'}};
	efi_key_data key={0};
	if(mm_copy_to_user(domain->mm,page+512,&sentinel,sizeof(sentinel))){
		check(false,"prepare ReadKeyStrokeEx output sentinel");
		return;
	}
	check(call(domain,EFI_CONSOLE_INPUT_EX_READ,args)==EFI_NOT_READY,
		"ReadKeyStrokeEx returns EFI_NOT_READY before input");
	check(!mm_copy_from_user(domain->mm,&key,page+512,sizeof(key))&&
		key.key.scan_code==sentinel.key.scan_code&&
		key.key.unicode_char==sentinel.key.unicode_char,
		"ReadKeyStrokeEx leaves KeyData untouched on EFI_NOT_READY");
}

static void release_context(void*context){
	efi_domain_unref(context);
}

static void app_test(efi_domain*domain){
	char*argv[]={"/efi/console-redir-probe.efi",NULL};
	task*child=user_task_create_format_args("efi-console-redir-probe",argv[0],argv,NULL,"efi-arm64",
		efi_domain_ref(domain),release_context);
	check(child!=NULL,"prepare native console redirection fixture");
	if(!child)return;
	task*pin=task_get(child);
	int code=-1;
	if(task_start(child)){
		check(false,"start native console redirection fixture");
		user_task_discard(child);
	}else check(
		!task_join(child,&code)&&!code&&pin->image_status_valid&&pin->image_status==EFI_SUCCESS,
		"native redirected SystemTable TextOut, ConIn and StdErr contract passes"
	);
	task_put(pin);
}

static void destroy(efi_domain*domain){
	if(!domain)return;
	check(!efi_domain_destroy(domain),"destroy redirected Runtime after its calls finish");
	efi_domain_info info;
	check(
		!efi_domain_query(domain,&info)&&info.state==EFI_DOMAIN_DEAD&&info.free_pages==info.pages,
		"redirected console interfaces and subscriptions leave no physical pool allocations"
	);
	selftest_wait_while(__atomic_load_n(&domain->refs,__ATOMIC_ACQUIRE)!=1)task_msleep(1);
	check(__atomic_load_n(&domain->refs,__ATOMIC_ACQUIRE)==1,"redirected subscriptions do not retain a destroyed Runtime");
	efi_domain_unref(domain);
}

/*
 * Recovery and authorization coverage for redirected consoles: vendor device
 * path consistency while rebound, worker revival through a reselect, automatic
 * restore when a bound port is removed, and one input owner per port checked
 * through both the kernel helper and the provider methods.
 */
static void recovery_test(efi_domain*domain,efi_domain*other,uintn_t page){
	efi_console_state*state=efi_provider_state(domain,EFI_PROVIDER_CONSOLE);
	redir_capture capA={0},capB={0},capC={0};
	device*devA=NULL,*devB=NULL,*devC=NULL;
	uint64_t idA=0,idB=0,idC=0;
	tty_record recordA={0};
	char received[64];
	char foreign[64];
	unsigned length=0,foreign_length=0;
	uintn_t other_page=0;
	bool restored=false,faulted=false;
	if(!state)return;
	check(
		!redir_port_create("tty-redir-fake-a",40,&capA,&devA,&idA)&&
		!redir_port_create("tty-redir-fake-b",41,&capB,&devB,&idB)&&
		!redir_port_create("tty-redir-fake-c",42,&capC,&devC,&idC),
		"create fake serial ports for redirection recovery checks"
	);
	if(!devA||!devB||!devC)goto cleanup;
	check(!redir_record("tty-redir-fake-a",&recordA),"read the fake serial inventory record");
	check(!efi_console_select(domain,EFI_CONSOLE_SOURCE_STANDARD_OUTPUT,idA)&&
		efi_console_bound(domain,EFI_CONSOLE_SOURCE_STANDARD_OUTPUT)==idA,
		"ConOut rebinds onto a fake serial port");
	uint64_t path_endpoint=0,path_backend=0;
	redir_path(domain,EFI_CONSOLE_SOURCE_STANDARD_OUTPUT,&path_endpoint,&path_backend);
	check(path_endpoint==idA&&path_backend==recordA.backend_id,
		"the redirected vendor device path keeps endpoint and backend in step");
	check(text_line(domain,EFI_CONSOLE_SOURCE_STANDARD_OUTPUT,page,"REDIR-FAKE-WRITE\r\n")&&
		redir_captured(&capA,"REDIR-FAKE-WRITE"),
		"ConOut bytes land on the bound fake serial port");
	check(!efi_console_select(domain,EFI_CONSOLE_SOURCE_STANDARD_INPUT,idB)&&
		efi_console_bound(domain,EFI_CONSOLE_SOURCE_STANDARD_INPUT)==idB,
		"ConIn rebinds onto a second fake serial port");
	redir_feed(devB,"worker1\r");
	check(read_rounds(domain,page,received,&length,600)&&length==7&&!memcmp(received,"worker1",7),
		"the first redirected fake-port keystroke batch arrives");
	efi_console_worker_stop(state);
	check(!efi_console_select(domain,EFI_CONSOLE_SOURCE_STANDARD_INPUT,idB),
		"reselecting the bound input port is accepted");
	redir_feed(devB,"worker2\r");
	check(read_rounds(domain,page,received,&length,600)&&length==7&&!memcmp(received,"worker2",7),
		"reselecting the bound input port revives keystroke delivery");
	for(unsigned round=0;round<REDIR_FAULT_ROUNDS&&!faulted;round++){
		efi_console_worker_stop(state);
		if(efi_console_select(domain,EFI_CONSOLE_SOURCE_STANDARD_INPUT,idB)){
			faulted=true;
			break;
		}
		redir_feed(devB,"z\r");
		if(!read_rounds(domain,page,received,&length,8)||length!=1||received[0]!='z')faulted=true;
	}
	check(!faulted,"input delivery stays alive across repeated quiesce and reselect cycles");
	check(!efi_console_select(domain,EFI_CONSOLE_SOURCE_STANDARD_ERROR,idA)&&
		efi_console_bound(domain,EFI_CONSOLE_SOURCE_STANDARD_ERROR)==idA,
		"StdErr rebinds onto the first fake serial port");
	redir_port_destroy(devA);
	devA=NULL;
	redir_port_destroy(devB);
	devB=NULL;
	for(unsigned spin=0;spin<REDIR_RESTORE_SPINS;spin++){
		restored=
			efi_console_bound(domain,EFI_CONSOLE_SOURCE_STANDARD_OUTPUT)==0&&
			efi_console_bound(domain,EFI_CONSOLE_SOURCE_STANDARD_INPUT)==0&&
			efi_console_bound(domain,EFI_CONSOLE_SOURCE_STANDARD_ERROR)==0;
		if(restored)break;
		task_msleep(20);
	}
	check(restored,"removing a bound serial port automatically restores the standard consoles");
	check(text_line(domain,EFI_CONSOLE_SOURCE_STANDARD_OUTPUT,page,"REDIR-POST-REMOVE-OK\r\n"),
		"console writes keep working on the boot console after a bound port disappears");
	check(!efi_console_select(domain,EFI_CONSOLE_SOURCE_STANDARD_OUTPUT,0)&&
		!efi_console_select(domain,EFI_CONSOLE_SOURCE_STANDARD_INPUT,0)&&
		!efi_console_select(domain,EFI_CONSOLE_SOURCE_STANDARD_ERROR,0),
		"selecting zero still restores after the automatic recovery");
	check(!efi_console_select(domain,EFI_CONSOLE_SOURCE_STANDARD_INPUT,idC)&&
		efi_console_bound(domain,EFI_CONSOLE_SOURCE_STANDARD_INPUT)==idC,
		"ConIn rebinds onto the third fake serial port after the automatic restore");
	check(efi_console_select(other,EFI_CONSOLE_SOURCE_STANDARD_INPUT,idC)==EBUSY,
		"a second Runtime cannot take over an owned input port");
	check(efi_console_bound(other,EFI_CONSOLE_SOURCE_STANDARD_INPUT)==0,
		"the refused takeover leaves the other Runtime on its boot console");
	redir_feed(devC,"yours\r");
	check(read_rounds(domain,page,received,&length,600)&&length==5&&!memcmp(received,"yours",5),
		"only the owning Runtime receives the redirected keystrokes");
	other_page=redir_alloc_page(other);
	check(other_page!=0,"allocate a transfer page for the second Runtime");
	bool leaked=read_rounds(other,other_page,foreign,&foreign_length,50)||foreign_length;
	if(leaked)log_error("the other Runtime read \"%s\"",foreign);
	check(!leaked,
		"key bytes on an owned input port never reach another Runtime");
	check(!efi_console_select(other,EFI_CONSOLE_SOURCE_STANDARD_INPUT,0),
		"endpoint zero restores even while another Runtime owns redirected input");
	check(efi_console_select(other,EFI_CONSOLE_SOURCE_STANDARD_INPUT,idC)==EBUSY,
		"restoring the boot console must not strand the prior owner's redirect");
	check(efi_console_bound(domain,EFI_CONSOLE_SOURCE_STANDARD_INPUT)==idC,
		"restoring the boot console must not strand the prior owner's redirect");
	redir_feed(devC,"after-restore\r");
	check(read_rounds(domain,page,received,&length,600)&&
		length==13&&!memcmp(received,"after-restore",13)&&
		!read_rounds(other,other_page,foreign,&foreign_length,50)&&!foreign_length,
		"restoring another Runtime leaves redirected input attached to its owner");
	check(!efi_console_select(domain,EFI_CONSOLE_SOURCE_STANDARD_INPUT,0),
		"the owner releases the redirected input endpoint");
	uint64_t margs[8]={0};
	margs[0]=EFI_CONSOLE_SOURCE_STANDARD_OUTPUT;
	margs[1]=idC;
	check(!call(domain,EFI_CONSOLE_SELECT,margs)&&
		efi_console_bound(domain,EFI_CONSOLE_SOURCE_STANDARD_OUTPUT)==idC,
		"the provider select method redirects ConOut inside the calling Runtime");
	uint64_t reported=0;
	margs[1]=page+1024;
	check(!call(domain,EFI_CONSOLE_BOUND,margs)&&
		!mm_copy_from_user(domain->mm,&reported,page+1024,sizeof(reported))&&reported==idC,
		"the provider bound method reports the redirected ConOut endpoint");
	margs[0]=EFI_CONSOLE_SOURCE_STANDARD_INPUT;
	margs[1]=other_page+1024;
	check(call(other,EFI_CONSOLE_BOUND,margs)==EFI_SUCCESS&&
		!mm_copy_from_user(other->mm,&reported,other_page+1024,sizeof(reported))&&!reported,
		"the provider bound method keeps each Runtime's own binding view");
	margs[0]=EFI_CONSOLE_SOURCE_TTY;
	margs[1]=idC;
	check(call(domain,EFI_CONSOLE_SELECT,margs)==EFI_INVALID_PARAMETER,
		"the provider select method rejects the physical TTY role");
	margs[0]=EFI_CONSOLE_SOURCE_STANDARD_INPUT;
	margs[1]=idB;
	check(call(domain,EFI_CONSOLE_SELECT,margs)==EFI_NOT_FOUND,
		"the provider select method reports a removed endpoint as missing");
	margs[0]=EFI_CONSOLE_SOURCE_STANDARD_OUTPUT;
	margs[1]=0;
	check(!call(domain,EFI_CONSOLE_SELECT,margs)&&
		efi_console_bound(domain,EFI_CONSOLE_SOURCE_STANDARD_OUTPUT)==0,
		"the provider select method restores the boot console with endpoint zero");
	margs[0]=EFI_CONSOLE_SOURCE_TTY;
	margs[1]=page+1024;
	check(call(domain,EFI_CONSOLE_BOUND,margs)==EFI_INVALID_PARAMETER,
		"the provider bound method rejects the physical TTY role");
	margs[0]=EFI_CONSOLE_SOURCE_STANDARD_OUTPUT;
	margs[1]=0;
	check(call(domain,EFI_CONSOLE_BOUND,margs)==EFI_INVALID_PARAMETER,
		"the provider bound method rejects a missing output buffer");
cleanup:
	redir_port_destroy(devC);
	redir_port_destroy(devB);
	redir_port_destroy(devA);
}

static bool redir_default_bound(efi_console_state*state,uint64_t endpoint){
	bool bound;
	mutex_lock_uninterruptible(&state->devices_lock);
	efi_console_device*input=state->standard_input;
	efi_console_device*output=state->standard_output;
	bound=input&&output&&input->endpoint&&input->keys_rx&&output->endpoint&&
		!input->bound_endpoint&&!output->bound_endpoint&&
		input->record.id==endpoint&&output->record.id==endpoint;
	mutex_unlock(&state->devices_lock);
	return bound;
}

static bool redir_wait_default(efi_console_state*state,uint64_t endpoint){
	for(unsigned spin=0;spin<REDIR_RESTORE_SPINS;spin++){
		(void)efi_providers_refresh(state->domain);
		if(redir_default_bound(state,endpoint))return true;
		task_msleep(20);
	}
	return false;
}

static void default_recovery_test(uint64_t console){
	redir_capture cap={0};
	device*dev=NULL;
	uint64_t fake=0;
	efi_domain*domain=efi_domain_create(9,EFI_EXECUTION_EL0);
	if(!domain||efi_execution_tables_create(domain)||
		redir_port_create("tty-redir-default",45,&cap,&dev,&fake)){
		check(false,"prepare default console recovery fixture");
		goto done;
	}
	efi_console_state*state=efi_provider_state(domain,EFI_PROVIDER_CONSOLE);
	if(!state||!state->standard_input||!state->standard_output){
		check(false,"find default console devices");
		goto done;
	}
	mutex_lock_uninterruptible(&state->devices_lock);
	efi_console_device*input=state->standard_input;
	efi_console_device*output=state->standard_output;
	if(input->keys_rx)tty_rx_unsubscribe(input->keys_rx);
	input->keys_rx=NULL;
	tty_endpoint_put(input->endpoint);
	input->endpoint=NULL;
	input->boot_endpoint=0;
	input->record=(tty_record){0};
	mutex_lock_uninterruptible(&output->text_lock);
	tty_endpoint_put(output->endpoint);
	output->endpoint=NULL;
	output->boot_endpoint=0;
	output->record=(tty_record){0};
	mutex_unlock(&output->text_lock);
	state->inventory_generation=UINT64_MAX;
	mutex_unlock(&state->devices_lock);
	check(redir_wait_default(state,console),
		"default consoles attach when a boot console appears after table creation");
	tty_record record;
	tty_endpoint*endpoint=tty_endpoint_get_by_id(fake);
	bool staged=endpoint&&!tty_endpoint_record_get(endpoint,&record);
	if(endpoint)tty_endpoint_put(endpoint);
	mutex_lock_uninterruptible(&state->devices_lock);
	if(staged){
		endpoint=tty_endpoint_get_by_id(fake);
		staged=endpoint&&!efi_console_rebind_standard(input,endpoint,0,&record);
	}
	if(staged){
		endpoint=tty_endpoint_get_by_id(fake);
		staged=endpoint&&!efi_console_rebind_standard(output,endpoint,0,&record);
	}
	input->boot_endpoint=output->boot_endpoint=fake;
	state->inventory_generation=UINT64_MAX;
	mutex_unlock(&state->devices_lock);
	check(staged&&redir_wait_default(state,console),
		"default consoles follow a new boot endpoint while the old one remains connected");
done:
	if(domain){
		(void)efi_domain_destroy(domain);
		efi_domain_unref(domain);
	}
	redir_port_destroy(dev);
}

typedef struct redir_auth_call{
	efi_domain*domain;
	uint64_t endpoint;
	uid_t uid;
	gid_t gid;
	uint64_t caps;
	int result;
}redir_auth_call;

static int redir_auth_caller(void*data){
	redir_auth_call*request=data;
	task*caller=task_current();
	caller->euid=request->uid;
	caller->egid=request->gid;
	caller->cap_effective=request->caps;
	request->result=efi_console_select(request->domain,
		EFI_CONSOLE_SOURCE_STANDARD_INPUT,request->endpoint);
	return 0;
}

static int redir_auth_call_from_task(redir_auth_call*request){
	task*caller=task_create_kernel_ex("efi-console-auth-caller",redir_auth_caller,
		request,TASK_PRIORITY_DEFAULT,false);
	if(!caller)return ENOMEM;
	int r=task_start(caller);
	if(r){
		task_free(caller);
		return r;
	}
	while((r=task_join(caller,NULL))==EINTR);
	return r?:request->result;
}

/*
 * Endpoint authorization: a bind is judged with the credential of the task that
 * made the Runtime, the way opening the device node itself would be, and the
 * system console endpoint asks for CAP_SYS_ADMIN on top of the node's own
 * permissions. The node's owners and mode change here the way a login changes
 * them, so the checks follow what a real user's Runtime may and may not steer.
 */
static void auth_test(efi_domain*domain,efi_domain*other,uint64_t console){
	redir_capture cap={0};
	device*dev=NULL;
	file*node=NULL;
	uint64_t id=0;
	uint64_t args[8]={0};
	task*self=task_current();
	uid_t saved_uid=self->euid;
	gid_t saved_gid=self->egid;
	uint64_t saved_caps=self->cap_effective;
	efi_console_source input=EFI_CONSOLE_SOURCE_STANDARD_INPUT;
	efi_console_source output=EFI_CONSOLE_SOURCE_STANDARD_OUTPUT;
	if(redir_port_create("tty-redir-fake-d",44,&cap,&dev,&id)){
		check(false,"create a fake serial port for endpoint authorization checks");
		return;
	}
	check(!file_open(NULL,&node,"/dev/tty-redir-fake-d",FILE_READ|FILE_PATH)&&node,
		"open the fake serial port's device node");
	if(!node)goto cleanup;
	check(!file_chown(node,0,0)&&!file_chmod(node,S_IRUSR|S_IWUSR),
		"keep the fake serial port node root's alone");
	self->euid=REDIR_AUTH_UID;
	self->egid=REDIR_AUTH_UID;
	self->cap_effective &= ~((1ULL << NS_CAP_DAC_OVERRIDE) |
		(1ULL << NS_CAP_DAC_READ_SEARCH));
	redir_auth_call delegated={.domain=domain,.endpoint=id,.uid=0,.gid=0,.caps=saved_caps};
	int delegated_result=redir_auth_call_from_task(&delegated);
	check(delegated_result==EACCES&&efi_console_bound(domain,input)==0,
		"a privileged caller cannot lend its port access to the Runtime builder");
	if(!delegated_result)(void)efi_console_select(domain,input,0);
	check(efi_console_select(domain,input,id)==EACCES&&efi_console_bound(domain,input)==0,
		"a Runtime whose builder may not read the port cannot take its input");
	check(efi_console_select(domain,output,id)==EACCES&&efi_console_bound(domain,output)==0,
		"a Runtime whose builder may not write the port cannot take its output");
	check(efi_console_select(other,input,id)==EACCES,
		"a second Runtime is refused the port its builder may not read");
	args[0]=input;
	args[1]=id;
	check(call(domain,EFI_CONSOLE_SELECT,args)==EFI_ACCESS_DENIED,
		"the provider select method reports a denied endpoint bind as access denied");
	check(!efi_console_select(domain,input,0)&&!efi_console_select(domain,output,0)&&
		!efi_console_select(other,input,0),
		"a builder with no rights on the port still restores to the boot console");
	self->euid=saved_uid;
	self->egid=saved_gid;
	check(!file_chown(node,REDIR_AUTH_UID,REDIR_AUTH_UID)&&!file_chmod(node,S_IRUSR|S_IWUSR),
		"give the fake serial port node to a normal user");
	self->euid=REDIR_AUTH_UID;
	self->egid=REDIR_AUTH_UID;
	check(!efi_console_select(domain,input,id)&&efi_console_bound(domain,input)==id,
		"a Runtime whose builder owns the port may read takes its input");
	check(!efi_console_select(domain,output,id)&&efi_console_bound(domain,output)==id,
		"a Runtime whose builder owns the port may write takes its output");
	check(!efi_console_select(domain,input,0)&&!efi_console_select(domain,output,0),
		"the owner's binds restore back to the boot console");
	check(!file_chmod(node,S_IRUSR),"make the user's node readable only");
	check(efi_console_select(domain,output,id)==EACCES&&efi_console_bound(domain,output)==0,
		"a readable-only port cannot become an output console");
	check(!efi_console_select(domain,input,id)&&efi_console_bound(domain,input)==id,
		"a readable port may still become an input console");
	check(!efi_console_select(domain,input,0),"restore after the readable-only port checks");
	self->euid=REDIR_AUTH_OTHER_UID;
	self->egid=REDIR_AUTH_OTHER_UID;
	check(efi_console_select(domain,input,id)==EACCES,
		"another user's Runtime cannot take the input of a port owned by someone else");
	self->euid=saved_uid;
	self->egid=saved_gid;
	check(!file_chown(node,0,0)&&!file_chmod(node,S_IRUSR|S_IWUSR|S_IRGRP|S_IWGRP),
		"restore the fake serial port node to root's registration identity");
	delegated=(redir_auth_call){.domain=domain,.endpoint=id,
		.uid=REDIR_AUTH_UID,.gid=REDIR_AUTH_UID,.caps=0};
	delegated_result=redir_auth_call_from_task(&delegated);
	check(!delegated_result&&efi_console_bound(domain,input)==id,
		"an unprivileged caller uses the Runtime builder's port access");
	check(!efi_console_select(domain,input,0),"restore after delegated authorization");
	self->cap_effective&=~(1ULL<<NS_CAP_SYS_ADMIN);
	check(!efi_console_select(domain,input,id)&&efi_console_bound(domain,input)==id,
		"start a redirect before dropping CAP_SYS_ADMIN");
	check(!efi_console_select(domain,input,console)&&efi_console_bound(domain,input)==0,
		"boot endpoint restore succeeds without CAP_SYS_ADMIN");
	check(efi_console_select(domain,input,console)==EACCES,
		"the system console endpoint needs CAP_SYS_ADMIN for input");
	args[0]=input;
	args[1]=console;
	check(call(domain,EFI_CONSOLE_SELECT,args)==EFI_ACCESS_DENIED,
		"the provider select method needs CAP_SYS_ADMIN for the console endpoint");
	self->cap_effective=saved_caps;
	check(!efi_console_select(domain,input,console)&&efi_console_bound(domain,input)==0,
		"with CAP_SYS_ADMIN the system console endpoint stays the boot console");
cleanup:
	if(node)file_unref(node);
	redir_port_destroy(dev);
}

static void redirect_test(uint64_t console,uint64_t pl011,uint64_t ns16550){
	efi_domain*domain=efi_domain_create(9,EFI_EXECUTION_EL0);
	efi_domain*other=efi_domain_create(9,EFI_EXECUTION_EL0);
	check(domain&&other&&!efi_execution_tables_create(domain)&&!efi_execution_tables_create(other),
		"create two Runtime views with standard consoles");
	if(!domain||!other)goto done;
	uintn_t page=redir_alloc_page(domain),other_page=redir_alloc_page(other);
	check(page&&other_page,"allocate redirect transfer pages");
	if(!page||!other_page)goto done;
	char received[64];
	unsigned length=0;
	check(
		efi_console_bound(domain,EFI_CONSOLE_SOURCE_STANDARD_INPUT)==0&&
		efi_console_bound(domain,EFI_CONSOLE_SOURCE_STANDARD_OUTPUT)==0&&
		efi_console_bound(domain,EFI_CONSOLE_SOURCE_STANDARD_ERROR)==0,
		"standard consoles start on the boot console"
	);
	efi_key_data unredirected_key={.key={.unicode_char=L'n'}};
	efi_console_route_key(other,&unredirected_key);
	check(!read_rounds(domain,page,received,&length,20)&&!length,
		"cross-Runtime host keyboard input stays out of boot ConIn");
	/* The source keeps its own keys: take them, or they pass for leaked ones later. */
	check(read_rounds(other,other_page,received,&length,20)&&length==1&&received[0]=='n',
		"host keyboard input reaches the boot ConIn of its own Runtime");
	check(efi_console_select(domain,EFI_CONSOLE_SOURCE_STANDARD_INPUT,UINT64_MAX-2)==ENODEV,
		"selecting an absent serial port fails");
	check(efi_console_select(domain,EFI_CONSOLE_SOURCE_TTY,pl011)==EINVAL,
		"the physical TTY role cannot be redirected");
	check(!efi_console_select(domain,EFI_CONSOLE_SOURCE_STANDARD_INPUT,console)&&
		efi_console_bound(domain,EFI_CONSOLE_SOURCE_STANDARD_INPUT)==0,
		"selecting the boot console endpoint keeps the default binding");
	uint64_t stderr_port=ns16550?:pl011;
	log_info("EFI console redirect stderr port %s",ns16550?"ns16550":"pl011");
	check(!efi_console_select(domain,EFI_CONSOLE_SOURCE_STANDARD_OUTPUT,pl011)&&
		efi_console_bound(domain,EFI_CONSOLE_SOURCE_STANDARD_OUTPUT)==pl011,
		"ConOut binds to the selected PL011 serial port");
	check(!efi_console_select(domain,EFI_CONSOLE_SOURCE_STANDARD_OUTPUT,console)&&
		efi_console_bound(domain,EFI_CONSOLE_SOURCE_STANDARD_OUTPUT)==0,
		"selecting the boot endpoint restores a redirected ConOut");
	check(!efi_console_select(domain,EFI_CONSOLE_SOURCE_STANDARD_ERROR,stderr_port)&&
		efi_console_bound(domain,EFI_CONSOLE_SOURCE_STANDARD_ERROR)==stderr_port,
		"StdErr binds to the selected serial port");
	check(!efi_console_select(domain,EFI_CONSOLE_SOURCE_STANDARD_INPUT,pl011)&&
		efi_console_bound(domain,EFI_CONSOLE_SOURCE_STANDARD_INPUT)==pl011,
		"ConIn binds to the selected PL011 serial port");
	input_read_ex_test(domain,page);
	efi_key_data host_key={.key={.unicode_char=L'x'}};
	efi_console_route_key(other,&host_key);
	check(read_rounds(domain,page,received,&length,20)&&length==1&&received[0]=='x',
		"host keyboard input fans out across Runtimes to redirected ConIn");
	check(read_rounds(other,other_page,received,&length,20)&&length==1&&received[0]=='x',
		"a key that fans out still reaches its own Runtime once");
	check(text_line(domain,EFI_CONSOLE_SOURCE_STANDARD_OUTPUT,page,"REDIR-STDOUT-MARK\r\n"),
		"bound TextOut writes reach the redirected serial port");
	check(text_line(domain,EFI_CONSOLE_SOURCE_STANDARD_ERROR,page,"REDIR-STDERR-MARK\r\n"),
		"bound StdErr writes reach its own redirected serial port");
	check(efi_console_bound(other,EFI_CONSOLE_SOURCE_STANDARD_OUTPUT)==0,
		"a different Runtime keeps its default console while another is redirected");
	check(text_line(other,EFI_CONSOLE_SOURCE_STANDARD_OUTPUT,other_page,"REDIR-ISOLATION-MARK\r\n"),
		"the unredirected Runtime still writes through the boot console");
	log_info("EFI console redirect input ready");
	check(read_line(domain,page,received,&length)&&length==5&&!memcmp(received,"redir",5),
		"redirected serial bytes arrive as ConIn keystrokes");
	check(text_line(domain,EFI_CONSOLE_SOURCE_STANDARD_OUTPUT,page,"REDIR-ECHO redir\r\n"),
		"echoing the redirected keystrokes returns on the bound port");
	app_test(domain);
	check(!efi_console_select(domain,EFI_CONSOLE_SOURCE_STANDARD_OUTPUT,0)&&
		!efi_console_select(domain,EFI_CONSOLE_SOURCE_STANDARD_ERROR,0)&&
		!efi_console_select(domain,EFI_CONSOLE_SOURCE_STANDARD_INPUT,0)&&
		efi_console_bound(domain,EFI_CONSOLE_SOURCE_STANDARD_OUTPUT)==0,
		"selecting zero restores the boot console binding");
	check(text_line(domain,EFI_CONSOLE_SOURCE_STANDARD_OUTPUT,page,"REDIR-RESTORE-MARK\r\n"),
		"restored TextOut writes reach the boot console again");
	recovery_test(domain,other,page);
	quiesce_recovery_test(domain,other,page);
	owner_race_test(domain,other);
	route_lifetime_test(domain);
	auth_test(domain,other,console);
done:
	if(other){
		(void)efi_domain_destroy(other);
		efi_domain_unref(other);
	}
	if(domain)destroy(domain);
}

static int console_redirect_selftest(void){
	file*f=NULL;
	if(file_open(NULL,&f,"/efi/console-redir-probe.efi",FILE_ROX))return ENODEV;
	file_unref(f);
	uint64_t console=0,pl011=0,ns16550=0;
	int r=find_ports(&console,&pl011,&ns16550);
	if(r)return r;
	passed=failed=0;
	default_recovery_test(console);
	redirect_test(console,pl011,ns16550);
	log_info("EFI console redirect self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(efi_console_redirect,"efi-console-redirect","EFI console redirection self test",console_redirect_selftest,SELFTEST_ALLOW_ENODEV);
