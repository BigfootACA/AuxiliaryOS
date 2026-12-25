/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Linux compatible LIRC character-device core with raw and NEC receive. */

#define TAG "rc-core"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<stdio.h>
#include<sys/stat.h>
#include<linux/lirc.h>
#include<list.h>
#include<kernel/core/spinlock.h>
#include<kernel/core/initdata.h>
#include<kernel/core/log.h>
#include<kernel/task/task.h>
#include<kernel/task/restart.h>
#include<kernel/task/sync.h>
#include<kernel/task/workqueue.h>
#include<kernel/fs/filesystem.h>
#include<kernel/fs/devtmpfs.h>
#include<kernel/mm/vma.h>
#include<kernel/task/poll.h>
#include<kernel/time/timer.h>
#include"rc-core.h"

#define LIRC_CHAR_MAJOR 243U
#define RC_DEFAULT_CARRIER_HZ 38000U
#define RC_DEFAULT_DUTY_PERCENT 50U
#define RC_DEFAULT_TIMEOUT_US 125000U

static spinlock rc_index_lock=spinlock_initiator;
static unsigned rc_next_index;
static workqueue*rc_rx_wq;

static void rc_rx_work(work_struct*work);

const char*rc_protocol_name(uint32_t protocol){
	switch(protocol){
		case RC_PROTO_UNKNOWN:return "raw";
		case RC_PROTO_NEC:return "nec";
		default:return NULL;
	}
}

int rc_protocol_parse(const char*name,uint32_t*protocol){
	if(!name||!protocol)return EINVAL;
	if(!strcmp(name,"raw")||!strcmp(name,"none"))*protocol=RC_PROTO_UNKNOWN;
	else if(!strcmp(name,"nec"))*protocol=RC_PROTO_NEC;
	else return EINVAL;
	return 0;
}

static bool rc_protocol_supported(rc_dev*rc,uint32_t protocol){
	if(protocol==RC_PROTO_UNKNOWN)return true;
	if(protocol>63)return false;
	return !!(rc->protocols&RC_PROTOCOL_MASK(protocol));
}

static void rc_reader_wake(rc_reader*reader){
	(void)wait_queue_wake(&reader->wait);
}

static void rc_readers_push(rc_dev*rc,const rc_reader_event*event){
	rc_reader*reader;
	spinlock_lock(&rc->reader_lock);
	for(reader=rc->readers;reader;reader=reader->next){
		unsigned next;
		spinlock_lock(&reader->lock);
		if(reader->revoked){
			spinlock_unlock(&reader->lock);
			continue;
		}
		next=(reader->head+1U)%RC_READER_QUEUE_DEPTH;
		if(next==reader->tail)reader->dropped++;
		else{
			reader->queue[reader->head]=*event;
			reader->head=next;
		}
		spinlock_unlock(&reader->lock);
		rc_reader_wake(reader);
	}
	spinlock_unlock(&rc->reader_lock);
}

static void rc_readers_drain(rc_dev*rc){
	rc_reader*reader;
	spinlock_lock(&rc->reader_lock);
	for(reader=rc->readers;reader;reader=reader->next){
		spinlock_lock(&reader->lock);
		reader->tail=reader->head;
		spinlock_unlock(&reader->lock);
	}
	spinlock_unlock(&rc->reader_lock);
}

static void rc_readers_revoke(rc_dev*rc){
	rc_reader*reader;
	spinlock_lock(&rc->reader_lock);
	for(reader=rc->readers;reader;reader=reader->next){
		spinlock_lock(&reader->lock);
		reader->revoked=true;
		spinlock_unlock(&reader->lock);
		rc_reader_wake(reader);
	}
	spinlock_unlock(&rc->reader_lock);
}

static uint64_t rc_now_ns(void){
	uint64_t freq=timer_read_freq(),ticks=timer_read_tick();
	if(!freq)return timer_read_milliseconds()*UINT64_C(1000000);
	return ticks/freq*UINT64_C(1000000000)+
		(ticks%freq)*UINT64_C(1000000000)/freq;
}

static bool rc_near(uint32_t value,uint32_t expected,uint32_t tolerance){
	return value>=expected-tolerance&&value<=expected+tolerance;
}

