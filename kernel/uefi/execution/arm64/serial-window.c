/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * A loader's view of a host serial port.
 *
 * Loaders drive the SPCR/DBG2 UART directly, for example Windows EMS. The
 * host keeps driving the same port, so instead of exposing its registers the
 * Runtime emulates a GENI serial engine at that address: transmitted bytes
 * and received input go through the TTY, shared with every other user.
 */

#define TAG "efi-serial"
#include<reference/esr.h>
#include<arch/arm64/emulated-memory.h>
#include<kernel/core/log.h>
#include<kernel/soc/qcom/geni-se.h>
#include<kernel/tty/tty-stream.h>
#include<kernel/mm/mmio.h>
#include"cpu-state-private.h"
#include"../execution-private.h"

#define WINDOW_REGISTERS 0x1000U
#define UART_TX_TRANS_LEN 0x270U
#define UART_START_TX 1U
#define UART_START_READ 1U
#define FIFO_BYTES 4U
#define RX_CAPACITY 4096U

struct efi_serial_window{
	tty_endpoint*endpoint;
	tty_rx_subscription*rx;
	uint64_t base;
	uint64_t length;
	/* Hardware identification, read once from the real engine. */
	uint32_t identity[WINDOW_REGISTERS/sizeof(uint32_t)];
	/* Configuration writes land here and never reach the hardware. */
	uint32_t shadow[WINDOW_REGISTERS/sizeof(uint32_t)];
	uint32_t tx_remaining;
	uint32_t m_irq;
	uint32_t s_irq;
	bool rx_active;
	bool reported;
};

static bool identity_register(unsigned offset){
	switch(offset){
		case GENI_FW_REVISION_RO:case GENI_IF_DISABLE_RO:
		case SE_HW_PARAM_0:case SE_HW_PARAM_1:return true;
		default:return false;
	}
}

static uint32_t rx_bytes(efi_serial_window*window){
	tty_rx_state state={0};
	if(!window->rx||tty_rx_status(window->rx,&state))return 0;
	return state.available>UINT32_MAX?UINT32_MAX:(uint32_t)state.available;
}

static uint32_t read_register(efi_serial_window*window,unsigned offset){
	uint32_t available;
	switch(offset){
		case SE_GENI_STATUS:
			return (window->tx_remaining?M_GENI_CMD_ACTIVE:0)|(window->rx_active?S_GENI_CMD_ACTIVE:0);
		case SE_GENI_M_IRQ_STATUS:
			/* The transmit FIFO always drains at once. */
			return window->m_irq|(window->tx_remaining?M_TX_FIFO_WATERMARK_EN:0);
		case SE_GENI_S_IRQ_STATUS:
			return window->s_irq|(window->rx_active&&rx_bytes(window)?S_RX_FIFO_WATERMARK_EN|S_RX_FIFO_LAST_EN:0);
		case SE_GENI_TX_FIFO_STATUS:return 0;
		case SE_GENI_RX_FIFO_STATUS:
			available=window->rx_active?rx_bytes(window):0;
			if(!available)return 0;
			/* Report whole words plus the valid bytes of the last one. */
			return ((available+FIFO_BYTES-1)/FIFO_BYTES)|RX_LAST|
				((available%FIFO_BYTES?available%FIFO_BYTES:FIFO_BYTES)<<RX_LAST_BYTE_VALID_SHFT);
		case SE_GENI_RX_FIFOn:{
			uint8_t bytes[FIFO_BYTES]={0};
			size_t read=0;
			if(window->rx)(void)tty_rx_read(window->rx,bytes,MIN((size_t)FIFO_BYTES,(size_t)rx_bytes(window)),&read);
			return (uint32_t)bytes[0]|(uint32_t)bytes[1]<<8|(uint32_t)bytes[2]<<16|(uint32_t)bytes[3]<<24;
		}
		default:break;
	}
	if(offset<WINDOW_REGISTERS&&identity_register(offset))return window->identity[offset/sizeof(uint32_t)];
	return offset<WINDOW_REGISTERS?window->shadow[offset/sizeof(uint32_t)]:0;
}

static void transmit(efi_serial_window*window,uint32_t word){
	uint8_t bytes[FIFO_BYTES]={(uint8_t)word,(uint8_t)(word>>8),(uint8_t)(word>>16),(uint8_t)(word>>24)};
	size_t count=MIN((size_t)FIFO_BYTES,(size_t)window->tx_remaining),written=0;
	if(!count)return;
	(void)tty_endpoint_write(window->endpoint,false,bytes,count,&written);
	window->tx_remaining-=(uint32_t)count;
	if(!window->tx_remaining)window->m_irq|=M_CMD_DONE_EN;
}

