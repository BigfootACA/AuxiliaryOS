/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"../../drivers/connections/pinctrl/qcom/qcom-msm/msm-pinctrl-private.h"
#undef PINCTRL_PIN
#include"../../drivers/connections/pinctrl/qcom/qcom-lpass-lpi-data.h"
#include<kernel/core/driver.h>
#include<kernel/connections/pinctrl.h>
#include<kernel/core/log.h>
#include<kernel/tests/selftest.h>
#include<kernel/fs/filesystem.h>
#include<kernel/mm/memory.h>
#include<limits.h>
#include<string.h>
#include<libfdt.h>

extern int qcom_lpi_fixture(fdt tree,int node,of_match*match);

static const char*function_name(const struct msm_pinctrl_soc_data*soc,unsigned function){
	return function<soc->nfunctions?soc->functions[function].name:NULL;
}

static unsigned find_function(const struct msm_pinctrl_soc_data*soc,const char*name){
	for(unsigned function=0;function<soc->nfunctions;function++)
		if(soc->functions[function].name&&strcmp(soc->functions[function].name,name)==0)return function;
	return UINT_MAX;
}

static bool group_in_function(const struct pinfunction*function,const char*name){
	for(unsigned i=0;i<function->ngroups;i++)
		if(strcmp(function->groups[i],name)==0)return true;
	return false;
}

static bool gpio_layout_valid(const struct msm_pinctrl_soc_data*soc,int target_bit){
	unsigned groups=0;
	for(unsigned gpio=0;gpio<soc->ngpios;gpio++){
		const struct msm_pingroup*g=&soc->groups[gpio];
		if(!g->funcs)continue;
		groups++;
		if(g->in_bit!=0||g->out_bit!=1||
			g->intr_enable_bit!=0||g->intr_status_bit!=0||
			g->intr_target_bit!=target_bit||g->intr_target_kpss_val!=3||
			g->intr_raw_status_bit!=4||g->intr_polarity_bit!=1||
			g->intr_detection_bit!=2||g->intr_detection_width!=2)return false;
	}
	return groups>0;
}

static const struct msm_gpio_wakeirq_map*wake_map(const struct msm_pinctrl_soc_data*soc,unsigned gpio){
	for(unsigned index=0;index<soc->nwakeirq_map;index++)
		if(soc->wakeirq_map[index].gpio==gpio)return &soc->wakeirq_map[index];
	return NULL;
}

/*
 * Mainline's special-pad groups address selectors past ngpios, so the
 * descriptors must cover them for the common controller to accept them.
 */
static bool special_pads_addressable(const struct msm_pinctrl_soc_data *soc,
				     unsigned int first, unsigned int last)
{
	unsigned int pin;

	for (pin = first; pin <= last; pin++)
		if (pin >= soc->npins || soc->pins[pin].number != pin ||
		    !soc->groups[pin].grp.npins ||
		    soc->groups[pin].grp.pins[0] != pin)
			return false;
	return true;
}

static bool fixture_known_upstream_state(const struct msm_pinctrl_soc_data*soc,of_node*node){
	const char*name=fdt_get_name(of_node_get_fdt(node),node->node,NULL);
	/*
	 * Mainline maps qup2_se0_l2_mira only on gpio58, but applies it to
	 * gpio56-58 in this state. Linux cannot mux that state either.
	 * MSM8998 names gpio45-48 blsp1-spi3 but selects blsp_spi2 there.
	 * SDM845 selects qup0 for gpio51 in uart12, where only qup12 exists.
	 * Eliza's spi2, i2c7/spi7 and i2c11/spi11 states select the whole SE
	 * on gpio54-55, gpio80-81 and gpio79/97, where the table (mainline and
	 * downstream tables alike) only muxes that SE's mira lanes.
	 */
	return name&&((soc==&qcom_sm8550_pinctrl&&!strcmp(name,"qup-spi8-data-clk-state"))||
		(soc==&qcom_msm8998_pinctrl&&!strcmp(name,"blsp1-spi3-default-state"))||
		(soc==&qcom_sdm845_pinctrl&&!strcmp(name,"qup-uart12-default-state"))||
		(soc==&qcom_eliza_pinctrl&&(!strcmp(name,"qup-spi2-cs-state")||
			!strcmp(name,"qup-spi2-data-clk-state")||
			!strcmp(name,"qup-i2c7-data-clk-state")||
			!strcmp(name,"qup-spi7-data-clk-state")||
			!strcmp(name,"qup-i2c11-data-clk-state")||
			!strcmp(name,"qup-spi11-data-clk-state"))));
}