static uint8_t rc_reverse_bits(uint8_t value){
	value=(uint8_t)((value&0xf0U)>>4|(value&0x0fU)<<4);
	value=(uint8_t)((value&0xccU)>>2|(value&0x33U)<<2);
	return (uint8_t)((value&0xaaU)>>1|(value&0x55U)<<1);
}

static int rc_nec_decode(const rc_edge*edges,unsigned count,uint64_t*scancode,
	uint16_t*flags,uint32_t*duration_us){
	uint32_t bits=0,total=0;
	unsigned at;
	uint8_t address,not_address,command,not_command;
	if(count<4)return EINVAL;
	if(!edges[0].pulse||!rc_near(edges[0].duration_us,9000,4500))
		return EINVAL;
	if(edges[1].pulse)return EINVAL;
	if(rc_near(edges[1].duration_us,2250,1125)){
		*scancode=0;
		*flags=LIRC_SCANCODE_FLAG_REPEAT;
		*duration_us=edges[0].duration_us+edges[1].duration_us;
		return 0;
	}
	if(!rc_near(edges[1].duration_us,4500,2250))return EINVAL;
	at=2;
	for(unsigned bit=0;bit<32;bit++,at+=2){
		if(at+1>=count||!edges[at].pulse||edges[at+1].pulse)return EINVAL;
		if(!rc_near(edges[at].duration_us,560,280))return EINVAL;
		bits<<=1;
		if(rc_near(edges[at+1].duration_us,1690,690))bits|=1;
		else if(!rc_near(edges[at+1].duration_us,560,280))return EINVAL;
	}
	for(unsigned i=0;i<count;i++)total+=edges[i].duration_us;
	address=rc_reverse_bits((uint8_t)(bits>>24));
	not_address=rc_reverse_bits((uint8_t)(bits>>16));
	command=rc_reverse_bits((uint8_t)(bits>>8));
	not_command=rc_reverse_bits((uint8_t)bits);
	if((uint8_t)(address^not_address)!=0xffU||
	   (uint8_t)(command^not_command)!=0xffU)return EINVAL;
	*scancode=(uint64_t)((uint32_t)address<<8|command);
	*flags=0;
	*duration_us=total;
	return 0;
}

static void rc_event_raw(rc_dev*rc,uint64_t ns,const rc_edge*edge){
	rc_reader_event event;
	event.scancode=false;
	event.raw=edge->pulse?LIRC_PULSE(edge->duration_us):
		LIRC_SPACE(edge->duration_us);
	rc_readers_push(rc,&event);
	rc_ipcbus_raw(rc,0,ns,edge->pulse,edge->duration_us);
}

static void rc_handle_edge(rc_dev*rc,const rc_edge*edge,uint64_t ns){
	uint32_t mode=__atomic_load_n(&rc->receive_mode,__ATOMIC_ACQUIRE);
	if(mode==LIRC_MODE_SCANCODE){
		if(rc->frame_length>=RC_MAX_FRAME_EDGES){
			rc->frame_length=0;
			rc->frame_active=false;
		}
		rc->frame[rc->frame_length++]=*edge;
		rc->frame_active=true;
		return;
	}
	rc_event_raw(rc,ns,edge);
}

static void rc_handle_timeout(rc_dev*rc,uint64_t ns){
	uint32_t mode=__atomic_load_n(&rc->receive_mode,__ATOMIC_ACQUIRE);
	if(mode==LIRC_MODE_SCANCODE){
		uint32_t protocol=__atomic_load_n(&rc->protocol,__ATOMIC_ACQUIRE);
		uint64_t scancode=0;
		uint16_t flags=0;
		uint32_t duration=0;
		int r=EINVAL;
		if(rc->frame_active&&rc->frame_length&&protocol==RC_PROTO_NEC)
			r=rc_nec_decode(rc->frame,rc->frame_length,&scancode,&flags,
				&duration);
		rc->frame_length=0;
		rc->frame_active=false;
		if(r)return;
		rc_reader_event event;
		event.scancode=true;
		event.scan=(struct lirc_scancode){
			.timestamp=ns,
			.flags=flags,
			.rc_proto=(uint16_t)protocol,
			.keycode=0,
			.scancode=scancode,
		};
		rc_readers_push(rc,&event);
		rc_ipcbus_scancode(rc,0,ns,flags,protocol,scancode,duration);
		return;
	}
	if(rc->frame_active){
		rc->frame_active=false;
		if(rc->timeout_reports){
			rc_reader_event event={.scancode=false,.raw=LIRC_TIMEOUT(0)};
			rc_readers_push(rc,&event);
		}
	}
}

