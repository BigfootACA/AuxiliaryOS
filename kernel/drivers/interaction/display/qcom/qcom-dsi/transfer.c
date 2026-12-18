/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Qualcomm MSM DSI command transport, IRQ completion and host operations. */

#define TAG "qcom-dsi"
#include"qcom-dsi-host.h"
#include<errno.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/core/irq.h>
#include<kernel/core/log.h>
#include<kernel/interaction/display/display-frame.h>
#include<kernel/soc/dma.h>
#include<kernel/task/task.h>
#include<kernel/time/timer.h>

static int dsi_wait_idle(qcom_dsi*d,unsigned timeout_us){
	while(timeout_us){
		if(d->command_deadline_ns&&display_frame_now_ns()>=d->command_deadline_ns)
			return ETIMEDOUT;
		unsigned delay=MIN(timeout_us,5U);
		if(!(dsi_read(d,DSI_STATUS0)&DSI_STATUS_CMD_BUSY))return 0;
		usleep(delay);
		timeout_us-=delay;
	}
	return ETIMEDOUT;
}

static int dsi_wait_lanes_idle(qcom_dsi*d,unsigned timeout_us){
	uint32_t fifo_mask=DSI_FIFO_DLN0_LP_EMPTY;
	uint32_t stop_mask=0;
	for(unsigned lane=0;lane<d->lanes;lane++){
		fifo_mask|=DSI_FIFO_DLN_HS_EMPTY(lane);
		stop_mask|=DSI_LANE_STOP_STATE(lane);
	}
	while(timeout_us){
		if(d->command_deadline_ns&&display_frame_now_ns()>=d->command_deadline_ns)
			return ETIMEDOUT;
		uint32_t fifo=dsi_read(d,DSI_FIFO_STATUS);
		uint32_t lanes=dsi_read(d,DSI_LANE_STATUS);
		unsigned delay=MIN(timeout_us,DSI_TRANSFER_POLL_DELAY_US);
		if((fifo&fifo_mask)==fifo_mask&&(lanes&stop_mask)==stop_mask)return 0;
		usleep(delay);
		timeout_us-=delay;
	}
	return ETIMEDOUT;
}

static bool dsi_error_present(const qcom_dsi_error_snapshot*error){
	return error&&(
		error->ack||error->timeout||error->phy||(error->fifo&DSI_FIFO_FATAL_ERROR_MASK)||
		error->clock||error->status
	);
}

static bool dsi_nonfatal_fifo_event(const qcom_dsi_error_snapshot*error){
	return error&&error->fifo&&!error->ack&&!error->timeout&&!error->phy&&
		!(error->fifo&DSI_FIFO_FATAL_ERROR_MASK)&&!error->clock&&!error->status;
}

/*
 * As Linux dsi_fifo_status(): while video streams, the MDP and HS lane FIFO
 * flags belong to the video path. They are cleared and reported, but a
 * command's result follows its own DMA completion.
 */
static void dsi_command_view(qcom_dsi*d,const qcom_dsi_error_snapshot*error,qcom_dsi_error_snapshot*command){
	static unsigned phy_reports;
	*command=*error;
	/*
	 * As Linux dsi_err_worker(): DLN0 PHY errors (escape, sync, control, LP
	 * contention) are cleared and reported, never a command failure. The
	 * result follows the DMA completion and the ACK and timeout status.
	 */
	if(command->phy){
		if(phy_reports<8){
			phy_reports++;
			dev_warn(d->dev,"DLN0 PHY error %#x during a command",command->phy);
		}
		command->phy=0;
	}
	if(!d->streaming||!(error->fifo&DSI_FIFO_VIDEO_PATH_MASK))return;
	command->fifo&=~DSI_FIFO_VIDEO_PATH_MASK;
	__atomic_store_n(&d->video_fifo_status,error->fifo,__ATOMIC_RELAXED);
}

static void dsi_capture_errors(qcom_dsi*d,uint32_t intr,qcom_dsi_error_snapshot*error){
	*error=(qcom_dsi_error_snapshot){
		.intr=intr,
		.ack=dsi_read(d,DSI_ACK_ERR_STATUS)&DSI_ACK_ERROR_MASK,
		.timeout=dsi_read(d,DSI_TIMEOUT_STATUS)&DSI_TIMEOUT_ERROR_MASK,
		.phy=dsi_read(d,DSI_DLN0_PHY_ERR)&DSI_DLN0_PHY_ERROR_MASK,
		.fifo=dsi_read(d,DSI_FIFO_STATUS)&DSI_FIFO_ERROR_MASK,
		.clock=dsi_read(d,DSI_CLK_STATUS)&DSI_CLK_ERROR_MASK,
		.status=dsi_read(d,DSI_STATUS0)&DSI_STATUS_ERROR_MASK,
	};
}

#ifdef CONFIG_FULL_SELFTEST
/* The last error snapshot dsi_clear_errors() wrote back. */
qcom_dsi_error_snapshot dsi_test_cleared;
#endif

static void dsi_clear_errors(qcom_dsi*d,const qcom_dsi_error_snapshot*error){
#ifdef CONFIG_FULL_SELFTEST
	dsi_test_cleared=*error;
#endif
	if(error->ack){
		dsi_write(d,DSI_ACK_ERR_STATUS,error->ack);
		__atomic_thread_fence(__ATOMIC_SEQ_CST);
		dsi_write(d,DSI_ACK_ERR_STATUS,0);
	}
	if(error->timeout)dsi_write(d,DSI_TIMEOUT_STATUS,error->timeout);
	if(error->phy)dsi_write(d,DSI_DLN0_PHY_ERR,error->phy);
	if(error->fifo)dsi_write(d,DSI_FIFO_STATUS,error->fifo);
	if(error->clock)dsi_write(d,DSI_CLK_STATUS,error->clock);
	if(error->status)dsi_write(d,DSI_STATUS0,error->status);
	if(dsi_error_present(error))__atomic_thread_fence(__ATOMIC_SEQ_CST);
}

