/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/core/kernel.h>
#include<kernel/core/log.h>
#include<kernel/core/irq.h>
#include<kernel/interaction/display/display-edid.h>
#include"dw-hdmi-qp-internal.h"

static void qp_write_avi_infoframe(dw_hdmi_qp*hdmi,const display_timing*mode){
	uint8_t frame[17]={0x82,0x02,0x0d};
	unsigned vic=display_edid_mode_vic(mode),sum=0;
	frame[5]=(mode->hdisplay*9U==mode->vdisplay*16U)?0x20U:
		(mode->hdisplay*3U==mode->vdisplay*4U)?0x10U:0;
	frame[6]=0x08U;
	frame[7]=(uint8_t)vic;
	for(size_t i=0;i<ARRAY_SIZE(frame);i++)sum+=frame[i];
	frame[3]=(uint8_t)(0U-sum);
	qp_write(hdmi,QP_PKT_AVI_CONTENTS0,(uint32_t)frame[1]<<8|(uint32_t)frame[2]<<16);
	for(unsigned group=0;group<4;group++){
		uint32_t value=0;
		for(unsigned byte=0;byte<4;byte++){
			unsigned index=3U+group*4U+byte;
			if(index<ARRAY_SIZE(frame))value|=(uint32_t)frame[index]<<(byte*8U);
		}
		qp_write(hdmi,QP_PKT_AVI_CONTENTS0+4U+group*4U,value);
	}
	qp_mod(hdmi,QP_PKTSCHED_PKT_CONFIG1,QP_PKTSCHED_AVI_FIELDRATE,0);
	qp_mod(hdmi,QP_PKTSCHED_PKT_EN,QP_PKTSCHED_AVI_TX_EN,QP_PKTSCHED_AVI_TX_EN);
}

static int qp_set_scrambling(dw_hdmi_qp*hdmi,bool enable){
	uint8_t value,version;
	int r;
	if(enable){
		CHKRET(qp_ddc_read_byte(hdmi,QP_SCDC_ADDR,QP_SCDC_SINK_VERSION,&version));
		CHKRET(qp_ddc_write_byte(hdmi,QP_SCDC_ADDR,QP_SCDC_SOURCE_VERSION,MIN(version,1U)));
	}
	if((r=qp_ddc_read_byte(hdmi,QP_SCDC_ADDR,QP_SCDC_TMDS_CONFIG,&value))!=0)
		return enable?r:0;
	if(enable)value|=QP_SCDC_TMDS_CLOCK_RATIO_40|
		QP_SCDC_SCRAMBLING_ENABLE;
	else value&=~(QP_SCDC_TMDS_CLOCK_RATIO_40|
		QP_SCDC_SCRAMBLING_ENABLE);
	CHKRET(qp_ddc_write_byte(hdmi,QP_SCDC_ADDR,QP_SCDC_TMDS_CONFIG,value));
	qp_write(hdmi,QP_SCRAMB_CONFIG0,enable?1U:0U);
	if(enable)msleep(100);
	hdmi->scrambling=enable;
	return 0;
}

static int qp_mode_valid(display_encoder*encoder,const display_timing*timing){
	dw_hdmi_qp*hdmi=encoder?encoder->private:NULL;
	if(unlikely(!hdmi||!timing||timing->clock_khz<25000U||timing->clock_khz>(hdmi->data.max_pixel_clock_khz?:594000U)))RET(ERANGE);
	if(hdmi->data.mode_valid)
		return hdmi->data.mode_valid(hdmi->data.private,timing);
	return 0;
}

static int qp_encoder_enable(display_encoder*encoder,const display_timing*timing){
	dw_hdmi_qp*hdmi=encoder?encoder->private:NULL;
	int r;
	if(unlikely(!hdmi||!timing))RET(EINVAL);
	if(hdmi->platform_enabled)return 0;
	if(hdmi->data.enable&&(r=hdmi->data.enable(hdmi->data.private,timing))!=0)
		return r;
	hdmi->platform_enabled=true;
	return 0;
}

static void qp_encoder_disable(display_encoder*encoder){
	dw_hdmi_qp*hdmi=encoder?encoder->private:NULL;
	if(!hdmi||!hdmi->platform_enabled)return;
	if(hdmi->data.disable)hdmi->data.disable(hdmi->data.private);
	hdmi->platform_enabled=false;
}

