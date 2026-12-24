/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"../../drivers/serial/msm-geni-private.h"
#include<errno.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/mm/mmio.h>
#include<kernel/tty/serial.h>
#include<kernel/tests/selftest.h>

typedef struct geni_uart_dma_sim{
	unsigned allocs,frees,syncs,maps,unmaps;
	bool fail_map;
	bool map_can_block;
}geni_uart_dma_sim;

static int sim_alloc(
	geni_port*port,size_t size,uint8_t**cpu,dma_addr_t*address
){
	geni_uart_dma_sim*sim=port->dma_data;
	sim->allocs++;
	if(!(*cpu=malloc(size)))return ENOMEM;
	*address=0x5000;
	return 0;
}

static void sim_free(
	geni_port*port,size_t size,void*cpu,dma_addr_t address
){
	geni_uart_dma_sim*sim=port->dma_data;
	(void)size;
	(void)address;
	sim->frees++;
	free(cpu);
}

static void sim_sync(
	geni_port*port,dma_addr_t address,size_t size,dma_direction dir
){
	geni_uart_dma_sim*sim=port->dma_data;
	(void)address;
	(void)size;
	(void)dir;
	sim->syncs++;
}

static int sim_map(
	geni_port*port,void*buffer,size_t length,dma_addr_t*address
){
	geni_uart_dma_sim*sim=port->dma_data;
	sim->maps++;
	sim->map_can_block=sched_can_block();
	if(sim->fail_map)return EIO;
	*address=(dma_addr_t)(uintptr_t)buffer;
	mmio_write32(port->se.base+SE_DMA_TX_LEN,length);
	return 0;
}

static void sim_unmap(
	geni_port*port,dma_addr_t address,size_t length
){
	geni_uart_dma_sim*sim=port->dma_data;
	(void)address;
	(void)length;
	sim->unmaps++;
}

static const geni_uart_dma_ops sim_ops={
	.alloc_rx=sim_alloc,
	.free_rx=sim_free,
	.sync_rx=sim_sync,
	.map_tx=sim_map,
	.unmap_tx=sim_unmap,
};

static uint16_t geni_uart_pop(geni_port*port){
	uint16_t value;
	return serial_ring_get(&port->rx,&value)?value:UINT16_MAX;
}

static bool geni_uart_pop_string(geni_port*port,const char*expected){
	for(size_t i=0;expected[i];i++)
		if(geni_uart_pop(port)!=(uint8_t)expected[i])return false;
	return serial_ring_empty(&port->rx);
}

