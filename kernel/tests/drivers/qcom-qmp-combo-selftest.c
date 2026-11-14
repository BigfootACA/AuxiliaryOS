/* SPDX-License-Identifier: GPL-2.0 */
#include"../../drivers/soc/phy/qcom/qcom-qmp-combo/qcom-qmp-combo.h"
#include<kernel/core/of.h>
#include"../../drivers/soc/phy/qcom/qcom-qmp-combo/hardware-data.h"
#include"../../drivers/soc/qcom/pmic-glink-altmode/pmic-glink-altmode.h"
#include<kernel/tests/selftest.h>

#define QMP_COMBO_TEST_WINDOW 0x400U

typedef struct qmp_combo_test_mem{
	uint8_t com[0x100];
	uint8_t aon_toggle[0x100];
	uint8_t serdes[QMP_COMBO_TEST_WINDOW];
	uint8_t tx[QMP_COMBO_TEST_WINDOW];
	uint8_t tx2[QMP_COMBO_TEST_WINDOW];
	uint8_t rx[QMP_COMBO_TEST_WINDOW];
	uint8_t rx2[QMP_COMBO_TEST_WINDOW];
	uint8_t pcs[QMP_COMBO_TEST_WINDOW];
	uint8_t pcs_misc[0x100];
	uint8_t pcs_aon[0x100];
	uint8_t pcs_usb[QMP_COMBO_TEST_WINDOW];
	uint8_t dp_serdes[QMP_COMBO_TEST_WINDOW];
	uint8_t dp_tx[QMP_COMBO_TEST_WINDOW];
	uint8_t dp_tx2[QMP_COMBO_TEST_WINDOW];
}qmp_combo_test_mem;

static void qmp_combo_test_regions(struct qmp_combo*qmp,qmp_combo_test_mem*mem){
#define REGION(_field) qmp->_field=(qmp_region){mem->_field,sizeof(mem->_field)}
	REGION(com);REGION(aon_toggle);REGION(serdes);REGION(tx);REGION(tx2);
	REGION(rx);REGION(rx2);REGION(pcs);REGION(pcs_misc);REGION(pcs_aon);
	REGION(pcs_usb);REGION(dp_serdes);REGION(dp_tx);REGION(dp_tx2);
#undef REGION
}

static const qmp_combo_match*qcom_qmp_combo_match(fdt tree,int node,of_match**match){
	const driver*driver=driver_find_by_node(tree,node,match);
	if(!driver||strcmp(driver->id,"qcom-qmp-combo-phy")!=0||!*match)return NULL;
	return (*match)->data;
}

