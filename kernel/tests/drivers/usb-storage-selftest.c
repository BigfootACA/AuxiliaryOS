/* SPDX-License-Identifier: LGPL-3.0-or-later */
#define TAG "usb-storage-test"
#include<kernel/tests/ipcbus-wait.h>
#include<errno.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/core/log.h>
#include<kernel/tests/selftest.h>
#include<kernel/usb/usb.h>
#include"../../drivers/storage/scsi/usb-uas/uas-protocol.h"
#include"../../drivers/usb/gadget/storage/storage.h"

#define STORAGE_TEST_IMAGE_SIZE (STORAGE_UAS_READ_BUFFER + 512U)

static unsigned passed,failed;
extern usb_driver uas_driver;

static void check(bool ok,const char*what){
	if(ok)passed++,log_debug("pass: %s",what);
	else failed++,log_error("FAIL: %s",what);
}

typedef struct storage_test_ep{
	usb_ep ep;
	usb_request*pending;
	usb_request*waiting[STORAGE_TAGS*2];
	unsigned count;
	completion ready;
	completion halted;
	spinlock lock;
	bool stuck;
}storage_test_ep;

typedef struct storage_test_port{
	usb_gadget gadget;
	usb_function function;
	storage_test_ep eps[4];
}storage_test_port;

static int test_enable(usb_ep*ep,const usb_endpoint_descriptor*desc,
	const usb_ss_endpoint_comp_descriptor*comp){
	(void)ep;(void)desc;(void)comp;
	return 0;
}

static int test_queue(usb_ep*ep,usb_request*req){
	storage_test_ep*test=ep->driver_data;
	int r=0;
	spinlock_lock(&test->lock);
	if(test->count==ARRAY_SIZE(test->waiting))r=EBUSY;
	else if(test->pending)test->waiting[test->count++]=req;
	else test->pending=req;
	spinlock_unlock(&test->lock);
	if(!r)complete(&test->ready);
	return r;
}

static usb_request*test_pop(storage_test_ep*ep){
	usb_request*req=ep->pending;
	ep->pending=ep->count?ep->waiting[0]:NULL;
	if(ep->count){
		ep->count--;
		memmove(ep->waiting,ep->waiting+1,ep->count*sizeof(*ep->waiting));
	}
	return req;
}

static unsigned live_requests;

static usb_request*test_alloc_request(usb_ep*ep){
	(void)ep;
	usb_request*req=zalloc(sizeof(*req));
	if(req)__atomic_add_fetch(&live_requests,1,__ATOMIC_RELAXED);
	return req;
}

static void test_free_request(usb_ep*ep,usb_request*req){
	(void)ep;
	free(req);
	__atomic_sub_fetch(&live_requests,1,__ATOMIC_RELAXED);
}

static int test_disable(usb_ep*ep){
	storage_test_ep*test=ep->driver_data;
	if(test->stuck)return EBUSY;
	for(;;){
		spinlock_lock(&test->lock);
		usb_request*req=test_pop(test);
		spinlock_unlock(&test->lock);
		if(!req)break;
		usb_gadget_giveback_request(ep,req,ESHUTDOWN,0);
	}
	completion_reinit(&test->ready);
	return 0;
}

static int test_halt(usb_ep*ep,bool halt){
	storage_test_ep*test=ep->driver_data;
	if(halt&&test->pending)return EAGAIN;
	if(halt)ep->halted=true;
	else ep->halted=false,ep->wedged=false;
	return 0;
}

static int test_wedge(usb_ep*ep){
	storage_test_ep*test=ep->driver_data;
	ep->wedged=true,ep->halted=true;
	complete(&test->halted);
	return 0;
}

static int test_dequeue(usb_ep*ep,usb_request*req){
	storage_test_ep*test=ep->driver_data;
	spinlock_lock(&test->lock);
	if(test->pending==req)(void)test_pop(test);
	else{
		unsigned i=0;
		while(i<test->count&&test->waiting[i]!=req)i++;
		if(i==test->count){spinlock_unlock(&test->lock);return ENOENT;}
		test->count--;
		memmove(test->waiting+i,test->waiting+i+1,(test->count-i)*sizeof(*test->waiting));
	}
	spinlock_unlock(&test->lock);
	usb_gadget_giveback_request(ep,req,ECONNRESET,0);
	return 0;
}

static const usb_ep_ops test_ops={
	.enable=test_enable,.disable=test_disable,.queue=test_queue,.dequeue=test_dequeue,.set_halt=test_halt,
	.set_wedge=test_wedge,.alloc_request=test_alloc_request,.free_request=test_free_request,
};

static const usb_function_driver*find_driver(const char*name){
	FOREACH_INITDATA(INITDATA_USB_FUNCTION,item){
		const usb_function_driver*driver=item.data->value;
		if(!strcmp(driver->name,name))return driver;
	}
	return NULL;
}

static int test_port_start(storage_test_port*port,const char*name,usb_speed speed){
	const usb_function_driver*driver=find_driver(name);
	if(!driver)return ENODEV;
	memzero(port,sizeof(*port));
	port->gadget.speed=speed;
	port->gadget.callback_wait=wait_queue_initiator("storage-test-callback");
	port->function=(usb_function){.driver=driver,.gadget=&port->gadget,.endpoint_count=driver->endpoint_count};
	for(unsigned i=0;i<driver->endpoint_count;i++){
		storage_test_ep*ep=&port->eps[i];
		completion_init(&ep->ready,"storage-test-ep");
		completion_init(&ep->halted,"storage-test-halt");
		ep->ep=(usb_ep){
			.ops=&test_ops,.gadget=&port->gadget,.driver_data=ep,.maxpacket_limit=1024,
			.address=(uint8_t)((i+1)|driver->endpoints[i].direction),.max_streams=16,
			.caps={.type_bulk=true,.dir_in=true,.dir_out=true},
		};
		port->function.endpoints[i]=&ep->ep;
	}
	int r=driver->bind(&port->function);
	if(!r)r=driver->set_configuration(&port->function,1);
	if(r&&port->function.private)driver->unbind(&port->function);
	return r;
}

