/* SPDX-License-Identifier: LGPL-3.0-or-later */
#define TAG "apic"
#include<defines.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<string.h>
#include<platform.h>
#include<kernel/core/kernel.h>
#include<kernel/core/log.h>
#include<kernel/core/cmdline.h>
#include<kernel/core/spinlock.h>
#include<kernel/task/context.h>
#include<kernel/core/irq.h>
#include<kernel/time/clocksource.h>
#include<kernel/time/clockevent.h>
#include<kernel/firmware/acpi-boot.h>
#include<kernel/firmware/acpi.h>
#include<kernel/mm/memory.h>
#include<kernel/tty/ns16550.h>
#include<kernel/pci/pci.h>
#include<kernel/soc/cpu.h>
#include<irqflags.h>
#include"acpi.h"

#define TIMER_VECTOR 0xe0
#define MSI_FIRST 0x90
#define MSI_END 0xe0
static bool msi_used[MSI_END-MSI_FIRST],msi_enabled[MSI_END-MSI_FIRST],msi_pending[MSI_END-MSI_FIRST];
static volatile uint32_t*lapic;
static volatile uint64_t*hpet;
static volatile uint32_t*ioapic;
static uint32_t ioapic_base,ioapic_count;
static uint32_t pending_vector[256];
static uint64_t lapic_frequency;
static uint8_t destination;
static uint64_t lapic_phys;
static uint32_t isa_gsi[16];
static uint16_t isa_flags[16];
static irq_domain*domain;
static spinlock io_lock=spinlock_initiator;
static spinlock msi_lock=spinlock_initiator;

struct apic_info{
	uint64_t lapic;
	uint32_t io,base,gsi[16];
	uint16_t flags[16];
	bool cpus[256];
};

static bool mmio_range(uint64_t base,size_t size,uint64_t alignment){
	return base&&!(base&(alignment-1))&&size&&base<=PHY_ADDR_MAX-(size-1)&&
		base<=VIRT_MEMORY_SIZE-size;
}

static int parse_madt(const uint8_t*table,size_t size,struct apic_info*out){
	if(!table||size<44)return EINVAL;
	memzero(out,sizeof(*out));
	out->lapic=acpi_le32(table+36);
	bool override=false,io_seen=false;
	for(unsigned i=0;i<16;i++)out->gsi[i]=i;
	for(size_t off=44;off<size;){
		if(size-off<2)return EINVAL;
		const uint8_t*p=table+off;
		unsigned length=p[1];
		if(length<2||length>size-off)return EINVAL;
		switch(p[0]){
		case 0:
			if(length<8)return EINVAL;
			if(acpi_le32(p+4)&1)out->cpus[p[3]]=true;
			break;
		case 1:
			if(length<12)return EINVAL;
			if(io_seen)return ENOTSUP;
			io_seen=true;
			out->io=acpi_le32(p+4),out->base=acpi_le32(p+8);
			break;
		case 2:
			if(length<10)return EINVAL;
			if(p[2]||p[3]>=16)return ENOTSUP;
			out->gsi[p[3]]=acpi_le32(p+4),out->flags[p[3]]=acpi_le16(p+8);
			if(out->flags[p[3]]&~15||(out->flags[p[3]]&3)==2||
				(out->flags[p[3]]&12)==8)return EINVAL;
			break;
		case 5:
			if(length<12||override)return EINVAL;
			override=true,out->lapic=acpi_le64(p+4);
			break;
		case 9:
			if(length<16)return EINVAL;
			if(acpi_le32(p+8)&1){
				uint32_t id=acpi_le32(p+4);
				if(id>=ARRAYLEN(out->cpus))log_warn("skip unsupported MADT APIC ID %u",id);
				else out->cpus[id]=true;
			}
			break;
		default:break;
		}
		off+=length;
	}
	if(out->lapic>=SIZE_4GB||!mmio_range(out->lapic,0x400,PAGE_SIZE)||
		!mmio_range(out->io,0x14,PAGE_SIZE))return ENOTSUP;
	return 0;
}

static int parse_hpet(const uint8_t*table,size_t size,uint64_t*base){
	if(!table||size<56)return EINVAL;
	if(table[40]||(table[41]&&table[41]!=64)||table[42]||
		(table[43]&&table[43]!=4)||(table[55]&3)==3)return ENOTSUP;
	*base=acpi_le64(table+44);
	/* GAS describes an address, not an MMIO resource length. */
	return mmio_range(*base,0xf8,1024)?0:ENOTSUP;
}

