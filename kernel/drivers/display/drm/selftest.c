/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 * DRM/KMS framework regression tests.
 */

#define TAG "drm-selftest"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<limits.h>
#include<string.h>
#include<kernel/log.h>
#include<kernel/cmdline.h>
#include<kernel/sections.h>
#include<kernel/initdata.h>
#include<kernel/drm.h>

typedef struct drm_test_state{
	unsigned plane_commits,plane_disables;
	unsigned crtc_enables,crtc_disables;
	unsigned encoder_enables,encoder_disables;
	unsigned bridge_pre_enables,bridge_enables,bridge_disables;
	unsigned dsi_transfers,dp_transfers,dp_configures;
	unsigned dp_enables,dp_disables;
	uint8_t dpcd[64];
}drm_test_state;

static drm_test_state state;
static device master_dev={.id="drm-selftest-master"};
static device crtc_dev[2]={{.id="drm-selftest-crtc0"},{.id="drm-selftest-crtc1"}};
static device output_dev[2]={{.id="drm-selftest-output0"},{.id="drm-selftest-output1"}};
static device dsi_dev={.id="drm-selftest-dsi"};
static device dp_dev={.id="drm-selftest-dp"};
static drm_device test_drm;
static drm_plane test_plane[2];
static drm_crtc test_crtc[2];
static drm_encoder test_encoder[2];
static drm_connector test_connector[2];
static drm_bridge test_bridge[2];

static int plane_commit(drm_plane*plane,drm_crtc*crtc,const drm_mode*mode,
	const display_layer_view*layers,size_t count
){
	(void)plane;(void)crtc;(void)mode;(void)layers;(void)count;
	state.plane_commits++;
	return 0;
}

static void plane_disable(drm_plane*plane,drm_crtc*crtc){
	(void)plane;(void)crtc;
	state.plane_disables++;
}

static int crtc_enable(drm_crtc*crtc,const drm_mode*mode){
	(void)crtc;(void)mode;
	state.crtc_enables++;
	return 0;
}

static void crtc_disable(drm_crtc*crtc){
	(void)crtc;
	state.crtc_disables++;
}

static int crtc_flush(drm_crtc*crtc){(void)crtc;return 0;}

static int encoder_enable(drm_encoder*encoder,const drm_mode*mode){
	(void)encoder;(void)mode;
	state.encoder_enables++;
	return 0;
}

static void encoder_disable(drm_encoder*encoder){
	(void)encoder;
	state.encoder_disables++;
}

static drm_connector_status connector_detect(drm_connector*connector){
	(void)connector;
	return DRM_CONNECTOR_STATUS_CONNECTED;
}

static int bridge_pre_enable(drm_bridge*bridge,const drm_mode*mode){
	(void)bridge;(void)mode;
	state.bridge_pre_enables++;
	return 0;
}

static int bridge_enable(drm_bridge*bridge,const drm_mode*mode){
	(void)bridge;(void)mode;
	state.bridge_enables++;
	return 0;
}

static void bridge_disable(drm_bridge*bridge){
	(void)bridge;
	state.bridge_disables++;
}

static const drm_plane_ops plane_ops={
	.commit=plane_commit,.disable=plane_disable,
};
static const drm_crtc_ops crtc_ops={
	.atomic_enable=crtc_enable,.atomic_disable=crtc_disable,
	.atomic_flush=crtc_flush,
};
static const drm_encoder_ops encoder_ops={
	.atomic_enable=encoder_enable,.atomic_disable=encoder_disable,
};
static const drm_connector_ops connector_ops={.detect=connector_detect};
static const drm_bridge_ops bridge_ops={
	.atomic_pre_enable=bridge_pre_enable,.atomic_enable=bridge_enable,
	.atomic_disable=bridge_disable,
};