static usb_request*test_take(storage_test_port*port,unsigned index){
	storage_test_ep*ep=&port->eps[index];
	usb_request*req;
	do{
		spinlock_lock(&ep->lock);
		req=ep->pending;
		if(!req)completion_reinit(&ep->ready);
		spinlock_unlock(&ep->lock);
		if(!req&&selftest_wait_completion(&ep->ready))return NULL;
	}while(!req);
	return req;
}

static void test_complete(storage_test_port*port,unsigned index,size_t actual){
	storage_test_ep*ep=&port->eps[index];
	usb_request*req;
	spinlock_lock(&ep->lock);
	req=test_pop(ep);
	spinlock_unlock(&ep->lock);
	if(req)usb_gadget_giveback_request(&ep->ep,req,0,actual);
}

static void clear_attention(unsigned id){
	storage_command cmd;
	uint8_t cdb[6]={0x03,0,0,0,18,0};
	storage_scsi_begin(&cmd,id,cdb,sizeof(cdb));
	storage_scsi_end(&cmd);
}

static void test_scsi(void){
	storage_command cmd;
	uint8_t cdb[16]={0x25},buffer[512],pattern[512];
	for(unsigned i=0;i<sizeof(pattern);i++)pattern[i]=(uint8_t)(i^0x5a);
	clear_attention(0);
	storage_scsi_begin(&cmd,0,cdb,10);
	check(!cmd.status&&cmd.length==8&&storage_be(cmd.data,4)==STORAGE_TEST_IMAGE_SIZE/512U-1U&&
		storage_be(cmd.data+4,4)==512,"READ CAPACITY(10) describes the image");
	storage_scsi_end(&cmd);
	memzero(cdb,sizeof(cdb));cdb[0]=0x9e;cdb[1]=0x10;cdb[13]=32;
	storage_scsi_begin(&cmd,0,cdb,16);
	check(!cmd.status&&cmd.length==32&&storage_be(cmd.data,8)==STORAGE_TEST_IMAGE_SIZE/512U-1U,
		"READ CAPACITY(16) response");
	storage_scsi_end(&cmd);
	memzero(cdb,sizeof(cdb));cdb[0]=0x2a;cdb[5]=7;cdb[8]=1;
	storage_scsi_begin(&cmd,0,cdb,10);
	check(!cmd.status&&!storage_scsi_write(&cmd,pattern,512),"WRITE(10) reaches the file backend");
	check(storage_lun_remove(0)==EBUSY,"active commands pin their LUN");
	check(storage_lun_eject(&storage_luns[0],0)==EBUSY,
		"an unpinned eject cannot race an active command");
	storage_scsi_end(&cmd);
	cdb[0]=0x28;
	storage_scsi_begin(&cmd,0,cdb,10);
	check(!cmd.status&&!storage_scsi_read(&cmd,buffer,512)&&!memcmp(pattern,buffer,512),
		"READ(10) verifies the written bytes");
	storage_scsi_end(&cmd);
	memzero(cdb,sizeof(cdb));cdb[0]=0x8a;cdb[9]=8;cdb[13]=1;
	storage_scsi_begin(&cmd,0,cdb,16);
	check(!cmd.status&&!storage_scsi_write(&cmd,pattern,512),"WRITE(16) reaches the file backend");
	storage_scsi_end(&cmd);
	cdb[0]=0x88;
	storage_scsi_begin(&cmd,0,cdb,16);
	check(!cmd.status&&!storage_scsi_read(&cmd,buffer,512)&&!memcmp(pattern,buffer,512),"READ(16) verifies bytes");
	storage_scsi_end(&cmd);
	memset(cdb+2,0xff,8);
	storage_scsi_begin(&cmd,0,cdb,16);
	check(cmd.status==2&&cmd.sense[12]==0x21,"reject overflowing/out of range LBAs");
	storage_scsi_end(&cmd);
	memzero(cdb,sizeof(cdb));cdb[0]=0x03;cdb[4]=18;
	storage_scsi_begin(&cmd,0,cdb,6);
	check(!cmd.status&&cmd.data[12]==0x21,"REQUEST SENSE returns the prior error");
	storage_scsi_end(&cmd);
	storage_scsi_begin(&cmd,0,cdb,6);
	check(!cmd.status&&!cmd.data[2],"REQUEST SENSE clears the prior error");
	storage_scsi_end(&cmd);
	cdb[0]=0x12;cdb[4]=36;
	storage_scsi_begin(&cmd,15,cdb,6);
	check(!cmd.status&&cmd.data[0]==0x7f,"INQUIRY reports an absent LUN");
	storage_scsi_end(&cmd);
	storage_scsi_begin(&cmd,0,cdb,5);
	check(cmd.status==2,"reject truncated CDBs");
	storage_scsi_end(&cmd);
	memzero(cdb,sizeof(cdb));cdb[0]=0x1a;cdb[2]=0x3f;cdb[4]=64;
	storage_scsi_begin(&cmd,0,cdb,6);
	check(!cmd.status&&cmd.length==24&&cmd.data[4]==8,"MODE SENSE exposes the caching page");
	storage_scsi_end(&cmd);
	cdb[0]=0x35;
	storage_scsi_begin(&cmd,0,cdb,10);
	check(!cmd.status,"SYNCHRONIZE CACHE succeeds");
	storage_scsi_end(&cmd);
	memzero(cdb,sizeof(cdb));cdb[0]=0x1e;cdb[4]=1;
	storage_scsi_begin(&cmd,0,cdb,6);storage_scsi_end(&cmd);
	check(storage_lun_remove(0)==EBUSY,"PREVENT blocks removal");
	cdb[0]=0x1b;cdb[4]=2;
	storage_scsi_begin(&cmd,0,cdb,6);
	check(cmd.status==2&&cmd.sense[12]==0x53,"PREVENT blocks SCSI eject");
	storage_scsi_end(&cmd);
	cdb[0]=0x1e;cdb[4]=0;
	storage_scsi_begin(&cmd,0,cdb,6);storage_scsi_end(&cmd);
	cdb[0]=0x1b;cdb[4]=2;
	storage_scsi_begin(&cmd,0,cdb,6);
	check(!cmd.status&&storage_luns[0].ejected,"START STOP UNIT ejects removable media");
	storage_scsi_end(&cmd);
	cdb[0]=0;cdb[4]=0;
	storage_scsi_begin(&cmd,0,cdb,6);
	check(cmd.status==2&&cmd.sense[12]==0x3a,"ejected media reports NOT READY");
	storage_scsi_end(&cmd);
	cdb[0]=0x1b;cdb[4]=3;
	storage_scsi_begin(&cmd,0,cdb,6);
	check(!cmd.status&&!storage_luns[0].ejected,"START STOP UNIT reloads the image");
	storage_scsi_end(&cmd);
	clear_attention(0);
}

