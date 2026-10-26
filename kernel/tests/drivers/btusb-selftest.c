/* SPDX-License-Identifier: GPL-2.0-only */
#define TAG "btusb-test"
#include<kernel/bluetooth/btusb.h>
#include<kernel/bluetooth/l2cap.h>
#include<kernel/bluetooth/hci_vhci.h>
#include<kernel/task/wait-event.h>
#include<kernel/tests/selftest.h>

struct usb_model{
	usb_hcd hcd;
	spinlock lock;
	wait_queue available;
	uint8_t queue[4096];
	unsigned head,tail,commands,vendor_reads;
	unsigned resets,pause_after;
	bool pause;
	bool qca;
	unsigned download_size,downloaded,download_segments;
	bool dfu,short_transfer,corrupt;
};
static unsigned passed,failed;
static bool check(bool ok,const char*text){if(ok)passed++;else failed++,log_error("FAIL: %s",text);return ok;}

static void enqueue(struct usb_model*m,uint8_t event,const uint8_t*data,unsigned len){
	uintn_t flags=spinlock_lock_irqsave(&m->lock);
	m->queue[m->head++%sizeof(m->queue)]=event;m->queue[m->head++%sizeof(m->queue)]=len;
	for(unsigned i=0;i<len;i++)m->queue[m->head++%sizeof(m->queue)]=data[i];
	spinlock_unlock_irqrestore(&m->lock,flags);wait_queue_wake_all(&m->available);
}

static int copy(usb_urb*urb,const void*data,unsigned len){
	urb->actual_length=MIN(len,urb->transfer_buffer_length);memcpy(urb->transfer_buffer,data,urb->actual_length);return 0;
}

static int command(struct usb_model*m,usb_urb*urb){
	const uint8_t*p=urb->transfer_buffer;
	if(urb->transfer_buffer_length<3||p[2]!=urb->transfer_buffer_length-3)return EPROTO;
	unsigned op=bt_get_le16(p),len=1;
	uint8_t packet[20]={1,op,op>>8,0};
	m->commands++;
	if(op==HCI_OP_RESET){
		uintn_t flags=spinlock_lock_irqsave(&m->lock);m->resets++;m->pause=false;spinlock_unlock_irqrestore(&m->lock,flags);
		wait_queue_wake_all(&m->available);
	}
	switch(op){
		case HCI_OP_READ_LOCAL_VERSION:len=9;packet[4]=12;break;
		case HCI_OP_READ_LOCAL_FEATURES:len=9;packet[8]=0x40;break;
		case HCI_OP_LE_READ_LOCAL_FEATURES:len=9;break;
		case HCI_OP_READ_BUFFER_SIZE:len=8;bt_put_le16(packet+4,1021);bt_put_le16(packet+7,8);break;
		case HCI_OP_LE_READ_BUFFER_SIZE:len=4;bt_put_le16(packet+4,251);packet[6]=8;break;
		case HCI_OP_READ_BD_ADDR:len=7;memcpy(packet+4,"\x66\x55\x44\x33\x22\x11",6);break;
		default:break;
	}
	enqueue(m,HCI_EV_CMD_COMPLETE,packet,len+3);urb->actual_length=urb->transfer_buffer_length;return 0;
}

