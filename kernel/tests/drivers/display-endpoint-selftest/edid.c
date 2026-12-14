/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "display-endpoint-test"
#include"display-endpoint-fixture.h"
#include<kernel/interaction/display/display-edid.h>
#include"../../../drivers/interaction/display/edid/virtio.h"

static void checksum(uint8_t*block){
	uint8_t sum=0;
	block[DISPLAY_EDID_BLOCK_SIZE-1]=0;
	for(size_t i=0;i<DISPLAY_EDID_BLOCK_SIZE;i++)sum+=block[i];
	block[DISPLAY_EDID_BLOCK_SIZE-1]=(uint8_t)-sum;
}

static void dtd(
	uint8_t*d,uint16_t clock_10khz,uint16_t hactive,uint16_t hblank,
	uint16_t vactive,uint16_t vblank,uint8_t hoff,uint8_t hwidth,
	uint8_t voff,uint8_t vwidth,uint8_t flags
){
	d[0]=(uint8_t)clock_10khz;
	d[1]=(uint8_t)(clock_10khz>>8);
	d[2]=(uint8_t)hactive;
	d[3]=(uint8_t)hblank;
	d[4]=(uint8_t)((hactive>>8)<<4|(hblank>>8));
	d[5]=(uint8_t)vactive;
	d[6]=(uint8_t)vblank;
	d[7]=(uint8_t)((vactive>>8)<<4|(vblank>>8));
	d[8]=hoff;
	d[9]=hwidth;
	d[10]=(uint8_t)(voff<<4|(vwidth&0xfU));
	d[11]=(uint8_t)(((hoff>>2)&0xc0U)|((hwidth>>4)&0x30U)|
		((voff>>2)&0x0cU)|((vwidth>>4)&0x03U));
	d[17]=flags;
}

static void range_test(void){
	uint8_t bytes[DISPLAY_EDID_BLOCK_SIZE]={0,255,255,255,255,255,255,0};
	display_edid_refresh_range range;
	uint8_t*d=bytes+72;
	bytes[18]=1,bytes[19]=4,bytes[24]=1;
	d[3]=0xfd,d[5]=40,d[6]=144,d[10]=1;
	checksum(bytes);
	display_endpoint_test_check(!display_edid_get_refresh_range(bytes,sizeof(bytes),&range)&&
		range.valid&&range.min_millihz==40000&&range.max_millihz==144000,
		"shared EDID parser preserves continuous monitor range limits");
	d[4]=3;
	checksum(bytes);
	display_endpoint_test_check(!display_edid_get_refresh_range(bytes,sizeof(bytes),&range)&&
		range.min_millihz==295000&&range.max_millihz==399000,
		"EDID 1.4 range offsets extend both refresh endpoints");
	d[4]=0,d[5]=0;
	checksum(bytes);
	display_endpoint_test_check(display_edid_get_refresh_range(bytes,sizeof(bytes),&range)==EPROTO&&
		!range.valid,"zero EDID range is rejected");
	d[5]=145;
	checksum(bytes);
	display_endpoint_test_check(display_edid_get_refresh_range(bytes,sizeof(bytes),&range)==EPROTO,
		"reversed EDID range is rejected");
	d[5]=40,d[10]=0;
	checksum(bytes);
	display_endpoint_test_check(display_edid_get_refresh_range(bytes,sizeof(bytes),&range)==ENOENT&&
		!range.valid,"GTF range limits do not imply continuous VRR support");
	d[10]=2;
	checksum(bytes);
	display_endpoint_test_check(display_edid_get_refresh_range(bytes,sizeof(bytes),&range)==ENOENT&&
		!range.valid,"secondary GTF range limits do not imply continuous VRR support");
	d[10]=4;
	checksum(bytes);
	display_endpoint_test_check(display_edid_get_refresh_range(bytes,sizeof(bytes),&range)==ENOENT&&
		!range.valid,"CVT range limits do not imply continuous VRR support");
	d[10]=255;
	checksum(bytes);
	display_endpoint_test_check(display_edid_get_refresh_range(bytes,sizeof(bytes),&range)==ENOENT&&
		!range.valid,"unknown range formula does not imply continuous VRR support");
	d[10]=1,d[3]=0xfc;
	checksum(bytes);
	display_endpoint_test_check(display_edid_get_refresh_range(bytes,sizeof(bytes),&range)==ENOENT&&
		!range.valid,"monitor name descriptor cannot supply refresh bounds");
	d[3]=0xff;
	checksum(bytes);
	display_endpoint_test_check(display_edid_get_refresh_range(bytes,sizeof(bytes),&range)==ENOENT&&
		!range.valid,"monitor serial descriptor cannot supply refresh bounds");
	d[3]=0xfd;
	d[10]=1,bytes[24]=0;
	checksum(bytes);
	display_endpoint_test_check(display_edid_get_refresh_range(bytes,sizeof(bytes),&range)==ENOENT,
		"EDID without continuous frequency support cannot advertise VRR range");
	bytes[24]=1,bytes[19]=3;
	checksum(bytes);
	display_endpoint_test_check(display_edid_get_refresh_range(bytes,sizeof(bytes),&range)==ENOENT,
		"pre-1.4 EDID does not imply continuous VRR support");
	bytes[19]=4;
	checksum(bytes);
	bytes[127]^=1;
	display_endpoint_test_check(display_edid_get_refresh_range(bytes,sizeof(bytes),&range)==EPROTO&&
		!range.valid,"bad EDID checksum cannot supply refresh bounds");
}

