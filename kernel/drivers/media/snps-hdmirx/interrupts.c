/* SPDX-License-Identifier: GPL-2.0-or-later */
#include"snps-hdmirx.h"

static void hdmirx_mark_signal_change_irq(snps_hdmirx*rx){
	uintn_t flags;
	uintn_t state;
	flags=spinlock_lock_irqsave(&rx->dma_lock);
	hdmirx_update(rx,DMA_CONFIG6,HDMIRX_DMA_EN,0);
	hdmirx_update(rx,DMA_CONFIG4,HDMIRX_DMA_IRQ_MASK,0);
	state=spinlock_lock_irqsave(&rx->state_lock);
	rx->streaming=false;
	rx->signal_locked=false;
	rx->signal_dirty=true;
	rx->pending_valid=false;
	rx->completed_valid=false;
	rx->stream_owner=NULL;
	spinlock_unlock_irqrestore(&rx->state_lock,state);
	spinlock_unlock_irqrestore(&rx->dma_lock,flags);
	(void)wait_queue_wake_all(&rx->event_wait);
}

bool hdmirx_hdmi_irq(unsigned irq,void*argument){
	snps_hdmirx*rx=argument;
	uint32_t mu0,mu2,pkt2,scdc,avp0,avp1;
	bool handled=false,signal_change=false;
	(void)irq;
	if(unlikely(!rx))return false;
	mu0=hdmirx_read(rx,MAINUNIT_0_INT_STATUS)&
		hdmirx_read(rx,MAINUNIT_0_INT_MASK_N);
	mu2=hdmirx_read(rx,MAINUNIT_2_INT_STATUS)&
		hdmirx_read(rx,MAINUNIT_2_INT_MASK_N);
	pkt2=hdmirx_read(rx,PKT_2_INT_STATUS)&hdmirx_read(rx,PKT_2_INT_MASK_N);
	scdc=hdmirx_read(rx,SCDC_INT_STATUS)&hdmirx_read(rx,SCDC_INT_MASK_N);
	avp0=hdmirx_read(rx,AVPUNIT_0_INT_STATUS)&
		hdmirx_read(rx,AVPUNIT_0_INT_MASK_N);
	avp1=hdmirx_read(rx,AVPUNIT_1_INT_STATUS)&
		hdmirx_read(rx,AVPUNIT_1_INT_MASK_N);
	if(mu0&TIMER_BASE_LOCKED_IRQ){
		hdmirx_update(rx,MAINUNIT_0_INT_MASK_N,TIMER_BASE_LOCKED_IRQ,0);
		complete(&rx->timer_base_lock);
		handled=true;
	}
	if(mu0&(TMDSQPCLK_OFF_CHG|TMDSQPCLK_LOCKED_CHG)){
		signal_change=true;
		handled=true;
	}
	if(mu2&PHYCREG_CR_WRITE_DONE){
		hdmirx_update(rx,MAINUNIT_2_INT_MASK_N,PHYCREG_CR_WRITE_DONE,0);
		complete(&rx->cr_write_done);
		handled=true;
	}
	if(mu2&PHYCREG_CR_READ_DONE){
		hdmirx_update(rx,MAINUNIT_2_INT_MASK_N,PHYCREG_CR_READ_DONE,0);
		complete(&rx->cr_read_done);
		handled=true;
	}
	if(mu2&TMDSVALID_STABLE_CHG){
		signal_change=true;
		handled=true;
	}
	if(pkt2&PKTDEC_AVIIF_RCV_IRQ){
		hdmirx_update(rx,PKT_2_INT_MASK_N,PKTDEC_AVIIF_RCV_IRQ,0);
		complete(&rx->avi_packet);
		handled=true;
	}
	if(scdc&SCDCTMDSCCFG_CHG){
		hdmirx_tmds_ratio_config(rx);
		handled=true;
	}
	if(avp0&(CED_DYN_CNT_CH2_IRQ|CED_DYN_CNT_CH1_IRQ|CED_DYN_CNT_CH0_IRQ)){
		signal_change=true;
		handled=true;
	}
	if(avp1&DEFRAMER_VSYNC_THR_REACHED_IRQ){
		hdmirx_update(rx,AVPUNIT_1_INT_MASK_N,DEFRAMER_VSYNC_THR_REACHED_IRQ,0);
		handled=true;
	}
	if(signal_change)hdmirx_mark_signal_change_irq(rx);
	if(mu0)hdmirx_clear_interrupt(rx,MAINUNIT_0_INT_CLEAR,UINT32_MAX);
	if(mu2)hdmirx_clear_interrupt(rx,MAINUNIT_2_INT_CLEAR,UINT32_MAX);
	if(pkt2)hdmirx_clear_interrupt(rx,PKT_2_INT_CLEAR,UINT32_MAX);
	if(scdc)hdmirx_clear_interrupt(rx,SCDC_INT_CLEAR,UINT32_MAX);
	if(avp0)hdmirx_clear_interrupt(rx,AVPUNIT_0_INT_CLEAR,UINT32_MAX);
	if(avp1)hdmirx_clear_interrupt(rx,AVPUNIT_1_INT_CLEAR,UINT32_MAX);
	return handled;
}

