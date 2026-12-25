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

typedef struct qcom_smb2_rail{
	spmi_device spmi;
	of_node node;
	qcom_smb2_rail_type type;
	regulator_desc desc;
	regulator_dev*rdev;
	uint8_t original_source;
	bool source_overridden;
}qcom_smb2_rail;

static int qcom_smb2_read(qcom_smb2_rail*rail,uint16_t address,uint8_t*value){
	if(unlikely(!rail||!value))return EINVAL;
	return spmi_read(&rail->spmi,address,value,1);
}

static int qcom_smb2_update(qcom_smb2_rail*rail,uint16_t address,uint8_t mask,uint8_t value){
	if(unlikely(!rail))return EINVAL;
	return spmi_update_bits(&rail->spmi,address,mask,value);
}

static int qcom_smb2_vbus_enable(regulator_dev*rdev){
	qcom_smb2_rail*rail=regulator_get_drvdata(rdev);
	int rollback,r;
	if(unlikely(!rail))return EINVAL;
	if((r=qcom_smb2_update(rail,SMB2_OTG_ENGINEERING_CFG,SMB2_OTG_HALT_ONE_IN_EIGHT,SMB2_OTG_HALT_ONE_IN_EIGHT))!=0)return r;
	if((r=qcom_smb2_update(rail,SMB2_OTG_CMD,SMB2_OTG_ENABLE,SMB2_OTG_ENABLE))==0)return 0;
	rollback=qcom_smb2_update(rail,SMB2_OTG_ENGINEERING_CFG,SMB2_OTG_HALT_ONE_IN_EIGHT,0);
	return rollback?:r;
}

static int qcom_smb2_vbus_disable(regulator_dev*rdev){
	qcom_smb2_rail*rail=regulator_get_drvdata(rdev);
	int r;
	if(unlikely(!rail))return EINVAL;
	if((r=qcom_smb2_update(rail,SMB2_OTG_CMD,SMB2_OTG_ENABLE,0))!=0)return r;
	return qcom_smb2_update(rail,SMB2_OTG_ENGINEERING_CFG,SMB2_OTG_HALT_ONE_IN_EIGHT,0);
}

static int qcom_smb2_vbus_is_enabled(regulator_dev*rdev){
	qcom_smb2_rail*rail=regulator_get_drvdata(rdev);
	uint8_t value;
	int r;
	if(unlikely(!rail))return -EINVAL;
	if((r=qcom_smb2_read(rail,SMB2_OTG_CMD,&value))!=0)return -r;
	return !!(value&SMB2_OTG_ENABLE);
}

static int qcom_smb2_vconn_enable(regulator_dev*rdev){
	qcom_smb2_rail*rail=regulator_get_drvdata(rdev);
	uint8_t status,value;
	int r;
	if(unlikely(!rail))return EINVAL;
	if((r=qcom_smb2_read(rail,SMB2_TYPEC_STATUS_4,&status))!=0)return r;
	value=SMB2_VCONN_ENABLE;
	if(!(status&SMB2_TYPEC_CC_ORIENTATION))value|=SMB2_VCONN_ORIENTATION;
	return qcom_smb2_update(rail,SMB2_TYPEC_SOFTWARE_CTRL,SMB2_VCONN_ENABLE|SMB2_VCONN_ORIENTATION,value);
}

static int qcom_smb2_vconn_disable(regulator_dev*rdev){
	qcom_smb2_rail*rail=regulator_get_drvdata(rdev);
	if(unlikely(!rail))return EINVAL;
	return qcom_smb2_update(rail,SMB2_TYPEC_SOFTWARE_CTRL,SMB2_VCONN_ENABLE,0);
}

