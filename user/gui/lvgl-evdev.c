/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<gui/lvgl-evdev.h>
#include<errno.h>
#include<string.h>
#include<unistd.h>
#include<fcntl.h>
#include<sys/ioctl.h>
#include<linux/input.h>

static uint64_t aux_lv_evdev_scale(
	uint64_t delta,uint64_t range,uint64_t span
){
	uint64_t quotient,remainder,scaled;
	if(!range||!span)return 0;
	quotient=delta/range;
	remainder=delta%range;
	if(quotient>UINT64_MAX/span)return span;
	scaled=quotient*span;
	if(remainder>UINT64_MAX/span)return span;
	{
		uint64_t product=remainder*span;
		scaled+=product/range;
		if(product%range>=(range+1)/2)scaled++;
	}
	return scaled>span?span:scaled;
}

static int32_t aux_lv_evdev_map(
	int32_t value,int32_t minimum,int32_t maximum,uint32_t span
){
	uint64_t range,delta,scaled;
	if(span<=1)return 0;
	if(maximum<=minimum)return value;
	range=(uint64_t)((int64_t)maximum-minimum);
	if(value<minimum)value=minimum;
	else if(value>maximum)value=maximum;
	delta=(uint64_t)((int64_t)value-minimum);
	scaled=aux_lv_evdev_scale(delta,range,span-1);
	if(scaled>INT32_MAX)return INT32_MAX;
	return (int32_t)scaled;
}

static bool aux_lv_evdev_bit(const unsigned char*bits,size_t size,unsigned bit){
	return bits&&bit/8U<size&&(bits[bit/8U]&(1U<<(bit%8U)))!=0;
}

static void aux_lv_evdev_abs_x(aux_lv_evdev*input,int32_t value){
	if(input->has_abs)
		input->pending_x=aux_lv_evdev_map(
			value,input->abs_x_min,input->abs_x_max,input->width
		);
	else input->pending_x=value;
	input->pending=true;
}

static void aux_lv_evdev_abs_y(aux_lv_evdev*input,int32_t value){
	if(input->has_abs)
		input->pending_y=aux_lv_evdev_map(
			value,input->abs_y_min,input->abs_y_max,input->height
		);
	else input->pending_y=value;
	input->pending=true;
}

static void aux_lv_evdev_rel_x(aux_lv_evdev*input,int32_t value){
	int64_t position;
	if(!input->width)return;
	position=(int64_t)input->pending_x+value;
	if(position<0)position=0;
	if(position>=(int64_t)input->width)position=(int64_t)input->width-1;
	input->pending_x=(int32_t)position;
	input->pending=true;
}

static void aux_lv_evdev_rel_y(aux_lv_evdev*input,int32_t value){
	int64_t position;
	if(!input->height)return;
	position=(int64_t)input->pending_y+value;
	if(position<0)position=0;
	if(position>=(int64_t)input->height)position=(int64_t)input->height-1;
	input->pending_y=(int32_t)position;
	input->pending=true;
}

static int64_t aux_lv_evdev_add_saturated(int64_t current,int32_t value){
	if(value>0&&current>INT64_MAX-value)return INT64_MAX;
	if(value<0&&current<INT64_MIN-value)return INT64_MIN;
	return current+value;
}

static int32_t aux_lv_evdev_axis_value(int64_t value){
	if(value>INT32_MAX)return INT32_MAX;
	if(value<INT32_MIN)return INT32_MIN;
	return (int32_t)value;
}

static void aux_lv_evdev_axis(aux_lv_evdev*input,uint16_t code,int32_t value){
	int64_t*pending;
	switch(code){
	case REL_WHEEL:pending=&input->pending_wheel;break;
	case REL_WHEEL_HI_RES:pending=&input->pending_wheel_hi_res;break;
	case REL_HWHEEL:pending=&input->pending_hwheel;break;
	case REL_HWHEEL_HI_RES:pending=&input->pending_hwheel_hi_res;break;
	default:return;
	}
	*pending=aux_lv_evdev_add_saturated(*pending,value);
}

