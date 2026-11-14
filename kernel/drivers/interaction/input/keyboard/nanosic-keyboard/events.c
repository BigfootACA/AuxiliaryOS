/* SPDX-License-Identifier: GPL-2.0-only */

#include"nanosic.h"
#include<kernel/core/of.h>

static uint16_t nanosic_consumer_key(uint16_t usage){
	for(size_t i=0;i<nanosic_consumer_key_count;i++)
		if(nanosic_consumer_keys[i].usage==usage)
			return nanosic_consumer_keys[i].key;
	return usage?KEY_UNKNOWN:KEY_RESERVED;
}

static bool nanosic_key_in_report(const uint8_t*keys,uint8_t usage){
	for(unsigned i=0;i<6;i++)if(keys[i]==usage)return true;
	return false;
}

static void nanosic_report_keyboard(nanosic*nano,const uint8_t*report,unsigned length){
	uint8_t modifiers,new_keys[6];
	if(length<9)return;
	modifiers=report[1],memcpy(new_keys,report+3,sizeof(new_keys));
	/* ErrorRollOver, POSTFail and ErrorUndefined do not describe a new key
	 * state. Keep the last good state instead of releasing every held key. */
	for(unsigned i=0;i<ARRAY_SIZE(new_keys);i++)
		if(new_keys[i]>=1&&new_keys[i]<=3)return;
	for(unsigned i=0;i<8;i++)if((modifiers^nano->modifiers)&BIT(i))
		input_report_key(&nano->keyboard,nanosic_keyboard_map[0xe0U+i],!!(modifiers&BIT(i)));
	for(unsigned i=0;i<6;i++){
		uint8_t usage=nano->keys[i];
		if(!usage||nanosic_key_in_report(new_keys,usage))continue;
		input_report_msc(&nano->keyboard,MSC_SCAN,usage);
		input_report_key(&nano->keyboard,nanosic_keyboard_map[usage]?:KEY_UNKNOWN,false);
	}
	for(unsigned i=0;i<6;i++){
		uint8_t usage=new_keys[i];
		if(!usage||nanosic_key_in_report(nano->keys,usage))continue;
		input_report_msc(&nano->keyboard,MSC_SCAN,usage);
		input_report_key(&nano->keyboard,nanosic_keyboard_map[usage]?:KEY_UNKNOWN,true);
	}
	nano->modifiers=modifiers,memcpy(nano->keys,new_keys,sizeof(new_keys));
	input_sync(&nano->keyboard);
}

static void nanosic_report_mouse(nanosic*nano,const uint8_t*report,unsigned length){
	uint8_t buttons;
	static const uint16_t codes[]={BTN_LEFT,BTN_RIGHT,BTN_MIDDLE,BTN_SIDE,BTN_EXTRA};
	if(length<8)return;
	buttons=report[1]&0x1f;
	for(unsigned i=0;i<ARRAY_SIZE(codes);i++)
		if((buttons^nano->mouse_buttons)&BIT(i))
			input_report_key(&nano->mouse,codes[i],!!(buttons&BIT(i)));
	nano->mouse_buttons=buttons;
	input_report_rel(&nano->mouse,REL_X,(int16_t)nanosic_get_le16(report+2));
	input_report_rel(&nano->mouse,REL_Y,(int16_t)nanosic_get_le16(report+4));
	input_report_rel(&nano->mouse,REL_WHEEL,(int16_t)nanosic_get_le16(report+6));
	input_sync(&nano->mouse);
}

static void nanosic_report_consumer(nanosic*nano,const uint8_t*report,unsigned length){
	uint16_t usage,key;
	if(length<3)return;
	usage=nanosic_get_le16(report+1);
	if(usage==nano->consumer_usage)return;
	if(nano->consumer_usage){
		input_report_msc(&nano->consumer,MSC_SCAN,nano->consumer_usage);
		if(nano->consumer_usage==0x0e0)
			input_report_abs(&nano->consumer,ABS_VOLUME,0);
		else if(nano->consumer_usage!=0x238){
			key=nanosic_consumer_key(nano->consumer_usage);
			input_report_key(&nano->consumer,key,false);
		}
	}
	if(usage){
		input_report_msc(&nano->consumer,MSC_SCAN,usage);
		if(usage==0x0e0)input_report_abs(&nano->consumer,ABS_VOLUME,1);
		else if(usage==0x238)input_report_rel(&nano->consumer,REL_HWHEEL,1);
		else{
			key=nanosic_consumer_key(usage);
			input_report_key(&nano->consumer,key,true);
		}
	}
	nano->consumer_usage=usage;
	input_sync(&nano->consumer);
}