static void firmware_selftest(void){
	uint8_t madt[80]={0},hpet_table[56]={0};
	struct apic_info info;
	uint64_t base;
	uint32_t lapic_base=0xfee00000,io_base=0xfec00000;
	memcpy(madt+36,&lapic_base,4);
	madt[44]=127,madt[45]=3,madt[47]=1,madt[48]=12;
	memcpy(madt+51,&io_base,4);
	PANIC_IF(parse_madt(madt,59,&info)||info.io!=io_base,"unaligned MADT selftest failed");
	madt[59]=9,madt[60]=16,madt[64]=1,madt[67]=1;
	PANIC_IF(parse_madt(madt,75,&info)||info.cpus[0],"unsupported APIC ID was not skipped");
	PANIC_IF(!parse_madt(madt,43,&info)||!parse_madt(madt,60,&info),"MADT bounds selftest failed");
	madt[48]=1;
	PANIC_IF(!parse_madt(madt,59,&info),"short MADT subtable accepted");
	madt[48]=13;
	PANIC_IF(!parse_madt(madt,59,&info),"oversized MADT subtable accepted");
	madt[47]=5,madt[48]=8;
	PANIC_IF(!parse_madt(madt,55,&info),"short LAPIC override accepted");
	hpet_table[41]=64,hpet_table[43]=4;
	uint64_t hpet_base=0xfed00000;
	memcpy(hpet_table+44,&hpet_base,8);
	PANIC_IF(parse_hpet(hpet_table,sizeof(hpet_table),&base)||base!=hpet_base,"HPET descriptor selftest failed");
	for(size_t i=0;i<sizeof(hpet_table);i++)PANIC_IF(!parse_hpet(hpet_table,i,&base),"short HPET accepted");
	hpet_table[42]=1;
	PANIC_IF(!parse_hpet(hpet_table,sizeof(hpet_table),&base),"HPET bit offset accepted");
	hpet_table[42]=0,hpet_table[44]=1;
	PANIC_IF(!parse_hpet(hpet_table,sizeof(hpet_table),&base),"unaligned HPET accepted");
	PANIC_IF(mmio_range(UINT64_MAX-7,0xf8,8),"overflowing MMIO accepted");
	log_info("x86 firmware selftest: bounds and unaligned table reads passed");
}

static void lapic_write(unsigned reg,uint32_t value){
	lapic[reg/4]=value;
	(void)lapic[0x20/4];
}

int x86_apic_send(unsigned id,uint32_t command){
	if(!lapic||id>255)return EINVAL;
	uint64_t start=x86_apic_ticks();
	unsigned retries=1000000;
	while(lapic[0x300/4]&BIT(12)){
		if(x86_apic_timeout(start,100000)||!--retries)return ETIMEDOUT;
		cpu_relax();
	}
	lapic_write(0x310,id<<24);
	lapic_write(0x300,command);
	retries=1000000;
	while(lapic[0x300/4]&BIT(12)){
		if(x86_apic_timeout(start,100000)||!--retries)return ETIMEDOUT;
		cpu_relax();
	}
	return 0;
}

uint64_t x86_apic_ticks(void){return hpet?hpet[0xf0/8]:0;}

bool x86_apic_timeout(uint64_t start,unsigned us){
	return hpet&&hpet[0xf0/8]-start>=(uint64_t)us*1000000000/(hpet[0]>>32);
}

void x86_apic_delay(unsigned us){
	uint64_t start=hpet[0xf0/8],period=hpet[0]>>32;
	uint64_t ticks=(uint64_t)us*1000000000/period;
	while(hpet[0xf0/8]-start<ticks)cpu_relax();
}

void x86_apic_init_cpu(void){
	x86_write_msr(0x1b,(x86_read_msr(0x1b)&0xfff)|lapic_phys|BIT(11));
	lapic_write(0xf0,0x100|255);
	lapic_write(0x80,0);
	lapic_write(0x320,TIMER_VECTOR|BIT(16));
	lapic_write(0x350,BIT(16)),lapic_write(0x360,BIT(16));
	lapic_write(0x340,BIT(16)),lapic_write(0x370,BIT(16));
	lapic_write(0x3e0,3);
	lapic_write(0x380,0);
}

static uint32_t io_read(unsigned reg){ioapic[0]=reg;return ioapic[4];}
static void io_write(unsigned reg,uint32_t value){ioapic[0]=reg;ioapic[4]=value;}