static int qcom_smb2_vconn_is_enabled(regulator_dev*rdev){
	qcom_smb2_rail*rail=regulator_get_drvdata(rdev);
	uint8_t value;
	int r;
	if(unlikely(!rail))return -EINVAL;
	if((r=qcom_smb2_read(rail,SMB2_TYPEC_SOFTWARE_CTRL,&value))!=0)return -r;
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

static qcom_smb2_rail_type qcom_smb2_child_type(device*dev){
	fdt tree=device_get_fdt(dev);
	const char*name;
	const char*unit;
	const char*regulator_name;
	int length;
	if(of_is_compatible(&dev->of,"qcom,smb2-vbus"))return QCOM_SMB2_RAIL_VBUS;
	if(of_is_compatible(&dev->of,"qcom,smb2-vconn"))return QCOM_SMB2_RAIL_VCONN;
	if((regulator_name=fdt_getprop(tree,dev->of.node,"regulator-name",NULL))){
		if(!strcmp(regulator_name,"smb2-vbus")||!strcmp(regulator_name,"qcom,smb2-vbus"))return QCOM_SMB2_RAIL_VBUS;
		if(!strcmp(regulator_name,"smb2-vconn")||!strcmp(regulator_name,"qcom,smb2-vconn"))return QCOM_SMB2_RAIL_VCONN;
	}
	if(!(name=fdt_get_name(tree,dev->of.node,&length)))return QCOM_SMB2_RAIL_NONE;
	if((unit=memchr(name,'@',(size_t)length)))length=(int)(unit-name);
	if((length==9&&!memcmp(name,"smb2-vbus",9))||(length==14&&!memcmp(name,"qcom,smb2-vbus",14)))return QCOM_SMB2_RAIL_VBUS;
	if((length==10&&!memcmp(name,"smb2-vconn",10))||(length==15&&!memcmp(name,"qcom,smb2-vconn",15)))return QCOM_SMB2_RAIL_VCONN;
	return QCOM_SMB2_RAIL_NONE;
}

static int qcom_smb2_select_software_control(qcom_smb2_rail*rail){
	uint16_t address;
	uint8_t mask,value;
	int r;
	if(rail->type==QCOM_SMB2_RAIL_VBUS)address=SMB2_OTG_CFG,mask=SMB2_OTG_ENABLE_SOURCE;
	else address=SMB2_TYPEC_SOFTWARE_CTRL,mask=SMB2_VCONN_ENABLE_SOURCE;
	if((r=qcom_smb2_read(rail,address,&value))!=0)return r;
	rail->original_source=value&mask;
	value=rail->type==QCOM_SMB2_RAIL_VBUS?0:mask;
	if((r=qcom_smb2_update(rail,address,mask,value))!=0)return r;
	rail->source_overridden=true;
	return 0;
}

static int qcom_smb2_restore_control(qcom_smb2_rail*rail){
	uint16_t address;
	uint8_t mask;
	int r;
	if(!rail->source_overridden)return 0;
	if(rail->type==QCOM_SMB2_RAIL_VBUS)address=SMB2_OTG_CFG,mask=SMB2_OTG_ENABLE_SOURCE;
	else address=SMB2_TYPEC_SOFTWARE_CTRL,mask=SMB2_VCONN_ENABLE_SOURCE;
	if((r=qcom_smb2_update(rail,address,mask,rail->original_source))!=0)return r;
	rail->source_overridden=false;
	return 0;
}

static int qcom_smb2_probe(device*dev){
	qcom_smb2_rail*rail;
	regulator_config config;
	int r,cleanup;
	if(unlikely(!dev||!(rail=dev->data)))return EINVAL;
	memzero(rail,sizeof(*rail));
	rail->node=dev->of;
	rail->type=qcom_smb2_child_type(dev);
	if(rail->type==QCOM_SMB2_RAIL_NONE)return ENODEV;
	if((r=spmi_device_init_at(dev,&rail->spmi,
		rail->type==QCOM_SMB2_RAIL_VBUS?SMB2_OTG_CMD:SMB2_TYPEC_SOFTWARE_CTRL))!=0)return r;
	if((r=qcom_smb2_select_software_control(rail))!=0)goto fail;
	rail->desc=(regulator_desc){
		.name=rail->type==QCOM_SMB2_RAIL_VBUS?"qcom,smb2-vbus":"qcom,smb2-vconn",
		.ops=rail->type==QCOM_SMB2_RAIL_VBUS?&qcom_smb2_vbus_ops:&qcom_smb2_vconn_ops,
	};
	config=(regulator_config){
		.dev=dev,
		.of_node=&rail->node,
		.driver_data=rail,
	};
	rail->rdev=regulator_register(&rail->desc,&config);
	if(!rail->rdev){
		r=errno?:EIO;
		goto fail;
	}
	dev_info(dev,"Qualcomm SMB2 %s regulator at SID %u",
		rail->type==QCOM_SMB2_RAIL_VBUS?"VBUS":"VCONN",rail->spmi.sid);
	return 0;
fail:
	cleanup=qcom_smb2_restore_control(rail);
	return cleanup?:r;
}

static int qcom_smb2_remove(device*dev){
	qcom_smb2_rail*rail=dev?dev->data:NULL;
	int r;
	if(unlikely(!rail))return EINVAL;
	if(rail->rdev&&(r=regulator_unregister(rail->rdev))!=0)return r;
	rail->rdev=NULL;
	return qcom_smb2_restore_control(rail);
}

static driver qcom_smb2_driver={
	.id="qcom-smb2-regulator",
	.name="Qualcomm SMB2 rail regulator",
	.type=DRIVER_REG,
	.data_size=sizeof(qcom_smb2_rail),
	.probe=qcom_smb2_probe,
	.remove=qcom_smb2_remove,
};

REGISTER_DRIVER(qcom_smb2_driver);