static void aux_lv_evdev_reset_frame(aux_lv_evdev*input){
	input->pending=false;
	input->pending_wheel=0;
	input->pending_wheel_hi_res=0;
	input->pending_hwheel=0;
	input->pending_hwheel_hi_res=0;
}

static int aux_lv_evdev_sync(aux_lv_evdev*input,aux_lv_window*window){
	if(input->pending)
		aux_lv_window_inject_pointer(
			window,input->pending_x,input->pending_y,input->pending_pressed
		);
	if(input->pending_wheel_hi_res)
		aux_lv_window_inject_pointer_axis(
			window,REL_WHEEL_HI_RES,
			aux_lv_evdev_axis_value(input->pending_wheel_hi_res)
		);
	else if(input->pending_wheel)
		aux_lv_window_inject_pointer_axis(
			window,REL_WHEEL,aux_lv_evdev_axis_value(input->pending_wheel)
		);
	if(input->pending_hwheel_hi_res)
		aux_lv_window_inject_pointer_axis(
			window,REL_HWHEEL_HI_RES,
			aux_lv_evdev_axis_value(input->pending_hwheel_hi_res)
		);
	else if(input->pending_hwheel)
		aux_lv_window_inject_pointer_axis(
			window,REL_HWHEEL,aux_lv_evdev_axis_value(input->pending_hwheel)
		);
	aux_lv_evdev_reset_frame(input);
	return 0;
}

static int aux_lv_evdev_handle(
	aux_lv_evdev*input,aux_lv_window*window,const struct input_event*event
){
	switch(event->type){
	case EV_SYN:
		if(event->code==SYN_REPORT)return aux_lv_evdev_sync(input,window);
		if(event->code==SYN_DROPPED){
			aux_lv_evdev_reset_frame(input);
			input->pending_pressed=false;
			input->touch_active=false;
			aux_lv_window_inject_pointer(window,input->pending_x,input->pending_y,false);
		}
		return 0;
	case EV_ABS:
		if(input->event_handler){
			int handled=input->event_handler(
				input->event_handler_opaque,EV_ABS,event->code,event->value
			);
			if(handled<0)return -1;
			if(handled>0)return 0;
		}
		if(input->gamepad&&(event->code==ABS_X||event->code==ABS_Y||
			event->code==ABS_RX||event->code==ABS_RY||event->code==ABS_HAT0X||
			event->code==ABS_HAT0Y))
			aux_lv_window_inject_gamepad_axis(
				window,event->code,event->value,
				input->gamepad_abs_valid[event->code]?input->gamepad_minimum[event->code]:0,
				input->gamepad_abs_valid[event->code]?input->gamepad_maximum[event->code]:0,
				(uint64_t)(uintptr_t)input
			);
		else if(input->gamepad&&(event->code==ABS_Z||event->code==ABS_RZ))return 0;
		else if(event->code==ABS_X)aux_lv_evdev_abs_x(input,event->value);
		else if(event->code==ABS_Y)aux_lv_evdev_abs_y(input,event->value);
		else if(event->code==ABS_MT_SLOT){
			if(event->value<0)return -1;
			input->current_slot=(uint32_t)event->value;
		}else if(event->code==ABS_MT_POSITION_X){
			if(!input->touch_active||input->current_slot==input->touch_slot)
				aux_lv_evdev_abs_x(input,event->value);
		}else if(event->code==ABS_MT_POSITION_Y){
			if(!input->touch_active||input->current_slot==input->touch_slot)
				aux_lv_evdev_abs_y(input,event->value);
		}else if(event->code==ABS_MT_TRACKING_ID){
			if(event->value>=0&&!input->touch_active){
				input->touch_active=true;
				input->touch_slot=input->current_slot;
				input->pending_pressed=true;
				input->pending=true;
			}else if(
				event->value<0&&input->touch_active&&
				input->current_slot==input->touch_slot
			){
				input->touch_active=false;
				input->pending_pressed=false;
				input->pending=true;
			}
		}
		return 0;
	case EV_REL:
		if(!input->has_rel)return 0;
		if(event->code==REL_X)aux_lv_evdev_rel_x(input,event->value);
		else if(event->code==REL_Y)aux_lv_evdev_rel_y(input,event->value);
		else aux_lv_evdev_axis(input,event->code,event->value);
		return 0;
	case EV_KEY:
		if(event->code==BTN_LEFT||event->code==BTN_TOUCH){
			input->pending_pressed=event->value!=0;
			input->pending=true;
		}else if(input->key_handler)
			return input->key_handler(
				input->key_handler_opaque,event->code,event->value
			);
		else aux_lv_window_inject_key(window,event->code,event->value);
		return 0;
	default:return 0;
	}
}

