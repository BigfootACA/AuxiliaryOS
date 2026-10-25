/* SPDX-License-Identifier: GPL-2.0 */
#include"../../drivers/soc/phy/qcom/qcom-qmp-combo/qcom-qmp-combo.h"
#include<kernel/tests/selftest.h>

static const qmp_combo_match*qcom_qmp_combo_match(fdt tree,int node,of_match**match){
	const driver*driver=driver_find_by_node(tree,node,match);
	if(!driver||strcmp(driver->id,"qcom-qmp-combo-phy")!=0||!*match)return NULL;
	return (*match)->data;
}

static int qcom_qmp_combo_run(
	uint8_t*storage,size_t size,unsigned*passed,unsigned*failed,bool quiet
){
	fdt tree=storage;
	of_match *canoe_match=NULL,*mainline_match=NULL,*generic_match=NULL;
	const qmp_combo_match *generic,*canoe,*mainline;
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
		int mainline_node,generic_node;
		if(fdt_add_subnode(tree,0,"phy@2")<0||fdt_add_subnode(tree,0,"phy@3")<0){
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
		mainline_node=fdt_path_offset(tree,"/phy@2");
		generic_node=fdt_path_offset(tree,"/phy@3");
		if(mainline_node<0||generic_node<0){
			check(false,"locate QMP combo comparison fixtures");
			goto done;
		}
		mainline=qcom_qmp_combo_match(tree,mainline_node,&mainline_match);
		generic=qcom_qmp_combo_match(tree,generic_node,&generic_match);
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
	}
done:
	log_info("=== Qualcomm QMP combo PHY self test: %u passed, %u failed ===",*passed,*failed);
	#undef check
	return *failed?EIO:0;
}

static int qcom_qmp_combo_selftest(void){
	static bool ran;
	static int result;
	uint8_t storage[1024],broken[4];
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