static void*map_table(const char*signature,size_t*size){
	*size=0;
	uint64_t phys=acpi_boot_find_table(signature,size);
	if(!phys)return NULL;
	return (void*)mm_map_kernel_phy_mem(phys,*size,MEM_FIRMWARE,(memory_map_flags){.num=MEM_FLAG_READABLE});
}

static uint64_t ack(irq_chip*chip){(void)chip;return pending_vector[cpu_get_number()];}
static void eoi(irq_data*data,uint64_t token){(void)data;(void)token;lapic_write(0xb0,0);}

static int set_enabled(irq_data*data,bool enable){
	unsigned vector=data->hwirq;
	if(vector<16)return 0;
	if(vector>=MSI_FIRST&&vector<MSI_END){
		unsigned index=vector-MSI_FIRST;
		if(!msi_used[index])return EINVAL;
		__atomic_store_n(&msi_enabled[index],enable,__ATOMIC_RELEASE);
		if(enable&&__atomic_exchange_n(&msi_pending[index],false,__ATOMIC_ACQ_REL)){
			uintn_t flags=arch_local_irq_save();
			int error=x86_apic_send(destination,vector);
			arch_local_irq_restore(flags);
			if(error){
				__atomic_store_n(&msi_pending[index],true,__ATOMIC_RELEASE);
				__atomic_store_n(&msi_enabled[index],false,__ATOMIC_RELEASE);
				return error;
			}
		}
		return 0;
	}
	if(vector==TIMER_VECTOR){lapic_write(0x320,TIMER_VECTOR|(enable?0:BIT(16)));return 0;}
	if(vector<0x40||vector-0x40>=ioapic_base+ioapic_count||vector-0x40<ioapic_base)return ENOTSUP;
	unsigned reg=0x10+2*(vector-0x40-ioapic_base);
	uintn_t flags=spinlock_lock_irqsave(&io_lock);
	uint32_t value=io_read(reg);
	io_write(reg,enable?value&~BIT(16):value|BIT(16));
	spinlock_unlock_irqrestore(&io_lock,flags);
	return 0;
}

static int set_type(irq_data*data,irq_type type){
	if(data->hwirq<16)return 0;
	if(data->hwirq==TIMER_VECTOR)return 0;
	if(data->hwirq>=MSI_FIRST&&data->hwirq<MSI_END)
		return type==IRQ_TYPE_EDGE_RISING?0:EINVAL;
	unsigned gsi=data->hwirq-0x40;
	if(gsi<ioapic_base||gsi>=ioapic_base+ioapic_count)return EINVAL;
	unsigned reg=0x10+2*(gsi-ioapic_base);
	uintn_t flags=spinlock_lock_irqsave(&io_lock);
	uint32_t value=io_read(reg)&~(BIT(13)|BIT(15));
	if(type==IRQ_TYPE_LEVEL_HIGH||type==IRQ_TYPE_LEVEL_LOW)value|=BIT(15);
	if(type==IRQ_TYPE_LEVEL_LOW||type==IRQ_TYPE_EDGE_FALLING)value|=BIT(13);
	io_write(reg,value);
	spinlock_unlock_irqrestore(&io_lock,flags);
	return 0;
}

static int send_ipi(irq_chip*chip,unsigned sgi,uint64_t mask){
	(void)chip;
	uintn_t flags=arch_local_irq_save();
	int error=0;
	for(unsigned i=0;i<64;i++)if(mask&ULL(1)<<i){
		cpu*c=cpus_virt_map[i];
		if(!c||__atomic_load_n(&c->status,__ATOMIC_ACQUIRE)!=CPU_RUNNING)continue;
		if((error=x86_apic_send(c->cpu_id,0xe8+sgi)))break;
	}
	arch_local_irq_restore(flags);
	return error;
}

static irq_chip chip={.name="xAPIC",.ack=ack,.eoi=eoi,.set_enabled_checked=set_enabled,
	.set_type=set_type,.send_ipi=send_ipi};

void x86_irq_vector(cpu_context*ctx){
	if(ctx->x86_64.vector==255)return;
	unsigned vector=ctx->x86_64.vector;
	if(vector>=MSI_FIRST&&vector<MSI_END&&!__atomic_load_n(&msi_enabled[vector-MSI_FIRST],__ATOMIC_ACQUIRE)){
		if(msi_used[vector-MSI_FIRST])__atomic_store_n(&msi_pending[vector-MSI_FIRST],true,__ATOMIC_RELEASE);
		if(!__atomic_load_n(&msi_enabled[vector-MSI_FIRST],__ATOMIC_ACQUIRE)){
			lapic_write(0xb0,0);
			return;
		}
		__atomic_store_n(&msi_pending[vector-MSI_FIRST],false,__ATOMIC_RELEASE);
	}
	pending_vector[cpu_get_number()]=vector>=0xe8&&vector<0xf8?vector-0xe8:vector;
	irq_handle(ctx);
}