static void make_cbw(uint8_t*cbw,uint8_t opcode,bool in,uint32_t bytes){
	memzero(cbw,31);
	storage_put_le32(cbw,0x43425355);
	storage_put_le32(cbw+4,0x12345678);
	storage_put_le32(cbw+8,bytes);
	cbw[12]=in?0x80:0;cbw[14]=10;cbw[15]=opcode;
	cbw[23]=bytes/512U;
}

static bool bot_csw(storage_test_port*port,unsigned status,uint32_t residue){
	usb_request*req=test_take(port,0);
	if(!req)return false;
	uint8_t*p=req->buf;
	bool ok=req->length==13&&usb_get_le32(p)==0x53425355&&
		usb_get_le32(p+4)==0x12345678&&usb_get_le32(p+8)==residue&&p[12]==status;
	test_complete(port,0,req->length);
	return ok;
}

static bool bot_submit(storage_test_port*port,const uint8_t*cbw){
	usb_request*req=test_take(port,1);
	if(!req)return false;
	memcpy(req->buf,cbw,31);
	test_complete(port,1,31);
	return true;
}

static void test_bot_cases(void){
	static const struct{
		storage_direction host,device;
		unsigned bytes,status,transfer;
	}cases[]={
		{STORAGE_NONE,STORAGE_NONE,0,0,0},
		{STORAGE_NONE,STORAGE_IN,0,2,0},
		{STORAGE_NONE,STORAGE_OUT,0,2,0},
		{STORAGE_IN,STORAGE_NONE,512,2,0},
		{STORAGE_IN,STORAGE_IN,1024,0,512},
		{STORAGE_IN,STORAGE_IN,512,0,512},
		{STORAGE_IN,STORAGE_IN,256,2,0},
		{STORAGE_IN,STORAGE_OUT,512,2,0},
		{STORAGE_OUT,STORAGE_NONE,512,2,0},
		{STORAGE_OUT,STORAGE_IN,512,2,0},
		{STORAGE_OUT,STORAGE_OUT,1024,0,512},
		{STORAGE_OUT,STORAGE_OUT,512,0,512},
		{STORAGE_OUT,STORAGE_OUT,256,2,0},
	};
	storage_command cmd;
	storage_bot bot;
	uint8_t cbw[31];
	for(unsigned i=0;i<ARRAY_SIZE(cases);i++){
		make_cbw(cbw,cases[i].device==STORAGE_IN?0x28:cases[i].device==STORAGE_OUT?0x2a:0,
			cases[i].host==STORAGE_IN,cases[i].bytes);
		cbw[23]=1;
		int r=storage_bot_begin(&bot,&cmd,cbw,31);
		check(!r&&bot.status==cases[i].status&&bot.transfer==cases[i].transfer&&
			bot.residue==cases[i].bytes,"BOT handles a transfer case from the thirteen-case matrix");
		storage_scsi_end(&cmd);
	}
	check(storage_bot_begin(&bot,&cmd,cbw,30)==EPROTO&&bot.recovery,"reject short CBWs");
	cbw[12]=1;
	check(storage_bot_begin(&bot,&cmd,cbw,31)==EPROTO,"reject reserved CBW flags");
	cbw[12]=0;cbw[14]=17;
	check(storage_bot_begin(&bot,&cmd,cbw,31)==EPROTO,"reject oversized CBW command lengths");
}

