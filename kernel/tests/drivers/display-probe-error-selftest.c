/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Probe failures must escape the bind wrapper after teardown succeeds. */

#define TAG "display-probe-error-test"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<libfdt.h>
#include<kernel/core/driver.h>
#include<kernel/core/irq.h>
#include<kernel/core/log.h>
#include<kernel/soc/phy.h>
#include<kernel/tests/selftest.h>
#include<kernel/interaction/display/display.h>
#include"../../drivers/interaction/display/bridge/dw-hdmi.h"
#include"../../drivers/interaction/display/bridge/dw-hdmi-qp.h"
#include"../../drivers/interaction/display/bridge/dw-mipi-dsi.h"

#define PROBE_TEST_IRQ 15U
#define PROBE_TEST_FDT_SIZE 4096U
#define PROBE_TEST_HDMI_PHY_STAT0 0x3004U
#define PROBE_TEST_HDMI_PHY_HPD BIT(1)

typedef struct probe_test_fixture{
	device master;
	device dev;
	display_pipeline pipeline;
	display_plane plane;
	display_crtc crtc;
	display_output output;
	phy lane;
	phy* lanes[1];
	phy_provider provider;
	fdt tree;
	uint8_t registers[0x10000];
}probe_test_fixture;

static driver probe_test_display_driver={
	.id="display-probe-error-display",
	.name="Display probe error test display",
	.type=DRIVER_DISPLAY,
};

static int probe_test_plane_commit(
	display_plane*plane,display_crtc*crtc,const display_timing*mode,
	const display_layer_view*layers,size_t count
){
	(void)plane,(void)crtc,(void)mode,(void)layers,(void)count;
	return 0;
}

static void probe_test_plane_disable(display_plane*plane,display_crtc*crtc){
	(void)plane,(void)crtc;
}

static const display_plane_ops probe_test_plane_ops={
	.commit=probe_test_plane_commit,
	.disable=probe_test_plane_disable,
};

static int probe_test_crtc_enable(display_crtc*crtc,const display_timing*mode){
	(void)crtc,(void)mode;
	return 0;
}

static void probe_test_crtc_disable(display_crtc*crtc){
	(void)crtc;
}

static const display_crtc_ops probe_test_crtc_ops={
	.atomic_enable=probe_test_crtc_enable,
	.atomic_disable=probe_test_crtc_disable,
};

static int probe_test_phy_init(phy*lane){(void)lane;return 0;}
static void probe_test_phy_exit(phy*lane){(void)lane;}
static int probe_test_phy_power_on(phy*lane){(void)lane;return 0;}
static void probe_test_phy_power_off(phy*lane){(void)lane;}
static int probe_test_phy_set_mode(phy*lane,phy_mode mode,unsigned submode){
	(void)lane,(void)mode,(void)submode;
	return 0;
}
static int probe_test_phy_configure(phy*lane,const void*options){
	(void)lane,(void)options;
	return 0;
}

static const phy_ops probe_test_phy_ops={
	.init=probe_test_phy_init,
	.exit=probe_test_phy_exit,
	.power_on=probe_test_phy_power_on,
	.power_off=probe_test_phy_power_off,
	.set_mode=probe_test_phy_set_mode,
	.configure=probe_test_phy_configure,
};

static int probe_test_hdmi_enable(void*private,const display_timing*timing){
	(void)private,(void)timing;
	return EIO;
}

static int probe_test_dsi_enable(
	void*private,const display_timing*timing,uint32_t format
){
	(void)private,(void)timing,(void)format;
	return EIO;
}

static int probe_test_dsi_phy_init(void*private){(void)private;return 0;}
static void probe_test_dsi_phy_exit(void*private){(void)private;}
static int probe_test_dsi_phy_power_on(void*private){(void)private;return 0;}
static void probe_test_dsi_phy_power_off(void*private){(void)private;}

static int probe_test_dsi_get_lane_mbps(
	void*private,const display_timing*timing,uint32_t mode_flags,
	unsigned lanes,uint32_t format,unsigned*lane_mbps
){
	(void)private,(void)timing,(void)mode_flags,(void)lanes,(void)format;
	*lane_mbps=500U;
	return 0;
}