static void timing_test(void){
	uint8_t bytes[2*DISPLAY_EDID_BLOCK_SIZE]={0,255,255,255,255,255,255,0};
	bytes[18]=1,bytes[19]=4,bytes[126]=1;
	dtd(bytes+54,2517,640,160,480,45,16,96,10,2,0x18);
	dtd(bytes+72,14850,1920,280,1080,45,88,44,4,5,0x18);
	uint8_t*cta=bytes+DISPLAY_EDID_BLOCK_SIZE;
	cta[0]=0x02,cta[2]=7,cta[4]=(2U<<5)|2U,cta[5]=1,cta[6]=4;
	checksum(bytes);
	checksum(cta);
	display_timing timings[4]={0};
	size_t written=0,total=0,count;
	display_endpoint_test_check(
		!display_edid_timings(bytes,sizeof(bytes),timings,ARRAY_SIZE(timings),&written,&total)&&
		written==3&&total==3,"EDID parser reads base detailed timings and merges CTA VIC duplicates");
	display_endpoint_test_check(
		timings[0].hdisplay==640&&timings[0].vdisplay==480&&(timings[0].flags&DISPLAY_TIMING_PREFERRED)&&
		timings[0].hsync_start==656&&timings[0].hsync_end==752&&
		timings[0].vsync_start==490&&timings[0].vsync_end==492&&
		timings[1].hdisplay==1920&&timings[1].clock_khz==148500&&timings[2].hdisplay==1280,
		"EDID timing order, clocks, sync geometry and preferred descriptor are preserved");
	display_endpoint_test_check(
		timings[2].clock_khz==74250&&timings[2].hsync_start==1390&&timings[2].hsync_end==1430&&
		timings[2].htotal==1650&&timings[2].vsync_start==725&&timings[2].vsync_end==730&&timings[2].vtotal==750,
		"CTA VIC modes keep their full sync widths instead of using a private bridge table");
	display_endpoint_test_check(
		display_edid_mode_vic(&timings[0])==1&&display_edid_mode_vic(&timings[1])==16&&
		display_edid_mode_vic(&timings[2])==4&&!display_edid_mode_vic(NULL),
		"shared VIC lookup preserves HDMI AVI infoframe selection");
	display_endpoint_test_check(
		display_edid_timings(bytes,sizeof(bytes),timings,1,&written,&total)==ENOSPC&&
		written==1&&total==3,"EDID parser reports complete required count when its output is too small");
	display_mode modes[4]={0};
	display_endpoint_test_check(
		!display_edid_build_modes(timings,3,1280U*720U*4U,modes,ARRAY_SIZE(modes),&written,&total)&&
		written==2&&total==2&&modes[0].height==480&&modes[1].width==1280&&
		modes[0].stride==640U*4U&&modes[1].buffer_length==1280U*720U*4U,
		"mode conversion filters timings which exceed accessible scanout storage");
	display_endpoint_test_check(
		display_edid_build_modes(timings,3,SIZE_MAX,modes,1,&written,&total)==ENOSPC&&
		written==1&&total==3,"mode conversion reports modes dropped by a full output array");
	uint8_t invalid[DISPLAY_EDID_BLOCK_SIZE]={0,255,255,255,255,255,255,0};
	dtd(invalid+54,2517,640,160,480,45,16,0,10,2,0x18);
	checksum(invalid);
	display_endpoint_test_check(
		!display_edid_timings(invalid,sizeof(invalid),timings,ARRAY_SIZE(timings),&written,&total)&&
		!written&&!total,"zero-width sync timing is rejected instead of becoming a mode");
	invalid[DISPLAY_EDID_BLOCK_SIZE-1]^=1;
	display_endpoint_test_check(
		display_edid_timings(invalid,sizeof(invalid),timings,ARRAY_SIZE(timings),&written,&total)==EPROTO,
		"timing parser refuses a block whose checksum no longer covers its contents");
	uint8_t header[DISPLAY_EDID_BLOCK_SIZE]={0};
	header[0]=1;
	checksum(header);
	count=0;
	display_endpoint_test_check(
		display_edid_append_timings(header,true,timings,ARRAY_SIZE(timings),&count)==EPROTO,
		"base EDID timing parsing requires the standard header");
}

