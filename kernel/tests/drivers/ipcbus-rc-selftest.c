/* SPDX-License-Identifier: LGPL-3.0-or-later */
#define TAG "ipcbus-rc-test"
#include<defines.h>
#include<errno.h>
#include<stdint.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<linux/lirc.h>
#include<kernel/core/log.h>
#include<kernel/fs/filesystem.h>
#include<kernel/ipc/ipcbus.h>
#include<kernel/mm/vma.h>
#include<kernel/task/workqueue.h>
#include<kernel/tests/selftest.h>
#include<kernel/tests/ipcbus-wait.h>
#include"../../drivers/interaction/input/remote-control/rc-core.h"

static unsigned passed,failed;
static uint64_t reply[16384];
static size_t reply_len;
static uint8_t request_data[8192]__attribute__((aligned(8)));
static uint8_t property_value[8192];

static bool check(bool good,const char*message){
	if(good)passed++;
	else{failed++;log_error("FAIL: %s",message);}
	return good;
}

static int call(ipcbus_kconn*conn,const char*path,const char*name,
	const void*request,size_t request_len,size_t*out_len){
	int32_t status=0;
	int r=selftest_wait_call(conn,path,name,request,request_len,reply,
		sizeof(reply),out_len,&status,0);
	if(out_len)reply_len=*out_len;
	return r?:status<0?-status:0;
}

static int finish(ipcbus_writer*w,const void**data,size_t*length){
	int r=w->error;
	if(!r)r=ipcbus_writer_finish(w,data,length);
	if(!r&&*length<=sizeof(request_data)){
		memcpy(request_data,*data,*length);
		*data=request_data;
	}else if(!r)r=EMSGSIZE;
	ipcbus_writer_fini(w);
	return r;
}

static int get(const char*path,const char*name,ipcbus_view*out){
	size_t length;
	int r=ipcbus_kproperty_get(path,name,property_value,
		sizeof(property_value),&length,NULL);
	if(r)return r;
	*out=ipcbus_view_root(property_value,length,NULL);
	return 0;
}

static int list_mode(const char*path,const char*name,unsigned kind,
	unsigned*mode){
	ipcbus_writer w;
	const void*data;
	size_t length;
	int r;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"prefix");ipcbus_write_string(&w,path);
	ipcbus_write_map_end(&w);
	if(!(r=finish(&w,&data,&length)))
		r=call(NULL,"/bus","List",data,length,&length);
	if(r)return r;
	ipcbus_view rows=ipcbus_view_root(reply,reply_len,NULL);
	for(size_t i=0;i<ipcbus_view_count(rows);i++){
		ipcbus_view row=ipcbus_view_at(rows,i);
		const char*row_path=ipcbus_view_string(ipcbus_view_get(row,"path"),NULL);
		const char*row_name=ipcbus_view_string(ipcbus_view_get(row,"name"),NULL);
		int64_t row_kind,row_mode;
		if(!row_path||!row_name||strcmp(row_path,path)||
		   strcmp(row_name,name))continue;
		if(!ipcbus_view_int(ipcbus_view_get(row,"kind"),&row_kind)||
		   !ipcbus_view_int(ipcbus_view_get(row,"mode"),&row_mode))return EBADMSG;
		if((unsigned)row_kind!=kind)return ENOENT;
		*mode=(unsigned)row_mode;
		return 0;
	}
	return ENOENT;
}

static int open_session(ipcbus_kconn*conn,const char*path,char*out,
	size_t size,uint64_t*instance){
	ipcbus_writer w;
	const void*data;
	size_t length;
	int64_t number;
	int r;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);ipcbus_write_map_end(&w);
	if((r=finish(&w,&data,&length)))return r;
	if((r=call(conn,path,"Open",data,length,&length)))return r;
	ipcbus_view root=ipcbus_view_root(reply,reply_len,NULL);
	const char*created=ipcbus_view_string(ipcbus_view_get(root,"path"),NULL);
	if(!created||strlen(created)>=size)return ENAMETOOLONG;
	if(!ipcbus_view_int(ipcbus_view_get(root,"instance"),&number)||number<=0)
		return EBADMSG;
	strcpy(out,created);
	if(instance)*instance=(uint64_t)number;
	return 0;
}