static int probe_test_dsi_get_timing(
	void*private,unsigned lane_mbps,dw_mipi_dsi_dphy_timing*timing
){
	(void)private,(void)lane_mbps;
	*timing=(dw_mipi_dsi_dphy_timing){
		.data_hs2lp=1,.data_lp2hs=1,.clk_hs2lp=1,.clk_lp2hs=1,
	};
	return 0;
}

static const dw_mipi_dsi_phy_ops probe_test_dsi_phy_ops={
	.init=probe_test_dsi_phy_init,
	.exit=probe_test_dsi_phy_exit,
	.power_on=probe_test_dsi_phy_power_on,
	.power_off=probe_test_dsi_phy_power_off,
	.get_lane_mbps=probe_test_dsi_get_lane_mbps,
	.get_timing=probe_test_dsi_get_timing,
};

static bool probe_test_make_panel_tree(probe_test_fixture*fixture){
	void*tree=malloc(PROBE_TEST_FDT_SIZE);
	if(!tree)return false;
	memzero(tree,PROBE_TEST_FDT_SIZE);
	if(fdt_create(tree,PROBE_TEST_FDT_SIZE)<0)goto fail;
	if(fdt_finish_reservemap(tree)<0)goto fail;
	if(fdt_begin_node(tree,"")<0)goto fail;
	if(fdt_begin_node(tree,"panel")<0)goto fail;
	if(fdt_begin_node(tree,"panel-timing")<0)goto fail;
	if(fdt_end_node(tree)<0)goto fail;
	if(fdt_end_node(tree)<0)goto fail;
	if(fdt_end_node(tree)<0)goto fail;
	if(fdt_finish(tree)<0)goto fail;
	fixture->tree=tree;
	fixture->dev.of.fdt=&fixture->tree;
	fixture->dev.of.node=0;
	return true;
fail:
	free(tree);
	return false;
}

static bool probe_test_fixture_init(
	probe_test_fixture*fixture,const char*master_id,const char*dev_id
){
	memzero(fixture,sizeof(*fixture));
	strlcpy(fixture->master.id,master_id,sizeof(fixture->master.id));
	strlcpy(fixture->dev.id,dev_id,sizeof(fixture->dev.id));
	fixture->master.status=DEVICE_STARTED;
	fixture->dev.driver=&probe_test_display_driver;
	fixture->dev.data=&fixture->output;
	fixture->lane.ops=&probe_test_phy_ops;
	fixture->lanes[0]=&fixture->lane;
	fixture->provider=(phy_provider){
		.dev=&fixture->master,
		.phys=fixture->lanes,
		.count=1,
	};
	if(phy_provider_register(&fixture->provider))return false;
	fixture->plane=(display_plane){
		.dev=&fixture->dev,
		.ops=&probe_test_plane_ops,
	};
	fixture->crtc=(display_crtc){
		.dev=&fixture->dev,
		.ops=&probe_test_crtc_ops,
		.primary=&fixture->plane,
	};
	if(display_pipeline_init(&fixture->pipeline,&fixture->master,dev_id))goto fail;
	if(display_plane_register(&fixture->pipeline,&fixture->plane))goto fail_pipeline;
	if(display_crtc_register(&fixture->pipeline,&fixture->crtc))goto fail_plane;
	if(!probe_test_make_panel_tree(fixture))goto fail_crtc;
	return true;
fail_crtc:
	(void)display_crtc_unregister(&fixture->crtc);
fail_plane:
	(void)display_plane_unregister(&fixture->plane);
fail_pipeline:
	(void)display_pipeline_deinit(&fixture->pipeline);
fail:
	(void)phy_provider_unregister(&fixture->provider);
	return false;
}

static void probe_test_fixture_deinit(probe_test_fixture*fixture){
	(void)display_crtc_unregister(&fixture->crtc);
	(void)display_plane_unregister(&fixture->plane);
	(void)display_pipeline_deinit(&fixture->pipeline);
	(void)phy_provider_unregister(&fixture->provider);
	free(fixture->tree);
	fixture->tree=NULL;
}

static bool probe_test_clean(bool good,const char*message){
	if(!good)log_error("FAIL: %s",message);
	return good;
}

