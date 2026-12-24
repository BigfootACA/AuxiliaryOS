/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "gunyah-rpc-test"
#include"../../virt/gunyah/gunyah-private.h"
#include"../../virt/gunyah/memory.h"
#include<kernel/mm/page.h>
#include<kernel/tests/selftest.h>
#include<kernel/core/log.h>
#include<kernel/core/driver.h>
#include<kernel/task/task-api.h>
#include<libfdt.h>
#include<kernel/core/of.h>
#include<errno.h>
#include<stdlib.h>
#include<string.h>

static unsigned passed,failed;

static bool check(bool ok,const char*message){
	if(ok)passed++;
	else failed++,log_error("FAIL: %s",message);
	return ok;
}

static void abi_vectors(void){
	static const uint8_t modern_share[]={
		0x01,0x00,0x02,0x00,0x44,0x33,0x22,0x11,
		0x02,0x00,0x00,0x00,0x23,0x01,0x07,0x00,
		0x45,0x00,0x04,0x00,0x02,0x00,0x00,0x00,
		0x00,0x00,0x00,0x10,0x00,0x00,0x00,0x00,
		0x00,0x20,0x00,0x00,0x00,0x00,0x00,0x00,
		0x00,0x00,0x00,0x04,0x00,0x00,0x00,0x00,
		0x30,0x00,0x00,0x00,0x00,0x00,0x00,0x00,
		0x00,0x00,0x00,0x00
	};
	static const uint8_t legacy_share[]={
		0x01,0x00,0x02,0x00,0x44,0x33,0x22,0x11,
		0x02,0x00,0x00,0x00,0x23,0x01,0x07,0x00,
		0x45,0x00,0x04,0x00,0x02,0x00,0x00,0x00,
		0x00,0x00,0x00,0x10,0x00,0x00,0x00,0x00,
		0x00,0x20,0x00,0x00,0x00,0x00,0x00,0x00,
		0x00,0x00,0x00,0x04,0x00,0x00,0x00,0x00,
		0x30,0x00,0x00,0x00,0x00,0x00,0x00,0x00,
		0x00,0x00,0x00,0x00
	};
	static const uint8_t modern_acl_width[]={0x78,0x56,0x00,0x00};
	static const uint8_t legacy_acl_width[]={0x78,0x56,0x34,0x12};
	static const uint8_t resource[]={
		0x04,0x00,0x01,0x00,0x78,0x56,0x34,0x12,
		0xf0,0xde,0xbc,0x9a,0xef,0xcd,0xab,0x89,
		0x67,0x45,0x23,0x01,0x40,0x30,0x20,0x10,
		0x2a,0x00,0x00,0x00,0x00,0x00,0x00,0x00,
		0x01,0x00,0x00,0x00,0x00,0x00,0x20,0x00,
		0x00,0x00,0x00,0x00
	};
	static const uint8_t config[]={
		0x34,0x12,0x02,0x00,0x01,0xef,0xcd,0xab,
		0x00,0x10,0x00,0x00,0x00,0x00,0x00,0x00,
		0x00,0x00,0x20,0x00,0x00,0x00,0x00,0x00,
		0x00,0x00,0x40,0x00,0x00,0x00,0x00,0x00,
		0x00,0x00,0x01,0x00,0x00,0x00,0x00,0x00
	};
	static const uint8_t paging[]={
		0x34,0x12,0x00,0x00,0x01,0x00,0x00,0x00,
		0x00,0x00,0x00,0x80,0x00,0x00,0x00,0x00,
		0x00,0x20,0x00,0x00,0x00,0x00,0x00,0x00
	};
	static const uint8_t layout[]={
		0x34,0x12,0x00,0x00,0x01,0x00,0x00,0x00,
		0x00,0x00,0x00,0x40,0x00,0x00,0x00,0x00,
		0x00,0x00,0x10,0x00,0x00,0x00,0x00,0x00
	};
	check(GH_HYP_MODERN_MSGQ_SEND==UINT64_C(0xc600801b)&&
		GH_HYP_MODERN_MSGQ_RECV==UINT64_C(0xc600801c)&&
		GH_HYP_LEGACY_MSGQ_SEND==GH_HYP_MODERN_MSGQ_SEND&&
		GH_HYP_LEGACY_MSGQ_RECV==GH_HYP_MODERN_MSGQ_RECV&&
		GH_HYP_DOWNSTREAM_MSGQ_SEND==UINT64_C(0x601b)&&
		GH_HYP_DOWNSTREAM_MSGQ_RECV==UINT64_C(0x601c),
		"golden hypercall IDs cover both reference and compatibility queues");
	check(GH_RM_MEM_LEND==0x51000012U&&GH_RM_MEM_SHARE==0x51000013U&&
		GH_RM_MEM_RECLAIM==0x51000015U&&GH_RM_MEM_APPEND==0x51000018U&&
		GH_RM_VM_AUTH==0x5600000aU&&GH_RM_VM_DEMAND_PAGING==0x56000033U&&
		GH_RM_VM_ADDRESS_LAYOUT==0x56000034U,"golden RM IDs cover both ABI call sets");
	check(GH_RM_ERROR_UNIMPLEMENTED==UINT32_MAX&&GH_RM_ERROR_IRQ_RELEASED==17&&
		GH_HYP_ERROR_MSGQ_EMPTY==60&&GH_HYP_ERROR_MSGQ_FULL==61&&
		GH_RM_VM_STATUS_RESET_FAILED==12,"golden status and error values match reference headers");
	check(sizeof(modern_share)==60&&sizeof(legacy_share)==60&&
		!memcmp(modern_share,legacy_share,sizeof(modern_share))&&
		gh_get_le16(modern_share+8)==2&&gh_get_le16(modern_share+10)==0&&
		gh_get_le32(legacy_share+8)==2,"modern and legacy share vectors retain common fields");
	check(gh_get_le16(modern_acl_width)==0x5678&&gh_get_le16(modern_acl_width+2)==0&&
		gh_get_le32(legacy_acl_width)==0x12345678,"share vectors lock the ABI ACL count widths");
	check(sizeof(resource)==44&&resource[0]==GH_RM_RESOURCE_VCPU&&
		gh_get_le32(resource+4)==0x12345678&&gh_get_le64(resource+12)==UINT64_C(0x0123456789abcdef)&&
		gh_get_le32(resource+24)==42&&gh_get_le64(resource+28)==UINT64_C(0x100000000),
		"resource entry vector keeps handles, capabilities and ranges");
	check(sizeof(config)==40&&gh_get_le16(config)==0x1234&&gh_get_le32(config+4)==0xabcdef01&&
		gh_get_le64(config+8)==0x1000&&gh_get_le64(config+24)==0x400000,
		"config image vector locks little-endian offsets and sizes");
	check(sizeof(paging)==24&&sizeof(layout)==24&&gh_get_le32(paging+4)==1&&
		gh_get_le64(paging+8)==UINT64_C(0x80000000)&&gh_get_le32(layout+4)==1&&
		gh_get_le64(layout+8)==UINT64_C(0x40000000),
		"modern paging and address-layout vectors retain their range fields");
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
	check(!gh_rm_decode(&m,packet,sizeof(reply))&&m.error==0x12345678&&m.complete,
		"complete unknown RM errors remain available to the transaction layer");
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
	m.id=GH_RM_VM_STATUS;m.size=8;data[4]=GH_RM_VM_STATUS_RESET_FAILED;
	check(!gh_rm_notification(&m,&vmid,&status)&&status==GH_RM_VM_STATUS_RESET_FAILED,
		"accept the reference RESET_FAILED VM status");
	for(size_t size=0;size<8;size++){
		m.size=size;
		check(gh_rm_notification(&m,&vmid,&status)==EPROTO,"reject every truncated VM_EXITED header");
	}
	m.id=GH_RM_VM_EXITED;m.size=12;gh_put_le32(data+4,4);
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
	gh_rm_note wire={0};
	check(!gh_rm_codec_modern.decode_note(GH_RM_MEM_SHARED,shared,44,&wire)&&wire.vmid==3&&
		wire.label==7&&wire.tag==0xabcdef,"production note codec validates SHARED sections");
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

typedef struct eager_faults{
	unsigned assigns,restores,creates,appends,reclaims;
	unsigned fail_assign,fail_restore,fail_create,fail_reclaim;
	unsigned acls[1+GH_MEM_MAX_PAYLOAD_PARCELS],regions[1+GH_MEM_MAX_PAYLOAD_PARCELS];
	uint32_t reclaimed[2+GH_MEM_MAX_PAYLOAD_PARCELS];
	bool lose_append,deny_append,lose_reclaim,duplicate_handle,bad_owner;
}eager_faults;

#define EAGER_FIRST_HANDLE 0x45678U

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
	uint32_t parcel_label,reclaim_handle;
	unsigned acl_count,sgl_count,parcel_flags,append_flags;
	unsigned stale_count,stale_index;
	bool release_stale;
	bool blocked;
	bool saw_queue_full;
	bool parcel_fixture;
	eager_faults*eager;
}fake_rm;

static void eager_reply(fake_rm*f,uint32_t id){
	eager_faults*state=f->eager;
	if(id==GH_RM_MEM_LEND||id==GH_RM_MEM_SHARE){
		unsigned index=state->creates++;
		if(index>=ARRAY_SIZE(state->acls)){
			state->bad_owner=true;
			f->size=0;
			return;
		}
		state->acls[index]=f->acl_count;
		state->regions[index]=f->sgl_count;
		uint32_t handle=EAGER_FIRST_HANDLE+(state->duplicate_handle?0:index);
		if(index+1==state->fail_create)handle=GH_RM_INVALID_HANDLE;
		gh_put_le32(f->reply+12,handle);
		f->size=16;
	}else if(id==GH_RM_MEM_APPEND){
		state->appends++;
		if(state->lose_append)f->size=0;
		if(state->deny_append)gh_put_le32(f->reply+8,5);
	}else if(id==GH_RM_MEM_RECLAIM){
		unsigned index=state->reclaims++;
		if(index<ARRAY_SIZE(state->reclaimed))state->reclaimed[index]=f->reclaim_handle;
		if(index+1==state->fail_reclaim){
			if(state->lose_reclaim)f->size=0;
			else gh_put_le32(f->reply+8,5);
		}
	}
}