static int write_configuration(const char*path,const char*protocol,
	uint32_t carrier,uint32_t duty,uint32_t timeout,const char*receive,
	const char*transmit,uint32_t mask){
	ipcbus_writer w;
	const void*data;
	size_t length;
	int r;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"protocol");ipcbus_write_string(&w,protocol);
	ipcbus_write_key(&w,"carrier_hz");ipcbus_write_int(&w,carrier);
	ipcbus_write_key(&w,"duty_percent");ipcbus_write_int(&w,duty);
	ipcbus_write_key(&w,"timeout_us");ipcbus_write_int(&w,timeout);
	ipcbus_write_key(&w,"receive_mode");ipcbus_write_string(&w,receive);
	ipcbus_write_key(&w,"transmit_mode");ipcbus_write_string(&w,transmit);
	ipcbus_write_key(&w,"transmitter_mask");ipcbus_write_int(&w,mask);
	ipcbus_write_map_end(&w);
	if((r=finish(&w,&data,&length)))return r;
	return ipcbus_kproperty_write(path,"Configuration",data,length,0,NULL);
}

static int transmit(ipcbus_kconn*conn,const char*path,const uint32_t*durations,
	size_t count,int carrier,int duty,size_t*completed){
	ipcbus_writer w;
	const void*data;
	size_t length;
	int r;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"durations_us");ipcbus_write_array_begin(&w);
	for(size_t i=0;i<count;i++)ipcbus_write_int(&w,durations[i]);
	ipcbus_write_array_end(&w);
	if(carrier>=0){
		ipcbus_write_key(&w,"carrier_hz");ipcbus_write_int(&w,carrier);
	}
	if(duty>=0){
		ipcbus_write_key(&w,"duty_percent");ipcbus_write_int(&w,duty);
	}
	ipcbus_write_map_end(&w);
	if((r=finish(&w,&data,&length)))return r;
	if((r=call(conn,path,"Transmit",data,length,&length)))return r;
	int64_t value;
	if(!ipcbus_view_int(ipcbus_view_get(ipcbus_view_root(reply,reply_len,NULL),
	   "completed"),&value))return EBADMSG;
	if(completed)*completed=(size_t)value;
	return 0;
}

static ipcbus_kconn*new_conn(void){
	ipcbus_kconn*conn=NULL;
	return ipcbus_kconn_create(0,&conn)?NULL:conn;
}

typedef struct rc_event{
	int64_t sequence;
	uint64_t timestamp_ns;
	int64_t duration_us;
	int64_t scancode;
	char protocol_copy[32];
	const char*protocol;
	bool pulse;
	bool has_scancode;
}rc_event;

static int recv_event(ipcbus_kconn*conn,rc_event*out){
	for(unsigned attempt=0;attempt<16;attempt++){
		struct ipcbus_recv_ent ent;
		size_t got=0;
		int r=selftest_wait_recv(conn,NULL,0,&ent,1,&got);
		if(r)return r;
		if(!got)return ETIMEDOUT;
		if(ent.type==IPCBUS_MSG_EVENT){
			ipcbus_view view=ipcbus_kconn_value(conn,&ent);
			ipcbus_view scan=ipcbus_view_get(view,"scancode");
			ipcbus_view protocol=ipcbus_view_get(view,"protocol");
			int64_t timestamp,duration;
			size_t protocol_len=0;
			const char*protocol_text;
			bool pulse;
			out->scancode=0;
			out->protocol=NULL;
			out->protocol_copy[0]=0;
			out->has_scancode=scan.at;
			r=!ipcbus_view_int(ipcbus_view_get(view,"sequence"),&out->sequence)||
			   !ipcbus_view_int(ipcbus_view_get(view,"monotonic_ns"),
				&timestamp)||
			   !ipcbus_view_int(ipcbus_view_get(view,"duration_us"),
				&duration)||
			   !ipcbus_view_bool(ipcbus_view_get(view,"pulse"),&pulse)?
				EBADMSG:0;
			if(!r){
				out->timestamp_ns=(uint64_t)timestamp;
				out->duration_us=duration;
				out->pulse=pulse;
				if(scan.at){
					if(!ipcbus_view_int(scan,&out->scancode))r=EBADMSG;
					protocol_text=ipcbus_view_string(protocol,&protocol_len);
					if(!protocol_text||protocol_len>=sizeof(out->protocol_copy))
						r=EBADMSG;
					else{
						memcpy(out->protocol_copy,protocol_text,protocol_len);
						out->protocol_copy[protocol_len]=0;
						out->protocol=out->protocol_copy;
					}
				}
			}
			if(ent.off!=IPCBUS_OFF_NONE){
				uint32_t handle=ent.handle;
				(void)ipcbus_kconn_recv(conn,&handle,1,NULL,0,0,&got);
			}
			return r;
		}
		if(ent.off!=IPCBUS_OFF_NONE){
			uint32_t handle=ent.handle;
			(void)ipcbus_kconn_recv(conn,&handle,1,NULL,0,0,&got);
		}
	}
	return EAGAIN;
}