static int nanosic_touch_find_slot(nanosic*nano,uint8_t id){
	int free_slot=-1;
	for(unsigned i=0;i<NANOSIC_TOUCH_SLOTS;i++){
		if(nano->slots[i].active&&nano->slots[i].tracking_id==id)return (int)i;
		if(!nano->slots[i].active&&free_slot<0)free_slot=(int)i;
	}
	return free_slot;
}

static bool nanosic_in_band(uint32_t value,const uint32_t band[2]){
	return value>=band[0]&&value<=band[1];
}

static bool nanosic_on_edge(const nanosic_touch_edges*edges,int x,int y){
	return edges->valid&&(
		nanosic_in_band((uint32_t)x,edges->left)||nanosic_in_band((uint32_t)x,edges->right)||
		nanosic_in_band((uint32_t)y,edges->top)||nanosic_in_band((uint32_t)y,edges->bottom)
	);
}

/*
 * A contact landing on an edge band is held back. It is let through once it
 * leaves the band within the shield frame count, as a deliberate swipe in;
 * one resting there longer is a palm and stays held for its whole life.
 */
static bool nanosic_edge_held(nanosic*nano,nanosic_touch_slot*slot,int x,int y){
	if(!slot->held)return false;
	if(!nanosic_on_edge(&nano->edges,x,y)&&slot->edge_frames<nano->edges.shield_frames){
		slot->held=false;
		return false;
	}
	if(slot->edge_frames<UINT16_MAX)slot->edge_frames++;
	return true;
}

void nanosic_load_touchpad_edges(nanosic*nano){
	fdt tree=of_node_get_fdt(&nano->dev.of);
	char compatible[32];
	int configs,child;
	nano->edges.valid=false;
	if(!tree||(configs=of_subnode_offset(tree,nano->dev.of.node,"touchpad-configs"))<0)return;
	snprintf(compatible,sizeof(compatible),"nanosic-pid-%04x",nano->product_id);
	fdt_for_each_subnode(child,tree,configs){
		of_node node={.fdt=nano->dev.of.fdt,.node=child};
		nanosic_touch_edges edges={0};
		if(!of_is_compatible(&node,compatible))continue;
		if(
			of_read_u32(&node,"touchpad,edge-area-left-min",&edges.left[0])||
			of_read_u32(&node,"touchpad,edge-area-left-max",&edges.left[1])||
			of_read_u32(&node,"touchpad,edge-area-right-min",&edges.right[0])||
			of_read_u32(&node,"touchpad,edge-area-right-max",&edges.right[1])||
			of_read_u32(&node,"touchpad,edge-area-top-min",&edges.top[0])||
			of_read_u32(&node,"touchpad,edge-area-top-max",&edges.top[1])||
			of_read_u32(&node,"touchpad,edge-area-bottom-min",&edges.bottom[0])||
			of_read_u32(&node,"touchpad,edge-area-bottom-max",&edges.bottom[1])
		)continue;
		if(of_read_u32(&node,"touchpad,shield-frame-count-limit",&edges.shield_frames))edges.shield_frames=0;
		edges.valid=true;
		nano->edges=edges;
		dev_debug(&nano->dev,"touchpad edge rejection for product %04x",nano->product_id);
		return;
	}
}

