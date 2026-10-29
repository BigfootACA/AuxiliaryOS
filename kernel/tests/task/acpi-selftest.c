/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "acpi-test"
#include"../../firmware/acpi/acpi-private.h"
#include<crc.h>
#include<kernel/core/log.h>
#include<kernel/tests/selftest.h>

typedef enum fixture_offset{
	FIXTURE_RSDP,
	FIXTURE_XSDT=64,
	FIXTURE_FADT=256,
	FIXTURE_DSDT=512,
	FIXTURE_FACS=640,
	FIXTURE_BGRT=768,
	FIXTURE_BITMAP=896,
	FIXTURE_SSDT=1024,
	FIXTURE_SIZE=2048,
}fixture_offset;

#define FIXTURE_PHYSICAL UINT64_C(0x10000000)

typedef struct acpi_fixture{
	uint8_t bytes[FIXTURE_SIZE];
	unsigned visits;
	unsigned nvs_visits;
	unsigned root_reads;
	bool change_root;
}acpi_fixture;

static unsigned passed,failed;

static void check(bool success,const char*description){
	if(success)passed++;
	else{
		failed++;
		log_error("FAIL: %s",description);
	}
}

static void finish_header(acpi_header*header){
	header->checksum=0;
	header->checksum=0-acpi_checksum(header,header->length);
}

static void header_at(acpi_fixture*fixture,fixture_offset offset,const char*signature,size_t size){
	acpi_header*header=(void*)(fixture->bytes+offset);
	memcpy(header->signature,signature,4);
	header->length=size;
	header->revision=2;
	memcpy(header->oem_id,"AUXOS ",6);
	finish_header(header);
}

static void finish_rsdp(acpi_rsdp*rsdp){
	rsdp->checksum=0;
	rsdp->extended_checksum=0;
	rsdp->checksum=0-acpi_checksum(rsdp,offsetof(acpi_rsdp,length));
	rsdp->extended_checksum=0-acpi_checksum(rsdp,rsdp->length);
}

static void fixture_reset(acpi_fixture*fixture){
	memset(fixture,0,sizeof(*fixture));
	acpi_rsdp*rsdp=(void*)fixture->bytes;
	memcpy(rsdp->signature,"RSD PTR ",8);
	rsdp->revision=2;
	rsdp->length=sizeof(*rsdp);
	rsdp->xsdt=FIXTURE_PHYSICAL+FIXTURE_XSDT;
	finish_rsdp(rsdp);
	header_at(fixture,FIXTURE_XSDT,"XSDT",sizeof(acpi_header)+3*sizeof(uint64_t));
	uint64_t roots[]={FIXTURE_PHYSICAL+FIXTURE_FADT,FIXTURE_PHYSICAL+FIXTURE_BGRT,FIXTURE_PHYSICAL+FIXTURE_SSDT};
	memcpy(fixture->bytes+FIXTURE_XSDT+sizeof(acpi_header),roots,sizeof(roots));
	finish_header((void*)(fixture->bytes+FIXTURE_XSDT));
	header_at(fixture,FIXTURE_FADT,"FACP",sizeof(acpi_fadt_links));
	acpi_fadt_links*fadt=(void*)(fixture->bytes+FIXTURE_FADT);
	fadt->dsdt=fadt->x_dsdt=FIXTURE_PHYSICAL+FIXTURE_DSDT;
	fadt->firmware_ctrl=fadt->x_firmware_ctrl=FIXTURE_PHYSICAL+FIXTURE_FACS;
	finish_header(&fadt->header);
	header_at(fixture,FIXTURE_DSDT,"DSDT",sizeof(acpi_header)+8);
	memcpy(fixture->bytes+FIXTURE_FACS,"FACS",4);
	uint32_t facs_size=64;
	memcpy(fixture->bytes+FIXTURE_FACS+4,&facs_size,sizeof(facs_size));
	header_at(fixture,FIXTURE_BGRT,"BGRT",sizeof(acpi_bgrt));
	acpi_bgrt*bgrt=(void*)(fixture->bytes+FIXTURE_BGRT);
	bgrt->version=1;
	bgrt->image=FIXTURE_PHYSICAL+FIXTURE_BITMAP;
	finish_header(&bgrt->header);
	memcpy(fixture->bytes+FIXTURE_BITMAP,"BM",2);
	uint32_t bitmap_size=54;
	memcpy(fixture->bytes+FIXTURE_BITMAP+2,&bitmap_size,sizeof(bitmap_size));
	header_at(fixture,FIXTURE_SSDT,"SSDT",sizeof(acpi_header));
}

