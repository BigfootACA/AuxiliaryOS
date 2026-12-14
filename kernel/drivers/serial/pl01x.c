/*
 *
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * ARM PrimeCell PL011 UART serial driver
 *
 */

#include<defines.h>
#include<assert.h>
#include<stdint.h>
#include<errno.h>
#include<limits.h>
#include<stdbool.h>
#include<stddef.h>
#include<stdio.h>
#include<libfdt.h>
#include<list.h>
#include<kernel/task/handoff.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/boot.h>
#include<kernel/core/log.h>
#include<kernel/core/panic.h>
#include<kernel/mm/mmio.h>
#include<kernel/core/irq.h>
#include<kernel/task/task.h>
#include<kernel/core/spinlock.h>
#include<kernel/core/kernel.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/soc/cpu.h>
#include<kernel/time/timer.h>
#include<kernel/tty/serial.h>
#include<platform.h>
#include<kernel/firmware/acpi-input.h>
#include"pl01x-private.h"
#include"uart-control.h"

static const char*uart_pl010="ARM PrimeCell PL010 UART";
static const char*uart_pl011="ARM PrimeCell PL011 UART";

#define PL01X_TX_TIMEOUT_MS 20U
#define PL01X_TX_LOCK_SPIN_MS 50U
#define PL01X_TX_PROBE_INTERVAL_MS 1000U

#ifdef CONFIG_FULL_SELFTEST
bool pl01x_test_fault_tx;
#endif

static bool pl01x_irq_handler(unsigned irq,void*arg);
static uintn_t pl01x_current_cpu(void);
static bool pl01x_tx_owner_is_current(struct pl01x_port*port);

static uint32_t pl01x_irq_mask_update(
	struct pl01x_port*port,uint32_t set,uint32_t clear
){
	uint32_t new;
	uintn_t flags=spinlock_lock_irqsave(&port->control_lock);
	new=(port->irq_mask|set)&~clear;
	port->irq_mask=new;
	pl01x_write(port,port->pl011?UART011_IMSC:UART010_CR,new);
	spinlock_unlock_irqrestore(&port->control_lock,flags);
	return new;
}

static bool pl01x_irq_start(struct pl01x_port*port){
	uintn_t flags;
	irq_type type=IRQ_TYPE_NONE;
	unsigned irq=0;
	int r=0;
	bool register_irq=false;
	if(unlikely(!port->dev||!irq_is_ready()||!sched_is_enabled()))return false;
	flags=spinlock_lock_irqsave(&port->control_lock);
	if(!port->irq_claimed){
		if(port->dev->acpi){
			const struct acpi_serial_info*info=NULL;
			if(acpi_serial_console(&info)!=0||!info||!info->gsi){
				spinlock_unlock_irqrestore(&port->control_lock,flags);
				return false;
			}
			irq=info->gsi;
			type=info->interrupt_type&1?IRQ_TYPE_EDGE_RISING:IRQ_TYPE_LEVEL_HIGH;
			if(info->interrupt_type&2)
				type=info->interrupt_type&1?IRQ_TYPE_EDGE_FALLING:IRQ_TYPE_LEVEL_LOW;
		}else if(of_irq_get(&port->dev->of,0,&irq,&type)!=0){
			spinlock_unlock_irqrestore(&port->control_lock,flags);
			return false;
		}
		register_irq=true;
	}
	if(register_irq){
		/* irq_register() may emit a debug log; keep it out of
		 * control_lock so it cannot invert tx_lock->control_lock. */
		spinlock_unlock_irqrestore(&port->control_lock,flags);
		r=irq_register(irq,pl01x_irq_handler,port,"arm-pl01x");
		if(r!=0&&r!=EEXIST)return false;
		flags=spinlock_lock_irqsave(&port->control_lock);
		/* EEXIST is benign if another start registered this handler first. */
		if(!port->irq_claimed){
			if(r!=0){
				spinlock_unlock_irqrestore(&port->control_lock,flags);
				return false;
			}
			port->irq=irq,port->irq_type=type,port->irq_claimed=true;
			if(port->irq_type!=IRQ_TYPE_NONE){
				r=irq_set_type(port->irq,port->irq_type);
				if(unlikely(r!=0)){
					irq_unregister_handler(port->irq,pl01x_irq_handler,port);
					port->irq=IRQ_SPURIOUS,port->irq_claimed=false;
					spinlock_unlock_irqrestore(&port->control_lock,flags);
					return false;
				}
			}
			if(port->pl011){
				port->irq_mask=(pl01x_read(port,UART011_IMSC)&~UART011_IRQ_ALL)|
					UART011_RX_IRQS;
				pl01x_write(port,UART011_IMSC,port->irq_mask);
			}else{
				port->irq_mask=(pl01x_read(port,UART010_CR)&
					~(UART010_CR_TIE|UART010_CR_MSIE))|
					UART010_CR_RIE|UART010_CR_RTIE;
				pl01x_write(port,UART010_CR,port->irq_mask);
			}
		}
	}
	if(!port->irq_armed){
		irq_enable(port->irq);
		port->irq_armed=true;
	}
	spinlock_unlock_irqrestore(&port->control_lock,flags);
	return true;
}

static bool pl01x_irq_can_run(struct pl01x_port*port){
	return pl01x_irq_start(port)&&sched_can_block();
}

static uint16_t pl01x_read_char(struct pl01x_port*port){
	uint32_t data=pl01x_read(port,UART01X_DR);
	uint32_t error=port->pl011?
		(port->mem32?data&UART011_DR_ERROR:0):
		pl01x_read(port,UART01X_RSR)&UART01X_RSR_ERROR;
	if(unlikely(error))pl01x_write(port,UART01X_ECR,0xffffffffU);
	return (uint8_t)data|(error?PL01X_RX_ERROR:0);
}

