/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "gunyah-rpc-test"
#include"../../virt/gunyah/gunyah-private.h"
#include<kernel/tests/selftest.h>
#include<kernel/core/log.h>
#include<kernel/core/cmdline.h>
#include<libfdt.h>
#include<errno.h>
#include<stdlib.h>
#include<string.h>

static unsigned passed,failed;
static bool hardware_test,identify_test,inventory_test;
static int hardware_result=ENODEV;

REGISTER_CMDLINE(gunyah_rm_test){
	.key="gunyah_rm_test",
	.type=cmd_cb_bool,
	.target.boolean=&hardware_test,
	.val_len=sizeof(hardware_test),
};

REGISTER_CMDLINE(gunyah_identify_test){
	.key="gunyah_identify_test",
	.type=cmd_cb_bool,
	.target.boolean=&identify_test,
	.val_len=sizeof(identify_test),
};

REGISTER_CMDLINE(gunyah_rm_info_test){
	.key="gunyah_rm_info_test",
	.type=cmd_cb_bool,
	.target.boolean=&inventory_test,
	.val_len=sizeof(inventory_test),
};

static bool check(bool ok,const char*message){
	if(ok)passed++;
	else failed++,log_error("FAIL: %s",message);
	return ok;
}

static void codec(void){
	uint8_t packet[GH_RM_PACKET_SIZE],data[500],out[500];
	for(unsigned i=0;i<sizeof(data);i++)data[i]=i;
	size_t length=0;
	check(!gh_rm_encode(0x1234,GH_RM_VM_CONFIG,data,sizeof(data),0,packet,&length)&&length==240&&
		!memcmp(packet,"\x21\x09\x34\x12\x09\x00\x00\x56",8),"request header matches the RM v1 wire format");
	check(!gh_rm_encode(0x1234,GH_RM_VM_CONFIG,data,sizeof(data),2,packet,&length)&&length==44&&
		packet[1]==8&&!memcmp(packet+8,data+464,36),"last continuation retains count, sequence and payload offset");
	check(gh_rm_encode(1,1,data,sizeof(data),3,packet,&length)==EINVAL,"reject a fragment beyond the request");
	check(gh_rm_encode(1,1,data,GH_RM_MAX_PAYLOAD+1,0,packet,&length)==EINVAL,"reject payloads beyond the protocol limit");
	check(!gh_rm_encode(7,GH_RM_GET_VMID,NULL,0,0,packet,&length)&&length==8&&packet[1]==1,"encode empty requests");
	gh_rm_message m;
	gh_rm_message_init(&m,out,sizeof(out));
	const uint8_t reply[]={0x21,0x06,0x34,0x12,0x09,0,0,0x56,0,0,0,0,0xaa,0xbb};
	check(!gh_rm_decode(&m,reply,sizeof(reply))&&!m.complete&&m.size==2,"decode a fragmented reply without exposing partial completion");
	const uint8_t cont[]={0x21,0x04,0x34,0x12,0x09,0,0,0x56,0xcc};
	check(!gh_rm_decode(&m,cont,sizeof(cont))&&m.complete&&m.size==3&&!memcmp(out,"\xaa\xbb\xcc",3),"reply error word is absent from continuation data");
	check(gh_rm_decode(&m,cont,sizeof(cont))==EPROTO&&!m.complete,"reject duplicate continuation after completion");
	gh_rm_message_init(&m,out,sizeof(out));
	check(gh_rm_decode(&m,cont,sizeof(cont))==EPROTO,"reject continuation without a first packet");
	for(unsigned byte=0;byte<8;byte++){
		gh_rm_message_init(&m,out,sizeof(out));
		check(gh_rm_decode(&m,reply,byte)==EPROTO,"reject truncated RPC headers");
	}
	for(unsigned byte=0;byte<8;byte++){
		memcpy(packet,cont,sizeof(cont));
		packet[byte]^=0x40;
		gh_rm_message_init(&m,out,sizeof(out));
		gh_rm_decode(&m,reply,sizeof(reply));
		check(gh_rm_decode(&m,packet,sizeof(cont))==EPROTO,"continuations must match all header fields");
	}
	gh_rm_message_init(&m,out,2);
	gh_rm_decode(&m,reply,sizeof(reply));
	check(gh_rm_decode(&m,cont,sizeof(cont))==EMSGSIZE&&!m.complete,"fragment overflow cannot complete a message");
	memcpy(packet,reply,sizeof(reply));
	packet[1]=0xfe;
	gh_rm_message_init(&m,out,sizeof(out));
	check(gh_rm_decode(&m,packet,sizeof(reply))==EPROTO,"reject reserved fragment count 63");
	packet[1]=2;
	gh_put_le32(packet+8,0x12345678);
	gh_rm_message_init(&m,out,sizeof(out));
	check(gh_rm_decode(&m,packet,sizeof(reply))==EBADMSG,"unknown RM errors cannot become successful replies");
	check(gh_rm_error(UINT32_MAX)==ENOTSUP&&gh_rm_error(3)==EPERM&&gh_rm_error(11)==EINVAL,"map known RM errors explicitly");
	uint8_t note[]={0x21,3,0,0,8,0,0x10,0x56,0x23,1,0,0,2,0,0,0};
	uint16_t vmid=0;
	unsigned status=0;
	gh_rm_message_init(&m,out,sizeof(out));
	check(!gh_rm_decode(&m,note,sizeof(note))&&!gh_rm_notification(&m,&vmid,&status)&&vmid==0x123&&status==2,"decode a READY notification with its full VMID");
	note[12]=7;
	gh_rm_message_init(&m,out,sizeof(out));
	gh_rm_decode(&m,note,sizeof(note));
	check(gh_rm_notification(&m,&vmid,&status)==EPROTO,"reject unknown VM states");
	note[4]=0xff;
	gh_rm_message_init(&m,out,sizeof(out));
	gh_rm_decode(&m,note,sizeof(note));
	check(gh_rm_notification(&m,&vmid,&status)==ENOTSUP,"identify unknown notification IDs for dispatcher drop");
}