static uint32_t tx_durations[RC_MAX_DURATIONS];
static size_t tx_count;
static uint32_t tx_carrier,tx_duty;

static int fake_tx(rc_dev*rc,const uint32_t*durations,size_t count){
	(void)rc;
	if(count>ARRAYLEN(tx_durations))return E2BIG;
	memcpy(tx_durations,durations,count*sizeof(*durations));
	tx_count=count;
	return 0;
}

static int fake_carrier(rc_dev*rc,uint32_t carrier){
	(void)rc;
	if(carrier<1000||carrier>500000)return EINVAL;
	tx_carrier=carrier;
	return 0;
}

static int fake_duty(rc_dev*rc,uint32_t duty){
	(void)rc;
	if(!duty||duty>=100)return EINVAL;
	tx_duty=duty;
	return 0;
}

static int fake_mask(rc_dev*rc,uint32_t mask){
	(void)rc;
	if(!mask||mask>3)return EINVAL;
	return 0;
}

static uint8_t reverse8(uint8_t value){
	value=(uint8_t)((value&0xf0U)>>4|(value&0x0fU)<<4);
	value=(uint8_t)((value&0xccU)>>2|(value&0x33U)<<2);
	return (uint8_t)((value&0xaaU)>>1|(value&0x55U)<<1);
}

static void feed_nec(rc_dev*rc,uint8_t address,uint8_t command){
	uint32_t bits=(uint32_t)reverse8(address)<<24|
		(uint32_t)reverse8((uint8_t)~address)<<16|
		(uint32_t)reverse8(command)<<8|
		(uint32_t)reverse8((uint8_t)~command);
	rc_rx_pulse(rc,9000,true);
	rc_rx_pulse(rc,4500,false);
	for(int bit=31;bit>=0;bit--){
		rc_rx_pulse(rc,560,true);
		rc_rx_pulse(rc,(bits>>bit)&1U?1690:560,false);
	}
	rc_rx_pulse(rc,560,true);
	rc_rx_timeout(rc);
	(void)flush_work(&rc->rx_work);
}

typedef struct lirc_file{
	file*fo;
	mm_struct*mm;
	uintn_t base;
}lirc_file;

static int lirc_open(lirc_file*out,rc_dev*rc,unsigned flags){
	char path[64];
	if(snprintf(path,sizeof(path),"/dev/%s",rc->cdev_name)>=(int)sizeof(path))
		return ENAMETOOLONG;
	memzero(out,sizeof(*out));
	if(!(out->mm=mm_new()))return ENOMEM;
	out->base=0x20000000;
	if(mm_map_area(out->mm,out->base,4096,VM_READ|VM_WRITE,
	   VM_PRIVATE|VM_ANON,NULL,0)!=0)return ENOMEM;
	return file_open(NULL,&out->fo,path,flags);
}

static int lirc_ioctl(lirc_file*file,uint64_t action,uint32_t*argument){
	intn_t result=0;
	int r;
	if(argument&&mm_write_user(file->mm,file->base,argument,sizeof(*argument)))
		return EFAULT;
	r=file_ioctl(file->fo,action,file->base,file->mm,&result);
	if(!r&&argument&&mm_copy_from_user(file->mm,argument,file->base,
	   sizeof(*argument)))return EFAULT;
	return r;
}