static void rc_rx_work(work_struct*work){
	rc_dev*rc=container_of(work,rc_dev,rx_work);
	for(;;){
		rc_edge edge;
		uint64_t ns;
		spinlock_lock(&rc->rx_lock);
		if(rc->rx_tail==rc->rx_head||!rc->registered){
			rc->rx_pending=false;
			spinlock_unlock(&rc->rx_lock);
			break;
		}
		edge=rc->rx_queue[rc->rx_tail];
		rc->rx_tail=(rc->rx_tail+1U)%RC_RX_QUEUE_DEPTH;
		spinlock_unlock(&rc->rx_lock);
		ns=rc_now_ns();
		if(!edge.duration_us)rc_handle_timeout(rc,ns);
		else{
			rc_handle_edge(rc,&edge,ns);
			rc->frame_active=true;
		}
	}
}

static int rc_rx_queue(rc_dev*rc,const rc_edge*edge){
	bool schedule=false;
	if(unlikely(!rc||!edge))RET(EINVAL);
	if(!rc->can_receive)RET(EOPNOTSUPP);
	spinlock_lock(&rc->rx_lock);
	if(!rc->registered){
		spinlock_unlock(&rc->rx_lock);
		RET(ENODEV);
	}else{
		unsigned next=(rc->rx_head+1U)%RC_RX_QUEUE_DEPTH;
		if(next==rc->rx_tail)rc->rx_dropped++;
		else{
			rc->rx_queue[rc->rx_head]=*edge;
			rc->rx_head=next;
		}
		if(!rc->rx_pending){
			rc->rx_pending=true;
			schedule=true;
		}
	}
	spinlock_unlock(&rc->rx_lock);
	if(schedule)(void)queue_work(rc_rx_wq?rc_rx_wq:system_wq,&rc->rx_work);
	return 0;
}

int rc_rx_pulse(rc_dev*rc,uint32_t duration_us,bool pulse){
	rc_edge edge={.duration_us=duration_us,.pulse=pulse};
	if(unlikely(!duration_us||duration_us>LIRC_VALUE_MASK))RET(EINVAL);
	return rc_rx_queue(rc,&edge);
}

int rc_rx_timeout(rc_dev*rc){
	rc_edge edge={0};
	return rc_rx_queue(rc,&edge);
}

static int rc_validate_durations(const uint32_t*durations,size_t count){
	uint64_t total=0;
	if(!durations||!count||count>RC_MAX_DURATIONS||(count&1U))RET(EINVAL);
	for(size_t i=0;i<count;i++){
		if(!durations[i]||durations[i]>RC_MAX_DURATION_US)RET(EINVAL);
		total+=durations[i];
		if(total>UINT32_MAX)RET(EINVAL);
	}
	return 0;
}

int rc_transmit(rc_dev*rc,const uint32_t*durations,size_t count,
	const uint32_t*carrier_hz,const uint32_t*duty_percent){
	uint32_t carrier,duty,mask;
	int r;
	if(unlikely(!rc))RET(EINVAL);
	if((r=rc_validate_durations(durations,count)))return r;
	if((r=mutex_lock(&rc->lock))!=0)return r;
	if(!rc->registered||!rc->tx_ir)r=ENODEV;
	else if(rc->transmit_mode!=LIRC_MODE_PULSE)r=EOPNOTSUPP;
	else{
		carrier=carrier_hz?*carrier_hz:rc->carrier_hz;
		duty=duty_percent?*duty_percent:rc->duty_percent;
		mask=rc->transmitter_mask;
		if(!carrier)r=EINVAL;
		else if(carrier_hz&&!rc->set_tx_carrier)r=EOPNOTSUPP;
		else if(duty_percent&&(!duty||duty>=100))r=EINVAL;
		else if(duty_percent&&!rc->set_tx_duty_cycle)r=EOPNOTSUPP;
		else if(mask!=1U&&!rc->set_tx_mask)r=EOPNOTSUPP;
		if(!r&&carrier_hz&&carrier!=rc->carrier_hz)
			r=rc->set_tx_carrier(rc,carrier);
		if(!r&&duty_percent&&duty!=rc->duty_percent)
			r=rc->set_tx_duty_cycle(rc,duty);
		if(!r&&mask!=1U)r=rc->set_tx_mask(rc,mask);
		if(!r)r=rc->tx_ir(rc,durations,count);
		if(!r){
			rc->carrier_hz=carrier;
			rc->duty_percent=duty;
		}
	}
	mutex_unlock(&rc->lock);
	return r;
}