static void vm_codec(void){
	uint8_t data[16]={0x23,1};
	gh_rm_message m={.id=GH_RM_VM_STATUS,.data=data,.capacity=sizeof(data),.type=3,.complete=true};
	uint16_t vmid;
	unsigned status;
	for(size_t size=0;size<8;size++){
		m.size=size;
		check(gh_rm_notification(&m,&vmid,&status)==EPROTO,"reject every truncated VM_STATUS payload");
	}
	m.size=9;
	check(gh_rm_notification(&m,&vmid,&status)==EPROTO,"reject trailing VM_STATUS payload bytes");
	m.size=8;data[2]=1;
	check(gh_rm_notification(&m,&vmid,&status)==EPROTO,"reject reserved VM_STATUS fields");
	data[2]=0;m.id=GH_RM_VM_EXITED;
	check(!gh_rm_notification(&m,&vmid,&status)&&vmid==0x123&&status==9,"decode an exit with no reason bytes");
	for(size_t size=0;size<8;size++){
		m.size=size;
		check(gh_rm_notification(&m,&vmid,&status)==EPROTO,"reject every truncated VM_EXITED header");
	}
	m.size=12;gh_put_le32(data+4,4);
	check(!gh_rm_notification(&m,&vmid,&status),"decode the complete declared VM exit reason");
	m.size=11;
	check(gh_rm_notification(&m,&vmid,&status)==EPROTO,"reject a truncated VM exit reason");
	m.size=13;
	check(gh_rm_notification(&m,&vmid,&status)==EPROTO,"reject trailing VM exit reason bytes");
}

static void memory_codec(void){
	uint8_t owner[12]={0};
	gh_put_le32(owner,0x45678);gh_put_le16(owner+4,0x123);gh_put_le32(owner+8,0xabcdef);
	gh_rm_message m={.data=owner,.size=sizeof(owner),.capacity=sizeof(owner),.type=3,.complete=true};
	gh_rm_memory_note note;
	for(unsigned i=0;i<2;i++){
		m.id=i?GH_RM_MEM_RELEASED:GH_RM_MEM_ACCEPTED;
		check(!gh_rm_memory_notification(&m,&note)&&note.vmid==0x123&&note.handle==0x45678&&note.tag==0xabcdef,
			"decode exact ACCEPTED and RELEASED owner notifications");
		for(size_t size=0;size<sizeof(owner);size++){
			m.size=size;
			check(gh_rm_memory_notification(&m,&note)==EPROTO,"reject every truncated owner notification");
		}
		m.size=sizeof(owner);owner[6]=1;
		check(gh_rm_memory_notification(&m,&note)==EPROTO,"owner notification reserved fields must be zero");
		owner[6]=0;
		m.size=13;
		check(gh_rm_memory_notification(&m,&note)==EPROTO,"reject trailing owner notification bytes");
		m.size=sizeof(owner);
	}
	uint8_t shared[48]={0};
	gh_put_le32(shared,0x45678);shared[5]=1;gh_put_le16(shared+8,3);
	gh_put_le32(shared+12,7);gh_put_le32(shared+16,0xabcdef);gh_put_le16(shared+20,1);
	gh_put_le16(shared+24,0x123);shared[26]=7;gh_put_le16(shared+28,1);
	gh_put_le64(shared+32,0x4000000);
	m=(gh_rm_message){.id=GH_RM_MEM_SHARED,.data=shared,.size=44,.capacity=sizeof(shared),.type=3,.complete=true};
	check(!gh_rm_memory_notification(&m,&note)&&note.vmid==3&&note.label==7&&note.tag==0xabcdef,
		"decode a variable SHARED notification with ACL and region sizes");
	for(size_t size=0;size<44;size++){
		m.size=size;
		check(gh_rm_memory_notification(&m,&note)==EPROTO,"reject every truncated SHARED notification");
	}
	m.size=48;
	check(gh_rm_memory_notification(&m,&note)==EPROTO,"reject trailing bytes outside the declared memory lists");
	gh_put_le16(shared+40,1);gh_put_le16(shared+46,0x123);
	check(!gh_rm_memory_notification(&m,&note),"accept a complete memory attribute list");
	shared[44]=4;
	check(gh_rm_memory_notification(&m,&note)==EPROTO,"reject an unknown memory attribute");
	shared[44]=0;gh_put_le16(shared+20,UINT16_MAX);
	check(gh_rm_memory_notification(&m,&note)==EPROTO,"bound ACL counts before reading entries");
	gh_put_le16(shared+20,1);gh_put_le16(shared+28,UINT16_MAX);
	check(gh_rm_memory_notification(&m,&note)==EPROTO,"bound region counts before reading sizes");
	gh_put_le16(shared+28,1);gh_put_le16(shared+40,UINT16_MAX);
	check(gh_rm_memory_notification(&m,&note)==EPROTO,"bound attribute counts before reading entries");
	gh_put_le16(shared+40,1);shared[7]=1;
	check(gh_rm_memory_notification(&m,&note)==EPROTO,"reject reserved SHARED header bits");
}

