/* SPDX-License-Identifier: GPL-2.0-only */
#include"msm-geni-private.h"
#include<errno.h>
#include<stdlib.h>
#include<kernel/mm/mmio.h>
#include<kernel/time/timer.h>
#include<platform.h>

#define GENI_UART_RX_SIZE (64U*1024U)
#define GENI_UART_TX_SIZE (8U*1024U)
#define GENI_UART_TX_LEN 0x270U
#define GENI_UART_MANUAL_RFR 0x2acU
#define GENI_UART_TX_ERRORS (M_CMD_FAILURE_EN|M_CMD_OVERRUN_EN|M_ILLEGAL_CMD_EN|M_TX_FIFO_RD_ERR_EN|M_TX_FIFO_WR_ERR_EN)
#define GENI_UART_TX_IRQS (M_CMD_DONE_EN|M_TX_FIFO_WATERMARK_EN|GENI_UART_TX_ERRORS)

void msm_geni_uart_update_rfr_locked(geni_port*port){
	uint32_t value=0;
	if(!port->rts||port->rx_throttled)value=BIT(31)|BIT(1);
	else if(!port->flow)value=BIT(31)|BIT(0);
	mmio_write32(port->se.base+GENI_UART_MANUAL_RFR,value);
	mem_barrier();
}

bool msm_geni_uart_store_rx_locked(geni_port*port,uint8_t value){
	if(!port->io_active)return serial_ring_put(&port->rx,value);
	if(!geni_buffer_put(&port->rx_buffer,value)){
		port->rx_overruns++;
		port->io_error=EOVERFLOW;
		return false;
	}
	if(!port->rx_throttled&&geni_buffer_count(&port->rx_buffer)>=GENI_UART_RX_SIZE-2048U){
		port->rx_throttled=true;
		msm_geni_uart_update_rfr_locked(port);
	}
	return true;
}

static void receive_work(work_struct*work){
	geni_port*port=container_of(to_delayed_work(work),geni_port,receive_work);
	uint8_t data[512];
	for(unsigned pass=0;pass<16;pass++){
		uintn_t flags=spinlock_lock_irqsave(&port->rx_lock);
		if(!port->io_active||port->changing){spinlock_unlock_irqrestore(&port->rx_lock,flags);return;}
		unsigned count=MIN(geni_buffer_count(&port->rx_buffer),sizeof(data));
		for(unsigned i=0;i<count;i++)data[i]=port->rx_buffer.data[(port->rx_buffer.tail+i)&(GENI_UART_RX_SIZE-1)];
		spinlock_unlock_irqrestore(&port->rx_lock,flags);
		if(!count)return;
		size_t used=serdev_controller_receive_buf(port->serdev,data,count);
		flags=spinlock_lock_irqsave(&port->rx_lock);
		port->rx_buffer.tail+=used;
		if(!port->changing&&port->rx_throttled&&geni_buffer_count(&port->rx_buffer)<GENI_UART_RX_SIZE/2){
			port->rx_throttled=false;
			msm_geni_uart_update_rfr_locked(port);
		}
		bool active=port->io_active;
		spinlock_unlock_irqrestore(&port->rx_lock,flags);
		if(!active)return;
		if(used<count){schedule_delayed_work(&port->receive_work,1);return;}
	}
	schedule_delayed_work(&port->receive_work,0);
}

static void tx_fill_locked(geni_port*port){
	unsigned used=mmio_read32(port->se.base+SE_GENI_TX_FIFO_STATUS)&TX_FIFO_WC;
	unsigned room=used<port->tx_fifo_depth?(port->tx_fifo_depth-used)*4U:0;
	while(room&&port->tx_remaining){
		unsigned bytes=MIN(MIN(room,port->tx_remaining),4U);
		uint32_t word=0;
		for(unsigned i=0;i<bytes;i++)word|=(uint32_t)geni_buffer_get(&port->tx_buffer)<<(8U*i);
		mmio_write32(port->se.base+SE_GENI_TX_FIFOn,word);
		room-=bytes;
		port->tx_remaining-=bytes;
	}
	if(!port->tx_remaining){
		uint32_t mask=mmio_read32(port->se.base+SE_GENI_M_IRQ_EN);
		mmio_write32(port->se.base+SE_GENI_M_IRQ_EN,mask&~M_TX_FIFO_WATERMARK_EN);
	}
	mem_barrier();
}