int aux_lv_evdev_open(
	aux_lv_evdev*input,const char*path,uint32_t width,uint32_t height
){
	struct input_absinfo x,y;
	unsigned char event_bits[(EV_MAX+8U)/8U]={0};
	unsigned char abs_bits[(ABS_MAX+8U)/8U]={0};
	unsigned char rel_bits[(REL_MAX+8U)/8U]={0};
	unsigned char key_bits[(KEY_MAX+8U)/8U]={0};
	bool capabilities=false;
	bool abs_axes=false;
	if(!input||!path||!path[0]||!width||!height){errno=EINVAL;return -1;}
	if(width>INT32_MAX||height>INT32_MAX){errno=EOVERFLOW;return -1;}
	memset(input,0,sizeof(*input));
	input->fd=-1;
	input->width=width;
	input->height=height;
	if((input->fd=open(path,O_RDONLY|O_NONBLOCK|O_CLOEXEC))<0)return -1;
	if(ioctl(input->fd,EVIOCGBIT(0,sizeof(event_bits)),event_bits)>=0){
		capabilities=true;
		if(aux_lv_evdev_bit(event_bits,sizeof(event_bits),EV_KEY)&&
			ioctl(input->fd,EVIOCGBIT(EV_KEY,sizeof(key_bits)),key_bits)>=0)
			input->gamepad=aux_lv_evdev_bit(key_bits,sizeof(key_bits),BTN_GAMEPAD)||
				aux_lv_evdev_bit(key_bits,sizeof(key_bits),BTN_TL)||
				aux_lv_evdev_bit(key_bits,sizeof(key_bits),BTN_TR);
		input->has_rel=aux_lv_evdev_bit(event_bits,sizeof(event_bits),EV_REL)&&
			ioctl(input->fd,EVIOCGBIT(EV_REL,sizeof(rel_bits)),rel_bits)>=0&&
			(aux_lv_evdev_bit(rel_bits,sizeof(rel_bits),REL_X)||
			aux_lv_evdev_bit(rel_bits,sizeof(rel_bits),REL_Y)||
			aux_lv_evdev_bit(rel_bits,sizeof(rel_bits),REL_WHEEL)||
			aux_lv_evdev_bit(rel_bits,sizeof(rel_bits),REL_WHEEL_HI_RES)||
			aux_lv_evdev_bit(rel_bits,sizeof(rel_bits),REL_HWHEEL)||
			aux_lv_evdev_bit(rel_bits,sizeof(rel_bits),REL_HWHEEL_HI_RES));
		if(aux_lv_evdev_bit(event_bits,sizeof(event_bits),EV_ABS)&&
			ioctl(input->fd,EVIOCGBIT(EV_ABS,sizeof(abs_bits)),abs_bits)>=0){
			if(input->gamepad){
				static const unsigned gamepad_axes[]={ABS_X,ABS_Y,ABS_RX,ABS_RY,ABS_HAT0X,ABS_HAT0Y,ABS_Z,ABS_RZ};
				for(size_t index=0;index<sizeof(gamepad_axes)/sizeof(gamepad_axes[0]);index++){
					unsigned code=gamepad_axes[index];
					struct input_absinfo info;
					if(aux_lv_evdev_bit(abs_bits,sizeof(abs_bits),code)&&ioctl(input->fd,EVIOCGABS(code),&info)==0){
						input->gamepad_minimum[code]=info.minimum;
						input->gamepad_maximum[code]=info.maximum;
						input->gamepad_abs_valid[code]=true;
					}
				}
			}
			if(
				aux_lv_evdev_bit(abs_bits,sizeof(abs_bits),ABS_X)&&
				aux_lv_evdev_bit(abs_bits,sizeof(abs_bits),ABS_Y)&&
				ioctl(input->fd,EVIOCGABS(ABS_X),&x)==0&&
				ioctl(input->fd,EVIOCGABS(ABS_Y),&y)==0
			){
				abs_axes=true;
			}else if(
				aux_lv_evdev_bit(abs_bits,sizeof(abs_bits),ABS_MT_POSITION_X)&&
				aux_lv_evdev_bit(abs_bits,sizeof(abs_bits),ABS_MT_POSITION_Y)&&
				ioctl(input->fd,EVIOCGABS(ABS_MT_POSITION_X),&x)==0&&
				ioctl(input->fd,EVIOCGABS(ABS_MT_POSITION_Y),&y)==0
			)abs_axes=true;
		}
	}
	if(!capabilities&&ioctl(input->fd,EVIOCGABS(ABS_X),&x)==0&&ioctl(input->fd,EVIOCGABS(ABS_Y),&y)==0){
		input->abs_x_min=x.minimum;
		input->abs_x_max=x.maximum;
		input->abs_y_min=y.minimum;
		input->abs_y_max=y.maximum;
		input->has_abs=true;
	}else if(!capabilities&&
		ioctl(input->fd,EVIOCGABS(ABS_MT_POSITION_X),&x)==0&&
		ioctl(input->fd,EVIOCGABS(ABS_MT_POSITION_Y),&y)==0
	){
		input->abs_x_min=x.minimum;
		input->abs_x_max=x.maximum;
		input->abs_y_min=y.minimum;
		input->abs_y_max=y.maximum;
		input->has_abs=true;
	}
	if(capabilities&&abs_axes){
		input->has_abs=true;
		input->abs_x_min=x.minimum;
		input->abs_x_max=x.maximum;
		input->abs_y_min=y.minimum;
		input->abs_y_max=y.maximum;
	}
	if(!capabilities)input->has_rel=!input->has_abs;
	if(input->has_rel&&!input->has_abs){
		input->pending_x=(int32_t)(width/2U);
		input->pending_y=(int32_t)(height/2U);
	}
	return 0;
}

