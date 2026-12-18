/* SPDX-License-Identifier: BSD-3-Clause-Clear */
#define TAG "ath12k-bdf-test"
#include<defines.h>
#include<errno.h>
#include<stdlib.h>
#include<string.h>
#include<endian.h>
#include<libfdt.h>
#include<kernel/core/log.h>
#include<kernel/fs/filesystem.h>
#include<kernel/tests/selftest.h>
#include"../../drivers/net/wireless/ath/ath12k/qmi.h"

/*
 * Board data selection against real files: the Linux board name, the variant
 * from DT, the Linux fallback chain down to board.bin, and the CNSS layout,
 * which keeps its QMI board ID names unless the board declares a variant.
 */
#define LINUX_DIR "/ath12k-bdf-linux"
#define BARE_DIR "/ath12k-bdf-bare"
#define CNSS_DIR "/ath12k-bdf-cnss"
#define NAME "bus=pci,vendor=17cb,device=1107,subsystem-vendor=17cb,subsystem-device=3378,qmi-chip-id=2,qmi-board-id=54"

static unsigned checks;
#define CHECK(_expr) do{checks++;if(!(_expr)){log_error("line %u: %s",__LINE__,#_expr);r=EIO;goto out;}}while(0)

/* Each image is an ELF header and one byte naming it. */
enum image{IMG_NAME=1,IMG_VARIANT,IMG_DECOY,IMG_DEFAULT,IMG_REGDB_NAME,IMG_REGDB_BUS,IMG_REGDB_FILE,
	IMG_BDWLAN_36,IMG_BDWLAN_ELF,IMG_CNSS_REGDB,IMG_V1_FILE};

static size_t ie(uint8_t*p,uint32_t id,const void*body,size_t len){
	uint32_t header[2]={htole32(id),htole32(len)};
	memcpy(p,header,8);
	memcpy(p+8,body,len);
	memset(p+8+len,0,(-len)&3);
	return 8+((len+3)&~(size_t)3);
}

static size_t entry(uint8_t*p,uint32_t type,const char*name,enum image image){
	uint8_t body[256],data[5]={0x7f,'E','L','F',image};
	size_t len=ie(body,0,name,strlen(name));
	len+=ie(body+len,1,data,sizeof(data));
	return ie(p,type,body,len);
}

static int write_file(const char*name,const void*data,size_t size){
	file*f=NULL;
	size_t done;
	int r=file_open(NULL,&f,name,FILE_CREATE|FILE_RW);
	if(r)return r;
	r=file_truncate(f,0);
	if(!r)r=file_write(f,data,size,&done);
	if(!r&&done!=size)r=EIO;
	file_unref(f);
	return r;
}

static int write_image(const char*name,enum image image){
	uint8_t data[5]={0x7f,'E','L','F',image};
	return write_file(name,data,sizeof(data));
}

/* name is absolute; the directory is made below the root. */
static int make_dir(const char*name){
	file*dir=NULL;
	int r=file_mkdir(filesystem_get_root(),&dir,name+1,0700);
	if(dir)file_unref(dir);
	return r==EEXIST?0:r;
}

static int fixtures(void){
	uint8_t*data=zalloc(4096);
	size_t size=20;
	int r=ENOMEM;
	if(!data)return r;
	memcpy(data,"QCA-ATH12K-BOARD",17);
	/* Other boards' entries before ours: only the exact name may match. */
	size+=entry(data+size,0,NAME ",variant=other",IMG_DECOY);
	size+=entry(data+size,0,"bus=pci,qmi-chip-id=2,qmi-board-id=54",IMG_DECOY);
	size+=entry(data+size,0,NAME ",variant=v1",IMG_VARIANT);
	size+=entry(data+size,0,NAME,IMG_NAME);
	size+=entry(data+size,1,NAME,IMG_REGDB_NAME);
	size+=entry(data+size,1,"bus=pci",IMG_REGDB_BUS);
	if((r=make_dir(LINUX_DIR))||(r=make_dir(BARE_DIR))||(r=make_dir(CNSS_DIR)))goto out;
	if((r=write_file(LINUX_DIR "/board-2.bin",data,size))||
		(r=write_image(LINUX_DIR "/board.bin",IMG_DEFAULT))||
		(r=write_image(LINUX_DIR "/regdb.bin",IMG_REGDB_FILE)))goto out;
	/* No board-2.bin here: only Linux's API 1 files. */
	if((r=write_image(BARE_DIR "/board.bin",IMG_DEFAULT))||
		(r=write_image(BARE_DIR "/regdb.bin",IMG_REGDB_FILE)))goto out;
	if((r=write_image(CNSS_DIR "/bdwlan.e36",IMG_BDWLAN_36))||
		(r=write_image(CNSS_DIR "/bdwlan.elf",IMG_BDWLAN_ELF))||
		(r=write_image(CNSS_DIR "/regdb.bin",IMG_CNSS_REGDB))||
		(r=write_image(CNSS_DIR "/v1.elf",IMG_V1_FILE)))goto out;
out:
	free(data);
	return r;
}