static void nanosic_report_touchpad(nanosic*nano,const uint8_t*report,unsigned length){
	bool seen[NANOSIC_TOUCH_SLOTS]={0};
	unsigned reported=0,active=0;
	int primary_x=0,primary_y=0;
	if(length<27)return;
	for(unsigned finger=0;finger<NANOSIC_TOUCH_COLLECTIONS;finger++){
		unsigned off=NANOSIC_TOUCH_FINGER_OFF+finger*NANOSIC_TOUCH_FINGER_LEN;
		bool touching=!!(report[off]&BIT(0));
		uint8_t id=report[off+1];
		nanosic_touch_slot*state;
		int slot,x,y;
		if(!touching)continue;
		x=nanosic_get_le16(report+off+4);
		y=nanosic_get_le16(report+off+6);
		if((slot=nanosic_touch_find_slot(nano,id))<0)continue;
		state=&nano->slots[slot];
		seen[slot]=true;
		if(!state->active){
			state->active=true,state->reported=false;
			state->tracking_id=id;
			state->held=nanosic_on_edge(&nano->edges,x,y);
			state->edge_frames=0;
		}
		if(nanosic_edge_held(nano,state,x,y))continue;
		reported++;
		input_report_abs(&nano->touchpad,ABS_MT_SLOT,slot);
		if(!state->reported){
			state->reported=true;
			input_report_abs(&nano->touchpad,ABS_MT_TRACKING_ID,id);
		}
		input_report_abs(&nano->touchpad,ABS_MT_POSITION_X,x);
		input_report_abs(&nano->touchpad,ABS_MT_POSITION_Y,y);
		input_report_abs(&nano->touchpad,ABS_MT_TOOL_TYPE,(report[off]&BIT(2))?MT_TOOL_FINGER:MT_TOOL_PALM);
		if(reported==1)primary_x=x,primary_y=y;
	}
	/* A report physically carries three finger collections.  When firmware
	 * advertises more, retain unseen slots until a later zero/small frame. */
	if(report[NANOSIC_TOUCH_COUNT_OFF]<=NANOSIC_TOUCH_COLLECTIONS)
		for(unsigned i=0;i<NANOSIC_TOUCH_SLOTS;i++)
			if(nano->slots[i].active&&!seen[i]){
				if(nano->slots[i].reported){
					input_report_abs(&nano->touchpad,ABS_MT_SLOT,(int)i);
					input_report_abs(&nano->touchpad,ABS_MT_TRACKING_ID,-1);
				}
				nano->slots[i].active=nano->slots[i].reported=nano->slots[i].held=false;
				nano->slots[i].tracking_id=-1;
			}
	for(unsigned i=0;i<NANOSIC_TOUCH_SLOTS;i++)
		if(nano->slots[i].active&&nano->slots[i].reported)active++;
	if(reported){
		input_report_abs(&nano->touchpad,ABS_X,primary_x);
		input_report_abs(&nano->touchpad,ABS_Y,primary_y);
	}
	input_report_key(&nano->touchpad,BTN_LEFT,!!(report[1]&BIT(0)));
	input_report_key(&nano->touchpad,BTN_TOUCH,active!=0);
	input_report_key(&nano->touchpad,BTN_TOOL_FINGER,active!=0);
	input_sync(&nano->touchpad);
}

static void nanosic_release_inputs(nanosic*nano){
	for(unsigned i=0;i<8;i++)if(nano->modifiers&BIT(i))
		input_report_key(&nano->keyboard,nanosic_keyboard_map[0xe0U+i],false);
	for(unsigned i=0;i<6;i++)if(nano->keys[i])
		input_report_key(&nano->keyboard,nanosic_keyboard_map[nano->keys[i]]?:KEY_UNKNOWN,false);
	nano->modifiers=0,memzero(nano->keys,sizeof(nano->keys));
	input_sync(&nano->keyboard);
	for(unsigned i=0;i<5;i++)if(nano->mouse_buttons&BIT(i))
		input_report_key(&nano->mouse,BTN_LEFT+i,false);
	nano->mouse_buttons=0,input_sync(&nano->mouse);
	if(nano->consumer_usage){
		if(nano->consumer_usage==0x0e0)
			input_report_abs(&nano->consumer,ABS_VOLUME,0);
		else if(nano->consumer_usage!=0x238)
			input_report_key(&nano->consumer,nanosic_consumer_key(nano->consumer_usage),false);
		nano->consumer_usage=0,input_sync(&nano->consumer);
	}
	for(unsigned i=0;i<NANOSIC_TOUCH_SLOTS;i++)if(nano->slots[i].active){
		if(nano->slots[i].reported){
			input_report_abs(&nano->touchpad,ABS_MT_SLOT,(int)i);
			input_report_abs(&nano->touchpad,ABS_MT_TRACKING_ID,-1);
		}
		nano->slots[i].active=nano->slots[i].reported=nano->slots[i].held=false;
		nano->slots[i].tracking_id=-1;
	}
	input_report_key(&nano->touchpad,BTN_LEFT,false);
	input_report_key(&nano->touchpad,BTN_TOUCH,false);
	input_report_key(&nano->touchpad,BTN_TOOL_FINGER,false);
	input_sync(&nano->touchpad);
}