static void pl01x_write_char(struct pl01x_port*port,uint8_t c){
#ifdef CONFIG_FULL_SELFTEST
	if(__atomic_exchange_n(&pl01x_test_fault_tx,false,__ATOMIC_ACQ_REL)){
		void*bad=(void*)(uintptr_t)(port->base^UINTN_MAX);
		mmio_write32(bad,c);
	}
#endif
	pl01x_write(port,UART01X_DR,c);
#ifdef CONFIG_FULL_SELFTEST
	if(port->test_tx_capture&&port->test_tx_length<sizeof(port->test_tx_bytes))
		port->test_tx_bytes[port->test_tx_length++]=c;
	if(port->test_fake_tx)
		pl01x_write(port,UART01X_FR,UART01X_FR_BUSY);
	if(port->test_tx_stall_after&&
		port->test_tx_length>=port->test_tx_stall_after)
		pl01x_write(port,UART01X_FR,UART01X_FR_TXFF);
#endif
}

static uint64_t pl01x_timer_dt_frequency(fdt tree){
	int node;
	uint32_t frequency=0;
	if(unlikely(!tree))return 0;
	node=fdt_node_offset_by_compatible(tree,-1,"arm,armv8-timer");
	if(node<0)node=fdt_node_offset_by_compatible(
		tree,-1,"arm,armv7-timer"
	);
	if(node<0||!fdt_is_enabled(tree,node))return 0;
	if(fdt_getprop_u32(tree,node,"clock-frequency",0,&frequency)!=0)
		return 0;
	return frequency;
}

uint64_t pl01x_counter_frequency_from(uint64_t arch_frequency,fdt tree){
	if(arch_frequency)return arch_frequency;
	uint64_t frequency=pl01x_timer_dt_frequency(tree);
	if(frequency)return frequency;
	if(kern_panic_in_progress())return 0;
	return timer_read_freq();
}

uint64_t pl01x_counter_frequency(void){
#if defined(__aarch64__)
	return pl01x_counter_frequency_from(arm_read_cntfrq(),fdt_address);
#else
	if(kern_panic_in_progress())return 0;
	return pl01x_counter_frequency_from(0,fdt_address);
#endif
}

static uint64_t pl01x_tick_frequency(struct pl01x_port*port){
#ifdef CONFIG_FULL_SELFTEST
	if(port&&__atomic_load_n(&port->test_counter_unavailable,__ATOMIC_ACQUIRE))return 0;
#endif
#if !defined(__aarch64__)
	if(kern_panic_in_progress())return 0;
	uint64_t frequency=timer_read_freq();
	if(frequency&&port)
		__atomic_store_n(&port->counter_frequency,frequency,__ATOMIC_RELEASE);
	return frequency;
#else
	if(port){
		return __atomic_load_n(&port->counter_frequency,__ATOMIC_ACQUIRE);
	}
	return pl01x_counter_frequency();
#endif
}

static uint64_t pl01x_counter_read(struct pl01x_port*port){
	(void)port;
#ifdef CONFIG_FULL_SELFTEST
	if(port&&__atomic_load_n(&port->test_counter_unavailable,__ATOMIC_ACQUIRE))return 0;
#endif
#if defined(__aarch64__)
	return arm_read_cntpct();
#else
	if(kern_panic_in_progress())return 0;
	return timer_read_tick();
#endif
}

unsigned pl01x_frame_bits_from_lcrh(uint32_t lcrh){
	unsigned data_bits=5U+((lcrh&UART01X_LCRH_WLEN)>>UART01X_LCRH_WLEN_SHIFT);
	unsigned parity=(lcrh&UART01X_LCRH_PEN)?1U:0U;
	unsigned stop=(lcrh&UART01X_LCRH_STP2)?2U:1U;
	return 1U+data_bits+parity+stop;
}

static unsigned pl01x_tx_frame_bits(struct pl01x_port*port){
	if(port->pl011&&(!port->mem32||!port->cr_valid))return 10U;
	return pl01x_frame_bits_from_lcrh(
		pl01x_read(
			port,
			port->pl011?UART011_LCRH:UART010_LCRH
		)
	);
}

static uint32_t pl01x_tx_baud(struct pl01x_port*port){
	uint32_t baud=__atomic_load_n(&port->baud_rate,__ATOMIC_RELAXED);
	return baud>=PL01X_MIN_BAUD?baud:PL01X_MIN_BAUD;
}

static uint64_t pl01x_ticks_from_ms(struct pl01x_port*port,uint64_t ms){
	uint64_t frequency=pl01x_tick_frequency(port);
	if(!frequency)return 0;
	if(ms>(UINT64_MAX-999U)/frequency)return UINT64_MAX;
	return (frequency*ms+999U)/1000U;
}

static uint64_t pl01x_tx_frame_ticks(struct pl01x_port*port){
	uint64_t frequency=pl01x_tick_frequency(port);
	uint64_t baud=pl01x_tx_baud(port);
	unsigned bits=pl01x_tx_frame_bits(port);
	if(!frequency||!baud)return 0;
	if(frequency>UINT64_MAX/bits)return UINT64_MAX;
	return (frequency*bits+baud-1U)/baud;
}

static uint64_t pl01x_tx_progress_ticks(struct pl01x_port*port){
	uint64_t floor=pl01x_ticks_from_ms(port,PL01X_TX_TIMEOUT_MS);
	uint64_t frame=pl01x_tx_frame_ticks(port),threshold;
	if(!floor||!frame)return floor;
	if(frame>UINT64_MAX/3U)return UINT64_MAX;
	threshold=frame*3U;
	return threshold>floor?threshold:floor;
}

static uint64_t pl01x_tx_ticks_add(uint64_t left,uint64_t right){
	return left>UINT64_MAX-right?UINT64_MAX:left+right;
}

