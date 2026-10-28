/* SPDX-License-Identifier: GPL-2.0 */
#include"../../drivers/soc/phy/qcom/qcom-qmp-combo/qcom-qmp-combo.h"
#include"../../drivers/soc/phy/qcom/qcom-qmp-combo/hardware-data.h"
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
		mainline_node=fdt_path_offset(tree,"/phy@2");
		if(mainline_node<0||
		   fdt_setprop_string(tree,mainline_node,"compatible","qcom,kaanapali-qmp-usb3-dp-phy")<0){
			check(false,"create QMP combo comparison fixtures");
			goto done;
		}
		generic_node=fdt_path_offset(tree,"/phy@3");
		if(generic_node<0||
		   fdt_setprop_string(tree,generic_node,"compatible","qcom,usb-ssphy-qmp-dp-combo")<0){
			check(false,"create QMP combo comparison fixtures");
			goto done;
		}
		sm8550_node=fdt_path_offset(tree,"/phy@6");
		if(sm8550_node<0||
		   fdt_setprop_string(tree,sm8550_node,"compatible",
			"qcom,sm8550-qmp-usb3-dp-phy")<0){
			check(false,"create QMP combo comparison fixtures");
			goto done;
		}
		mainline_node=fdt_path_offset(tree,"/phy@2");
		generic_node=fdt_path_offset(tree,"/phy@3");
		sm8550_node=fdt_path_offset(tree,"/phy@6");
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
		hawi_node=fdt_path_offset(tree,"/phy@4");
		if(hawi_node<0||
		   fdt_setprop_string(tree,hawi_node,"compatible","qcom,hawi-qmp-usb3-dp-phy")<0){
			check(false,"set the Hawi combo compatible");
			goto done;
		}
		maili_node=fdt_path_offset(tree,"/phy@5");
		if(maili_node<0||
		   fdt_setprop(tree,maili_node,"compatible",maili_compat,sizeof(maili_compat))<0){
			check(false,"create the Hawi and Maili combo fixtures");
			goto done;
		}
		hawi_node=fdt_path_offset(tree,"/phy@4");
		maili_node=fdt_path_offset(tree,"/phy@5");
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
