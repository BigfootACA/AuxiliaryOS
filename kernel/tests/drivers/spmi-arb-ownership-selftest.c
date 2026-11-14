// SPDX-License-Identifier: LGPL-3.0-or-later
#define TAG "spmi-arb-test"
#include"../../drivers/soc/spmi/qcom-spmi-pmic-arb/qcom-spmi-pmic-arb.h"
#include<kernel/core/of.h>
#include<kernel/tests/selftest.h>

typedef struct arb_fixture{
	device dev;
	pmic_arb arb;
	pmic_arb_bus bus;
	uint32_t core[0x3000/4];
	uint32_t cnfg[0x800/4];
	uint32_t apid_map[8];
	uint32_t apid_owner[8];
	uint32_t rd[0x300/4];
	uint32_t wr[0x20000/4];
	irq_domain domain;
	irq_data data;
}arb_fixture;

static arb_fixture fixture;
static uint64_t arb_tree_storage[4096/sizeof(uint64_t)];

static size_t arb_map_offset(enum pmic_arb_revision revision,uint16_t apid){
	if(revision==PMIC_ARB_V5)return 0x900U+4U*apid;
	if(revision==PMIC_ARB_V7)return 0x2000U+4U*apid;
	return 4U*apid;
}

static size_t arb_write_offset(enum pmic_arb_revision revision,uint16_t apid){
	if(revision==PMIC_ARB_V5)return 0x10000U*apid;
	if(revision==PMIC_ARB_V7)return 0x1000U*apid;
	return 0x200U*apid;
}

static size_t arb_read_offset(enum pmic_arb_revision revision,uint16_t apid){
	if(revision==PMIC_ARB_V5)return 0x80U*apid;
	if(revision==PMIC_ARB_V7)return 0x20U*apid;
	return 0x20U*apid;
}

static size_t arb_enable_offset(enum pmic_arb_revision revision,uint16_t apid){
	if(revision==PMIC_ARB_V5)return 0x100U+0x10000U*apid;
	if(revision==PMIC_ARB_V7)return 0x100U+0x1000U*apid;
	return 0x100U+0x200U*apid;
}

static bool arb_all_bytes(const void*buffer,size_t length,uint8_t value){
	const uint8_t*bytes=buffer;
	for(size_t i=0;i<length;i++)if(bytes[i]!=value)return false;
	return true;
}

static int arb_fixture_init(enum pmic_arb_revision revision){
	arb_fixture*f=&fixture;
	uint32_t irq_owner=pmic_arb_is_v8(revision)?PMIC_ARB_IRQ_OWNER_V8:PMIC_ARB_IRQ_OWNER_V5;
	memzero(f,sizeof(*f));
	snprintf(f->dev.id,sizeof(f->dev.id),"spmi-arb-test");
	f->arb=(pmic_arb){
		.dev=&f->dev,
		.core=(uint8_t*)f->core,
		.core_size=sizeof(f->core),
		.rd_base=(uint8_t*)f->rd,
		.rd_size=sizeof(f->rd),
		.wr_base=(uint8_t*)f->wr,
		.wr_size=sizeof(f->wr),
		.apid_map=(uint8_t*)f->apid_map,
		.apid_map_size=sizeof(f->apid_map),
		.revision=revision,
		.channel=0,
		.ee=0,
		.max_periphs=revision==PMIC_ARB_V5?PMIC_ARB_MAX_PERIPHS_V5:
			(revision==PMIC_ARB_V7?PMIC_ARB_MAX_PERIPHS_V7:PMIC_ARB_MAX_PERIPHS_V8),
	};
	f->bus=(pmic_arb_bus){
		.arb=&f->arb,
		.intr=(uint8_t*)f->cnfg,
		.cnfg=(uint8_t*)f->cnfg,
		.intr_size=sizeof(f->cnfg),
		.cnfg_size=sizeof(f->cnfg),
		.apid_owner=(uint8_t*)f->apid_owner,
		.apid_owner_size=sizeof(f->apid_owner),
		.base_apid=0,
		.apid_count=4,
	};
	spinlock_init(&f->bus.hw_lock);
	f->bus.controller.dev=&f->dev;
	f->bus.controller.private=&f->bus;
	f->bus.controller.ops=&pmic_arb_controller_ops;
	f->domain.host_data=&f->bus;
	f->core[PMIC_ARB_FEATURES/4]=4;
	for(uint16_t apid=0;apid<3;apid++){
		uint16_t ppid=apid==2?0x17:apid;
		uint32_t owner=apid==1?1:0;
		uint8_t*map=(uint8_t*)(pmic_arb_is_v8(revision)?f->apid_map:f->core);
		uint16_t shift=pmic_arb_is_v8(revision)?0:8;
		arb_write(map,arb_map_offset(revision,apid),(uint32_t)ppid<<shift|irq_owner);
		if(pmic_arb_is_v8(revision))
			arb_write((uint8_t*)f->apid_owner,4U*apid,owner);
		else if(revision==PMIC_ARB_V7)
			arb_write((uint8_t*)f->cnfg,4U*apid,owner);
		else arb_write((uint8_t*)f->cnfg,0x700U+4U*apid,owner);
	}
	return pmic_arb_init_mapping(&f->bus);
}