void aux_lv_evdev_set_key_handler(
	aux_lv_evdev*input,int(*handler)(void*opaque,uint16_t code,int32_t value),void*opaque
){
	if(!input)return;
	input->key_handler=handler;
	input->key_handler_opaque=opaque;
}

void aux_lv_evdev_set_event_handler(
	aux_lv_evdev*input,
	int(*handler)(void*opaque,uint16_t type,uint16_t code,int32_t value),
	void*opaque
){
	if(!input)return;
	input->event_handler=handler;
	input->event_handler_opaque=opaque;
}

void aux_lv_evdev_close(aux_lv_evdev*input){
	if(!input)return;
	if(input->fd>=0)(void)close(input->fd);
	input->fd=-1;
	input->partial_size=0;
	input->key_handler=NULL;
	input->key_handler_opaque=NULL;
	input->event_handler=NULL;
	input->event_handler_opaque=NULL;
}

int aux_lv_evdev_poll(aux_lv_evdev*input,aux_lv_window*window){
	int count=0;
	if(!input||!window||input->fd<0){errno=EINVAL;return -1;}
	for(;;){
		struct input_event event;
		size_t remaining=sizeof(struct input_event)-input->partial_size;
		ssize_t length=read(input->fd,input->partial+input->partial_size,remaining);
		if(length<0){
			if(errno==EINTR)continue;
			if(errno==EAGAIN||errno==EWOULDBLOCK)return count;
			return -1;
		}
		if(!length){errno=EPIPE;return -1;}
		if((size_t)length>remaining){errno=EPROTO;return -1;}
		input->partial_size+=(size_t)length;
		if(input->partial_size<sizeof(struct input_event))continue;
		memcpy(&event,input->partial,sizeof(event));
		if(aux_lv_evdev_handle(input,window,&event)<0)return -1;
		input->partial_size=0;
		count++;
	}
}