static int read_fixture(void*context,uint64_t address,void*buffer,size_t size){
	acpi_fixture*fixture=context;
	if(address<FIXTURE_PHYSICAL||address-FIXTURE_PHYSICAL>=FIXTURE_SIZE||size>FIXTURE_SIZE-(address-FIXTURE_PHYSICAL))return EFAULT;
	if(address==FIXTURE_PHYSICAL&&fixture->change_root&&++fixture->root_reads==3){
		acpi_rsdp*rsdp=(void*)fixture->bytes;
		rsdp->xsdt=FIXTURE_PHYSICAL+FIXTURE_DSDT;
		finish_rsdp(rsdp);
	}
	memcpy(buffer,fixture->bytes+(address-FIXTURE_PHYSICAL),size);
	return 0;
}

static int visit_fixture(void*context,acpi_region_kind kind,uint64_t address,size_t size){
	acpi_fixture*fixture=context;
	fixture->visits++;
	if(kind==ACPI_REGION_NVS)fixture->nvs_visits++;
	if(kind==ACPI_REGION_NVS&&(address!=FIXTURE_PHYSICAL+FIXTURE_FACS||size!=64))return EINVAL;
	return 0;
}

static int read_regions(void*context,uint64_t address,void*buffer,size_t size){
	acpi_region*regions=context;
	for(unsigned i=0;i<ACPI_REGION_COUNT;i++){
		if(address<regions[i].physical||address-regions[i].physical>regions[i].size)continue;
		if(size>regions[i].size-(address-regions[i].physical))continue;
		memcpy(buffer,(uint8_t*)regions[i].data+(address-regions[i].physical),size);
		return 0;
	}
	return EFAULT;
}

static void external_record_tests(acpi_fixture*fixture){
	fixture_reset(fixture);
	header_at(fixture,FIXTURE_SSDT,"FPDT",sizeof(acpi_header));
	acpi_graph graph;
	check(!acpi_graph_discover(&graph,FIXTURE_PHYSICAL,read_fixture,fixture),"discover a graph with external performance records");
	check(graph.root_count==2&&graph.nodes[graph.xsdt].length==sizeof(acpi_header)+2*sizeof(uint64_t),
		"remove the dropped table from the relocated XSDT");
}