typedef struct fake_rm{
	uint8_t reply[GH_RM_PACKET_SIZE];
	uint8_t stale[4][GH_RM_PACKET_SIZE];
	size_t stale_lengths[4];
	size_t size;
	uint64_t clock;
	unsigned sends;
	unsigned receives;
	unsigned calls;
	unsigned mode;
	unsigned fragment;
	unsigned stale_count,stale_index;
	bool release_stale;
	bool blocked;
}fake_rm;

static int fake_send(void*data,const void*packet,size_t length,bool push){
	fake_rm*f=data;
	const uint8_t*p=packet;
	f->sends++;
	if(f->mode==20)return EPROTO;
	if(f->mode==7||f->mode==9){
		if(f->fragment==1&&!f->blocked){
			f->blocked=true;
			return EAGAIN;
		}
		if(f->mode==9&&f->fragment==1)return EAGAIN;
		unsigned fragment=f->fragment;
		size_t bytes=fragment==2?36:232;
		if(length!=bytes+8||p[0]!=0x21||p[1]!=(fragment?8:9)||push!=(fragment==2))return EPROTO;
		for(unsigned i=0;i<bytes;i++)if(p[8+i]!=(uint8_t)(fragment*232+i))return EPROTO;
		f->fragment++;
		if(!push)return 0;
	}else if(length<8||!push||p[0]!=0x21||p[1]!=1)return EPROTO;
	if(push){f->calls++;f->release_stale=f->calls>1;}
	memcpy(f->reply,p,8);
	f->reply[1]=2;
	gh_put_le32(f->reply+8,f->mode==3?3:0);
	if(f->mode==18)gh_put_le32(f->reply+8,0x1234);
	f->size=12;
	if(gh_get_le32(p+4)==GH_RM_VM_ALLOC&&f->mode!=3){
		gh_put_le32(f->reply+12,f->mode==19?0x45:0x123);
		f->size+=4;
	}
	if(gh_get_le32(p+4)==GH_RM_GET_VMID){
		gh_put_le32(f->reply+12,3);
		f->size=16;
	}
	if(gh_get_le32(p+4)==GH_RM_VM_RESOURCES){
		if(length!=12||gh_get_le32(p+8)!=3)return EPERM;
		if(f->mode==17){gh_put_le32(f->reply+8,3);return 0;}
		memset(f->reply+12,0,92);
		gh_put_le32(f->reply+12,f->mode==14?UINT32_MAX:2);
		uint8_t*cpu=f->reply+16,*memory=cpu+44;
		cpu[0]=4;
		gh_put_le16(cpu+2,1);
		gh_put_le64(cpu+12,UINT64_C(0x123456789abcdef0));
		gh_put_le32(cpu+24,42);
		memory[0]=9;
		if(f->mode==15)memory[1]=1;
		gh_put_le16(memory+2,3);
		gh_put_le64(memory+28,UINT64_C(0x100000000));
		gh_put_le64(memory+36,UINT64_C(0x200000000));
		f->size=f->mode==16?103:104;
	}
	if(f->mode==1)f->reply[2]^=1;
	if(f->mode==4)f->reply[4]^=1;
	if(f->mode==5)f->size=13;
	if(f->mode==6){
		gh_put_le32(f->reply+12,0);
		f->size=16;
	}
	if(f->mode==10){
		gh_put_le32(f->reply+12,3);
		f->size=16;
	}
	if(f->mode==11&&f->calls==1){
		memcpy(f->stale[0],f->reply,f->size);
		f->stale_lengths[0]=f->size;
		f->stale_count=1;
		f->size=0;
	}else if(f->mode==12&&f->calls==1){
		uint8_t*first=f->stale[0],*continuation=f->stale[1];
		memset(first,0,GH_RM_PACKET_SIZE);
		memset(continuation,0,GH_RM_PACKET_SIZE);
		first[0]=continuation[0]=0x21;
		first[1]=(1U<<2)|2;
		continuation[1]=1U<<2;
		memcpy(first+2,p+2,6);
		memcpy(continuation+2,p+2,6);
		memcpy(first+12,"old0",4);
		memcpy(continuation+8,"old1",4);
		f->stale_lengths[0]=16;
		f->stale_lengths[1]=12;
		f->stale_count=2;
		f->size=0;
	}
	if(f->mode==21){
		for(unsigned i=0;i<2;i++){
			uint8_t*note=f->stale[i];
			memzero(note,GH_RM_PACKET_SIZE);note[0]=0x21;note[1]=i?4:7;
			gh_put_le16(note+2,0x3344);gh_put_le32(note+4,0xdeadbeef);
			f->stale_lengths[i]=12;
		}
		f->stale_count=2;f->stale_index=0;f->release_stale=true;
	}
	if(f->mode==22){
		for(unsigned i=0;i<4;i++){
			uint8_t*part=f->stale[i];
			memzero(part,GH_RM_PACKET_SIZE);part[0]=0x21;
			if(i%2==0){
				part[1]=i?4:7;gh_put_le16(part+2,0x3344);gh_put_le32(part+4,0xdeadbeef);
				f->stale_lengths[i]=12;
			}else{
				part[1]=i==1?6:4;memcpy(part+2,p+2,6);
				if(i==1){gh_put_le16(part+12,3);f->stale_lengths[i]=14;}else f->stale_lengths[i]=10;
			}
		}
		f->stale_count=4;f->stale_index=0;f->release_stale=true;f->size=0;
	}
	return 0;
}