int rc_config_set(rc_dev*rc,uint32_t protocol,uint32_t carrier_hz,
	uint32_t duty_percent,uint32_t timeout_us,uint32_t receive_mode,
	uint32_t transmit_mode,uint32_t transmitter_mask){
	int r=0;
	if(unlikely(!rc))RET(EINVAL);
	if(!rc_protocol_supported(rc,protocol))RET(EOPNOTSUPP);
	if(!timeout_us)RET(EINVAL);
	if(!transmitter_mask)RET(EINVAL);
	if(receive_mode!=LIRC_MODE_MODE2&&receive_mode!=LIRC_MODE_SCANCODE)
		RET(EINVAL);
	if(transmit_mode!=LIRC_MODE_PULSE)RET(EINVAL);
	if(!rc->can_receive&&receive_mode!=LIRC_MODE_MODE2)RET(EOPNOTSUPP);
	if(receive_mode==LIRC_MODE_SCANCODE&&protocol==RC_PROTO_UNKNOWN)RET(EINVAL);
	if(!carrier_hz||carrier_hz>RC_MAX_DURATION_US)RET(EINVAL);
	if(!rc->set_tx_carrier&&carrier_hz!=rc->carrier_hz)RET(EOPNOTSUPP);
	if(!duty_percent||duty_percent>=100)RET(EINVAL);
	if(!rc->set_tx_duty_cycle&&duty_percent!=rc->duty_percent)
		RET(EOPNOTSUPP);
	if(transmitter_mask!=1U&&!rc->set_tx_mask)RET(EOPNOTSUPP);
	if((r=mutex_lock(&rc->lock))!=0)return r;
	if(!rc->registered)r=ENODEV;
	else{
		if(carrier_hz!=rc->carrier_hz)r=rc->set_tx_carrier(rc,carrier_hz);
		if(!r&&duty_percent!=rc->duty_percent)
			r=rc->set_tx_duty_cycle(rc,duty_percent);
		if(!r&&transmitter_mask!=1U)
			r=rc->set_tx_mask(rc,transmitter_mask);
		if(!r){
			__atomic_store_n(&rc->protocol,protocol,__ATOMIC_RELEASE);
			__atomic_store_n(&rc->receive_mode,receive_mode,
				__ATOMIC_RELEASE);
			rc->transmit_mode=transmit_mode;
			rc->carrier_hz=carrier_hz;
			rc->duty_percent=duty_percent;
			rc->timeout_us=timeout_us;
			rc->transmitter_mask=transmitter_mask;
		}
	}
	mutex_unlock(&rc->lock);
	if(!r)rc_readers_drain(rc);
	return r;
}

static int rc_fop_open(file*fo,void*data){
	rc_dev*rc=data;
	rc_reader*reader;
	if(unlikely(!fo||!rc))RET(EINVAL);
	if(unlikely(!(reader=zalloc(sizeof(*reader)))))RET(ENOMEM);
	reader->rc=rc;
	reader->wait=wait_queue_initiator("rc-reader");
	spinlock_init(&reader->lock);
	spinlock_lock(&rc->reader_lock);
	if(!rc->registered){
		spinlock_unlock(&rc->reader_lock);
		free(reader);
		RET(ENODEV);
	}
	rc->open_count++;
	reader->next=rc->readers;
	rc->readers=reader;
	spinlock_unlock(&rc->reader_lock);
	fo->private=reader;
	return 0;
}

static int rc_fop_close(file*fo){
	rc_reader*reader=fo?fo->private:NULL;
	rc_dev*rc;
	rc_reader**at;
	if(!reader)return 0;
	rc=reader->rc;
	spinlock_lock(&rc->reader_lock);
	for(at=&rc->readers;*at&&*at!=reader;at=&(*at)->next);
	if(*at==reader)*at=reader->next;
	if(rc->open_count)rc->open_count--;
	spinlock_unlock(&rc->reader_lock);
	fo->private=NULL;
	free(reader);
	return 0;
}