static void dsi_clear_pending_errors(qcom_dsi*d){
	qcom_dsi_error_snapshot error;
	uint32_t intr=dsi_read(d,DSI_INTR_CTRL);
	dsi_capture_errors(d,intr,&error);
	dsi_clear_errors(d,&error);
	if(intr&(DSI_IRQ_CMD_DMA_DONE|DSI_IRQ_VIDEO_DONE|DSI_IRQ_ERROR))dsi_write(d,DSI_INTR_CTRL,intr);
}

/*
 * At handoff the next owner enables and acknowledges only the bits it knows.
 * Mask every DSI interrupt, then clear what is latched, including the error
 * sources behind DSI_IRQ_ERROR, which an acknowledge alone leaves asserted.
 * As Linux dsi_error(): each error register goes back whole, not masked.
 * The next owner may enable DSI_IRQ_ERROR again yet ack only the summary
 * bit, while an idle link keeps its lanes' HS FIFO underflows latched:
 * those four sources are left masked; every other mask bit stays as is.
 */
void dsi_handoff_quiesce_irqs(qcom_dsi*d){
	qcom_dsi_error_snapshot error;
	uint32_t phy,clock,status;
	uint32_t before[4]={
		dsi_read(d,DSI_ERR_INT_MASK0),dsi_read(d,DSI_FIFO_STATUS),
		dsi_read(d,DSI_INTR_CTRL),dsi_read(d,DSI_STATUS0),
	};
	dsi_write(d,DSI_INTR_CTRL,before[2]&DSI_IRQ_STATUS_ALL);
	dsi_write(d,DSI_ERR_INT_MASK0,before[0]|DSI_ERR_MASK_HS_FIFO_UNDERFLOW);
	mem_barrier();
	phy=dsi_read(d,DSI_DLN0_PHY_ERR);
	clock=dsi_read(d,DSI_CLK_STATUS);
	status=dsi_read(d,DSI_STATUS0);
	error=(qcom_dsi_error_snapshot){
		.ack=dsi_read(d,DSI_ACK_ERR_STATUS),
		.timeout=dsi_read(d,DSI_TIMEOUT_STATUS),
		.phy=phy&DSI_DLN0_PHY_ERROR_MASK?phy:0,
		.fifo=dsi_read(d,DSI_FIFO_STATUS),
		.clock=clock&DSI_CLK_ERROR_MASK?clock:0,
		.status=status&DSI_STATUS_ERROR_MASK?status:0,
	};
	dsi_clear_errors(d,&error);
	status=dsi_read(d,DSI_INTR_CTRL)&DSI_IRQ_STATUS_ALL;
	if(status)dsi_write(d,DSI_INTR_CTRL,status);
	mem_barrier();
	dev_dbg(d->dev,"handoff IRQs: ERR_INT_MASK0 %#x->%#x FIFO %#x->%#x INTR_CTRL %#x->%#x STATUS0 %#x->%#x",
		before[0],dsi_read(d,DSI_ERR_INT_MASK0),before[1],dsi_read(d,DSI_FIFO_STATUS),
		before[2],dsi_read(d,DSI_INTR_CTRL),before[3],dsi_read(d,DSI_STATUS0));
}

static int dsi_check_command_errors(qcom_dsi*d){
	qcom_dsi_error_snapshot error,command;
	uint32_t intr=dsi_read(d,DSI_INTR_CTRL);
	uintn_t flags;
	dsi_capture_errors(d,intr,&error);
	dsi_command_view(d,&error,&command);
	if(!dsi_error_present(&command)){
		/* A nonfatal PHY or video FIFO error still has to be cleared. */
		if(dsi_error_present(&error)||error.fifo!=command.fifo){
			dsi_clear_errors(d,&error);
			if(intr&DSI_IRQ_ERROR)dsi_write(d,DSI_INTR_CTRL,intr);
		}
		return 0;
	}
	flags=spinlock_lock_irqsave(&d->irq_lock);
	d->transfer_error=error;
	spinlock_unlock_irqrestore(&d->irq_lock,flags);
	dsi_clear_errors(d,&error);
	if(intr&DSI_IRQ_ERROR)dsi_write(d,DSI_INTR_CTRL,intr);
	return EIO;
}

#ifdef CONFIG_FULL_SELFTEST
int dsi_test_check_command_errors(qcom_dsi*d){
	return dsi_check_command_errors(d);
}
#endif

static void dsi_enable_command_engine(qcom_dsi*d,uint32_t saved_ctrl){
	dsi_write(d,DSI_CTRL,saved_ctrl|DSI_CTRL_ENABLE|DSI_CTRL_COMMAND_MODE);
	mem_barrier();
}

static void dsi_restore_command_engine(qcom_dsi*d,uint32_t saved_ctrl){
	dsi_write(d,DSI_CTRL,saved_ctrl);
	mem_barrier();
}

static void dsi_reset_command_fifo(qcom_dsi*d){
	unsigned reset_reg=DSI_TPG_DMA_FIFO_RESET+(d->is_6g?0U:DSI_6G_REG_SHIFT);
	dsi_write(d,DSI_TEST_PATTERN_GEN_CTRL,0);
	dsi_write(d,reset_reg,1);
	usleep(1);
	dsi_write(d,reset_reg,0);
	mem_barrier();
}