static uint64_t pl01x_tx_frames_ticks(struct pl01x_port*port,size_t count){
	uint64_t frame=pl01x_tx_frame_ticks(port);
	if(!frame)return 0;
	if(count>UINT64_MAX/frame)return UINT64_MAX;
	return (uint64_t)count*frame;
}

static uint64_t pl01x_tx_line_ticks(struct pl01x_port*port,size_t length){
	return pl01x_tx_ticks_add(
		pl01x_tx_frames_ticks(port,length),
		pl01x_tx_progress_ticks(port)
	);
}

static bool pl01x_tx_control_enabled(struct pl01x_port*port,uint32_t cr){
	if(!(cr&UART01X_CR_UARTEN))return false;
	return !port->pl011||(cr&UART011_CR_TXE)!=0;
}

static bool pl01x_tx_enabled(struct pl01x_port*port){
	if(!port->cr_valid||(port->pl011&&!port->mem32))return true;
	uint32_t cr=pl01x_read(port,port->pl011?UART011_CR:UART010_CR);
	return pl01x_tx_control_enabled(port,cr);
}

static void pl01x_enable_console(struct pl01x_port*port){
	if(!port->cr_valid)return;
	size_t cr_offset=port->pl011?UART011_CR:UART010_CR;
	uint32_t cr=pl01x_read(port,cr_offset);
	uint32_t want=cr|UART01X_CR_UARTEN;
	if(port->pl011&&port->mem32)want|=UART011_CR_TXE;
	if(want!=cr)pl01x_write(port,cr_offset,want);
}

static bool pl01x_tx_expired_port(struct pl01x_port*port,uint64_t deadline,uint64_t*spins){
#if !defined(__aarch64__)
	if(kern_panic_in_progress())return true;
#endif
	if(deadline&&deadline!=UINT64_MAX)return pl01x_counter_read(port)>=deadline;
	if(!*spins)return true;
	(*spins)--;
	return false;
}

#ifdef CONFIG_FULL_SELFTEST
bool pl01x_tx_expired(uint64_t deadline,uint64_t*spins){
	return pl01x_tx_expired_port(NULL,deadline,spins);
}
#endif

static bool pl01x_tx_wait_flags(
	struct pl01x_port*port,uint32_t mask,uint32_t want,
	uint64_t deadline,uint64_t*spins
){
	while((pl01x_read(port,UART01X_FR)&mask)!=want){
		if(pl01x_tx_expired_port(port,deadline,spins))return false;
		cpu_relax();
	}
	return true;
}

static uint64_t pl01x_log_dropped(device*dev){
	struct pl01x_port*port=dev?dev->data:NULL;
	return port?__atomic_load_n(&port->log_dropped,__ATOMIC_RELAXED):0;
}

static void pl01x_log_add_dropped(struct pl01x_port*port,size_t count){
	if(!count)return;
	__atomic_add_fetch(&port->log_dropped,count,__ATOMIC_RELAXED);
	__atomic_add_fetch(&port->log_drop_pending,count,__ATOMIC_RELAXED);
}

static void pl01x_tx_stall(struct pl01x_port*port){
	uint64_t interval=pl01x_ticks_from_ms(port,PL01X_TX_PROBE_INTERVAL_MS);
	uint64_t until=interval?
		pl01x_tx_ticks_add(pl01x_counter_read(port),interval):0;
	__atomic_store_n(&port->tx_probe_after,until,__ATOMIC_RELEASE);
	__atomic_store_n(&port->tx_stalled,true,__ATOMIC_RELEASE);
}

static void pl01x_tx_unstall(struct pl01x_port*port){
	__atomic_store_n(&port->tx_stalled,false,__ATOMIC_RELEASE);
	__atomic_store_n(&port->tx_probe_after,0ULL,__ATOMIC_RELEASE);
#ifdef CONFIG_FULL_SELFTEST
	port->test_tx_unstall_count++;
#endif
}

static size_t pl01x_log_send_locked(
	struct pl01x_port*port,const char*str,size_t len,
	size_t*accepted_out,bool*complete_out
){
	size_t confirmed=0,accepted=0;
	uint32_t fr=pl01x_read(port,UART01X_FR);
	bool preexisting=!(fr&UART01X_FR_TXFE);
	uint64_t preexisting_ticks=preexisting?
		pl01x_tx_frames_ticks(port,port->fifo_depth?:PL01X_FIFO_NEW):0;
	uint64_t progress_ticks=pl01x_tx_progress_ticks(port);
	uint64_t progress=pl01x_counter_read(port);
	uint64_t line_ticks=pl01x_tx_ticks_add(
		pl01x_tx_line_ticks(port,len),preexisting_ticks);
	uint64_t line_deadline=line_ticks?
		pl01x_tx_ticks_add(progress,line_ticks):0;
	uint64_t spins=(uint64_t)PL01X_TX_TIMEOUT_MS*100000U;
	while(accepted<len){
		uint64_t deadline=progress_ticks?
			pl01x_tx_ticks_add(progress,progress_ticks):0;
		if(line_deadline&&(!deadline||line_deadline<deadline))
			deadline=line_deadline;
		if(!pl01x_tx_wait_flags(port,UART01X_FR_TXFF,0,deadline,&spins))
			break;
		pl01x_write_char(port,(uint8_t)str[accepted]);
		accepted++;
		progress=pl01x_counter_read(port);
		uint64_t completion=progress_ticks?
			pl01x_tx_ticks_add(progress,progress_ticks):0;
		if(confirmed==0&&preexisting&&completion)
			completion=pl01x_tx_ticks_add(completion,preexisting_ticks);
		if(line_deadline&&(!completion||line_deadline<completion))
			completion=line_deadline;
		if(!pl01x_tx_wait_flags(
			port,
			UART01X_FR_BUSY|UART01X_FR_TXFE,
			UART01X_FR_TXFE,completion,&spins
		))break;
		confirmed++;
		progress=pl01x_counter_read(port);
	}
	if(accepted_out)*accepted_out=accepted;
	if(complete_out)*complete_out=confirmed==len;
	return confirmed;
}