static void tx_start_locked(geni_port*port){
	if(port->tx_active||!geni_buffer_count(&port->tx_buffer)||port->io_error)return;
	port->tx_remaining=geni_buffer_count(&port->tx_buffer);
	port->tx_active=true;
	mmio_write32(port->se.base+SE_GENI_M_IRQ_CLEAR,GENI_UART_TX_IRQS);
	mmio_write32(port->se.base+SE_GENI_TX_WATERMARK_REG,2);
	mmio_write32(port->se.base+GENI_UART_TX_LEN,port->tx_remaining);
	geni_se_setup_m_cmd(&port->se,1,0);
	mem_barrier();
	uint32_t mask=mmio_read32(port->se.base+SE_GENI_M_IRQ_EN);
	mmio_write32(port->se.base+SE_GENI_M_IRQ_EN,mask|GENI_UART_TX_IRQS);
	tx_fill_locked(port);
}

bool msm_geni_uart_service_tx_locked(geni_port*port,bool*wake){
	if(!port->io_active||port->changing)return false;
	uint32_t status=mmio_read32(port->se.base+SE_GENI_M_IRQ_STATUS)&GENI_UART_TX_IRQS;
	if(!status)return false;
	mmio_write32(port->se.base+SE_GENI_M_IRQ_CLEAR,status);
	mem_barrier();
	if(status&GENI_UART_TX_ERRORS)port->io_error=EIO;
	if(status&M_CMD_DONE_EN){
		if(port->tx_remaining)port->io_error=EIO;
		port->tx_active=false;
	}
	if(port->io_error){
		uint32_t mask=mmio_read32(port->se.base+SE_GENI_M_IRQ_EN);
		mmio_write32(port->se.base+SE_GENI_M_IRQ_EN,mask&~GENI_UART_TX_IRQS);
	}else{
		if(port->tx_active&&(status&M_TX_FIFO_WATERMARK_EN))tx_fill_locked(port);
		if(!port->tx_active)tx_start_locked(port);
	}
	*wake=true;
	return true;
}

static ssize_t write_buf(struct serdev_controller*c,const uint8_t*data,size_t count){
	geni_port*port=serdev_controller_get_drvdata(c);
	uintn_t flags=spinlock_lock_irqsave(&port->rx_lock);
	int r=port->io_error;
	size_t accepted=0;
	if(!port->io_active||port->changing)r=EBUSY;
	if(!r){
		while(accepted<count&&geni_buffer_put(&port->tx_buffer,data[accepted]))accepted++;
		tx_start_locked(port);
	}
	spinlock_unlock_irqrestore(&port->rx_lock,flags);
	return r?-r:(ssize_t)accepted;
}

static int open_port(struct serdev_controller*c){
	geni_port*port=serdev_controller_get_drvdata(c);
	int r;
	port->rx_buffer=(geni_buffer){.data=malloc(GENI_UART_RX_SIZE),.size=GENI_UART_RX_SIZE};
	port->tx_buffer=(geni_buffer){.data=malloc(GENI_UART_TX_SIZE),.size=GENI_UART_TX_SIZE};
	if(!port->rx_buffer.data||!port->tx_buffer.data){r=ENOMEM;goto fail;}
	uintn_t flags=spinlock_lock_irqsave(&port->rx_lock);
	port->io_active=true;
	port->tx_active=false;
	port->rx_throttled=false;
	port->rfr_open=false;
	port->rts=true;
	port->flow=true;
	port->io_error=0;
	port->rx_overruns=0;
	spinlock_unlock_irqrestore(&port->rx_lock,flags);
	if(!(r=msm_geni_uart_start_io(port)))return 0;
	flags=spinlock_lock_irqsave(&port->rx_lock);
	port->io_active=false;
	spinlock_unlock_irqrestore(&port->rx_lock,flags);
	(void)msm_geni_uart_stop_io(port);
	cancel_delayed_work_sync(&port->receive_work);
fail:
	free(port->rx_buffer.data);
	free(port->tx_buffer.data);
	port->rx_buffer=(geni_buffer){0};
	port->tx_buffer=(geni_buffer){0};
	return r;
}