#define NANOSIC_ATTACH_DEBOUNCE_MS 200U

void nanosic_attach_debounce_queue(
	uint64_t now,bool attached,bool*pending,bool*value,uint64_t*deadline
){
	if(!pending||!value||!deadline)return;
	*pending=true;
	*value=attached;
	*deadline=now+NANOSIC_ATTACH_DEBOUNCE_MS;
}

bool nanosic_attach_debounce_ready(
	uint64_t now,bool*pending,bool*value,uint64_t*deadline,bool*attached
){
	if(!pending||!value||!deadline||!attached||!*pending||now<*deadline)return false;
	*attached=*value;
	*pending=false;
	return true;
}

static int nanosic_apply_attach(nanosic*nano,bool attached){
	int r;
	input_set_attached(&nano->keyboard,attached);
	input_set_attached(&nano->touchpad,attached);
	if((r=mutex_lock_uninterruptible(&nano->io_lock))!=0){
		dev_err(&nano->dev,"attach lock failed: %s",strerror(r));
		return r;
	}
	input_report_switch(&nano->status,SW_DOCK,attached);
	input_sync(&nano->status);
	if(!attached)nanosic_release_inputs(nano);
	mutex_unlock(&nano->io_lock);
	if(attached)(void)nanosic_leds_apply(nano);
	return 0;
}

static void nanosic_queue_attach(nanosic*nano,bool attached){
	uintn_t flags=spinlock_lock_irqsave(&nano->attach_lock);
	nanosic_attach_debounce_queue(timer_read_milliseconds(),attached,
		&nano->attach_pending,&nano->attach_value,&nano->attach_deadline_ms);
	wait_queue_wake_all(&nano->attach_wait);
	spinlock_unlock_irqrestore(&nano->attach_lock,flags);
}

bool nanosic_attach_report(nanosic*nano,uint8_t reported){
	if(!nano)return false;
	reported&=NANOSIC_ATTACH_REPORTED;
	if(reported==nano->attach_state)return false;
	nano->attach_state=reported;
	nanosic_queue_attach(nano,!!(reported&NANOSIC_ATTACH_CONNECTED));
	return true;
}

static int nanosic_attach_thread(void*arg){
	nanosic*nano=arg;
	for(;;){
		uintn_t flags=spinlock_lock_irqsave(&nano->attach_lock);
		for(;;){
			uint64_t now,delay;
			int r;
			if(nano->attach_stopping){
				spinlock_unlock_irqrestore(&nano->attach_lock,flags);
				return 0;
			}
			if(!nano->attach_pending){
				r=sched_handoff_wait_uninterruptible(&nano->attach_wait,
					&nano->attach_lock,&flags,0);
				if(r){
					dev_err(&nano->dev,"attach wait failed: %s",strerror(r));
					spinlock_unlock_irqrestore(&nano->attach_lock,flags);
					return r;
				}
				continue;
			}
			now=timer_read_milliseconds();
			if(now<nano->attach_deadline_ms){
				delay=nano->attach_deadline_ms-now;
				r=sched_handoff_wait_uninterruptible(&nano->attach_wait,
					&nano->attach_lock,&flags,delay);
				if(r&&r!=ETIMEDOUT){
					dev_err(&nano->dev,"attach wait failed: %s",strerror(r));
					spinlock_unlock_irqrestore(&nano->attach_lock,flags);
					return r;
				}
				continue;
			}
			bool attached;
			if(!nanosic_attach_debounce_ready(now,&nano->attach_pending,
				&nano->attach_value,&nano->attach_deadline_ms,&attached))continue;
			spinlock_unlock_irqrestore(&nano->attach_lock,flags);
			if((r=nanosic_apply_attach(nano,attached))!=0){
				dev_err(&nano->dev,"attach update failed: %s",strerror(r));
				return r;
			}
			break;
		}
	}
}

int nanosic_start_attach_worker(nanosic*nano){
	int r;
	nano->attach_stopping=false;
	nano->attach_pending=false;
	if(!(nano->attach_worker=task_create_kernel_ex(
		"nanosic-attach",nanosic_attach_thread,nano,TASK_PRIORITY_DEFAULT,false
	)))return errno?:ENOMEM;
	if((r=task_start(nano->attach_worker))!=0){
		task_free(nano->attach_worker);
		nano->attach_worker=NULL;
		return r;
	}
	return 0;
}

