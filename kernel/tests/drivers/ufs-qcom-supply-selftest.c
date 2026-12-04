/* SPDX-License-Identifier: GPL-2.0 */
/* Qualcomm UFS host supplies: order, rollback and teardown. */
#include"../../drivers/storage/ufs/ufs-qcom/ufs-qcom.h"
#include"../../drivers/power/regulator/core/regulator-private.h"
#include<kernel/tests/selftest.h>

#define UFS_SUPPLY_RAILS 4U

typedef struct ufs_supply_rail{
	unsigned index;
	unsigned*count;
	unsigned*log;
	int fail;
	unsigned refcount;
}ufs_supply_rail;

static int ufs_supply_enable(regulator_dev*rdev){
	ufs_supply_rail*rail=regulator_get_drvdata(rdev);
	if(*rail->count<16U)rail->log[(*rail->count)++]=rail->index;
	if(rail->fail)return rail->fail;
	rail->refcount++;
	return 0;
}

static int ufs_supply_disable(regulator_dev*rdev){
	ufs_supply_rail*rail=regulator_get_drvdata(rdev);
	if(*rail->count<16U)rail->log[(*rail->count)++]=rail->index;
	if(rail->refcount)rail->refcount--;
	return 0;
}

static const regulator_ops ufs_supply_ops={
	.enable=ufs_supply_enable,
	.disable=ufs_supply_disable,
};

typedef struct ufs_supply_fixture{
	uint8_t tree_storage[1024];
	fdt tree;
	device host;
	device rail_dev;
	qcom_ufs q;
	of_node nodes[UFS_SUPPLY_RAILS];
	regulator_desc descs[UFS_SUPPLY_RAILS];
	regulator_config configs[UFS_SUPPLY_RAILS];
	regulator_dev*rdevs[UFS_SUPPLY_RAILS];
	ufs_supply_rail rails[UFS_SUPPLY_RAILS];
	unsigned log[16];
	unsigned count;
}ufs_supply_fixture;

/* The host's supply names, in qcom_ufs_get_enable_supplies() order. */
static const char*const ufs_supply_names[UFS_SUPPLY_RAILS]={
	"vdd-hba","vcc","qcom,vccq-parent","vccq",
};

static const char*const ufs_supply_regulators[UFS_SUPPLY_RAILS]={
	"ufs-supply-test-hba","ufs-supply-test-vcc",
	"ufs-supply-test-vccq-parent","ufs-supply-test-vccq",
};

static void ufs_supply_release(ufs_supply_fixture*f){
	for(unsigned i=0;i<UFS_SUPPLY_RAILS;i++){
		if(f->q.supplies[i])regulator_put(f->q.supplies[i]);
		f->q.supplies[i]=NULL;
	}
	for(unsigned i=0;i<UFS_SUPPLY_RAILS;i++)
		if(f->rdevs[i])(void)regulator_unregister(f->rdevs[i]);
}

static int ufs_supply_init(ufs_supply_fixture*f,unsigned failing){
	int host,node;
	char property[48];
	memset(f,0,sizeof(*f));
	f->tree=f->tree_storage;
	if(fdt_create_empty_tree(f->tree,sizeof(f->tree_storage)))return EINVAL;
	for(unsigned i=0;i<UFS_SUPPLY_RAILS;i++){
		char name[16];
		snprintf(name,sizeof(name),"rail%u",i);
		node=fdt_add_subnode(f->tree,0,name);
		if(node<0||fdt_setprop_u32(f->tree,node,"phandle",20+i))return EINVAL;
	}
	if((host=fdt_add_subnode(f->tree,0,"ufshc"))<0)return EINVAL;
	for(unsigned i=0;i<UFS_SUPPLY_RAILS;i++){
		snprintf(property,sizeof(property),"%s-supply",ufs_supply_names[i]);
		if(fdt_setprop_u32(f->tree,host,property,20+i))return EINVAL;
	}
	f->rail_dev.status=DEVICE_STARTED;
	strlcpy(f->rail_dev.id,"ufs-supply-rails",sizeof(f->rail_dev.id));
	for(unsigned i=0;i<UFS_SUPPLY_RAILS;i++){
		char path[16];
		snprintf(path,sizeof(path),"/rail%u",i);
		f->nodes[i]=(of_node){.fdt=&f->tree,.node=fdt_path_offset(f->tree,path)};
		f->rails[i]=(ufs_supply_rail){.index=i,.count=&f->count,.log=f->log,
			.fail=i==failing?EIO:0};
		f->descs[i]=(regulator_desc){.name=ufs_supply_regulators[i],.ops=&ufs_supply_ops};
		f->configs[i]=(regulator_config){.dev=&f->rail_dev,.of_node=&f->nodes[i],
			.driver_data=&f->rails[i]};
		if(!(f->rdevs[i]=regulator_register(&f->descs[i],&f->configs[i])))return errno?:EIO;
	}
	strlcpy(f->host.id,"ufs-supply-host",sizeof(f->host.id));
	f->host.of=(of_node){.fdt=&f->tree,.node=fdt_path_offset(f->tree,"/ufshc")};
	f->q.dev=&f->host;
	return 0;
}

static bool ufs_supply_log(const ufs_supply_fixture*f,const unsigned*expected,unsigned count){
	if(f->count!=count)return false;
	for(unsigned i=0;i<count;i++)if(f->log[i]!=expected[i])return false;
	return true;
}

static int ufs_supply_selftest(void){
	static ufs_supply_fixture f;
	unsigned passed=0,failed=0;
	bool balanced;
	#define check(c,w) do{ \
		if(c)passed++; \
		else{failed++;log_error("FAIL: %s",w);} \
	}while(0)
	check(!ufs_supply_init(&f,UFS_SUPPLY_RAILS),"build the UFS host supply fixture");
	{
		static const unsigned order[]={0,1,2,3};
		static const unsigned teardown[]={3,2,1,0};
		check(!qcom_ufs_get_enable_supplies(&f.q)&&ufs_supply_log(&f,order,4)&&
			f.q.enabled_supply_mask==0xfU,
			"enable the VCCQ parent after VCC and before VCCQ");
		f.count=0;
		check(!qcom_ufs_disable_supplies(&f.q)&&ufs_supply_log(&f,teardown,4)&&
			!f.q.enabled_supply_mask,
			"disable the host supplies in reverse order");
		balanced=true;
		for(unsigned i=0;i<UFS_SUPPLY_RAILS;i++)
			if(f.rails[i].refcount||f.rdevs[i]->use_count)balanced=false;
		check(balanced,"teardown leaves every host supply off");
	}
	ufs_supply_release(&f);
	check(!ufs_supply_init(&f,3),"build a host fixture whose VCCQ fails");
	{
		static const unsigned rollback[]={0,1,2,3,2,1,0};
		check(qcom_ufs_get_enable_supplies(&f.q)==EIO&&ufs_supply_log(&f,rollback,7)&&
			!f.q.enabled_supply_mask,
			"a failing VCCQ rolls back its parent, VCC and HBA in reverse");
		balanced=true;
		for(unsigned i=0;i<UFS_SUPPLY_RAILS;i++)
			if(f.rails[i].refcount||f.rdevs[i]->use_count)balanced=false;
		check(balanced,"the rollback leaves every host supply off");
	}
	ufs_supply_release(&f);
	#undef check
	log_info("=== Qualcomm UFS host supply self test: %u passed, %u failed ===",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(ufs_qcom_supply,"ufs-qcom-supply",
			 "Qualcomm UFS host supplies",ufs_supply_selftest,
			 SELFTEST_DEFAULT);