static int rc_fop_read(file*fo,void*buffer,size_t length,size_t*done,
	off_t*pos){
	rc_reader*reader=fo?fo->private:NULL;
	rc_reader_event events[16];
	size_t unit,limit,count=0;
	int r;
	(void)pos;
	if(unlikely(!reader||!done||(!buffer&&length)))RET(EINVAL);
	*done=0;
	if(!length)RET(EINVAL);
	unit=__atomic_load_n(&reader->rc->receive_mode,__ATOMIC_ACQUIRE)==
		LIRC_MODE_SCANCODE?sizeof(struct lirc_scancode):sizeof(uint32_t);
	if(length<unit)RET(EINVAL);
	limit=MIN(length/unit,ARRAYLEN(events));
	for(;;){
		spinlock_lock(&reader->lock);
		if(reader->revoked){
			spinlock_unlock(&reader->lock);
			RET(ENODEV);
		}
		if(reader->tail!=reader->head)break;
		if(has_bit(fo->flags,FILE_NONBLOCK)||!sched_is_enabled()){
			spinlock_unlock(&reader->lock);
			RET(EAGAIN);
		}
		r=wait_queue_wait_guarded(&reader->wait,&reader->lock);
		spinlock_unlock(&reader->lock);
		if(r==EINTR)syscall_restart_mark(SYSCALL_RESTART_SYS);
		if(r)return r;
	}
	while(count<limit&&reader->tail!=reader->head){
		events[count++]=reader->queue[reader->tail];
		reader->tail=(reader->tail+1U)%RC_READER_QUEUE_DEPTH;
	}
	spinlock_unlock(&reader->lock);
	if(unit==sizeof(struct lirc_scancode)){
		struct lirc_scancode*out=buffer;
		size_t n=0;
		for(size_t i=0;i<count;i++)
			if(events[i].scancode)out[n++]=events[i].scan;
		*done=n*sizeof(*out);
	}else{
		uint32_t*out=buffer;
		size_t n=0;
		for(size_t i=0;i<count;i++)
			if(!events[i].scancode)out[n++]=events[i].raw;
		*done=n*sizeof(*out);
	}
	return *done?0:EAGAIN;
}

static int rc_fop_write(file*fo,const void*buf,size_t len,size_t*done,
	off_t*pos){
	rc_reader*reader=fo?fo->private:NULL;
	rc_dev*rc=reader?reader->rc:NULL;
	int r;
	(void)pos;
	if(unlikely(!done||(!buf&&len)))RET(EINVAL);
	*done=0;
	if(unlikely(!rc))RET(EBADF);
	if(!len||len%sizeof(uint32_t))RET(EINVAL);
	r=rc_transmit(rc,buf,len/sizeof(uint32_t),NULL,NULL);
	if(r)return r;
	*done=len;
	return 0;
}

static int rc_copy_ioctl_u32(mm_struct*mm,uint64_t address,uint32_t*value,
	bool to_user){
	if(unlikely(!mm||!address||!value))return EINVAL;
	return to_user?mm_copy_to_user(mm,(uintn_t)address,value,sizeof(*value)):
		mm_copy_from_user(mm,value,(uintn_t)address,sizeof(*value))?EFAULT:0;
}

static uint32_t rc_features(rc_dev*rc){
	uint32_t features=0;
	if(rc->tx_ir)features|=LIRC_CAN_SEND_PULSE;
	if(rc->can_receive)features|=LIRC_CAN_REC_MODE2|LIRC_CAN_REC_SCANCODE|
		LIRC_CAN_GET_REC_RESOLUTION|LIRC_CAN_SET_REC_TIMEOUT;
	if(rc->set_tx_carrier)features|=LIRC_CAN_SET_SEND_CARRIER;
	if(rc->set_tx_duty_cycle)features|=LIRC_CAN_SET_SEND_DUTY_CYCLE;
	if(rc->set_tx_mask)features|=LIRC_CAN_SET_TRANSMITTER_MASK;
	return features;
}