static bool pl01x_log_emit_notice_locked(struct pl01x_port*port){
	size_t accepted=0,done;
	bool complete=false;
	if(!port->drop_notice_length){
		uint64_t pending=__atomic_load_n(&port->log_drop_pending,__ATOMIC_ACQUIRE);
		ssize_t length;
		if(!pending)return true;
		length=snprintf(
			port->drop_notice,
			sizeof(port->drop_notice),
			"\r\n%llu bytes dropped\r\n",
			(unsigned long long)pending
		);
		if(length<=0||(size_t)length>=sizeof(port->drop_notice))return false;
		port->drop_notice_length=(size_t)length;
		port->drop_notice_sent=0;
		port->drop_notice_count=pending;
	}
	done=pl01x_log_send_locked(
		port,
		port->drop_notice+port->drop_notice_sent,
		port->drop_notice_length-port->drop_notice_sent,
		&accepted,&complete
	);
	port->drop_notice_sent+=accepted;
	if(accepted>done)pl01x_log_add_dropped(port,accepted-done);
	if(!complete){
		if(!kern_panic_in_progress()&&
			!__atomic_load_n(&panic_stop,__ATOMIC_ACQUIRE))pl01x_tx_stall(port);
		if(port->drop_notice_sent<port->drop_notice_length)return false;
	}
	__atomic_sub_fetch(&port->log_drop_pending,port->drop_notice_count,__ATOMIC_ACQ_REL);
	port->drop_notice_length=0;
	port->drop_notice_sent=0;
	port->drop_notice_count=0;
	return complete;
}

static void pl01x_rx_service(struct pl01x_port*port){
	bool received=false;
	uintn_t flags=spinlock_lock_irqsave(&port->rx_lock);
	unsigned count=SERIAL_RING_SIZE*2;
	while(count--&&!(pl01x_read(port,UART01X_FR)&UART01X_FR_RXFE)){
		if(serial_ring_put(&port->rx,pl01x_read_char(port)))received=true;
	}
	if(received)wait_queue_wake_all(&port->rx_event);
	spinlock_unlock_irqrestore(&port->rx_lock,flags);
}

static void pl01x_tx_irq(struct pl01x_port*port,bool enable){
	uint32_t bit=port->pl011?UART011_TXIM:UART010_CR_TIE;
	pl01x_irq_mask_update(port,enable?bit:0,enable?0:bit);
}

static uintn_t pl01x_current_cpu(void){
	cpu*c=cpu_get_current();
	return c?c->index:UINTN_MAX;
}

static void pl01x_tx_owner_set(struct pl01x_port*port){
	__atomic_store_n(&port->tx_lock.cpu,pl01x_current_cpu(),__ATOMIC_RELEASE);
}

static void pl01x_tx_owner_clear(struct pl01x_port*port){
	__atomic_store_n(&port->tx_lock.cpu,UINTN_MAX,__ATOMIC_RELEASE);
}

static bool pl01x_tx_owner_is_current(struct pl01x_port*port){
	return __atomic_load_n(&port->tx_lock.cpu,__ATOMIC_ACQUIRE)==
		pl01x_current_cpu();
}

static bool pl01x_tx_lock_abort_requested(struct pl01x_port*port){
	if(kern_panic_in_progress()||
		__atomic_load_n(&panic_stop,__ATOMIC_ACQUIRE))return true;
#ifdef CONFIG_FULL_SELFTEST
	if(__atomic_load_n(&port->test_panic_stop,__ATOMIC_ACQUIRE))return true;
#endif
	return pl01x_tx_owner_is_current(port);
}

static void pl01x_tx_unlock(struct pl01x_port*port){
	pl01x_tx_owner_clear(port);
	spinlock_unlock(&port->tx_lock);
}

static void pl01x_tx_unlock_irqrestore(struct pl01x_port*port,uintn_t flags){
	pl01x_tx_unlock(port);
	irq_restore(flags);
}

#ifdef CONFIG_FULL_SELFTEST
void pl01x_test_tx_unlock_irqrestore(struct pl01x_port*port,uintn_t flags){
	pl01x_tx_unlock_irqrestore(port,flags);
}
#endif

static bool pl01x_tx_drain_locked(struct pl01x_port*port){
	uint16_t value;
	while(!(pl01x_read(port,UART01X_FR)&UART01X_FR_TXFF)&&serial_ring_get(&port->tx,&value)){
		pl01x_write_char(port,value);
	}
	return !serial_ring_empty(&port->tx);
}

static void pl01x_tx_service(struct pl01x_port*port){
	uintn_t flags=spinlock_lock_irqsave(&port->tx_lock);
	pl01x_tx_owner_set(port);
	/* Empty level interrupts do not necessarily assert when first enabled. */
	pl01x_tx_irq(port,pl01x_tx_drain_locked(port));
	pl01x_tx_unlock_irqrestore(port,flags);
}

static bool pl01x_tx_start(struct pl01x_port*port,uint8_t c){
	bool queued;
	uintn_t flags=spinlock_lock_irqsave(&port->tx_lock);
	pl01x_tx_owner_set(port);
	queued=serial_ring_put(&port->tx,c);
	if(queued)pl01x_tx_irq(port,pl01x_tx_drain_locked(port));
	pl01x_tx_unlock_irqrestore(port,flags);
	return queued;
}