static void test_bot(void){
	storage_test_port*port=zalloc(sizeof(*port));
	usb_request*req;
	uint8_t cbw[31];
	if(!port){check(false,"allocate BOT fixture");return;}
	int r=test_port_start(port,"ums",USB_SPEED_HIGH);
	check(!r,"configure the BOT gadget on a mock UDC");
	if(r)goto out;
	make_cbw(cbw,0x2a,false,512);cbw[20]=4;
	if(!bot_submit(port,cbw))goto timeout;
	if(!(req=test_take(port,1)))goto timeout;
	memset(req->buf,0xa5,512);test_complete(port,1,512);
	check(bot_csw(port,0,0),"BOT WRITE returns a matching successful CSW");
	make_cbw(cbw,0x28,true,512);cbw[20]=4;
	if(!bot_submit(port,cbw))goto timeout;
	if(!(req=test_take(port,0)))goto timeout;
	bool ok=req->length==512;
	for(unsigned i=0;i<512&&ok;i++)ok=((uint8_t*)req->buf)[i]==0xa5;
	check(ok,"BOT READ verifies file-backed USB data");
	test_complete(port,0,512);
	check(bot_csw(port,0,0),"BOT READ returns a successful CSW");
	make_cbw(cbw,0x2a,false,512);cbw[20]=1;cbw[23]=2;
	if(!bot_submit(port,cbw))goto timeout;
	if(!(req=test_take(port,1)))goto timeout;
	memset(req->buf,0xff,512);test_complete(port,1,512);
	check(bot_csw(port,2,512),"BOT short OUT data reports a phase error without writing");
	port->function.driver->set_configuration(&port->function,0);
	check(!port->function.driver->set_configuration(&port->function,1),"BOT recovers after a short OUT phase");
	make_cbw(cbw,0x28,true,512);cbw[20]=1;cbw[23]=1;
	if(!bot_submit(port,cbw))goto timeout;
	if(!(req=test_take(port,0)))goto timeout;
	ok=req->length==512;
	for(unsigned i=0;i<512&&ok;i++)ok=!((uint8_t*)req->buf)[i];
	check(ok,"BOT short OUT data leaves the block untouched");
	test_complete(port,0,512);
	check(bot_csw(port,0,0),"BOT reads the untouched block after a short OUT");
	make_cbw(cbw,0x28,true,1024);cbw[23]=1;
	if(!bot_submit(port,cbw))goto timeout;
	if(!(req=test_take(port,0)))goto timeout;
	check(req->length==512&&req->zero,"BOT short IN terminates with a ZLP");
	test_complete(port,0,512);
	check(bot_csw(port,0,512),"BOT residue accounts for untransferred host data");
	make_cbw(cbw,0x28,false,512);
	if(!bot_submit(port,cbw))goto timeout;
	if(!(req=test_take(port,1)))goto timeout;
	memset(req->buf,0,512);test_complete(port,1,512);
	check(bot_csw(port,2,512),"BOT direction mismatch drains OUT and reports phase error");
	check(!selftest_wait_completion(&port->eps[0].halted)&&
		!selftest_wait_completion(&port->eps[1].halted),"phase error requires reset recovery");
	port->function.driver->set_configuration(&port->function,0);
	check(!port->function.driver->set_configuration(&port->function,1),"BOT reconfiguration recovers after a phase error");
	make_cbw(cbw,0,true,0);cbw[0]=0;
	if(!bot_submit(port,cbw))goto timeout;
	check(!selftest_wait_completion(&port->eps[0].halted)&&
		!selftest_wait_completion(&port->eps[1].halted)&&
		port->eps[0].ep.wedged&&port->eps[1].ep.wedged,"invalid CBW wedges both endpoints without a CSW");
	port->function.driver->set_configuration(&port->function,0);
	check(!port->function.driver->set_configuration(&port->function,1),"BOT can reconfigure after a bad CBW");
	usb_ctrlrequest reset={.bRequestType=0x21,.bRequest=0xff};
	check(!port->function.driver->setup(&port->function,&reset)&&port->eps[0].ep.halted&&
		port->eps[1].ep.halted,"BOT reset leaves both endpoints halted for host clear");
	check(!port->eps[1].pending,"BOT reset waits for both host endpoint clears before queuing");
	for(unsigned i=0;i<2;i++){
		(void)usb_ep_set_halt(&port->eps[i].ep,false);
		port->function.driver->endpoint_cleared(&port->function,&port->eps[i].ep);
	}
	make_cbw(cbw,0,false,0);
	if(!bot_submit(port,cbw))goto timeout;
	check(bot_csw(port,0,0),"BOT accepts commands after reset and endpoint clears");
	goto stop;
timeout:
	check(false,"BOT fixture receives the next USB request");
stop:
	port->function.driver->unbind(&port->function);
out:
	free(port);
}

static void test_block_claim(void){
	gendisk*disk=NULL;
	int holder;
	int r=ramdisk_create("usb-storage-test",makedev(242,16),65536,&disk);
	check(!r&&disk,"create a block-backed LUN fixture");
	if(r||!disk)return;
	check(!blk_claim(disk,&holder)&&storage_lun_add(1,"/dev/usb-storage-test",true,true)==EBUSY,
		"refuse to export a filesystem-claimed block device");
	blk_release(disk,&holder);
	check(!storage_lun_add(1,"/dev/usb-storage-test",false,true),"export an unmounted block device");
	check(blk_claim(disk,&holder)==EBUSY,"export prevents a subsequent local filesystem claim");
	clear_attention(1);
	storage_command cmd;
	uint8_t cdb[10]={0x2a,0,0,0,0,1,0,0,1,0},data[512];
	memset(data,0x5c,sizeof(data));
	storage_scsi_begin(&cmd,1,cdb,sizeof(cdb));
	check(!cmd.status&&!storage_scsi_write(&cmd,data,sizeof(data)),"write through the block-backed target");
	storage_scsi_end(&cmd);
	memzero(data,sizeof(data));
	check(!blk_read(disk,1,data,sizeof(data))&&data[0]==0x5c,"block backend stores USB writes");
	check(!storage_lun_remove(1)&&!blk_claim(disk,&holder),"remove releases the whole-disk claim");
	blk_release(disk,&holder);
	check(!storage_lun_add(1,"/dev/usb-storage-test",true,true),"export a read-only block LUN");
	clear_attention(1);
	storage_scsi_begin(&cmd,1,cdb,sizeof(cdb));
	check(cmd.status==2&&cmd.sense[2]==7,"read-only LUN reports DATA PROTECT");
	storage_scsi_end(&cmd);
	check(!storage_lun_remove(1),"remove read-only LUN");
	check(!del_disk(disk),"unpublish the block fixture");
}