static int dsi_transfer(drm_mipi_dsi_host*host,uint8_t channel,uint8_t type,
	const void*tx,size_t tx_len,void*rx,size_t rx_len
){
	(void)host;(void)channel;(void)type;(void)tx;(void)rx;
	state.dsi_transfers++;
	return (int)(tx_len+rx_len);
}

static const drm_mipi_dsi_host_ops dsi_ops={.transfer=dsi_transfer};

static int dp_transfer(drm_dp_aux*aux,uint8_t request,uint32_t address,
	void*buffer,size_t size
){
	(void)aux;
	if(address>sizeof(state.dpcd)||size>sizeof(state.dpcd)-address)RET(ERANGE);
	state.dp_transfers++;
	if(request==DRM_DP_AUX_NATIVE_READ)memcpy(buffer,state.dpcd+address,size);
	else if(request==DRM_DP_AUX_NATIVE_WRITE)
		memcpy(state.dpcd+address,buffer,size);
	else RET(ENOTSUP);
	return (int)size;
}

static int dp_configure(drm_dp_aux*aux,uint32_t rate,unsigned lanes,bool enhanced){
	(void)aux;(void)rate;(void)lanes;(void)enhanced;
	state.dp_configures++;
	return 0;
}

static int dp_enable(drm_dp_aux*aux,const drm_mode*mode){
	(void)aux;(void)mode;
	state.dp_enables++;
	return 0;
}

static void dp_disable(drm_dp_aux*aux){(void)aux;state.dp_disables++;}

static const drm_dp_aux_ops dp_ops={
	.transfer=dp_transfer,.configure_link=dp_configure,
	.enable_stream=dp_enable,.disable_stream=dp_disable,
};

static int test_objects(void){
	for(unsigned i=0;i<2;i++){
		test_plane[i]=(drm_plane){
			.dev=&crtc_dev[i],.name="test-plane",.ops=&plane_ops,
			.type=DRM_PLANE_PRIMARY,.possible_crtcs=BIT(i),.max_layers=1,
		};
		test_crtc[i]=(drm_crtc){
			.dev=&crtc_dev[i],.name="test-crtc",.ops=&crtc_ops,
			.primary=&test_plane[i],.possible_encoders=BIT(i),
		};
		test_encoder[i]=(drm_encoder){
			.dev=&output_dev[i],.name="test-encoder",.ops=&encoder_ops,
			.type=DRM_ENCODER_TMDS,.possible_crtcs=BIT(i),
		};
		test_bridge[i]=(drm_bridge){
			.dev=&output_dev[i],.name="test-bridge",.ops=&bridge_ops,
		};
		test_connector[i]=(drm_connector){
			.dev=&output_dev[i],.name="test-connector",.ops=&connector_ops,
			.type=DRM_CONNECTOR_HDMIA,.encoder=&test_encoder[i],
			.bridge=&test_bridge[i],
		};
		CHKRET(drm_plane_register(&test_drm,&test_plane[i]));
		CHKRET(drm_crtc_register(&test_drm,&test_crtc[i]));
		CHKRET(drm_encoder_register(&test_drm,&test_encoder[i]));
		CHKRET(drm_bridge_register(&test_drm,&test_bridge[i]));
		CHKRET(drm_connector_register(&test_drm,&test_connector[i]));
		CHKRET(drm_bridge_attach(&test_encoder[i],&test_bridge[i]));
	}
	if(drm_plane_find_crtc(&test_drm,0)!=&test_plane[0]||
	   drm_plane_find_crtc(&test_drm,1)!=&test_plane[1]||
	   drm_crtc_find_encoder(&test_drm,0)!=&test_crtc[0]||
	   drm_crtc_find_encoder(&test_drm,1)!=&test_crtc[1])RET(EFAULT);
	drm_crtc_handle_vblank(&test_crtc[0]);
	drm_crtc_handle_vblank(&test_crtc[0]);
	if(drm_crtc_vblank_count(&test_crtc[0])!=2||
	   drm_crtc_vblank_count(&test_crtc[1])!=0)RET(EFAULT);
	return 0;
}