static int rc_fop_ioctl(file*fo,uint64_t action,uint64_t value,mm_struct*mm,
	intn_t*result){
	rc_reader*reader=fo?fo->private:NULL;
	rc_dev*rc=reader?reader->rc:NULL;
	uint32_t argument=0;
	bool readback=false;
	int r;
	if(result)*result=0;
	if(unlikely(!rc))RET(EBADF);
	switch(action){
		case LIRC_SET_SEND_MODE:
		case LIRC_SET_REC_MODE:
		case LIRC_SET_SEND_CARRIER:
		case LIRC_SET_REC_CARRIER:
		case LIRC_SET_SEND_DUTY_CYCLE:
		case LIRC_SET_TRANSMITTER_MASK:
		case LIRC_SET_REC_TIMEOUT:
		case LIRC_SET_REC_TIMEOUT_REPORTS:
		case LIRC_SET_MEASURE_CARRIER_MODE:
		case LIRC_SET_WIDEBAND_RECEIVER:
			if((r=rc_copy_ioctl_u32(mm,value,&argument,false))!=0)return r;
			break;
		case LIRC_GET_FEATURES:
		case LIRC_GET_SEND_MODE:
		case LIRC_GET_REC_MODE:
		case LIRC_GET_REC_RESOLUTION:
		case LIRC_GET_MIN_TIMEOUT:
		case LIRC_GET_MAX_TIMEOUT:
		case LIRC_GET_LENGTH:
		case LIRC_GET_REC_TIMEOUT:
			readback=true;
			break;
		default:RET(ENOTTY);
	}
	if((r=mutex_lock(&rc->lock))!=0)return r;
	if(!rc->registered)r=ENODEV;
	else switch(action){
		case LIRC_GET_FEATURES:argument=rc_features(rc);r=0;break;
		case LIRC_GET_SEND_MODE:
			argument=rc->tx_ir?LIRC_MODE_PULSE:0;
			r=0;
			break;
		case LIRC_GET_REC_MODE:argument=rc->receive_mode;r=0;break;
		case LIRC_GET_REC_RESOLUTION:argument=1;r=0;break;
		case LIRC_GET_MIN_TIMEOUT:argument=1;r=0;break;
		case LIRC_GET_MAX_TIMEOUT:argument=UINT32_MAX;r=0;break;
		case LIRC_GET_REC_TIMEOUT:argument=rc->timeout_us;r=0;break;
		case LIRC_GET_LENGTH:argument=0;r=0;break;
		case LIRC_SET_SEND_MODE:
			if(argument!=LIRC_MODE_PULSE||!rc->tx_ir)r=EINVAL;
			else r=0;
			break;
		case LIRC_SET_REC_MODE:
			if(!rc->can_receive)r=EOPNOTSUPP;
			else if(argument!=LIRC_MODE_MODE2&&
				argument!=LIRC_MODE_SCANCODE)r=EINVAL;
			else if(argument==LIRC_MODE_SCANCODE&&
				rc->protocol==RC_PROTO_UNKNOWN)r=EINVAL;
			else{
				__atomic_store_n(&rc->receive_mode,argument,
					__ATOMIC_RELEASE);
				r=0;
			}
			break;
		case LIRC_SET_REC_TIMEOUT:
			if(!argument)r=EINVAL;
			else{
				rc->timeout_us=argument;
				r=0;
			}
			break;
		case LIRC_SET_SEND_CARRIER:
		case LIRC_SET_REC_CARRIER:
			if(!argument)r=EINVAL;
			else if(!rc->set_tx_carrier)r=ENOTTY;
			else if((r=rc->set_tx_carrier(rc,argument))==0)
				rc->carrier_hz=argument;
			break;
		case LIRC_SET_SEND_DUTY_CYCLE:
			if(!argument||argument>=100)r=EINVAL;
			else if(!rc->set_tx_duty_cycle)r=ENOTTY;
			else if((r=rc->set_tx_duty_cycle(rc,argument))==0)
				rc->duty_percent=argument;
			break;
		case LIRC_SET_TRANSMITTER_MASK:
			if(!rc->set_tx_mask)r=ENOTTY;
			else if((r=rc->set_tx_mask(rc,argument))==0)
				rc->transmitter_mask=argument;
			break;
		case LIRC_SET_REC_TIMEOUT_REPORTS:
			rc->timeout_reports=!!argument;
			r=0;
			break;
		case LIRC_SET_MEASURE_CARRIER_MODE:
		case LIRC_SET_WIDEBAND_RECEIVER:
			r=ENOTTY;
			break;
		default:r=ENOTTY;break;
	}
	mutex_unlock(&rc->lock);
	if(!r&&action==LIRC_SET_REC_MODE)rc_readers_drain(rc);
	if(!r&&readback)r=rc_copy_ioctl_u32(mm,value,&argument,true);
	return r;
}