static int rc_selftest(void){
	static rc_dev rc;
	ipcbus_kconn*conn=NULL,*other=NULL;
	ipcbus_ksub*subscription=NULL;
	static char path[128],session[160];
	uint64_t instance=0;
	ipcbus_view value;
	unsigned mode;
	passed=failed=0;
	memzero(&rc,sizeof(rc));
	rc=(rc_dev){
		.device_name="selftest IR",
		.driver_name="selftest-rc",
		.tx_ir=fake_tx,
		.set_tx_carrier=fake_carrier,
		.set_tx_duty_cycle=fake_duty,
		.set_tx_mask=fake_mask,
		.protocols=RC_PROTOCOL_MASK(RC_PROTO_NEC),
		.can_receive=true,
	};
	if(!check(!rc_register_device(&rc),"register the synthetic IR device"))
		goto out;
	if(!check(!rc_ipcbus_path(&rc,path,sizeof(path)),
	   "the IR device has a canonical object path"))goto out;
	check(!list_mode(path,"Info",IPCBUS_OBJ_PROPERTY,&mode)&&mode==0444,
		"Info is public metadata");
	check(!list_mode(path,"Configuration",IPCBUS_OBJ_PROPERTY,&mode)&&
		mode==0640,"Configuration needs input authority");
	check(!list_mode(path,"Open",IPCBUS_OBJ_METHOD,&mode)&&mode==0700,
		"Open requires raw input authority");
	if(!check(!get(path,"Info",&value),"read the IR Info property"))goto out;
	check(!strcmp(ipcbus_view_string(ipcbus_view_get(value,"name"),NULL),
		"selftest IR"),"Info carries the device name");
	{
		bool receive=false,transmit=false;
		check(ipcbus_view_bool(ipcbus_view_get(value,"can_receive"),
			&receive)&&ipcbus_view_bool(ipcbus_view_get(value,
			"can_transmit"),&transmit)&&receive&&transmit,
			"Info reports both directions");
	}
	check(!get(path,"Configuration",&value),
		"read the initial Configuration");
	check(!strcmp(ipcbus_view_string(ipcbus_view_get(value,"protocol"),NULL),
		"raw")&&!strcmp(ipcbus_view_string(
		ipcbus_view_get(value,"receive_mode"),NULL),"raw"),
		"the default configuration is raw receive");
	conn=new_conn();
	if(!check(conn,"create an ipcbus connection"))goto out;
	if(!check(!open_session(conn,path,session,sizeof(session),&instance),
	   "open a transmit session"))goto out;
	if(!check(!ipcbus_kconn_subscribe(conn,session,"Events",2,&subscription),
	   "subscribe to the private event channel"))goto out;
	check(!list_mode(session,"Events",IPCBUS_OBJ_CHANNEL,&mode)&&mode==0400,
		"session events are private");
	check(!list_mode(session,"Transmit",IPCBUS_OBJ_METHOD,&mode)&&mode==0700,
		"Transmit needs the session grant");
	{
		static const uint32_t pulses[]={9000,4500,560,1690,560,560};
		size_t completed=0;
		check(!transmit(conn,session,pulses,ARRAYLEN(pulses),40000,45,
			&completed)&&completed==ARRAYLEN(pulses)&&
			tx_count==ARRAYLEN(pulses)&&
			!memcmp(tx_durations,pulses,sizeof(pulses))&&
			tx_carrier==40000&&tx_duty==45,
			"Transmit sends the validated pulse train once");
		check(transmit(conn,session,pulses,5,40000,45,NULL)==EINVAL,
			"an odd pulse count is refused");
		static const uint32_t zero[]={9000,0};
		check(transmit(conn,session,zero,2,40000,45,NULL)==EINVAL,
			"a zero pulse is refused");
		check(transmit(conn,session,pulses,ARRAYLEN(pulses),600000,45,NULL)==
			EINVAL,"an out-of-range carrier is refused");
		check(transmit(conn,session,pulses,ARRAYLEN(pulses),40000,100,NULL)==
			EINVAL,"an out-of-range duty cycle is refused");
	}
	other=new_conn();
	if(!check(other,"create a second bus connection"))goto out;
	{
		static const uint32_t pulses[]={1000,500};
		check(transmit(other,session,pulses,2,-1,-1,NULL)==EACCES||
			transmit(other,session,pulses,2,-1,-1,NULL)==ENOENT,
			"another bus cannot transmit through the private session");
	}
	check(!write_configuration(path,"nec",38000,50,125000,"raw","pulse",1),
		"Configuration accepts a valid reviewed write");
	check(write_configuration(path,"nec",38000,100,125000,"raw","pulse",1)==
		EINVAL,"Configuration refuses duty 100");
	check(write_configuration(path,"nec",0,50,125000,"raw","pulse",1)==
		EINVAL,"Configuration refuses a zero carrier");
	check(write_configuration(path,"rc5",38000,50,125000,"raw","pulse",1)==
		EINVAL,"Configuration refuses an unknown protocol");
	check(write_configuration(path,"nec",38000,50,125000,"scancode","pulse",1)==0,
		"Configuration selects scancode receive");
	feed_nec(&rc,0x04,0x08);
	{
		rc_event event;
		check(!recv_event(conn,&event)&&event.has_scancode&&
			event.scancode==0x0408&&event.protocol&&
			!strcmp(event.protocol,"nec")&&event.duration_us>0,
			"scancode mode reports the NEC address and command");
	}
	{
		lirc_file file;
		uint32_t features=0,send_mode=0,rec_mode=0;
		if(!check(!lirc_open(&file,&rc,FILE_READ|FILE_WRITE),
		   "open the LIRC character device"))goto out;
		check(!lirc_ioctl(&file,LIRC_GET_FEATURES,&features)&&
			(features&LIRC_CAN_REC_MODE2)&&
			(features&LIRC_CAN_REC_SCANCODE)&&
			(features&LIRC_CAN_SEND_PULSE),
			"LIRC features match the receive and transmit engine");
		check(!lirc_ioctl(&file,LIRC_GET_SEND_MODE,&send_mode)&&
			send_mode==LIRC_MODE_PULSE,"LIRC reports raw transmit mode");
		check(!lirc_ioctl(&file,LIRC_GET_REC_MODE,&rec_mode)&&
			rec_mode==LIRC_MODE_SCANCODE,
			"LIRC shares the selected receive mode");
		{
			uint32_t raw_mode=LIRC_MODE_MODE2;
			check(!lirc_ioctl(&file,LIRC_SET_REC_MODE,&raw_mode)&&
				rc.receive_mode==LIRC_MODE_MODE2,
				"LIRC switches the shared receive mode");
		}
		{
			static const uint32_t pulses[]={9000,4500,560,560};
			size_t done=0,written=0;
			feed_nec(&rc,0x04,0x08);
			check(!file_read(file.fo,tx_durations,sizeof(tx_durations),
			   &done)&&done>=4*sizeof(uint32_t)&&
			   LIRC_IS_PULSE(tx_durations[0])&&
			   LIRC_VALUE(tx_durations[0])==9000,
			   "LIRC read returns the raw pulse train");
			memzero(tx_durations,sizeof(tx_durations));
			check(!file_write(file.fo,pulses,sizeof(pulses),&written)&&
				written==sizeof(pulses)&&tx_count==ARRAYLEN(pulses)&&
				!memcmp(tx_durations,pulses,sizeof(pulses)),
				"LIRC write uses the same transmitter");
		}
		{
			uint32_t scan_mode=LIRC_MODE_SCANCODE;
			struct lirc_scancode scan;
			size_t done=0;
			check(!lirc_ioctl(&file,LIRC_SET_REC_MODE,&scan_mode),
				"LIRC selects scancode reads");
			feed_nec(&rc,0x04,0x08);
			check(!file_read(file.fo,&scan,sizeof(scan),&done)&&
				done==sizeof(scan)&&scan.scancode==0x0408&&
				scan.rc_proto==RC_PROTO_NEC,
				"LIRC read returns the decoded scancode");
		}
		file_unref(file.fo);
		mm_unref(file.mm);
	}
	{
		ipcbus_writer w;
		const void*data;
		size_t length;
		ipcbus_writer_init(&w,NULL,0);
		ipcbus_write_map_begin(&w);ipcbus_write_map_end(&w);
		check(!(length=0)&&!finish(&w,&data,&length)&&
			!call(conn,session,"Close",data,length,&length),
			"Close ends the transmit session");
	}
	{
		static const uint32_t pulses[]={1000,500};
		int r=transmit(conn,session,pulses,2,-1,-1,NULL);
		check(r==ENOENT||r==ESTALE,
			"a closed session rejects further transmit");
	}
	rc_unregister_device(&rc);
	check(get(path,"Info",&value)==ENOENT,
		"device removal withdraws the IR object");
	{
		static const uint32_t pulses[]={1000,500};
		int r=transmit(conn,session,pulses,2,-1,-1,NULL);
		check(r==ENOENT||r==ESTALE,
			"device removal closes the transmit session");
	}
out:
	if(subscription)ipcbus_ksub_destroy(subscription);
	if(other)ipcbus_kconn_destroy(other);
	if(conn)ipcbus_kconn_destroy(conn);
	log_info("IPCBUS RC self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(ipcbus_rc_objects,"ipcbus-rc",
	"IPCBUS remote-control objects, LIRC and decoder",
	rc_selftest,SELFTEST_DEFAULT);