static int pl01x_tx_poll(struct pl01x_port*port,uint8_t c,bool nonblock){
	uint16_t value;
	bool probing;
	if(
		(kern_panic_in_progress()||
			__atomic_load_n(&panic_stop,__ATOMIC_ACQUIRE))&&
		pl01x_tx_owner_is_current(port)
	)return EAGAIN;
	uintn_t flags=spinlock_lock_irqsave(&port->tx_lock);
	uint64_t deadline,spins;
	pl01x_tx_owner_set(port);
	probing=__atomic_load_n(&port->tx_stalled,__ATOMIC_ACQUIRE);
	if(probing){
		uint64_t interval=pl01x_ticks_from_ms(port,PL01X_TX_PROBE_INTERVAL_MS);
		uint64_t now=pl01x_counter_read(port);
		uint64_t probe_after=__atomic_load_n(&port->tx_probe_after,__ATOMIC_ACQUIRE);
		if(nonblock||(probe_after&&(!interval||now<probe_after))){
			pl01x_tx_unlock_irqrestore(port,flags);
			return EAGAIN;
		}
		__atomic_store_n(
			&port->tx_probe_after,
			interval?pl01x_tx_ticks_add(now,interval):0,
			__ATOMIC_RELEASE
		);
	}
	uint32_t pending=__atomic_load_n(&port->tx.head,__ATOMIC_ACQUIRE)-
		__atomic_load_n(&port->tx.tail,__ATOMIC_RELAXED);
	uint64_t line_ticks=pl01x_tx_line_ticks(port,pending+1U);
	deadline=line_ticks?pl01x_tx_ticks_add(
		pl01x_counter_read(port),line_ticks):0;
	spins=(uint64_t)PL01X_TX_TIMEOUT_MS*100000U;
	if(probing){
		uint64_t progress_ticks=pl01x_tx_progress_ticks(port);
		uint64_t probe_deadline=progress_ticks?
			pl01x_tx_ticks_add(pl01x_counter_read(port),progress_ticks):0;
		uint64_t probe_spins=(uint64_t)PL01X_TX_TIMEOUT_MS*100000U;
		if(!pl01x_tx_wait_flags(
			port,
			UART01X_FR_BUSY|UART01X_FR_TXFF,0,probe_deadline,&probe_spins
		))goto timeout;
		pl01x_tx_unstall(port);
	}
	while(!serial_ring_empty(&port->tx)){
		if(!pl01x_tx_wait_flags(port,UART01X_FR_TXFF,0,deadline,&spins))
			goto timeout;
		if(!serial_ring_get(&port->tx,&value))continue;
		pl01x_write_char(port,value);
	}
	if(!pl01x_tx_wait_flags(port,UART01X_FR_TXFF,0,deadline,&spins))
		goto timeout;
	pl01x_write_char(port,c);
	pl01x_tx_unlock_irqrestore(port,flags);
	return 0;
	timeout:
	if(kern_panic_in_progress()||
		__atomic_load_n(&panic_stop,__ATOMIC_ACQUIRE)){
		pl01x_tx_unlock_irqrestore(port,flags);
		return EAGAIN;
	}
	pl01x_tx_stall(port);
	pl01x_tx_unlock_irqrestore(port,flags);
	return ETIMEDOUT;
}

static bool pl01x_irq_handler(unsigned irq,void*arg){
	struct pl01x_port*port=arg;
	uint32_t mask,status;
	bool handled=false;
	(void)irq;
	if(unlikely(!port||!port->base))return false;
	if(port->pl011){
		for(unsigned pass=0;pass<SERIAL_RING_SIZE;pass++){
			mask=__atomic_load_n(&port->irq_mask,__ATOMIC_RELAXED);
			status=pl01x_read(port,UART011_RIS)&mask&UART011_IRQ_ALL;
			if(!status)break;
			handled=true;
			/* RX, timeout and TX are level conditions cleared by service. */
			pl01x_write(port,UART011_ICR,status&~UART011_LEVEL_IRQS);
			if(status&UART011_RX_IRQS)pl01x_rx_service(port);
			if(status&UART011_TXIM)pl01x_tx_service(port);
		}
		return handled;
	}
	status=pl01x_read(port,UART010_IIR);
	if(!status)return false;
	if(status&(UART010_IIR_RTIS|UART010_IIR_RIS)){
		pl01x_rx_service(port);
		handled=true;
	}
	if(status&UART010_IIR_TIS){
		pl01x_tx_service(port);
		handled=true;
	}
	if(status&UART010_IIR_MIS){
		pl01x_write(port,UART010_ICR,0);
		handled=true;
	}
	return handled;
}

static int pl01x_tx_wait(device*dev,bool nonblock){
	struct pl01x_port*port;
	if(unlikely(!dev||!(port=dev->data)||!port->base))RET(EINVAL);
	if(pl01x_irq_can_run(port))while(!serial_ring_has_space(&port->tx)){
		if(nonblock)RET(EAGAIN);
		cpu_relax();
	}else while(pl01x_read(port,UART01X_FR)&UART01X_FR_TXFF){
		if(nonblock)RET(EAGAIN);
		cpu_relax();
	}
	RET(0);
}

