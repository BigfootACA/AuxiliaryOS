/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * A USB mass storage disk pulled out in the middle of a command, at each
 * transfer of the Bulk-Only Transport, with the disk open and not: the
 * host driver on an in-memory controller and device.
 */
#define TAG "usb-unplug-test"
#include<defines.h>
#include<errno.h>
#include<stdlib.h>
#include<stdio.h>
#include<string.h>
#include<kernel/core/log.h>
#include<kernel/fs/filesystem.h>
#include<kernel/storage/scsi.h>
#include<kernel/task/sync.h>
#include<kernel/task/task.h>
#include<kernel/task/task-api.h>
#include<kernel/tests/selftest.h>
#include<kernel/usb/usb.h>

extern scsi_host*usb_storage_test_host(usb_interface*interface);

#define BLOCKS 2048U
#define EP_IN 0x81U
#define EP_OUT 0x02U

typedef enum stage{STAGE_NONE,STAGE_CBW,STAGE_DATA,STAGE_CSW,STAGE_CLEAR,STAGE_RESET}stage;

typedef struct fake{
	usb_hcd hcd;
	uint8_t address;
	/* The command in progress: what is left of its data, then its status. */
	uint8_t opcode,status;
	uint32_t tag,wanted,residue;
	bool in_data,in_status;
	stage armed;
	/* The unplug comes between this transfer and the driver's next, not during it. */
	bool late,pending;
	bool cancelled;
	completion reached;
}fake;

static unsigned passed,failed;

static void check(bool ok,const char*what){
	if(ok)passed++;
	else failed++,log_error("FAIL: %s",what);
}

static const uint8_t device_descriptor[]={18,USB_DT_DEVICE,0x00,0x02,0,0,0,64,0x34,0x12,0x78,0x56,0x00,0x01,0,0,0,1};
static const uint8_t config_descriptor[]={
	9,USB_DT_CONFIG,32,0,1,1,0,USB_CONFIG_ATT_ONE,50,
	9,USB_DT_INTERFACE,0,0,2,USB_CLASS_MASS_STORAGE,0x06,0x50,0,
	7,USB_DT_ENDPOINT,EP_IN,USB_ENDPOINT_XFER_BULK,0,2,0,
	7,USB_DT_ENDPOINT,EP_OUT,USB_ENDPOINT_XFER_BULK,0,2,0,
};

static int give(usb_urb*urb,const void*data,size_t len){
	size_t n=MIN(len,urb->transfer_buffer_length);
	if(n)memcpy(urb->transfer_buffer,data,n);
	urb->actual_length=n;
	return 0;
}

/* The unplug lands here: the transfer ends when it is cancelled, or completes after a while. */
static bool unplug_here(fake*f,usb_urb*urb,stage at){
	if(f->armed!=at)return false;
	f->armed=STAGE_NONE;
	if(f->late){
		f->pending=true;
		return false;
	}
	complete(&f->reached);
	for(unsigned i=0;i<200U;i++){
		if(usb_urb_cancelled(urb)){
			f->cancelled=true;
			return true;
		}
		task_msleep(1);
	}
	return false;
}

/* The transfer is over and uncounted: hold the driver there while the disconnect takes the interface. */
static void transfer_done(void*private,const char*event,usb_urb*urb){
	fake*f=private;
	(void)urb;
	if(strcmp(event,"usb_test_submit_done")||!__atomic_exchange_n(&f->pending,false,__ATOMIC_ACQ_REL))return;
	complete(&f->reached);
	task_msleep(200);
}

static int control(fake*f,usb_urb*urb){
	usb_ctrlrequest*setup=&urb->setup_packet;
	uint16_t value=usb_get_le16(&setup->wValue);
	if((setup->bRequestType&USB_TYPE_MASK)==USB_TYPE_CLASS){
		if(setup->bRequest==0xfeU){
			static const uint8_t none;
			return give(urb,&none,1);
		}
		return unplug_here(f,urb,STAGE_RESET)?ECANCELED:0;
	}
	switch(setup->bRequest){
		case USB_REQ_GET_DESCRIPTOR:
			if(value>>8==USB_DT_DEVICE)return give(urb,device_descriptor,sizeof(device_descriptor));
			if(value>>8==USB_DT_CONFIG)return give(urb,config_descriptor,sizeof(config_descriptor));
			return EPIPE;
		case USB_REQ_SET_ADDRESS:f->address=(uint8_t)value;return 0;
		case USB_REQ_SET_CONFIGURATION:return 0;
		case USB_REQ_CLEAR_FEATURE:return unplug_here(f,urb,STAGE_CLEAR)?ECANCELED:0;
		default:return EPIPE;
	}
}

