/* SPDX-License-Identifier: GPL-2.0-only */
/* Qualcomm downstream QPNP SMB2 VBUS and VCONN regulators. */

#define TAG "qcom-smb2-regulator"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<string.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/log.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/power/regulator.h>
#include<kernel/soc/spmi.h>

#define SMB2_OTG_CMD                    0x1140U
#define SMB2_OTG_ENABLE                 BIT(0)
#define SMB2_OTG_CFG                    0x1153U
#define SMB2_OTG_ENABLE_SOURCE          BIT(1)
#define SMB2_OTG_ENGINEERING_CFG        0x11c0U
#define SMB2_OTG_HALT_ONE_IN_EIGHT      BIT(0)
#define SMB2_TYPEC_STATUS_4             0x130eU
#define SMB2_TYPEC_CC_ORIENTATION       BIT(1)
#define SMB2_TYPEC_SOFTWARE_CTRL        0x1368U
#define SMB2_VCONN_ENABLE_SOURCE        BIT(4)
#define SMB2_VCONN_ENABLE               BIT(3)
#define SMB2_VCONN_ORIENTATION          BIT(6)

typedef enum qcom_smb2_rail_type{
	QCOM_SMB2_RAIL_NONE,
	QCOM_SMB2_RAIL_VBUS,
	QCOM_SMB2_RAIL_VCONN,
	QCOM_SMB2_RAIL_COUNT,
}qcom_smb2_rail_type;

typedef struct qcom_smb2 qcom_smb2;

typedef struct qcom_smb2_rail{
	qcom_smb2*chip;
	of_node node;
	regulator_desc desc;
	regulator_dev*rdev;
}qcom_smb2_rail;

struct qcom_smb2{
	device*dev;
	spmi_device spmi;
	qcom_smb2_rail rails[QCOM_SMB2_RAIL_COUNT];
	uint8_t original_otg_source;
	uint8_t original_vconn_source;
	bool otg_source_overridden;
	bool vconn_source_overridden;
};

static int qcom_smb2_read(qcom_smb2*chip,uint16_t address,uint8_t*value){
	if(unlikely(!chip||!value))return EINVAL;
	return spmi_read(&chip->spmi,address,value,1);
}

static int qcom_smb2_update(qcom_smb2*chip,uint16_t address,uint8_t mask,uint8_t value){
	if(unlikely(!chip))return EINVAL;
	return spmi_update_bits(&chip->spmi,address,mask,value);
}

static int qcom_smb2_vbus_enable(regulator_dev*rdev){
	qcom_smb2_rail*rail=regulator_get_drvdata(rdev);
	int rollback,r;
	if(unlikely(!rail||!rail->chip))return EINVAL;
	if((r=qcom_smb2_update(rail->chip,SMB2_OTG_ENGINEERING_CFG,SMB2_OTG_HALT_ONE_IN_EIGHT,SMB2_OTG_HALT_ONE_IN_EIGHT))!=0)return r;
	if((r=qcom_smb2_update(rail->chip,SMB2_OTG_CMD,SMB2_OTG_ENABLE,SMB2_OTG_ENABLE))==0)return 0;
	rollback=qcom_smb2_update(rail->chip,SMB2_OTG_ENGINEERING_CFG,SMB2_OTG_HALT_ONE_IN_EIGHT,0);
	return rollback?:r;
}

static int qcom_smb2_vbus_disable(regulator_dev*rdev){
	qcom_smb2_rail*rail=regulator_get_drvdata(rdev);
	int r;
	if(unlikely(!rail||!rail->chip))return EINVAL;
	if((r=qcom_smb2_update(rail->chip,SMB2_OTG_CMD,SMB2_OTG_ENABLE,0))!=0)return r;
	return qcom_smb2_update(rail->chip,SMB2_OTG_ENGINEERING_CFG,SMB2_OTG_HALT_ONE_IN_EIGHT,0);
}

static int qcom_smb2_vbus_is_enabled(regulator_dev*rdev){
	qcom_smb2_rail*rail=regulator_get_drvdata(rdev);
	uint8_t value;
	int r;
	if(unlikely(!rail||!rail->chip))return EINVAL;
	if((r=qcom_smb2_read(rail->chip,SMB2_OTG_CMD,&value))!=0)return r;
	return !!(value&SMB2_OTG_ENABLE);
}