static int submit(usb_hcd*hcd,usb_urb*urb){
	struct usb_model*m=hcd->data;
	if(urb->type==USB_TRANSFER_CONTROL){
		usb_ctrlrequest*s=&urb->setup_packet;
		if((s->bRequestType&0x60)==USB_TYPE_CLASS)return command(m,urb);
		if((s->bRequestType&0x60)==USB_TYPE_VENDOR){
			if(!(s->bRequestType&USB_DIR_IN)&&s->bRequest==1){
				m->dfu=true;m->downloaded=urb->transfer_buffer_length;m->download_segments=0;
				for(unsigned i=0;i<urb->transfer_buffer_length;i++)if(((uint8_t*)urb->transfer_buffer)[i]!=(uint8_t)i)m->corrupt=true;
				urb->actual_length=urb->transfer_buffer_length;return 0;
			}
			m->vendor_reads++;
			uint8_t version[20]={0x02,3};
			if(s->bRequest==9)return copy(urb,version,20);
			if(s->bRequest==5){uint8_t status=0xc0;return copy(urb,&status,1);}
			return EPIPE;
		}
		if(s->bRequest==USB_REQ_GET_DESCRIPTOR){
			unsigned type=usb_get_le16(&s->wValue)>>8;
			if(type==USB_DT_DEVICE){
				uint8_t device[]={18,USB_DT_DEVICE,0,2,0xe0,1,1,64,0x34,0x12,1,0xb0,0,1,0,0,0,1};
				if(m->qca){device[8]=0xf3;device[9]=0x0c;}
				return copy(urb,device,sizeof(device));
			}
			if(type==USB_DT_CONFIG){
				const uint8_t config[]={9,USB_DT_CONFIG,39,0,1,1,0,0x80,50,9,USB_DT_INTERFACE,0,0,3,0xe0,1,1,0,
					7,USB_DT_ENDPOINT,0x81,USB_ENDPOINT_XFER_INT,16,0,1,
					7,USB_DT_ENDPOINT,2,USB_ENDPOINT_XFER_BULK,64,0,0,
					7,USB_DT_ENDPOINT,0x82,USB_ENDPOINT_XFER_BULK,64,0,0};
				return copy(urb,config,sizeof(config));
			}
			return EPIPE;
		}
		urb->actual_length=urb->transfer_buffer_length;return 0;
	}
	if(urb->endpoint_address==2){
		if(m->dfu){
			for(unsigned i=0;i<urb->transfer_buffer_length;i++)if(((uint8_t*)urb->transfer_buffer)[i]!=(uint8_t)(m->downloaded+i))m->corrupt=true;
			m->downloaded+=urb->transfer_buffer_length;m->download_segments++;
			urb->actual_length=urb->transfer_buffer_length-(m->short_transfer?1:0);
			if(m->downloaded>=m->download_size)m->dfu=false;
			return 0;
		}
		if(urb->transfer_buffer_length<4)return EPROTO;
		uint16_t handle=bt_get_le16(urb->transfer_buffer)&0x0fff;
		uint8_t count[]={1,handle,handle>>8,1,0};enqueue(m,0x13,count,5);
		urb->actual_length=urb->transfer_buffer_length;return 0;
	}
	int r=wait_event_timeout(&m->available,usb_urb_cancelled(urb)||(urb->endpoint_address==0x81&&
		__atomic_load_n(&m->head,__ATOMIC_ACQUIRE)!=__atomic_load_n(&m->tail,__ATOMIC_ACQUIRE)&&
		(!__atomic_load_n(&m->pause,__ATOMIC_ACQUIRE)||__atomic_load_n(&m->tail,__ATOMIC_ACQUIRE)<m->pause_after)),100);
	if(usb_urb_cancelled(urb))return ECANCELED;
	if(r)return r;
	uintn_t flags=spinlock_lock_irqsave(&m->lock);
	unsigned len=MIN(MIN(m->head-m->tail,3U),urb->transfer_buffer_length);
	for(unsigned i=0;i<len;i++)((uint8_t*)urb->transfer_buffer)[i]=m->queue[m->tail++%sizeof(m->queue)];
	urb->actual_length=len;spinlock_unlock_irqrestore(&m->lock,flags);wait_queue_wake_all(&m->available);return 0;
}

static int start(usb_hcd*hcd){(void)hcd;return 0;}
static int reset(usb_hcd*hcd,usb_device*dev){(void)hcd;(void)dev;return 0;}
static const usb_hcd_ops hcd_ops={.start=start,.submit_urb=submit,.reset_device=reset,.parallel_urbs=true};