static void make_iu(uint8_t*iu,unsigned tag,uint8_t opcode,unsigned blocks){
	memzero(iu,32);iu[0]=1;
	storage_put_be(iu+2,tag,2);
	iu[16]=opcode;
	storage_put_be(iu+23,blocks,2);
}

static void test_uas_decode(void){
	const uint8_t*cdb;
	unsigned lun,tag;
	uint8_t iu[32];
	make_iu(iu,4,0,0);
	check(!storage_uas_decode(iu,sizeof(iu),4,&lun,&tag,&cdb)&&
		lun==0&&tag==4&&cdb==iu+16,"UAS decode accepts tags within stream capacity");
	make_iu(iu,5,0,0);
	check(storage_uas_decode(iu,sizeof(iu),4,&lun,&tag,&cdb)==EPROTO,
		"UAS decode rejects tags beyond stream capacity");
}

static bool uas_submit(storage_test_port*port,const uint8_t*iu,size_t length){
	usb_request*req=test_take(port,3);
	if(!req)return false;
	memcpy(req->buf,iu,length);
	test_complete(port,3,length);
	return true;
}

static bool uas_status(storage_test_port*port,unsigned tag,unsigned status){
	usb_request*req=test_take(port,2);
	if(!req)return false;
	uint8_t*p=req->buf;
	bool ok=req->stream_id==tag&&p[0]==3&&storage_be(p+2,2)==tag&&p[6]==status&&
		req->length==(status?34U:16U)&&storage_be(p+14,2)==(status?18U:0U);
	test_complete(port,2,req->length);
	return ok;
}

static bool uas_response_code(storage_test_port*port,unsigned tag,unsigned code){
	usb_request*req=test_take(port,2);
	if(!req)return false;
	uint8_t*p=req->buf;
	bool ok=req->stream_id==tag&&req->length==8&&p[0]==4&&storage_be(p+2,2)==tag&&p[7]==code;
	test_complete(port,2,req->length);
	return ok;
}

static bool uas_no_data(storage_test_port*port,uint8_t opcode,unsigned value,unsigned status){
	uint8_t iu[32];
	make_iu(iu,1,opcode,0);iu[20]=value;
	bool good=uas_submit(port,iu,sizeof(iu))&&uas_status(port,1,status);
	flush_workqueue(((storage_port*)port->function.private)->wq);
	return good;
}

static void test_uas_lifecycle(storage_test_port*port){
	uint8_t iu[32];
	storage_port*state=port->function.private;
	check(uas_no_data(port,0x1e,1,0),"UAS PREVENT succeeds");
	check(uas_no_data(port,0x1b,2,2)&&!storage_luns[0].ejected,"UAS PREVENT blocks eject");
	check(uas_no_data(port,0x1e,0,0),"UAS ALLOW succeeds");
	check(uas_no_data(port,0x1b,2,0)&&storage_luns[0].ejected,"UAS LoEj ejects with only its own LUN reference");
	check(uas_no_data(port,0x1b,3,0)&&!storage_luns[0].ejected,"UAS reloads removable media");
	clear_attention(0);
	make_iu(iu,1,0,0);
	if(!uas_submit(port,iu,sizeof(iu)))goto timeout;
	usb_request*status=test_take(port,2);
	if(!status)goto timeout;
	if(!uas_submit(port,iu,sizeof(iu)))goto timeout;
	flush_workqueue(state->wq);
	bool waiting=status->queued&&port->eps[2].pending==status;
	check(waiting,"a reused UAS tag waits for its prior status completion");
	test_complete(port,2,status->length);
	if(waiting)check(uas_status(port,1,0),"the deferred UAS command completes with a status IU");
	port->function.driver->set_interface(&port->function,0,1);
	if(!uas_submit(port,iu,sizeof(iu))||!test_take(port,2))goto timeout;
	if(!uas_submit(port,iu,sizeof(iu)))goto timeout;
	flush_workqueue(state->wq);
	check(storage_luns[0].users==2,"a deferred UAS command retains its own LUN reservation");
	port->function.driver->reset(&port->function);
	check(!storage_luns[0].users&&!port->eps[2].pending,"USB reset releases a deferred same-tag command and its old status");
	if(port->function.driver->set_interface(&port->function,0,1))goto timeout;
	make_iu(iu,1,0x2a,1);
	if(!uas_submit(port,iu,sizeof(iu))||!test_take(port,1))goto timeout;
	make_iu(iu,2,0,0);
	if(!uas_submit(port,iu,sizeof(iu)))goto timeout;
	memzero(iu,sizeof(iu));iu[0]=5;iu[3]=1;iu[4]=8;
	if(!uas_submit(port,iu,16))goto timeout;
	check(uas_response_code(port,1,0),"UAS reset accepts a task tag shared with an active command");
	flush_workqueue(state->wq);
	check(!storage_luns[0].users&&!port->eps[1].pending,"UAS reset releases active and queued LUN references");
	goto out;
timeout:
	check(false,"prepare the UAS lifecycle command");
out:
	check(!port->function.driver->set_interface(&port->function,0,1),"restart UAS after lifecycle checks");
	clear_attention(0);
}