static int fake_recv(void*data,void*packet,size_t*length){
	fake_rm*f=data;
	f->receives++;
	if(f->mode==2)return EAGAIN;
	if(f->release_stale&&f->stale_index<f->stale_count){
		unsigned index=f->stale_index++;
		size_t size=f->stale_lengths[index];
		if(*length<size)return EMSGSIZE;
		memcpy(packet,f->stale[index],size);
		*length=size;
		return 0;
	}
	if((f->mode==8||f->mode==7)&&f->receives==1){
		const uint8_t note[]={0x21,3,0,0,8,0,0x10,0x56,0x23,1,0,0,2,0,0,0};
		if(*length<sizeof(note))return EMSGSIZE;
		memcpy(packet,note,sizeof(note));
		*length=sizeof(note);
		return 0;
	}
	if(!f->size)return EAGAIN;
	if(*length<f->size)return EMSGSIZE;
	memcpy(packet,f->reply,f->size);
	*length=f->size;
	f->size=0;
	return 0;
}

static uint64_t fake_now(void*data){return ((fake_rm*)data)->clock;}
static void fake_yield(void*data){((fake_rm*)data)->clock+=100;}
static const gh_rm_io fake_io={.send=fake_send,.recv=fake_recv,.now=fake_now,.yield=fake_yield};

static bool fake_reserved(void*data,uint16_t vmid){(void)data;return vmid==0x45;}

static void init_fake(gh_rm*rm,fake_rm*f){
	gh_rm_init(rm,&fake_io,f);
	rm->self_vmid=3;
}

static void unknown_notifications(void){
	gh_rm*rm=zalloc(sizeof(*rm));
	if(!check(!!rm,"allocate unknown notification dispatcher model"))return;
	fake_rm f={.mode=21};
	init_fake(rm,&f);
	uint16_t vmid;
	check(!gh_rm_query_vmid(rm,&vmid)&&vmid==3&&!rm->poisoned&&rm->dropped==1,
		"a fragmented unknown notification never consumes or fails a pending reply");
	f.stale_count=1;f.stale_index=0;f.stale[0][1]=3;f.stale_lengths[0]=11;
	check(!gh_rm_poll(rm)&&!rm->poisoned&&rm->dropped==2,
		"an unknown notification outside a waiter is a logged drop");
	f=(fake_rm){.mode=22};
	init_fake(rm,&f);
	check(!gh_rm_query_vmid(rm,&vmid)&&vmid==3&&!rm->poisoned&&!rm->note_ignoring&&rm->dropped==1,
		"unknown notification fragments cannot consume interleaved reply fragments");
	free(rm);
}

