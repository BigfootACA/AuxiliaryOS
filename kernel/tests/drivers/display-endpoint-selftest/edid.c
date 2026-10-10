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

void display_endpoint_test_edid(void){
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