static void television_test(void){
	uint8_t block[DISPLAY_EDID_BLOCK_SIZE]={0x70,0x20,0,3,0};
	block[5]=(uint8_t)-(block[1]+block[3]);
	checksum(block);
	display_endpoint_test_check(display_edid_is_television(block),
		"DisplayID 2.0 declares a TV sink");
	block[127]^=1;
	display_endpoint_test_check(!display_edid_is_television(block),
		"invalid EDID checksum cannot declare a TV");
	block[127]^=1;
	block[1]=0x13,block[3]=4,block[5]=(uint8_t)-(block[1]+block[3]);
	checksum(block);
	display_endpoint_test_check(display_edid_is_television(block),
		"DisplayID 1.3 declares a TV sink");
	block[1]=0x20,block[5]=(uint8_t)-(block[1]+block[3]);
	checksum(block);
	display_endpoint_test_check(!display_edid_is_television(block),
		"2.0 desktop productivity is not a TV");
	block[3]=3;
	checksum(block);
	display_endpoint_test_check(!display_edid_is_television(block),
		"outer checksum cannot repair a corrupt DisplayID section");
	block[2]=122;
	block[5]=0;
	checksum(block);
	display_endpoint_test_check(!display_edid_is_television(block),
		"DisplayID section cannot include the EDID checksum");
	display_endpoint_test_check(!display_edid_is_television(NULL),
		"missing EDID block cannot declare a TV");
}