static int pl01x_tx_drain(device*dev){
	struct pl01x_port*port;
	uint16_t value;
	uintn_t flags;
	uint32_t pending;
	uint64_t bytes,line_ticks,deadline,spins;
	if(unlikely(!dev||!(port=dev->data)||!port->base))RET(EINVAL);
	if(kern_panic_in_progress()&&pl01x_tx_owner_is_current(port))
		RET(ETIMEDOUT);
	flags=spinlock_lock_irqsave(&port->tx_lock);
	pl01x_tx_owner_set(port);
	pending=__atomic_load_n(&port->tx.head,__ATOMIC_ACQUIRE)-
		__atomic_load_n(&port->tx.tail,__ATOMIC_RELAXED);
	bytes=(uint64_t)pending+(port->fifo_depth?:PL01X_FIFO_NEW)+1U;
	line_ticks=pl01x_tx_line_ticks(port,(size_t)bytes);
	deadline=line_ticks?pl01x_tx_ticks_add(pl01x_counter_read(port),line_ticks):0;
	spins=(uint64_t)PL01X_TX_TIMEOUT_MS*100000U;
	while(!serial_ring_empty(&port->tx)){
		if(!pl01x_tx_wait_flags(port,UART01X_FR_TXFF,0,deadline,&spins))
			goto timeout;
		if(!serial_ring_get(&port->tx,&value))continue;
		pl01x_write_char(port,value);
	}
	pl01x_tx_irq(port,false);
	if(!pl01x_tx_wait_flags(
		port,
		UART01X_FR_BUSY|UART01X_FR_TXFE,
		UART01X_FR_TXFE,deadline,&spins
	))goto timeout;
	pl01x_tx_unlock_irqrestore(port,flags);
	return 0;
	timeout:
	pl01x_tx_unlock_irqrestore(port,flags);
	RET(ETIMEDOUT);
}

static int pl01x_rx_wait(device*dev,bool nonblock){
	struct pl01x_port*port;
	if(unlikely(!dev||!(port=dev->data)||!port->base))RET(EINVAL);
	if(!serial_ring_empty(&port->rx))RET(0);
	if(pl01x_irq_can_run(port))while(serial_ring_empty(&port->rx)){
		if(nonblock)RET(EAGAIN);
		cpu_relax();
	}else while(pl01x_read(port,UART01X_FR)&UART01X_FR_RXFE){
		if(nonblock)RET(EAGAIN);
		cpu_relax();
	}
	RET(0);
}

static int pl01x_rx_event_wait(device*dev,bool nonblock){
	struct pl01x_port*port;
	uintn_t flags;
	int r=0;
	if(unlikely(!dev))RET(EINVAL);
	if(__atomic_load_n(&dev->status,__ATOMIC_ACQUIRE)!=DEVICE_STARTED)RET(ENODEV);
	if(unlikely(!(port=dev->data)||!port->base))RET(EINVAL);
	if(unlikely(!pl01x_irq_can_run(port)))RET(ENOTSUP);
	flags=spinlock_lock_irqsave(&port->rx_lock);
	for(;;){
		if(__atomic_load_n(&dev->status,__ATOMIC_ACQUIRE)!=DEVICE_STARTED){
			r=ENODEV;
			break;
		}
		if(!serial_ring_empty(&port->rx))break;
		if(nonblock){
			r=EAGAIN;
			break;
		}
		if((r=sched_handoff_wait(
			&port->rx_event,&port->rx_lock,&flags,0
		))!=0)break;
	}
	if(__atomic_load_n(&dev->status,__ATOMIC_ACQUIRE)!=DEVICE_STARTED)r=ENODEV;
	spinlock_unlock_irqrestore(&port->rx_lock,flags);
	return r;
}

static void pl01x_rx_event_cancel(device*dev){
	struct pl01x_port*port=dev?dev->data:NULL;
	if(!port)return;
	uintn_t flags=spinlock_lock_irqsave(&port->rx_lock);
	wait_queue_wake_all(&port->rx_event);
	spinlock_unlock_irqrestore(&port->rx_lock,flags);
}

static int pl01x_putc(device*dev,bool nonblock,uint8_t c){
	int r;
	struct pl01x_port*port;
	if(unlikely(!dev||!(port=dev->data)||!port->base))ERET(EINVAL);
	if(__atomic_load_n(&port->tx_stalled,__ATOMIC_ACQUIRE)){
		if(unlikely((r=pl01x_tx_poll(port,c,nonblock))!=0))ERET(r);
	}else if(pl01x_irq_can_run(port)){
		if(unlikely((r=pl01x_tx_wait(dev,nonblock))!=0))return -r;
		if(unlikely(!pl01x_tx_start(port,c)))ERET(EAGAIN);
	}else{
		if(unlikely(nonblock&&(pl01x_read(port,UART01X_FR)&UART01X_FR_TXFF)))ERET(EAGAIN);
		if(unlikely((r=pl01x_tx_poll(port,c,nonblock))!=0))ERET(r);
	}
	errno=0;
	return 1;
}