static int qmp_orientation_tree(fdt tree,size_t size,bool legacy){
	const char*const paths[]={
		"/glink","/glink/ucsi","/glink/altmode",
		legacy?"/glink/ucsi/connector":"/glink/connector@1",
		legacy?"/glink/ucsi/connector/port":"/glink/connector@1/port",
		legacy?"/glink/ucsi/connector/port/endpoint":"/glink/connector@1/port/endpoint",
		"/phy","/phy/usb3-phy",
		legacy?"/usb":"/phy/port",
		legacy?"/usb/port":"/phy/port/endpoint",
		legacy?"/usb/port/endpoint":NULL,
		legacy?"/usb/dwc3":NULL,
		legacy?"/usb2-phy":NULL,
	};
	int node;
	if(fdt_create_empty_tree(tree,size))return EINVAL;
	for(unsigned i=0;i<ARRAY_SIZE(paths)&&paths[i];i++){
		const char*name=strrchr(paths[i],'/');
		int parent=name==paths[i]?0:fdt_path_offset_namelen(tree,paths[i],(int)(name-paths[i]));
		if(parent<0||fdt_add_subnode(tree,parent,name+1)<0)return EINVAL;
	}
#define SET(_path,_fn,_name,_val) do{ \
	node=fdt_path_offset(tree,_path); \
	if(node<0||fdt_setprop_##_fn(tree,node,_name,_val))return EINVAL; \
}while(0)
	SET(paths[1],string,"compatible","qcom,ucsi-glink");
	SET(paths[2],string,"compatible","qcom,altmode-glink");
	SET(paths[5],u32,"phandle",1);
	SET(paths[5],u32,"remote-endpoint",2);
	SET(paths[legacy?10:9],u32,"phandle",2);
	SET(paths[legacy?10:9],u32,"remote-endpoint",1);
	if(legacy){
		const fdt32_t phys[]={cpu_to_fdt32(4),cpu_to_fdt32(3)};
		SET(paths[7],u32,"phandle",3);
		SET(paths[12],u32,"phandle",4);
		SET(paths[8],string,"compatible","qcom,dwc-usb3-msm");
		SET(paths[11],string,"compatible","snps,dwc3");
		node=fdt_path_offset(tree,paths[11]);
		if(node<0||fdt_setprop(tree,node,"usb-phy",phys,sizeof(phys)))return EINVAL;
	}else{
		SET(paths[3],string,"compatible","usb-c-connector");
		SET(paths[3],u32,"reg",1);
		node=fdt_path_offset(tree,paths[6]);
		if(node<0||fdt_setprop(tree,node,"orientation-switch",NULL,0))return EINVAL;
	}
#undef SET
	return 0;
}