static int fixture_states(msm_pinctrl*p,of_node*node,unsigned*states){
	fdt tree=of_node_get_fdt(node);
	if(fixture_known_upstream_state(p->soc,node)){
		log_debug("TLMM fixture skips inconsistent upstream state %s",
			fdt_get_name(tree,node->node,NULL));
		return 0;
	}
	if(fdt_getprop(tree,node->node,"pins",NULL)||fdt_getprop(tree,node->node,"groups",NULL)){
		int r=msm_apply_dt_leaf(p,node);
		if(r){
			log_error("TLMM fixture %s: %s: %d",p->dev->id,fdt_get_name(tree,node->node,NULL),r);
			return r;
		}
		(*states)++;
	}
	for(int child=fdt_first_subnode(tree,node->node);child>=0;child=fdt_next_subnode(tree,child)){
		of_node sub={.fdt=node->fdt,.node=child};
		int r=fixture_states(p,&sub,states);
		if(r)return r;
	}
	return 0;
}

static int fixture_controller(fdt tree,int node,of_match*match,unsigned*states){
	msm_pinctrl*p=zalloc(sizeof(*p));
	device dev={.id="tlmm-fixture",.of={.fdt=&tree,.node=node}};
	int r=ENOMEM;
	if(!p)return r;
	p->dev=&dev,p->soc=match->data,p->nbases=p->soc->ntiles?:1;
	if(p->nbases>MSM_TLMM_MAX_TILES){r=EINVAL;goto done;}
	spinlock_init(&p->lock);
	for(unsigned tile=0;tile<p->nbases;tile++){
		uint64_t base,size;
		int index=p->soc->ntiles?fdt_stringlist_search(tree,node,"reg-names",p->soc->tiles[tile]):0;
		if(index<0){r=ENODEV;goto done;}
		if((r=of_address_to_resource(&dev.of,index,&base,&size)))goto done;
		if(size<=p->soc->reg_base||size-p->soc->reg_base>32U*1024*1024){r=ERANGE;goto done;}
		p->sizes[tile]=size-p->soc->reg_base;
		if(!(p->bases[tile]=zalloc(p->sizes[tile]))){r=ENOMEM;goto done;}
	}
	for(unsigned i=0;i<p->soc->ngroups;i++){
		const struct msm_pingroup*g=&p->soc->groups[i];
		if(!g->grp.npins)continue;
		if(!msm_reg_fits(p,g,g->ctl_reg)||
			((g->in_bit>=0||g->out_bit>=0)&&!msm_reg_fits(p,g,g->io_reg))||
			(msm_irq_capable(g)&&(!msm_reg_fits(p,g,g->intr_cfg_reg)||
			!msm_reg_fits(p,g,g->intr_status_reg)||!msm_reg_fits(p,g,msm_intr_target_reg(g))))){
			log_error("TLMM fixture register outside DT resource: %s",g->grp.name);
			r=ERANGE;
			goto done;
		}
	}
	if((r=msm_build_derived_functions(p)))goto done;
	r=fixture_states(p,&dev.of,states);
done:
	if(r)log_error("TLMM fixture %s: %d",fdt_get_name(tree,node,NULL),r);
	if(p->derived_functions){
		for(unsigned i=0;i<p->soc->nfunctions;i++)
			if(p->derived_functions[i].flags&PINFUNCTION_FLAG_DERIVED)
				free((void*)p->derived_functions[i].groups);
		free(p->derived_functions);
	}
	for(unsigned tile=0;tile<p->nbases&&tile<MSM_TLMM_MAX_TILES;tile++)free(p->bases[tile]);
	free(p);
	return r;
}

static int fixture_external(void){
	file*source=NULL;
	void*data=NULL;
	size_t size=0;
	unsigned controllers=0,states=0;
	int r=file_open(NULL,&source,"/tests/tlmm.dtb",FILE_READ);
	if(r==ENOENT)return 0;
	if(r)return r;
	r=file_read_all(source,&data,&size);
	file_unref(source);
	if(r)return r;
	fdt tree=data;
	if(size<sizeof(struct fdt_header)||fdt_check_header(tree)||fdt_totalsize(tree)>size){r=EINVAL;goto done;}
	for(int node=fdt_next_node(tree,-1,NULL);node>=0;node=fdt_next_node(tree,node,NULL)){
		int count=fdt_stringlist_count(tree,node,"compatible");
		for(int i=0;i<count;i++){
			int length;
			const char*compatible=fdt_stringlist_get(tree,node,"compatible",i,&length);
			of_match*match=NULL;
			const driver*drv=driver_find_by_compatible(compatible,length,&match);
			if(!drv)continue;
			if(strcmp(drv->id,"qcom-msm-pinctrl")&&strcmp(drv->id,"qcom-lpass-lpi-pinctrl"))continue;
			if(!match||!match->data){r=ENODEV;goto done;}
			if(!strcmp(drv->id,"qcom-msm-pinctrl"))r=fixture_controller(tree,node,match,&states);
			else r=qcom_lpi_fixture(tree,node,match);
			if(r){
				log_error("external DT %s: %d",compatible,r);
				goto done;
			}
			controllers++;
			break;
		}
	}
	if(!controllers)r=ENODEV;
	log_debug("Qualcomm pinctrl external DT: %u controllers, %u states applied, result %d",controllers,states,r);
done:
	mm_mem_free(data);
	return r;
}