static void transactions(void){
	gh_rm*rm=zalloc(sizeof(*rm));
	if(!check(!!rm,"allocate isolated RM channel"))return;
	fake_rm f={0};
	gh_rm_vm vm={0};
	gh_rm_init(rm,&fake_io,&f);
	check(gh_rm_vm_alloc(rm,&vm)==ENODEV&&!f.sends,"refuse allocation before identifying the host VM");
	uint16_t self;
	check(!gh_rm_query_vmid(rm,&self)&&self==3,"identify and retain the host VM before any lifecycle changes");
	check(!gh_rm_vm_alloc(rm,&vm)&&vm.vmid==0x123&&rm->vms==&vm,"allocate and retain an RM VM with a validated reply");
	vm.status=3;
	unsigned before=f.sends;
	check(gh_rm_vm_dealloc(&vm)==EBUSY&&f.sends==before&&vm.allocated,"running VMs cannot use empty-VM teardown");
	vm.status=5;
	check(!gh_rm_vm_dealloc(&vm)&&!vm.allocated&&!rm->vms,"deallocate an empty VM only after acknowledgement");
	for(unsigned mode=1;mode<=6;mode++){
		f=(fake_rm){.mode=mode};
		vm=(gh_rm_vm){0};
		init_fake(rm,&f);
		int result=gh_rm_vm_alloc(rm,&vm);
		if(mode==3){
			check(result==EPERM&&!rm->poisoned&&!vm.allocated,"a known RM refusal leaves the channel usable");
			continue;
		}
		check(result!=0&&rm->poisoned&&vm.uncertain&&!vm.allocated,"ambiguous allocation quarantines the VM and channel");
		before=f.sends;
		check(gh_rm_vm_alloc(rm,&(gh_rm_vm){0})==EIO&&f.sends==before,"a quarantined channel never issues another request");
	}
	f=(fake_rm){0};
	vm=(gh_rm_vm){0};
	init_fake(rm,&f);
	gh_rm_vm_alloc(rm,&vm);
	f.mode=2;
	check(gh_rm_vm_dealloc(&vm)==ETIMEDOUT&&vm.allocated&&!vm.uncertain&&!rm->poisoned&&rm->vms==&vm,
		"lost teardown acknowledgement retains ownership for a sequenced retry");
	f=(fake_rm){0};
	vm=(gh_rm_vm){0};
	init_fake(rm,&f);
	gh_rm_vm_alloc(rm,&vm);
	uint8_t retry_reply[4];
	size_t retry_length;
	check(!gh_rm_vm_dealloc(&vm)&&!vm.allocated&&!rm->vms,"deallocation retry confirms a previously lost acknowledgement");
	f=(fake_rm){.mode=11};
	init_fake(rm,&f);
	check(gh_rm_call(rm,GH_RM_GET_VMID,NULL,0,retry_reply,sizeof(retry_reply),&retry_length)==ETIMEDOUT&&!rm->poisoned,
		"a fully sent request may time out without poisoning its ordered channel");
	check(!gh_rm_call(rm,GH_RM_GET_VMID,NULL,0,retry_reply,sizeof(retry_reply),&retry_length)&&rm->dropped==1&&
		gh_get_le32(retry_reply)==3,"a delayed reply is discarded and cannot complete the next transaction");
	f=(fake_rm){.mode=12};
	init_fake(rm,&f);
	check(gh_rm_call(rm,GH_RM_GET_VMID,NULL,0,retry_reply,sizeof(retry_reply),&retry_length)==ETIMEDOUT&&!rm->poisoned,
		"a fragmented reply may arrive after its waiter has expired");
	check(!gh_rm_call(rm,GH_RM_GET_VMID,NULL,0,retry_reply,sizeof(retry_reply),&retry_length)&&rm->dropped==1&&
		gh_get_le32(retry_reply)==3,"out-of-order fragments are drained before the current reply");
	init_fake(rm,&f);
	rm->sequence=UINT16_MAX+1U;
	before=f.sends;
	check(gh_rm_call(rm,GH_RM_GET_VMID,NULL,0,NULL,0,NULL)==EOVERFLOW&&f.sends==before,"sequence exhaustion cannot reuse an old transaction ID");
	uint8_t data[500];
	for(unsigned i=0;i<sizeof(data);i++)data[i]=i;
	f=(fake_rm){.mode=7};
	init_fake(rm,&f);
	check(!gh_rm_call(rm,GH_RM_VM_CONFIG,data,sizeof(data),NULL,0,NULL)&&f.fragment==3&&f.sends==4&&f.blocked&&f.receives>=3,
		"retry a full queue without skipping, duplicating or prematurely pushing request fragments");
	f=(fake_rm){.mode=9};
	init_fake(rm,&f);
	check(gh_rm_call(rm,GH_RM_VM_CONFIG,data,sizeof(data),NULL,0,NULL)==ETIMEDOUT&&rm->poisoned&&f.fragment==1,
		"a partially transmitted request cannot be reused after a send timeout");
	f=(fake_rm){0};
	vm=(gh_rm_vm){0};
	init_fake(rm,&f);
	gh_rm_vm_alloc(rm,&vm);
	f=(fake_rm){.mode=8};
	uint8_t reply[4];
	size_t length;
	check(!gh_rm_call(rm,GH_RM_GET_VMID,NULL,0,reply,sizeof(reply),&length)&&length==4&&gh_get_le32(reply)==3&&vm.status==2,
		"a VM notification preceding a reply cannot satisfy or corrupt the pending request");
	f=(fake_rm){.mode=10};
	vm=(gh_rm_vm){0};
	init_fake(rm,&f);
	check(gh_rm_vm_alloc(rm,&vm)==EPROTO&&rm->poisoned,"an allocation reply must never hand back the host VMID");
	f=(fake_rm){0};
	init_fake(rm,&f);
	vm=(gh_rm_vm){.rm=rm,.allocated=true,.vmid=3};
	check(gh_rm_vm_dealloc(&vm)==EPERM&&!f.sends,"host VMID teardown is forbidden even if local tracking is corrupt");
	free(rm);
}