int dsi_quiesce_commands(qcom_dsi *d)
{
	int r;
	uintn_t flags;

	if (!d || !d->base)
		return EINVAL;
	if (!d->dma_dirty && !__atomic_load_n(&d->transfer_active,__ATOMIC_ACQUIRE))
		return 0;
	dsi_write(d, DSI_CTRL, 0);
	mem_barrier();
	dsi_soft_reset(d);
	r = dsi_wait_idle(d, DSI_TRANSFER_IDLE_TIMEOUT_US);
	if (r)
		return r;
	dsi_reset_command_fifo(d);
	dsi_clear_pending_errors(d);
	flags=spinlock_lock_irqsave(&d->irq_lock);
	d->transfer_active=false;
	d->transfer_result=ECANCELED;
	spinlock_unlock_irqrestore(&d->irq_lock,flags);
	d->dma_dirty = false;
	return 0;
}

static int dsi_recover_command_failure(qcom_dsi *d)
{
	int r;

	d->dma_dirty = true;
	r = dsi_quiesce_commands(d);
	if (!r) {
		dsi_reprogram_controller(d);
		dsi_clear_pending_errors(d);
	}
	return r;
}

static void dsi_trace_command(qcom_dsi*d,unsigned sequence,const char*stage,const uint8_t*packet,int result){
	uint32_t word=0;
	if(sequence>8U)return;
	if(packet)memcpy(&word,packet,sizeof(word));
	dev_debug(
		d->dev,
		"command %u %s: packet %02x %02x %02x %02x word %#x result %d CTRL %#x STATUS0 %#x FIFO %#x IRQ %#x TIMEOUT %#x "
		"TRIG_CTRL %#x TRIG_DMA %#x LANE_STATUS %#x LANE_CTRL %#x",
		sequence,stage,packet?packet[0]:0,packet?packet[1]:0,packet?packet[2]:0,packet?packet[3]:0,word,result,
		dsi_read(d,DSI_CTRL),dsi_read(d,DSI_STATUS0),dsi_read(d,DSI_FIFO_STATUS),dsi_read(d,DSI_INTR_CTRL),dsi_read(d,DSI_TIMEOUT_STATUS),
		dsi_read(d,DSI_TRIG_CTRL),dsi_read(d,DSI_TRIG_DMA),dsi_read(d,DSI_LANE_STATUS),dsi_read(d,DSI_LANE_CTRL)
	);
}

bool dsi_irq_handler(unsigned irq,void*arg){
	qcom_dsi*d=arg;
	qcom_dsi_error_snapshot error={0};
	uint32_t status;
	uintn_t flags;
	bool failed=false;
	bool completed=false;
	bool wake=false;
	(void)irq;
	if(unlikely(!d))return false;
	status=dsi_read(d,DSI_INTR_CTRL);
	/* The MDSS child IRQ is a level-triggered cascade.  Linux treats every
	 * invocation for a live DSI host as handled, including stale or unknown
	 * status bits, so the parent does not mask a valid DSI line as spurious. */
	if(!(status&(DSI_IRQ_CMD_DMA_DONE|DSI_IRQ_VIDEO_DONE|DSI_IRQ_ERROR))){
		dsi_write(d,DSI_INTR_CTRL,status);
		return true;
	}
	if(status&DSI_IRQ_ERROR){
		qcom_dsi_error_snapshot command;
		dsi_capture_errors(d,status,&error);
		dsi_command_view(d,&error,&command);
		failed=dsi_error_present(&command);
		completed=dsi_nonfatal_fifo_event(&command);
		/*
		 * As Linux dsi_error(): a video-path FIFO error stays asserted
		 * while it persists, so mask the error line instead of taking
		 * it again at line rate. The next command re-arms it.
		 */
		if(!failed&&!completed&&error.fifo!=command.fifo)status&=~DSI_IRQ_MASK_ERROR;
	}
	if(status&DSI_IRQ_ERROR)dsi_clear_errors(d,&error);
	dsi_write(d,DSI_INTR_CTRL,status);
	flags=spinlock_lock_irqsave(&d->irq_lock);
	if(d->transfer_active&&((status&DSI_IRQ_CMD_DMA_DONE)||failed||completed)){
		if(failed)d->transfer_error=error;
		d->transfer_result=failed?EIO:0;
		d->transfer_active=false;
		wake=true;
	}
	spinlock_unlock_irqrestore(&d->irq_lock,flags);
	if(wake)complete(&d->transfer_done);
	return true;
}

static bool dsi_command_status(qcom_dsi*d,int*result){
	qcom_dsi_error_snapshot error={0};
	uint32_t status;
	uintn_t flags;
	bool failed=false;
	bool completed=false;
	if(unlikely(!result))return false;
	status=dsi_read(d,DSI_INTR_CTRL);
	if(!(status&(DSI_IRQ_CMD_DMA_DONE|DSI_IRQ_ERROR)))return false;
	if(status&DSI_IRQ_ERROR){
		qcom_dsi_error_snapshot command;
		dsi_capture_errors(d,status,&error);
		dsi_command_view(d,&error,&command);
		failed=dsi_error_present(&command);
		completed=dsi_nonfatal_fifo_event(&command);
	}
	if(status&DSI_IRQ_ERROR)dsi_clear_errors(d,&error);
	dsi_write(d,DSI_INTR_CTRL,status);
	if(!(status&DSI_IRQ_CMD_DMA_DONE)&&!failed&&!completed)return false;
	if(failed){
		flags=spinlock_lock_irqsave(&d->irq_lock);
		if(d->transfer_active)d->transfer_error=error;
		spinlock_unlock_irqrestore(&d->irq_lock,flags);
	}
	*result=failed?EIO:0;
	return true;
}