static bool probe_test_hdmi(void){
	probe_test_fixture*fixture=malloc(sizeof(*fixture));
	dw_hdmi_plat_data data={
		.enable=probe_test_hdmi_enable,
	};
	dw_hdmi*controller=(void*)(uintptr_t)1;
	bool ok;
	int r;
	if(!probe_test_clean(fixture!=NULL,"allocate the HDMI probe fixture"))return false;
	if(!probe_test_clean(
		probe_test_fixture_init(fixture,"dw-hdmi-probe-master","dw-hdmi-probe"),
		"initialize the HDMI probe fixture"
	)){
		free(fixture);
		return false;
	}
	data.hdmi_phy=&fixture->lane;
	fixture->registers[PROBE_TEST_HDMI_PHY_STAT0]=PROBE_TEST_HDMI_PHY_HPD;
	r=dw_hdmi_bind(
		&controller,&fixture->output,&fixture->dev,
		fixture->registers,sizeof(fixture->registers),PROBE_TEST_IRQ,
		&fixture->pipeline,&fixture->plane,&fixture->crtc,&data
	);
	ok=probe_test_clean(
		r==EIO&&!controller&&!fixture->output.pipeline&&
		!fixture->output.registered&&!fixture->output.scanout,
		"a failed HDMI probe reports its probe error after successful cleanup"
	);
	probe_test_fixture_deinit(fixture);
	free(fixture);
	return ok;
}

static bool probe_test_hdmi_qp(void){
	probe_test_fixture*fixture=malloc(sizeof(*fixture));
	dw_hdmi_qp_plat_data data={
		.no_hpd=true,
		.enable=probe_test_hdmi_enable,
	};
	dw_hdmi_qp*controller=(void*)(uintptr_t)1;
	bool ok;
	int r;
	if(!probe_test_clean(fixture!=NULL,"allocate the HDMI-QP probe fixture"))return false;
	if(!probe_test_clean(
		probe_test_fixture_init(fixture,"dw-hdmi-qp-probe-master","dw-hdmi-qp-probe"),
		"initialize the HDMI-QP probe fixture"
	)){
		free(fixture);
		return false;
	}
	data.hdmi_phy=&fixture->lane;
	r=dw_hdmi_qp_bind(
		&controller,&fixture->output,&fixture->dev,
		fixture->registers,sizeof(fixture->registers),PROBE_TEST_IRQ,
		&fixture->pipeline,&fixture->plane,&fixture->crtc,&data
	);
	ok=probe_test_clean(
		r==EIO&&!controller&&!fixture->output.pipeline&&
		!fixture->output.registered&&!fixture->output.scanout,
		"a failed HDMI-QP probe reports its probe error after successful cleanup"
	);
	probe_test_fixture_deinit(fixture);
	free(fixture);
	return ok;
}

static bool probe_test_mipi_dsi(void){
	probe_test_fixture*fixture=malloc(sizeof(*fixture));
	dw_mipi_dsi_plat_data data={
		.max_data_lanes=4,
		.phy_ops=&probe_test_dsi_phy_ops,
		.enable=probe_test_dsi_enable,
	};
	dw_mipi_dsi*controller=(void*)(uintptr_t)1;
	bool ok;
	int r;
	if(!probe_test_clean(fixture!=NULL,"allocate the MIPI-DSI probe fixture"))return false;
	if(!probe_test_clean(
		probe_test_fixture_init(fixture,"dw-mipi-dsi-probe-master","dw-mipi-dsi-probe"),
		"initialize the MIPI-DSI probe fixture"
	)){
		free(fixture);
		return false;
	}
	r=dw_mipi_dsi_bind(
		&controller,&fixture->output,&fixture->dev,
		fixture->registers,sizeof(fixture->registers),
		&fixture->pipeline,&fixture->plane,&fixture->crtc,&data
	);
	ok=probe_test_clean(
		r==EIO&&!controller&&!fixture->output.pipeline&&
		!fixture->output.registered&&!fixture->output.scanout,
		"a failed MIPI-DSI probe reports its probe error after successful cleanup"
	);
	probe_test_fixture_deinit(fixture);
	free(fixture);
	return ok;
}

static int display_probe_error_selftest(void){
	unsigned failed=0;
	if(!probe_test_hdmi())failed++;
	if(!probe_test_hdmi_qp())failed++;
	if(!probe_test_mipi_dsi())failed++;
	log_info("display probe error self test: %u failed",failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(
	display_probe_error,"display-probe-error",
	"display bind probe error preservation",
	display_probe_error_selftest,SELFTEST_DEFAULT
);