static int arb_ownership_test(void){
	static const enum pmic_arb_revision revisions[]={PMIC_ARB_V5,PMIC_ARB_V7,PMIC_ARB_V8,PMIC_ARB_V8P5};
	unsigned int passed=0,failed=0;
	int r;
	#define check(c) do{if(c)passed++;else{failed++;log_error("FAIL: %s",#c);}}while(0)
	for(unsigned i=0;i<ARRAY_SIZE(revisions);i++){
		enum pmic_arb_revision revision=revisions[i];
		arb_fixture*f=&fixture;
		size_t write_owned,write_denied,read_denied,enable;
		uint8_t value=0x3c,read=0;
		fdt tree=NULL;
		device nested_dev={0},owned_dev={0},foreign_dev={0},composite_dev={0};
		spmi_device spmi={0};
		int controller,nested,parent,peripheral,composite,leaf;
		if((r=arb_fixture_init(revision))!=0){
			log_error("revision v%u fixture: %s",(unsigned)revision,strerror(r));
			failed++;
			continue;
		}
		write_owned=arb_write_offset(revision,0);
		write_denied=arb_write_offset(revision,1);
		read_denied=arb_read_offset(revision,1);
		enable=arb_enable_offset(revision,1);
		check(f->bus.apids[0].write_ee==0&&f->bus.apids[1].write_ee==1);
		check(f->bus.apids[0].irq_ee==0&&f->bus.apids[1].irq_ee==1);
		check(pmic_arb_controller_ops.address_owned(
			&f->bus.controller,0,0x40));
		check(!pmic_arb_controller_ops.address_owned(
			&f->bus.controller,0,0x140));
		f->bus.apids[0].irq_ee=1;
		check(pmic_arb_controller_ops.address_owned(
			&f->bus.controller,0,0x40));
		f->bus.apids[0].write_ee=0x10;
		check(pmic_arb_controller_ops.address_owned(
			&f->bus.controller,0,0x40));
		f->bus.apids[0].write_ee=0;

		memzero(arb_tree_storage,sizeof(arb_tree_storage));
		tree=arb_tree_storage;
		if(fdt_create_empty_tree(tree,sizeof(arb_tree_storage))||
		   (controller=fdt_add_subnode(tree,0,"spmi@0"))<0||
		   (parent=fdt_add_subnode(tree,controller,"pmic@0"))<0||
		   fdt_setprop_u32(tree,parent,"reg",0)||
		   fdt_setprop_u32(tree,parent,"#address-cells",1)||
		   fdt_setprop_u32(tree,parent,"#size-cells",0)||
		   (composite=fdt_add_subnode(tree,parent,"sized"))<0||
		   fdt_setprop_u32(tree,composite,"#address-cells",1)||
		   fdt_setprop_u32(tree,composite,"#size-cells",1)||
		   fdt_add_subnode(tree,composite,"peripheral")<0||
		   (composite=fdt_add_subnode(tree,parent,"multi-address"))<0||
		   fdt_setprop_u32(tree,composite,"#address-cells",2)||
		   fdt_setprop_u32(tree,composite,"#size-cells",0)||
		   fdt_add_subnode(tree,composite,"peripheral")<0||
		   (composite=fdt_add_subnode(tree,parent,"composite"))<0||
		   (leaf=fdt_add_subnode(tree,composite,"unresolved"))<0||
		   (leaf=fdt_add_subnode(tree,composite,"unmapped@240"))<0||
		   fdt_setprop_u32(tree,leaf,"reg",0x240)||
		   (leaf=fdt_add_subnode(tree,composite,"foreign@140"))<0||
		   fdt_setprop_u32(tree,leaf,"reg",0x140)||
		   fdt_add_subnode(tree,leaf,"nested")<0||
		   (leaf=fdt_add_subnode(tree,composite,"owned@40"))<0||
		   fdt_setprop_u32(tree,leaf,"reg",0x40)||
		   fdt_add_subnode(tree,leaf,"nested")<0||
		   (peripheral=fdt_add_subnode(tree,parent,"peripheral"))<0||
		   fdt_setprop_u32(tree,peripheral,"reg",0x40)||
		   (nested=fdt_add_subnode(tree,peripheral,"nested"))<0){
			check(false);
			free(f->bus.ppid_to_apid);
			free(f->bus.apids);
			continue;
		}
		f->bus.controller.node=(of_node){.fdt=&tree,.node=controller};
		check(spmi_controller_register(&f->bus.controller)==0);
		owned_dev.of=(of_node){.fdt=&tree,.node=peripheral};
		nested_dev.of=(of_node){.fdt=&tree,.node=nested};
		foreign_dev.of=(of_node){.fdt=&tree,.node=peripheral};
		spinlock_init(&owned_dev.lock);
		spinlock_init(&foreign_dev.lock);
		r=spmi_device_init(&owned_dev,&spmi);
		if(r)log_error("owned peripheral init: %s",strerror(r));
		check(r==0&&spmi.sid==0);
		r=spmi_device_init(&nested_dev,&spmi);
		if(r)log_error("nested peripheral init: %s",strerror(r));
		check(r==0&&spmi.sid==0);
		check(fdt_setprop_u32(tree,peripheral,"reg",0x140)==0);
		check(spmi_device_init(&foreign_dev,&spmi)==ENODEV);
		/* Foreign write ownership does not imply an inaccessible observer. */
		memset(f->wr,0x5a,sizeof(f->wr));
		arb_write((uint8_t*)f->rd,read_denied+PMIC_ARB_STATUS,PMIC_ARB_STATUS_DONE);
		arb_write((uint8_t*)f->rd,read_denied+PMIC_ARB_RDATA0,0x91);
		check(!spmi_device_observe(&foreign_dev,&spmi));
		check(!spmi_read(&spmi,0x140,&read,1)&&read==0x91);
		arb_write((uint8_t*)f->rd,read_denied+PMIC_ARB_CMD,0x1357);
		check(spmi_command(&spmi,SPMI_CMD_RESET)==EACCES);
		check(spmi_write(&spmi,0x140,&value,1)==EACCES);
		check(spmi_update_bits(&spmi,0x140,0xff,0)==EACCES);
		check(spmi_bulk_update_bits(&spmi,0x140,&value,&value,1)==EACCES);
		check(spmi_read(&spmi,0x40,&read,1)==EACCES);
		uint8_t crossing[2]={0};
		check(spmi_read(&spmi,0x1ff,crossing,2)==EACCES);
		check(arb_read((uint8_t*)f->rd,read_denied+PMIC_ARB_CMD)==0x1357);
		check(arb_all_bytes(f->wr,sizeof(f->wr),0x5a));
		memzero(f->wr,sizeof(f->wr));
		f->arb.revision=PMIC_ARB_V1;
		check(spmi_device_observe(&foreign_dev,&spmi)==ENODEV);
		f->arb.revision=revision;
		f->arb.rd_size=read_denied+PMIC_ARB_RDATA1+3;
		check(spmi_device_observe(&foreign_dev,&spmi)==ENODEV);
		f->arb.rd_size=sizeof(f->rd);
		spmi_controller_ops no_observer=pmic_arb_controller_ops;
		no_observer.address_observable=NULL;
		f->bus.controller.ops=&no_observer;
		check(spmi_device_observe(&foreign_dev,&spmi)==ENODEV);
		f->bus.controller.ops=&pmic_arb_controller_ops;
		check(spmi_device_init(&nested_dev,&spmi)==ENODEV);
		check(fdt_delprop(tree,peripheral,"reg")==0);
		check(spmi_device_init(&owned_dev,&spmi)==ENODEV);
		nested_dev.of.node=of_path_offset(tree,"/spmi@0/pmic@0/peripheral/nested");
		check(spmi_device_init(&nested_dev,&spmi)==ENODEV);
		check(fdt_setprop(tree,peripheral,"reg",NULL,0)==0);
		check(spmi_device_init(&owned_dev,&spmi)==EINVAL);
		fdt32_t cells[]={cpu_to_fdt32(0x40),cpu_to_fdt32(0x100)};

		check(fdt_setprop(tree,peripheral,"reg",cells,sizeof(cells))==0);
		check(spmi_device_init(&owned_dev,&spmi)==0);
		check(fdt_setprop(tree,peripheral,"reg",cells,3)==0);
		check(spmi_device_init(&owned_dev,&spmi)==EINVAL);
		check(fdt_setprop_u32(tree,peripheral,"reg",0x10000)==0);
		check(spmi_device_init(&owned_dev,&spmi)==EINVAL);
		composite_dev.of=(of_node){.fdt=&tree,
			.node=of_path_offset(tree,"/spmi@0/pmic@0/composite")};
		check(spmi_device_init(&composite_dev,&spmi)==ENODEV);
		check(spmi_device_init_at(&composite_dev,&spmi,0x140)==ENODEV);
		check(spmi_device_init_at(&composite_dev,&spmi,0x240)==ENODEV);
		check(!spmi_device_init_at(&composite_dev,&spmi,0x40)&&spmi.sid==0);
		size_t read_owned=arb_read_offset(revision,0);

		*(uint32_t*)((uint8_t*)f->rd+read_owned+PMIC_ARB_STATUS)=PMIC_ARB_STATUS_DONE;
		*(uint32_t*)((uint8_t*)f->rd+read_owned+PMIC_ARB_RDATA0)=0xa5;
		check(!spmi_read(&spmi,0x40,&read,1)&&read==0xa5);
		nested_dev.of.node=of_path_offset(tree,"/spmi@0/pmic@0/composite/foreign@140");
		check(spmi_device_init(&nested_dev,&spmi)==ENODEV);
		nested_dev.of.node=of_path_offset(tree,
			"/spmi@0/pmic@0/composite/foreign@140/nested");
		check(spmi_device_init(&nested_dev,&spmi)==ENODEV);
		nested_dev.of.node=of_path_offset(tree,"/spmi@0/pmic@0/composite/unmapped@240");
		check(spmi_device_observe(&nested_dev,&spmi)==ENODEV);
		check(spmi_device_init(&nested_dev,&spmi)==ENODEV);
		nested_dev.of.node=of_path_offset(tree,"/spmi@0/pmic@0/composite/unresolved");
		check(spmi_device_init(&nested_dev,&spmi)==ENODEV);
		nested_dev.of.node=of_path_offset(tree,"/spmi@0/pmic@0/composite/owned@40/nested");
		check(!spmi_device_init(&nested_dev,&spmi)&&spmi.sid==0);
		leaf=of_path_offset(tree,"/spmi@0/pmic@0/multi-address/peripheral");
		fdt32_t vendor_cells[]={cpu_to_fdt32(0x1700),cpu_to_fdt32(0x100)};

		check(fdt_setprop(tree,leaf,"reg",vendor_cells,sizeof(vendor_cells))==0);
		nested_dev.of.node=leaf;
		check(!spmi_device_init(&nested_dev,&spmi)&&spmi.sid==0);
		leaf=of_path_offset(tree,"/spmi@0/pmic@0/sized/peripheral");
		check(fdt_setprop(tree,leaf,"reg",cells,sizeof(cells))==0);
		nested_dev.of.node=leaf;
		check(!spmi_device_init(&nested_dev,&spmi)&&spmi.sid==0);
		check(fdt_setprop_u32(tree,leaf,"reg",0x40)==0);
		check(!spmi_device_init(&nested_dev,&spmi)&&spmi.sid==0);
		fdt32_t tuples[]={cpu_to_fdt32(0x40),cpu_to_fdt32(0x100),
			cpu_to_fdt32(0x140),cpu_to_fdt32(0x100)};
		check(fdt_setprop(tree,leaf,"reg",tuples,sizeof(tuples))==0);
		check(!spmi_device_init(&nested_dev,&spmi)&&spmi.sid==0);
		check(spmi_controller_unregister(&f->bus.controller)==0);

		memset(f->wr,0x5a,sizeof(f->wr));
		check(pmic_arb_controller_write(
			&f->bus.controller,SPMI_CMD_EXT_WRITEL,0,0x101,&value,1
		)==EPERM);
		check(f->bus.apids[1].warned);
		check(arb_all_bytes(f->wr,sizeof(f->wr),0x5a));

		memset(f->wr,0x5a,sizeof(f->wr));
		f->data=(irq_data){
			.chip_data=&f->bus,
			.hwirq=(1U<<16)|1U,
			.type=IRQ_TYPE_EDGE_RISING,
		};
		check(pmic_arb_domain_ops.map(&f->domain,&f->data)==EPERM);
		pmic_arb_irq_enable(&f->data);
		check(pmic_arb_irq_set_type(&f->data,IRQ_TYPE_EDGE_RISING)==EPERM);
		pmic_arb_irq_ack(&f->data);
		pmic_arb_irq_eoi(&f->data,0);
		pmic_arb_irq_disable(&f->data);
		check(arb_all_bytes(f->wr,sizeof(f->wr),0x5a));
		check(*(uint32_t*)((uint8_t*)f->wr+enable+PMIC_ARB_CMD)==0x5a5a5a5aU);

		memset(f->rd,0x5a,sizeof(f->rd));
		*(uint32_t*)((uint8_t*)f->rd+read_denied+PMIC_ARB_STATUS)=PMIC_ARB_STATUS_DONE;
		*(uint32_t*)((uint8_t*)f->rd+read_denied+PMIC_ARB_RDATA0)=0xa5;
		check(pmic_arb_controller_read(
			&f->bus.controller,SPMI_CMD_EXT_READL,0,0x101,&read,1
		)==0);
		check(read==0xa5);
		check(*(uint32_t*)((uint8_t*)f->rd+read_denied+PMIC_ARB_CMD)!=0);
		check(arb_all_bytes(f->wr,sizeof(f->wr),0x5a));

		memset(f->wr,0x5a,sizeof(f->wr));
		*(uint32_t*)((uint8_t*)f->wr+write_owned+PMIC_ARB_STATUS)=PMIC_ARB_STATUS_DONE;
		check(pmic_arb_controller_write(
			&f->bus.controller,SPMI_CMD_EXT_WRITEL,0,5,&value,1
		)==0);
		check(*(uint32_t*)((uint8_t*)f->wr+write_owned+PMIC_ARB_WDATA0)==value);
		check(arb_read((uint8_t*)f->wr,write_owned+PMIC_ARB_CMD)!=0);
		check(*(uint32_t*)((uint8_t*)f->wr+write_denied+PMIC_ARB_CMD)==0x5a5a5a5aU);
		free(f->bus.ppid_to_apid);
		free(f->bus.apids);
	}
#undef check
	log_info("SPMI arbiter ownership: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(
	spmi_arb_ownership,"spmi-arb-ownership",
	"SPMI APID ownership and channel isolation",
	arb_ownership_test,SELFTEST_DEFAULT
);