static int qcom_geni_uart_selftest(void){
	const geni_uart_desc regular={.name="regular",.mode=GENI_SE_DMA};
	const geni_uart_desc legacy={.name="legacy",.rfr_open=true,.mode=GENI_SE_FIFO};
	const geni_uart_desc debug={.name="debug",.debug=true,.mode=GENI_SE_DMA};
	const geni_uart_desc console={.name="console",.console=true,.mode=GENI_SE_DMA};
	const geni_uart_desc fifo={.name="fifo",.mode=GENI_SE_FIFO};
	geni_uart_dma_sim sim={0};
	geni_port port;
	geni_wrapper wrapper;
	device se={0},wrapper_dev={0};
	uint8_t *mmio=zalloc(0x2000),*data;
	uint8_t tx[80];
	uintn_t flags;
	size_t completed=0;
	int r;
	unsigned passed=0,failed=0;
	#define check(test,message) do{ \
		if(test)passed++; \
		else{failed++;log_error("GENI UART self test: %s",message);} \
	}while(0)
	if(!mmio)return ENOMEM;
	memzero(&port,sizeof(port));
	port.se.dev=&se;
	port.se.base=mmio;
	wrapper=(geni_wrapper){.dev=&wrapper_dev};
	port.se.wrapper=&wrapper;
	port.dma_ops=&sim_ops;
	port.dma_data=&sim;
	msm_geni_uart_runtime_init(&port);
	port.baud_rate=115200;
	check(msm_geni_uart_dma_enabled(&regular,false,false)&&
		!msm_geni_uart_dma_enabled(&legacy,false,false),
		"only the mainline ordinary UART profile selects SE DMA");
	check(!msm_geni_uart_dma_enabled(&debug,false,false)&&
		!msm_geni_uart_dma_enabled(&console,false,false)&&
		!msm_geni_uart_dma_enabled(&regular,true,false)&&
		!msm_geni_uart_dma_enabled(&regular,false,true)&&
		!msm_geni_uart_dma_enabled(&fifo,false,false),
		"debug, console, early and FIFO-only nodes never select SE DMA");
	check(geni_se_dma_device(&port.se)==&wrapper_dev,
		"SE DMA streams through the wrapper DMA device");
	of_match*match=NULL;
	const driver*drv=driver_find_by_compatible("qcom,msm-geni-serial-hs",
		sizeof("qcom,msm-geni-serial-hs")-1,&match);
	check(drv&&match&&!msm_geni_uart_dma_enabled(match->data,false,false),
		"the downstream legacy binding preserves its FIFO mode");
	drv=driver_find_by_compatible("qcom,geni-uart",sizeof("qcom,geni-uart")-1,&match);
	check(drv&&match&&msm_geni_uart_dma_enabled(match->data,false,false),
		"the mainline ordinary UART binding selects SE DMA");
	port.dma_capable=true;
	port.runtime_ready=true;
	port.resources_on=true;
	se.features.console=true;
	mmio_write32(mmio+GENI_FW_REVISION_RO,GENI_SE_UART<<FW_REV_PROTOCOL_SHFT);
	(void)msm_geni_uart_start_io(&port);
	check(!port.dma_mode&&!port.rx_dma_active&&!sim.allocs&&
		!mmio_read32(mmio+SE_GENI_DMA_MODE_EN),
		"console ownership overrides a DMA-capable ordinary UART at setup");
	msm_geni_uart_dma_release(&port);
	port.early_configured=true;
	se.features.console=false;
	(void)msm_geni_uart_start_io(&port);
	check(!port.dma_mode&&!port.rx_dma_active&&
		!mmio_read32(mmio+SE_GENI_DMA_MODE_EN),
		"an early console retains FIFO mode during runtime handoff");
	/* A command that never stops ends the setup before the engine init. */
	port.clock_config=(2U<<CLK_DIV_SHFT)|SER_CLK_EN;
	port.clock_index=3;
	mmio_write32(mmio+GENI_OUTPUT_CTRL,0);
	mmio_write32(mmio+SE_GENI_CLK_SEL,5);
	mmio_write32(mmio+SE_GENI_STATUS,M_GENI_CMD_ACTIVE);
	r=msm_geni_uart_start_io(&port);
	check(r==ETIMEDOUT&&!mmio_read32(mmio+GENI_OUTPUT_CTRL)&&
		mmio_read32(mmio+GENI_SER_M_CLK_CFG)==port.clock_config&&
		mmio_read32(mmio+GENI_SER_S_CLK_CFG)==port.clock_config&&
		mmio_read32(mmio+SE_GENI_CLK_SEL)==3,
		"the port's clock replaces the one left before the engine init");
	port.clock_config=port.clock_index=0;
	msm_geni_uart_dma_release(&port);
	port.early_configured=false;
	port.resources_on=port.runtime_ready=false;
	memzero(mmio,0x2000);
	memzero(&sim,sizeof(sim));
	port.dma_mode=true;
	port.rx_dma_active=true;
	check(msm_geni_uart_dma_init(&port)==0&&sim.allocs==1&&
		port.rx_dma_buf&&port.rx_dma_size==MSM_GENI_RX_DMA_SIZE,
		"allocate the streaming RX buffer once");
	port.rx_dma_size=32;
	memcpy(port.rx_dma_buf,"hello",5);
	mmio_write32(mmio+SE_DMA_RX_LEN_IN,5);
	mmio_write32(mmio+SE_DMA_RX_IRQ_STAT,RX_DMA_DONE|RX_EOT);
	flags=spinlock_lock_irqsave(&port.rx_lock);
	check(msm_geni_uart_dma_service_rx_locked(&port,NULL),
		"consume an RX DMA done/EOT event");
	spinlock_unlock_irqrestore(&port.rx_lock,flags);
	check(geni_uart_pop_string(&port,"hello")&&sim.syncs==2&&
		mmio_read32(mmio+SE_DMA_RX_LEN)==32,
		"deliver exact RX bytes, sync both directions and rearm DMA");
	mmio_write32(mmio+SE_DMA_RX_LEN_IN,0);
	mmio_write32(mmio+SE_DMA_RX_IRQ_STAT,RX_DMA_DONE);
	flags=spinlock_lock_irqsave(&port.rx_lock);
	check(msm_geni_uart_dma_service_rx_locked(&port,NULL)&&
		serial_ring_empty(&port.rx),"an empty DMA completion delivers no byte");
	spinlock_unlock_irqrestore(&port.rx_lock,flags);
	mmio_write32(mmio+SE_DMA_RX_IRQ_STAT,RX_DMA_PARITY_ERR|RX_DMA_BREAK);
	flags=spinlock_lock_irqsave(&port.rx_lock);
	check(msm_geni_uart_dma_service_rx_locked(&port,NULL)&&
		port.rx_parity_errors==1&&port.rx_breaks==1,
		"count DMA parity and break status");
	spinlock_unlock_irqrestore(&port.rx_lock,flags);
	mmio_write32(mmio+SE_DMA_RX_IRQ_STAT,RX_RESET_DONE);
	flags=spinlock_lock_irqsave(&port.rx_lock);
	check(msm_geni_uart_dma_service_rx_locked(&port,NULL)&&
		serial_ring_empty(&port.rx),"a reset completion does not deliver data");
	spinlock_unlock_irqrestore(&port.rx_lock,flags);
	mmio_write32(mmio+SE_DMA_RX_LEN_IN,3);
	memcpy(port.rx_dma_buf,"xyz",3);
	mmio_write32(mmio+SE_DMA_RX_IRQ_STAT,RX_RESET_DONE);
	msm_geni_uart_dma_stop_rx(&port,true);
	check(!port.rx_dma_active&&geni_uart_pop_string(&port,"xyz")&&
		mmio_read32(mmio+SE_DMA_RX_IRQ_CLR)==UINT32_MAX,
		"flush pending RX bytes before disabling DMA");
	msm_geni_uart_dma_stop_rx(&port,false);
	check(!port.rx_dma_active,"stopping an idle RX DMA is idempotent");
	sim.fail_map=true;
	memset(tx,0x41,sizeof(tx));
	r=msm_geni_uart_dma_tx(&port,tx,sizeof(tx),&completed);
	check(r==EIO&&completed==0&&sim.maps==1&&sim.unmaps==0,
		"do not transmit when the TX mapping fails");
	sim.fail_map=false;
	flags=spinlock_lock_irqsave(&port.rx_lock);
	r=msm_geni_uart_dma_tx(&port,tx,sizeof(tx),&completed);
	spinlock_unlock_irqrestore(&port.rx_lock,flags);
	check(r==EBUSY&&sim.maps==1&&sim.unmaps==0,
		"reject a DMA TX attempt in an atomic lock context");
	mmio_write32(mmio+SE_DMA_TX_IRQ_STAT,TX_DMA_DONE);
	r=msm_geni_uart_dma_tx(&port,tx,sizeof(tx),&completed);
	check(r==0&&completed==sizeof(tx)&&sim.maps==2&&sim.unmaps==1&&
		!port.tx_dma_active&&mmio_read32(mmio+SE_DMA_TX_LEN)==sizeof(tx),
		"complete a TX DMA transfer and unmap it");
	port.tx_dma_active=true;
	mmio_write32(mmio+SE_DMA_TX_IRQ_STAT,TX_EOT);
	check(msm_geni_uart_dma_service_tx_locked(&port,NULL)&&
		port.tx_dma_status==TX_EOT,"consume a TX DMA interrupt status");
	__atomic_store_n(&port.tx_dma_status,0,__ATOMIC_RELEASE);
	port.tx_dma_active=false;
	mmio_write32(mmio+SE_DMA_TX_IRQ_STAT,0);
	r=msm_geni_uart_dma_tx(&port,tx,sizeof(tx),&completed);
	check(r==ETIMEDOUT&&completed==0&&sim.unmaps==2&&!port.tx_dma_active,
		"reset and unmap a timed out TX DMA transfer");
	port.dma_mode=false;
	sim.maps=sim.unmaps=0;
	r=msm_geni_uart_dma_tx(&port,tx,sizeof(tx),&completed);
	check(r==ENOTSUP&&sim.maps==0&&sim.unmaps==0,
		"a FIFO-only debug port never starts TX DMA");
	check(msm_geni_uart_dma_init(&port)==0,"FIFO-only init allocates no buffer");
	port.dma_mode=true;
	port.rx_dma_active=false;
	msm_geni_uart_dma_release(&port);
	data=port.rx_dma_buf;
	check(!data&&sim.frees==1,"release frees the RX DMA buffer once");
	port.dma_mode=false;
	msm_geni_uart_dma_release(&port);
	check(sim.frees==1,"releasing a port without a buffer is harmless");
	{
		device write_dev={0};
		const driver*geni_driver=driver_find_by_compatible(
			"qcom,geni-uart",sizeof("qcom,geni-uart")-1,NULL);
		memzero(&sim,sizeof(sim));
		memzero(mmio,0x2000);
		memset(tx,0x42,sizeof(tx));
		port.dma_mode=true;
		port.resources_on=true;
		port.runtime_ready=true;
		port.runtime_setup=false;
		port.tx_dma_active=false;
		write_dev.driver=geni_driver;
		write_dev.status=DEVICE_STARTED;
		write_dev.data=&port;
		spinlock_init(&write_dev.lock);
		spinlock_init(&write_dev.tx_lock);
		mmio_write32(mmio+SE_DMA_TX_IRQ_STAT,TX_DMA_DONE);
		mmio_write32(mmio+SE_GENI_M_IRQ_STATUS,
			M_TX_FIFO_WATERMARK_EN|M_CMD_DONE_EN);
		r=(int)serial_call_write_flags(
			&write_dev,false,tx,sizeof(tx),0);
		check(geni_driver&&r==(int)sizeof(tx)&&sim.maps==1&&
			sim.unmaps==1&&sim.map_can_block,
			"ordinary GENI serial writes run SE DMA in task context");
	}
	free(mmio);
	log_info("=== Qualcomm GENI UART self test: %u passed, %u failed ===",passed,failed);
	#undef check
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(qcom_geni_uart,"qcom-geni-uart",
	"Qualcomm GENI UART FIFO/SE DMA",qcom_geni_uart_selftest,
	SELFTEST_DEFAULT);