static int msi_alloc(void*data,uint32_t devid,unsigned*irq,uint64_t*address,uint32_t*message){
	(void)data;(void)devid;
	uintn_t flags=spinlock_lock_irqsave(&msi_lock);
	int result=ENOSPC;
	for(unsigned vector=MSI_FIRST;vector<MSI_END;vector++)if(!msi_used[vector-MSI_FIRST]){
		msi_used[vector-MSI_FIRST]=true;
		result=irq_domain_create_mapping(domain,vector,IRQ_TYPE_EDGE_RISING,irq);
		if(result)msi_used[vector-MSI_FIRST]=false;
		else *address=0xfee00000ULL|((uint64_t)destination<<12),*message=vector;
		break;
	}
	spinlock_unlock_irqrestore(&msi_lock,flags);
	return result;
}

static int msi_alloc_event(void*data,uint32_t devid,uint32_t event,unsigned*irq,uint64_t*address,uint32_t*message){
	(void)event;
	return msi_alloc(data,devid,irq,address,message);
}

static int msi_free_checked(void*data,unsigned irq){
	(void)data;
	if(irq<MSI_FIRST||irq>=MSI_END)return EINVAL;
	uintn_t flags=spinlock_lock_irqsave(&msi_lock);
	int result=irq_domain_dispose_mapping(irq);
	if(!result)msi_used[irq-MSI_FIRST]=msi_enabled[irq-MSI_FIRST]=msi_pending[irq-MSI_FIRST]=false;
	spinlock_unlock_irqrestore(&msi_lock,flags);
	return result;
}

static void msi_free(void*data,unsigned irq){
	PANIC_IF(msi_free_checked(data,irq),"MSI vector still in use");
}

const struct pci_msi_ops x86_msi_ops={
	.alloc=msi_alloc,.alloc_event=msi_alloc_event,.free=msi_free,.free_checked=msi_free_checked,
};

int x86_gsi_irq(unsigned gsi,irq_type type,unsigned*irq){
	if(gsi<ioapic_base||gsi>=ioapic_base+ioapic_count||gsi>=0x40)return ENOTSUP;
	return irq_domain_create_mapping(domain,0x40+gsi,type,irq);
}

int x86_isa_irq(unsigned isa,unsigned*irq){
	if(isa>=16)return EINVAL;
	uint16_t flags=isa_flags[isa];
	irq_type type=(flags&12)==12?((flags&3)==3?IRQ_TYPE_LEVEL_LOW:IRQ_TYPE_LEVEL_HIGH):IRQ_TYPE_EDGE_RISING;
	return x86_gsi_irq(isa_gsi[isa],type,irq);
}

static uint64_t hpet_read(clocksource*source){(void)source;return hpet[0xf0/8];}
static clocksource source={.name="hpet",.read=hpet_read,.rating=300,.mask_bits=64};

static int next_event(uint64_t cycles,clockevent_device*event){
	uint64_t ticks=MIN(cycles,(uint64_t)UINT32_MAX)*lapic_frequency/event->frequency;
	lapic_write(0x380,MAX(1,MIN(ticks,(uint64_t)UINT32_MAX)));
	return 0;
}

static void timer_shutdown(clockevent_device*event){(void)event;lapic_write(0x380,0);}
static clockevent_device event={.name="lapic",.rating=300,.min_delta=1,.max_delta=UINT32_MAX,
	.set_next_event=next_event,.shutdown=timer_shutdown,.per_cpu=true};

void arch_timer_irq_init(void){
	PANIC_IF(!event.registered||!event.frequency||!lapic_frequency,"unsupported x86 platform: no APIC clockevent");
	int error=event.started?clockevent_start_current_cpu():clockevent_start(&event);
	PANIC_IF(error,"cannot start APIC timer: %d",error);
}