static void device_tree(void){
	uint8_t tree[768] __attribute__((aligned(8)));
	if(!check(!fdt_create_empty_tree(tree,sizeof(tree)),"create DT binding fixture"))return;
	int parent=fdt_add_subnode(tree,0,"hypervisor");
	fdt_setprop_string(tree,parent,"compatible","gunyah-hypervisor");
	fdt_setprop_u32(tree,parent,"#address-cells",2);
	fdt_setprop_u32(tree,parent,"#size-cells",0);
	int child=fdt_add_subnode(tree,parent,"resource-manager");
	fdt_setprop_string(tree,child,"compatible","gunyah-resource-manager");
	fdt64_t caps[]={cpu_to_fdt64(0x123456789ULL),cpu_to_fdt64(0x23456789aULL)};
	fdt_setprop(tree,child,"reg",caps,sizeof(caps));
	fdt ptr=tree;
	of_node node={.fdt=&ptr,.node=child};
	uint64_t tx,rx;
	check(!gh_rm_dt_caps(&node,&tx,&rx)&&tx==0x123456789ULL&&rx==0x23456789aULL,"upstream DT capabilities retain all64 bits without MMIO translation");
	fdt_setprop_string(tree,parent,"compatible","qcom,gunyah-hypervisor");
	child=fdt_subnode_offset(tree,parent,"resource-manager");
	node.node=child;
	check(!gh_rm_dt_caps(&node,&tx,&rx),"downstream hypervisor parent uses the common capability binding");
	fdt_setprop_u32(tree,parent,"#size-cells",1);
	node.node=fdt_subnode_offset(tree,parent,"resource-manager");
	check(gh_rm_dt_caps(&node,&tx,&rx)==EINVAL,"reject MMIO-shaped reg tuples for capability IDs");
}

static void identification(void){
	gh_hyp hyp={0};
	uint64_t features[]={BIT(2)|BIT(5),UINT64_C(0x123456789abcdef0),BIT(63)};
	uint64_t api=BIT(15)|1;
	check(!gh_hyp_decode(&hyp,api,features,false)&&hyp.api==api&&
		!memcmp(hyp.features,features,sizeof(features))&&!hyp.legacy,
		"identify retains the raw API and all feature words");
	check(!gh_hyp_decode(&hyp,api,features,true)&&hyp.legacy,"identify preserves the downstream transport");
	check(gh_hyp_decode(&hyp,api|BIT(14),features,false)==ENOTSUP,"reject big endian hypercall ABI");
	check(gh_hyp_decode(&hyp,1,features,false)==ENOTSUP,"reject 32 bit hypercall ABI");
	check(gh_hyp_decode(&hyp,BIT(15)|2,features,false)==ENOTSUP,"reject unsupported hypercall API versions");
	features[0]=BIT(5);
	check(gh_hyp_decode(&hyp,api,features,false)==ENOTSUP&&hyp.features[0]==BIT(5)&&hyp.api==api,
		"retain identify results when message queues are unavailable");
}

static void resource_inventory(void){
	gh_rm*rm=zalloc(sizeof(*rm));
	if(!check(!!rm,"allocate read-only resource query fixture"))return;
	fake_rm f={0};
	gh_rm_resource*items=NULL;
	unsigned count=0;
	gh_rm_init(rm,&fake_io,&f);
	check(gh_rm_query_resources(rm,&items,&count)==ENODEV&&!f.sends,
		"resource query refuses to guess the caller VMID");
	uint16_t self;
	check(!gh_rm_query_vmid(rm,&self)&&self==3,"identify self before querying resources");
	check(!gh_rm_query_resources(rm,&items,&count)&&count==2&&f.sends==2&&!rm->vms,
		"query only self resources without a VM allocation");
	if(items&&count==2){
		check(items[0].type==4&&items[0].partner==1&&items[0].cap==UINT64_C(0x123456789abcdef0)&&
			items[0].irq==42,"decode vCPU metadata and the reported peer VMID");
		check(items[1].base==UINT64_C(0x100000000)&&items[1].size==UINT64_C(0x200000000),
			"retain 64 bit address range metadata without mapping it");
	}
	free(items);
	for(unsigned mode=14;mode<=16;mode++){
		f=(fake_rm){.mode=mode};
		init_fake(rm,&f);
		items=NULL;
		count=0;
		check(gh_rm_query_resources(rm,&items,&count)==EPROTO&&rm->poisoned&&!items&&!count,
			"reject oversized counts, reserved fields and truncated resource tables");
	}
	f=(fake_rm){.mode=17};
	init_fake(rm,&f);
	check(gh_rm_query_resources(rm,&items,&count)==EPERM&&!rm->poisoned&&!items&&!count,
		"an RM refusal of self resource metadata leaves the channel usable");
	free(rm);
}

typedef struct candidate_model{
	gh_rm*rm;
	fake_rm transport;
	uint64_t live_tx,live_rx;
	unsigned probes;
	unsigned mode;
	bool bound;
}candidate_model;