static void source_tests(acpi_fixture*fixture){
	fixture_reset(fixture);
	check(!acpi_source_walk(FIXTURE_PHYSICAL,read_fixture,visit_fixture,fixture),"walk a complete pointer graph without dynamic allocation");
	check(fixture->visits==8&&fixture->nvs_visits==1,"include DSDT, FACS and the BGRT bitmap with correct memory classes");
	check(acpi_source_walk(UINT64_MAX-8,read_fixture,NULL,fixture)==EOVERFLOW,"reject overflowing root ranges before invoking the reader");
	fixture->bytes[0]='x';
	check(!acpi_snapshot_capture(FIXTURE_PHYSICAL,read_fixture,fixture),"reject a false RSDP signature");
	fixture_reset(fixture);
	fixture->bytes[offsetof(acpi_rsdp,checksum)]++;
	check(!acpi_snapshot_capture(FIXTURE_PHYSICAL,read_fixture,fixture),"reject a bad legacy RSDP checksum");
	fixture_reset(fixture);
	fixture->bytes[offsetof(acpi_rsdp,extended_checksum)]++;
	check(!acpi_snapshot_capture(FIXTURE_PHYSICAL,read_fixture,fixture),"reject a bad extended RSDP checksum");
	fixture_reset(fixture);
	fixture->bytes[FIXTURE_DSDT+sizeof(acpi_header)]++;
	check(!acpi_snapshot_capture(FIXTURE_PHYSICAL,read_fixture,fixture),"reject a checksum failure in a nested DSDT");
	fixture_reset(fixture);
	acpi_header*xsdt=(void*)(fixture->bytes+FIXTURE_XSDT);
	xsdt->length--;
	finish_header(xsdt);
	check(!acpi_snapshot_capture(FIXTURE_PHYSICAL,read_fixture,fixture),"require a whole number of XSDT physical pointers");
	fixture_reset(fixture);
	uint64_t duplicate=FIXTURE_PHYSICAL+FIXTURE_FADT;
	memcpy(fixture->bytes+FIXTURE_XSDT+sizeof(acpi_header)+sizeof(duplicate),&duplicate,sizeof(duplicate));
	finish_header(xsdt);
	check(acpi_source_walk(FIXTURE_PHYSICAL,read_fixture,NULL,fixture)==EEXIST,"reject duplicate physical table entries");
	fixture_reset(fixture);
	acpi_fadt_links*fadt=(void*)(fixture->bytes+FIXTURE_FADT);
	fadt->x_dsdt=FIXTURE_PHYSICAL+FIXTURE_SIZE;
	finish_header(&fadt->header);
	check(acpi_source_walk(FIXTURE_PHYSICAL,read_fixture,NULL,fixture)==EFAULT,"reject inaccessible nested table references");
	fixture_reset(fixture);
	fadt->x_dsdt=FIXTURE_PHYSICAL+FIXTURE_SSDT;
	finish_header(&fadt->header);
	check(!acpi_snapshot_capture(FIXTURE_PHYSICAL,read_fixture,fixture),"require the FADT DSDT reference to identify a DSDT");
	fixture_reset(fixture);
	fixture->bytes[FIXTURE_FACS]='x';
	check(!acpi_snapshot_capture(FIXTURE_PHYSICAL,read_fixture,fixture),"validate the checksum-free FACS signature");
	fixture_reset(fixture);
	fixture->bytes[FIXTURE_BITMAP]='x';
	fixture->visits=0;
	check(!acpi_source_walk(FIXTURE_PHYSICAL,read_fixture,visit_fixture,fixture),"preserve ACPI tables with an invalid BGRT bitmap");
	check(fixture->visits==7,"copy the BGRT table but not an invalid bitmap");
	fixture_reset(fixture);
	acpi_bgrt*bgrt=(void*)(fixture->bytes+FIXTURE_BGRT);
	bgrt->image=FIXTURE_PHYSICAL+FIXTURE_SIZE;
	finish_header(&bgrt->header);
	fixture->visits=0;
	check(!acpi_source_walk(FIXTURE_PHYSICAL,read_fixture,visit_fixture,fixture),"preserve ACPI tables with an unreadable BGRT image");
	check(fixture->visits==7,"copy the BGRT table but not an unreadable image");
	fixture_reset(fixture);
	bgrt=(void*)(fixture->bytes+FIXTURE_BGRT);
	bgrt->image_type=1;
	finish_header(&bgrt->header);
	fixture->visits=0;
	check(!acpi_source_walk(FIXTURE_PHYSICAL,read_fixture,visit_fixture,fixture),"preserve ACPI tables with a vendor-specific BGRT image type");
	check(fixture->visits==7,"copy the BGRT table but not an unsupported image asset");
	fixture_reset(fixture);
	header_at(fixture,FIXTURE_SSDT,"FPDT",sizeof(acpi_header));
	fixture->visits=0;
	check(!acpi_source_walk(FIXTURE_PHYSICAL,read_fixture,visit_fixture,fixture),"preserve ACPI tables while dropping external performance records");
	check(fixture->visits==7,"copy every table except the FPDT performance records");
	external_record_tests(fixture);
	fixture_reset(fixture);
	header_at(fixture,FIXTURE_BGRT,"BGRT",sizeof(acpi_header));
	fixture->visits=0;
	check(!acpi_source_walk(FIXTURE_PHYSICAL,read_fixture,visit_fixture,fixture),"preserve a truncated BGRT table");
	check(fixture->visits==7,"copy a truncated BGRT table without an image");
	fixture_reset(fixture);
	header_at(fixture,FIXTURE_SSDT,"BERT",sizeof(acpi_header));
	check(acpi_source_walk(FIXTURE_PHYSICAL,read_fixture,NULL,fixture)==ENOTSUP,"reject error records that cannot be retained with their external data");
	fixture_reset(fixture);
	fixture->change_root=true;
	check(!acpi_snapshot_capture(FIXTURE_PHYSICAL,read_fixture,fixture),"revalidate captured bytes when firmware changes between reads");
}