static int qcom_smb2_vconn_enable(regulator_dev*rdev){
	qcom_smb2_rail*rail=regulator_get_drvdata(rdev);
	uint8_t status,value;
	int r;
	if(unlikely(!rail||!rail->chip))return EINVAL;
	if((r=qcom_smb2_read(rail->chip,SMB2_TYPEC_STATUS_4,&status))!=0)return r;
	value=SMB2_VCONN_ENABLE;
	if(!(status&SMB2_TYPEC_CC_ORIENTATION))value|=SMB2_VCONN_ORIENTATION;
	return qcom_smb2_update(rail->chip,SMB2_TYPEC_SOFTWARE_CTRL,SMB2_VCONN_ENABLE|SMB2_VCONN_ORIENTATION,value);
}

static int qcom_smb2_vconn_disable(regulator_dev*rdev){
	qcom_smb2_rail*rail=regulator_get_drvdata(rdev);
	if(unlikely(!rail||!rail->chip))return EINVAL;
	return qcom_smb2_update(rail->chip,SMB2_TYPEC_SOFTWARE_CTRL,SMB2_VCONN_ENABLE,0);
}

static int qcom_smb2_vconn_is_enabled(regulator_dev*rdev){
	qcom_smb2_rail*rail=regulator_get_drvdata(rdev);
	uint8_t value;
	int r;
	if(unlikely(!rail||!rail->chip))return EINVAL;
	if((r=qcom_smb2_read(rail->chip,SMB2_TYPEC_SOFTWARE_CTRL,&value))!=0)return r;
	return !!(value&SMB2_VCONN_ENABLE);
}

static const regulator_ops qcom_smb2_vbus_ops={
	.enable=qcom_smb2_vbus_enable,
	.disable=qcom_smb2_vbus_disable,
	.is_enabled=qcom_smb2_vbus_is_enabled,
};

static const regulator_ops qcom_smb2_vconn_ops={
	.enable=qcom_smb2_vconn_enable,
	.disable=qcom_smb2_vconn_disable,
	.is_enabled=qcom_smb2_vconn_is_enabled,
};

static qcom_smb2_rail_type qcom_smb2_child_type(fdt tree,int node){
	const char*name=fdt_getprop(tree,node,"regulator-name",NULL);
	if(!name)name=fdt_get_name(tree,node,NULL);
	if(!name)return QCOM_SMB2_RAIL_NONE;
	if(!strcmp(name,"smb2-vbus")||!strcmp(name,"qcom,smb2-vbus"))return QCOM_SMB2_RAIL_VBUS;
	if(!strcmp(name,"smb2-vconn")||!strcmp(name,"qcom,smb2-vconn"))return QCOM_SMB2_RAIL_VCONN;
	return QCOM_SMB2_RAIL_NONE;
}

static int qcom_smb2_find_rails(qcom_smb2*chip){
	fdt tree=of_node_get_fdt(&chip->dev->of);
	int child,found=0;
	if(!tree)return EINVAL;
	fdt_for_each_subnode(child,tree,chip->dev->of.node){
		qcom_smb2_rail_type type=qcom_smb2_child_type(tree,child);
		qcom_smb2_rail*rail;
		if(type==QCOM_SMB2_RAIL_NONE)continue;
		rail=&chip->rails[type];
		if(rail->node.fdt)return EEXIST;
		rail->chip=chip;
		rail->node=(of_node){.fdt=chip->dev->of.fdt,.node=child};
		found++;
	}
	return found?0:ENODEV;
}

static int qcom_smb2_select_software_control(qcom_smb2*chip){
	uint8_t value;
	int r;
	if((r=qcom_smb2_read(chip,SMB2_OTG_CFG,&value))!=0)return r;
	chip->original_otg_source=value&SMB2_OTG_ENABLE_SOURCE;
	if((r=qcom_smb2_update(chip,SMB2_OTG_CFG,SMB2_OTG_ENABLE_SOURCE,0))!=0)return r;
	chip->otg_source_overridden=true;
	if((r=qcom_smb2_read(chip,SMB2_TYPEC_SOFTWARE_CTRL,&value))!=0)return r;
	chip->original_vconn_source=value&SMB2_VCONN_ENABLE_SOURCE;
	if((r=qcom_smb2_update(chip,SMB2_TYPEC_SOFTWARE_CTRL,SMB2_VCONN_ENABLE_SOURCE,SMB2_VCONN_ENABLE_SOURCE))!=0)return r;
	chip->vconn_source_overridden=true;
	return 0;
}