static void qmp_test_orientation(bool legacy,unsigned*passed,unsigned*failed){
	static uint8_t storage[4096];
	static qmp_combo_test_mem mem;
	static struct qmp_combo qmp;
	static const unsigned int regs[QPHY_LAYOUT_SIZE]={
		[QPHY_PCS_POWER_DOWN_CONTROL]=4,
	};
	static const struct qmp_phy_cfg cfg={.regs=regs};
	fdt tree=storage;
	of_node ports[PMIC_GLINK_MAX_PORTS]={0};
	device pmic={0},provider={0};
	pmic_glink_altmode_port port={.active=true};
	clk_fixed_rate pipe={0};
	clk clock={0};
	const typec_mux_state usb={.mode=TYPEC_STATE_USB};
	const typec_switch_desc desc={
		.set=qmp_combo_typec_switch_set,.driver_data=&qmp,
	};
	typec_switch_dev*sw;
	unsigned index=legacy?0U:1U;
	uint32_t value;
	unsigned generation;
	bool retrain;
	int r;
#define check(c,w) do{ \
	if(c){(*passed)++;log_debug("pass: %s",w);} \
	else{(*failed)++;log_error("FAIL: %s",w);} \
}while(0)
	r=qmp_orientation_tree(tree,sizeof(storage),legacy);
	check(!r,"create Type-C connector and PHY fixture");
	if(r)return;
	pmic.of=(of_node){.fdt=&tree,.node=fdt_path_offset(tree,"/glink")};
	provider.of=(of_node){.fdt=&tree,.node=fdt_path_offset(tree,"/phy")};
	memzero(&qmp,sizeof(qmp));
	memzero(&mem,sizeof(mem));
	qmp.dev=&provider;
	qmp.cfg=&cfg;
	qmp.qmpphy_mode=QMPPHY_MODE_USB3DP;
	qmp.usb_lane.private=&qmp;
	clock.hw=clk_fixed_rate_init(&pipe,"qmp-test-pipe",125000000);
	qmp.pipe_clk=&clock;
	mutex_init(&qmp.lock,"qmp-orientation-test");
	qmp.config_wait=(wait_queue)wait_queue_initiator("qmp-orientation-test");
	qmp_combo_test_regions(&qmp,&mem);
	sw=typec_switch_register(&provider,&desc);
	check(sw,"register the fixture QMP orientation switch");
	if(!sw)return;
	r=pmic_glink_parse_ports(&pmic,ports);
	check(!r&&ports[index].fdt,legacy?"discover nested vendor UCSI connector zero":
		"retain indexed mainline PMIC GLINK connector");
	if(ports[index].fdt)port.typec_switch=pmic_glink_get_switch(&pmic,&ports[index]);
	check(port.typec_switch,legacy?"resolve vendor USB3 PHY through DWC3":
		"resolve mainline orientation switch through graph");
	if(!legacy&&ports[index].fdt){
		port.dp_events=display_dp_event_source_register(&ports[index]);
		check(port.dp_events,"register mainline connector display event source");
		if(!port.dp_events)goto out;
	}
	r=qmp_combo_usb_init(&qmp.usb_lane);
	check(!r,"start common QMP registers before connector orientation");
	if(r)goto out;
	check(!pmic_altmode_configure_port(NULL,&port,&usb,TYPEC_ORIENTATION_NORMAL,0)&&
	      !qmp_combo_apply_usb_config(&qmp.usb_lane,&generation,&retrain)&&
	      !qmp_combo_finish_usb_config(&qmp.usb_lane,true)&&retrain&&
	      !qmp_read(&qmp.com,QPHY_V3_DP_COM_TYPEC_CTRL,&value)&&value==SW_PORTSELECT_MUX,
		"normal PMIC GLINK orientation selects USB3 lane A");
	check(!pmic_altmode_configure_port(NULL,&port,&usb,TYPEC_ORIENTATION_REVERSE,0)&&
	      !qmp_combo_apply_usb_config(&qmp.usb_lane,&generation,&retrain)&&
	      !qmp_combo_finish_usb_config(&qmp.usb_lane,true)&&retrain&&
	      !qmp_read(&qmp.com,QPHY_V3_DP_COM_TYPEC_CTRL,&value)&&
	      value==(SW_PORTSELECT_MUX|SW_PORTSELECT_VAL),
		"reverse PMIC GLINK orientation selects USB3 lane B");
	check(qmp.usb_lane.usb_orientation_generation==2,
		"publish first known and changed orientation for DWC3 reconnect");
	check(!pmic_altmode_configure_port(NULL,&port,&usb,TYPEC_ORIENTATION_REVERSE,0)&&
	      !pmic_altmode_configure_port(NULL,&port,&usb,TYPEC_ORIENTATION_NONE,0)&&
	      !qmp_read(&qmp.com,QPHY_V3_DP_COM_TYPEC_CTRL,&value)&&
	      value==(SW_PORTSELECT_MUX|SW_PORTSELECT_VAL)&&
	      qmp.usb_lane.usb_orientation_generation==2,
		"duplicate and unknown orientation do not publish a reconnect");
	check(!pmic_altmode_configure_port(NULL,&port,&usb,TYPEC_ORIENTATION_NORMAL,0)&&
	      !qmp_combo_apply_usb_config(&qmp.usb_lane,&generation,&retrain)&&
	      !qmp_combo_finish_usb_config(&qmp.usb_lane,true)&&retrain&&
	      !qmp_read(&qmp.com,QPHY_V3_DP_COM_TYPEC_CTRL,&value)&&value==SW_PORTSELECT_MUX&&
	      qmp.usb_lane.usb_orientation_generation==3,
		"reattach in normal orientation restores lane A and notifies DWC3");
	qmp_combo_usb_exit(&qmp.usb_lane);
out:
	if(port.dp_events)display_dp_event_source_unregister(port.dp_events);
	typec_switch_put(port.typec_switch);
	typec_switch_unregister(sw);
#undef check
}