static void command(fake*f,const uint8_t*cbw){
	f->tag=usb_get_le32(cbw+4);
	f->wanted=usb_get_le32(cbw+8);
	f->opcode=cbw[15];
	f->status=0;
	f->residue=0;
	f->in_data=f->wanted&&(cbw[12]&0x80U);
	f->in_status=!f->wanted;
}

static int reply(fake*f,usb_urb*urb){
	uint8_t data[36]={0};
	size_t len=0;
	switch(f->opcode){
		case 0x12:
			len=36;
			data[1]=0x80,data[2]=5,data[3]=2,data[4]=31;
			memcpy(data+8,"TEST    UNPLUG DISK     1.0 ",28);
			break;
		case 0x25:
			len=8;
			data[2]=(uint8_t)((BLOCKS-1U)>>8),data[3]=(uint8_t)(BLOCKS-1U),data[6]=2;
			break;
		case 0x1a:len=4;data[0]=3;break;
		case 0x5a:len=8;data[1]=6;break;
		case 0x03:len=18;data[0]=0x70,data[2]=5,data[7]=10,data[12]=0x20;break;
		case 0x28:
			memset(urb->transfer_buffer,0x5a,urb->transfer_buffer_length);
			urb->actual_length=urb->transfer_buffer_length;
			return 0;
		default:f->status=1;break;
	}
	if(f->opcode==0x12&&f->wanted>36U)f->residue=f->wanted-36U;
	return give(urb,data,len);
}

static int bulk(fake*f,usb_urb*urb){
	bool reading=f->opcode==0x28;
	if(urb->endpoint_address==EP_OUT){
		if(urb->transfer_buffer_length==31U&&usb_get_le32(urb->transfer_buffer)==0x43425355U){
			command(f,urb->transfer_buffer);
			reading=f->opcode==0x28;
			if(reading&&unplug_here(f,urb,STAGE_CBW))return ECANCELED;
		}else f->in_status=true;
		urb->actual_length=urb->transfer_buffer_length;
		return 0;
	}
	if(f->in_data){
		f->in_data=false,f->in_status=true;
		if(reading){
			if(unplug_here(f,urb,STAGE_DATA))return ECANCELED;
			/* A stall here has the driver clear the halt. */
			if(f->armed==STAGE_CLEAR)return EPIPE;
		}
		return reply(f,urb);
	}
	if(!f->in_status)return EPIPE;
	uint8_t csw[13];
	bool garbled=false;
	if(reading){
		bool stall=f->armed==STAGE_CSW;
		if(unplug_here(f,urb,STAGE_CSW))return ECANCELED;
		/* Stalled after the unplug: the driver goes on to clear the halt. */
		if(stall)return EPIPE;
		/* A wrong signature has the driver reset the device. */
		garbled=f->armed==STAGE_RESET;
	}
	f->in_status=false;
	uint32_t words[3]={usb_cpu_to_le32(garbled?0U:0x53425355U),usb_cpu_to_le32(f->tag),usb_cpu_to_le32(f->residue)};
	memcpy(csw,words,sizeof(words));
	csw[12]=f->status;
	return give(urb,csw,sizeof(csw));
}

static int fake_submit(usb_hcd*hcd,usb_urb*urb){
	fake*f=hcd->data;
	if(urb->type==USB_TRANSFER_CONTROL)return control(f,urb);
	return urb->type==USB_TRANSFER_BULK?bulk(f,urb):ENOTSUP;
}

static int fake_start(usb_hcd*hcd){(void)hcd;return 0;}
static void fake_stop(usb_hcd*hcd){(void)hcd;}

static int fake_reset(usb_hcd*hcd,usb_device*udev){
	(void)hcd;
	if(!udev->hcd_data&&!(udev->hcd_data=malloc(1)))return ENOMEM;
	return 0;
}

static void fake_free_device(usb_hcd*hcd,usb_device*udev){
	(void)hcd;
	if(!udev||!udev->hcd_data)return;
	free(udev->hcd_data),udev->hcd_data=NULL;
}

static const usb_hcd_ops fake_ops={
	.start=fake_start,.stop=fake_stop,.submit_urb=fake_submit,.reset_device=fake_reset,.free_device=fake_free_device,
};

typedef struct reader{
	scsi_device*device;
	uint8_t*buffer;
	int result;
	completion done;
}reader;

static int read_block(scsi_device*d,uint8_t*buffer){
	static const uint8_t cdb[10]={0x28,0,0,0,0,64,0,0,1,0};
	return scsi_execute(d,cdb,sizeof(cdb),SCSI_DATA_FROM_DEVICE,buffer,512,NULL);
}