static void copy_tests(acpi_fixture*fixture){
	fixture_reset(fixture);
	acpi_snapshot*snapshot=acpi_snapshot_capture(FIXTURE_PHYSICAL,read_fixture,fixture);
	check(snapshot!=NULL,"capture an immutable ACPI source snapshot");
	if(!snapshot)return;
	acpi_region regions[ACPI_REGION_COUNT]={0};
	for(unsigned i=0;i<ACPI_REGION_COUNT;i++){
		regions[i].size=acpi_snapshot_size(snapshot,i);
		regions[i].data=malloc(regions[i].size);
		regions[i].physical=i==ACPI_REGION_NVS?UINT64_C(0x300000000):UINT64_C(0x200000000);
	}
	check(regions[ACPI_REGION_RECLAIM].data&&regions[ACPI_REGION_NVS].data,"allocate disjoint reclaim and NVS output storage");
	if(!regions[ACPI_REGION_RECLAIM].data||!regions[ACPI_REGION_NVS].data)goto done;
	memset(fixture->bytes,0,sizeof(fixture->bytes));
	check(!acpi_snapshot_materialize(snapshot,regions),"materialize a snapshot after every original byte was destroyed");
	check(!acpi_source_walk(regions[ACPI_REGION_RECLAIM].physical,read_regions,NULL,regions),"validate all relocated pointers and table checksums above four GiB");
	acpi_rsdp*rsdp=regions[ACPI_REGION_RECLAIM].data;
	check(!rsdp->rsdt&&!acpi_checksum(rsdp,20)&&!acpi_checksum(rsdp,rsdp->length),"omit the obsolete RSDT and repair both RSDP checksums");
	uint8_t*xsdt=(uint8_t*)regions[ACPI_REGION_RECLAIM].data+(rsdp->xsdt-regions[ACPI_REGION_RECLAIM].physical);
	uint64_t fadt_address,bgrt_address;
	memcpy(&fadt_address,xsdt+sizeof(acpi_header),sizeof(fadt_address));
	memcpy(&bgrt_address,xsdt+sizeof(acpi_header)+sizeof(fadt_address),sizeof(bgrt_address));
	acpi_fadt_links*fadt=(void*)((uint8_t*)regions[ACPI_REGION_RECLAIM].data+(fadt_address-regions[ACPI_REGION_RECLAIM].physical));
	check(!fadt->dsdt&&!fadt->firmware_ctrl,"never truncate legacy FADT addresses above four GiB");
	check(fadt->x_firmware_ctrl==regions[ACPI_REGION_NVS].physical,"FACS references point exclusively into the new NVS region");
	acpi_bgrt*bgrt=(void*)((uint8_t*)regions[ACPI_REGION_RECLAIM].data+(bgrt_address-regions[ACPI_REGION_RECLAIM].physical));
	char bitmap[2];
	check(!read_regions(regions,bgrt->image,bitmap,sizeof(bitmap))&&!memcmp(bitmap,"BM",2),"BGRT points to its copied bitmap instead of old BootServices pages");
	uint32_t before=crc32(regions[ACPI_REGION_RECLAIM].data,regions[ACPI_REGION_RECLAIM].size);
	regions[ACPI_REGION_NVS].physical=regions[ACPI_REGION_RECLAIM].physical;
	check(acpi_snapshot_materialize(snapshot,regions)==EINVAL,"reject overlapping physical reclaim and NVS destinations");
	check(crc32(regions[ACPI_REGION_RECLAIM].data,regions[ACPI_REGION_RECLAIM].size)==before,"failed relocation leaves all output bytes unchanged");
	regions[ACPI_REGION_NVS].physical=UINT64_C(0x300000000);
	regions[ACPI_REGION_NVS].size--;
	check(acpi_snapshot_materialize(snapshot,regions)==ENOSPC,"bound the independent NVS destination size");
	regions[ACPI_REGION_NVS].size++;
	regions[ACPI_REGION_NVS].physical=UINT64_MAX;
	check(acpi_snapshot_materialize(snapshot,regions)==EOVERFLOW,"reject overflowing physical NVS destinations");
	regions[ACPI_REGION_NVS].physical=UINT64_C(0x300000001);
	check(acpi_snapshot_materialize(snapshot,regions)==EINVAL,"require the FACS physical alignment");
	regions[ACPI_REGION_NVS].physical=UINT64_C(0x300000000);
	void*saved=regions[ACPI_REGION_NVS].data;
	regions[ACPI_REGION_NVS].data=regions[ACPI_REGION_RECLAIM].data;
	check(acpi_snapshot_materialize(snapshot,regions)==EINVAL,"reject aliased virtual output storage even with disjoint physical addresses");
	regions[ACPI_REGION_NVS].data=saved;
	acpi_snapshot_ref(snapshot);
	acpi_snapshot_unref(snapshot);
	regions[ACPI_REGION_NVS].physical=UINT64_C(0x300000000);
	check(!acpi_snapshot_materialize(snapshot,regions),"a retained snapshot remains valid after another consumer releases it");
done:
	for(unsigned i=0;i<ACPI_REGION_COUNT;i++)free(regions[i].data);
	acpi_snapshot_unref(snapshot);
}