static int qcom_smb2_restore_control(qcom_smb2*chip){
	int first=0,r;
	if(chip->vconn_source_overridden){
		r=qcom_smb2_update(chip,SMB2_TYPEC_SOFTWARE_CTRL,SMB2_VCONN_ENABLE_SOURCE,chip->original_vconn_source);
		if(r)first=r;
		else chip->vconn_source_overridden=false;
	}
	if(chip->otg_source_overridden){
		r=qcom_smb2_update(chip,SMB2_OTG_CFG,SMB2_OTG_ENABLE_SOURCE,chip->original_otg_source);
		if(r&&!first)first=r;
		else if(!r)chip->otg_source_overridden=false;
	}
	return first;
}

static int qcom_smb2_unregister_rails(qcom_smb2*chip){
	regulator_dev*rdevs[QCOM_SMB2_RAIL_COUNT];
	unsigned count=0;
	int r;
	for(unsigned i=1;i<QCOM_SMB2_RAIL_COUNT;i++)if(chip->rails[i].rdev)rdevs[count++]=chip->rails[i].rdev;
	if(count&&(r=regulator_bulk_unregister(rdevs,count))!=0)return r;
	for(unsigned i=1;i<QCOM_SMB2_RAIL_COUNT;i++)chip->rails[i].rdev=NULL;
	return 0;
}

static int qcom_smb2_register_rails(qcom_smb2*chip){
	int r;
	for(unsigned i=1;i<QCOM_SMB2_RAIL_COUNT;i++){
		qcom_smb2_rail*rail=&chip->rails[i];
		regulator_config config;
		if(!rail->node.fdt)continue;
		rail->desc=(regulator_desc){
			.name=i==QCOM_SMB2_RAIL_VBUS?"qcom,smb2-vbus":"qcom,smb2-vconn",
			.ops=i==QCOM_SMB2_RAIL_VBUS?&qcom_smb2_vbus_ops:&qcom_smb2_vconn_ops,
		};
		config=(regulator_config){
			.dev=chip->dev,
			.of_node=&rail->node,
			.driver_data=rail,
		};
		rail->rdev=regulator_register(&rail->desc,&config);
		if(!rail->rdev){
			r=errno?:EIO;
			(void)qcom_smb2_unregister_rails(chip);
			return r;
		}
	}
	return 0;
}

static int qcom_smb2_probe(device*dev){
	qcom_smb2*chip;
	int cleanup,r;
	if(unlikely(!dev||!(chip=dev->data)))return EINVAL;
	memzero(chip,sizeof(*chip)),chip->dev=dev;
	if((r=spmi_device_init(dev,&chip->spmi))!=0)return r;
	if((r=qcom_smb2_find_rails(chip))!=0)return r;
	if((r=qcom_smb2_select_software_control(chip))!=0)goto fail;
	if((r=qcom_smb2_register_rails(chip))!=0)goto fail;
	dev_info(dev,"Qualcomm SMB2 registered VBUS and VCONN regulators at SID %u",chip->spmi.sid);
	return 0;
fail:
	cleanup=qcom_smb2_restore_control(chip);
	return cleanup?:r;
}

static int qcom_smb2_remove(device*dev){
	qcom_smb2*chip=dev?dev->data:NULL;
	int r;
	if(unlikely(!chip))return EINVAL;
	if((r=qcom_smb2_unregister_rails(chip))!=0)return r;
	return qcom_smb2_restore_control(chip);
}

static of_match qcom_smb2_matches[]={
	{"qcom,qpnp-smb2",NULL},
	{NULL,NULL},
};

static driver qcom_smb2_driver={
	.id="qcom-smb2-regulator",
	.name="Qualcomm QPNP SMB2 regulators",
	.type=DRIVER_REG,
	.data_size=sizeof(qcom_smb2),
	.probe=qcom_smb2_probe,
	.remove=qcom_smb2_remove,
	.of=qcom_smb2_matches,
};

REGISTER_DRIVER(qcom_smb2_driver);