static int dsi_wait_command(qcom_dsi*d,bool*polled){
	uint64_t deadline;
	uintn_t flags;
	bool observed=false;
	int observed_result=0;
	int r=ETIMEDOUT;
	if(unlikely(!polled))return EINVAL;
	*polled=false;
	deadline=timer_read_milliseconds()+DSI_TRANSFER_TIMEOUT_MS;
	for(;;){
		if(d->command_deadline_ns&&display_frame_now_ns()>=d->command_deadline_ns){
			r=ETIMEDOUT;
			break;
		}
		if(dsi_command_status(d,&observed_result)){
			observed=true;
			*polled=true;
			r=observed_result;
			break;
		}
		flags=spinlock_lock_irqsave(&d->irq_lock);
		if(!d->transfer_active)r=d->transfer_result;
		spinlock_unlock_irqrestore(&d->irq_lock,flags);
		if(r!=ETIMEDOUT||timer_read_milliseconds()>=deadline)break;
		usleep(DSI_TRANSFER_POLL_DELAY_US);
		task_yield_if_safe();
	}
	if(r==ETIMEDOUT&&dsi_command_status(d,&observed_result)){
		observed=true;
		*polled=true;
		r=observed_result;
	}
	flags=spinlock_lock_irqsave(&d->irq_lock);
	if(!d->transfer_active)r=d->transfer_result;
	else if(observed)d->transfer_result=r;
	d->transfer_active=false;
	spinlock_unlock_irqrestore(&d->irq_lock,flags);
	return r;
}

static void dsi_report_command_failure(
	qcom_dsi*d,
	unsigned sequence,
	const char*stage,
	uint8_t channel,
	uint8_t type,
	size_t tx_len,
	bool read,
	bool low_power,
	int error
){
	dev_err(
		d->dev,
		"command %u %s failed: %s, type %#x channel %u length %zu read %u LPM %u",
		sequence,stage,strerror(error),type,channel,tx_len,read,low_power
	);
	dev_err(
		d->dev,
		"command %u state: STATUS0 %#x FIFO_STATUS %#x LANE_STATUS %#x INTR_CTRL %#x CLK_CTRL %#x CTRL %#x CMD_DMA_CTRL %#x",
		sequence,dsi_read(d,DSI_STATUS0),dsi_read(d,DSI_FIFO_STATUS),dsi_read(d,DSI_LANE_STATUS),dsi_read(d,DSI_INTR_CTRL),dsi_read(d,DSI_CLK_CTRL),
		dsi_read(d,DSI_CTRL),dsi_read(d,DSI_CMD_DMA_CTRL)
	);
	dev_err(
		d->dev,
		"command %u DMA: base %#x length %#x TRIG_CTRL %#x TRIG_DMA %#x error IRQ %#x ACK %#x TIMEOUT %#x PHY %#x",
		sequence,dsi_read(d,DSI_DMA_BASE),dsi_read(d,DSI_DMA_LEN),dsi_read(d,DSI_TRIG_CTRL),dsi_read(d,DSI_TRIG_DMA),d->transfer_error.intr,
		d->transfer_error.ack,d->transfer_error.timeout,d->transfer_error.phy
	);
	dev_err(
		d->dev,
		"command %u captured errors: FIFO %#x CLOCK %#x STATUS %#x",
		sequence,d->transfer_error.fifo,d->transfer_error.clock,d->transfer_error.status
	);
	dev_err(
		d->dev,
		"command %u raw errors: ACK %#x TIMEOUT %#x PHY %#x FIFO %#x CLOCK %#x STATUS %#x",
		sequence,dsi_read(d,DSI_ACK_ERR_STATUS),dsi_read(d,DSI_TIMEOUT_STATUS),dsi_read(d,DSI_DLN0_PHY_ERR),
		dsi_read(d,DSI_FIFO_STATUS),dsi_read(d,DSI_CLK_STATUS),dsi_read(d,DSI_STATUS0)
	);
}

static size_t dsi_readback(qcom_dsi*d,uint8_t*data,unsigned words){
	size_t at=0;
	if(unlikely(!data||!words))return 0;
	words=MIN(words,4U);
	for(int reg=(int)words-1;reg>=0;reg--){
		uint32_t value=dsi_read(d,DSI_RDBK_DATA((unsigned)reg));
		data[at++]=(uint8_t)(value>>24);
		data[at++]=(uint8_t)(value>>16);
		data[at++]=(uint8_t)(value>>8);
		data[at++]=(uint8_t)value;
	}
	return at;
}

static int dsi_parse_response(const uint8_t *raw, size_t count, void *rx, size_t rx_len)
{
	uint8_t *out = rx;

	if (unlikely(!raw || !count || !out || !rx_len))
		return -EINVAL;
	switch (raw[0]) {
	case MIPI_DSI_RX_ACK_ERROR:
		return -EIO;
	case MIPI_DSI_RX_SHORT_1:
	case MIPI_DSI_RX_DCS_SHORT_1:
		if (count < 2)
			return -EPROTO;
		out[0] = raw[1];
		return 1;
	case MIPI_DSI_RX_SHORT_2:
	case MIPI_DSI_RX_DCS_SHORT_2:
		if (rx_len < 2)
			return -EMSGSIZE;
		if (count < 3)
			return -EPROTO;
		out[0] = raw[1];
		out[1] = raw[2];
		return 2;
	case MIPI_DSI_RX_LONG_GENERIC:
	case MIPI_DSI_RX_LONG_DCS: {
		size_t length;
		size_t copy;
		if (count < 6)
			return -EPROTO;
		length = (size_t)raw[1] | ((size_t)raw[2] << 8);
		copy = MIN(length, rx_len);
		if (copy > count - 6U)
			return -ENOBUFS;
		memcpy(out, &raw[4], copy);
		return (int)copy;
	}
	default:
		return -EPROTO;
	}
}