static void test_uas_descriptors(storage_test_port*port){
	uint8_t buffer[256];
	size_t length=0;
	int r=port->function.driver->describe(&port->function,USB_SPEED_SUPER,false,buffer,sizeof(buffer),&length);
	unsigned pipes=0,interfaces=0,streams=0;
	for(size_t pos=0;!r&&pos<length;pos+=buffer[pos]){
		if(buffer[pos]<2||buffer[pos]>length-pos){r=EPROTO;break;}
		if(buffer[pos+1]==USB_DT_INTERFACE)interfaces++;
		if(buffer[pos+1]==0x24){
			if(buffer[pos]!=4||buffer[pos+2]<1||buffer[pos+2]>4){r=EPROTO;break;}
			pipes|=1U<<buffer[pos+2];
		}
		if(buffer[pos+1]==USB_DT_SS_ENDPOINT_COMP&&buffer[pos+3]==3)streams++;
	}
	check(!r&&interfaces==2&&pipes==0x1e&&streams==3,"UAS SuperSpeed descriptors advertise pipes and three stream endpoints");
	r=port->function.driver->describe(&port->function,USB_SPEED_HIGH,false,buffer,sizeof(buffer),&length);
	check(!r&&length==23&&buffer[7]==0x50,"USB 2 descriptor exposes only BOT alt zero");
}

static void test_uas(void){
	storage_test_port*port=zalloc(sizeof(*port));
	usb_request*req;
	uint8_t iu[32];
	if(!port){check(false,"allocate UAS fixture");return;}
	int r=test_port_start(port,"uas",USB_SPEED_SUPER);
	check(!r,"bind UAS with the default BOT alternate setting");
	if(r)goto out;
	test_uas_descriptors(port);
	r=port->function.driver->set_interface(&port->function,0,1);
	check(!r,"select the UAS SuperSpeed alternate setting");
	if(r)goto stop;
	make_iu(iu,1,0,0);
	if(!(req=test_take(port,3)))goto timeout;
	bool ok=req->stream_id==0;
	memcpy(req->buf,iu,sizeof(iu));test_complete(port,3,sizeof(iu));
	check(ok&&uas_status(port,1,0),"the command pipe queues stream zero and completes the first IU");
	make_iu(iu,1,0x2a,STORAGE_TEST_IMAGE_SIZE/512U);
	if(!uas_submit(port,iu,32))goto timeout;
	if(!(req=test_take(port,1)))goto timeout;
	check(req->stream_id==1&&req->length==STORAGE_BUFFER,"UAS write uses the command tag as stream ID");
	flush_workqueue(((storage_port*)port->function.private)->wq);
	check(port->eps[1].count==1&&port->eps[1].waiting[0]->stream_id==1,
		"UAS posts two writes for one stream before either completes");
	memset(req->buf,0x2d,req->length);test_complete(port,1,req->length);
	if(!(req=test_take(port,1)))goto timeout;
	if(req->length!=STORAGE_BUFFER)goto timeout;
	memset(req->buf,0x2d,req->length);test_complete(port,1,req->length);
	if(!(req=test_take(port,1)))goto timeout;
	check(req->length==512,"UAS splits long writes into bounded requests");
	memset(req->buf,0x6e,req->length);test_complete(port,1,req->length);
	check(uas_status(port,1,0),"UAS write returns a tagged status IU");
	make_iu(iu,2,0x28,STORAGE_TEST_IMAGE_SIZE/512U);
	if(!uas_submit(port,iu,32))goto timeout;
	if(!(req=test_take(port,0)))goto timeout;
	ok=req->stream_id==2&&req->length==STORAGE_UAS_READ_BUFFER;
	storage_port*state=port->function.private;
	flush_workqueue(state->wq);
	flush_workqueue(state->uas_read_wq);
	flush_workqueue(state->wq);
	check(port->eps[0].count==1&&port->eps[0].waiting[0]->stream_id==2,
		"UAS posts two reads for one stream before either completes");
	for(size_t i=0;ok&&i<req->length;i++)ok=((uint8_t*)req->buf)[i]==0x2d;
	check(ok,"UAS reads back the first full chunk");
	test_complete(port,0,req->length);
	if(!(req=test_take(port,0)))goto timeout;
	ok=req->length==512;
	for(size_t i=0;ok&&i<req->length;i++)ok=((uint8_t*)req->buf)[i]==0x6e;
	check(ok,"UAS reads back the final short chunk");
	test_complete(port,0,req->length);
	check(uas_status(port,2,0),"UAS read status follows data completion");
	make_iu(iu,1,0x2a,1);
	if(!uas_submit(port,iu,32)||!(req=test_take(port,1)))goto timeout;
	make_iu(iu,2,0x28,1);iu[21]=1;
	if(!uas_submit(port,iu,32))goto timeout;
	usb_request*read=test_take(port,0);
	if(!read)goto timeout;
	check(req->queued&&read->stream_id==2&&read->length==512,
		"independent simple UAS tags post read and write concurrently");
	test_complete(port,0,read->length);
	check(uas_status(port,2,0),"simple read completes while the earlier write is in flight");
	memset(req->buf,0x11,req->length);test_complete(port,1,req->length);
	check(uas_status(port,1,0),"the earlier write retains its own tagged status");
	make_iu(iu,1,0x2a,1);
	if(!uas_submit(port,iu,32))goto timeout;
	if(!(req=test_take(port,1)))goto timeout;
	make_iu(iu,2,0,0);iu[4]=2;
	if(!uas_submit(port,iu,32))goto timeout;
	flush_workqueue(((storage_port*)port->function.private)->wq);
	check(!port->eps[2].pending,"an ordered UAS task waits for the earlier write");
	check(storage_lun_remove(0)==EBUSY,"multiple outstanding UAS tags pin their shared LUN");
	memset(req->buf,0x11,req->length);test_complete(port,1,req->length);
	check(uas_status(port,1,0)&&uas_status(port,2,0),"ordered UAS task completes after the prior command");
	make_iu(iu,3,0x2a,1);
	if(!uas_submit(port,iu,32))goto timeout;
	if(!(req=test_take(port,1)))goto timeout;
	memzero(iu,sizeof(iu));iu[0]=5;iu[3]=7;iu[4]=1;iu[7]=3;
	if(!uas_submit(port,iu,16))goto timeout;
	check(uas_response_code(port,7,0)&&!port->eps[1].pending,"UAS ABORT TASK cancels pending data and replies");
	make_iu(iu,4,0,0);iu[6]=1;
	if(!uas_submit(port,iu,32))goto timeout;
	check(uas_response_code(port,4,2),"UAS rejects an invalid command IU");
	make_iu(iu,3,0x2a,1);
	if(!uas_submit(port,iu,32))goto timeout;
	if(!(req=test_take(port,1)))goto timeout;
	if(!uas_submit(port,iu,32))goto timeout;
	check(uas_response_code(port,3,10)&&!port->eps[1].pending,
		"UAS cancels an overlapped tag before returning its response");
	memzero(iu,sizeof(iu));iu[0]=5;iu[3]=7;iu[4]=8;
	if(!uas_submit(port,iu,16))goto timeout;
	check(uas_response_code(port,7,0),"UAS logical-unit reset succeeds");
	make_iu(iu,1,0,0);
	if(!uas_submit(port,iu,32))goto timeout;
	check(uas_status(port,1,2),"UAS reset reports unit attention through a sense IU");
	clear_attention(0);
	make_iu(iu,8,0,0);
	if(!uas_submit(port,iu,32))goto timeout;
	check(uas_status(port,8,0),"UAS accepts the highest advertised stream ID");
	test_uas_lifecycle(port);
	r=port->function.driver->set_interface(&port->function,0,0);
	check(!r,"UAS switches back to BOT alt zero");
	if(!r){
		uint8_t cbw[31];
		make_cbw(cbw,0,false,0);
		if(!bot_submit(port,cbw))goto timeout;
		check(bot_csw(port,0,0),"BOT fallback accesses the same LUN");
	}
	port->function.driver->set_configuration(&port->function,0);
	port->gadget.speed=USB_SPEED_HIGH;
	check(port->function.driver->set_interface(&port->function,0,1)==ENOTSUP,
		"USB 2 rejects the UAS alternate setting");
	check(!port->function.driver->set_configuration(&port->function,1),"configure UAS composition on USB 2");
	uint8_t cbw[31];
	make_cbw(cbw,0,false,0);
	if(!bot_submit(port,cbw))goto timeout;
	check(bot_csw(port,0,0),"USB 2 BOT fallback executes commands on the shared image");
	port->function.driver->set_configuration(&port->function,0);
	port->gadget.speed=USB_SPEED_SUPER;
	port->eps[1].ep.max_streams=2;
	check(!port->function.driver->set_configuration(&port->function,1),"BOT binds with insufficient UAS streams");
	size_t length=0;
	uint8_t descriptors[128];
	check(!port->function.driver->describe(&port->function,USB_SPEED_SUPER,false,
		descriptors,sizeof(descriptors),&length)&&length==35&&descriptors[4]==2,
		"insufficient stream capacity suppresses the UAS alternate setting");
	check(port->function.driver->set_interface(&port->function,0,1)==ENOTSUP,
		"UAS rejects stream IDs beyond the endpoint capacity");
	port->eps[1].ep.max_streams=16;
	port->function.driver->set_configuration(&port->function,0);
	if(port->function.driver->set_configuration(&port->function,1))goto timeout;
	if(port->function.driver->set_interface(&port->function,0,1))goto timeout;
	make_iu(iu,1,0x2a,STORAGE_TEST_IMAGE_SIZE/512U);
	if(!uas_submit(port,iu,32))goto timeout;
	if(!(req=test_take(port,1)))goto timeout;
	make_iu(iu,2,0,0);
	if(!uas_submit(port,iu,32))goto timeout;
	flush_workqueue(((storage_port*)port->function.private)->wq);
	check(port->eps[1].count==1,"leave two UAS writes outstanding");
	port->function.driver->disconnect(&port->function);
	check(!port->eps[1].pending&&!port->eps[1].count&&!storage_luns[0].users,
		"UAS disconnect cancels transfers and releases active and pending LUN pins");
	goto stop;
timeout:
	check(false,"UAS fixture receives the next USB request");
stop:
	port->function.driver->unbind(&port->function);
out:
	free(port);
}