bool hdmirx_dma_irq(unsigned irq,void*argument){
	snps_hdmirx*rx=argument;
	uint32_t status;
	unsigned next=0;
	uintn_t flags;
	uintn_t state;
	bool program=false,wake=false;
	(void)irq;
	if(unlikely(!rx))return false;
	flags=spinlock_lock_irqsave(&rx->dma_lock);
	status=hdmirx_read(rx,DMA_STATUS1);
	if(!status){
		spinlock_unlock_irqrestore(&rx->dma_lock,flags);
		return false;
	}
	if(status&HDMIRX_DMA_ERROR_MASK){
		hdmirx_update(rx,DMA_CONFIG6,HDMIRX_DMA_EN,0);
		hdmirx_update(rx,DMA_CONFIG4,HDMIRX_DMA_IRQ_MASK,0);
		state=spinlock_lock_irqsave(&rx->state_lock);
		rx->streaming=false;
		rx->signal_locked=false;
		rx->signal_dirty=true;
		rx->dma_error_latched=true;
		rx->dma_errors++;
		rx->pending_valid=false;
		rx->completed_valid=false;
		rx->stream_owner=NULL;
		spinlock_unlock_irqrestore(&rx->state_lock,state);
		wake=true;
	}else{
		state=spinlock_lock_irqsave(&rx->state_lock);
		if(rx->streaming&&(status&HDMIRX_DMA_IDLE_INT)&&rx->pending_valid&&(!rx->interlaced||!(rx->line_flag_count&1U))){
			rx->completed_buffer=rx->active_buffer;
			rx->active_buffer=rx->pending_buffer;
			rx->pending_valid=false;
			if(rx->line_flag_count>HDMIRX_FILTER_FRAMES){
				rx->completed_valid=true;
				rx->sequence++;
				rx->frame_timestamp_ms=timer_read_milliseconds();
				wake=true;
			}
		}
		if(rx->streaming&&(status&LINE_FLAG_INT_EN)){
			rx->line_flag_count++;
			if(!rx->interlaced||!(rx->line_flag_count&1U)){
				next=rx->active_buffer^1U;
				rx->pending_buffer=next;
				rx->pending_valid=true;
				program=true;
			}
		}
		spinlock_unlock_irqrestore(&rx->state_lock,state);
		if(program)hdmirx_program_buffer(rx,next);
	}
	hdmirx_write(rx,DMA_CONFIG5,UINT32_MAX);
	spinlock_unlock_irqrestore(&rx->dma_lock,flags);
	if(wake)(void)wait_queue_wake_all(&rx->event_wait);
	return true;
}

bool hdmirx_cec_irq(unsigned irq,void*argument){
	snps_hdmirx*rx=argument;
	struct hdmirx_cec_message message={0};
	uint32_t status,value=0;
	uintn_t state;
	bool tx_done=false,rx_done=false;
	(void)irq;
	if(unlikely(!rx))return false;
	status=hdmirx_read(rx,CEC_INT_STATUS);
	if(!status)return false;
	hdmirx_write(rx,CEC_INT_CLEAR,status);
	if(status&CECTX_LINE_ERR){
		rx->cec_tx_status=HDMIRX_CEC_TX_LINE_ERROR;
		tx_done=true;
	}else if(status&CECTX_NACK){
		rx->cec_tx_status=HDMIRX_CEC_TX_NACK;
		tx_done=true;
	}else if(status&CECTX_ARBLOST){
		rx->cec_tx_status=HDMIRX_CEC_TX_ARB_LOST;
		tx_done=true;
	}else if(status&CECTX_DONE){
		rx->cec_tx_status=HDMIRX_CEC_TX_OK;
		tx_done=true;
	}
	if(status&CECRX_EOM){
		value=hdmirx_read(rx,CEC_RX_COUNT_STATUS);
		if(!(value&0x80U)){
			message.len=MIN((value&0xfU)+1U,HDMIRX_CEC_MAX_MSG_SIZE);
			for(unsigned i=0;i<message.len;i++){
				if(!(i%4U))value=hdmirx_read(rx,CEC_RX_DATA3_0+(i/4U)*4U);
				message.msg[i]=(uint8_t)(value>>((i%4U)*8U));
			}
			state=spinlock_lock_irqsave(&rx->state_lock);
			if(rx->cec_used==HDMIRX_CEC_QUEUE_SIZE){
				rx->cec_tail=(rx->cec_tail+1U)%HDMIRX_CEC_QUEUE_SIZE;
				rx->cec_used--;
			}
			rx->cec_rx[rx->cec_head]=message;
			rx->cec_head=(rx->cec_head+1U)%HDMIRX_CEC_QUEUE_SIZE;
			rx->cec_used++;
			spinlock_unlock_irqrestore(&rx->state_lock,state);
			hdmirx_write(rx,CEC_LOCK_CONTROL,1);
			rx_done=true;
		}
	}
	if(tx_done)complete(&rx->cec_tx_done);
	if(rx_done)(void)wait_queue_wake_all(&rx->event_wait);
	return true;
}