struct pick{
	struct ath12k_hw_params hw;
	struct ath12k_fw files;
	struct ath12k_qmi q;
	device dev;
};

static void setup(struct pick*p,const char*fw_dir,bool cnss,uint32_t board,const char*variant){
	memset(p,0,sizeof(*p));
	strcpy(p->dev.id,"ath12k-bdf-test");
	p->hw=*ath12k_hw_params_find(0x17cb,0x1107,2);
	p->hw.fw_dir=fw_dir,p->hw.cnss_dir=CNSS_DIR;
	p->files=(struct ath12k_fw){.dev=&p->dev,.hw=&p->hw,.cnss_dir=CNSS_DIR,.major=2,
		.layout=cnss?ATH12K_FW_CNSS:ATH12K_FW_LINUX};
	p->q=(struct ath12k_qmi){.dev=&p->dev,.hw=&p->hw,.firmware=&p->files,
		.identity={.vendor=0x17cb,.device=0x1107,.subvendor=0x17cb,.subdevice=0x3378,.chip=2,.board=board}};
	strlcpy(p->q.identity.variant,variant,sizeof(p->q.identity.variant));
}

/* The image the selection returned, or 0 on failure. */
static unsigned pick(struct pick*p,bool regdb,char*source,size_t capacity){
	struct ath12k_board_data bd;
	unsigned image=0;
	int r=ath12k_qmi_fetch_board(&p->q,&bd,regdb);
	if(!r&&bd.size==5&&!memcmp(bd.data,"\177ELF",4))image=bd.data[4];
	strlcpy(source,r?"":bd.source,capacity);
	release_firmware(bd.fw);
	return image;
}

static int board_name(void){
	struct ath12k_board_id id={.vendor=0x17cb,.device=0x1107,.subvendor=0x17cb,.subdevice=0x3378,
		.chip=2,.board=54,.variant="v1"};
	char name[ATH12K_BOARD_NAME_SIZE];
	int r=0;
	/* (i) Linux core.c __ath12k_core_create_board_name, BUS_AND_BOARD mode. */
	CHECK(!ath12k_board_name(&id,name,sizeof(name),false)&&!strcmp(name,NAME));
	CHECK(!ath12k_board_name(&id,name,sizeof(name),true)&&!strcmp(name,NAME ",variant=v1"));
	id.variant[0]=0;
	CHECK(!ath12k_board_name(&id,name,sizeof(name),true)&&!strcmp(name,NAME));
out:
	return r;
}

static int dt_variant(void){
	uint64_t tree[64];
	struct ath12k_board_id id;
	pci_dev pdev={.vendor=0x17cb,.device=0x1107,.subsystem_vendor=0x17cb,.subsystem_device=0x3378,
		.function_of_fdt=tree,.function_of_node=0,.function_of_state=PCI_FUNCTION_OF_AVAILABLE};
	int r=0;
	/* (ii) The binding's name wins over the deprecated one, as ath11k_core_check_dt reads them. */
	CHECK(!fdt_create_empty_tree(tree,sizeof(tree)));
	CHECK(!fdt_setprop_string(tree,0,"qcom,ath12k-calibration-variant","old"));
	CHECK(!ath12k_board_identity(&pdev,&id)&&!strcmp(id.variant,"old"));
	CHECK(!fdt_setprop_string(tree,0,"qcom,calibration-variant","v1"));
	CHECK(!ath12k_board_identity(&pdev,&id)&&!strcmp(id.variant,"v1")&&
		id.vendor==0x17cb&&id.device==0x1107&&id.subvendor==0x17cb&&id.subdevice==0x3378);
	CHECK(!fdt_setprop_string(tree,0,"qcom,calibration-variant",""));
	CHECK(!ath12k_board_identity(&pdev,&id)&&!id.variant[0]);
out:
	return r;
}