ssize_t pl01x_log_write(device*dev,const char*str,size_t len){
	struct pl01x_port*port=dev?dev->data:NULL;
	size_t done,accepted;
	uintn_t flags;
	bool complete;
	bool panic=kern_panic_in_progress();
	bool prober=false;
	if(unlikely(!port||!port->base||!str))return -EINVAL;
	if(!len)return 0;
	if(panic){
		if(spinlock_trylock(&port->tx_lock)!=0){
#ifdef CONFIG_FULL_SELFTEST
			__atomic_store_n(&port->test_tx_abort_seen,true,__ATOMIC_RELEASE);
#endif
			pl01x_log_add_dropped(port,len);
			return -EAGAIN;
		}
		pl01x_tx_owner_set(port);
		if(!pl01x_tx_enabled(port)){
			pl01x_log_add_dropped(port,len);
			pl01x_tx_unlock(port);
			return -EAGAIN;
		}
		accepted=0;
		complete=false;
		done=pl01x_log_send_locked(port,str,len,&accepted,&complete);
		if(done<len)pl01x_log_add_dropped(port,len-done);
		pl01x_tx_unlock(port);
		return done?((ssize_t)done):-EAGAIN;
	}
	if(__atomic_load_n(&port->tx_stalled,__ATOMIC_ACQUIRE)){
		uint64_t probe_after=__atomic_load_n(&port->tx_probe_after,__ATOMIC_ACQUIRE);
		uint64_t now=pl01x_counter_read(port);
		uint64_t interval=pl01x_ticks_from_ms(port,PL01X_TX_PROBE_INTERVAL_MS);
		if(probe_after&&(!interval||now<probe_after)){
			pl01x_log_add_dropped(port,len);
			return 0;
		}
		uint64_t next=interval?pl01x_tx_ticks_add(now,interval):0;
		if(interval&&!__atomic_compare_exchange_n(
			&port->tx_probe_after,
			&probe_after,next,false,
			__ATOMIC_ACQ_REL,__ATOMIC_ACQUIRE
		)){
			if(__atomic_load_n(&port->tx_stalled,__ATOMIC_ACQUIRE)){
				pl01x_log_add_dropped(port,len);
				return 0;
			}
		}else{
			prober=true;
		}
	}
	uint64_t lock_start=pl01x_counter_read(port);
	uint64_t lock_cap_ticks=pl01x_ticks_from_ms(port,PL01X_TX_LOCK_SPIN_MS);
	uint64_t lock_cap=lock_cap_ticks?
		pl01x_tx_ticks_add(lock_start,lock_cap_ticks):0;
	uint64_t lock_deadline=lock_cap;
	uint64_t lock_spins=(uint64_t)PL01X_TX_LOCK_SPIN_MS*100000U;
	uint64_t wait_deadline=0;
	uint64_t wait_spins=(uint64_t)PL01X_TX_LOCK_WAIT_MS*100000U;
	bool lock_waiting=false,lock_abort=false,lock_timed_out=false;
	flags=irq_save();
	/* IRQs stay masked; yield while rechecking aborts and the 50/200 ms bounds. */
	for(;;){
		if(spinlock_trylock(&port->tx_lock)==0){
			pl01x_tx_owner_set(port);
#ifdef CONFIG_FULL_SELFTEST
			if(!lock_waiting)
				port->test_tx_lock_spin_ticks=
					pl01x_counter_read(port)-lock_start;
#endif
			break;
		}
		if(pl01x_tx_lock_abort_requested(port)){
#ifdef CONFIG_FULL_SELFTEST
			__atomic_store_n(&port->test_tx_abort_seen,true,__ATOMIC_RELEASE);
#endif
			lock_abort=true;
			break;
		}
		if(!lock_waiting){
			if(!pl01x_tx_expired_port(port,lock_deadline,&lock_spins)){
				cpu_relax();
				continue;
			}
			lock_waiting=true;
			uint64_t ticks=pl01x_ticks_from_ms(port,PL01X_TX_LOCK_WAIT_MS);
			wait_deadline=ticks?
				pl01x_tx_ticks_add(pl01x_counter_read(port),ticks):0;
#ifdef CONFIG_FULL_SELFTEST
			__atomic_store_n(&port->test_tx_lock_waiting,true,__ATOMIC_RELEASE);
			port->test_tx_lock_spin_ticks=
				pl01x_counter_read(port)-lock_start;
#endif
		}else if(pl01x_tx_expired_port(port,wait_deadline,&wait_spins)){
			lock_abort=true,lock_timed_out=true;
			break;
		}
		cpu_relax();
	}
	if(lock_abort){
		irq_restore(flags);
		pl01x_log_add_dropped(port,len);
		if(lock_timed_out)pl01x_tx_stall(port);
		return 0;
	}
	if(!pl01x_tx_enabled(port)){
		pl01x_log_add_dropped(port,len);
		pl01x_tx_unlock_irqrestore(port,flags);
		return 0;
	}
	if(__atomic_load_n(&port->tx_stalled,__ATOMIC_ACQUIRE)){
		if(!prober){
			pl01x_log_add_dropped(port,len);
			pl01x_tx_unlock_irqrestore(port,flags);
			return 0;
		}
		uint64_t progress_ticks=pl01x_tx_progress_ticks(port);
		uint64_t deadline=progress_ticks?
			pl01x_tx_ticks_add(pl01x_counter_read(port),progress_ticks):0;
		uint64_t spins=(uint64_t)PL01X_TX_TIMEOUT_MS*100000U;
		if(!pl01x_tx_wait_flags(
			port,
			UART01X_FR_BUSY|UART01X_FR_TXFF,0,deadline,&spins
		)){
			pl01x_log_add_dropped(port,len);
			pl01x_tx_unlock_irqrestore(port,flags);
			return 0;
		}
		pl01x_tx_unstall(port);
	}
	if(!pl01x_log_emit_notice_locked(port)){
		pl01x_log_add_dropped(port,len);
		pl01x_tx_unlock_irqrestore(port,flags);
		return 0;
	}
	accepted=0;
	complete=false;
	done=pl01x_log_send_locked(port,str,len,&accepted,&complete);
	if(done<len)pl01x_log_add_dropped(port,len-done);
	if(!complete&&!kern_panic_in_progress()&&
		!__atomic_load_n(&panic_stop,__ATOMIC_ACQUIRE))pl01x_tx_stall(port);
	pl01x_tx_unlock_irqrestore(port,flags);
	return (ssize_t)done;
}

static int pl01x_getc(device*dev,bool nonblock,uint8_t*c){
	int r;
	uint16_t ret;
	uintn_t flags;
	struct pl01x_port*port;
	if(unlikely(!c))ERET(EINVAL);
	*c=0;
	if(unlikely(!dev||!(port=dev->data)||!port->base))ERET(EINVAL);
	retry:
	if(unlikely((r=pl01x_rx_wait(dev,nonblock))!=0))return -r;
	flags=spinlock_lock_irqsave(&port->rx_lock);
	if(!serial_ring_get(&port->rx,&ret)){
		if(unlikely(pl01x_read(port,UART01X_FR)&UART01X_FR_RXFE)){
			spinlock_unlock_irqrestore(&port->rx_lock,flags);
			if(nonblock)ERET(EAGAIN);
			goto retry;
		}
		ret=pl01x_read_char(port);
	}
	spinlock_unlock_irqrestore(&port->rx_lock,flags);
	if(unlikely(ret&PL01X_RX_ERROR))ERET(EIO);
	*c=ret;
	errno=0;
	return 1;
}