int nanosic_stop_attach_worker(nanosic*nano){
	uintn_t flags;
	int r;
	if(!nano->attach_worker)return 0;
	flags=spinlock_lock_irqsave(&nano->attach_lock);
	nano->attach_stopping=true;
	wait_queue_wake_all(&nano->attach_wait);
	spinlock_unlock_irqrestore(&nano->attach_lock,flags);
	do{r=task_join(nano->attach_worker,NULL);}while(r==EINTR);
	if(r)return r;
	nano->attach_worker=NULL;
	return 0;
}

void nanosic_vendor_report(nanosic*nano,const uint8_t*report,unsigned length){
	const uint8_t*d=report+2;
	uint8_t attach;
	if(length<5)return;
	length-=2;
	if(d[1]!=0x80)return;
	nano->last_reply_device=d[0],nano->last_reply_command=d[2];
	nano->command_replies++;
	if(d[0]==NANOSIC_DEV_HOST&&d[2]==NANOSIC_CMD_VERSION){
		if(length>=25)dev_info(&nano->dev,"host MCU version %.20s",d+5);
		return;
	}
	if(d[0]!=NANOSIC_DEV_KEYBOARD)return;
	switch(d[2]){
		case NANOSIC_CMD_VERSION:
			if(length<11)return;
			nano->product_id=nanosic_get_le16(d+9);
			nanosic_load_touchpad_edges(nano);
			dev_info(
				&nano->dev,
				"keyboard %04x touchpad %04x, product %04x",
				nanosic_get_le16(d+4),
				nanosic_get_le16(d+6),
				nano->product_id
			);
			break;
		case 0xa2:
			if(length<8)return;
			attach=d[7]&NANOSIC_ATTACH_REPORTED;
			if(!nanosic_attach_report(nano,attach))break;
			dev_debug(
				&nano->dev,
				"keyboard %s%s%s",
				attach&NANOSIC_ATTACH_CONNECTED?"attached":"detached",
				attach&NANOSIC_ATTACH_POWER?", powered":"",
				attach&NANOSIC_ATTACH_POGO?", pogo":""
			);
			break;
		case 0xa4:
			if(length<7||d[6]==0xff)return;
			input_report_switch(&nano->status,SW_LID,!!d[6]);
			input_report_switch(&nano->status,SW_MACHINE_COVER,!!d[6]);
			input_sync(&nano->status);
			break;
		case NANOSIC_CMD_KEYPAD_STATE:
			dev_dbg(&nano->dev,"keypad-state command reply received");
			break;
		case NANOSIC_CMD_LEDS:
		case NANOSIC_CMD_BACKLIGHT:
		case NANOSIC_CMD_PM_NOTIFY:
			break;
		default:
			dev_dbg(&nano->dev,"unhandled command reply 0x%02x",d[2]);
			break;
	}
}

static void nanosic_parse_frame(nanosic*nano,const uint8_t*frame){
	const uint8_t*p=frame+NANOSIC_FRAME_DATA_OFF;
	const uint8_t*end=frame+NANOSIC_FRAME_LEN;
	if((frame[0]&0x7f)!=NANOSIC_FRAME_MAGIC)return;
	if(frame[2]!=0x39&&frame[2]!=0x4a&&frame[2]!=0x5b&&frame[2]!=0x6c)
		return;
	while(p<end){
		unsigned length;
		bool last=false;
		uint8_t id=*p;
		if(id<NANOSIC_ID_MIN||id>NANOSIC_ID_MAX)break;
		length=nanosic_report_len[id-NANOSIC_ID_MIN];
		if(!length)break;
		if(length==NANOSIC_LEN_REST)length=(unsigned)(end-p),last=true;
		if(p+length>end)break;
		switch(id){
			case NANOSIC_ID_KEYBOARD:nanosic_report_keyboard(nano,p,length);break;
			case NANOSIC_ID_MOUSE:nanosic_report_mouse(nano,p,length);break;
			case NANOSIC_ID_CONSUMER:nanosic_report_consumer(nano,p,length);break;
			case NANOSIC_ID_TOUCHPAD:nanosic_report_touchpad(nano,p,length);break;
			default:nanosic_vendor_report(nano,p,length);break;
		}
		p+=length;
		if(last)break;
	}
}

