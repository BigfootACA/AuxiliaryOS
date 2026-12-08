/* SPDX-License-Identifier: GPL-2.0-only */
#include"msm-geni-private.h"
#include<errno.h>
#include<kernel/mm/mmio.h>

#define GENI_UART_LOOPBACK 0x22cU
#define GENI_UART_TX_CFG 0x25cU
#define GENI_UART_WRITE_CONTROL (SERIAL_CONTROL_RTS|SERIAL_CONTROL_HARDWARE_FLOW|SERIAL_CONTROL_HARDWARE_LOOPBACK)

bool msm_geni_uart_state_ready(device *dev)
{
	geni_port *port = dev ? dev->data : NULL;

	if (!port || port->se.dev != dev || !port->se.base)
		return false;
	return port->early_configured ||
		__atomic_load_n(&port->runtime_ready, __ATOMIC_ACQUIRE);
}

int msm_geni_uart_get_configuration(device*dev,serial_configuration*configuration){
	geni_port*port=dev?dev->data:NULL;
	int r;
	if(!port||!configuration)return EINVAL;
	if (!msm_geni_uart_state_ready(dev))
		RET(ENODEV);
	if(port->early_configured)return ENOTSUP;
	if((r=mutex_lock(&port->configuration_lock)))return r;
	*configuration=(serial_configuration){
		.baud_rate=port->baud_rate,.data_bits=8,.parity=SERIAL_PARITY_NONE,
		.stop_bits=SERIAL_STOP_ONE,.receive_fifo_depth=port->rx_fifo_depth*4U,
		.control_mask=GENI_UART_WRITE_CONTROL|SERIAL_CONTROL_CTS|
			SERIAL_CONTROL_INPUT_EMPTY|SERIAL_CONTROL_OUTPUT_EMPTY,
	};
	mutex_unlock(&port->configuration_lock);
	return 0;
}

int msm_geni_uart_set_configuration(device*dev,const serial_configuration*requested,serial_configuration*actual){
	geni_port*port=dev?dev->data:NULL;
	int r;
	if(!port||!requested||!actual)return EINVAL;
	if((requested->data_bits&&requested->data_bits!=8)||
		(requested->parity!=SERIAL_PARITY_DEFAULT&&requested->parity!=SERIAL_PARITY_NONE)||
		(requested->stop_bits!=SERIAL_STOP_DEFAULT&&requested->stop_bits!=SERIAL_STOP_ONE)||
		(requested->receive_fifo_depth&&requested->receive_fifo_depth!=port->rx_fifo_depth*4U))return ENOTSUP;
	if(requested->baud_rate>8000000)return ERANGE;
	if((r=msm_geni_uart_set_baud(port,requested->baud_rate?:115200)))return r;
	return msm_geni_uart_get_configuration(dev,actual);
}

int msm_geni_uart_get_control(device*dev,uint32_t*control){
	geni_port*port=dev?dev->data:NULL;
	uint32_t value=0;
	if(!port||!port->se.base||!control)return EINVAL;
	if(port->early_configured)return ENOTSUP;
	uintn_t flags=spinlock_lock_irqsave(&port->rx_lock);
	if(port->changing||port->lent){spinlock_unlock_irqrestore(&port->rx_lock,flags);return EBUSY;}
	if(port->rts)value|=SERIAL_CONTROL_RTS;
	if(port->flow)value|=SERIAL_CONTROL_HARDWARE_FLOW;
	if(mmio_read32(port->se.base+GENI_UART_LOOPBACK)&3U)value|=SERIAL_CONTROL_HARDWARE_LOOPBACK;
	if(!(mmio_read32(port->se.base+SE_GENI_IOS)&BIT(1)))value|=SERIAL_CONTROL_CTS;
	if(!geni_buffer_count(&port->rx_buffer)&&serial_ring_empty(&port->rx)&&
		!(mmio_read32(port->se.base+SE_GENI_RX_FIFO_STATUS)&RX_FIFO_WC_MSK))value|=SERIAL_CONTROL_INPUT_EMPTY;
	if(!port->tx_active&&!geni_buffer_count(&port->tx_buffer)&&
		!(mmio_read32(port->se.base+SE_GENI_STATUS)&M_GENI_CMD_ACTIVE))value|=SERIAL_CONTROL_OUTPUT_EMPTY;
	spinlock_unlock_irqrestore(&port->rx_lock,flags);
	*control=value;
	return 0;
}

int msm_geni_uart_set_control(device*dev,uint32_t control){
	geni_port*port=dev?dev->data:NULL;
	int r;
	if(!port||!port->se.base||control&~GENI_UART_WRITE_CONTROL)return EINVAL;
	if(port->early_configured||dev->features.console)return ENOTSUP;
	if((r=mutex_lock(&port->configuration_lock)))return r;
	uintn_t flags=spinlock_lock_irqsave(&port->rx_lock);
	if(port->lent||port->changing)r=EBUSY;
	else if((control&SERIAL_CONTROL_HARDWARE_FLOW)&&port->rfr_open)r=ENOTSUP;
	else{
		port->flow=control&SERIAL_CONTROL_HARDWARE_FLOW;
		port->rts=control&SERIAL_CONTROL_RTS;
		uint32_t value=mmio_read32(port->se.base+GENI_UART_TX_CFG);
		mmio_write32(port->se.base+GENI_UART_TX_CFG,port->flow?value&~BIT(1):value|BIT(1));
		mmio_write32(port->se.base+GENI_UART_LOOPBACK,control&SERIAL_CONTROL_HARDWARE_LOOPBACK?3U:0);
		msm_geni_uart_update_rfr_locked(port);
	}
	spinlock_unlock_irqrestore(&port->rx_lock,flags);
	mutex_unlock(&port->configuration_lock);
	return r;
}