static const display_encoder_ops qp_encoder_ops={
	.mode_valid=qp_mode_valid,
	.atomic_enable=qp_encoder_enable,
	.atomic_disable=qp_encoder_disable,
};

static int qp_bridge_valid(display_bridge*bridge,const display_timing*timing){
	dw_hdmi_qp*hdmi=bridge?bridge->private:NULL;
	if(hdmi)
		return qp_mode_valid(&hdmi->encoder,timing);
	return EINVAL;
}

static int qp_bridge_pre_enable(display_bridge*bridge,const display_timing*timing){
	dw_hdmi_qp*hdmi=bridge?bridge->private:NULL;
	phy_configure_opts_hdmi options;
	int r;
	if(unlikely(!hdmi||!timing||!hdmi->data.hdmi_phy))RET(EINVAL);
	if(!hdmi->phy_initialized){
		CHKRET(phy_init(hdmi->data.hdmi_phy));
		if((r=phy_set_mode(hdmi->data.hdmi_phy,PHY_MODE_HDMI,0))!=0){
			phy_exit(hdmi->data.hdmi_phy);
			return r;
		}
		hdmi->phy_initialized=true;
	}
	options=(phy_configure_opts_hdmi){
		.pixel_clock=(uint64_t)timing->clock_khz*1000U,
		.tmds_char_rate=(uint64_t)timing->clock_khz*1000U,
		.bpc=8,
		.flags=timing->flags,
	};
	if((r=phy_configure(hdmi->data.hdmi_phy,&options))!=0){
		phy_exit(hdmi->data.hdmi_phy);
		hdmi->phy_initialized=false;
		return r;
	}
	return 0;
}

static int qp_bridge_enable(display_bridge*bridge,const display_timing*timing){
	dw_hdmi_qp*hdmi=bridge?bridge->private:NULL;
	bool scramble;
	int r;
	if(unlikely(!hdmi||!timing||!hdmi->phy_initialized||!hdmi->platform_enabled))RET(EINVAL);
	qp_mod(hdmi,QP_HDCP2LOGIC_CONFIG0,QP_HDCP2_BYPASS,QP_HDCP2_BYPASS);
	qp_mod(hdmi,QP_LINK_CONFIG0,QP_OPMODE_DVI,0);
	qp_mod(hdmi,QP_FRAME_COMPOSER_CONFIG9,QP_KEEPOUT_REKEY_CFG,QP_KEEPOUT_REKEY_ALWAYS);
	scramble=timing->clock_khz>QP_HDMI14_MAX_TMDS_KHZ;
	if((r=qp_set_scrambling(hdmi,scramble))!=0)return r;
	qp_write_avi_infoframe(hdmi,timing);
	if((r=phy_power_on(hdmi->data.hdmi_phy))!=0){
		(void)qp_set_scrambling(hdmi,false);
		return r;
	}
	hdmi->phy_powered=true;
	qp_mod(hdmi,QP_VIDEO_INTERFACE_CONFIG0,BIT(21),BIT(21));
	msleep(50);
	qp_write(hdmi,QP_PKTSCHED_PKT_CONTROL0,2);
	qp_mod(hdmi,QP_PKTSCHED_PKT_EN,QP_PKTSCHED_GCP_TX_EN,QP_PKTSCHED_GCP_TX_EN);
	return 0;
}

static void qp_bridge_disable(display_bridge*bridge){
	dw_hdmi_qp*hdmi=bridge?bridge->private:NULL;
	if(!hdmi)return;
	qp_mod(hdmi,QP_VIDEO_INTERFACE_CONFIG0,BIT(21),0);
	qp_mod(hdmi,QP_PKTSCHED_PKT_EN,QP_PKTSCHED_AVI_TX_EN|QP_PKTSCHED_GCP_TX_EN,0);
	if(hdmi->scrambling)(void)qp_set_scrambling(hdmi,false);
	if(hdmi->phy_powered){
		phy_power_off(hdmi->data.hdmi_phy);
		hdmi->phy_powered=false;
	}
}

static void qp_bridge_post_disable(display_bridge*bridge){
	dw_hdmi_qp*hdmi=bridge?bridge->private:NULL;
	if(!hdmi||!hdmi->phy_initialized)return;
	phy_exit(hdmi->data.hdmi_phy);
	hdmi->phy_initialized=false;
}