static bool nanosic_irq_handler(unsigned irq,void*arg){
	nanosic*nano=arg;
	bool handled=false;
	uintn_t flags;
	if(!nano)return false;
	flags=spinlock_lock_irqsave(&nano->irq_lock);
	if(nano->irq_claimed&&!nano->irq_stopping&&__atomic_load_n(&nano->ready,__ATOMIC_ACQUIRE)&&irq==nano->irq){
		nano->irq_pending=true,irq_disable(irq);
		wait_queue_wake_all(&nano->irq_wait),handled=true;
	}
	spinlock_unlock_irqrestore(&nano->irq_lock,flags);
	return handled;
}

static bool nanosic_wake_irq_handler(unsigned irq,void*arg){
	nanosic*nano=arg;
	if(!nano||irq!=nano->wake_irq||__atomic_load_n(&nano->removing,__ATOMIC_ACQUIRE))return false;
	/* The doorbell also rings during ordinary typing.  Only turn it into a
	 * KEY_WAKEUP transition when the PM path has marked the device asleep. */
	if(__atomic_exchange_n(&nano->suspended,false,__ATOMIC_ACQ_REL)){
		input_report_key(&nano->wake,KEY_WAKEUP,true);
		input_sync(&nano->wake);
		input_report_key(&nano->wake,KEY_WAKEUP,false);
		input_sync(&nano->wake);
	}
	return true;
}

int nanosic_irq_thread(void*arg){
	nanosic*nano=arg;
	for(;;){
		int r;
		uintn_t flags=spinlock_lock_irqsave(&nano->irq_lock);
		while(!nano->irq_stopping&&!nano->irq_pending){
			r=sched_handoff_wait(&nano->irq_wait,&nano->irq_lock,&flags,0);
			if(r){
				spinlock_unlock_irqrestore(&nano->irq_lock,flags);
				return r;
			}
		}
		if(nano->irq_stopping){
			spinlock_unlock_irqrestore(&nano->irq_lock,flags);break;
		}
		nano->irq_pending=false;
		spinlock_unlock_irqrestore(&nano->irq_lock,flags);
		if((r=mutex_lock_uninterruptible(&nano->io_lock))==0){
			r=nanosic_read_locked(nano,NANOSIC_CHAN_APP,nano->rx,sizeof(nano->rx));
			if(!r&&__atomic_load_n(&nano->ready,__ATOMIC_ACQUIRE))
				nanosic_parse_frame(nano,nano->rx);
			mutex_unlock(&nano->io_lock);
		}
		if(r)dev_dbg(&nano->dev,"report read failed: %s",strerror(r));
		flags=spinlock_lock_irqsave(&nano->irq_lock);
		if(nano->irq_claimed&&!nano->irq_stopping)irq_enable(nano->irq);
		spinlock_unlock_irqrestore(&nano->irq_lock,flags);
	}
	return 0;
}

int nanosic_start_data_irq(nanosic*nano){
	irq_type type;
	uintn_t flags;
	int cleanup,r;
	if(nano->irq_gpio){
		if((r=gpiod_to_irq(nano->irq_gpio,&nano->irq))!=0)return r;
		type=IRQ_TYPE_EDGE_RISING;
	}else if((r=of_irq_get(&nano->client->of_node,0,&nano->irq,&type))!=0)return r;
	if(type!=IRQ_TYPE_NONE&&(r=irq_set_type(nano->irq,type))!=0&&r!=ENOTSUP)
		return r;
	nano->irq_worker=task_create_kernel_ex("nanosic-irq",nanosic_irq_thread,nano,TASK_PRIORITY_DEFAULT,false);
	if(!nano->irq_worker)return errno?:ENOMEM;
	if((r=irq_register(nano->irq,nanosic_irq_handler,nano,"nanosic"))!=0){
		task_free(nano->irq_worker);
		nano->irq_worker=NULL;
		return r;
	}
	flags=spinlock_lock_irqsave(&nano->irq_lock);
	nano->irq_stopping=false,nano->irq_claimed=true,nano->irq_pending=false;
	spinlock_unlock_irqrestore(&nano->irq_lock,flags);
	if((r=task_start(nano->irq_worker))!=0){
		task_free(nano->irq_worker);
		nano->irq_worker=NULL;
		flags=spinlock_lock_irqsave(&nano->irq_lock);
		nano->irq_stopping=true;
		spinlock_unlock_irqrestore(&nano->irq_lock,flags);
		irq_disable(nano->irq);
		cleanup=irq_unregister_handler(nano->irq,nanosic_irq_handler,nano);
		if(cleanup&&cleanup!=ENOENT)return cleanup;
		flags=spinlock_lock_irqsave(&nano->irq_lock);
		nano->irq_claimed=false;
		spinlock_unlock_irqrestore(&nano->irq_lock,flags);
		return r;
	}
	irq_enable(nano->irq);
	return 0;
}