int dsi_build_command_packet(uint8_t*packet,size_t capacity,uint8_t channel,uint8_t type,const void*tx,size_t tx_len,bool read,size_t*size){
	const uint8_t*payload=tx;
	bool long_packet;
	size_t packet_size;
	size_t dma_size;
	if(unlikely(!packet||!size||channel>3U||type>0x3fU||(!tx&&tx_len)))return EINVAL;
	long_packet=dsi_type_is_long(type,tx_len);
	if(long_packet&&tx_len>UINT16_MAX)return EMSGSIZE;
	packet_size=4U+(long_packet?tx_len:0U);
	dma_size=(packet_size+3U)&~3U;
	if(dma_size>capacity)return EMSGSIZE;
	memset(packet,0xff,dma_size);
	if(long_packet){
		packet[0]=(uint8_t)tx_len;
		packet[1]=(uint8_t)(tx_len>>8);
	}else{
		packet[0]=tx_len>0?payload[0]:0;
		packet[1]=tx_len>1?payload[1]:0;
	}
	packet[2]=(uint8_t)((channel<<6)|(type&0x3f));
	packet[3]=DSI_PACKET_LAST|(long_packet?DSI_PACKET_PAYLOAD:0)|(read?DSI_PACKET_READ:0);
	if(long_packet&&tx_len)memcpy(&packet[4],payload,tx_len);
	*size=dma_size;
	return 0;
}

struct dsi_packet {
	qcom_dsi *host;
	uint32_t saved_ctrl;
	uint32_t saved_dma;
	uint32_t saved_irq;
	unsigned int sequence;
	uint8_t channel;
	uint8_t type;
	size_t tx_len;
	bool read;
	bool low_power;
	bool prepared;
};

static void dsi_packet_restore(struct dsi_packet *packet)
{
	qcom_dsi *d = packet->host;
	uintn_t flags;

	if (!packet->prepared)
		return;
	flags = spinlock_lock_irqsave(&d->irq_lock);
	d->transfer_active = false;
	spinlock_unlock_irqrestore(&d->irq_lock, flags);
	if (!d->dma_dirty) {
		dsi_write(d, DSI_CMD_DMA_CTRL, packet->saved_dma);
		dsi_restore_command_engine(d, packet->saved_ctrl);
	}
	dsi_write(d, DSI_INTR_CTRL, packet->saved_irq);
	packet->prepared = false;
}

static int dsi_packet_prepare(struct dsi_packet *packet, qcom_dsi *d, uint8_t channel, uint8_t type,
			      const void *tx, size_t tx_len, bool read, bool low_power)
{
	size_t dma_size;
	uint32_t dma_ctrl;
	uintn_t flags;
	int r;

	*packet = (struct dsi_packet){
	    .host = d,
	    .channel = channel,
	    .type = type,
	    .tx_len = tx_len,
	    .read = read,
	    .low_power = low_power,
	};
	if (!d->powered || !d->tx_buffer || d->retiring || d->dma_dirty)
		return EBUSY;
	flags = spinlock_lock_irqsave(&d->irq_lock);
	if (d->transfer_active) {
		spinlock_unlock_irqrestore(&d->irq_lock, flags);
		return EBUSY;
	}
	spinlock_unlock_irqrestore(&d->irq_lock, flags);
	packet->sequence = ++d->transfer_sequence;
	r = dsi_wait_idle(d, DSI_TRANSFER_IDLE_TIMEOUT_US);
	if (!r && !d->streaming)
		r = dsi_wait_lanes_idle(d, DSI_TRANSFER_IDLE_TIMEOUT_US);
	if (r) {
		dsi_report_command_failure(d, packet->sequence, "prepare", channel, type, tx_len,
					   read, low_power, r);
		(void)dsi_recover_command_failure(d);
		return r;
	}
	/* A previous DMA must be retired before its coherent payload is touched. */
	r = dsi_build_command_packet(d->tx_buffer, DSI_TX_BUFFER_SIZE, channel, type, tx, tx_len,
				     read, &dma_size);
	if (r)
		return r;
	dma_sync_single_for_device(d->dma_dev ?: d->dev, d->tx_dma, dma_size, DMA_TO_DEVICE);
	if (read && d->is_6g && d->hw_version >= DSI_6G_VERSION_1_1) {
		dsi_write(d, DSI_RDBK_DATA_CTRL, DSI_RDBK_CLEAR);
		mem_barrier();
		dsi_write(d, DSI_RDBK_DATA_CTRL, 0);
	}
	dsi_clear_pending_errors(d);
	completion_reinit(&d->transfer_done);
	flags = spinlock_lock_irqsave(&d->irq_lock);
	d->transfer_active = true;
	d->transfer_result = 0;
	d->transfer_error = (qcom_dsi_error_snapshot) { 0 };
	spinlock_unlock_irqrestore(&d->irq_lock, flags);
	packet->saved_ctrl = dsi_read(d, DSI_CTRL);
	packet->saved_dma = dsi_read(d, DSI_CMD_DMA_CTRL);
	packet->saved_irq = dsi_read(d, DSI_INTR_CTRL) &
			    ~(DSI_IRQ_CMD_DMA_DONE | DSI_IRQ_VIDEO_DONE | DSI_IRQ_ERROR);
	packet->prepared = true;
	dsi_write(d, DSI_INTR_CTRL,
		  packet->saved_irq | DSI_IRQ_MASK_CMD_DMA_DONE | DSI_IRQ_MASK_ERROR);
	dsi_enable_command_engine(d, packet->saved_ctrl);
	dma_ctrl = packet->saved_dma & ~(BIT(31) | BIT(30) | BIT(24) | BIT(29));
	dma_ctrl |= DSI_CMD_DMA_FROM_FRAMEBUFFER;
	if (low_power)
		dma_ctrl |= DSI_CMD_DMA_LOW_POWER;
	else
		dma_ctrl &= ~DSI_CMD_DMA_LOW_POWER;
	dsi_write(d, DSI_CMD_DMA_CTRL, dma_ctrl);
	if (d->is_6g && d->hw_version >= DSI_6G_VERSION_2_8) {
		/*
		 * As the vendor dsi_ctrl_hw_cmn_kickoff_command(): v2.8+
		 * fetches with both FIFO watermarks off and VBIF priority 7
		 * (shipped SM8750 driver reads back 0x110000 and 7).
		 */
		dsi_write(d, DSI_DMA_FIFO_CTRL, dsi_read(d, DSI_DMA_FIFO_CTRL) | DSI_DMA_FIFO_NO_WATERMARKS);
		dsi_write(d, DSI_VBIF_CTRL, dsi_read(d, DSI_VBIF_CTRL) | DSI_VBIF_CTRL_PRIORITY);
	} else {
		dsi_write(d, DSI_DMA_FIFO_CTRL, DSI_DMA_FIFO_READ_WATERMARK_15_16);
	}
	dsi_write(d, DSI_TEST_PATTERN_GEN_CTRL, 0);
	dsi_write(d, DSI_DMA_BASE, (uint32_t)d->tx_dma);
	dsi_write(d, DSI_DMA_LEN, (uint32_t)dma_size);
	return 0;
}