static int qcom_qmp_combo_run(
	uint8_t*storage,size_t size,unsigned*passed,unsigned*failed,bool quiet
){
	fdt tree=storage;
	of_match *canoe_match=NULL,*mainline_match=NULL,*generic_match=NULL,*sm8550_match=NULL;
	const qmp_combo_match *generic,*canoe,*mainline,*sm8550;
	struct qmp_combo qmp={0};
	device dev={0};
	int node,r;
	#define check(c,w) do{ \
		if(c){ \
			(*passed)++; \
			log_debug("pass: %s",w); \
		}else{ \
			(*failed)++; \
			log_error("FAIL: %s",w); \
		} \
	}while(0)
	if(!storage||!size||!passed||!failed)return EINVAL;
	if((r=fdt_create_empty_tree(tree,size))<0){
		if(!quiet)log_error("QMP combo fixture creation failed: %s",fdt_strerror(r));
		return EIO;
	}
	if(fdt_setprop_string(tree,0,"compatible","qcom,canoe")<0||
	   (node=fdt_add_subnode(tree,0,"phy@1"))<0||
	   fdt_setprop_string(tree,node,"compatible","qcom,canoe-qmp-usb3-dp-phy")<0){
		check(false,"create the Canoe QMP combo PHY fixture");
		goto done;
	}
	canoe=qcom_qmp_combo_match(tree,node,&canoe_match);
	check(canoe&&canoe->downstream,"bind the Canoe combo PHY as downstream");
	if(!canoe)goto done;
	dev.of=(of_node){.fdt=&tree,.node=node,.match=canoe_match};
	check(qmp_combo_select_match(&dev,&qmp)==0&&qmp.downstream&&qmp.cfg==canoe->cfg,
		"select downstream parsing and the Canoe configuration");
	{
		int mainline_node,generic_node,sm8550_node;
		if(fdt_add_subnode(tree,0,"phy@2")<0||fdt_add_subnode(tree,0,"phy@3")<0||
		   fdt_add_subnode(tree,0,"phy@6")<0){
			check(false,"create QMP combo comparison fixtures");
			goto done;
		}
		mainline_node=of_path_offset(tree,"/phy@2");
		if(mainline_node<0||
		   fdt_setprop_string(tree,mainline_node,"compatible","qcom,kaanapali-qmp-usb3-dp-phy")<0){
			check(false,"create QMP combo comparison fixtures");
			goto done;
		}
		generic_node=of_path_offset(tree,"/phy@3");
		if(generic_node<0||
		   fdt_setprop_string(tree,generic_node,"compatible","qcom,usb-ssphy-qmp-dp-combo")<0){
			check(false,"create QMP combo comparison fixtures");
			goto done;
		}
		sm8550_node=of_path_offset(tree,"/phy@6");
		if(sm8550_node<0||
		   fdt_setprop_string(tree,sm8550_node,"compatible",
			"qcom,sm8550-qmp-usb3-dp-phy")<0){
			check(false,"create QMP combo comparison fixtures");
			goto done;
		}
		mainline_node=of_path_offset(tree,"/phy@2");
		generic_node=of_path_offset(tree,"/phy@3");
		sm8550_node=of_path_offset(tree,"/phy@6");
		if(mainline_node<0||generic_node<0||sm8550_node<0){
			check(false,"locate QMP combo comparison fixtures");
			goto done;
		}
		mainline=qcom_qmp_combo_match(tree,mainline_node,&mainline_match);
		generic=qcom_qmp_combo_match(tree,generic_node,&generic_match);
		sm8550=qcom_qmp_combo_match(tree,sm8550_node,&sm8550_match);
		check(mainline&&!mainline->downstream&&mainline->cfg==canoe->cfg,
			"share the mainline Kaanapali configuration");
		check(generic&&generic->downstream&&generic->cfg!=canoe->cfg,
			"keep the generic downstream configuration distinct");
		if(!mainline||!generic)goto done;
		dev.of.node=generic_node;
		dev.of.match=generic_match;
		check(qmp_combo_select_match(&dev,&qmp)==0&&qmp.downstream&&qmp.cfg==canoe->cfg,
			"override the generic downstream configuration for the Canoe root");
		check(fdt_setprop_string(tree,0,"compatible","qcom,other")==0&&
			qmp_combo_select_match(&dev,&qmp)==0&&qmp.cfg==generic->cfg,
			"keep the generic configuration fallback");
		check(sm8550&&sm8550->cfg!=generic->cfg,
			"bind the mainline SM8550 configuration");
		if(!sm8550)goto done;
		check(fdt_setprop_string(tree,0,"compatible","qcom,kalama")==0&&
			qmp_combo_select_match(&dev,&qmp)==0&&qmp.cfg==sm8550->cfg,
			"override the generic downstream configuration for the Kalama root");
	}
	{
		static qmp_combo_test_mem mem;
		static struct qmp_combo hardware,dp;
		static const char maili_compat[]=
			"qcom,maili-qmp-usb3-dp-phy\0qcom,hawi-qmp-usb3-dp-phy";
		of_match *hawi_match=NULL,*maili_match=NULL;
		const qmp_combo_match *hawi,*maili;
		const struct qmp_phy_cfg*cfg;
		phy lane={0};
		int hawi_node,maili_node;
		if(fdt_add_subnode(tree,0,"phy@4")<0||fdt_add_subnode(tree,0,"phy@5")<0){
			check(false,"create the Hawi and Maili combo fixtures");
			goto done;
		}
		hawi_node=of_path_offset(tree,"/phy@4");
		if(hawi_node<0||
		   fdt_setprop_string(tree,hawi_node,"compatible","qcom,hawi-qmp-usb3-dp-phy")<0){
			check(false,"set the Hawi combo compatible");
			goto done;
		}
		maili_node=of_path_offset(tree,"/phy@5");
		if(maili_node<0||
		   fdt_setprop(tree,maili_node,"compatible",maili_compat,sizeof(maili_compat))<0){
			check(false,"create the Hawi and Maili combo fixtures");
			goto done;
		}
		hawi_node=of_path_offset(tree,"/phy@4");
		maili_node=of_path_offset(tree,"/phy@5");
		hawi=qcom_qmp_combo_match(tree,hawi_node,&hawi_match);
		maili=qcom_qmp_combo_match(tree,maili_node,&maili_match);
		check(hawi&&!hawi->downstream&&mainline&&hawi->cfg!=mainline->cfg&&
			hawi->cfg->serdes_tbl&&hawi->cfg->serdes_tbl[0].val==0xc0,
			"match Hawi with the v10 configuration");
		check(maili&&hawi&&maili->cfg==hawi->cfg,
			"select the Hawi configuration for the Maili fallback");
		if(!hawi||!maili)goto done;
		cfg=hawi->cfg;
		memzero(&hardware,sizeof(hardware));
		memzero(&dp,sizeof(dp));
		check(cfg->offsets&&cfg->offsets->aon_toggle==0x400&&
			cfg->offsets->usb3_pcs_aon==0x2000,
			"select the v10 offsets and its separate AON toggle window");
		check(cfg->regs[QPHY_AON_TOGGLE_ENABLE]==QPHY_V10_COM_AON_USB3_AON_TOGGLE_ENABLE&&
			cfg->regs[QPHY_DP_AON_TOGGLE_ENABLE]==QPHY_V10_COM_AON_DP_AON_TOGGLE_ENABLE,
			"select the v10 COM AON toggle registers instead of PCS AON");
		memzero(&mem,sizeof(mem));
		hardware.cfg=cfg;
		qmp_combo_test_regions(&hardware,&mem);
		check(qmp_combo_validate(&hardware)==0,
			"validate the v10 USB tables and AON window");
		check(qmp_combo_aon_toggle_region(&hardware)==&hardware.aon_toggle,
			"prefer the v10 AON toggle window over PCS AON");
		hardware.aon_toggle.base=NULL;
		check(qmp_combo_aon_toggle_region(&hardware)==&hardware.pcs_aon,
			"keep the PCS AON fallback for older layouts");
		hardware.aon_toggle.base=mem.aon_toggle;
		mem.aon_toggle[0]=1;
		mem.pcs_aon[0]=0x5a;
		check(qmp_update(qmp_combo_aon_toggle_region(&hardware),
			cfg->regs[QPHY_AON_TOGGLE_ENABLE],1,0)==0&&
			mem.aon_toggle[0]==0&&mem.pcs_aon[0]==0x5a,
			"toggle only the selected AON window");
		hardware.aon_toggle.length=2;
		check(qmp_combo_validate(&hardware)==ERANGE,
			"reject a short v10 AON toggle window");
		hardware.aon_toggle.length=sizeof(mem.aon_toggle);
		hardware.pcs.length=0x100;
		check(qmp_combo_validate(&hardware)==ERANGE,
			"reject a v10 PCS table outside its window");
		hardware.pcs.length=sizeof(mem.pcs);
		memzero(&mem,sizeof(mem));
		check(qmp_write_table(&hardware.serdes,cfg->serdes_tbl,
			(unsigned)cfg->serdes_tbl_num,0xff)==0&&
			mem.serdes[0]==0xc0&&
			mem.serdes[QSERDES_V10_COM_ADDITIONAL_MISC]==0x0c,
			"write the v10 SERDES table");
		check(qmp_write_table(&hardware.tx,cfg->tx_tbl,
			(unsigned)cfg->tx_tbl_num,1)==0&&
			mem.tx[QSERDES_V10_TX_PI_QEC_CTRL]==0x21,
			"apply v10 TX lane 0 overrides");
		check(qmp_write_table(&hardware.tx2,cfg->tx_tbl,
			(unsigned)cfg->tx_tbl_num,2)==0&&
			mem.tx2[QSERDES_V10_TX_PI_QEC_CTRL]==0x05,
			"apply v10 TX lane 1 overrides");
		check(qmp_write_table(&hardware.pcs,cfg->pcs_tbl,
			(unsigned)cfg->pcs_tbl_num,0xff)==0&&
			mem.pcs[QPHY_V10_PCS_EQ_CONFIG5]==0x10,
			"write the v10 PCS table");
		check(qmp_write_table(&hardware.pcs_usb,cfg->pcs_usb_tbl,
			(unsigned)cfg->pcs_usb_tbl_num,0xff)==0&&
			mem.pcs_usb[QPHY_V10_PCS_USB3_RCVR_DTCT_DLY_U3_L]==0x40,
			"write the v10 PCS USB table");
		mutex_init(&dp.lock,"qmp-combo-test");
		dp.cfg=cfg;
		dp.dp_lane_limit=2;
		dp.dp_opts.lanes=1;
		lane.private=&dp;
		check(qmp_combo_dp_power_on(&lane)==ENOTSUP&&!dp.dp_powered,
			"reject DP power-on without v10 DP callbacks");
	}
done:
	qmp_test_orientation(true,passed,failed);
	qmp_test_orientation(false,passed,failed);
	log_info("=== Qualcomm QMP combo PHY self test: %u passed, %u failed ===",*passed,*failed);
	#undef check
	return *failed?EIO:0;
}

static int qcom_qmp_combo_selftest(void){
	static bool ran;
	static int result;
	static uint8_t storage[4096],broken[4];
	unsigned passed=0,failed=0,broken_passed=0,broken_failed=0;
	if(ran)return result;
	ran=true;
	if(!qcom_qmp_combo_run(broken,sizeof(broken),&broken_passed,&broken_failed,true)){
		log_error("QMP combo fixture failure returned success");
		result=EIO;
		return result;
	}
	result=qcom_qmp_combo_run(storage,sizeof(storage),&passed,&failed,false);
	return result;
}

REGISTER_DRIVER_SELFTEST(qcom_qmp_combo,"qcom-qmp-combo","Qualcomm QMP combo PHY self test",qcom_qmp_combo_selftest,SELFTEST_DEFAULT);