static const display_bridge_ops qp_bridge_ops={
	.mode_valid=qp_bridge_valid,
	.atomic_pre_enable=qp_bridge_pre_enable,
	.atomic_enable=qp_bridge_enable,
	.atomic_disable=qp_bridge_disable,
	.atomic_post_disable=qp_bridge_post_disable,
};

static display_connector_status qp_detect(display_connector*connector){
	dw_hdmi_qp*hdmi=connector?connector->private:NULL;
	if(!hdmi)return DISPLAY_CONNECTOR_STATUS_UNKNOWN;
	if(hdmi->data.no_hpd)return DISPLAY_CONNECTOR_STATUS_CONNECTED;
	if(hdmi->data.read_hpd)return hdmi->data.read_hpd(hdmi->data.private);
	return DISPLAY_CONNECTOR_STATUS_UNKNOWN;
}

static int qp_connector_valid(display_connector*connector,const display_timing*timing){
	dw_hdmi_qp*hdmi=connector?connector->private:NULL;
	if(hdmi)
		return qp_mode_valid(&hdmi->encoder,timing);
	return EINVAL;
}

static const display_connector_ops qp_connector_ops={
	.detect=qp_detect,
	.get_modes=qp_get_modes,
	.mode_valid=qp_connector_valid,
};

static bool qp_main_irq(unsigned irq,void*arg){
	dw_hdmi_qp*hdmi=arg;
	uint32_t status;
	(void)irq;
	if(unlikely(!hdmi))return false;
	status=qp_read(hdmi,QP_MAINUNIT_1_INT_STATUS)&QP_I2CM_IRQS;
	if(!status)return false;
	hdmi->i2c_status|=status;
	qp_write(hdmi,QP_MAINUNIT_1_INT_CLEAR,status);
	return true;
}

static void qp_init_hw(dw_hdmi_qp*hdmi){
	qp_write(hdmi,QP_MAINUNIT_0_INT_MASK_N,0);
	qp_write(hdmi,QP_MAINUNIT_1_INT_MASK_N,0);
	qp_write(hdmi,QP_TIMER_BASE_CONFIG0,(uint32_t)MIN(hdmi->data.ref_clk_rate?:428571429ULL,(uint64_t)UINT32_MAX));
	qp_write(hdmi,QP_I2CM_CONTROL0,1);
	qp_write(hdmi,QP_I2CM_FM_SCL_CONFIG0,0x085c085cU);
	qp_mod(hdmi,QP_I2CM_INTERFACE_CONTROL0,QP_I2CM_FM_EN,0);
	qp_write(hdmi,QP_MAINUNIT_1_INT_CLEAR,QP_I2CM_IRQS);
}