/* Leaves a write on the data pipe whose endpoint then refuses to stop. */
static usb_request*uas_stick_write(storage_test_port*port){
	uint8_t iu[32];
	make_iu(iu,1,0x2a,1);
	if(!uas_submit(port,iu,32))return NULL;
	usb_request*req=test_take(port,1);
	port->eps[1].stuck=req!=NULL;
	return req;
}

static void test_uas_stop_failure(void){
	storage_test_port*port=zalloc(sizeof(*port));
	if(!port){check(false,"allocate stuck endpoint fixture");return;}
	clear_attention(0);
	int r=test_port_start(port,"uas",USB_SPEED_SUPER);
	if(!r)r=port->function.driver->set_interface(&port->function,0,1);
	check(!r,"start UAS for endpoint stop failures");
	if(r){
		if(port->function.private)port->function.driver->unbind(&port->function);
		goto out;
	}
	usb_request*req=uas_stick_write(port);
	if(!req)goto timeout;
	port->function.driver->reset(&port->function);
	check(req->queued&&port->function.driver->set_interface(&port->function,0,1)==EBUSY&&
		port->function.driver->set_configuration(&port->function,1)==EBUSY,
		"a stuck UAS endpoint keeps its request and refuses another setup");
	port->eps[1].stuck=false;
	check(!port->function.driver->set_interface(&port->function,0,1)&&!port->eps[1].pending,
		"the next SET_INTERFACE stops the endpoint and recovers");
	if(!uas_stick_write(port))goto timeout;
	port->function.driver->disconnect(&port->function);
	check(port->eps[1].pending&&!storage_luns[0].users,"disconnect releases the LUN beside a stuck request");
	port->eps[1].stuck=false;
	port->function.driver->disconnect(&port->function);
	check(!port->eps[1].pending,"a later disconnect retries the endpoint stop");
	if(port->function.driver->set_interface(&port->function,0,1)||!uas_stick_write(port))goto timeout;
	port->function.driver->unbind(&port->function);
	check(port->eps[1].pending&&live_requests,"unbind keeps what the controller still holds");
	while(port->eps[1].pending)test_complete(port,1,0);
	check(!live_requests,"the last completion frees the unbound port");
	goto out;
timeout:
	check(false,"stuck endpoint fixture receives the next USB request");
	port->eps[1].stuck=false;
	port->function.driver->unbind(&port->function);
out:
	free(port);
}