static int selection(void){
	struct pick*p=malloc(sizeof(*p));
	char source[256];
	int r=0;
	if(!p)return ENOMEM;
	/* (i) board-2.bin: the exact board name, not a neighbour's entry. */
	setup(p,LINUX_DIR,false,54,"");
	CHECK(pick(p,false,source,sizeof(source))==IMG_NAME&&!strcmp(source,"board-2.bin " NAME));
	CHECK(pick(p,true,source,sizeof(source))==IMG_REGDB_NAME);
	/* (ii) With the variant, its own entry. */
	setup(p,LINUX_DIR,false,54,"v1");
	CHECK(pick(p,false,source,sizeof(source))==IMG_VARIANT&&!strcmp(source,"board-2.bin " NAME ",variant=v1"));
	/* (iii) No entry for the variant: the name without it (fallback board name). */
	setup(p,LINUX_DIR,false,54,"v2");
	CHECK(pick(p,false,source,sizeof(source))==IMG_NAME);
	/* regdb: the full name, then "bus=pci". */
	CHECK(pick(p,true,source,sizeof(source))==IMG_REGDB_BUS&&!strcmp(source,"board-2.bin bus=pci"));
	/* (iii) Another board ID: nothing in board-2.bin, so board.bin and regdb.bin. */
	setup(p,LINUX_DIR,false,7,"");
	CHECK(pick(p,false,source,sizeof(source))==IMG_DEFAULT&&!strcmp(source,"board.bin"));
	CHECK(pick(p,true,source,sizeof(source))==IMG_REGDB_BUS);
	setup(p,BARE_DIR,false,54,"v1");
	CHECK(pick(p,false,source,sizeof(source))==IMG_DEFAULT&&!strcmp(source,"board.bin"));
	CHECK(pick(p,true,source,sizeof(source))==IMG_REGDB_FILE&&!strcmp(source,"regdb.bin"));
	/* (iv) CNSS layout: the QMI board ID names, even with a matching board-2.bin. */
	setup(p,LINUX_DIR,true,54,"");
	CHECK(pick(p,false,source,sizeof(source))==IMG_BDWLAN_36&&!strcmp(source,"bdwlan.e36"));
	CHECK(pick(p,true,source,sizeof(source))==IMG_CNSS_REGDB&&!strcmp(source,"regdb.bin"));
	setup(p,LINUX_DIR,true,0xff,"");
	CHECK(pick(p,false,source,sizeof(source))==IMG_BDWLAN_ELF&&!strcmp(source,"bdwlan.elf"));
	/* (ii)+(iv) A CNSS board that names a variant gets its board-2.bin entry... */
	setup(p,LINUX_DIR,true,54,"v1");
	CHECK(pick(p,false,source,sizeof(source))==IMG_VARIANT&&!strcmp(source,"board-2.bin " NAME ",variant=v1"));
	CHECK(pick(p,true,source,sizeof(source))==IMG_CNSS_REGDB);
	/* ...and the QMI board ID name when there is none: never another board's
	 * entry, and no file named after the variant (v1.elf is ignored). */
	setup(p,LINUX_DIR,true,54,"v2");
	CHECK(pick(p,false,source,sizeof(source))==IMG_BDWLAN_36);
	setup(p,BARE_DIR,true,54,"v1");
	CHECK(pick(p,false,source,sizeof(source))==IMG_BDWLAN_36&&!strcmp(source,"bdwlan.e36"));
	CHECK(pick(p,true,source,sizeof(source))==IMG_CNSS_REGDB);
out:
	free(p);
	return r;
}

static int ath12k_bdf_selftest(void){
	int r;
	if((r=fixtures()))return r;
	if((r=board_name())||(r=dt_variant())||(r=selection()))return r;
	log_info("ath12k board data selection self-test: %u checks passed",checks);
	return 0;
}

REGISTER_DRIVER_SELFTEST(ath12k_bdf,"ath12k-bdf","ath12k board data selection",
	ath12k_bdf_selftest,SELFTEST_DEFAULT);