static int validate_model(of_node*node,void*data){
	candidate_model*m=data;
	uint64_t tx,rx;
	m->probes++;
	int result=gh_rm_dt_caps(node,&tx,&rx);
	if(result)return result;
	m->transport=(fake_rm){.mode=m->mode};
	gh_rm_init(m->rm,&fake_io,&m->transport);
	if(tx!=m->live_tx||rx!=m->live_rx)return EINVAL;
	uint16_t vmid;
	result=gh_rm_query_vmid(m->rm,&vmid);
	m->bound=!result;
	return result;
}

static void duplicate_nodes(void){
	static uint64_t storage[512];
	fdt tree=storage;
	static const char*const names[]={"qcom,resource-manager-rpc@2a3608d14d065fa0",
		"qcom,resource-manager-rpc@c987ce9f1370af7d"};
	static const uint64_t caps[][2]={{UINT64_C(0x2a3608d14d065fa0),UINT64_C(0x2a3608d14d06abf8)},
		{UINT64_C(0xc987ce9f1370af7d),UINT64_C(0xc987ce9f13701b59)}};
	fdt32_t irqs[]={0,cpu_to_fdt32(960),cpu_to_fdt32(1),0,cpu_to_fdt32(961),cpu_to_fdt32(1)};
	int parent,node;
	if(!check(!fdt_create_empty_tree(tree,sizeof(storage)),"create runtime RM duplicate fixture"))return;
	node=fdt_add_subnode(tree,0,"intc");
	if(node<0||fdt_setprop_u32(tree,node,"phandle",1)||
		fdt_setprop_u32(tree,node,"#interrupt-cells",3))goto bad;
	parent=fdt_add_subnode(tree,0,"hypervisor");
	if(parent<0||fdt_setprop_string(tree,parent,"compatible","qcom,gunyah-hypervisor")||
		fdt_setprop_u32(tree,parent,"#address-cells",2)||fdt_setprop_u32(tree,parent,"#size-cells",0)||
		fdt_setprop_u32(tree,parent,"interrupt-parent",1))goto bad;
	for(unsigned i=2;i-->0;){
		node=fdt_add_subnode(tree,parent,names[i]);
		fdt64_t reg[]={cpu_to_fdt64(caps[i][0]),cpu_to_fdt64(caps[i][1])};
		static const char compatible[]="gunyah-resource-manager\0qcom,resource-manager-1-0\0qcom,resource-manager";
		if(node<0||fdt_setprop(tree,node,"compatible",compatible,sizeof(compatible))||
			fdt_setprop(tree,node,"reg",reg,sizeof(reg))||fdt_setprop(tree,node,"interrupts",irqs,sizeof(irqs)))goto bad;
	}
	of_node first={.fdt=&tree,.node=fdt_subnode_offset(tree,parent,names[0])};
	of_node second={.fdt=&tree,.node=fdt_subnode_offset(tree,parent,names[1])};
	uint64_t tx,rx;
	check(!gh_rm_dt_caps(&first,&tx,&rx)&&tx==caps[0][0]&&rx==caps[0][1],"preserve original RM capability pair");
	check(!gh_rm_dt_caps(&second,&tx,&rx)&&tx==caps[1][0]&&rx==caps[1][1],"parse boot-added RM capability pair");
	check(gh_rm_dt_same_irqs(&second,&first),"skip second runtime RM sharing bound TX/RX IRQs");
	check(!gh_rm_dt_same_irqs(&first,&first),"the bound node is not its own duplicate");
	gh_rm*rm=zalloc(sizeof(*rm));
	if(!check(!!rm,"allocate preferred RM candidate model"))return;
	of_node selected;
	candidate_model model={.rm=rm,.live_tx=caps[1][0],.live_rx=caps[1][1]};
	check(!gh_rm_dt_select(&first,&selected,validate_model,&model)&&selected.node==second.node&&
		model.bound&&model.probes==1&&model.transport.calls==1&&rm->self_vmid==3&&
		rm->reply_error_valid&&!rm->reply_error,"validate injected live candidate without sending on stale static caps");
	model=(candidate_model){.rm=rm};
	check(gh_rm_dt_select(&first,&selected,validate_model,&model)==EINVAL&&!model.bound&&
		model.probes==1&&!model.transport.calls,"both stale candidates leave RM unbound after one preferred validation");
	model=(candidate_model){.rm=rm,.live_tx=caps[0][0],.live_rx=caps[0][1]};
	check(gh_rm_dt_select(&first,&selected,validate_model,&model)==EINVAL&&!model.bound&&
		model.probes==1&&!model.transport.calls,"preferred refusal never falls back to an older DT candidate");
	model=(candidate_model){.rm=rm,.live_tx=caps[1][0],.live_rx=caps[1][1],.mode=2};
	check(gh_rm_dt_select(&first,&selected,validate_model,&model)==ETIMEDOUT&&!model.bound&&
		model.probes==1&&model.transport.calls==1&&!rm->reply_error_valid,
		"preferred timeout leaves RM unbound without a fallback query");
	irqs[4]=cpu_to_fdt32(962);
	fdt_setprop(tree,second.node,"interrupts",irqs,sizeof(irqs));
	check(!gh_rm_dt_same_irqs(&second,&first),"distinct RM IRQ pairs keep their probe behaviour");
	irqs[4]=cpu_to_fdt32(961);
	fdt_setprop(tree,second.node,"interrupts",irqs,sizeof(irqs));
	fdt_setprop_string(tree,second.node,"status","disabled");
	check(!gh_rm_dt_same_irqs(&second,&first),"disabled RM nodes are not duplicate candidates");
	fdt_del_node(tree,second.node);
	first.node=fdt_subnode_offset(tree,parent,names[0]);
	model=(candidate_model){.rm=rm,.live_tx=caps[0][0],.live_rx=caps[0][1]};
	check(!gh_rm_dt_select(&first,&selected,validate_model,&model)&&selected.node==first.node&&
		model.bound&&model.probes==1&&model.transport.calls==1,"single enabled RM candidate validates before binding");
	model.transport=(fake_rm){.mode=17};
	init_fake(rm,&model.transport);
	gh_rm_resource*items=NULL;
	unsigned count=0;
	check(gh_rm_query_resources(rm,&items,&count)==EPERM&&rm->reply_error_valid&&rm->reply_error==3,
		"retain raw RM refusal code for transport diagnostics");
	model.transport=(fake_rm){.mode=18};
	gh_rm_init(rm,&fake_io,&model.transport);
	uint16_t vmid;
	check(gh_rm_query_vmid(rm,&vmid)==EBADMSG&&rm->reply_error_valid&&rm->reply_error==0x1234,
		"retain unknown raw RM status even when the reply decoder rejects it");
	gh_rm_io guarded=fake_io;
	guarded.vmid_reserved=fake_reserved;
	model.transport=(fake_rm){.mode=19};
	gh_rm_init(rm,&guarded,&model.transport);
	rm->self_vmid=3;
	gh_rm_vm refused={0};
	check(gh_rm_vm_alloc(rm,&refused)==EPROTO&&rm->poisoned&&refused.uncertain&&!refused.allocated&&
		!rm->vms&&model.transport.calls==1&&gh_rm_vm_dealloc(&refused)==EINVAL&&model.transport.calls==1,
		"a reserved allocation reply permits no lifecycle call or deallocation");
	model.transport=(fake_rm){.mode=20};
	init_fake(rm,&model.transport);
	gh_rm_vm ambiguous={0};
	check(gh_rm_vm_alloc(rm,&ambiguous)==EPROTO&&rm->poisoned&&ambiguous.uncertain&&
		!ambiguous.allocated&&model.transport.sends==1&&!model.transport.calls,
		"an unknown send result cannot prove that the request had no side effects");
	free(rm);
	int secure=fdt_add_subnode(tree,0,"secure-loader");
	if(secure<0||fdt_setprop_string(tree,secure,"compatible","qcom,gh-secure-vm-loader")||
		fdt_setprop_u32(tree,secure,"qcom,vmid",0x45))goto bad;
	of_node root={.fdt=&tree,.node=0};
	check(gh_rm_dt_vmid_reserved(&root,0x45)&&!gh_rm_dt_vmid_reserved(&root,0x123),
		"firmware VM exclusions come from DT rather than fixed VMIDs");
	fdt_setprop_string(tree,secure,"status","disabled");
	check(gh_rm_dt_vmid_reserved(&root,0x45),"a disabled loader does not establish that its firmware VM is absent");
	fdt_delprop(tree,secure,"qcom,vmid");
	check(gh_rm_dt_vmid_reserved(&root,0x123),"malformed firmware identity declarations fail closed");
	return;
bad:
	check(false,"populate real runtime RM nodes");
}