static void dsi_packet_trigger(struct dsi_packet *packet)
{
	qcom_dsi *d = packet->host;

	d->dma_dirty = true;
	dsi_write(d, DSI_TRIG_DMA, 1);
}

static int dsi_packet_finish(struct dsi_packet *packet)
{
	qcom_dsi *d = packet->host;
	bool polled;
	int r;

	r = dsi_wait_command(d, &polled);
	if (!r)
		r = dsi_check_command_errors(d);
	if (polled && !d->transfer_poll_reported) {
		dev_dbg(d->dev, "command DMA completion uses hardware-status polling fallback");
		d->transfer_poll_reported = true;
	}
	if (!d->video_fifo_reported && __atomic_load_n(&d->video_fifo_status, __ATOMIC_RELAXED)) {
		dev_warn(d->dev, "video FIFO errors while streaming: FIFO_STATUS %#x",
			 __atomic_load_n(&d->video_fifo_status, __ATOMIC_RELAXED));
		d->video_fifo_reported = true;
	}
	if (!r) {
		r = dsi_wait_idle(d, DSI_TRANSFER_IDLE_TIMEOUT_US);
		if (!r && !d->streaming)
			r = dsi_wait_lanes_idle(d, DSI_TRANSFER_IDLE_TIMEOUT_US);
	}
	if (r) {
		dsi_report_command_failure(d, packet->sequence, "completion", packet->channel,
					   packet->type, packet->tx_len, packet->read,
					   packet->low_power, r);
		(void)dsi_recover_command_failure(d);
	} else {
		d->dma_dirty = false;
		dsi_reset_command_fifo(d);
	}
	dsi_packet_restore(packet);
	return r;
}

static int dsi_submit_packet(qcom_dsi *d, uint8_t channel, uint8_t type, const void *tx,
			     size_t tx_len, bool read, bool low_power)
{
	struct dsi_packet packet;
	int r = dsi_packet_prepare(&packet, d, channel, type, tx, tx_len, read, low_power);

	if (r)
		return r;
	dsi_trace_command(d, packet.sequence, "pre-trigger", d->tx_buffer, 0);
	mem_barrier();
	dsi_packet_trigger(&packet);
	mem_barrier();
	return dsi_packet_finish(&packet);
}

static int dsi_submit_pair(qcom_dsi *first, qcom_dsi *trigger, uint8_t channel, uint8_t type,
			   const void *tx, size_t tx_len, bool low_power)
{
	struct dsi_packet packets[2];
	int r, other;

	r = dsi_packet_prepare(&packets[0], first, channel, type, tx, tx_len, false, low_power);
	if (r)
		return r;
	r = dsi_packet_prepare(&packets[1], trigger, channel, type, tx, tx_len, false, low_power);
	if (r) {
		dsi_packet_restore(&packets[0]);
		return r;
	}
	/*
	 * As the vendor dsi_display_broadcast_cmd() programs it (read back from
	 * the shipped driver: DSI0 0xd4000000, DSI1 0x94000000), the first
	 * controller fetches the command and broadcasts it to both links. The
	 * second link never fetches on its own: triggering it alone stalls.
	 */
	dsi_write(trigger, DSI_CMD_DMA_CTRL, dsi_read(trigger, DSI_CMD_DMA_CTRL) | DSI_CMD_DMA_BROADCAST);
	dsi_write(first, DSI_CMD_DMA_CTRL,
		  dsi_read(first, DSI_CMD_DMA_CTRL) | DSI_CMD_DMA_BROADCAST | DSI_CMD_DMA_BROADCAST_MASTER);
	dsi_trace_command(first, packets[0].sequence, "pre-trigger", first->tx_buffer, 0);
	/* As dsi_display_broadcast_cmd(): the listening link is triggered before the master. */
	mem_barrier();
	dsi_packet_trigger(&packets[1]);
	dsi_packet_trigger(&packets[0]);
	mem_barrier();
	r = dsi_packet_finish(&packets[0]);
	other = dsi_packet_finish(&packets[1]);
	return r ? r : other;
}