void display_endpoint_test_edid(void){
	television_test();
	range_test();
	timing_test();
	display_endpoint_fixture*fixture=display_endpoint_test_create("display-edid");
	if(!display_endpoint_test_check(fixture!=NULL,"create real EDID metadata endpoint"))return;
	display_endpoint*endpoint=display_endpoint_ref(fixture->display.endpoint);
	uint8_t bytes[2*DISPLAY_EDID_BLOCK_SIZE]={0,255,255,255,255,255,255,0};
	bytes[18]=1;
	bytes[19]=4;
	bytes[126]=1;
	checksum(bytes);
	checksum(bytes+DISPLAY_EDID_BLOCK_SIZE);
	display_edid_snapshot first={0},second={0};
	display_endpoint_test_check(display_edid_valid(bytes,sizeof(bytes)),"EDID validates header, declared extensions and every checksum");
	display_endpoint_test_check(!display_edid_valid(NULL,sizeof(bytes))&&!display_edid_valid(bytes,0)&&
		!display_edid_valid(bytes,sizeof(bytes)-1)&&!display_edid_valid(bytes,DISPLAY_EDID_BLOCK_SIZE),"EDID rejects null, short and missing extension bytes");
	display_endpoint_test_check(!display_endpoint_edid_get(endpoint,&first)&&!first.active_size&&!first.active&&!first.override_present,
		"EDID absence is an empty snapshot without fabricated bytes");
	display_edid_snapshot_put(&first);
	uint64_t generation=display_inventory_generation();
	display_endpoint_test_check(!display_endpoint_edid_update(endpoint,DISPLAY_EDID_DISCOVERED,bytes,sizeof(bytes),0)&&
		display_inventory_generation()>generation,"discovered EDID changes inventory and observer generation");
	display_endpoint_test_check(!display_endpoint_edid_get(endpoint,&first)&&first.discovered_size==sizeof(bytes)&&
		first.active==first.discovered&&!memcmp(first.active,bytes,sizeof(bytes)),"unmodified discovered EDID supplies active bytes");
	bytes[12]=9;
	checksum(bytes);
	display_endpoint_test_check(first.discovered[12]==0,"snapshot never aliases caller-owned EDID input");
	bytes[DISPLAY_EDID_BLOCK_SIZE+1]^=1;
	display_endpoint_test_check(display_endpoint_edid_update(endpoint,DISPLAY_EDID_DISCOVERED,bytes,sizeof(bytes),0)==EPROTO,
		"bad extension checksum cannot replace valid metadata");
	bytes[DISPLAY_EDID_BLOCK_SIZE+1]^=1;
	display_endpoint_test_check(!display_endpoint_edid_get(endpoint,&second)&&second.generation==first.generation,
		"rejected replacement leaves generation and immutable bytes intact");
	display_edid_snapshot_put(&second);
	display_endpoint_test_check(display_endpoint_edid_update(endpoint,DISPLAY_EDID_DISCOVERED,bytes,sizeof(bytes),DISPLAY_EDID_POLICY_HOT_PLUG)==EINVAL&&
		display_endpoint_edid_update(endpoint,DISPLAY_EDID_OVERRIDE,NULL,sizeof(bytes),0)==EINVAL,
		"source policy and pointer-length pairs are checked before modification");
	display_endpoint_test_check(!display_endpoint_edid_update(endpoint,DISPLAY_EDID_OVERRIDE,bytes,sizeof(bytes),DISPLAY_EDID_POLICY_HOT_PLUG)&&
		!display_endpoint_edid_get(endpoint,&second)&&second.override_present&&second.active==second.replacement&&second.active[12]==9,
		"platform replacement supplies active EDID with independent hotplug policy");
	display_edid_snapshot_put(&second);
	display_endpoint_test_check(!display_endpoint_edid_update(endpoint,DISPLAY_EDID_OVERRIDE,bytes,sizeof(bytes),DISPLAY_EDID_POLICY_DONT_OVERRIDE)&&
		!display_endpoint_edid_get(endpoint,&second)&&second.active==second.discovered&&second.active[12]==0,
		"DONT_OVERRIDE preserves discovered active EDID while retaining replacement policy");
	display_edid_snapshot_put(&second);
	display_endpoint_test_check(!display_endpoint_edid_update(endpoint,DISPLAY_EDID_OVERRIDE,NULL,0,DISPLAY_EDID_POLICY_HOT_PLUG)&&
		!display_endpoint_edid_get(endpoint,&second)&&second.override_present&&!second.replacement&&second.active==second.discovered,
		"policy-only override carries policy without inventing EDID");
	display_edid_snapshot_put(&second);
	display_endpoint_test_check(!display_endpoint_edid_update(endpoint,DISPLAY_EDID_DISCOVERED,NULL,0,0)&&
		!display_endpoint_edid_get(endpoint,&second)&&!second.active&&!second.discovered,"removing discovered EDID clears future snapshots");
	display_edid_snapshot_put(&second);
	display_endpoint_test_check(first.discovered_size==sizeof(bytes)&&display_edid_valid(first.discovered,first.discovered_size),
		"retained snapshot survives multiple source replacements and removal");
	display_endpoint_test_check(!display_endpoint_edid_update(endpoint,DISPLAY_EDID_OVERRIDE,bytes,sizeof(bytes),DISPLAY_EDID_POLICY_DONT_OVERRIDE)&&
		!display_endpoint_edid_get(endpoint,&second)&&second.active==second.replacement,
		"DONT_OVERRIDE falls back to replacement when the display has no valid EDID");
	display_edid_snapshot_put(&second);
	display_endpoint_test_check(!display_device_unregister(&fixture->display)&&
		display_endpoint_edid_update(endpoint,DISPLAY_EDID_DISCOVERED,bytes,sizeof(bytes),0)==ENODEV,
		"unplug gates new EDID writes without freeing retained snapshots");
	display_endpoint_test_destroy(fixture);
	display_endpoint_put(endpoint);
	display_endpoint_test_check(display_edid_valid(first.discovered,first.discovered_size),"EDID snapshot outlives both endpoint and hardware");
	display_edid_snapshot_put(&first);
	display_edid_snapshot_put(&first);

	fixture=display_endpoint_test_create("virtio-edid-response");
	if(!display_endpoint_test_check(fixture!=NULL,"create output for VirtIO EDID response decoding"))return;
	uint8_t response[VIRTIO_GPU_EDID_MAX_SIZE];
	memcpy(response,bytes,sizeof(bytes));
	memset(response+sizeof(bytes),0xa5,sizeof(response)-sizeof(bytes));
	endpoint=fixture->display.endpoint;
	display_endpoint_test_check(!vgpu_update_edid(endpoint,response,sizeof(response))&&!display_endpoint_edid_get(endpoint,&first)&&
		first.discovered_size==sizeof(bytes),"VirtIO padded1024-byte response exports only declared valid EDID blocks");
	display_edid_snapshot_put(&first);
	display_endpoint_test_check(vgpu_update_edid(endpoint,response,DISPLAY_EDID_BLOCK_SIZE)==EPROTO,
		"VirtIO rejects extension length exceeding returned bytes");
	display_endpoint_test_check(vgpu_update_edid(endpoint,response,sizeof(response)+1)==EPROTO,
		"VirtIO rejects oversized response payload before indexing it");
	response[128]^=1;
	display_endpoint_test_check(vgpu_update_edid(endpoint,response,sizeof(response))==EPROTO,
		"VirtIO padding does not hide corrupt declared EDID extensions");
	display_endpoint_test_check(!vgpu_update_edid(endpoint,NULL,0)&&!display_endpoint_edid_get(endpoint,&first)&&!first.discovered_size,
		"empty VirtIO EDID response removes data without inventing a monitor");
	display_edid_snapshot_put(&first);
	display_endpoint_test_destroy(fixture);
}