typedef struct cdc_pin_fixture{
	uint32_t storage[512];
	fdt tree;
	device pins_dev;
	pinctrl_dev*pins;
	unsigned applied_mask;
}cdc_pin_fixture;

static int cdc_pin_state_apply(pinctrl_dev*pins,of_node*node){
	cdc_pin_fixture*f=pinctrl_get_drvdata(pins);
	uint32_t id=0;
	int r=of_read_u32(node,"test-state",&id);
	if(r)return r;
	if(id<32U)f->applied_mask|=BIT(id);
	return 0;
}

static const pinctrl_ops cdc_pin_ops={.dt_node_apply=cdc_pin_state_apply};
static const pinctrl_desc cdc_pin_desc={.name="qcom-cdc-pinctrl-selftest",.ops=&cdc_pin_ops};

static int cdc_pinctrl_add_consumer(fdt tree,const char*name){
	const char names[]="aud_active\0aud_sleep";
	int node=fdt_add_subnode(tree,0,name);
	if(node<0)return EIO;
	if(fdt_setprop_string(tree,node,"compatible","qcom,msm-cdc-pinctrl"))return EIO;
	if(fdt_setprop(tree,node,"pinctrl-names",names,sizeof(names)))return EIO;
	if(fdt_setprop_u32(tree,node,"pinctrl-0",1)||fdt_setprop_u32(tree,node,"pinctrl-1",2))return EIO;
	return 0;
}

static void cdc_mi2s_pinctrl_cases(unsigned*passed,unsigned*failed){
	#define check(cond,msg) do{if(cond)(*passed)++;else{(*failed)++;log_error("FAIL: %s",msg);}}while(0)
	cdc_pin_fixture*f=zalloc(sizeof(*f));
	of_match*match=NULL;
	const driver*drv;
	int pins_off,st_active,st_sleep;

	if(!f){
		check(false,"allocate cdc-pinctrl fixture");
		return;
	}
	f->tree=f->storage;
	if(fdt_create_empty_tree(f->tree,sizeof(f->storage))||
	   (pins_off=fdt_add_subnode(f->tree,0,"pins"))<0||
	   (st_active=fdt_add_subnode(f->tree,pins_off,"aud_active"))<0||
	   fdt_setprop_u32(f->tree,st_active,"phandle",1)||
	   fdt_setprop_u32(f->tree,st_active,"test-state",1)||
	   (st_sleep=fdt_add_subnode(f->tree,pins_off,"aud_sleep"))<0||
	   fdt_setprop_u32(f->tree,st_sleep,"phandle",2)||
	   fdt_setprop_u32(f->tree,st_sleep,"test-state",2)||
	   cdc_pinctrl_add_consumer(f->tree,"sec_mi2s_pinctrl")||
	   cdc_pinctrl_add_consumer(f->tree,"pri_mi2s_pinctrl@0")||
	   cdc_pinctrl_add_consumer(f->tree,"wcd_pinctrl")||
	   fdt_add_subnode(f->tree,0,"tert_mi2s_pinctrl")<0){
		check(false,"build cdc-pinctrl test FDT");
		free(f);
		return;
	}
	if(fdt_setprop_string(f->tree,fdt_path_offset(f->tree,"/tert_mi2s_pinctrl"),
	   "compatible","qcom,msm-cdc-pinctrl")){
		check(false,"set tert_mi2s_pinctrl compatible");
		free(f);
		return;
	}
	f->pins_dev=(device){.id="cdc-pinctrl-test-pins",.of={.fdt=&f->tree,.node=fdt_path_offset(f->tree,"/pins")}};
	f->pins=pinctrl_register_node(&cdc_pin_desc,&f->pins_dev,f,&f->pins_dev.of);
	check(f->pins!=NULL,"register mock pinctrl for qcom-cdc-pinctrl");
	drv=driver_find_by_compatible("qcom,msm-cdc-pinctrl",sizeof("qcom,msm-cdc-pinctrl")-1,&match);
	check(drv!=NULL&&drv->probe!=NULL&&drv->remove!=NULL,"find qcom,msm-cdc-pinctrl driver");
	if(f->pins&&drv&&drv->probe&&drv->remove){
		device sec_dev={.id="sec_mi2s_pinctrl",.of={.fdt=&f->tree,.node=fdt_path_offset(f->tree,"/sec_mi2s_pinctrl")}};
		device pri_dev={.id="pri_mi2s_pinctrl",.of={.fdt=&f->tree,.node=fdt_path_offset(f->tree,"/pri_mi2s_pinctrl@0")}};
		device wcd_dev={.id="wcd_pinctrl",.of={.fdt=&f->tree,.node=fdt_path_offset(f->tree,"/wcd_pinctrl")}};
		device tert_dev={.id="tert_mi2s_pinctrl",.of={.fdt=&f->tree,.node=fdt_path_offset(f->tree,"/tert_mi2s_pinctrl")}};
		f->applied_mask=0;
		check(drv->probe(&sec_dev)==0&&f->applied_mask==BIT(1),
			"apply aud_active on sec_mi2s_pinctrl probe");
		f->applied_mask=0;
		check(drv->remove(&sec_dev)==0&&f->applied_mask==BIT(2),
			"apply aud_sleep on sec_mi2s_pinctrl remove");
		f->applied_mask=0;
		check(drv->probe(&pri_dev)==0&&f->applied_mask==BIT(1),
			"apply aud_active on unit-addressed mi2s_pinctrl probe");
		f->applied_mask=0;
		check(drv->probe(&wcd_dev)==0&&f->applied_mask==0,
			"leave non-MI2S qcom,msm-cdc-pinctrl nodes untouched");
		f->applied_mask=0;
		check(drv->probe(&tert_dev)==0&&f->applied_mask==0,
			"succeed when aud_active state is absent on a MI2S node");
	}
	if(f->pins)(void)pinctrl_unregister(f->pins);
	free(f);
	#undef check
}