static int close_port(struct serdev_controller*c){
	geni_port*port=serdev_controller_get_drvdata(c);
	uintn_t flags=spinlock_lock_irqsave(&port->rx_lock);
	port->io_active=false;
	port->rts=false;
	msm_geni_uart_update_rfr_locked(port);
	spinlock_unlock_irqrestore(&port->rx_lock,flags);
	int r=msm_geni_uart_stop_io(port);
	cancel_delayed_work_sync(&port->receive_work);
	if(r)return r;
	free(port->rx_buffer.data);
	free(port->tx_buffer.data);
	port->rx_buffer=(geni_buffer){0};
	port->tx_buffer=(geni_buffer){0};
	port->tx_active=false;
	return 0;
}

static unsigned set_baudrate(struct serdev_controller*c,unsigned baud){
	geni_port*port=serdev_controller_get_drvdata(c);
	int r=msm_geni_uart_set_baud(port,baud);
	if(r){errno=r;return 0;}
	return port->baud_rate;
}

static int set_flow_control(struct serdev_controller*c,bool enable){
	geni_port*port=serdev_controller_get_drvdata(c);
	uint32_t value;
	int r=msm_geni_uart_get_control(port->se.dev,&value);
	if(r)return r;
	value&=SERIAL_CONTROL_RTS|SERIAL_CONTROL_HARDWARE_LOOPBACK;
	if(enable)value|=SERIAL_CONTROL_HARDWARE_FLOW;
	return msm_geni_uart_set_control(port->se.dev,value);
}

static int set_rts(struct serdev_controller*c,bool enable){
	geni_port*port=serdev_controller_get_drvdata(c);
	uint32_t value;
	int r=msm_geni_uart_get_control(port->se.dev,&value);
	if(r)return r;
	value&=SERIAL_CONTROL_HARDWARE_FLOW|SERIAL_CONTROL_HARDWARE_LOOPBACK;
	if(enable)value|=SERIAL_CONTROL_RTS;
	return msm_geni_uart_set_control(port->se.dev,value);
}

static int wait_until_sent(struct serdev_controller*c,uint64_t timeout_ms){
	geni_port*port=serdev_controller_get_drvdata(c);
	uint64_t start=timer_read_milliseconds();
	int r=0;
	uintn_t flags=spinlock_lock_irqsave(&port->rx_lock);
	while(port->tx_active||geni_buffer_count(&port->tx_buffer)){
		if(port->io_error){r=port->io_error;break;}
		uint64_t elapsed=timer_read_milliseconds()-start;
		if(elapsed>=timeout_ms){r=ETIMEDOUT;break;}
		r=wait_queue_wait_guarded_irqsave_timeout(&port->rx_event,&port->rx_lock,&flags,timeout_ms-elapsed);
		if(r)break;
	}
	if(!r)r=port->io_error;
	spinlock_unlock_irqrestore(&port->rx_lock,flags);
	return r;
}

static const struct serdev_controller_ops controller_ops={
	.open=open_port,.close=close_port,.write_buf=write_buf,.set_baudrate=set_baudrate,
	.set_flow_control=set_flow_control,.set_rts=set_rts,.wait_until_sent=wait_until_sent,
};

int msm_geni_uart_serdev_add(geni_port*port){
	struct serdev_controller*c=serdev_controller_alloc(port->se.dev,port->se.dev,0);
	int r;
	if(!c)return ENOMEM;
	c->ops=&controller_ops;
	serdev_controller_set_drvdata(c,port);
	INIT_DELAYED_WORK(&port->receive_work,receive_work);
	if((r=serdev_controller_add(c))){serdev_controller_put(c);return r;}
	port->serdev=c;
	return 0;
}

int msm_geni_uart_serdev_remove(geni_port*port){
	int r;
	if(!port->serdev)return 0;
	if((r=serdev_controller_remove(port->serdev)))return r;
	msm_geni_uart_runtime_remove(port);
	cancel_delayed_work_sync(&port->receive_work);
	serdev_controller_put(port->serdev);
	port->serdev=NULL;
	return 0;
}