static int dsi_set_maximum_return(qcom_dsi*d,uint8_t channel,size_t length,bool low_power){
	uint8_t maximum[2]={(uint8_t)length,(uint8_t)(length>>8)};
	return dsi_submit_packet(d,channel,MIPI_DSI_SET_MAX_RETURN,maximum,sizeof(maximum),false,low_power);
}

static int dsi_read_message(qcom_dsi *d, uint8_t channel, uint8_t type, const void *tx,
			    size_t tx_len, void *rx, size_t rx_len, bool low_power)
{
	uint8_t raw[16];
	uint8_t *response;
	size_t response_size;
	size_t remaining;
	size_t packet_size;
	size_t data_bytes;
	size_t offset = 0;
	int r;

	if (unlikely(!rx || !rx_len || rx_len > DSI_MAX_RX_SIZE))
		return -EINVAL;
	if (rx_len <= 2U) {
		r = dsi_set_maximum_return(d, channel, rx_len, low_power);
		if (r)
			return -r;
		r = dsi_submit_packet(d, channel, type, tx, tx_len, true, low_power);
		if (r)
			return -r;
		if (dsi_readback(d, raw, 1) != 4U)
			return -EIO;
		return dsi_parse_response(raw, 4U, rx, rx_len);
	}
	if (rx_len > SIZE_MAX - 6U)
		return -EOVERFLOW;
	response_size = rx_len + 6U;
	response = malloc(response_size);
	if (!response)
		return -ENOMEM;
	remaining = rx_len;
	packet_size = MIN(rx_len, 10U);
	data_bytes = 10U;
	for (;;) {
		size_t read_count;
		size_t shifted;
		size_t repeated;
		size_t copy;
		r = dsi_set_maximum_return(d, channel, packet_size, low_power);
		if (r) {
			r = -r;
			goto out;
		}
		r = dsi_submit_packet(d, channel, type, tx, tx_len, true, low_power);
		if (r) {
			r = -r;
			goto out;
		}
		if (dsi_readback(d, raw, 4) != sizeof(raw)) {
			r = -EIO;
			goto out;
		}
		read_count = packet_size + 6U;
		shifted = read_count > sizeof(raw) ? read_count - sizeof(raw) : 0;
		repeated = !offset && packet_size < 10U ? 10U - packet_size
							: (offset > shifted ? offset - shifted : 0);
		if (unlikely(repeated > sizeof(raw))) {
			r = -EPROTO;
			goto out;
		}
		copy = MIN(sizeof(raw) - repeated, response_size - offset);
		memcpy(response + offset, raw + repeated, copy);
		if (remaining <= data_bytes)
			break;
		remaining -= data_bytes;
		if (unlikely(copy < 2U)) {
			r = -EPROTO;
			goto out;
		}
		offset += copy - 2U;
		data_bytes = 14U;
		packet_size += MIN(remaining, data_bytes);
	}
	r = dsi_parse_response(response, response_size, rx, rx_len);
out:
	free(response);
	return r;
}

static int qcom_dsi_host_attach_locked(display_mipi_dsi_host *host, unsigned int lanes,
				       uint32_t format, uint32_t mode_flags)
{
	qcom_dsi *d = host ? host->private : NULL;
	int r;

	if (unlikely(!d || !lanes || lanes > d->max_data_lanes || !dsi_format_bpp(format)))
		return EINVAL;
	if (format == MIPI_DSI_FMT_RGB101010 && (!d->is_6g || d->hw_version < DSI_6G_VERSION_2_1))
		return EINVAL;
	if (d->attached) {
		if (d->lanes == lanes && d->format == format && d->mode_flags == mode_flags)
			return 0;
		return EBUSY;
	}
	if (d->powered && (d->lanes != lanes || d->format != format || d->mode_flags != mode_flags))
		return EBUSY;
	if (d->dpu_bound) {
		r = qcom_dpu_configure_output_mode(d->dpu, d->dev, &d->encoder,
					    !!(mode_flags & MIPI_DSI_MODE_VIDEO));
		if (r)
			return r;
	}
	d->lanes = lanes;
	d->format = format;
	d->mode_flags = mode_flags;
	d->attached = true;
	dsi_output_kick(d);
	return 0;
}

static int qcom_dsi_host_configure_dsc_locked(display_mipi_dsi_host *host,
					      const display_dsc_config *config)
{
	qcom_dsi *d = host ? host->private : NULL;
	bool valid_component_bits;
	bool valid_slice_count;
	uint32_t interfaces;
	int r;
	if (unlikely(!d || !config))
		return EINVAL;
	valid_component_bits = config->bits_per_component == 8U ||
			       config->bits_per_component == 10U ||
			       config->bits_per_component == 12U;
	valid_slice_count =
	    config->slice_count == 1U || config->slice_count == 2U || config->slice_count == 4U;
	if (!config->slice_chunk_size || config->dsc_version_major != 1U ||
	    config->dsc_version_minor > 2U || !valid_component_bits || !config->bits_per_pixel ||
	    !valid_slice_count || !config->slice_width || !config->slice_height ||
	    !config->pic_width || !config->pic_height)
		return EINVAL;
	interfaces = d->bonded ? 2U : 1U;
	if ((uint32_t)config->slice_width * config->slice_count * interfaces != config->pic_width)
		return EINVAL;
	if (d->powered && d->dsc != config)
		return EBUSY;
	if (d->dsc && memcmp(d->dsc, config, sizeof(*config)))
		return EBUSY;
	if (d->dpu_bound) {
		r = qcom_dpu_configure_output_dsc(d->dpu, d->dev, &d->encoder, config,
						  !!(d->mode_flags & MIPI_DSI_MODE_VIDEO));
		if (r)
			return r;
	}
	d->dsc = config;
	return 0;
}