static void test_uas_stream_unsupported(void){
	static const usb_hcd_ops no_streams={};
	const usb_device_id id={USB_INTERFACE_INFO(USB_CLASS_MASS_STORAGE,0x06,0x62)};
	device dev={0};
	usb_hcd hcd={.ops=&no_streams,.dev=&dev};
	usb_device udev={.bus=&hcd.bus,.speed=USB_SPEED_SUPER};
	usb_interface interface={.udev=&udev,.driver=&uas_driver};
	hcd.bus.hcd=&hcd;
	check(uas_driver.registered,"find the registered USB UAS driver");
	if(uas_driver.registered)check(uas_driver.probe(&interface,&id)==ENOTSUP,
		"UAS rejects a streamless HCD before endpoint discovery");
}

static void test_control(file*image){
	ipcbus_kconn*conn=NULL;
	ipcbus_writer w;
	const void*data;
	size_t length,reply_length;
	uint64_t reply[128];
	int status,r=ipcbus_kconn_create(65536,&conn);
	check(!r,"open an ipcbus control connection");
	if(r)return;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"lun");ipcbus_write_int(&w,2);
	ipcbus_write_key(&w,"file");ipcbus_write_fd(&w,0);
	ipcbus_write_map_end(&w);
	r=ipcbus_writer_finish(&w,&data,&length);
	if(!r)r=ipcbus_kconn_call_files(conn,STORAGE_BUS_PATH,"AddLun",data,length,&image,1,
		reply,sizeof(reply),&reply_length,&status,0);
	check(!r&&!status&&storage_luns[2].used&&storage_luns[2].read_only,
		"ipcbus AddLun defaults to read-only");
	if(!r){
		ipcbus_writer_reset(&w);
		ipcbus_write_map_begin(&w);
		ipcbus_write_key(&w,"lun");ipcbus_write_int(&w,2);
		ipcbus_write_map_end(&w);
		r=ipcbus_writer_finish(&w,&data,&length);
	}
	if(!r)r=selftest_wait_call(conn,STORAGE_BUS_PATH,"RemoveLun",data,length,
		reply,sizeof(reply),&reply_length,&status,0);
	check(!r&&!status&&!storage_luns[2].used,"ipcbus RemoveLun releases the target");
	ipcbus_writer_fini(&w);
	ipcbus_kconn_destroy(conn);
	char before[256],after[256];
	check(!usb_composite_get_functions(before,sizeof(before)),"read the current composition");
	check(usb_composite_set_functions("ums,unknown")==ENOENT&&
		!usb_composite_get_functions(after,sizeof(after))&&!strcmp(before,after),
		"reject an invalid composition without changing the active functions");
	check(!usb_composite_set_functions("ums,adb,cdc-ncm")&&
		!usb_composite_get_functions(after,sizeof(after))&&!strcmp(after,"ums,adb,cdc-ncm"),
		"select storage together with ADB and NCM");
	check(!usb_composite_set_functions(before),"restore the original composition");
	check(usb_composite_set_functions("ums,uas")==EBUSY,"reject two simultaneous storage transports");
}

static __attribute__((noinline)) void test_storage_cleanup(void){
	storage_command command;
	uint8_t cdb[6]={0x1b,0,0,0,2,0};
	clear_attention(0);
	storage_scsi_begin(&command,0,cdb,6);
	check(!command.status&&storage_luns[0].ejected,"eject the image before removing its LUN");
	storage_scsi_end(&command);
	cdb[0]=0x1e;cdb[4]=1;
	storage_scsi_begin(&command,0,cdb,6);
	check(!command.status&&storage_luns[0].prevent&&storage_lun_remove(0)==EBUSY,
		"an active command pins an ejected LUN even with PREVENT");
	storage_scsi_end(&command);
	check(!storage_lun_remove(0),"a late PREVENT cannot pin an unused ejected LUN");
}

static int storage_selftest(void){
	file*image=NULL;
	int r;
	passed=failed=0;
	log_debug("=== USB storage self test start ===");
	r=file_open(NULL,&image,"/tmp/usb-storage-test.img",FILE_RW|FILE_CREATE|FILE_EXCL);
	if(!r)
		r=file_truncate(image,STORAGE_TEST_IMAGE_SIZE);
	check(!r,"create a RAM-backed image fixture");
	if(r)goto out;
	r=storage_lun_add(0,"/tmp/usb-storage-test.img",false,true);
	check(!r,"add an image LUN");
	if(r)goto out;
	test_scsi();
	test_bot_cases();
	test_bot();
	test_uas_decode();
	test_uas();
	test_uas_stop_failure();
	test_uas_stream_unsupported();
	test_block_claim();
	test_control(image);
	test_storage_cleanup();
out:
	if(image){(void)file_remove(image);file_close(image);}
	log_info("=== USB storage self test: %u passed, %u failed ===",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(usb_storage,"usb-storage","USB storage self test",storage_selftest,SELFTEST_DEFAULT);