int x86_platform_init(void){
	size_t size=0;
	int error;
	struct apic_info info;
	uint64_t hpet_phys;
	if(cmdline_lookup("x86_platform_selftest")>=0)firmware_selftest();
	uint8_t*madt=map_table("APIC",&size);
	if((error=parse_madt(madt,size,&info)))return error;
	uint8_t*table=map_table("HPET",&size);
	if((error=parse_hpet(table,size,&hpet_phys)))return error;
	ioapic_base=info.base;
	lapic_phys=info.lapic;
	memcpy(isa_gsi,info.gsi,sizeof(isa_gsi));
	memcpy(isa_flags,info.flags,sizeof(isa_flags));
	x86_out8(0x21,0xff),x86_out8(0xa1,0xff);
	uint64_t apic_base=x86_read_msr(0x1b);
	if(apic_base&BIT(10))return ENOTSUP;
	x86_write_msr(0x1b,(apic_base&0xfff)|info.lapic|BIT(11));
	memory_map_flags flags={.num=MEM_FLAG_RW|MEM_FLAG_UNCACHED};
	lapic=(void*)mm_map_kernel_phy_mem(info.lapic,0x400,MEM_MMIO,flags);
	ioapic=(void*)mm_map_kernel_phy_mem(info.io,0x14,MEM_MMIO,flags);
	if(!lapic||!ioapic)return ENOMEM;
	destination=lapic[0x20/4]>>24;
	x86_apic_init_cpu();
	ioapic_count=((io_read(1)>>16)&255)+1;
	if(ioapic_base>=0x40||ioapic_count>0x40-ioapic_base)return ENOTSUP;
	for(unsigned i=0;i<ioapic_count;i++){
		io_write(0x10+2*i,(0x40+ioapic_base+i)|BIT(16));
		io_write(0x11+2*i,(uint32_t)destination<<24);
	}
	domain=irq_domain_create("xapic",NULL,-1,256,&chip,NULL,NULL,NULL,IRQ_DOMAIN_PRIMARY|IRQ_DOMAIN_IDENTITY);
	if(!domain)return ENOMEM;
	if((error=irq_set_primary_domain(domain)))return error;
	for(unsigned i=0;i<16;i++){
		unsigned irq;
		if((error=irq_domain_create_mapping(domain,i,IRQ_TYPE_EDGE_RISING,&irq)))return error;
		irq_get_data(irq)->flags|=IRQ_DATA_PER_CPU;
	}
	if((error=irq_domain_create_mapping(domain,TIMER_VECTOR,IRQ_TYPE_EDGE_RISING,&event.irq)))return error;
	irq_get_data(event.irq)->flags|=IRQ_DATA_PER_CPU;
	hpet=(void*)mm_map_kernel_phy_mem(hpet_phys,0xf8,MEM_MMIO,flags);
	if(!hpet)return ENOMEM;
	uint64_t caps=hpet[0],period=caps>>32;
	if(!period||period>100000000||!(caps&BIT(13)))return ENOTSUP;
	source.frequency=1000000000000000ULL/period;
	hpet[0x10/8]=0,hpet[0xf0/8]=0,hpet[0x10/8]=1;
	if((error=clocksource_register(&source)))return error;
	lapic_write(0x3e0,3);
	lapic_write(0x380,UINT32_MAX);
	uint64_t start=hpet_read(&source),delta;
	unsigned retries=10000000;
	do{
		delta=hpet_read(&source)-start;
		if(!--retries)return ETIMEDOUT;
		cpu_relax();
	}while(delta<source.frequency/100);
	lapic_frequency=(UINT32_MAX-lapic[0x390/4])*source.frequency/delta;
	lapic_write(0x380,0);
	if(!lapic_frequency)return ENOTSUP;
	event.frequency=source.frequency,event.tick_cycles=source.frequency/100;
	if((error=clockevent_register(&event)))return error;
	log_info("APIC %u, IOAPIC GSI %u-%u, timer %llu Hz",destination,ioapic_base,
		ioapic_base+ioapic_count-1,lapic_frequency);
	extern void x86_power_init(void);
	x86_power_init();
	extern void x86_rtc_init(void);
	x86_rtc_init();
	unsigned irq;
	PANIC_IF(x86_isa_irq(4,&irq)||ns16550_register_pio(0x3f8,irq),"serial initialization failed");
	unsigned count=1;
	for(unsigned id=0;id<256;id++)if(info.cpus[id]&&id!=destination){
		if(count>=64)return ENOSPC;
		cpu*c=cpus_alloc_cpu(id);
		if(!c)return ENOMEM;
		strcpy(c->ops,"xapic");
		count++;
	}
	extern bool x86_tlb_online(void);
	PANIC_IF(!x86_tlb_online(),"x86 BSP cannot join TLB online mask");
	log_info("x86 discovered %u CPUs",count);
	return 0;
}