static int test_mode_commit(void){
	drm_output output={
		.drm=&test_drm,.plane=&test_plane[0],.crtc=&test_crtc[0],
		.encoder=&test_encoder[0],.connector=&test_connector[0],
		.mode_count=2,
	};
	output.timings[0]=drm_default_modes[0];
	output.timings[1]=drm_default_modes[1];
	mutex_init(&output.commit_lock,"drm-selftest-commit");
	CHKRET(drm_output_commit_mode(&output,0));
	if(!output.active||output.current_mode!=0||!output.crtc->enabled||
	   !output.encoder->enabled)RET(EFAULT);
	CHKRET(drm_output_commit_mode(&output,1));
	if(output.current_mode!=1||state.crtc_enables!=2||
	   state.encoder_enables!=2||state.bridge_pre_enables!=2||
	   state.bridge_enables!=2||state.plane_disables!=1||
	   state.crtc_disables!=1||state.encoder_disables!=1||
	   state.bridge_disables!=1)RET(EFAULT);
	return 0;
}

static int test_links(void){
	fdt tree=NULL;
	of_node node;
	drm_mipi_dsi_host host={.dev=&dsi_dev,.ops=&dsi_ops};
	drm_dp_aux aux={.dev=&dp_dev,.name="test-dp-aux",.ops=&dp_ops};
	drm_dp_link link;
	uint8_t payload[20];
	dsi_dev.of.fdt=&tree,dsi_dev.of.node=7,node=dsi_dev.of;
	CHKRET(drm_mipi_dsi_host_register(&host));
	if(drm_mipi_dsi_host_find(&node)!=&host||
	   host.ops->transfer(&host,0,0,NULL,0,NULL,0)!=0)RET(EFAULT);
	CHKRET(drm_mipi_dsi_host_unregister(&host));
	state.dpcd[0]=0x14,state.dpcd[1]=0x14,state.dpcd[2]=0xc4;
	CHKRET(drm_dp_aux_register(&aux));
	CHKRET(drm_dp_link_probe(&aux,&link));
	if(link.revision!=0x14||link.max_rate_khz!=540000||link.max_lanes!=4||
	   !link.enhanced_framing||!link.tps3_supported)RET(EFAULT);
	memset(payload,0xa5,sizeof(payload));
	CHKRET(drm_dp_dpcd_write(&aux,16,payload,sizeof(payload)));
	memzero(payload,sizeof(payload));
	CHKRET(drm_dp_dpcd_read(&aux,16,payload,sizeof(payload)));
	for(size_t i=0;i<sizeof(payload);i++)if(payload[i]!=0xa5)RET(EFAULT);
	CHKRET(drm_dp_link_configure(&aux,&link,270000,2));
	CHKRET(drm_dp_stream_enable(&aux,&link,&drm_default_modes[0]));
	drm_dp_stream_disable(&aux,&link);
	if(state.dp_transfers!=5||state.dp_configures!=1||
	   state.dp_enables!=1||state.dp_disables!=1)RET(EFAULT);
	CHKRET(drm_dp_aux_unregister(&aux));
	return 0;
}

static void drm_selftest(void){
	int r;
	if(cmdline_lookup("driver_selftest")<0)return;
	memzero(&state,sizeof(state));
	if((r=drm_device_register(&test_drm,&master_dev,"drm-selftest"))!=0||
	   (r=test_objects())!=0||(r=test_mode_commit())!=0||(r=test_links())!=0){
		log_error("DRM/KMS self test failed: %s",strerror(r));
		return;
	}
	if(drm_device_find("drm-selftest")!=&test_drm||
	   drm_device_unregister(&test_drm)!=EBUSY){
		log_error("DRM/KMS registry self test failed");
		return;
	}
	log_info("DRM/KMS self test passed");
}

KERNEL_CONSTRUCTOR(drm_selftest);