int nanosic_start_wake_irq(nanosic*nano){
	int r;
	if(!nano->wake_gpio)return 0;
	if((r=gpiod_to_irq(nano->wake_gpio,&nano->wake_irq))!=0)return r;
	if((r=irq_set_type(nano->wake_irq,IRQ_TYPE_EDGE_RISING))!=0&&r!=ENOTSUP)
		return r;
	if((r=irq_register(nano->wake_irq,nanosic_wake_irq_handler,nano,"nanosic-wake"))!=0)return r;
	nano->wake_irq_claimed=true,irq_enable(nano->wake_irq);
	return 0;
}

int nanosic_stop_irqs(nanosic*nano){
	uintn_t flags;
	int r;
	flags=spinlock_lock_irqsave(&nano->irq_lock);
	__atomic_store_n(&nano->ready,false,__ATOMIC_RELEASE);
	spinlock_unlock_irqrestore(&nano->irq_lock,flags);
	if(nano->wake_irq_claimed){
		irq_disable(nano->wake_irq);
		r=irq_unregister_handler(nano->wake_irq,nanosic_wake_irq_handler,nano);
		if(r&&r!=ENOENT)return r;
		nano->wake_irq_claimed=false;
	}
	flags=spinlock_lock_irqsave(&nano->irq_lock);
	if(nano->irq_claimed)irq_disable(nano->irq);
	spinlock_unlock_irqrestore(&nano->irq_lock,flags);
	if(nano->irq_claimed){
		r=irq_unregister_handler(nano->irq,nanosic_irq_handler,nano);
		if(r&&r!=ENOENT)return r;
		flags=spinlock_lock_irqsave(&nano->irq_lock);
		nano->irq_claimed=false;
		spinlock_unlock_irqrestore(&nano->irq_lock,flags);
	}
	flags=spinlock_lock_irqsave(&nano->irq_lock);
	nano->irq_stopping=true;
	wait_queue_wake_all(&nano->irq_wait);
	spinlock_unlock_irqrestore(&nano->irq_lock,flags);
	if(nano->irq_worker){
		do{
			r=task_join(nano->irq_worker,NULL);
		}while(r==EINTR);
		if(r)return r;
		nano->irq_worker=NULL;
	}
	return 0;
}

int nanosic_leds_send_locked(nanosic*nano){
	int r=nanosic_send_cmd(nano,NANOSIC_DEV_KEYBOARD,NANOSIC_CMD_LEDS,&nano->leds,1);
	if(r)return r;
	return nanosic_send_cmd(nano,NANOSIC_DEV_KEYBOARD,NANOSIC_CMD_BACKLIGHT,&nano->backlight_level,1);
}

static bool nanosic_leds_lit(nanosic*nano){
	return nano->backlight_level||nano->leds!=NANOSIC_LEDS_RESERVED;
}

int nanosic_leds_apply(nanosic*nano){
	int r;
	if((r=mutex_lock(&nano->state_lock))!=0)return r;
	r=nanosic_leds_send_locked(nano);
	mutex_unlock(&nano->state_lock);
	return r;
}

int nanosic_refresh_thread(void*arg){
	nanosic*nano=arg;
	while(!__atomic_load_n(&nano->refresh_stopping,__ATOMIC_ACQUIRE)){
		task_msleep(NANOSIC_LED_REFRESH_MS);
		if(__atomic_load_n(&nano->refresh_stopping,__ATOMIC_ACQUIRE))break;
		if(mutex_lock(&nano->state_lock)==0){
			if(nanosic_leds_lit(nano))
				(void)nanosic_leds_send_locked(nano);
			mutex_unlock(&nano->state_lock);
		}
	}
	return 0;
}