static int read_task(void*arg){
	reader*r=arg;
	r->result=read_block(r->device,r->buffer);
	complete(&r->done);
	return 0;
}

/*
 * Late: the transfer completes, and the disconnect runs before the driver's
 * next one, which the unplug path's wait for submitters allows.
 */
static void unplug_case(stage at,bool open,bool late){
	static fake f;
	static reader r;
	usb_device*udev=NULL,*held=NULL;
	scsi_host*host;
	file*disk=NULL;
	uint8_t*buffer=malloc(512);
	memzero(&f,sizeof(f));
	completion_init(&f.reached,"unplug-reached");
	completion_init(&r.done,"unplug-read");
	strlcpy(f.hcd.bus.name,"usb-unplug",sizeof(f.hcd.bus.name));
	f.hcd.bus.busnum=-1,f.hcd.ops=&fake_ops,f.hcd.data=&f;
	if(!buffer||usb_register_hcd(&f.hcd)){
		check(false,"set up the controller");
		free(buffer);
		return;
	}
	if(usb_enumerate_device(&f.hcd,NULL,1,USB_SPEED_HIGH,&udev)||!udev||
		!(host=usb_storage_test_host(&udev->interfaces[0]))||!host->devices){
		check(false,"the disk appears");
		goto out;
	}
	r=(reader){.device=host->devices,.buffer=buffer,.done=r.done};
	if(open){
		char path[64];
		snprintf(path,sizeof(path),"/dev/%s",host->devices->disk.name);
		check(!file_open(NULL,&disk,path,FILE_READ)&&disk,"open the disk");
	}
	check(!read_block(r.device,buffer)&&buffer[0]==0x5a,"a read works while plugged in");
	f.late=late;
	if(late&&usb_test_event_register(transfer_done,&f)){
		check(false,"watch transfers end");
		goto out;
	}
	f.armed=at;
	task*t=task_create_kernel("unplug-read",read_task,&r);
	if(!t||task_start(t)||wait_for_completion_timeout(&f.reached,5000)){
		check(false,"the read reaches the transfer");
		goto out;
	}
	/* Ours, to see what the driver keeps of the device. */
	held=usb_get_device(udev);
	check(held&&!usb_unregister_device(udev),late?"unplug between two transfers":"unplug in the middle of the transfer");
	udev=NULL;
	bool back=!wait_for_completion_timeout(&r.done,5000);
	check(back&&r.result,"the command in flight fails");
	/* A clear-halt is the core's own request: nothing of the driver's to cancel. */
	if(at!=STAGE_CLEAR&&!late)check(f.cancelled,"the transfer in flight is cancelled, not waited out");
	if(back&&disk){
		check(read_block(r.device,buffer)==ENODEV,"a command on the disk still open fails with ENODEV");
		check(held&&__atomic_load_n(&held->users,__ATOMIC_ACQUIRE)>1U,"the open disk keeps the device");
	}
out:
	if(disk)file_unref(disk);
	if(late)(void)usb_test_event_unregister_all();
	if(udev)(void)usb_unregister_device(udev);
	if(held){
		/* The device is gone from its bus: only our reference is left. */
		for(unsigned i=0;i<1000U&&__atomic_load_n(&held->users,__ATOMIC_ACQUIRE)>1U;i++)task_msleep(10);
		check(__atomic_load_n(&held->users,__ATOMIC_ACQUIRE)==1U,"the device is released once the disk is closed");
		usb_put_device(held);
	}
	check(!usb_unregister_hcd(&f.hcd),"remove the controller");
	free(buffer);
}

static int unplug_at(stage at){
	passed=failed=0;
	for(unsigned i=0;i<4;i++)unplug_case(at,i&1U,i&2U);
	log_info("usb storage unplug: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

#define UNPLUG(_name,_stage,_at) \
	static int unplug_##_name(void){return unplug_at(_stage);} \
	REGISTER_DRIVER_SELFTEST(usb_unplug_##_name,"usb-storage-unplug-" #_name,"USB disk unplugged " _at, \
		unplug_##_name,SELFTEST_DEFAULT)

UNPLUG(cbw,STAGE_CBW,"in the command transfer");
UNPLUG(data,STAGE_DATA,"in the data transfer");
UNPLUG(csw,STAGE_CSW,"in the status transfer");
UNPLUG(clear,STAGE_CLEAR,"in a clear-halt");
UNPLUG(reset,STAGE_RESET,"in a reset");