static void qcom_dsi_host_detach_locked(display_mipi_dsi_host *host)
{
	qcom_dsi *d = host ? host->private : NULL;

	if (!d)
		return;
	if (d->dpu_bound && d->dsc) {
		int r = qcom_dpu_configure_output_dsc(d->dpu, d->dev, &d->encoder, NULL, false);

		if (r)
			dev_warn(d->dev, "cannot release DPU DSC state: %s", strerror(r));
	}
	d->attached = false;
	d->dsc = NULL;
}

static int qcom_dsi_host_attach(display_mipi_dsi_host *host, unsigned int lanes, uint32_t format,
				uint32_t mode_flags)
{
	qcom_dsi *d = host ? host->private : NULL;
	int r = dsi_link_lock();

	if (r)
		return r;
	r = d && d->retiring ? ENODEV
			     : qcom_dsi_host_attach_locked(host, lanes, format, mode_flags);
	dsi_link_unlock();
	return r;
}

static int qcom_dsi_host_configure_dsc(display_mipi_dsi_host *host,
				       const display_dsc_config *config)
{
	qcom_dsi *d = host ? host->private : NULL;
	int r = dsi_link_lock();

	if (r)
		return r;
	r = d && d->retiring ? ENODEV : qcom_dsi_host_configure_dsc_locked(host, config);
	dsi_link_unlock();
	return r;
}

static void qcom_dsi_host_detach(display_mipi_dsi_host *host)
{
	if (dsi_link_lock())
		return;
	qcom_dsi_host_detach_locked(host);
	dsi_link_unlock();
}

static int qcom_dsi_host_transfer_common(display_mipi_dsi_host *host, uint8_t channel, uint8_t type,
					 const void *tx, size_t tx_len, void *rx, size_t rx_len,
					 uint32_t flags)
{
	qcom_dsi *d = host ? host->private : NULL;
	qcom_dsi *peer = NULL;
	bool low_power = flags & MIPI_DSI_MSG_USE_LPM;
	int r;

	if (!d || channel > 3 || type > 0x3f || (!tx && tx_len) || (!rx && rx_len) ||
	    tx_len > DSI_TX_BUFFER_SIZE - 4U || rx_len > DSI_MAX_RX_SIZE)
		return -EINVAL;
	r = dsi_link_lock();
	if (r)
		return -r;
	if (!d->powered || d->retiring || d->dma_dirty) {
		r = !d->powered ? -EINVAL : (d->retiring ? -ENODEV : -EBUSY);
		goto out;
	}
	if (!rx_len && d->sync_dual) {
		r = dsi_resolve_bond(d, &peer);
		if (r) {
			r = -r;
			goto out;
		}
		if (!peer || !peer->powered || peer->retiring || peer->dma_dirty ||
		    !d->dev || !peer->dev || !d->dev->res || !peer->dev->res ||
		    peer->dev->res->real == d->dev->res->real) {
			r = -EBUSY;
			goto out;
		}
		/* Native panels call both hosts; downstream panels only call one. */
		if (!d->downstream && d->dev->res->real < peer->dev->res->real) {
			r = (int)tx_len;
			goto out;
		}
		if (d->dev->res->real < peer->dev->res->real)
			r = dsi_submit_pair(d, peer, channel, type, tx, tx_len, low_power);
		else
			r = dsi_submit_pair(peer, d, channel, type, tx, tx_len, low_power);
		r = r ? -r : (int)tx_len;
	} else if (rx_len) {
		r = dsi_read_message(d, channel, type, tx, tx_len, rx, rx_len, low_power);
	} else {
		r = dsi_submit_packet(d, channel, type, tx, tx_len, false, low_power);
		r = r ? -r : (int)tx_len;
	}
out:
	dsi_link_unlock();
	return r;
}

static int qcom_dsi_host_transfer(
	display_mipi_dsi_host*host,
	uint8_t channel,
	uint8_t type,
	const void*tx,
	size_t tx_len,
	void*rx,
	size_t rx_len
){
	qcom_dsi*d=host?host->private:NULL;
	uint32_t flags=d&&(d->mode_flags&MIPI_DSI_MODE_LPM)?MIPI_DSI_MSG_USE_LPM:0;
	return qcom_dsi_host_transfer_common(host,channel,type,tx,tx_len,rx,rx_len,flags);
}

static int qcom_dsi_host_transfer_flags(display_mipi_dsi_host *host, uint8_t channel, uint8_t type,
					const void *tx, size_t tx_len, void *rx, size_t rx_len,
					uint32_t flags)
{
	if (unlikely(flags & ~MIPI_DSI_MSG_USE_LPM))
		return -EINVAL;
	return qcom_dsi_host_transfer_common(host, channel, type, tx, tx_len, rx, rx_len, flags);
}

const display_mipi_dsi_host_ops qcom_dsi_host_ops={
	.attach=qcom_dsi_host_attach,
	.detach=qcom_dsi_host_detach,
	.transfer=qcom_dsi_host_transfer,
	.transfer_flags=qcom_dsi_host_transfer_flags,
	.configure_dsc=qcom_dsi_host_configure_dsc,
};