static int fake_send(void*data,const void*packet,size_t length,bool push,gh_rm_io_status*status){
	fake_rm*f=data;
	const uint8_t*p=packet;
	if(status)*status=(gh_rm_io_status){.raw=0,.valid=true,.queue_ready=true};
	f->sends++;
	if(f->mode==20)return EPROTO;
	if(f->mode==29)return EAGAIN;
	if(f->parcel_fixture){
		if(length<GH_RM_HEADER_SIZE||p[0]!=0x21||(p[1]&3)>1)return EPROTO;
		uint32_t id=gh_get_le32(p+4);
		if((p[1]&3)==1&&(id==GH_RM_MEM_LEND||id==GH_RM_MEM_SHARE)){
			if(length<44)return EPROTO;
			f->parcel_label=gh_get_le32(p+12);
			f->parcel_flags=p[10];
			f->acl_count=gh_get_le32(p+16);
			if(f->acl_count<1||f->acl_count>2)return EPROTO;
			f->sgl_count=gh_get_le16(p+20+4*f->acl_count);
		}
		if(!push)return 0;
		if(id==GH_RM_MEM_APPEND){
			if(length<20||gh_get_le32(p+8)!=0x45678)return EPROTO;
			f->append_flags=p[12];
		}
		if(id==GH_RM_MEM_RECLAIM){
			if(length!=16||gh_get_le32(p+12))return EPROTO;
			f->reclaim_handle=gh_get_le32(p+8);
		}
	}else if(f->mode==7||f->mode==9){
		if(f->fragment==1&&!f->blocked){
			f->blocked=true;
			f->saw_queue_full=true;
			if(status)*status=(gh_rm_io_status){.raw=GH_HYP_ERROR_MSGQ_FULL,
				.valid=true,.queue_ready=false};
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
	uint32_t id=gh_get_le32(p+4);
	if(f->eager&&(id==GH_RM_MEM_LEND||id==GH_RM_MEM_SHARE||id==GH_RM_MEM_APPEND||id==GH_RM_MEM_RECLAIM)){
		eager_reply(f,id);
		return 0;
	}
	if(f->parcel_fixture&&(id==GH_RM_MEM_LEND||id==GH_RM_MEM_SHARE)&&f->mode!=3){
		gh_put_le32(f->reply+12,f->mode==27?GH_RM_INVALID_HANDLE:0x45678);
		f->size=16;
		if(f->mode==26)f->size--;
	}
	if(id==GH_RM_MEM_APPEND&&f->mode==28){
		gh_put_le32(f->reply+8,3);
	}
	if(id==GH_RM_MEM_APPEND&&f->mode==30)f->size=0;
	if(gh_get_le32(p+4)==GH_RM_VM_ALLOC&&f->mode!=3){
		gh_put_le32(f->reply+12,f->mode==19?0x45:0x123);
		f->size+=4;
		if(f->mode==25)f->size++;
	}
	if(gh_get_le32(p+4)==GH_RM_GET_VMID){
		gh_put_le32(f->reply+12,3);
		f->size=16;
		if(f->mode==24)f->size=15;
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
		memory[0] = f->mode == 23 ? 7 : 9;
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

static int fake_recv(void*data,void*packet,size_t*length,gh_rm_io_status*status){
	fake_rm*f=data;
	if(status)*status=(gh_rm_io_status){.raw=GH_HYP_ERROR_MSGQ_EMPTY,
		.valid=true,.queue_ready=false};
	f->receives++;
	if(f->mode==2)return EAGAIN;
	if(f->release_stale&&f->stale_index<f->stale_count){
		unsigned index=f->stale_index++;
		size_t size=f->stale_lengths[index];
		if(*length<size)return EMSGSIZE;
		memcpy(packet,f->stale[index],size);
		*length=size;
		if(status)*status=(gh_rm_io_status){.raw=0,.valid=true,
			.queue_ready=f->stale_index<f->stale_count};
		return 0;
	}
	if((f->mode==8||f->mode==7)&&f->receives==1){
		const uint8_t note[]={0x21,3,0,0,8,0,0x10,0x56,0x23,1,0,0,2,0,0,0};
		if(*length<sizeof(note))return EMSGSIZE;
		memcpy(packet,note,sizeof(note));
		*length=sizeof(note);
		if(status)*status=(gh_rm_io_status){.raw=0,.valid=true,.queue_ready=true};
		return 0;
	}
	if(!f->size)return EAGAIN;
	if(*length<f->size)return EMSGSIZE;
	memcpy(packet,f->reply,f->size);
	*length=f->size;
	f->size=0;
	if(status)*status=(gh_rm_io_status){.raw=0,.valid=true,.queue_ready=false};
	return 0;
}

static uint64_t fake_now(void*data){return ((fake_rm*)data)->clock;}
static void fake_yield(void*data){((fake_rm*)data)->clock+=100;}
static const gh_rm_io fake_io_modern={.send=fake_send,.recv=fake_recv,.now=fake_now,
	.yield=fake_yield,.source_tag=GH_RM_IO_SOURCE_MAINLINE_DT,
	.transport=GH_RM_IO_TRANSPORT_DIRECT_MSGQ,.capabilities=BIT(2)|BIT(5)};
static const gh_rm_io fake_io_legacy={.send=fake_send,.recv=fake_recv,.now=fake_now,
	.yield=fake_yield,.source_tag=GH_RM_IO_SOURCE_DOWNSTREAM_DT,
	.transport=GH_RM_IO_TRANSPORT_MAILBOX_MSGQ,.capabilities=BIT(2)|BIT(5)};

static bool fake_reserved(void*data,uint16_t vmid){(void)data;return vmid==0x45;}

static void init_fake(gh_rm*rm,fake_rm*f){
	gh_rm_init(rm,&fake_io_modern,f);
	rm->self_vmid=3;
}

static void init_fake_abi(gh_rm*rm,fake_rm*f,const gh_rm_io*io){
	gh_rm_init(rm,io,f);
	rm->self_vmid=3;
}

static void p1_review_regressions(void){
	gh_rm*rm=zalloc(sizeof(*rm));
	gh_rm_region*regions=calloc(257,sizeof(*regions));
	void*scratch=malloc(GH_RM_MAX_PAYLOAD);
	if(!check(rm&&regions&&scratch,"allocate reviewed P1 regression fixture"))goto done;
	fake_rm f={0};
	init_fake(rm,&f);
	uint8_t packet[GH_RM_PACKET_SIZE];
	check(!gh_rm_accept_request(rm->codec->accept,1,0x45678,0x40000000,0x1000,packet,sizeof(packet))&&
		gh_get_le32(packet+4)==GH_RM_MEM_ACCEPT&&gh_get_le64(packet+28)==0x40000000,
		"P1 review: the bound mainline profile encodes fixed IPA ACCEPT");
	gh_rm_vm vm={0};
	if(check(!gh_rm_vm_alloc(rm,&vm),"allocate the reviewed teardown VM")){
		f=(fake_rm){.mode=11};
		int lost=gh_rm_vm_dealloc(&vm);
		bool retained=vm.allocated&&rm->vms==&vm;
		uint16_t self=0;
		int query=gh_rm_query_vmid(rm,&self);
		int retry=gh_rm_vm_dealloc(&vm);
		check(lost==ETIMEDOUT&&retained&&!query&&self==3&&rm->dropped==1&&!retry&&!vm.allocated&&!rm->vms,
			"P1 review: a lost DEALLOC retains its record and a fresh sequence recovers teardown");
	}
	for(unsigned i=0;i<257;i++)regions[i]=(gh_rm_region){0x400000+i*0x2000,0x1000};
	f=(fake_rm){.parcel_fixture=true};
	init_fake(rm,&f);
	const gh_rm_acl acl[]={{3,7},{0x123,7}};
	gh_rm_parcel parcel={0};
	gh_rm_parcel_spec spec={.acl=acl,.regions=regions,.acl_count=2,.region_count=257,.allow_append=true};
	gh_rm_outcome outcome;
	check(gh_rm_parcel_transfer(rm,&parcel,&spec,scratch,GH_RM_MAX_PAYLOAD,&outcome)==E2BIG&&
		outcome==GH_RM_NOT_SENT&&!f.sends&&parcel.state==GH_RM_PARCEL_LOCAL,
		"P1 review: 257 payload extents are rejected before any SHARE");
done:
	free(scratch);
	free(regions);
	free(rm);
}

static void fixed_accept(const gh_rm_codec*codec){
	static const uint8_t request[]={
		0x21,1,0x34,0x12,0x11,0,0,0x51,
		0x78,0x56,4,0,0,2,0x90,0,
		0,0,0,0,0,0,0,0,1,0,0,0,
		0,0x20,0,0,1,0,0,0,0,0x30,0,0,0,0,0,0,0,0,0,0
	};
	uint8_t packet[sizeof(request)],reply[]={0x21,2,0x34,0x12,0x11,0,0,0x51,0,0,0,0,0};
	const gh_rm_accept_wire*wire=codec->accept;
	if(!check(wire&&wire->request_size==sizeof(request),"ABI exports the guest fixed-IPA wire descriptor"))return;
	check(!gh_rm_accept_request(wire,0x1234,0x45678,UINT64_C(0x100002000),0x3000,packet,sizeof(packet))&&
		!memcmp(packet,request,sizeof(request)),"fixed ACCEPT matches the handle, label, ACL and IPA wire offsets");
	check(gh_rm_accept_request(wire,0x1234,0x45678,0x2000,0x3000,packet,sizeof(packet)-1)==EMSGSIZE&&
		gh_rm_accept_request(wire,0,0x45678,0x2000,0x3000,packet,sizeof(packet))==EINVAL&&
		gh_rm_accept_request(wire,1,GH_RM_INVALID_HANDLE,0x2000,0x3000,packet,sizeof(packet))==EINVAL&&
		gh_rm_accept_request(wire,1,0x45678,UINT64_MAX-4095,4096,packet,sizeof(packet))==EINVAL&&
		gh_rm_accept_request(wire,1,0x45678,0x2001,4096,packet,sizeof(packet))==EINVAL&&
		gh_rm_accept_request(wire,1,0x45678,0x2000,0,packet,sizeof(packet))==EINVAL,
		"fixed ACCEPT rejects invalid handle, sequence, buffer and IPA range");
	gh_rm_outcome outcome;
	check(!gh_rm_accept_reply(wire,0x1234,reply,12,&outcome)&&outcome==GH_RM_ACKED,"fixed ACCEPT accepts only a matching ACK");
	check(gh_rm_accept_reply(wire,0x1234,reply,11,&outcome)==EPROTO&&outcome==GH_RM_INDEFINITE&&
		gh_rm_accept_reply(wire,0x1234,reply,13,&outcome)==EPROTO&&outcome==GH_RM_INDEFINITE&&
		gh_rm_accept_reply(wire,0x1235,reply,12,&outcome)==EPROTO&&outcome==GH_RM_INDEFINITE,
		"truncated, oversized and wrong-sequence ACCEPT replies leave the result indefinite");
	reply[1]=6;
	check(gh_rm_accept_reply(wire,0x1234,reply,12,&outcome)==EPROTO&&outcome==GH_RM_INDEFINITE,
		"fragmented ACCEPT ACK is not evidence of mapping");
	reply[1]=2;
	reply[4]^=1;
	check(gh_rm_accept_reply(wire,0x1234,reply,12,&outcome)==EPROTO&&outcome==GH_RM_INDEFINITE,
		"ACCEPT reply with the wrong ID is indefinite");
	reply[4]^=1;
	reply[8]=3;
	check(gh_rm_accept_reply(wire,0x1234,reply,12,&outcome)==EPERM&&outcome==GH_RM_REJECTED,
		"matching empty RM refusal is definite");
	reply[8]=0x7f;
	check(gh_rm_accept_reply(wire,0x1234,reply,12,&outcome)==EPROTO&&outcome==GH_RM_INDEFINITE,
		"unknown raw ACCEPT error cannot prove rejection");
}

static void pseudo_parcels(void){
	p1_review_regressions();
	const gh_rm_codec*codecs[]={gh_rm_codec_for_entry(GH_ENTRY_SMCCC),gh_rm_codec_for_entry(GH_ENTRY_RAW)};
	const gh_rm_io*transports[]={&fake_io_modern,&fake_io_legacy};
	gh_rm*rm=zalloc(sizeof(*rm));
	gh_rm_region*regions=calloc(513,sizeof(*regions));
	void*scratch=malloc(GH_RM_MAX_PAYLOAD);
	if(!check(rm&&regions&&scratch,"allocate isolated P1 transport vectors"))goto done;
	for(unsigned i=0;i<513;i++)regions[i]=(gh_rm_region){0x400000+i*0x2000,0x1000};
	const gh_rm_acl acl[]={{3,7},{0x123,7}};
	for(unsigned i=0;i<ARRAY_SIZE(codecs);i++){
		fixed_accept(codecs[i]);
		fake_rm f={.parcel_fixture=true};
		init_fake_abi(rm,&f,transports[i]);
		rm->codec=codecs[i];
		gh_rm_outcome outcome;
		check(gh_rm_call(rm,GH_RM_MEM_ACCEPT,NULL,0,NULL,0,NULL)==EPERM&&!f.sends,"host transport cannot send guest ACCEPT");
		check(gh_rm_vm_configure(rm,0x123,0x45678,0x2000,0x1000,0x1001,&outcome)==EINVAL&&
			outcome==GH_RM_NOT_SENT&&!f.sends,"CONFIG rejects a DT range outside the boot parcel");
		check(!gh_rm_vm_configure(rm,0x123,0,0x2000,0x1000,0x1000,&outcome)&&outcome==GH_RM_ACKED,
			"CONFIG accepts an exact-end DT range and a valid zero handle");
		unsigned before=f.sends;
		int result=gh_rm_vm_boot_context(rm,0x123,true,0x4000,&outcome);
		check(i?(result==ENOTSUP&&outcome==GH_RM_NOT_SENT&&f.sends==before):
			(!result&&outcome==GH_RM_ACKED&&f.sends==before+1),"only the modern fixture sends BOOT_CONTEXT");
		gh_rm_parcel parcel={0};
		gh_rm_parcel_spec spec={.acl=acl+1,.regions=regions,.acl_count=1,.region_count=1,.label=0x11223344,.lend=true};
		check(!gh_rm_parcel_transfer(rm,&parcel,&spec,scratch,GH_RM_MAX_PAYLOAD,&outcome)&&
			f.acl_count==1&&f.parcel_label==spec.label&&parcel.handle==0x45678&&parcel.state==GH_RM_PARCEL_LIVE,
			"LEND returns the tracked handle and preserves the label and one guest ACL");
		before=f.sends;
		check(gh_rm_parcel_reclaim(rm,&parcel,false,&outcome)==EBUSY&&f.sends==before&&
			!gh_rm_parcel_can_release(&parcel,true),"live backing cannot be reclaimed until the guest is quiesced");
		check(!gh_rm_parcel_reclaim(rm,&parcel,true,&outcome)&&outcome==GH_RM_ACKED&&f.reclaim_handle==parcel.handle&&
			!gh_rm_parcel_can_release(&parcel,false)&&gh_rm_parcel_can_release(&parcel,true),
			"LEND release needs RM reclaim ACK and SCM restoration");
		parcel=(gh_rm_parcel){0};
		spec=(gh_rm_parcel_spec){.acl=acl+1,.regions=regions,.acl_count=1,.region_count=513,.label=0x55667788,.lend=true};
		before=f.sends;
		check(gh_rm_parcel_transfer(rm,&parcel,&spec,scratch,GH_RM_MAX_PAYLOAD,&outcome)==ENOTSUP&&
			!parcel.confirmed_regions&&f.sends==before,"unqualified APPEND is rejected before LEND");
		spec.allow_append=true;
		regions[512]=regions[0];
		check(gh_rm_parcel_transfer(rm,&parcel,&spec,scratch,GH_RM_MAX_PAYLOAD,&outcome)==EINVAL&&f.sends==before,
			"preflight detects overlap across initial and APPEND regions");
		regions[512]=(gh_rm_region){0x800000,0x1000};
		check(!gh_rm_parcel_transfer(rm,&parcel,&spec,scratch,GH_RM_MAX_PAYLOAD,&outcome)&&
			parcel.state==GH_RM_PARCEL_LIVE&&parcel.confirmed_regions==513&&f.parcel_label==spec.label&&
			f.acl_count==1&&f.sgl_count==512&&f.parcel_flags==2&&f.append_flags==1,
			"LEND tracks the entire parcel only after the final APPEND ACK");
		check(!gh_rm_parcel_reclaim(rm,&parcel,true,&outcome)&&gh_rm_parcel_can_release(&parcel,true),
			"guest ACCEPT is independent of host reclaim and SCM release evidence");
		static const unsigned modes[]={1,2,3,5,26,27,28,29,30};
		for(unsigned j=0;j<ARRAY_SIZE(modes);j++){
			f=(fake_rm){.parcel_fixture=true,.mode=modes[j]};
			init_fake_abi(rm,&f,transports[i]);
			rm->codec=codecs[i];
			parcel=(gh_rm_parcel){0};
			spec.region_count=(f.mode==28||f.mode==30)?513:1;
			result=gh_rm_parcel_transfer(rm,&parcel,&spec,scratch,GH_RM_MAX_PAYLOAD,&outcome);
			if(f.mode==3||f.mode==29){
				check(result==(f.mode==3?EPERM:ETIMEDOUT)&&outcome==(f.mode==3?GH_RM_REJECTED:GH_RM_NOT_SENT)&&
					!rm->poisoned&&gh_rm_parcel_can_release(&parcel,true),"only a definite initial failure allows SCM rollback without reclaim");
			}else if(f.mode==28){
				check(result==EPERM&&outcome==GH_RM_REJECTED&&parcel.state==GH_RM_PARCEL_BUILDING&&
					parcel.handle==0x45678&&parcel.confirmed_regions==512&&!gh_rm_parcel_can_release(&parcel,true),
					"definite APPEND refusal keeps the confirmed prefix and handle");
				check(!gh_rm_parcel_reclaim(rm,&parcel,true,&outcome)&&gh_rm_parcel_can_release(&parcel,true),
					"definite APPEND refusal still permits confirmed reclaim and release");
			}else{
				before=f.sends;
				check(result&&outcome==GH_RM_INDEFINITE&&rm->poisoned==(result!=ETIMEDOUT)&&parcel.state==GH_RM_PARCEL_UNCERTAIN&&
					parcel.confirmed_regions==(f.mode==30?512U:0U)&&(!parcel.confirmed_regions||parcel.handle==0x45678)&&
					gh_rm_parcel_reclaim(rm,&parcel,true,&outcome)==EIO&&f.sends==before&&!gh_rm_parcel_can_release(&parcel,true),
					"indefinite initial or APPEND result preserves ownership and forbids guessing a reclaim");
			}
		}
	}
done:
	free(scratch);
	free(regions);
	free(rm);
}

typedef struct eager_case{
	gh_rm rm;
	gh_rm_vm vm;
	gh_host host;
	gh_mem_ledger*ledger;
	fake_rm wire;
	eager_faults faults;
	mm_pinned_region*boot,*payload;
	gh_mem_span boot_spans[513],payload_spans[4];
	gh_mem_window boot_window,payload_window;
	struct eager_case*next;
}eager_case;

/* Keep intentionally quarantined model pages reachable until shutdown. */
static eager_case*eager_retained;

static int eager_assign(void*data,uint64_t pa,size_t size,uint64_t*owners,uint16_t guest,bool lend,bool reclaim){
	eager_faults*f=data;
	uint64_t host=BIT(3),dest=(UINT64_C(1)<<58)|(lend?0:host);
	if(guest!=0x123||!size||((pa|size)&(PAGE_SIZE-1))||*owners!=(reclaim?dest:host)){
		f->bad_owner=true;
		return EPROTO;
	}
	if(reclaim){
		if(++f->restores==f->fail_restore)return EIO;
		*owners=host;
	}else{
		if(++f->assigns==f->fail_assign)return EIO;
		*owners=dest;
	}
	return 0;
}

static const gh_host_ops eager_ops={.assign=eager_assign};
static const gh_mem_limits eager_limits={
	.payload_bytes=4*PAGE_SIZE,.parcel_bytes=3*PAGE_SIZE,.payload_parcels=3,.parcel_extents=2,.total_extents=GH_MEM_MAX_EXTENTS,.append=true,
};

static eager_case*new_eager(bool large,bool legacy){
	eager_case*f=zalloc(sizeof(*f));
	if(!f)return NULL;
	f->wire=(fake_rm){.parcel_fixture=true,.eager=&f->faults};
	init_fake_abi(&f->rm,&f->wire,legacy?&fake_io_legacy:&fake_io_modern);
	f->rm.codec=legacy?&gh_rm_codec_legacy:&gh_rm_codec_modern;
	f->host=(gh_host){.rm=&f->rm,.ops=&eager_ops,.data=&f->faults,.initial_owners=BIT(3)};
	f->boot=mm_pinned_alloc(large?9:1);
	f->payload=mm_pinned_alloc(3);
	if(!f->boot||!f->payload){
		mm_pinned_unref(f->boot);
		mm_pinned_unref(f->payload);
		free(f);
		return NULL;
	}
	if(large){
		for(unsigned i=0;i<512;i++)f->boot_spans[i]=(gh_mem_span){f->boot,(511-i)*PAGE_SIZE,PAGE_SIZE};
		f->boot_spans[512]=(gh_mem_span){f->payload,4*PAGE_SIZE,PAGE_SIZE};
	}else for(unsigned i=0;i<2;i++)f->boot_spans[i]=(gh_mem_span){f->boot,i*PAGE_SIZE,PAGE_SIZE};
	static const unsigned order[]={0,2,3,1};
	for(unsigned i=0;i<4;i++)f->payload_spans[i]=(gh_mem_span){f->payload,order[i]*PAGE_SIZE,PAGE_SIZE};
	f->boot_window=(gh_mem_window){UINT64_C(0xfffc00000),f->boot_spans,large?513:2};
	f->payload_window=(gh_mem_window){0x40000000,f->payload_spans,4};
	return f;
}

static void free_eager(eager_case*f){
	mm_pinned_unref(f->boot);
	mm_pinned_unref(f->payload);
	if(f->ledger){
		f->next=eager_retained;
		eager_retained=f;
	}else free(f);
}

static int prepare_eager(eager_case*f,const gh_mem_limits*limits){
	return gh_mem_prepare(&f->host,7,36,&f->boot_window,&f->payload_window,limits,&f->ledger);
}

static int transfer_eager(eager_case*f,unsigned*count){
	uint32_t handle;
	int result=gh_rm_vm_alloc(&f->rm,&f->vm);
	if(!result)result=gh_mem_lend_boot(f->ledger,&f->vm,&handle);
	if(!result){
		f->vm.status=GH_VM_RUNNING;
		result=gh_mem_publish(f->ledger,7,count);
	}
	return result;
}

static void eager_note(eager_case*f,uint32_t id,uint16_t vmid,uint32_t handle){
	uint8_t*p=f->wire.reply;
	memset(p,0,20);
	p[0]=0x21;
	p[1]=3;
	gh_put_le32(p+4,id);
	gh_put_le32(p+8,handle);
	gh_put_le16(p+12,vmid);
	f->wire.size=20;
	mutex_lock_uninterruptible(&f->rm.lock);
	int result=gh_rm_poll(&f->rm);
	mutex_unlock(&f->rm.lock);
	check(!result,"route eager parcel note through W1");
}

static void eager_success(bool legacy){
	eager_case*f=new_eager(false,legacy);
	if(!check(f,"allocate eager layout fixture"))return;
	gh_mem_limits limits=eager_limits;
	limits.payload_parcels=1;
	check(prepare_eager(f,&limits)==E2BIG&&!f->ledger&&!f->host.refs&&!f->faults.assigns,
		"reject insufficient parcel quota before retaining or assigning backing");
	gh_mem_span original=f->payload_spans[0];
	f->payload_spans[0]=f->boot_spans[0];
	check(prepare_eager(f,&eager_limits)==EINVAL&&!f->rm.eager_memory,"reject an alias between LEND and SHARE");
	f->payload_spans[0]=original;
	uint64_t ipa=f->payload_window.ipa;
	f->payload_window.ipa=f->boot_window.ipa;
	check(prepare_eager(f,&eager_limits)==EINVAL&&!f->rm.eager_memory,"reject overlapping boot and payload IPA");
	f->payload_window.ipa=ipa;
	f->payload_spans[0].offset=mm_pinned_size(f->payload);
	check(prepare_eager(f,&eager_limits)==EINVAL&&!f->host.refs,"reject a span outside the pinned backing");
	f->payload_spans[0]=original;
	if(!check(!prepare_eager(f,&eager_limits),"prepare eager boot and payload windows"))goto done;
	gh_mem_status status={0};
	gh_mem_ledger*extra=NULL;
	check(!gh_mem_snapshot(f->ledger,&status)&&status.extents==4&&status.parcels==3&&status.refs==6&&
		status.pinned_bytes==6*PAGE_SIZE&&f->host.refs==1,
		"merge adjacent pages in caller order and split payload at the parcel bound");
	check(gh_mem_prepare(&f->host,8,36,&f->boot_window,&f->payload_window,&eager_limits,&extra)==ENOSPC&&!extra,
		"a reserved generation excludes another owner on the same RM");
	unsigned count=99;
	check(gh_mem_publish(f->ledger,7,&count)==EBUSY&&!count&&!f->wire.sends,"do not publish before RM START");
	if(!check(!transfer_eager(f,&count)&&count==2,"publish both payload parcels together"))goto done;
	check(f->faults.acls[0]==1&&f->faults.acls[1]==2&&f->faults.acls[2]==2&&f->faults.regions[0]==1&&
		f->faults.regions[1]==2&&f->faults.regions[2]==1&&!f->faults.bad_owner,"emit the LEND and SHARE ACLs and ordered SGL");
	gh_mem_desc desc;
	check(gh_mem_accept_begin(f->ledger,6,0,&desc)==ESTALE&&gh_mem_accept_begin(f->ledger,7,1,&desc)==EPROTO,
		"reject stale or skipped guest parcel selection");
	check(!gh_mem_accept_begin(f->ledger,7,0,&desc)&&desc.ipa==ipa&&desc.size==3*PAGE_SIZE&&desc.handle==EAGER_FIRST_HANDLE+1,
		"publish the fixed IPA and exact size for the first handle");
	eager_note(f,GH_RM_MEM_ACCEPTED,3,desc.handle);
	eager_note(f,GH_RM_MEM_ACCEPTED,f->vm.vmid,desc.handle);
	eager_note(f,GH_RM_MEM_ACCEPTED,f->vm.vmid,desc.handle);
	eager_note(f,GH_RM_MEM_RELEASED,f->vm.vmid,desc.handle);
	check(!gh_mem_snapshot(f->ledger,&status)&&status.accepted_notes==1&&status.released_notes==1&&!status.accepted_pages,
		"RM notifications are deduplicated and cannot commit the guest acknowledgement");
	check(gh_mem_mark_accepted(f->ledger,7,0,desc.handle+1)==EPROTO&&!gh_mem_mark_accepted(f->ledger,7,0,desc.handle)&&
		gh_mem_mark_accepted(f->ledger,7,0,desc.handle)==EPROTO,"commit only the selected handle once");
	check(!gh_mem_accept_begin(f->ledger,7,1,&desc)&&desc.ipa==ipa+3*PAGE_SIZE&&desc.size==PAGE_SIZE&&
		!gh_mem_mark_accepted(f->ledger,7,1,desc.handle)&&!gh_mem_snapshot(f->ledger,&status)&&status.accepted_pages==4,
		"retain the contiguous guest ACCEPT prefix");
	check(gh_mem_reclaim(&f->ledger,true)==EBUSY&&!f->faults.reclaims,
		"a running VM cannot reclaim even after a matching RELEASED note");
	f->vm.status=GH_VM_RESET;
	check(gh_rm_vm_dealloc(&f->vm)==EBUSY&&f->vm.eager_memory==f->ledger,"DEALLOC cannot bypass the parcel reservation");
	check(!gh_mem_reclaim(&f->ledger,true)&&!f->ledger&&!f->rm.eager_memory&&!f->host.refs&&f->faults.restores==4&&
		f->faults.reclaimed[0]==EAGER_FIRST_HANDLE+2&&f->faults.reclaimed[1]==EAGER_FIRST_HANDLE+1&&
		f->faults.reclaimed[2]==EAGER_FIRST_HANDLE,"reclaim payload in reverse before the boot pin and release quota");
	check(!gh_rm_vm_dealloc(&f->vm)&&!prepare_eager(f,&eager_limits)&&!gh_rm_vm_alloc(&f->rm,&f->vm),
		"release quota while retaining the retired VMID");
	uint32_t handle;
	check(gh_mem_lend_boot(f->ledger,&f->vm,&handle)==ESTALE&&!gh_mem_reclaim(&f->ledger,false)&&
		!gh_rm_vm_dealloc(&f->vm),"reject VMID reuse without an RM notification fence");
done:
	free_eager(f);
}

enum eager_fault{EAGER_ASSIGN,EAGER_RESTORE,EAGER_RECLAIM,EAGER_RECLAIM_LOST,EAGER_CREATE,EAGER_DUPLICATE};

static void eager_fault_case(enum eager_fault fault,unsigned at){
	eager_case*f=new_eager(false,false);
	if(!check(f,"allocate eager fault fixture"))return;
	if(!check(!prepare_eager(f,&eager_limits),"prepare eager fault layout"))goto done;
	eager_faults*s=&f->faults;
	if(fault==EAGER_ASSIGN)s->fail_assign=at;
	if(fault==EAGER_RESTORE)s->fail_restore=at;
	if(fault==EAGER_RECLAIM||fault==EAGER_RECLAIM_LOST)s->fail_reclaim=at;
	if(fault==EAGER_CREATE)s->fail_create=at;
	s->lose_reclaim=fault==EAGER_RECLAIM_LOST;
	s->duplicate_handle=fault==EAGER_DUPLICATE;
	unsigned count=0;
	int result=transfer_eager(f,&count);
	bool publish_fails=fault==EAGER_ASSIGN||fault==EAGER_CREATE||fault==EAGER_DUPLICATE;
	check(publish_fails?(result&&!count):(!result&&count==2),"faulted parcel transfer never publishes a partial view");
	gh_mem_status status={0};
	if(publish_fails){
		gh_mem_desc desc;
		check(gh_mem_accept_begin(f->ledger,7,0,&desc)==EBUSY,"no guest descriptor escapes a partial publish");
	}
	if(fault==EAGER_ASSIGN){
		check(!gh_mem_snapshot(f->ledger,&status)&&status.unknown_extents==1&&status.quarantined&&
			s->restores==(at==3?1U:0U),"assignment failure restores only the confirmed prefix of its parcel");
	}
	f->vm.status=GH_VM_RESET;
	result=gh_mem_reclaim(&f->ledger,true);
	check(result&&f->ledger&&f->rm.eager_memory==f->ledger&&f->host.refs==1&&!gh_mem_snapshot(f->ledger,&status)&&
		status.quarantined&&status.pinned_bytes==6*PAGE_SIZE&&status.refs==6&&status.cleanup_error&&!s->bad_owner,
		"an unconfirmed ownership return keeps the pin references and quota");
	if(fault==EAGER_RECLAIM||fault==EAGER_RECLAIM_LOST){
		static const unsigned restores[]={0,1,3};
		check(s->reclaims==at&&s->restores==restores[at-1]&&status.reclaimed_parcels==at-1&&
			status.uncertain_parcels==(unsigned)(fault==EAGER_RECLAIM_LOST),
			"SCM restore follows only acknowledged reclaim and preserves the confirmed count");
		if(fault==EAGER_RECLAIM){
			s->fail_reclaim=0;
			check(!gh_mem_reclaim(&f->ledger,true)&&!f->host.refs&&s->reclaims==4&&s->restores==4&&
				s->reclaimed[at-1]==s->reclaimed[at],"retry a refusal without replaying an acknowledged reclaim");
		}
	}
	if(fault==EAGER_RESTORE){
		unsigned rpc=s->reclaims,scm=s->restores;
		check(status.unknown_extents==1&&gh_mem_reclaim(&f->ledger,true)&&s->reclaims==rpc&&s->restores==scm,
			"an uncertain SCM restore prevents unpinning and is never replayed");
	}
	if(fault==EAGER_CREATE||fault==EAGER_DUPLICATE){
		check(status.uncertain_parcels==1&&!s->reclaims&&!s->restores&&f->rm.poisoned,
			"unknown or duplicate handles never trigger a guessed reclaim or SCM rollback");
	}
done:
	free_eager(f);
}

static void eager_append(bool lost){
	eager_case*f=new_eager(true,true);
	if(!check(f,"allocate APPEND extent fixture"))return;
	gh_mem_limits limits=eager_limits;
	limits.append=false;
	check(prepare_eager(f,&limits)==ENOTSUP&&!f->host.refs&&!f->wire.sends,
		"reject a fragmented boot parcel before assignment when APPEND is unavailable");
	if(!check(!prepare_eager(f,&eager_limits),"reserve all 513 boot extents before APPEND"))goto done;
	f->faults.lose_append=lost;
	f->faults.deny_append=!lost;
	unsigned count=0;
	int result=transfer_eager(f,&count);
	gh_mem_status status={0};
	check(result==(lost?ETIMEDOUT:EBUSY)&&!count&&f->faults.appends==1&&!gh_mem_snapshot(f->ledger,&status)&&
		status.confirmed_regions==512&&status.assigned_extents==513&&status.uncertain_parcels==(unsigned)lost,
		"APPEND fault retains the handle and exactly the confirmed extent prefix");
	result=gh_mem_reclaim(&f->ledger,true);
	if(lost)check(result&&f->ledger&&f->host.refs==1&&!f->faults.restores&&!f->faults.reclaims&&status.refs==517,
		"lost APPEND preserves all backing and the reservation");
	else check(!result&&!f->ledger&&!f->host.refs&&f->faults.reclaims==1&&f->faults.restores==513,
		"definite APPEND refusal permits reclaiming the known boot handle");
done:
	free_eager(f);
}

static void eager_memory(void){
	eager_success(false);
	eager_success(true);
	for(unsigned i=1;i<=4;i++){
		eager_fault_case(EAGER_ASSIGN,i);
		eager_fault_case(EAGER_RESTORE,i);
	}
	for(unsigned i=1;i<=3;i++){
		eager_fault_case(EAGER_RECLAIM,i);
		eager_fault_case(EAGER_RECLAIM_LOST,i);
		eager_fault_case(EAGER_CREATE,i);
	}
	eager_fault_case(EAGER_DUPLICATE,0);
	eager_append(false);
	eager_append(true);
}

static void transport_abi(void){
	const gh_rm_io*const transports[]={&fake_io_modern,&fake_io_legacy};
	static uint8_t reply[4],data[500];
	static gh_rm rm;
	static fake_rm f;
	size_t length;
	for(unsigned i=0;i<ARRAY_SIZE(transports);i++){
		uint16_t vmid;
		f=(fake_rm){0};
		f=(fake_rm){0};
		init_fake_abi(&rm,&f,transports[i]);
		check(!gh_rm_query_vmid(&rm,&vmid)&&vmid==3&&rm.source_tag==transports[i]->source_tag&&
			rm.transport==transports[i]->transport&&rm.tx_status.valid&&rm.tx_status.raw==0&&
			rm.rx_status.valid&&rm.rx_status.raw==0&&rm.capabilities==transports[i]->capabilities,
		"transport source, capability and status metadata survive");
		for(unsigned j=0;j<sizeof(data);j++)data[j]=(uint8_t)j;
		f=(fake_rm){.mode=7};
		init_fake_abi(&rm,&f,transports[i]);
		check(!gh_rm_call(&rm,GH_RM_VM_CONFIG,data,sizeof(data),NULL,0,NULL)&&f.saw_queue_full&&
			rm.tx_status.valid&&rm.tx_status.raw==0&&rm.tx_status.queue_ready&&
		f.sends==4,"both ABI transports retry a full TX queue");
		f=(fake_rm){.mode=21};
		init_fake_abi(&rm,&f,transports[i]);
		check(!gh_rm_query_vmid(&rm,&vmid)&&vmid==3&&!rm.poisoned&&rm.dropped==1&&
			rm.rx_status.valid&&rm.rx_status.raw==0,"both ABI transports drain unknown notifications");
		f=(fake_rm){.mode=11};
		init_fake_abi(&rm,&f,transports[i]);
		check(gh_rm_call(&rm,GH_RM_GET_VMID,NULL,0,reply,sizeof(reply),&length)==ETIMEDOUT&&
			!rm.poisoned,"both ABI transports preserve a sequenced late reply");
		check(!gh_rm_call(&rm,GH_RM_GET_VMID,NULL,0,reply,sizeof(reply),&length)&&
			gh_get_le32(reply)==3&&rm.dropped==1,"both ABI transports discard a late reply");
		f=(fake_rm){.mode=12};
		init_fake_abi(&rm,&f,transports[i]);
		check(gh_rm_call(&rm,GH_RM_GET_VMID,NULL,0,reply,sizeof(reply),&length)==ETIMEDOUT&&
			!rm.poisoned,"both ABI transports preserve a fragmented late reply");
		check(!gh_rm_call(&rm,GH_RM_GET_VMID,NULL,0,reply,sizeof(reply),&length)&&
			gh_get_le32(reply)==3&&rm.dropped==1,"both ABI transports drain late reply fragments");
		f=(fake_rm){.mode=2};
		init_fake_abi(&rm,&f,transports[i]);
		check(gh_rm_call(&rm,GH_RM_GET_VMID,NULL,0,reply,sizeof(reply),&length)==ETIMEDOUT&&
			!rm.poisoned&&rm.rx_status.raw==GH_HYP_ERROR_MSGQ_EMPTY&&
			rm.rx_status.valid&&!rm.rx_status.queue_ready,"both ABI transports report RX timeout status");
		f=(fake_rm){0};
		init_fake_abi(&rm,&f,transports[i]);
		rm.sequence=UINT16_MAX+1U;
		check(gh_rm_call(&rm,GH_RM_GET_VMID,NULL,0,reply,sizeof(reply),&length)==EOVERFLOW&&
			!f.sends,"both ABI transports reject sequence exhaustion");
	}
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
	gh_rm_init(rm,&fake_io_modern,&f);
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
		check(result!=0&&rm->poisoned==(result!=ETIMEDOUT)&&vm.uncertain&&!vm.allocated,
			"ambiguous allocation retains an unresolved VMID without poisoning an ordered timeout");
		before=f.sends;
		check(gh_rm_vm_alloc(rm,&vm)==EINVAL&&f.sends==before,"an unresolved allocation is never retried");
	}
	f=(fake_rm){0};
	vm=(gh_rm_vm){0};
	init_fake(rm,&f);
	gh_rm_vm_alloc(rm,&vm);
	f.mode=2;
	check(gh_rm_vm_dealloc(&vm)==ETIMEDOUT&&vm.allocated&&!vm.uncertain&&!rm->poisoned&&rm->vms==&vm,
		"lost teardown ACK retains the VMID and a sequenced retry");
	f.mode=0;
	uint8_t retry_reply[4];
	size_t retry_length;
	check(!gh_rm_vm_dealloc(&vm)&&!vm.allocated&&!rm->vms,"a sequenced DEALLOC retry must ACK before retiring the VMID");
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
	uint8_t tree[2048] __attribute__((aligned(8)));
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
	child=of_subnode_offset(tree,parent,"resource-manager");
	node.node=child;
	check(!gh_rm_dt_caps(&node,&tx,&rx),"downstream hypervisor parent uses the common capability binding");
	fdt_setprop_u32(tree,parent,"#size-cells",1);
	node.node=of_subnode_offset(tree,parent,"resource-manager");
	check(gh_rm_dt_caps(&node,&tx,&rx)==EINVAL,"reject MMIO-shaped reg tuples for capability IDs");
}

static void transport_selection(void){
	static uint8_t tree[16384] __attribute__((aligned(8)));
	static uint8_t downstream_tree[16384] __attribute__((aligned(8)));
	if(!check(!fdt_create_empty_tree(tree,sizeof(tree)),"create transport selection fixture"))return;
	int parent=fdt_add_subnode(tree,0,"hypervisor");
	if(!check(!fdt_setprop_string(tree,parent,"compatible","gunyah-hypervisor"),
		"set mainline hypervisor compatible"))return;
	if(!check(!fdt_setprop_u32(tree,parent,"#address-cells",2),
		"set hypervisor address cells"))return;
	if(!check(!fdt_setprop_u32(tree,parent,"#size-cells",0),
		"set hypervisor size cells"))return;
	int child=fdt_add_subnode(tree,parent,"resource-manager");
	if(!check(!fdt_setprop_string(tree,child,"compatible","gunyah-resource-manager"),
		"set resource manager compatible"))return;
	fdt64_t caps[]={cpu_to_fdt64(0x123),cpu_to_fdt64(0x456)};
	if(!check(!fdt_setprop(tree,child,"reg",caps,sizeof(caps)),
		"set resource manager capabilities"))return;
	fdt ptr=tree;
	of_node node={.fdt=&ptr,.node=child};
	gh_hyp hyp={.legacy=true,.features={GH_HYP_FEATURE_MSGQ}};
	gh_rm_io_transport transport=GH_RM_IO_TRANSPORT_UNKNOWN;
	check(!gh_rm_dt_transport(&node,&hyp,&transport)&&
		transport==GH_RM_IO_TRANSPORT_DIRECT_MSGQ&&hyp.legacy,
		"mainline DT selects direct msgq from DT and capability, independent of legacy flag");
	if(!check(!fdt_create_empty_tree(downstream_tree,sizeof(downstream_tree)),
		"create downstream transport fixture"))return;
	int downstream_parent=fdt_add_subnode(downstream_tree,0,"hypervisor");
	if(!check(!fdt_setprop_string(downstream_tree,downstream_parent,"compatible",
		"qcom,gunyah-hypervisor"),"set downstream hypervisor compatible"))return;
	if(!check(!fdt_setprop_u32(downstream_tree,downstream_parent,"#address-cells",2)&&
		!fdt_setprop_u32(downstream_tree,downstream_parent,"#size-cells",0),
		"set downstream capability cell sizes"))return;
	int downstream_child=fdt_add_subnode(downstream_tree,downstream_parent,
		"resource-manager");
	static const char downstream_compatible[]="qcom,resource-manager-1-0\0qcom,resource-manager\0qcom,gunyah-message-queue\0qcom,haven-capability";
	if(!check(!fdt_setprop(downstream_tree,downstream_child,"compatible",
		downstream_compatible,sizeof(downstream_compatible)),
		"set the downstream RM binding compatible list"))return;
	fdt64_t downstream_caps[]={cpu_to_fdt64(0x123),cpu_to_fdt64(0x456)};
	if(!check(!fdt_setprop(downstream_tree,downstream_child,"reg",downstream_caps,
		sizeof(downstream_caps)),"set downstream capabilities"))return;
	if(!check(fdt_parent_offset(downstream_tree,downstream_child)==downstream_parent&&
		!fdt_node_check_compatible(downstream_tree,downstream_parent,
		"qcom,gunyah-hypervisor"),"verify downstream compatible fixture"))return;
	fdt downstream_ptr=downstream_tree;
	of_node downstream_node={.fdt=&downstream_ptr,.node=downstream_child};
	int result=gh_rm_dt_transport(&downstream_node,&hyp,&transport);
	check(!result,"downstream compatible selects capability message queues");
	check(transport==GH_RM_IO_TRANSPORT_DIRECT_MSGQ,
		"downstream compatible uses direct msgq without mailbox phandles");
	if(!check(!fdt_setprop_string(tree,parent,"compatible","gunyah-hypervisor"),
		"restore mainline hypervisor compatible"))return;
	if(!check(!fdt_setprop_string(tree,child,"gunyah,rm-transport","mailbox"),
		"set mailbox transport request"))return;
	check(gh_rm_dt_transport(&node,&hyp,&transport)==ENOTSUP&&
		transport==GH_RM_IO_TRANSPORT_MAILBOX_MSGQ,
		"mailbox DT property without TX/RX phandles fails explicitly");
	if(!check(!fdt_setprop_string(tree,child,"gunyah,rm-transport","direct-msgq"),
		"set direct transport request"))return;
	hyp.features[0]=0;
	check(gh_rm_dt_transport(&node,&hyp,&transport)==ENOTSUP,
		"direct msgq is rejected when hypervisor capability is absent");
}

static int mailbox_test_send(mbox_chan*chan,const void*message,size_t length,uint64_t cookie){
	(void)chan;(void)message;(void)length;(void)cookie;
	return 0;
}

static void mailbox_transport(void){
	static const mbox_chan_ops ops={.send_data=mailbox_test_send};
	static mbox_chan channels[2];
	static mbox_controller controller;
	static gh_rm_mailbox_queue queue,overflow;
	uint8_t packet[GH_RM_PACKET_SIZE],received[GH_RM_PACKET_SIZE];
	size_t length;
	bool ready;
	int result;
	gh_rm_mailbox_queue_init(&queue);
	for(unsigned i=0;i<GH_RM_MAILBOX_QUEUE;i++){
		memset(packet,(int)i,sizeof(packet));
		packet[0]=0x21;packet[1]=(uint8_t)(i==GH_RM_MAILBOX_QUEUE-1?2:4);
		check(!gh_rm_mailbox_queue_push(&queue,packet,sizeof(packet)),
			"mailbox RX accepts every legal RM fragment up to the 63-fragment limit");
	}
	gh_rm_mailbox_queue_init(&overflow);
	for(unsigned i=0;i<GH_RM_MAILBOX_QUEUE;i++)
		check(!gh_rm_mailbox_queue_push(&overflow,packet,sizeof(packet)),
			"mailbox RX fills its bounded queue before reporting overflow");
	check(gh_rm_mailbox_queue_push(&overflow,packet,sizeof(packet))==ENOBUFS,
		"mailbox RX reports overflow instead of silently dropping a 64th packet");
	for(unsigned i=0;i<GH_RM_MAILBOX_QUEUE;i++){
		length=sizeof(received);memset(received,0,sizeof(received));
		result=gh_rm_mailbox_queue_pop(&queue,received,&length,&ready);
		check(!result&&length==GH_RM_PACKET_SIZE&&received[0]==0x21&&
			received[2]==(uint8_t)i,"mailbox RX preserves all 63 queued fragments in order");
	}
	length=sizeof(received);
	check(gh_rm_mailbox_queue_pop(&queue,received,&length,&ready)==EAGAIN,
		"mailbox RX reports empty only after draining every fragment");
	memzero(channels,sizeof(channels));
	memzero(&controller,sizeof(controller));
	controller=(mbox_controller){.name="gunyah-mailbox-test",.chans=channels,.num_chans=2,.ops=&ops};
	check(!mbox_controller_register(&controller),"register mailbox cleanup fixture");
	mbox_client tx_client={0},rx_client={0};
	mbox_spec tx_spec={.controller=&controller,.args_count=1,.args={0}};
	mbox_spec rx_spec={.controller=&controller,.args_count=1,.args={1}};
	mbox_chan*tx=mbox_request_channel_by_spec(&tx_client,&tx_spec);
	mbox_chan*rx=mbox_request_channel_by_spec(&rx_client,&rx_spec);
	check(tx&&rx,"acquire both mailbox channels before late probe failure");
	check(gh_rm_probe_test_late_failure(&tx,&rx)==EIO&&!tx&&!rx&&
		!channels[0].allocated&&!channels[1].allocated,
		"late probe unwind releases both mailbox channels");
	tx=mbox_request_channel_by_spec(&tx_client,&tx_spec);
	rx=mbox_request_channel_by_spec(&rx_client,&rx_spec);
	check(tx&&rx,"a failed probe can retry after mailbox channel unwind");
	gh_rm_mailbox_release(&tx,&rx);
	check(!mbox_controller_unregister(&controller),"remove mailbox cleanup fixture");
}

typedef struct teardown_race_test{
	completion done;
	bool early;
	bool shutdown_seen;
	task*worker;
}teardown_race_test;

static int teardown_race_worker(void*data){
	teardown_race_test*test=data;
	gh_host*host=gh_host_get(VIRT_ENGINE_AUTO);
	if(host)test->early=true;
	if(host)gh_host_put(host);
	complete(&test->done);
	return 0;
}

static void teardown_race_shutdown(mbox_chan*chan){
	teardown_race_test*test=chan&&chan->controller?chan->controller->con_priv:NULL;
	if(!test||test->shutdown_seen)return;
	test->shutdown_seen=true;
	task*worker=task_create_kernel_ex("gunyah-teardown-get",teardown_race_worker,test,
		TASK_PRIORITY_DEFAULT,false);
	if(!worker||task_start(worker)){
		test->early=true;
		return;
	}
	if(wait_for_completion_timeout(&test->done,20)!=ETIMEDOUT)test->early=true;
	test->worker=worker;
}

static void teardown_race(void){
	static const mbox_chan_ops ops={.send_data=mailbox_test_send,.shutdown=teardown_race_shutdown};
	static mbox_chan channels[2];
	static mbox_controller controller;
	teardown_race_test test={0};
	mbox_client tx_client={0},rx_client={0};
	mbox_spec tx_spec={.controller=&controller,.args_count=1,.args={0}};
	mbox_spec rx_spec={.controller=&controller,.args_count=1,.args={1}};
	completion_init(&test.done,"gunyah-teardown-get");
	memzero(channels,sizeof(channels));
	controller=(mbox_controller){.name="gunyah-teardown-test",.chans=channels,
		.num_chans=2,.ops=&ops,.con_priv=&test};
	check(!mbox_controller_register(&controller),"register teardown race mailbox fixture");
	mbox_chan*tx=mbox_request_channel_by_spec(&tx_client,&tx_spec);
	mbox_chan*rx=mbox_request_channel_by_spec(&rx_client,&rx_spec);
	check(tx&&rx,"acquire channels for RM teardown race");
	if(tx&&rx){
		int result=gh_rm_probe_test_teardown_race(tx,rx);
		check(!result&&!test.early,
			"RM teardown keeps host getters out while IRQ and mailbox resources are freed");
		if(test.worker){
			int code;
			check(!wait_for_completion_timeout(&test.done,20)&&!task_join(test.worker,&code)&&!code,
				"RM host getter completes after teardown releases the primary lock");
		}
	}
	if(tx)mbox_free_channel(tx);
	if(rx)mbox_free_channel(rx);
	check(!mbox_controller_unregister(&controller),"remove teardown race mailbox fixture");
}

static void probe_deferral(void){
	uint8_t tree[1024] __attribute__((aligned(8)));
	if(!check(!fdt_create_empty_tree(tree,sizeof(tree)),"create mailbox deferral fixture"))return;
	int provider=fdt_add_subnode(tree,0,"mailbox-provider");
	int consumer_node=fdt_add_subnode(tree,0,"resource-manager");
	if(!check(provider>=0&&consumer_node>=0,"create mailbox provider and consumer nodes"))return;
	if(!check(!fdt_setprop_u32(tree,provider,"phandle",1)&&
		!fdt_setprop_u32(tree,provider,"#mbox-cells",1),
		"describe the deferred mailbox provider"))return;
	fdt32_t mboxes[]={cpu_to_fdt32(1),cpu_to_fdt32(0),cpu_to_fdt32(1),cpu_to_fdt32(1)};
	if(!check(!fdt_setprop(tree,consumer_node,"mboxes",mboxes,sizeof(mboxes)),
		"attach both mailbox channels to the provider"))return;
	fdt tree_ptr=tree;
	device consumer={.probe_running=true};
	device selected={.of={.fdt=&tree_ptr,.node=consumer_node}};
	spinlock_init(&consumer.lock);
	check(gh_rm_probe_test_mailbox_defer(&consumer,&selected)==EPROBE_DEFER&&
		consumer.defer_node.node==provider&&consumer.defer_reason&&
		!strcmp(consumer.defer_reason,"mailbox"),
		"mailbox EPROBE_DEFER records its provider supplier for retry");
	check(!gh_rm_probe_test_bad_boot_info(),
		"an unreadable boot description stops probe_check with one dev_err naming it");
	check(!gh_rm_probe_test_container(),
		"a hypervisor node with a resource-manager child starts as its container");
	check(!gh_rm_probe_test_defer_retry(),
		"an EPROBE_DEFER result is retried instead of cached permanently");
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

static void discovery_codec(void){
	uint8_t area[128]={0};
	gh_rm_endpoint endpoint={0};
	gh_put_le16(area,0);gh_put_le16(area+2,3);gh_put_le32(area+4,40);
	gh_put_le32(area+8,16);gh_put_le32(area+12,BIT(31));
	gh_put_le64(area+16,0x100);gh_put_le64(area+24,0x200);
	gh_put_le32(area+32,64);gh_put_le32(area+36,65);
	gh_put_le32(area+40,2);gh_put_le32(area+44,240);
	gh_put_le32(area+48,2);gh_put_le32(area+52,240);
	check(!gh_rm_parse_info_area(area,sizeof(area),&endpoint)&&
		endpoint.source_tag==GH_RM_IO_SOURCE_INFO_AREA&&endpoint.tx_cap==0x100&&
		endpoint.rx_virq==65,"parse a bounded info-area RM endpoint");
	area[40]=0;
	check(gh_rm_parse_info_area(area,sizeof(area),&endpoint)==EPROTO,
		"reject an info-area endpoint with a zero queue depth");
	uint8_t malformed[80]={0};
	gh_put_le16(malformed,0);gh_put_le16(malformed+2,3);gh_put_le32(malformed+4,40);
	gh_put_le32(malformed+8,17);gh_put_le32(malformed+12,BIT(31));
	gh_put_le64(malformed+17,UINT64_C(0x2000000000000000));
	gh_put_le64(malformed+25,UINT64_C(0x200000000));
	gh_put_le32(malformed+33,64);gh_put_le32(malformed+37,65);
	gh_put_le32(malformed+41,2);gh_put_le32(malformed+45,240);
	gh_put_le32(malformed+49,2);gh_put_le32(malformed+53,240);
	check(gh_rm_parse_info_area(malformed,sizeof(malformed),&endpoint)==EPROTO,
		"reject an info-area directory end not aligned to descriptor size");
	gh_put_le32(area+40,2);
	for(uint32_t virq=1020;virq<=4095;virq+=3075){
		gh_put_le32(area+32,virq);
		check(gh_rm_parse_info_area(area,sizeof(area),&endpoint)==EPROTO,
			"reject an info-area VIRQ outside the supported ranges");
	}
	gh_put_le32(area+32,64);
	uint8_t boot[88]={0};
	gh_put_le32(boot,UINT32_C(0xc06b0071));gh_put_le32(boot+4,1);
	gh_put_le32(boot+8,88);gh_put_le32(boot+20,1);
	gh_put_le64(boot+24,0x100000);gh_put_le64(boot+32,4096);
	gh_rm_boot_info info={0};
	check(!gh_rm_parse_boot_info(boot,sizeof(boot),&info)&&info.dtbo_count==1&&
		info.dtbo[0].size==4096,"parse a bounded QCOM boot-info DTBO list");
	gh_put_le64(boot+32,0);
	check(gh_rm_parse_boot_info(boot,sizeof(boot),&info)==EPROTO,
		"reject a zero-sized boot-info DTBO");
}

static void semantic_codec(void){
	static const uint8_t golden_share[60]={
		0,0,0,0,0,0,0,0,2,0,0,0,3,0,7,0,7,0,7,0,
		2,0,0,0,0,0,64,0,0,0,0,0,0,16,0,0,0,0,0,0,
		0,16,64,0,0,0,0,0,0,16,0,0,0,0,0,0,0,0,0,0};
	gh_rm_acl acl[]={{.vmid=3,.perm=7},{.vmid=7,.perm=7}};
	gh_rm_region*regions=zalloc(513*sizeof(*regions));
	if(!check(regions,"allocate semantic region vectors")){free(regions);return;}
	for(unsigned i=0;i<513;i++)regions[i]=(gh_rm_region){.address=0x400000+i*0x1000,.size=0x1000};
	uint8_t*modern=zalloc(GH_RM_MAX_PAYLOAD),*legacy=zalloc(GH_RM_MAX_PAYLOAD);
	size_t used=0,legacy_used=0;
	if(!check(modern&&legacy,"allocate semantic codec vectors")){free(modern);free(legacy);free(regions);return;}
	check(!gh_rm_codec_modern.encode_parcel(false,0,acl,2,regions,2,false,modern,GH_RM_MAX_PAYLOAD,&used)&&used==60&&
		!gh_rm_codec_legacy.encode_parcel(false,0,acl,2,regions,2,false,legacy,GH_RM_MAX_PAYLOAD,&legacy_used)&&legacy_used==60&&
		!memcmp(modern,golden_share,sizeof(golden_share))&&
		modern[8]==2&&modern[10]==0&&gh_get_le32(legacy+8)==2&&legacy[10]==0,
		"production parcel bytes match the independent common-vector fixture for both ACL widths");
	check(gh_rm_codec_modern.encode_parcel(false,0,acl,2,regions,2,false,modern,59,&used)==EMSGSIZE&&
		gh_rm_codec_modern.encode_parcel(false,0,acl,2,regions,2,false,modern,GH_RM_MAX_PAYLOAD,&used)==0&&
		gh_rm_codec_modern.encode_append(0x45678,regions,513,true,modern,GH_RM_MAX_PAYLOAD,&used)==EINVAL,
		"parcel codec rejects short buffers and an oversized append atomically");
	check(!gh_rm_codec_modern.encode_append(0x45678,regions,512,false,modern,GH_RM_MAX_PAYLOAD,&used)&&
		used==12+512*16&&!gh_rm_codec_modern.encode_append(0x45678,regions+512,1,true,modern,GH_RM_MAX_PAYLOAD,&used),
		"513 regions are emitted as a non-final 512 entry append plus a final entry");
	gh_rm_region overlap[]={{.address=0x1000,.size=0x2000},{.address=0x2000,.size=0x1000}};
	check(gh_rm_codec_modern.encode_parcel(true,0,acl,1,overlap,2,false,modern,GH_RM_MAX_PAYLOAD,&used)==EINVAL,
		"parcel codec rejects overlapping physical regions before transmission");
	check(gh_rm_codec_modern.encode_parcel(true,0,acl,2,regions,2,false,modern,GH_RM_MAX_PAYLOAD,&used)==EINVAL&&
		gh_rm_codec_modern.encode_parcel(false,0,acl,1,regions,2,false,modern,GH_RM_MAX_PAYLOAD,&used)==EINVAL&&
		gh_rm_codec_modern.encode_parcel(false,0,acl,3,regions,2,false,modern,GH_RM_MAX_PAYLOAD,&used)==EINVAL,
		"lend and share ACL cardinality are enforced by the codec");
	check(!gh_rm_codec_modern.encode_config(7,0,0x45678,0,0,0x1000,0x2000,modern,GH_RM_MAX_PAYLOAD,&used)&&used==40&&
		gh_get_le16(modern)==7&&gh_get_le32(modern+4)==0x45678,
		"config codec emits the fixed 40-byte little-endian request");
	free(modern);free(legacy);
	free(regions);
}

static void abi_policy(void){
	gh_ident ident={.api=BIT(15)|1,.features={BIT(1)|BIT(2)|BIT(5),0,0},
		.entry=GH_ENTRY_SMCCC};
	gh_abi abi={0};
	check(!gh_abi_from_ident(&ident,&abi)&&abi.kind==VIRT_ENGINE_GUNYAH_UPSTREAM&&
		abi.hc==&gh_hcall_smccc_ops&&(abi.ops_mask&(GH_ABI_MSGQ|GH_ABI_PROXY|GH_ABI_BELL|GH_ABI_SHARE|GH_ABI_LEND))==
		(GH_ABI_MSGQ|GH_ABI_PROXY|GH_ABI_BELL|GH_ABI_SHARE|GH_ABI_LEND)&&
		!(abi.ops_mask&GH_ABI_MMIO),
		"SMCCC identity exposes only the common capability subset without a stable profile");
	ident.entry=GH_ENTRY_RAW;
	check(!gh_abi_from_ident(&ident,&abi)&&abi.kind==VIRT_ENGINE_GUNYAH_DOWNSTREAM&&
		abi.hc==&gh_hcall_raw_ops&&!(abi.ops_mask&GH_ABI_MMIO),
		"raw identity keeps the legacy entry separate and does not infer modern MMIO");
	ident.entry=GH_ENTRY_NONE;
	check(gh_abi_from_ident(&ident,&abi)==EINVAL,"an unidentified entry cannot select an engine");
}

static void resource_inventory(void){
	gh_rm*rm=zalloc(sizeof(*rm));
	if(!check(!!rm,"allocate read-only resource query fixture"))return;
	fake_rm f={0};
	gh_rm_resource*items=NULL;
	unsigned count=0;
	gh_rm_init(rm,&fake_io_modern,&f);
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
	f=(fake_rm){.mode=23};
	init_fake(rm,&f);
	check(gh_rm_query_resources(rm,&items,&count)==EPROTO&&rm->poisoned&&!items&&!count,
		"reject an unknown resource type before publishing inventory");
	free(items);
	items = NULL;
	count = 0;
	f=(fake_rm){.mode=24};
	init_fake(rm,&f);
	check(gh_rm_query_vmid(rm,&self)==EPROTO&&rm->poisoned,
		"reject a truncated GET_VMID reply before reading fields");
	free(rm);
}

static int discovery_irq_translate(irq_domain*domain,const irq_fwspec*spec,
	uint64_t*hwirq,irq_type*type){
	(void)domain;
	if(!spec||spec->param_count!=3||!hwirq||!type)return EINVAL;
	*hwirq=spec->param[1];
	*type=(irq_type)spec->param[2];
	return *hwirq<8192?0:ERANGE;
}

static void duplicate_nodes(void){
	static uint64_t storage[512];
	fdt tree=storage;
	static const char*const names[]={"qcom,resource-manager-rpc@2a3608d14d065fa0",
		"qcom,resource-manager-rpc@c987ce9f1370af7d"};
	static const uint64_t caps[][2]={{UINT64_C(0x2a3608d14d065fa0),UINT64_C(0x2a3608d14d06abf8)},
		{UINT64_C(0xc987ce9f1370af7d),UINT64_C(0xc987ce9f13701b59)}};
	static fdt32_t irqs[6];
	irqs[0]=0;irqs[1]=cpu_to_fdt32(7000);irqs[2]=cpu_to_fdt32(1);
	irqs[3]=0;irqs[4]=cpu_to_fdt32(7001);irqs[5]=cpu_to_fdt32(1);
	int parent,node;
	irq_domain*domain=NULL;
	static irq_chip chip={.name="gunyah-discovery-test"};
	static const irq_domain_ops irq_ops={.translate=discovery_irq_translate};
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
	static of_node first,second;
	first=(of_node){.fdt=&tree,.node=of_subnode_offset(tree,parent,names[0])};
	second=(of_node){.fdt=&tree,.node=of_subnode_offset(tree,parent,names[1])};
	of_node runtime_parent={0};
	if(of_irq_get_parent(&first,&runtime_parent))goto bad;
	domain=irq_domain_create("gunyah-discovery-test",tree,runtime_parent.node,8192,
		&chip,&irq_ops,NULL,NULL,0);
	if(!check(!!domain,"create the IRQ domain used by production discovery"))goto bad;
	uint64_t tx,rx;
	check(!gh_rm_dt_caps(&first,&tx,&rx)&&tx==caps[0][0]&&rx==caps[0][1],"preserve original RM capability pair");
	check(!gh_rm_dt_caps(&second,&tx,&rx)&&tx==caps[1][0]&&rx==caps[1][1],"parse boot-added RM capability pair");
	check(gh_rm_dt_same_irqs(&second,&first),"skip second runtime RM sharing bound TX/RX IRQs");
	check(!gh_rm_dt_same_irqs(&first,&first),"the bound node is not its own duplicate");
	gh_rm*rm=zalloc(sizeof(*rm));
	if(!check(!!rm,"allocate preferred RM candidate model"))goto bad;
	static of_node selected;
	static gh_rm_endpoint endpoint;
	selected=(of_node){0};
	endpoint=(gh_rm_endpoint){0};
	check(gh_rm_discover_live_endpoint(&first,&endpoint,&selected)==EPROTO&&
		!selected.fdt,"production discovery rejects conflicting same-IRQ capability pairs before TX");
	check(!gh_rm_probe_test_conflict(&first,"discovery",2),
		"conflicting RM candidates stop probe_check with a dev_err listing both");
	check(!gh_rm_probe_test_refused_again(&first,&second),
		"a conflict that returns or changes is reported again");
	for(unsigned i=0;i<2;i++){
		fdt64_t reg[]={cpu_to_fdt64(caps[0][0]),cpu_to_fdt64(caps[0][1])};
		fdt_setprop(tree,i?second.node:first.node,"reg",reg,sizeof(reg));
	}
	check(!gh_rm_discover_live_endpoint(&first,&endpoint,&selected)&&selected.node==first.node&&
		endpoint.tx_cap==caps[0][0]&&endpoint.rx_cap==caps[0][1],
		"production discovery returns the selected live endpoint for mailbox binding");
	check(!gh_rm_probe_test_lock_interrupt(&second),
		"probe_check waits for primary lock despite a pending signal");
	check(!gh_rm_probe_test_claim_lock_interrupt(&second),
		"probe claim waits for primary lock despite a pending signal");
	check(!gh_rm_probe_test_error_logs(),
		"probe claim and removal EBUSY paths emit named error logs");
	{
		/* same length, so no node moves: equal TX and RX capabilities are unreadable */
		fdt64_t reg[]={cpu_to_fdt64(caps[0][0]),cpu_to_fdt64(caps[0][0])};
		fdt_setprop(tree,first.node,"reg",reg,sizeof(reg));
	}
	check(!gh_rm_probe_test_conflict(&first,"candidate selection",1),
		"an RM node whose own capabilities are unreadable stops selection with a dev_err");
	{
		fdt64_t reg[]={cpu_to_fdt64(caps[0][0]),cpu_to_fdt64(caps[0][1])};
		fdt_setprop(tree,first.node,"reg",reg,sizeof(reg));
	}
	static device fallback,selected_device;
	device*owner=NULL;
	fallback=(device){.of=second};
	selected_device=(device){.of=first};
	check(!gh_rm_probe_test_selected_device(&fallback,&selected_device,&owner)&&owner==&selected_device,
		"mailbox setup follows the endpoint selected by production discovery");
	irqs[4]=cpu_to_fdt32(962);
	fdt_setprop(tree,second.node,"interrupts",irqs,sizeof(irqs));
	check(!gh_rm_dt_same_irqs(&second,&first),"distinct RM IRQ pairs keep their probe behaviour");
	irqs[4]=cpu_to_fdt32(961);
	fdt_setprop(tree,second.node,"interrupts",irqs,sizeof(irqs));
	fdt_setprop_string(tree,second.node,"status","disabled");
	check(!gh_rm_dt_same_irqs(&second,&first),"disabled RM nodes are not duplicate candidates");
	fdt_del_node(tree,second.node);
	first.node=fdt_subnode_offset(tree,parent,names[0]);
	static fake_rm refusal,unknown,reserved,ambiguous_transport,oversized_transport;
	refusal=(fake_rm){.mode=17};
	init_fake(rm,&refusal);
	first.node=of_subnode_offset(tree,parent,names[0]);
	gh_rm_resource*items=NULL;
	unsigned count=0;
	check(gh_rm_query_resources(rm,&items,&count)==EPERM&&rm->reply_error_valid&&rm->reply_error==3,
		"retain raw RM refusal code for transport diagnostics");
	unknown=(fake_rm){.mode=18};
	gh_rm_init(rm,&fake_io_modern,&unknown);
	uint16_t vmid;
	check(gh_rm_query_vmid(rm,&vmid)==EPROTO&&!rm->poisoned&&rm->reply_error_valid&&rm->reply_error==0x1234,
		"retain unknown raw RM status without poisoning a complete reply");
	unknown = (fake_rm){.mode=18};
	init_fake(rm, &unknown);
	rm->self_vmid = 3;
	gh_rm_vm unknown_alloc = { 0 };
	check(gh_rm_vm_alloc(rm, &unknown_alloc) == EPROTO &&
		rm->poisoned &&
		unknown_alloc.uncertain && !unknown_alloc.allocated && !rm->vms &&
		rm->reply_error_valid && rm->reply_error == 0x1234,
		"unknown complete VM_ALLOC errors quarantine uncertain allocation ownership");
	gh_rm_io guarded=fake_io_modern;
	guarded.vmid_reserved=fake_reserved;
	reserved=(fake_rm){.mode=19};
	gh_rm_init(rm,&guarded,&reserved);
	rm->self_vmid=3;
	gh_rm_vm refused={0};
	check(gh_rm_vm_alloc(rm,&refused)==EPROTO&&rm->poisoned&&refused.uncertain&&!refused.allocated&&
		!rm->vms&&reserved.calls==1&&gh_rm_vm_dealloc(&refused)==EINVAL&&reserved.calls==1,
		"a reserved allocation reply permits no lifecycle call or deallocation");
	ambiguous_transport=(fake_rm){.mode=20};
	init_fake(rm,&ambiguous_transport);
	gh_rm_vm ambiguous={0};
	check(gh_rm_vm_alloc(rm,&ambiguous)==EPROTO&&rm->poisoned&&ambiguous.uncertain&&
		!ambiguous.allocated&&ambiguous_transport.sends==1&&!ambiguous_transport.calls,
		"an unknown send result cannot prove that the request had no side effects");
	 oversized_transport=(fake_rm){.mode=25};
	init_fake(rm,&oversized_transport);
	gh_rm_vm oversized={0};
	check(gh_rm_vm_alloc(rm,&oversized)==EMSGSIZE&&rm->poisoned&&oversized.uncertain&&
		!oversized.allocated&&!rm->vms,
		"an oversized VM_ALLOC reply quarantines allocation ownership");
	free(rm);
	int secure=fdt_add_subnode(tree,0,"secure-loader");
	if(secure<0||fdt_setprop_string(tree,secure,"compatible","qcom,gh-secure-vm-loader")||
		fdt_setprop_u32(tree,secure,"qcom,vmid",0x45))goto bad;
	of_node root={.fdt=&tree,.node=0};
	check(gh_rm_dt_vmid_reserved(&root,0x45)&&!gh_rm_dt_vmid_reserved(&root,0x123),
		"firmware VM exclusions come from DT rather than fixed VMIDs");
	device bound={.of=root};
	of_node info_endpoint={0};
	check(!gh_rm_probe_test_vmid_source(&bound,&info_endpoint,0x123),
		"production VMID ownership uses the bound driver DT node for info-area endpoints");
	fdt_setprop_string(tree,secure,"status","disabled");
	check(gh_rm_dt_vmid_reserved(&root,0x45),"a disabled loader does not establish that its firmware VM is absent");
	fdt_delprop(tree,secure,"qcom,vmid");
	check(gh_rm_dt_vmid_reserved(&root,0x123),"malformed firmware identity declarations fail closed");
	if(domain){
		irq_domain_dispose_mappings(domain);
		irq_domain_remove(domain);
	}
	return;
bad:
	check(false,"populate real runtime RM nodes");
	if(domain){
		irq_domain_dispose_mappings(domain);
		irq_domain_remove(domain);
	}
}

static int rpc_selftest(void){
	passed=failed=0;
	abi_vectors();
	codec();
	vm_codec();
	memory_codec();
	transport_abi();
	unknown_notifications();
	transactions();
	device_tree();
	transport_selection();
	mailbox_transport();
	teardown_race();
	probe_deferral();
	identification();
	abi_policy();
	discovery_codec();
	semantic_codec();
	pseudo_parcels();
	eager_memory();
	resource_inventory();
	duplicate_nodes();
	log_info("Gunyah RM RPC self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

static int rm_hardware_selftest(void){
	int r=gh_rm_diagnostic();
	if(!r)log_debug("RM diagnostic passed");
	else if(r==ENODEV)log_debug("RM diagnostic unavailable: %s",strerror(r));
	else log_error("RM diagnostic failed: %s",strerror(r));
	return r;
}

static int identify_hardware_selftest(void){
	return gh_identify_diagnostic(false);
}

static int inventory_hardware_selftest(void){
	return gh_identify_diagnostic(true);
}

REGISTER_DRIVER_SELFTEST(gunyah_rpc,"gunyah-rpc","Gunyah RM wire format and transaction ownership",rpc_selftest,SELFTEST_DEFAULT);
REGISTER_DRIVER_SELFTEST(gunyah_rm,"gunyah-rm","Gunyah RM empty VM teardown",rm_hardware_selftest,SELFTEST_ALLOW_ENODEV);
REGISTER_DRIVER_SELFTEST(gunyah_identify,"gunyah-identify","Gunyah hypervisor identification",identify_hardware_selftest,SELFTEST_ALLOW_ENODEV);
REGISTER_DRIVER_SELFTEST(gunyah_rm_info,"gunyah-rm-info","Gunyah RM resource inventory",inventory_hardware_selftest,SELFTEST_ALLOW_ENODEV);
