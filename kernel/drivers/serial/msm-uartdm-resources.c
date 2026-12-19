/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"msm-uartdm-private.h"
#include<errno.h>
#include<kernel/connections/pinctrl.h>
#include<kernel/task/task.h>

void uartdm_port_init(uartdm_port*port){
	if(!port)return;
	spinlock_init(&port->control_lock);
	spinlock_init(&port->rx_lock);
	spinlock_init(&port->tx_lock);
	mutex_init(&port->tx_write_lock,"msm-uartdm-write");
	mutex_init(&port->configuration_lock,"msm-uartdm-configuration");
	mutex_init(&port->dma_tx_lock,"msm-uartdm-dma-tx");
	port->rx_event=(wait_queue)wait_queue_initiator("msm-uartdm-rx");
	port->desc=&uartdm_v1_4;
	port->rx_fifo_depth=UARTDM_FIFO_BYTES;
	port->irq=IRQ_SPURIOUS;
	port->irq_type=IRQ_TYPE_NONE;
	port->dma_timeout_ms=UARTDM_DMA_TIMEOUT_MS;
	uartdm_dma_port_init(port);
}

static int uartdm_clock_error(int error){
	if(error==ENOENT||error==ENODEV||error==EINVAL)return EPROBE_DEFER;
	return error?:ENODATA;
}

static int uartdm_disable_clocks(uartdm_port*port){
	int first=0,r;
	/* A failed enable can still leave hardware active; the clock API tracks it. */
	if(port->core_clock){
		r=clk_disable_unprepare_checked(port->core_clock);
		if(!r)port->core_clock_on=false;
		else if(!first)first=r;
	}
	if(port->iface_clock){
		r=clk_disable_unprepare_checked(port->iface_clock);
		if(!r)port->iface_clock_on=false;
		else if(!first)first=r;
	}
	return first;
}

static void uartdm_put_clocks(uartdm_port*port){
	if(port->core_clock){
		clk_put(port->core_clock);
		port->core_clock=NULL;
	}
	if(port->iface_clock){
		clk_put(port->iface_clock);
		port->iface_clock=NULL;
	}
}

static int uartdm_resource_rollback(uartdm_port*port,bool pinctrl){
	int r=uartdm_disable_clocks(port);
	if(r){
		port->resources_on=false;
		if(port->dev)port->dev->remove_pending=true;
		return r;
	}
	if(pinctrl&&port->pinctrl_ready&&port->dev)
		(void)pinctrl_select_state(port->dev,"sleep");
	port->pinctrl_ready=false;
	uartdm_put_clocks(port);
	port->resources_on=false;
	return 0;
}

int uartdm_prepare_resources(uartdm_port*port){
	int r;
	if(!port||!port->dev)return EINVAL;
	if(port->resources_on)return 0;
	errno=0;
	port->core_clock=clk_get(port->dev,"core");
	if(!port->core_clock)return uartdm_clock_error(errno);
	errno=0;
	port->iface_clock=clk_get(port->dev,"iface");
	if(!port->iface_clock){
		r=uartdm_clock_error(errno);
		uartdm_put_clocks(port);
		return r;
	}
	if(!port->pinctrl_ready){
		if((r=pinctrl_apply_default(port->dev))!=0)goto fail;
		r=pinctrl_select_state(port->dev,"active");
		if(r&&r!=ENOENT)goto fail;
		port->pinctrl_ready=true;
	}
	port->core_rate=clk_get_rate(port->core_clock);
	if(port->early_configured){
		/* Firmware keeps the clocks running until the handoff completes. */
		port->resources_on=true;
		return 0;
	}
	if((r=clk_prepare_enable(port->iface_clock))!=0)goto fail;
	port->iface_clock_on=true;
	if((r=clk_prepare_enable(port->core_clock))!=0)goto fail;
	port->core_clock_on=true;
	port->resources_on=true;
	return 0;
	fail:
	{
		int cleanup=uartdm_resource_rollback(port,true);
		return cleanup?:r?:EIO;
	}
}

int uartdm_release_resources(uartdm_port*port){
	int r;
	if(!port)return EINVAL;
	__atomic_store_n(&port->started,false,__ATOMIC_RELEASE);
	if((r=uartdm_disable_clocks(port))!=0){
		port->resources_on=false;
		if(port->dev)port->dev->remove_pending=true;
		return r;
	}
	if(port->pinctrl_ready&&port->dev)
		(void)pinctrl_select_state(port->dev,"sleep");
	uartdm_put_clocks(port);
	port->pinctrl_ready=false;
	port->resources_on=false;
	return 0;
}