int dw_hdmi_qp_bind(
	dw_hdmi_qp**controller,display_output*output,device*dev,
	void*registers,size_t register_length,unsigned main_irq,
	display_pipeline*pipeline,display_plane*plane,display_crtc*crtc,
	const dw_hdmi_qp_plat_data*data
){
	dw_hdmi_qp*hdmi;
	const char*name;
	bool invalid;
	int r;
	if(controller)*controller=NULL;
	invalid=!controller||!output||!dev||dev->data!=output||!registers||register_length<=QP_MAINUNIT_1_INT_CLEAR;
	if(!invalid)invalid=!pipeline||!plane||!crtc||!data||!data->hdmi_phy;
	if(unlikely(invalid))RET(EINVAL);
	if(unlikely(!(hdmi=zalloc(sizeof(*hdmi)))))RET(ENOMEM);
	hdmi->dev=dev;
	hdmi->base=registers;
	hdmi->register_length=register_length;
	hdmi->main_irq=main_irq;
	hdmi->output=output;
	hdmi->data=*data;
	qp_init_hw(hdmi);
	if((r=irq_register(main_irq,qp_main_irq,hdmi,"dw-hdmi-qp"))!=0)goto fail;
	hdmi->irq_registered=true;
	irq_enable(main_irq);
	hdmi->ddc=(i2c_adapter){
		.name="dw-hdmi-qp-ddc",
		.nr=-1,
		.algo=&qp_i2c_algorithm,
		.algo_data=hdmi,
		.dev=dev,
		.of_node=&dev->of,
		.retries=2,
		.timeout_ms=200,
	};
	if((r=i2c_add_adapter(&hdmi->ddc))!=0)goto fail_irq;
	hdmi->ddc_registered=true;
	name=data->output_name?:"HDMI-A-1";
	hdmi->encoder=(display_encoder){
		.dev=dev,
		.name=name,
		.ops=&qp_encoder_ops,
		.type=DISPLAY_ENCODER_TMDS,
		.private=hdmi,
	};
	if((r=display_encoder_register(pipeline,&hdmi->encoder))!=0)goto fail_ddc;
	hdmi->encoder_registered=true;
	hdmi->encoder.possible_crtcs=BIT(crtc->index);
	crtc->possible_encoders|=BIT(hdmi->encoder.index);
	hdmi->bridge=(display_bridge){
		.dev=dev,
		.name="dw-hdmi-qp",
		.ops=&qp_bridge_ops,
		.private=hdmi,
	};
	if((r=display_bridge_register(pipeline,&hdmi->bridge))!=0)goto fail_ddc;
	hdmi->bridge_registered=true;
	hdmi->connector=(display_connector){
		.dev=dev,
		.name=name,
		.ops=&qp_connector_ops,
		.type=DISPLAY_CONNECTOR_HDMIA,
		.bridge=&hdmi->bridge,
		.private=hdmi,
	};
	if((r=display_connector_register(pipeline,&hdmi->connector))!=0)goto fail_ddc;
	hdmi->connector_registered=true;
	if((r=display_output_init(output,dev,pipeline,plane,crtc,&hdmi->encoder,&hdmi->connector,NULL,0))!=0)goto fail_ddc;
	hdmi->output_initialized=true;
	*controller=hdmi;
	dev_info(dev,"DW-HDMI-QP core, DDC bus %d, main IRQ %u",hdmi->ddc.nr,main_irq);
	return 0;
fail_ddc:
	/* display_output_init may have populated output before a later failure. */
	{
		int err=r;
		if(output->pipeline){
			int cleanup=display_output_deinit(output);
			if(cleanup)return cleanup;
		}
		hdmi->output_initialized=false;
		if(hdmi->connector_registered){
			(void)display_connector_unregister(&hdmi->connector);
			hdmi->connector_registered=false;
		}
		if(hdmi->bridge_registered){
			(void)display_bridge_unregister(&hdmi->bridge);
			hdmi->bridge_registered=false;
		}
		if(hdmi->encoder_registered){
			(void)display_encoder_unregister(&hdmi->encoder);
			hdmi->encoder_registered=false;
		}
		(void)i2c_del_adapter(&hdmi->ddc);
		hdmi->ddc_registered=false;
		r=err;
	}
fail_irq:
	irq_disable(main_irq);
	irq_unregister_handler(main_irq,qp_main_irq,hdmi);
	hdmi->irq_registered=false;
fail:
	free(hdmi);
	return r;
}

int dw_hdmi_qp_unbind(dw_hdmi_qp*hdmi){
	int r;
	if(unlikely(!hdmi))return EINVAL;
	if(hdmi->output_initialized){
		if((r=display_output_deinit(hdmi->output))!=0)return r;
		hdmi->output_initialized=false;
	}
	if(hdmi->connector_registered){
		if((r=display_connector_unregister(&hdmi->connector))!=0)return r;
		hdmi->connector_registered=false;
	}
	if(hdmi->bridge_registered){
		if((r=display_bridge_unregister(&hdmi->bridge))!=0)return r;
		hdmi->bridge_registered=false;
	}
	if(hdmi->encoder_registered){
		if((r=display_encoder_unregister(&hdmi->encoder))!=0)return r;
		hdmi->encoder_registered=false;
	}
	if(hdmi->ddc_registered){
		if((r=i2c_del_adapter(&hdmi->ddc))!=0)return r;
		hdmi->ddc_registered=false;
	}
	if(hdmi->irq_registered){
		irq_disable(hdmi->main_irq);
		if((r=irq_unregister_handler(hdmi->main_irq,qp_main_irq,hdmi))!=0){
			irq_enable(hdmi->main_irq);
			return r;
		}
		hdmi->irq_registered=false;
	}
	free(hdmi);
	return 0;
}
