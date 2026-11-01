/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "qcom-dp"
#include"qcom-dp.h"

static void qcom_dp_aux_clear_phy_irqs(qcom_dp*dp){
	(void)qcom_dp_aux_read(dp,REG_DP_PHY_AUX_INTERRUPT_STATUS);
	qcom_dp_aux_write(dp,REG_DP_PHY_AUX_INTERRUPT_CLEAR,0x1fU);
	qcom_dp_aux_write(dp,REG_DP_PHY_AUX_INTERRUPT_CLEAR,0x9fU);
	qcom_dp_aux_write(dp,REG_DP_PHY_AUX_INTERRUPT_CLEAR,0);
}

void qcom_dp_aux_reset(qcom_dp*dp){
	uint32_t value=qcom_dp_aux_read(dp,REG_DP_AUX_CTRL);
	qcom_dp_aux_write(dp,REG_DP_AUX_CTRL,value|DP_AUX_CTRL_RESET);
	usleep(1000);
	qcom_dp_aux_write(dp,REG_DP_AUX_CTRL,value&~DP_AUX_CTRL_RESET);
}

void qcom_dp_aux_set_enabled(qcom_dp*dp,bool enable){
	uint32_t value=qcom_dp_aux_read(dp,REG_DP_AUX_CTRL);
	if(enable){
		qcom_dp_aux_write(dp,REG_DP_TIMEOUT_COUNT,0xffffU);
		qcom_dp_aux_write(dp,REG_DP_AUX_LIMITS,0xffffU);
		value|=DP_AUX_CTRL_ENABLE;
	}else value&=~DP_AUX_CTRL_ENABLE;
	qcom_dp_aux_write(dp,REG_DP_AUX_CTRL,value);
	dp->aux_enabled=enable;
}

static int qcom_dp_aux_status_error(uint32_t status,bool native){
	if(status&DP_INTR_AUX_ERROR)return EIO;
	if(status&DP_INTR_WRONG_ADDR)return EFAULT;
	if(status&DP_INTR_TIMEOUT)return ETIMEDOUT;
	if(status&DP_INTR_WRONG_DATA_CNT)return EPROTO;
	if(status&DP_INTR_PLL_UNLOCKED)return EIO;
	if(status&DP_INTR_NACK_DEFER)return EAGAIN;
	if(!native&&(status&DP_INTR_I2C_NACK))return ENXIO;
	if(!native&&(status&DP_INTR_I2C_DEFER))return status&DP_INTR_AUX_XFER_DONE?ENXIO:EAGAIN;
	return status&DP_INTR_AUX_XFER_DONE?0:EIO;
}

static int qcom_dp_aux_wait(qcom_dp*dp,uint32_t*status){
	for(unsigned timeout=25000;timeout;timeout--){
		uint32_t value=__atomic_load_n(&dp->aux_status,__ATOMIC_ACQUIRE);
		/* Once enabled, the IRQ handler owns acknowledgment of AUX events. */
		if(!value&&!dp->irq_enabled){
			value=qcom_dp_ahb_read(dp,REG_DP_INTR_STATUS)&DP_AUX_IRQS;
			if(value){
				qcom_dp_ack_ahb(dp,REG_DP_INTR_STATUS,DP_AUX_IRQS,value);
				__atomic_store_n(&dp->aux_status,value,__ATOMIC_RELEASE);
			}
		}
		if(value){
			*status=value;
			return 0;
		}
		usleep(10);
	}
	return ETIMEDOUT;
}

static int qcom_dp_aux_transfer(display_dp_aux*aux,uint8_t request,uint32_t address,void*buffer,size_t size){
	qcom_dp*dp=aux?aux->private:NULL;
	uint8_t*bytes=buffer;
	uint8_t header[4];
	uint32_t control;
	uint32_t status = 0;
	bool native=!!(request&DISPLAY_DP_AUX_NATIVE_WRITE);
	bool read=!!(request&DISPLAY_DP_AUX_I2C_READ);
	unsigned retries=0;
	int r;
	if(unlikely(!dp||!dp->aux_enabled||address>0xfffffU||size>16U||(!buffer&&size)))return -EINVAL;
	if(!size)return 0;
	if((r=mutex_lock(&dp->aux_lock))!=0)return -r;
retry:
	header[0]=(uint8_t)((address>>16)&0x0fU);
	header[1]=(uint8_t)(address>>8);
	header[2]=(uint8_t)address;
	header[3]=(uint8_t)(size-1U);
	control=DP_AUX_TRANS_GO;
	if(read)header[0]|=BIT(4);
	for(size_t i=0;i<4U+(read?0U:size);i++){
		uint8_t value=i<4U?header[i]:bytes[i-4U];
		uint32_t fifo=(uint32_t)value<<DP_AUX_DATA_OFFSET;
		if(!i)fifo|=DP_AUX_DATA_INDEX_WRITE;
		qcom_dp_aux_write(dp,REG_DP_AUX_DATA,fifo);
	}
	qcom_dp_aux_write(dp,REG_DP_AUX_TRANS_CTRL,0);
	qcom_dp_aux_clear_phy_irqs(dp);
	if(!native){
		control|=DP_AUX_TRANS_I2C|DP_AUX_TRANS_NO_SEND_ADDR;
		if(request&DP_AUX_I2C_MOT)control|=DP_AUX_TRANS_NO_SEND_STOP;
	}
	__atomic_store_n(&dp->aux_status,0,__ATOMIC_RELEASE);
	__atomic_store_n(&dp->aux_busy,true,__ATOMIC_RELEASE);
	qcom_dp_aux_write(dp,REG_DP_AUX_TRANS_CTRL,control);
	status = 0;
	r=qcom_dp_aux_wait(dp,&status);
	__atomic_store_n(&dp->aux_busy,false,__ATOMIC_RELEASE);
	qcom_dp_aux_write(dp,REG_DP_AUX_TRANS_CTRL,qcom_dp_aux_read(dp,REG_DP_AUX_TRANS_CTRL)&~DP_AUX_TRANS_GO);
	if(!r)r=qcom_dp_aux_status_error(status,native);
	if(r==EAGAIN&&!native&&retries++<7U){
		usleep(400);
		goto retry;
	}
	if(r){
		if (dp->diagnostics)
			dev_info(dp->dev, "DP AUX request %#x at %#x size %zu: %s, status %#x",
				 request, address, size, strerror(r), status);
		qcom_dp_aux_reset(dp);
		goto out;
	}
	if(read){
		qcom_dp_aux_write(dp,REG_DP_AUX_DATA,DP_AUX_DATA_INDEX_WRITE|DP_AUX_DATA_READ);
		(void)qcom_dp_aux_read(dp,REG_DP_AUX_DATA);
		for(size_t i=0;i<size;i++){
			uint32_t value=qcom_dp_aux_read(dp,REG_DP_AUX_DATA);
			bytes[i]=(uint8_t)(value>>DP_AUX_DATA_OFFSET);
			if(((value>>DP_AUX_DATA_INDEX_OFFSET)&0xffU)!=i){
				r=EPROTO;
				goto out;
			}
		}
	}
out:
	mutex_unlock(&dp->aux_lock);
	return r?-r:(int)size;
}

const display_dp_aux_ops qcom_dp_aux_ops={
	.transfer=qcom_dp_aux_transfer,
};