static int rpc_selftest(void){
	passed=failed=0;
	codec();
	vm_codec();
	memory_codec();
	unknown_notifications();
	transactions();
	device_tree();
	identification();
	resource_inventory();
	duplicate_nodes();
	log_info("Gunyah RM RPC self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

static void early_hardware_test(void){
	if(identify_test||inventory_test||!hardware_test)return;
	log_info("early RM diagnostic begin before general device probing");
	hardware_result=gh_rm_diagnostic();
	if(!hardware_result)log_info("early RM diagnostic passed");
	else if(hardware_result==ENODEV)log_warn("early RM diagnostic unavailable: %s",strerror(hardware_result));
	else log_error("early RM diagnostic failed: %s",strerror(hardware_result));
}

static void identify_hardware_test(void){
	if(!identify_test&&!inventory_test)return;
	log_info("read-only hypervisor identification begin after device probing");
	int result=gh_identify_diagnostic(inventory_test);
	if(result)log_info("read-only identification result: %s",strerror(result));
}

static int hardware_selftest(void){return hardware_test?hardware_result:ENODEV;}

REGISTER_TASK_INIT(early_hardware_test);
REGISTER_PROBE_INIT(identify_hardware_test);
REGISTER_DRIVER_SELFTEST(gunyah_rpc,"gunyah-rpc","Gunyah RM wire format and transaction ownership",rpc_selftest,SELFTEST_DEFAULT);
REGISTER_DRIVER_SELFTEST(gunyah_rm,"gunyah-rm","Gunyah RM identification and empty VM teardown",hardware_selftest,SELFTEST_ALLOW_ENODEV);