static void legacy_tests(acpi_fixture*fixture){
	fixture_reset(fixture);
	acpi_fadt_links*fadt=(void*)(fixture->bytes+FIXTURE_FADT);
	fadt->header.length=offsetof(acpi_fadt_links,x_firmware_ctrl);
	finish_header(&fadt->header);
	acpi_snapshot*snapshot=acpi_snapshot_capture(FIXTURE_PHYSICAL,read_fixture,fixture);
	check(snapshot!=NULL,"capture an FADT using its legacy 32-bit nested addresses");
	if(!snapshot)return;
	acpi_region regions[ACPI_REGION_COUNT]={0};
	for(unsigned i=0;i<ACPI_REGION_COUNT;i++){
		regions[i].size=acpi_snapshot_size(snapshot,i);
		regions[i].data=malloc(regions[i].size);
		regions[i].physical=i==ACPI_REGION_NVS?UINT64_C(0x60000000):UINT64_C(0x50000000);
	}
	if(regions[ACPI_REGION_RECLAIM].data&&regions[ACPI_REGION_NVS].data){
		check(!acpi_snapshot_materialize(snapshot,regions),"relocate legacy FADT references without requiring extended fields");
		check(!acpi_source_walk(regions[ACPI_REGION_RECLAIM].physical,read_regions,NULL,regions),"validate a complete relocated legacy FADT graph");
		regions[ACPI_REGION_RECLAIM].physical=UINT64_C(0x200000000);
		check(acpi_snapshot_materialize(snapshot,regions)==EOVERFLOW,"refuse a legacy-only DSDT that cannot fit its address field");
	}else check(false,"allocate legacy ACPI relocation storage");
	for(unsigned i=0;i<ACPI_REGION_COUNT;i++)free(regions[i].data);
	acpi_snapshot_unref(snapshot);
	fixture_reset(fixture);
	fadt->firmware_ctrl=fadt->x_firmware_ctrl=0;
	finish_header(&fadt->header);
	snapshot=acpi_snapshot_capture(FIXTURE_PHYSICAL,read_fixture,fixture);
	check(snapshot&&!acpi_snapshot_size(snapshot,ACPI_REGION_NVS),"do not invent a FACS or NVS allocation for hardware-reduced firmware");
	acpi_snapshot_unref(snapshot);
}

static int acpi_selftest(void){
	passed=failed=0;
	acpi_fixture*fixture=malloc(sizeof(*fixture));
	check(fixture!=NULL,"allocate ACPI test source storage");
	if(fixture){
		source_tests(fixture);
		copy_tests(fixture);
		legacy_tests(fixture);
		free(fixture);
	}
	check(acpi_snapshot_publish(NULL)==EINVAL,"reject empty snapshot publication");
	acpi_snapshot*source=acpi_snapshot_get();
	if(source){
		check(acpi_snapshot_publish(source)==EEXIST,"preserve an already published complete immutable ACPI generation");
		acpi_snapshot_unref(source);
	}
	log_info("ACPI snapshot self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(acpi,"acpi","ACPI source and relocation self test",acpi_selftest,SELFTEST_DEFAULT);