static int qcom_pinctrl_selftest(void){
	const struct msm_pinctrl_soc_data*sm8650=&qcom_sm8650_pinctrl;
	const struct msm_pinctrl_soc_data*sm8750=&qcom_sm8750_pinctrl;
	const struct msm_pinctrl_soc_data*mainline=&qcom_kaanapali_pinctrl;
	const struct msm_pinctrl_soc_data*downstream=&qcom_canoe_pinctrl;
	const struct msm_pingroup*group;
	const struct msm_gpio_wakeirq_map*map;
	const struct pinfunction*derived;
	msm_pinctrl*pinctrl=zalloc(sizeof(*pinctrl));
	uint32_t config_dt[128];
	fdt config_tree=(fdt)config_dt;
	msm_dt_config parsed;
	fdt32_t strength=cpu_to_fdt32(2);
	int state;
	const driver*pmic;
	of_match*pmic_match=NULL;
	unsigned passed=0,failed=0,qup2_se7;
	bool membership_consistent=true;
	#define check(c,w) do{ \
		if(c){ \
			passed++; \
			log_debug("pass: %s",w); \
		}else{ \
			failed++; \
			log_error("FAIL: %s",w); \
		} \
	}while(0)
	check(!fixture_external(),"apply supplied Linux DT states to simulated TLMM registers");
	{
		/*
		 * As Linux: a node that names its states without "default" has no
		 * default state, as the downstream bt_peach node does; applying its
		 * pinctrl-0 drove the WCN BT enable. An unnamed pinctrl-0 still is one.
		 */
		uint32_t names_dt[128];
		fdt names_tree=(fdt)names_dt;
		device consumer={0};
		of_node node;
		int n=-1;
		bool built=!fdt_create_empty_tree(names_tree,sizeof(names_dt))&&
			(n=fdt_add_subnode(names_tree,0,"bt"))>=0&&
			!fdt_setprop_string(names_tree,n,"pinctrl-names","bt_uwb_en")&&
			!fdt_setprop(names_tree,n,"pinctrl-0",NULL,0)&&
			(n=fdt_add_subnode(names_tree,0,"plain"))>=0&&
			!fdt_setprop(names_tree,n,"pinctrl-0",NULL,0);
		check(built,"build pinctrl state-name fixtures");
		node=(of_node){.fdt=&names_tree,.node=fdt_path_offset(names_tree,"/bt")};
		check(built&&pinctrl_select_state_from_node(&consumer,&node,"default")==ENOENT,
			"a node naming its states without default has no default state");
		node.node=fdt_path_offset(names_tree,"/plain");
		check(built&&!pinctrl_select_state_from_node(&consumer,&node,"default"),
			"an unnamed pinctrl-0 still serves as the default state");
	}
	check(!fdt_create_empty_tree(config_tree,sizeof(config_dt)),
		"create a device tree for a downstream pin state");
	state=fdt_add_subnode(config_tree,0,"state");
	check(state>=0&&!fdt_setprop_string(config_tree,state,"pins","gpio62"),
		"describe the pins of a downstream pin state");
	(void)fdt_setprop(config_tree,state,"bias-disable",NULL,0);
	(void)fdt_setprop(config_tree,state,"bias-pull-down",NULL,0);
	(void)fdt_setprop(config_tree,state,"output-low",NULL,0);
	(void)fdt_setprop(config_tree,state,"drive-strength",&strength,sizeof(strength));
	check(state>=0&&!msm_parse_dt_config(
		&(of_node){.fdt=&config_tree,.node=state},&parsed
	)&&parsed.pull==MSM_PULL_DOWN&&parsed.direction==3&&parsed.drive==2,
		"a state that names two biases takes the last, as Linux does");
	check(qcom_msm8916_pinctrl.npins==134&&qcom_msm8916_pinctrl.ngpios==122,"describe MSM8916 GPIO and fixed pins");
	check(qcom_msm8916_pinctrl.groups[0].intr_target_kpss_val==4,"route MSM8916 GPIO interrupts to KPSS");
	check(qcom_msm8998_pinctrl.npins==154&&qcom_msm8998_pinctrl.ngpios==150,"describe MSM8998 GPIO and fixed pins");
	check(qcom_msm8998_pinctrl.groups[0].ctl_reg==0x900000,"describe MSM8998 east register window");
	check(qcom_sdm660_pinctrl.ngpios==114&&qcom_sdm660_pinctrl.ntiles==3,"describe SDM660 named TLMM tiles");
	check(qcom_sm8150_pinctrl.npins==179&&qcom_sm8150_pinctrl.ngpios==176,"describe SM8150 TLMM pins");
	check(qcom_sm8150_pinctrl.ntiles==4&&strcmp(qcom_sm8150_pinctrl.tiles[0],"north")==0,"describe SM8150 named TLMM tiles");
	check(qcom_sm8150_pinctrl.wakeirq_map[0].gpio==3&&qcom_sm8150_pinctrl.wakeirq_map[0].wakeirq==31,"map SM8150 GPIO wake IRQ");
	check(strcmp(qcom_sm8150_pinctrl.pins[178].name,"SDC2_DATA")==0,"name SM8150 SDC2 data pin");
	check(qcom_sm8350_pinctrl.npins==207&&qcom_sm8350_pinctrl.ngpios==204,"describe SM8350 TLMM pins");
	check(qcom_sm8350_pinctrl.wakeirq_map[0].gpio==2&&qcom_sm8350_pinctrl.wakeirq_map[0].wakeirq==117,"map SM8350 GPIO wake IRQ");
	check(strcmp(qcom_sm8350_pinctrl.pins[206].name,"SDC2_DATA")==0,"name SM8350 SDC2 data pin");
	check(qcom_sm8450_pinctrl.npins==214&&qcom_sm8450_pinctrl.ngpios==211,"describe SM8450 TLMM pins");
	check(qcom_sm8450_pinctrl.wakeirq_map[0].gpio==2&&qcom_sm8450_pinctrl.wakeirq_map[0].wakeirq==70,"map SM8450 GPIO wake IRQ");
	check(qcom_sm8450_pinctrl.egpio_func==9&&strcmp(qcom_sm8450_pinctrl.pins[213].name,"SDC2_DATA")==0,"describe SM8450 EGPIO and SDC2 data pin");
	check(qcom_sc8180x_pinctrl.npins==194&&qcom_sc8180x_pinctrl.ngpios==191,"describe SC8180X TLMM pins");
	check(qcom_sc8180x_pinctrl.ntiles==3&&strcmp(qcom_sc8180x_pinctrl.tiles[2],"west")==0,"describe SC8180X named TLMM tiles");
	check(qcom_sc8180x_pinctrl.wakeirq_map[0].gpio==3&&qcom_sc8180x_pinctrl.wakeirq_map[0].wakeirq==31,"map SC8180X GPIO wake IRQ");
	check(strcmp(qcom_sc8180x_pinctrl.pins[190].name,"UFS_RESET")==0,"name SC8180X UFS reset pin");
	check(qcom_x1e80100_pinctrl.npins==242&&qcom_x1e80100_pinctrl.ngpios==239,"describe X1E80100 TLMM pins");
	check(qcom_x1e80100_pinctrl.wakeirq_map[0].gpio==0&&qcom_x1e80100_pinctrl.wakeirq_map[0].wakeirq==72,"map X1E80100 GPIO wake IRQ");
	check(qcom_x1e80100_pinctrl.egpio_func==9&&strcmp(qcom_x1e80100_pinctrl.pins[241].name,"SDC2_DATA")==0,"describe X1E80100 EGPIO and SDC2 data pin");
	check(qcom_glymur_pinctrl.npins==254&&qcom_glymur_pinctrl.ngpios==251,"describe Glymur TLMM pins");
	check(qcom_mahua_pinctrl.pins==qcom_glymur_pinctrl.pins&&qcom_mahua_pinctrl.groups==qcom_glymur_pinctrl.groups,"share Mahua TLMM pin data");
	check(wake_map(&qcom_glymur_pinctrl,143)&&!wake_map(&qcom_mahua_pinctrl,143)&&wake_map(&qcom_mahua_pinctrl,155),"separate Glymur and Mahua wake maps");
	check(strcmp(qcom_glymur_pinctrl.pins[250].name,"UFS_RESET")==0&&strcmp(qcom_glymur_pinctrl.pins[253].name,"SDC2_DATA")==0,"name Glymur special pins");
	check(special_pads_addressable(&qcom_glymur_pinctrl, 250, 253),
		"keep Glymur special-pad groups addressable past ngpios");
	check(qcom_lpass_lpi_milos_variant.num_pins==23&&qcom_lpass_lpi_milos_variant.num_groups==23,"describe Milos LPI pins and groups");
	check(qcom_lpass_lpi_milos_variant.num_functions>0&&qcom_lpass_lpi_milos_variant.functions[0].name,"describe Milos LPI functions");
	check(sc7280_variant.num_pins==15&&sc7280_variant.num_groups==15,"describe SC7280 LPI pins and groups");
	check(sc8280xp_variant.num_pins==19&&sc8280xp_variant.num_groups==19,"describe SC8280XP LPI pins and groups");
	check(qcom_milos_pinctrl.npins==171&&qcom_milos_pinctrl.ngpios==168&&qcom_milos_pinctrl.ngroups==171,"describe Milos TLMM pins and groups");
	check(qcom_milos_pinctrl.nfunctions==113,"describe Milos TLMM functions");
	check(qcom_milos_pinctrl.wakeirq_map[0].gpio==0&&qcom_milos_pinctrl.wakeirq_map[0].wakeirq==122,"map Milos GPIO wake IRQ");
	check(qcom_milos_pinctrl.egpio_func==11&&strcmp(qcom_milos_pinctrl.pins[170].name,"SDC2_DATA")==0,"describe Milos EGPIO and SDC2 data pin");
	check(qcom_maili_pinctrl.npins==230&&qcom_maili_pinctrl.ngpios==227&&qcom_maili_pinctrl.ngroups==230,"describe Maili TLMM pins and groups");
	check(qcom_maili_pinctrl.nfunctions==114,"describe Maili TLMM functions");
	check(qcom_maili_pinctrl.wakeirq_map[0].gpio==0&&qcom_maili_pinctrl.wakeirq_map[0].wakeirq==111,"map Maili GPIO wake IRQ");
	check(qcom_maili_pinctrl.egpio_func==11&&strcmp(qcom_maili_pinctrl.pins[229].name,"SDC2_DATA")==0,"describe Maili EGPIO and SDC2 data pin");
	check(qcom_hawi_pinctrl.npins==230&&qcom_hawi_pinctrl.ngpios==227&&qcom_hawi_pinctrl.ngroups==230,"describe Hawi TLMM pins and groups");
	check(qcom_hawi_pinctrl.nfunctions==110,"describe Hawi TLMM functions");
	check(qcom_hawi_pinctrl.wakeirq_map[0].gpio==0&&qcom_hawi_pinctrl.wakeirq_map[0].wakeirq==105,"map Hawi GPIO wake IRQ");
	check(qcom_hawi_pinctrl.egpio_func==11&&strcmp(qcom_hawi_pinctrl.pins[229].name,"SDC2_DATA")==0,"describe Hawi EGPIO and SDC2 data pin");
	check(qcom_eliza_pinctrl.npins==186&&qcom_eliza_pinctrl.ngpios==186&&qcom_eliza_pinctrl.ngroups==186,"describe Eliza TLMM pins and groups");
	check(qcom_eliza_pinctrl.nfunctions==140,"describe Eliza TLMM functions");
	check(qcom_eliza_pinctrl.wakeirq_map[0].gpio==0&&qcom_eliza_pinctrl.wakeirq_map[0].wakeirq==82,"map Eliza GPIO wake IRQ");
	check(strcmp(qcom_eliza_pinctrl.pins[185].name,"UFS_RESET")==0,"name Eliza UFS reset pin");
	check(strcmp(function_name(&qcom_eliza_pinctrl,qcom_eliza_pinctrl.groups[18].funcs[1]),"qup2_se5")==0&&
		strcmp(function_name(&qcom_eliza_pinctrl,qcom_eliza_pinctrl.groups[19].funcs[1]),"qup2_se5")==0,
		"mux Eliza GPIO18 and GPIO19 as QUP2 SE5");
	check(qcom_eliza_downstream_pinctrl.pins==qcom_eliza_pinctrl.pins&&
		qcom_eliza_downstream_pinctrl.groups==qcom_eliza_pinctrl.groups&&
		qcom_eliza_downstream_pinctrl.reg_base==0x100000,"share Eliza TLMM data with the downstream binding");
	check(gpio_layout_valid(&qcom_eliza_pinctrl,8)&&gpio_layout_valid(&qcom_eliza_downstream_pinctrl,8),
		"describe Eliza GPIO output and IRQ fields");
	check(gpio_layout_valid(&qcom_sm8550_pinctrl,5),"describe SM8550 GPIO output and IRQ fields");
	check(gpio_layout_valid(&qcom_sm8550_downstream_pinctrl,5),"describe downstream SM8550 GPIO output and IRQ fields");
	check(gpio_layout_valid(&qcom_sm8550_downstream_pinctrl_v2,5),"describe v2 downstream SM8550 GPIO output and IRQ fields");
	check(gpio_layout_valid(sm8650,8),"describe SM8650 GPIO output and IRQ fields");
	check(gpio_layout_valid(&qcom_sm8650_downstream_pinctrl,8),"describe downstream SM8650 GPIO output and IRQ fields");
	check(gpio_layout_valid(sm8750,8),"describe SM8750 GPIO output and IRQ fields");
	check(gpio_layout_valid(&qcom_sm8750_downstream_pinctrl,8),"describe downstream SM8750 GPIO output and IRQ fields");
	check(sm8650->npins==214&&sm8650->ngpios==211&&sm8650->ngroups==214,"describe SM8650 TLMM pins and groups");
	check(sm8650->egpio_func==10&&sm8650->pins[210].number==210,"describe SM8650 TLMM control layout");
	check(strcmp(sm8650->pins[210].name,"UFS_RESET")==0&&strcmp(sm8650->pins[213].name,"SDC2_DATA")==0,"name SM8650 special pins");
	qup2_se7=find_function(sm8650,"qup2_se7");
	check(qup2_se7!=UINT_MAX,"resolve SM8650 QUP2 SE7 function");
	check(strcmp(function_name(sm8650,sm8650->groups[30].funcs[1]),"qup2_se7")==0,"mux GPIO30 as QUP2 SE7");
	check(strcmp(function_name(sm8650,sm8650->groups[31].funcs[1]),"qup2_se7")==0,"mux GPIO31 as QUP2 SE7");
	check(strcmp(function_name(sm8650,sm8650->groups[0].funcs[10]),"egpio")==0,"select SM8650 EGPIO at mux 10");
	if(pinctrl)pinctrl->soc=sm8650;
	check(pinctrl&&msm_build_derived_functions(pinctrl)==0&&pinctrl->derived_functions,
		"derive SM8650 function membership from the mux tables");
	if(pinctrl&&pinctrl->derived_functions)for(unsigned function=0;function<sm8650->nfunctions;function++){
		unsigned pins=0;
		if(!(sm8650->functions[function].flags&PINFUNCTION_FLAG_DERIVED))continue;
		derived=&pinctrl->derived_functions[function];
		for(unsigned gpio=0;gpio<sm8650->ngroups;gpio++){
			const struct msm_pingroup*g=&sm8650->groups[gpio];
			bool muxed=false;
			for(unsigned position=0;position<g->nfuncs;position++)
				if(g->funcs[position]==function)muxed=true;
			if(muxed)pins++;
			if(muxed!=group_in_function(derived,g->grp.name))
				membership_consistent=false;
		}
		check(derived->ngroups==pins,"derive complete SM8650 function membership");
	}
	check(membership_consistent,"match derived SM8650 membership to every pin mux");
	if(qup2_se7!=UINT_MAX&&pinctrl&&pinctrl->derived_functions)
		check(!group_in_function(&pinctrl->derived_functions[qup2_se7],"gpio0")&&
			group_in_function(&pinctrl->derived_functions[qup2_se7],"gpio30")&&
			group_in_function(&pinctrl->derived_functions[qup2_se7],"gpio31"),
			"advertise only QUP2 SE7 capable SM8650 pins");
	if(pinctrl){
		unsigned lane=UINT_MAX,port_select=UINT_MAX;
		pinctrl->soc=&qcom_eliza_downstream_pinctrl;
		check(!msm_function_by_name(pinctrl,"qup1_se4_l0",&lane)&&
			lane==find_function(&qcom_eliza_pinctrl,"qup1_se4_01")&&
			!msm_function_by_name(pinctrl,"usb0_phy_ps",&port_select)&&
			port_select==find_function(&qcom_eliza_pinctrl,"usb_phy"),
			"resolve downstream Eliza lane and port select functions");
		{
			const struct msm_pinctrl_soc_data*kera=&qcom_eliza_downstream_pinctrl;
			bool resolved=kera->nfunction_aliases==12;
			for(unsigned i=0;i<kera->nfunction_aliases;i++){
				const struct msm_function_alias*alias=&kera->function_aliases[i];
				unsigned function=UINT_MAX;
				if(msm_function_by_name(pinctrl,alias->alias,&function)||
					function==UINT_MAX||function!=find_function(&qcom_eliza_pinctrl,alias->function))
					resolved=false;
			}
			check(resolved,"resolve every downstream Eliza function alias");
		}
		pinctrl->soc=sm8650;
	}
	if(pinctrl&&pinctrl->derived_functions){
		for(unsigned function=0;function<sm8650->nfunctions;function++)
			if(pinctrl->derived_functions[function].flags&PINFUNCTION_FLAG_DERIVED)
				free((void*)pinctrl->derived_functions[function].groups);
		free(pinctrl->derived_functions);
	}
	free(pinctrl);
	map=wake_map(sm8650,31);
	check(map&&map->wakeirq==113,"map SM8650 GPIO31 wake IRQ");
	map=wake_map(sm8650,205);
	check(map&&map->wakeirq==91,"map SM8650 GPIO205 wake IRQ");
	group=&sm8650->groups[210];
	check(strcmp(group->grp.name,"ufs_reset")==0&&group->grp.pins[0]==210&&group->ctl_reg==0xde004U&&group->io_reg==0xdf000U,"describe SM8650 UFS reset pin");
	check(strcmp(sm8650->groups[211].grp.name,"sdc2_clk")==0&&sm8650->groups[211].ctl_reg==0xd6000U&&sm8650->groups[211].pull_bit==14&&sm8650->groups[211].drv_bit==6,"describe SM8650 SDC2 clock pin");
	check(strcmp(sm8650->groups[212].grp.name,"sdc2_cmd")==0&&sm8650->groups[212].pull_bit==11&&sm8650->groups[212].drv_bit==3,"describe SM8650 SDC2 command pin");
	check(strcmp(sm8650->groups[213].grp.name,"sdc2_data")==0&&sm8650->groups[213].pull_bit==9&&sm8650->groups[213].drv_bit==0,"describe SM8650 SDC2 data pin");
	for(unsigned gpio=0;gpio<sm8650->ngpios;gpio++){
		const struct msm_pingroup*g=&sm8650->groups[gpio];
		unsigned function;
		if(!g->funcs)continue;
		check(strcmp(function_name(sm8650,g->funcs[0]),"gpio")==0,"default SM8650 GPIO mux");
		for(unsigned position=0;position<g->nfuncs;position++){
			function=g->funcs[position];
			check(function<=sm8650->nfunctions,"keep SM8650 pin mux in bounds");
			if(function<sm8650->nfunctions)
				check(function_name(sm8650,function)!=NULL,"name SM8650 pin mux");
		}
	}
	check(sm8750->npins==219&&sm8750->ngpios==216&&sm8750->egpio_func==11,"preserve SM8750 TLMM data");
	check(strcmp(function_name(sm8750,sm8750->groups[0].funcs[0]),"gpio")==0,"preserve SM8750 GPIO mux");
	pmic=driver_find_by_compatible("qcom,pm8010-gpio",sizeof("qcom,pm8010-gpio")-1,&pmic_match);
	check(pmic&&pmic_match&&(uintptr_t)pmic_match->data==2,"match the two-pin PM8010 GPIO controller");
	check(mainline->npins==221&&mainline->ngpios==218,"size Kaanapali TLMM pins");
	check(mainline->nfunctions==146&&mainline->ngroups==221,"size Kaanapali TLMM functions and groups");
	check(downstream->pins==mainline->pins&&downstream->groups==mainline->groups,"share Canoe TLMM pin data");
	check(downstream->reg_base==0x100000,"offset Canoe TLMM register window");
	check(strcmp(mainline->pins[217].name,"UFS_RESET")==0,"name Kaanapali UFS reset pin");
	check(strcmp(mainline->pins[218].name,"SDC2_CLK")==0,"name Kaanapali SDC2 clock pin");
	check(mainline->groups[217].grp.pins[0]==217,"map UFS reset group");
	check(mainline->groups[220].grp.pins[0]==220,"map SDC2 data group");
	cdc_mi2s_pinctrl_cases(&passed,&failed);
	log_info("=== Qualcomm pinctrl self test: %u passed, %u failed ===",passed,failed);
	#undef check
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(qcom_pinctrl,"qcom-pinctrl","Qualcomm TLMM data self test",qcom_pinctrl_selftest,SELFTEST_DEFAULT);