static void test_transport(bool qca){
	struct usb_model*m=zalloc(sizeof(*m));
	usb_device*device=NULL,*held=NULL;
	if(!check(m!=NULL,"allocate a USB Bluetooth host model"))return;
	m->qca=qca;spinlock_init(&m->lock);m->available=(wait_queue)wait_queue_initiator("btusb-model");
	m->hcd.ops=&hcd_ops;m->hcd.data=m;m->hcd.bus.busnum=-1;
	strlcpy(m->hcd.bus.name,"btusb-selftest",sizeof(m->hcd.bus.name));
	if(!check(!usb_register_hcd(&m->hcd),"register the native USB host fixture"))goto done;
	if(!check(!usb_enumerate_device(&m->hcd,NULL,1,USB_SPEED_FULL,&device)&&device,
		"enumeration binds the actual generic Bluetooth USB driver"))goto done;
	held=usb_get_device(device);
	struct hci_dev*hdev=btusb_hdev(usb_find_interface(device,0));
	if(!check(hdev!=NULL,"USB interface publishes an HCI management controller"))goto done;
	if(!check(!hci_set_powered(hdev,true),"initialize HCI over USB control and fragmented interrupt transfers"))goto done;
	check(hdev->bdaddr.b[0]==0x66&&hdev->bdaddr.b[5]==0x11&&m->commands>=10,
		"USB events reassemble and return controller address and buffers");
	check(m->vendor_reads==(qca?3U:0U),"QCA setup validates ROM and already-installed patch/NVM status");
	if(qca){
		uint8_t*payload=malloc(4128);
		if(check(payload!=NULL,"allocate synthetic USB firmware transfer data")){
			for(unsigned i=0;i<4128;i++)payload[i]=i;
			firmware fw={.data=payload,.size=4128};m->download_size=4128;
			check(!btusb_qca_send_firmware(hdev,&fw,28)&&m->downloaded==4128&&m->download_segments==2&&!m->corrupt,
				"QCA firmware header and two bounded bulk segments preserve every synthetic byte");
			m->short_transfer=true;
			check(btusb_qca_send_firmware(hdev,&fw,28)==EIO,"QCA firmware download propagates a short USB bulk transfer");
			m->dfu=m->short_transfer=false;free(payload);
		}
	}
	bdaddr_t addr={{1,2,3,4,5,6}};
	if(!hci_conn_complete(hdev,11,&addr,false)){
		struct hci_conn*conn=hci_conn_lookup_handle(hdev,11);
		uint8_t pdu[]={0,0,4,0};
		check(conn&&!hci_send_acl(conn,pdu,4),"ACL output uses the USB bulk endpoint");
		flush_work(&hdev->acl_work);hci_conn_put(conn);
	}
	check(!wait_event_timeout(&m->available,__atomic_load_n(&m->head,__ATOMIC_ACQUIRE)==
		__atomic_load_n(&m->tail,__ATOMIC_ACQUIRE),1000),"drain earlier USB events before the shutdown boundary");
	uintn_t flags=spinlock_lock_irqsave(&m->lock);
	m->pause_after=m->head+6;m->pause=true;unsigned resets=m->resets;
	spinlock_unlock_irqrestore(&m->lock,flags);
	uint8_t credit[]={1,11,0,0,0};enqueue(m,0x13,credit,sizeof(credit));
	check(!wait_event_timeout(&m->available,__atomic_load_n(&m->tail,__ATOMIC_ACQUIRE)==m->pause_after,1000),
		"hold the final byte of a fragmented event across power-off");
	int off=hci_set_powered(hdev,false);
	if(off)log_error("USB close error: %d",off);
	check(!off,"power-off poisons and joins both USB receive workers");
	check(m->resets==resets+1&&m->head==m->tail,"controller reset drains the final event before stream teardown");
	int on=hci_set_powered(hdev,true);
	if(on)log_error("USB reopen error: %d",on);
	check(!on,"USB transport reopens after fragmented event shutdown");
	off=hci_set_powered(hdev,false);
	if(off)log_error("USB second close error: %d",off);
	check(!off,"reopened USB receive workers close cleanly");
done:
	if(m->hcd.bus.registered)check(!usb_unregister_hcd(&m->hcd),"disconnect removes HCI before releasing USB resources");
	if(held)usb_put_device(held);
	free(m);
}

static int btusb_selftest(void){
	passed=failed=0;
	uint8_t patch[28]={0};bt_put_le16(patch+18,0x302);bt_put_le16(patch+20,2);
	check(!btusb_qca_check_patch(patch,28,0x302,2,28,16),"QCA USB accepts matching ROM and a recoverable equal patch version");
	check(btusb_qca_check_patch(patch,27,0x302,1,28,16)==EINVAL,"QCA USB rejects truncated headers");
	check(btusb_qca_check_patch(patch,28,0x301,1,28,16)==EINVAL,"QCA USB rejects incompatible ROM firmware");
	check(btusb_qca_check_patch(patch,28,0x302,3,28,16)==EINVAL,"QCA USB rejects patch downgrades");
	test_transport(false);test_transport(true);
	log_info("Bluetooth USB self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}
REGISTER_DRIVER_SELFTEST(btusb,"btusb","Bluetooth generic and QCA USB",btusb_selftest,SELFTEST_DEFAULT);