static uint32_t rc_fop_poll(file*fo,poll_table*table){
	rc_reader*reader=fo?fo->private:NULL;
	uint32_t events=0;
	if(!reader)return POLLNVAL;
	poll_wait_key(fo,&reader->wait,table,POLLIN|POLLRDNORM|POLLOUT|
		POLLWRNORM|POLLERR|POLLHUP);
	spinlock_lock(&reader->lock);
	if(reader->revoked)events|=POLLHUP|POLLERR;
	else if(reader->tail!=reader->head)events|=POLLIN|POLLRDNORM;
	spinlock_unlock(&reader->lock);
	if(reader->rc->tx_ir)events|=POLLOUT|POLLWRNORM;
	return events;
}

static int rc_fop_set_pos(file*fo,off_t pos){
	(void)fo;
	(void)pos;
	RET(ESPIPE);
}

static int rc_fop_get_pos(file*fo,off_t*pos){
	(void)fo;
	(void)pos;
	RET(ESPIPE);
}

static const file_operations rc_fops={
	.open=rc_fop_open,
	.close=rc_fop_close,
	.read=rc_fop_read,
	.write=rc_fop_write,
	.ioctl=rc_fop_ioctl,
	.poll=rc_fop_poll,
	.set_pos=rc_fop_set_pos,
	.get_pos=rc_fop_get_pos,
};

static void rc_core_init(void){
	rc_rx_wq=alloc_ordered_workqueue("rc-core-rx",0);
	if(!rc_rx_wq)log_error("remote-control receive queue unavailable");
}

int rc_register_device(rc_dev*rc){
	int written,r;
	if(unlikely(!rc||!rc->device_name||!rc->driver_name||rc->published))
		RET(EINVAL);
	if(!rc->tx_ir&&!rc->can_receive)RET(EINVAL);
	mutex_init(&rc->lock,"rc-device");
	spinlock_init(&rc->reader_lock);
	spinlock_init(&rc->rx_lock);
	rc->can_transmit=!!rc->tx_ir;
	if(!rc->carrier_hz)rc->carrier_hz=RC_DEFAULT_CARRIER_HZ;
	if(!rc->duty_percent)rc->duty_percent=RC_DEFAULT_DUTY_PERCENT;
	if(!rc->timeout_us)rc->timeout_us=RC_DEFAULT_TIMEOUT_US;
	if(!rc->transmitter_mask)rc->transmitter_mask=1;
	if(!rc->receive_mode)rc->receive_mode=LIRC_MODE_MODE2;
	if(!rc->transmit_mode)rc->transmit_mode=LIRC_MODE_PULSE;
	INIT_WORK(&rc->rx_work,rc_rx_work);
	spinlock_lock(&rc_index_lock);
	rc->index=rc_next_index++;
	spinlock_unlock(&rc_index_lock);
	written=snprintf(rc->cdev_name,sizeof(rc->cdev_name),"lirc%u",rc->index);
	if(written<=0||(size_t)written>=sizeof(rc->cdev_name))RET(ENAMETOOLONG);
	rc->open_count=0;
	rc->registered=true;
	r=devfs_register(rc->cdev_name,FILE_CHAR,
		makedev(LIRC_CHAR_MAJOR,rc->index),
		S_IRUSR|S_IWUSR|S_IRGRP|S_IWGRP,&rc_fops,rc);
	if(r){
		rc->registered=false;
		return r;
	}
	rc->published=true;
	if((r=rc_ipcbus_connect(rc))){
		(void)devfs_unregister(rc->cdev_name,FILE_CHAR,
			makedev(LIRC_CHAR_MAJOR,rc->index));
		rc->published=false;
		rc->registered=false;
		return r;
	}
	return 0;
}

int rc_unregister_device(rc_dev*rc){
	int r=0;
	if(unlikely(!rc))RET(EINVAL);
	rc_readers_revoke(rc);
	if((r=mutex_lock_uninterruptible(&rc->lock))!=0)return r;
	rc->registered=false;
	mutex_unlock(&rc->lock);
	(void)cancel_work_sync(&rc->rx_work);
	if(rc->published){
		r=devfs_unregister(rc->cdev_name,FILE_CHAR,
			makedev(LIRC_CHAR_MAJOR,rc->index));
		rc->published=false;
	}
	rc_ipcbus_disconnect(rc);
	return r;
}

REGISTER_TASK_INIT(rc_core_init);