static int pl01x_probe(device*dev){
	uint32_t val=0;
	struct pl01x_port*port;
	const char*name;
	if(unlikely(!dev||!dev->driver||!(port=dev->data)))RET(EINVAL);
	if(unlikely(!dev->res||dev->res->length<=0))RET(ENODEV);
	if(unlikely(dev->res->next))RET(ERANGE);
	port->base=dev->res->base;
	port->dev=dev;
	port->length=dev->res->length;
	__atomic_store_n(&port->counter_frequency,pl01x_counter_frequency(),__ATOMIC_RELEASE);
	port->tx_probe_after=0;
	port->log_drop_pending=0;
	port->drop_notice[0]=0;
	port->drop_notice_length=0;
	port->drop_notice_sent=0;
	port->drop_notice_count=0;
	port->tx_stalled=false;
#ifdef CONFIG_FULL_SELFTEST
	port->test_fake_tx=false;
#endif
	port->baud_rate=PL01X_MIN_BAUD;
	if(dev->acpi){
		const struct acpi_serial_info*info=dev->acpi->data;
		if(unlikely(!info||!info->valid))RET(EINVAL);
		if(info->baud)port->baud_rate=info->baud;
		port->pl011=true;
		val=info->size;
		name=uart_pl011;
	}else{
		uint32_t baud=0;
		of_read_u32(&dev->of,"fifo-size",&port->fifo_depth);
		if(!of_read_u32(&dev->of,"current-speed",&baud)&&baud)
			port->baud_rate=baud;
		if(unlikely(
			dev->of.match->data!=&uart_pl010&&
			dev->of.match->data!=&uart_pl011
		))RET(EINVAL);
		port->pl011=dev->of.match->data==&uart_pl011;
		name=*(const char**)dev->of.match->data;
		if(of_read_u32(&dev->of,"reg-io-width",&val)<0)val=4;
	}
	if(unlikely(dev->res->length<(port->pl011?PL011_REG_END:PL010_REG_END)))RET(ERANGE);
	switch(val){
		case sizeof(uint8_t):port->mem32=false;break;
		case sizeof(uint32_t):port->mem32=true;break;
		default:e_dev_warn(EINVAL,dev,"unsupported reg-io-width %d",val);
	}
	if(dev->acpi){
		const struct acpi_serial_info*info=dev->acpi->data;
		port->cr_valid=port->pl011&&port->mem32&&
			info->interface_type==0x03U;
	}else port->cr_valid=port->pl011&&port->mem32;
	spinlock_init(&port->control_lock);
	spinlock_init(&port->rx_lock);
	spinlock_init(&port->tx_lock);
	mutex_init(&port->configuration_lock,"pl01x-configuration");
	if(boot_serial_console_selected(dev)&&port->cr_valid){
		pl01x_enable_console(port);
		(void)pl01x_initialize_baud(dev);
	}
	device_defer_supplier(dev,NULL,NULL);
	port->rx_event=(wait_queue)wait_queue_initiator("pl01x-rx");
	port->irq=IRQ_SPURIOUS;
	dev_info(
		dev,
		"%s at 0x%"FMT_H64" (0x%"FMT_HN") with %d-bit mode%s",
		name,
		dev->res->real,port->base,port->mem32?32:8,
		port->irq_claimed?" and interrupt support":""
	);
	RET(0);
}

static of_match pl01x_of_match[]={
	{"arm,pl010",&uart_pl010},
	{"arm,pl011",&uart_pl011},
	{NULL,NULL},
};

static serial_driver pl01x={
	.driver = {
		.id        = "arm-pl01x",
		.name      = "ARM PrimeCell PL010/PL011 UART",
		.type      = DRIVER_SERIAL,
		.probe     = pl01x_probe,
		.data_size = sizeof(struct pl01x_port),
		.of        = pl01x_of_match,
		.features  = {
			.mmio = true,
			.early = true,
			.console = true,
			.logger = true,
			.translatable = true,
		},
	},
	.tty = {
		.name_prefix = "ttyAMA",
		.index = 0,
		.major = 204,
		.minor = 64,
		.count = 1,
	},
	.putc = pl01x_putc,
	.log_write = pl01x_log_write,
	.log_write_panic_safe = true,
	.log_dropped = pl01x_log_dropped,
	.getc = pl01x_getc,
	.tx_wait = pl01x_tx_wait,
	.tx_drain = pl01x_tx_drain,
	.rx_wait = pl01x_rx_wait,
	.rx_event_wait = pl01x_rx_event_wait,
	.rx_event_cancel = pl01x_rx_event_cancel,
	.get_configuration = pl01x_get_configuration,
	.set_configuration = pl01x_set_configuration,
	.get_control = pl01x_get_control,
	.set_control = pl01x_set_control,
};

REGISTER_DRIVER(pl01x);

static void pl01x_refresh_baud(void){
	size_t count=0;
	device**devices=device_bus_snapshot(&count);
	if(!devices)return;
	for(size_t i=0;i<count;i++){
		device*dev=devices[i];
		if(!dev||!dev->driver||dev->status!=DEVICE_STARTED||
			dev->driver!=&pl01x.driver||!boot_serial_console_selected(dev))continue;
		struct pl01x_port*port=dev->data;
		if(!port||!port->cr_valid)continue;
		(void)pl01x_initialize_baud(dev);
	}
	device_bus_snapshot_put(devices,count);
}
REGISTER_PROBE_INIT(pl01x_refresh_baud);