static void write_register(efi_serial_window*window,unsigned offset,uint32_t value){
	switch(offset){
		case SE_GENI_M_CMD0:
			if((value&M_OPCODE_MSK)>>M_OPCODE_SHFT==UART_START_TX){
				window->tx_remaining=window->shadow[UART_TX_TRANS_LEN/sizeof(uint32_t)];
				if(!window->tx_remaining)window->m_irq|=M_CMD_DONE_EN;
			}
			return;
		case SE_GENI_M_CMD_CTRL_REG:
			if(value&(M_GENI_CMD_CANCEL|M_GENI_CMD_ABORT)){
				window->tx_remaining=0;
				window->m_irq|=value&M_GENI_CMD_ABORT?M_CMD_ABORT_EN:M_CMD_CANCEL_EN;
			}
			return;
		case SE_GENI_M_IRQ_CLEAR:window->m_irq&=~value;return;
		case SE_GENI_S_CMD0:
			if((value&S_OPCODE_MSK)>>S_OPCODE_SHFT==UART_START_READ)window->rx_active=true;
			return;
		case SE_GENI_S_CMD_CTRL_REG:
			if(value&(S_GENI_CMD_CANCEL|S_GENI_CMD_ABORT)){
				window->rx_active=false;
				window->s_irq|=value&S_GENI_CMD_ABORT?S_CMD_ABORT_EN:S_CMD_CANCEL_EN;
			}
			return;
		case SE_GENI_S_IRQ_CLEAR:window->s_irq&=~value;return;
		case SE_GENI_TX_FIFOn:transmit(window,value);return;
		default:break;
	}
	if(offset<WINDOW_REGISTERS&&!identity_register(offset))window->shadow[offset/sizeof(uint32_t)]=value;
}

typedef struct window_access{
	efi_serial_window*window;
	/* Physical minus virtual address of the faulting page. */
	uint64_t delta;
}window_access;

static int transfer(void*context,const arm64_emulated_memory_access*access){
	window_access*state=context;
	efi_serial_window*window=state->window;
	uint64_t physical=access->address+state->delta;
	if(access->size!=sizeof(uint32_t)||(physical&3U)||physical<window->base||physical-window->base>=WINDOW_REGISTERS)
		return EFAULT;
	unsigned offset=(unsigned)(physical-window->base);
	uint32_t value=0;
	if(access->write){
		memcpy(&value,access->data,sizeof(value));
		write_register(window,offset,value);
	}else{
		value=read_register(window,offset);
		memcpy(access->data,&value,sizeof(value));
	}
	return 0;
}

/* Finds or creates the emulated port whose registers contain physical. */
static efi_serial_window*window_for(efi_arm64_cpu_state*state,uint64_t physical){
	efi_serial_window*window=state->serial;
	if(window)return physical>=window->base&&physical-window->base<WINDOW_REGISTERS?window:NULL;
	tty_mmio_window port={0};
	tty_endpoint*endpoint=tty_endpoint_get_by_mmio(physical,&port);
	if(!endpoint)return NULL;
	tty_record record;
	if(tty_endpoint_record_get(endpoint,&record)||!strstr(record.driver_name,"geni")||
		port.length<WINDOW_REGISTERS||!port.registers||!(window=zalloc(sizeof(*window)))){
		tty_endpoint_put(endpoint);
		return NULL;
	}
	window->endpoint=endpoint;
	window->base=port.physical;
	window->length=port.length;
	/* Read-only identification is safe to share with the host driver. */
	static const unsigned identity[]={GENI_FW_REVISION_RO,GENI_IF_DISABLE_RO,SE_HW_PARAM_0,SE_HW_PARAM_1};
	for(size_t i=0;i<ARRAY_SIZE(identity);i++)
		window->identity[identity[i]/sizeof(uint32_t)]=mmio_read32((uint8_t*)port.registers+identity[i]);
	(void)tty_rx_subscribe(endpoint,RX_CAPACITY,NULL,NULL,&window->rx);
	state->serial=window;
	log_info("Runtime %llu shares %s through an emulated GENI port at %#llx",
		(unsigned long long)state->domain->id,record.name,(unsigned long long)port.physical);
	return window;
}

bool efi_arm64_serial_fault(efi_execution*image,cpu_context*context){
	cpu_context_aarch64*cpu=&context->arm64;
	efi_arm64_cpu_state*state;
	bool handled=false;
	uint32_t instruction;
	if(cpu->esr_data.EC!=ESR_EC_LOW_EL_DATA_ABRT||efi_execution_el1(image->domain->execution))return false;
	if(efi_arm64_cpu_fetch_instruction(image,cpu->elr,&instruction))return false;
	if(efi_arm64_cpu_begin(image->domain,&state))return false;
	uint64_t physical=cpu->far;
	if(state->native_active){
		const arm64_stage1_context stage={.level=ARM64_STAGE1_EL1};
		arm64_stage1_translation translated={0};
		arm64_stage1_physical_ops operations=efi_arm64_physical_ops;
		operations.read_authorized=efi_arm64_table_read_locked;
		arm64_stage1_access access=cpu->esr_data.ISS.data_abrt.WnR?ARM64_STAGE1_WRITE:ARM64_STAGE1_READ;
		if(arm64_stage1_translate(&state->translation,&operations,state,cpu->far,1,access,&stage,&translated))goto done;
		physical=(uint64_t)translated.physical;
	}
	efi_serial_window*window=window_for(state,physical);
	if(!window)goto done;
	window_access access={.window=window,.delta=physical-cpu->far};
	handled=!arm64_emulate_load_store(cpu,instruction,transfer,&access);
	if(!handled&&!window->reported){
		window->reported=true;
		log_warn("Runtime %llu: unsupported serial access %#x at %#llx",
			(unsigned long long)image->domain->id,instruction,(unsigned long long)physical);
	}
done:
	efi_arm64_cpu_end(state);
	return handled;
}

void efi_arm64_serial_release_locked(efi_arm64_cpu_state*state){
	efi_serial_window*window=state->serial;
	if(!window)return;
	if(window->rx)tty_rx_unsubscribe(window->rx);
	tty_endpoint_put(window->endpoint);
	free(window);
	state->serial=NULL;
}
