/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"../../drivers/soc/clock/qcom/qcom-gcc/core/qcom-gcc-private.h"
#include"../../kexec/devices/device-handoff-private.h"
#include<stdio.h>
#include<kernel/core/of.h>
#include<string.h>
#include<kernel/core/driver.h>
#include<kernel/tests/selftest.h>

typedef struct sm8650_clock_expectation{
	const char*name;
	uint8_t flags;
	uint32_t halt_reg;
}sm8650_clock_expectation;

static const sm8650_clock_expectation sm8650_clock_expectations[]={
	{"gcc_ddrss_gpu_axi_clk",QCOM_CLK_NO_DISABLE,0x71154U},
	{"gcc_gpu_gpll0_clk_src",QCOM_CLK_RATE_PARENT,0U},
	{"gcc_gpu_gpll0_div_clk_src",QCOM_CLK_RATE_PARENT,0U},
};

#define QCOM_GCC_TEST_INPUTS 8U

typedef struct qcom_gcc_parent_fixture{
	uint8_t storage[4096];
	fdt tree;
	unsigned count;
	char hw_names[QCOM_GCC_TEST_INPUTS][24];
	clk_hw hws[QCOM_GCC_TEST_INPUTS];
	clk_hw*slots[QCOM_GCC_TEST_INPUTS];
	clk_provider providers[QCOM_GCC_TEST_INPUTS];
	device devices[QCOM_GCC_TEST_INPUTS];
	int consumer;
	bool hw_registered[QCOM_GCC_TEST_INPUTS];
	bool provider_registered[QCOM_GCC_TEST_INPUTS];
}qcom_gcc_parent_fixture;

static const clk_ops qcom_gcc_test_parent_ops={0};

static bool qcom_prng_log(log_level level,const char*text,size_t length,void*data){
	unsigned*warnings=data;
	(void)length;
	if(level==LOG_WARNING&&strstr(text,"gcc_prng_ahb_clk failed to halt"))(*warnings)++;
	return true;
}

/* One provider per clock-names entry, listed in the order given. */
static bool qcom_gcc_parent_fixture_init(qcom_gcc_parent_fixture*f,const char*const*input_names,unsigned count){
	char names[512];
	size_t names_length=0;
	fdt32_t clocks[QCOM_GCC_TEST_INPUTS];
	if(!f||!count||count>QCOM_GCC_TEST_INPUTS||fdt_create_empty_tree(f->tree,sizeof(f->storage))){
		log_error("FAIL: create GCC parent fixture tree");
		return false;
	}
	f->count=count;
	for(unsigned i=0;i<count;i++){
		size_t length=strlen(input_names[i])+1;
		if(names_length+length>sizeof(names))return false;
		memcpy(names+names_length,input_names[i],length);
		names_length+=length;
		snprintf(f->hw_names[i],sizeof(f->hw_names[i]),"gcc-test-in%u",i);
	}
	for(unsigned i=0;i<count;i++){
		const char*hw_name=f->hw_names[i];
		f->hws[i]=(clk_hw){.name=hw_name,.ops=&qcom_gcc_test_parent_ops};
		f->slots[i]=&f->hws[i];
		f->devices[i]=(device){.status=DEVICE_STARTED};
		strlcpy(f->devices[i].id,hw_name,sizeof(f->devices[i].id));
		clocks[i]=cpu_to_fdt32(0x101U+i);
		int node=fdt_add_subnode(f->tree,0,hw_name);
		if(node<0||fdt_setprop_u32(f->tree,node,"phandle",0x101U+i)<0||
		   fdt_setprop_u32(f->tree,node,"#clock-cells",0)<0){
			log_error("FAIL: build GCC parent provider %u",i);
			return false;
		}
		f->providers[i]=(clk_provider){
			.dev=&f->devices[i],
			.of_fdt=f->tree,
			.clocks=&f->slots[i],
			.num_clocks=1,
			.clock_cells=0,
		};
	}
	if((f->consumer=fdt_add_subnode(f->tree,0,"gcc-test-consumer"))<0||
	   fdt_setprop(f->tree,f->consumer,"clocks",clocks,sizeof(*clocks)*count)<0||
	   fdt_setprop(f->tree,f->consumer,"clock-names",names,names_length)<0){
		log_error("FAIL: build GCC parent consumer");
		return false;
	}
	for(unsigned i=0;i<count;i++){
		int node=of_subnode_offset(f->tree,0,f->hw_names[i]);
		if(node<0||(f->providers[i].of_node=node)<0){
			log_error("FAIL: locate GCC parent provider %u",i);
			return false;
		}
		f->providers[i].of_node_valid=true;
	}
	for(unsigned i=0;i<count;i++){
		if(clk_hw_register(&f->hws[i])){
			log_error("FAIL: register GCC parent clock %u",i);
			return false;
		}
		f->hw_registered[i]=true;
		int r=clk_provider_register(&f->providers[i]);
		if(r){
			log_error("FAIL: register GCC parent provider %u: %s (node %d)",i,strerror(r),
				f->providers[i].of_node);
			return false;
		}
		f->provider_registered[i]=true;
	}
	return true;
}

static void qcom_gcc_parent_fixture_free(qcom_gcc_parent_fixture*f){
	if(!f)return;
	for(unsigned i=f->count;i>0;i--)if(f->provider_registered[i-1]){
		(void)clk_provider_unregister(&f->providers[i-1]);
		f->provider_registered[i-1]=false;
	}
	for(unsigned i=f->count;i>0;i--)if(f->hw_registered[i-1]){
		(void)clk_hw_unregister(&f->hws[i-1]);
		f->hw_registered[i-1]=false;
	}
}

/*
 * Resolve each mainline input through the downstream DT names. The consumer
 * lists each distinct name once, sorted, as the downstream trees do, so the
 * lookup has to go by name rather than by position.
 */
static bool qcom_gcc_parent_mapping_test(const qcom_gcc_binding*binding){
	static const qcom_gcc_parent_desc parents[QCOM_GCC_TEST_INPUTS]={
		{.internal=-1,.input=0},{.internal=-1,.input=1},
		{.internal=-1,.input=2},{.internal=-1,.input=3},
		{.internal=-1,.input=4},{.internal=-1,.input=5},
		{.internal=-1,.input=6},{.internal=-1,.input=7},
	};
	unsigned inputs=binding&&binding->num_input_names<=QCOM_GCC_TEST_INPUTS?binding->num_input_names:0;
	const qcom_gcc_clock_desc desc={.name="gcc-test",.parent_count=inputs};
	const qcom_gcc_profile profile={
		.compatible="gcc-test",.clocks=&desc,.num_clocks=1,
		.parents=parents,.num_parents=inputs,
	};
	const char*names[QCOM_GCC_TEST_INPUTS];
	unsigned expected[QCOM_GCC_TEST_INPUTS],count=0;
	qcom_gcc_parent_fixture*f;
	qcom_gcc_data data={.profile=&profile,.binding=binding};
	clk_hw*resolved[QCOM_GCC_TEST_INPUTS]={0};
	clk*handles[QCOM_GCC_TEST_INPUTS]={0};
	qcom_gcc_clock clock={.parent_hws=resolved,.parent_handles=handles};
	device dev={0};
	bool ok=true;
	if(!inputs)return false;
	for(unsigned i=0;i<inputs;i++){
		const char*name=binding->input_names[i];
		unsigned at=0;
		if(!name)return false;
		while(at<count&&strcmp(names[at],name)<0)at++;
		if(at<count&&!strcmp(names[at],name))continue;
		memmove(&names[at+1],&names[at],sizeof(*names)*(count-at));
		names[at]=name;
		count++;
	}
	for(unsigned i=0;i<inputs;i++)
		for(unsigned at=0;at<count;at++)
			if(!strcmp(names[at],binding->input_names[i]))expected[i]=at;
	if(!(f=zalloc(sizeof(*f))))return false;
	f->tree=f->storage;
	if(!qcom_gcc_parent_fixture_init(f,names,count)){
		log_error("FAIL: build downstream GCC parent fixture");
		ok=false;
		goto done;
	}
	dev.of=(of_node){.fdt=&f->tree,.node=f->consumer};
	data.dev=&dev;
	clock.owner=&data;
	clock.desc=&desc;
	for(unsigned i=0;i<inputs;i++){
		clk_hw*hw=NULL;
		int r=qcom_parent_get(&clock,i,&hw);
		if(r||hw!=&f->hws[expected[i]]){
			log_error("FAIL: resolve downstream GCC parent input %u: %s",i,strerror(r));
			ok=false;
		}
	}
	if(ok)log_debug("pass: resolve downstream GCC parent inputs by mainline enum");
done:
	for(unsigned i=0;i<inputs;i++)clk_put(handles[i]);
	qcom_gcc_parent_fixture_free(f);
	free(f);
	return ok;
}

/* Input 0 exists in the tree but its provider has not probed yet. Input 1
 * is absent. Probing both must not turn the first error into a hard miss. */
static bool qcom_gcc_parent_retry_test(void){
	static const char*const names[]={"xo"};
	static const qcom_gcc_parent_desc parents[]={
		{.internal=-1,.input=0},{.internal=-1,.input=1},
	};
	const qcom_gcc_clock_desc desc={.parent_count=ARRAY_SIZE(parents)};
	const qcom_gcc_profile profile={.parents=parents,.num_parents=ARRAY_SIZE(parents)};
	device dev={0};
	qcom_gcc_data data={.dev=&dev,.profile=&profile};
	clk_hw*resolved[2]={0},*hw=NULL;
	clk*handles[2]={0};
	qcom_gcc_clock clock={.owner=&data,.desc=&desc,.parent_hws=resolved,.parent_handles=handles};
	qcom_gcc_parent_fixture*f=zalloc(sizeof(*f));
	bool ok=false;
	if(!f)return false;
	f->tree=f->storage;
	if(!qcom_gcc_parent_fixture_init(f,names,ARRAY_SIZE(names)))goto done;
	dev.of=(of_node){.fdt=&f->tree,.node=f->consumer};
	if(clk_provider_unregister(&f->providers[0]))goto done;
	f->provider_registered[0]=false;
	if(qcom_parent_get(&clock,0,&hw)!=EPROBE_DEFER||
	   qcom_parent_get(&clock,1,&hw)!=ENOENT||
	   qcom_parent_get(&clock,0,&hw)!=EPROBE_DEFER)goto done;
	if(clk_provider_register(&f->providers[0]))goto done;
	f->provider_registered[0]=true;
	ok=qcom_parent_get(&clock,0,&hw)==0&&hw==&f->hws[0];
done:
	for(unsigned i=0;i<ARRAY_SIZE(handles);i++)clk_put(handles[i]);
	qcom_gcc_parent_fixture_free(f);
	free(f);
	return ok;
}

/* A binding that numbers the power domains its own way sees them in its order. */
static bool qcom_gcc_domain_renumber_test(void){
	static const uint16_t domain_ids[]={2U,65535U,0U,1U};
	static const qcom_gcc_binding binding={
		.compatible="test,gcc",.domain_ids=domain_ids,.num_domain_ids=ARRAY_SIZE(domain_ids),
	};
	static const qcom_gcc_profile profile={.compatible="test,gcc",.num_gdscs=3};
	power_domain domains[3]={0};
	power_domain*slots[3]={&domains[0],&domains[1],&domains[2]};
	qcom_gcc_data data={.profile=&profile,.domain_slots=slots};
	unsigned count=0;
	power_domain**mapped=qcom_gcc_domain_slots(&data,&count);
	bool ok=mapped==slots&&count==3;
	data.binding=&binding;
	mapped=qcom_gcc_domain_slots(&data,&count);
	ok=ok&&mapped&&count==4&&mapped[0]==&domains[2]&&!mapped[1]&&
		mapped[2]==&domains[0]&&mapped[3]==&domains[1];
	free(data.binding_domain_slots);
	return ok;
}

static bool qcom_gcc_taycan_regression_test(void){
	static const qcom_pll_layout expected={
		0x10,0x14,0x18,0x1c,0x00,0x20,0x24,0x28,0x00,
		0x2c,0x30,0x00,0x00,0x00,0x0c,0x04,
	};
	static const qcom_gcc_clock_desc desc={
		.name="gcc-test-taycan",.type=QCOM_CLK_PLL,
		.shift=QCOM_PLL_TYPE_TAYCAN_ELU,.reg=0x100,
	};
	uint32_t regs[128]={0};
	qcom_gcc_bank bank={.base=(uint8_t*)regs,.size=sizeof(regs)};
	qcom_gcc_data data={.banks=&bank,.num_banks=1};
	qcom_gcc_clock clock={.owner=&data,.desc=&desc};
	clk_hw hw={.private=&clock};
	const qcom_pll_layout*layout=qcom_pll_layout_for(QCOM_PLL_TYPE_TAYCAN_ELU);
	uint64_t rate;
	if(!layout||memcmp(layout,&expected,sizeof(expected)))return false;
	if(qcom_pll_user_vote_bit(&desc)!=QCOM_PLL_TAYCAN_VOTE_RUN)return false;
	regs[(desc.reg+layout->l)/sizeof(uint32_t)]=0xabcd0015U;
	regs[(desc.reg+layout->alpha)/sizeof(uint32_t)]=0;
	rate=qcom_clock_ops(QCOM_CLK_PLL)->recalc_rate(&hw,QCOM_PLL_PARENT_RATE);
	return rate==403200000ULL;
}

static bool qcom_gcc_gdsc_handoff_test(void){
	static const qcom_gcc_gdsc_desc desc={
		.name="gcc-handoff-test",.pwrsts=QCOM_GDSC_PWRSTS_ON,
	};
	static const qcom_gcc_profile profile={.hold_boot_handoff=true};
	uint32_t regs[4]={0};
	qcom_gcc_bank bank={.base=(uint8_t*)regs,.size=sizeof(regs)};
	qcom_gcc_data data={.profile=&profile,.banks=&bank,.num_banks=1};
	qcom_gcc_domain gdsc={
		.owner=&data,.desc=&desc,.configured=true,.handoff_hold=true,
	};
	int r;
	gdsc.domain.private=&gdsc;
	r=qcom_gdsc_ops.power_on(&gdsc.domain);
	if(r||gdsc.handoff_hold){
		log_error("FAIL: successful GDSC power-on retained the boot handoff hold");
		return false;
	}
	log_debug("pass: successful GDSC power-on clears the boot handoff hold");
	return true;
}
static uint64_t qcom_gcc_audit_parent_rate(clk_hw*hw,uint64_t parent_rate){
	(void)parent_rate;
	return (uintptr_t)hw->private;
}

static int qcom_gcc_rcg_audit_test(void){
	static const clk_ops parent_ops={.recalc_rate=qcom_gcc_audit_parent_rate};
	static const qcom_gcc_rate rates[]={
		{.rate=900},{.rate=1000},{.rate=1100},
	};
	static const qcom_gcc_parent_desc parents[]={{.config=0},{.config=1}};
	static const qcom_gcc_clock_desc clock_desc={
		.name="rcg-audit",.type=QCOM_CLK_RCG2,.width=8,.shift=8,
		.rate_count=ARRAY_SIZE(rates),.parent_count=ARRAY_SIZE(parents),
	};
	static const qcom_gcc_clock_desc floor_desc={
		.name="rcg-audit-floor",.type=QCOM_CLK_RCG2,
		.flags=QCOM_CLK_RCG_FLOOR,.rate_count=ARRAY_SIZE(rates),
	};
	static const qcom_gcc_clock_desc divider_desc={
		.name="divider-audit",.type=QCOM_CLK_FIXED_DIV,.mask=2,
	};
	static const qcom_gcc_profile profile={
		.rates=rates,.num_rates=ARRAY_SIZE(rates),
		.parents=parents,.num_parents=ARRAY_SIZE(parents),
	};
	clk_hw parent_storage[]={
		{.name="parent-slow",.ops=&parent_ops,.private=(void*)(uintptr_t)100000000ULL},
		{.name="parent-fast",.ops=&parent_ops,.private=(void*)(uintptr_t)200000000ULL},
	};
	clk_hw*parent_hws[]={&parent_storage[0],&parent_storage[1]};
	clk*parent_handles[2]={0};
	uint32_t regs[16]={0};
	qcom_gcc_bank bank={.base=(uint8_t*)regs,.size=sizeof(regs)};
	qcom_gcc_data data={.profile=&profile,.banks=&bank,.num_banks=1};
	qcom_gcc_clock clock={
		.owner=&data,.desc=&clock_desc,.parent_hws=parent_hws,
		.parent_handles=parent_handles,
	};
	uint64_t parent_rate=0;
	unsigned passed=0,failed=0;
	clock.hw.private=&clock;
	#define check(c,w) do{ \
		if(c){ \
			passed++; \
			log_debug("pass: %s",w); \
		}else{ \
			failed++; \
			log_error("FAIL: %s",w); \
		} \
	}while(0)
	clock.desc=&clock_desc;
	check(qcom_rcg_find_rate(&clock,1050)==&rates[2],
		"select the first rate not below the request");
	clock.desc=&floor_desc;
	check(qcom_rcg_find_rate(&clock,1050)==&rates[1],
		"select the highest floor rate not above the request");
	check(qcom_rcg_find_rate(&clock,1)==NULL,
		"keep floor selection empty below the first rate");
	clock.desc=&clock_desc;
	check(qcom_mux_round_rate(&clock.hw,180000000,&parent_rate)==200000000&&
		parent_rate==200000000,"select the nearest mux parent");
	check(qcom_mux_round_rate(&clock.hw,90000000,&parent_rate)==100000000&&
		parent_rate==100000000,"select the slower mux parent when nearer");
	clock.desc=&clock_desc;
	spinlock_init(&data.lock);
	regs[(clock_desc.reg+QCOM_RCG_CFG_REG)/sizeof(uint32_t)]=1U<<8;
	check(qcom_dp_round_rate(&clock.hw,100000000,&parent_rate)==100000000&&
		parent_rate==200000000,"bound the dual-edge divider ratio");
	{
		int64_t over=qcom_dp_round_rate(&clock.hw,300000000,&parent_rate);
		if(over>=0)log_error("dual-edge overflow returned %lld",(long long)over);
		check(over<0,"reject a dual-edge request above its parent");
	}
	check(qcom_gp_round_rate(&clock.hw,100000000,&parent_rate)==100000000,
		"derive a general-purpose divider without overflow");
	clock.desc=&divider_desc;
	check(qcom_fixed_div_round_rate(&clock.hw,UINT64_MAX,&parent_rate)==-ERANGE,
		"reject a fixed divider parent above the signed range");
	#undef check
	log_info("=== Qualcomm GCC RCG audit: %u passed, %u failed ===",
		passed,failed);
	return failed?EIO:0;
}

static int qcom_gcc_sdm845_dispcc_selftest(void){
	static const unsigned expected[41]={
		0,1,2,3,4,5,6,7,
		28,29,30,31,32,33,34,35,36,37,38,
		8,9,10,11,12,13,14,15,16,17,18,
		UINT_MAX,UINT_MAX,
		19,20,21,22,23,24,25,26,27,
	};
	const qcom_gcc_profile*profile;
	clk_hw *clocks;
	clk_hw*hws[39];
	qcom_gcc_data data={0};
	of_match match={"qcom,dispcc-sdm845-v2",&qcom_gcc_sdm845_profiles};
	device dev={0};
	clk_provider provider={0};
	unsigned passed=0,failed=0;
	#define check(c,w) do{ \
		if(c){ \
			passed++; \
			log_debug("pass: %s",w); \
		}else{ \
			failed++; \
			log_error("FAIL: %s",w); \
		} \
	}while(0)
	profile=qcom_gcc_find_compatible_profile(&qcom_gcc_sdm845_profiles,match.compatible);
	check(profile&&strcmp(profile->compatible,"qcom,sdm845-dispcc")==0,"resolve downstream SDM845 v2 DISP_CC profile");
	check(
		qcom_gcc_find_compatible_profile(&qcom_gcc_sdm845_profiles,"qcom,dispcc-sdm845")==profile,
		"resolve downstream SDM845 DISP_CC profile"
	);
	check(
		qcom_gcc_find_compatible_profile(&qcom_gcc_sdm845_profiles,"qcom,sdm845-dispcc")==profile,
		"preserve mainline SDM845 DISP_CC profile"
	);
	check(qcom_gcc_taycan_regression_test(),"preserve Taycan ELU PLL layout, vote, and rate");
	check(qcom_gcc_parent_retry_test(),"preserve deferred GCC parents across a missing input and retry after registration");
	check(qcom_gcc_domain_renumber_test(),"renumber power domains for a binding that numbers its own");
	if(!profile)return EIO;
	clocks = zalloc(ARRAY_SIZE(hws) * sizeof(*clocks));
	if (!clocks)
		return ENOMEM;
	for(unsigned id=0;id<ARRAY_SIZE(hws);id++)hws[id]=&clocks[id];
	data.profile=profile;
	data.hws=hws;
	dev.data=&data;
	dev.of.match=&match;
	provider.dev=&dev;
	provider.clock_cells=1;
	for(unsigned id=0;id<ARRAY_SIZE(expected);id++){
		uint32_t args[]={id};
		clk_hw*translated=qcom_gcc_xlate(&provider,args,ARRAY_SIZE(args));
		if(expected[id]==UINT_MAX)
			check(!translated,"reject unsupported downstream SDM845 DISP_CC clock ID");
		else check(translated==hws[expected[id]],"translate downstream SDM845 DISP_CC clock ID");
	}
	match.compatible="qcom,sdm845-dispcc";
	for(unsigned id=0;id<ARRAY_SIZE(hws);id++){
		uint32_t args[]={id};
		check(qcom_gcc_xlate(&provider,args,ARRAY_SIZE(args))==hws[id],"preserve mainline SDM845 DISP_CC clock ID");
	}
	{
		const qcom_gcc_profile_group*group=&qcom_gcc_kaanapali_profiles;
		const qcom_gcc_profile*kaanapali=qcom_gcc_find_profile(group,"qcom,kaanapali-gcc");
		const qcom_gcc_binding*binding=NULL;
		clk_hw*kaanapali_clocks=NULL;
		clk_hw**kaanapali_hws=NULL;
		qcom_gcc_data kaanapali_data={0};
		device kaanapali_dev={0};
		of_match kaanapali_match={"qcom,kaanapali-gcc",&qcom_gcc_kaanapali_profiles};
		check(kaanapali!=NULL,"resolve mainline Kaanapali GCC profile");
		check(kaanapali&&kaanapali->num_clocks==182&&kaanapali->num_resets==37&&kaanapali->num_gdscs==6,"size Kaanapali GCC profile");
		for(unsigned i=0;i<group->num_bindings;i++)
			if(strcmp(group->bindings[i].compatible,"qcom,canoe-gcc")==0)binding=&group->bindings[i];
		check(binding&&binding->profile==kaanapali,"bind downstream Canoe GCC clocks");
		check(binding&&binding->num_clock_ids==188,"cover downstream Canoe clock IDs");
		check(binding&&qcom_gcc_parent_mapping_test(binding),"resolve downstream Canoe GCC parent inputs");
		if(!kaanapali||!binding)goto kaanapali_done;
		kaanapali_clocks=zalloc(sizeof(*kaanapali_clocks)*kaanapali->num_clocks);
		kaanapali_hws=zalloc(sizeof(*kaanapali_hws)*kaanapali->num_clocks);
		if(!kaanapali_clocks||!kaanapali_hws){failed++;goto kaanapali_done;}
		for(unsigned id=0;id<kaanapali->num_clocks;id++)kaanapali_hws[id]=&kaanapali_clocks[id];
		kaanapali_data.profile=kaanapali;
		kaanapali_data.hws=kaanapali_hws;
		kaanapali_dev.data=&kaanapali_data;
		kaanapali_dev.of.match=&kaanapali_match;
		provider.dev=&kaanapali_dev;
		kaanapali_data.binding=NULL;
		for(unsigned id=0;id<kaanapali->num_clocks;id++){
			uint32_t args[]={id};
			if(qcom_gcc_xlate(&provider,args,ARRAY_SIZE(args))!=kaanapali_hws[id]){
				check(false,"preserve mainline Kaanapali clock ID");
				break;
			}
		}
		kaanapali_data.binding=binding;
		kaanapali_match.compatible="qcom,canoe-gcc";
		{
			static const uint16_t rejected[]={2,14,157,160,163,172};
			uint32_t id0[]={0},id147[]={147},id187[]={187},id188[]={188};
			check(qcom_gcc_xlate(&provider,id0,1)==kaanapali_hws[0],"translate downstream Canoe clock 0");
			for(unsigned i=0;i<ARRAY_SIZE(rejected);i++){
				uint32_t id=rejected[i];
				check(qcom_gcc_xlate(&provider,&id,1)==NULL,"reject every unregistered downstream Canoe clock");
			}
			check(qcom_gcc_xlate(&provider,id147,1)==kaanapali_hws[138],"translate downstream Canoe QUP AHB clock");
			check(qcom_gcc_xlate(&provider,id187,1)==kaanapali_hws[174],"translate downstream Canoe video XO clock");
			check(qcom_gcc_xlate(&provider,id188,1)==NULL,"reject clock past downstream Canoe binding");
		}
kaanapali_done:
		free(kaanapali_hws);
		free(kaanapali_clocks);
	}
	{
		/* Found through the driver, so the check runs before the Eliza tables exist. */
		of_match*eliza_match=NULL,*kera_match=NULL;
		const driver*eliza_driver=driver_find_by_compatible("qcom,eliza-gcc",strlen("qcom,eliza-gcc"),&eliza_match);
		const driver*kera_driver=driver_find_by_compatible("qcom,kera-gcc",strlen("qcom,kera-gcc"),&kera_match);
		const qcom_gcc_profile_group*group=eliza_driver&&eliza_match?eliza_match->data:NULL;
		const qcom_gcc_profile*eliza=group?qcom_gcc_find_profile(group,"qcom,eliza-gcc"):NULL;
		const qcom_gcc_binding*kera=NULL;
		clk_hw*eliza_clocks=NULL;
		clk_hw**eliza_hws=NULL;
		power_domain*eliza_domains=NULL;
		power_domain**eliza_slots=NULL;
		check(eliza!=NULL,"resolve the mainline Eliza GCC profile");
		check(kera_driver&&kera_driver==eliza_driver&&kera_match&&kera_match->data==group,
			"match the downstream Kera GCC to the Eliza tables");
		for(unsigned i=0;group&&i<group->num_bindings;i++)
			if(strcmp(group->bindings[i].compatible,"qcom,kera-gcc")==0)kera=&group->bindings[i];
		check(kera&&kera->profile==eliza,"bind downstream Kera GCC to the Eliza profile");
		check(eliza&&eliza->num_clocks==151&&eliza->num_resets==35&&eliza->num_gdscs==8,"size the Eliza GCC profile");
		check(kera&&kera->num_clock_ids==165&&kera->num_reset_ids==45&&kera->num_domain_ids==6,
			"cover the downstream Kera clock, reset and domain IDs");
		check(kera&&qcom_gcc_parent_mapping_test(kera),"resolve downstream Kera GCC parent inputs");
		if(!eliza||!kera)goto eliza_done;
		eliza_clocks=zalloc(sizeof(*eliza_clocks)*eliza->num_clocks);
		eliza_hws=zalloc(sizeof(*eliza_hws)*eliza->num_clocks);
		eliza_domains=zalloc(sizeof(*eliza_domains)*eliza->num_gdscs);
		eliza_slots=zalloc(sizeof(*eliza_slots)*eliza->num_gdscs);
		if(!eliza_clocks||!eliza_hws||!eliza_domains||!eliza_slots){failed++;goto eliza_done;}
		for(unsigned id=0;id<eliza->num_clocks;id++)eliza_hws[id]=&eliza_clocks[id];
		for(unsigned id=0;id<eliza->num_gdscs;id++){
			eliza_domains[id].name=eliza->gdscs[id].name;
			eliza_slots[id]=&eliza_domains[id];
		}
		{
			/* Downstream numbers from the stock FDT, mainline ones from qcom,eliza-gcc.h. */
			static const uint32_t uart_se5=107,qup2_m_ahb=117,qup2_s_ahb=118,usb_master=143,
				ufs_axi=128,ufs_axi_hw_ctl=159;
			qcom_gcc_data eliza_data={.profile=eliza,.hws=eliza_hws,.binding=kera,.domain_slots=eliza_slots};
			of_match kera_of={"qcom,kera-gcc",(void*)group};
			device eliza_dev={.data=&eliza_data};
			clk_provider eliza_provider={.dev=&eliza_dev,.clock_cells=1};
			power_domain**mapped;
			unsigned count=0;
			eliza_dev.of.match=&kera_of;
			check(qcom_gcc_xlate(&eliza_provider,&uart_se5,1)==eliza_hws[103],"translate the downstream Kera debug UART clock");
			check(qcom_gcc_xlate(&eliza_provider,&qup2_m_ahb,1)==eliza_hws[111]&&
				qcom_gcc_xlate(&eliza_provider,&qup2_s_ahb,1)==eliza_hws[112],"translate the downstream Kera QUP2 AHB clocks");
			check(qcom_gcc_xlate(&eliza_provider,&usb_master,1)==eliza_hws[137],"translate the downstream Kera USB master clock");
			check(qcom_gcc_xlate(&eliza_provider,&ufs_axi,1)==eliza_hws[122],"translate the downstream Kera UFS AXI clock");
			check(!qcom_gcc_xlate(&eliza_provider,&ufs_axi_hw_ctl,1),"reject a downstream-only Kera clock");
			check(kera->reset_ids[27]==25&&kera->reset_ids[26]==24,"map the downstream Kera USB and UFS resets");
			mapped=qcom_gcc_domain_slots(&eliza_data,&count);
			check(mapped&&count==6&&mapped[3]&&!strcmp(mapped[3]->name,"gcc_ufs_phy_gdsc")&&
				mapped[4]&&!strcmp(mapped[4]->name,"gcc_usb30_prim_gdsc"),
				"map the downstream Kera UFS and USB power domains");
			free(eliza_data.binding_domain_slots);
		}
eliza_done:
		free(eliza_slots);
		free(eliza_domains);
		free(eliza_hws);
		free(eliza_clocks);
	}
	log_info("=== Qualcomm GCC self test: %u passed, %u failed ===",passed,failed);
	#undef check
	free(clocks);
	return failed?EIO:0;
}

static int qcom_gcc_sm8650_selftest(void){
	const qcom_gcc_profile*profile=qcom_gcc_find_compatible_profile(&qcom_gcc_sm8650_profiles,"qcom,sm8650-gcc");
	const qcom_gcc_profile*sm8750=qcom_gcc_find_compatible_profile(&qcom_gcc_sm8750_profiles,"qcom,sm8750-gcc");
	qcom_gcc_bank bank={0};
	qcom_gcc_data data={.banks=&bank,.num_banks=1};
	device dev={0};
	const qcom_gcc_clock_desc*desc;
	qcom_gcc_clock clock={0};
	uint8_t*fixture;
	unsigned id;
	unsigned passed=0,failed=0;
	#define check(c,w) do{ \
		if(c){ \
			passed++; \
			log_debug("pass: %s",w); \
		}else{ \
			failed++; \
			log_error("FAIL: %s",w); \
		} \
	}while(0)
	check(profile&&strcmp(profile->compatible,"qcom,sm8650-gcc")==0,"resolve SM8650 GCC profile");
	check(sm8750&&strcmp(sm8750->compatible,"qcom,sm8750-gcc")==0,"resolve SM8750 GCC profile");
	fixture=zalloc(0x100000U);
	check(fixture!=NULL,"allocate a full GCC MMIO fixture");
	if(!profile||!sm8750||!fixture)goto done;
	bank.base=fixture;
	bank.size=0x100000U;
	data.profile=profile;
	data.dev=&dev;
	spinlock_init(&data.lock);
	for(unsigned expected=0;expected<ARRAY_SIZE(sm8650_clock_expectations);expected++){
		const sm8650_clock_expectation*expect=&sm8650_clock_expectations[expected];
		id=0;
		while(id<profile->num_clocks&&(!profile->clocks[id].name||
			strcmp(profile->clocks[id].name,expect->name)!=0))id++;
		check(id<profile->num_clocks,"find the expected SM8650 clock");
		if(id<profile->num_clocks)
			check(profile->clocks[id].flags==expect->flags&&
				profile->clocks[id].halt_reg==expect->halt_reg,
				"match the Linux SM8650 clock descriptor");
	}
	{
		int gcc_result=qcom_gcc_validate(&data);
		if(gcc_result)log_error("SM8650 GCC validation failed: %s",strerror(gcc_result));
		check(gcc_result==0,"validate the production SM8650 GCC profile");
	}
	{
		void*sleep_vote=fixture+0x52150U;
		mmio_write32(sleep_vote,UINT32_MAX);
		check(qcom_gcc_initialize(&data)==0&&mmio_read32(sleep_vote)==0U,
			"clear all SM8650 GDSC sleep enable votes at init");
	}
	id=0;
	while(id<profile->num_clocks&&(!profile->clocks[id].name||
		strcmp(profile->clocks[id].name,"gcc_aggre_ufs_phy_axi_clk")!=0))id++;
	check(id<profile->num_clocks&&profile->clocks[id].type==QCOM_CLK_BRANCH&&
		(profile->clocks[id].halt_check&QCOM_BRANCH_VOTED)&&
		profile->clocks[id].hwcg_bit<32U,
		"decode branch halt and hardware-gate fields from the table order");
	{
		static const struct {
			unsigned id;
			const char*name;
			unsigned reg;
			uint32_t mask;
			bool persistent;
		} branches[]={
			{12,"gcc_ddrss_gpu_axi_clk",0x71154U,BIT(0),true},
			{32,"gcc_gpu_gpll0_clk_src",0x52000U,BIT(15),false},
			{33,"gcc_gpu_gpll0_div_clk_src",0x52000U,BIT(16),false},
		};
		for(unsigned i=0;i<ARRAY_SIZE(branches);i++){
			if(branches[i].id>=profile->num_clocks){
				check(false,"resolve the SM8650 GPU branch at its binding ID");
				continue;
			}
			desc=&profile->clocks[branches[i].id];
			volatile uint32_t*reg=(volatile uint32_t*)(fixture+branches[i].reg);
			clock=(qcom_gcc_clock){.owner=&data,.desc=desc};
			clock.hw=(clk_hw){.name=desc->name,.ops=qcom_clock_ops(desc->type),.private=&clock};
			if(!desc->name||strcmp(desc->name,branches[i].name)||desc->type!=QCOM_CLK_BRANCH){
				check(false,"resolve the SM8650 GPU branch at its binding ID");
				continue;
			}
			if(!branches[i].persistent)
				check(desc->halt_reg==0,"describe no halt register on SM8650 GPU PLL votes");
			*reg=BIT(3);
			check(clock.hw.ops->enable(&clock.hw)==0&&*reg==(BIT(3)|branches[i].mask),
				"set only the selected SM8650 GPU clock bit");
			clock.hw.ops->disable(&clock.hw);
			check(*reg==(BIT(3)|(branches[i].persistent?branches[i].mask:0)),
				branches[i].persistent?"retain the SM8650 DDRSS GPU AXI gate":
				"release only the selected SM8650 GPU PLL vote");
		}
	}
	{
		volatile uint32_t*sleep=(volatile uint32_t*)(fixture+0x52150U);
		volatile uint32_t*active=(volatile uint32_t*)(fixture+0x5214cU);
		*sleep=BIT(4)|BIT(3)|BIT(1);
		*active=BIT(4)|BIT(0);
		check(qcom_gcc_initialize(&data)==0&&!*sleep&&*active==(BIT(4)|BIT(0)),
			"clear every SM8650 GDSC sleep vote without touching active votes");
	}
	data.profile=sm8750;
	check(qcom_gcc_validate(&data)==0,"validate the SM8750 profile through shared PLL code");
	data.profile=profile;
	/* the UFS symbol and USB pipe sources pick the PHY clock when on and XO when off, as Linux */
	for(unsigned i=0;i<4;i++){
		static const char*const symbols[]={
			"gcc_ufs_phy_rx_symbol_0_clk_src","gcc_ufs_phy_rx_symbol_1_clk_src",
			"gcc_ufs_phy_tx_symbol_0_clk_src","gcc_usb3_prim_phy_pipe_clk_src",
		};
		qcom_gcc_bank symbol_bank={.base=fixture,.size=0x100000U};
		qcom_gcc_data symbol_data={.banks=&symbol_bank,.num_banks=1,.profile=sm8750};
		const clk_ops*ops;
		uint32_t*field;
		bool ok;
		id=0;
		while(id<sm8750->num_clocks&&(!sm8750->clocks[id].name||strcmp(sm8750->clocks[id].name,symbols[i])!=0))id++;
		if(id>=sm8750->num_clocks||sm8750->clocks[id].reg+4U>0x100000U){
			check(false,"find each SM8750 UFS symbol and USB pipe source");
			continue;
		}
		qcom_gcc_clock symbol={.owner=&symbol_data,.desc=&sm8750->clocks[id]};
		clk_hw hw={.name=symbols[i],.private=&symbol};
		ops=qcom_clock_ops(sm8750->clocks[id].type);
		hw.ops=ops;
		field=(uint32_t*)(fixture+sm8750->clocks[id].reg);
		/* a kernel that ran before parked it on XO */
		*field=2U;
		ok=ops&&ops->enable&&ops->disable&&ops->is_enabled&&!ops->enable(&hw)&&
			(*field&3U)==0&&ops->is_enabled(&hw)==1;
		check(ok,"enabling each SM8750 UFS symbol and USB pipe source selects the PHY clock");
		if(ok)ops->disable(&hw);
		check(ok&&(*field&3U)==2U&&ops->is_enabled(&hw)==0,
			"disabling each SM8750 UFS symbol and USB pipe source parks it on XO");
	}
	id=0;
	while(id<profile->num_clocks&&(!profile->clocks[id].name||strcmp(profile->clocks[id].name,"gcc_ufs_phy_axi_clk_src")!=0))id++;
	check(id<profile->num_clocks,"find the SM8650 UFS AXI source");
	if(id<profile->num_clocks){
		static const int16_t expected[]={-1,23,27,24};
		static const uint8_t config[]={0,1,5,6};
		static const char*names[]={NULL,"gcc_gpll0","gcc_gpll4","gcc_gpll0_out_even"};
		desc=&profile->clocks[id];
		check(desc->parent_count==ARRAY_SIZE(expected),"describe four UFS AXI parents");
		for(unsigned i=0;i<ARRAY_SIZE(expected)&&i<desc->parent_count;i++){
			const qcom_gcc_parent_desc*parent=&profile->parents[desc->parent_start+i];
			check(parent->internal==expected[i]&&parent->config==config[i]&&
				(expected[i]<0||strcmp(profile->clocks[expected[i]].name,names[i])==0),
				"name the UFS AXI parent and selector");
		}
		for(unsigned i=0;i<desc->rate_count;i++){
			bool mapped=false;
			for(unsigned p=0;p<desc->parent_count;p++)
				if(profile->parents[desc->parent_start+p].config==profile->rates[desc->rate_start+i].source)
					mapped=true;
			check(mapped,"map every UFS AXI rate to a named parent selector");
		}
	}
	id=0;
	while(id<profile->num_clocks&&(!profile->clocks[id].name||strcmp(profile->clocks[id].name,"gcc_gp2_clk")!=0))id++;
	check(id<profile->num_clocks&&profile->clocks[id].parent_count==1&&
		profile->parents[profile->clocks[id].parent_start].internal==20&&
		strcmp(profile->clocks[20].name,"gcc_gp2_clk_src")==0,
		"parent GP2 branch at its own source");
	id=0;
	while(id<profile->num_clocks&&(!profile->clocks[id].name||strcmp(profile->clocks[id].name,"gcc_gp3_clk")!=0))id++;
	check(id<profile->num_clocks&&profile->clocks[id].parent_count==1&&
		profile->parents[profile->clocks[id].parent_start].internal==22&&
		strcmp(profile->clocks[22].name,"gcc_gp3_clk_src")==0,
		"parent GP3 branch at its own source");
	id=0;
	while(id<profile->num_clocks&&(!profile->clocks[id].name||strcmp(profile->clocks[id].name,"gcc_gpll0_out_even")!=0))id++;
	check(id<profile->num_clocks,"find the GPLL0 postdivider");
	if(id<profile->num_clocks){
		volatile uint32_t*reg=(volatile uint32_t*)(fixture+profile->clocks[id].reg);
		desc=&profile->clocks[id];
		clock=(qcom_gcc_clock){.owner=&data,.desc=desc};
		clock.hw=(clk_hw){.name=desc->name,.ops=qcom_clock_ops(desc->type),.private=&clock};
		*reg=BIT(0)|BIT(5)|(1U<<desc->shift);
		check(reg&&clock.hw.ops->recalc_rate(&clock.hw,76800000)==38400000,
			"recalculate the GPLL0 postdivider from USER_CTL");
		*reg|=BIT(7);
		check(clock.hw.ops->set_rate(&clock.hw,38400000,76800000)==0,
			"program the GPLL0 postdivider");
		check((*reg&(qcom_mask(desc->width)<<desc->shift))==(1U<<desc->shift)&&
			(*reg&BIT(0))&&(*reg&BIT(5))&&(*reg&BIT(7)),
			"preserve unrelated GPLL0 USER_CTL bits");
	}
	{
		const qcom_pll_layout*layout=qcom_pll_layout_for(QCOM_PLL_TYPE_LUCID_OLE);
		qcom_gcc_clock_desc ole={
			.name="lucid-ole-test",.type=QCOM_CLK_PLL,.reg=0x3000U,
			.mask=1U,.vote_reg=0x3100U,.shift=QCOM_PLL_TYPE_LUCID_OLE,
		};
		volatile uint32_t*base=(volatile uint32_t*)(fixture+ole.reg);
		check(layout&&layout->status==0x0cU&&qcom_pll_user_vote_bit(&ole)==QCOM_PLL_LUCID_VOTE_RUN,
			"describe LUCID_OLE STATUS and vote-run bit");
		if(layout){
			base[layout->l/sizeof(uint32_t)]=0xffff0040U;
			base[layout->alpha/sizeof(uint32_t)]=0;
			base[layout->user/sizeof(uint32_t)]=QCOM_PLL_LUCID_VOTE_RUN|BIT(3);
			base[0]=QCOM_PLL_LOCK_DET;
			*(volatile uint32_t*)(fixture+ole.vote_reg)=BIT(1);
			clock=(qcom_gcc_clock){.owner=&data,.desc=&ole};
			clock.hw=(clk_hw){.name=ole.name,.ops=qcom_clock_ops(ole.type),.private=&clock};
			check(clock.hw.ops->recalc_rate(&clock.hw,19200000)==0x40ULL*19200000ULL,
				"mask LUCID_OLE calibration bits from L");
			check(clock.hw.ops->enable(&clock.hw)==0&&
				(*(volatile uint32_t*)(fixture+ole.vote_reg)&(BIT(0)|BIT(1)))==(BIT(0)|BIT(1)),
				"enable a LUCID_OLE vote-run PLL");
			clock.hw.ops->disable(&clock.hw);
			check(!(*(volatile uint32_t*)(fixture+ole.vote_reg)&BIT(0))&&
				(*(volatile uint32_t*)(fixture+ole.vote_reg)&BIT(1))&&
				(base[layout->user/sizeof(uint32_t)]&(QCOM_PLL_LUCID_VOTE_RUN|BIT(3)))==
				(QCOM_PLL_LUCID_VOTE_RUN|BIT(3)),"disable without corrupting LUCID_OLE controls");
		}
	}
done:
	free(fixture);
	log_info("=== Qualcomm SM8650 GCC self test: %u passed, %u failed ===",passed,failed);
	#undef check
	return failed?EIO:0;
}


static int qcom_gcc_sdm660_selftest(void){
	const qcom_gcc_profile_group*group=&qcom_gcc_sdm660_profiles;
	const qcom_gcc_profile*sdm660=qcom_gcc_find_compatible_profile(group,"qcom,gcc-sdm660");
	const qcom_gcc_profile*sdm630=qcom_gcc_find_compatible_profile(group,"qcom,gcc-sdm630");
	const qcom_gcc_clock_desc*usb=NULL;
	bool names=true,indices=true,usb_reset=false,ufs_reset=false,gdscs=true;
	unsigned passed=0,failed=0;
	#define check(cond,message)do{\
		if(cond)passed++;\
		else{failed++;log_error("FAIL: %s",message);}\
	}while(0)
	{
		const qcom_pll_layout*layout=qcom_pll_layout_for(QCOM_PLL_TYPE_DEFAULT);
		static uint32_t regs[64];
		qcom_gcc_bank bank={.base=(uint8_t*)regs,.size=sizeof(regs)};
		qcom_gcc_data data={.banks=&bank,.num_banks=1};
		const qcom_gcc_clock_desc desc={
			.name="gpll-default-test",.type=QCOM_CLK_PLL,
			.reg=0U,.mask=1U,.vote_reg=0x80U,
			.shift=QCOM_PLL_TYPE_DEFAULT,
		};
		qcom_gcc_clock clock={.owner=&data,.desc=&desc};
		clk_hw hw={.name=desc.name,.private=&clock,.ops=qcom_clock_ops(desc.type)};
		bool ok=true;
		if(!layout)
			check(false,"find a default alpha PLL layout");
		else{
			ok=!layout->opmode&&!qcom_pll_has_opmode(layout);
			memzero(regs,sizeof(regs));
			regs[desc.reg/sizeof(uint32_t)]=QCOM_PLL_LOCK_DET;
			regs[layout->user/sizeof(uint32_t)]=BIT(3);
			ok=ok&&hw.ops&&!hw.ops->enable(&hw)&&
				(regs[desc.reg/sizeof(uint32_t)]&
				(QCOM_PLL_OUTCTRL|QCOM_PLL_BYPASSNL|QCOM_PLL_RESET_N|QCOM_PLL_LOCK_DET))==
				(QCOM_PLL_OUTCTRL|QCOM_PLL_BYPASSNL|QCOM_PLL_RESET_N|QCOM_PLL_LOCK_DET)&&
				(regs[layout->user/sizeof(uint32_t)]&(BIT(3)|0x7U))==(BIT(3)|0x7U)&&
				hw.ops->is_enabled(&hw)==1;
			hw.ops->disable(&hw);
			ok=ok&&!(regs[desc.reg/sizeof(uint32_t)]&
				(QCOM_PLL_OUTCTRL|QCOM_PLL_BYPASSNL|QCOM_PLL_RESET_N))&&
				(regs[layout->user/sizeof(uint32_t)]&(BIT(3)|0x7U))==(BIT(3)|0x7U);
			check(ok,"drive a default alpha PLL without aliasing MODE as OPMODE");
		}
	}
	check(group->count==2&&sdm660&&sdm630,"resolve the SDM660 and SDM630 GCC profiles");
	if(!sdm660||!sdm630)goto done;
	check(sdm660->num_clocks==136&&sdm660->num_parents==71&&
		sdm660->num_resets==12&&sdm660->num_gdscs==6,
		"export the SDM660 clock, parent, reset and GDSC counts");
	{
		const qcom_gcc_clock_desc*desc=&sdm660->clocks[71];
		uint32_t*regs=calloc(1,0x53000);
		qcom_gcc_bank bank={.base=(uint8_t*)regs,.size=0x53000};
		qcom_gcc_data data={.banks=&bank,.num_banks=1};
		qcom_gcc_clock clock={.owner=&data,.desc=desc};
		clk_hw hw={.name=desc->name,.private=&clock,.ops=qcom_clock_ops(desc->type)};
		if(!regs)check(false,"allocate the PRNG shared-vote fixture");
		else{
			unsigned warnings=0;
			log_backend*backend=log_register_flush_cb_no_replay(
				"gcc-prng-model",LOG_WARNING,qcom_prng_log,&warnings);
			regs[desc->reg/sizeof(uint32_t)]=desc->mask;
			if(!backend)check(false,"capture the PRNG branch disable result");
			else{
				hw.ops->disable(&hw);
				check(!log_unregister_flush_cb(backend)&&!warnings&&
					!(regs[desc->reg/sizeof(uint32_t)]&desc->mask),
					"release a PRNG clock vote while another voter keeps its branch running");
			}
			free(regs);
		}
	}
	for(unsigned i=0;i<sdm660->num_clocks;i++){
		const qcom_gcc_clock_desc*clock=&sdm660->clocks[i];
		if(!clock->name)continue;
		for(unsigned j=0;j<i;j++)
			if(sdm660->clocks[j].name&&!strcmp(clock->name,sdm660->clocks[j].name))names=false;
		if(clock->rate_start>sdm660->num_rates||
		   clock->rate_count>sdm660->num_rates-clock->rate_start||
		   clock->parent_start>sdm660->num_parents||
		   clock->parent_count>sdm660->num_parents-clock->parent_start)indices=false;
		if(!strcmp(clock->name,"gcc_usb30_master_clk"))usb=clock;
	}
	check(names,"keep SDM660 GCC clock names unique");
	check(indices,"keep SDM660 rate and parent ranges inside their tables");
	check(usb&&usb->parent_count&&usb->parent_start< sdm660->num_parents&&
		sdm660->parents[usb->parent_start].internal==121,
		"parent USB3 master on its RCG clock source");
	for(unsigned i=0;i<sdm660->num_resets;i++){
		if(sdm660->resets[i].reg==0xf000U)usb_reset=true;
		if(sdm660->resets[i].reg==0x75000U)ufs_reset=true;
	}
	check(usb_reset&&ufs_reset,"expose the USB3 and UFS block resets");
	for(unsigned i=0;i<sdm660->num_gdscs;i++){
		const qcom_gcc_gdsc_desc*gdsc=&sdm660->gdscs[i];
		if(!gdsc->name||(!strcmp(gdsc->name,"usb_30_gdsc")&&gdsc->gdscr!=0xf004U)||
		   (!strcmp(gdsc->name,"ufs_gdsc")&&gdsc->gdscr!=0x75004U))gdscs=false;
	}
	check(gdscs,"describe the USB3 and UFS GDSCs at their mainline offsets");
	check(sdm660->num_inits==1&&sdm660->inits[0].reg==0x52008U&&
		sdm660->inits[0].mask==0x200000U,
		"keep the SDM660 post-probe control initialization");
	check(!strcmp(sdm660->compatible,"qcom,gcc-sdm660")&&
		!strcmp(sdm630->compatible,"qcom,gcc-sdm630"),
		"share the SDM660 clock data with SDM630");
done:
	log_info("=== Qualcomm SDM660 GCC self test: %u passed, %u failed ===",passed,failed);
	#undef check
	return failed?EIO:0;
}

/*
 * A clock controller node and the consumer that names it, both from a vendor
 * tree: the provider's compatible list, phandle and cells, and the
 * consumer's clocks, resets and power-domains, each as <phandle id> pairs.
 */
typedef struct qcom_gcc_vendor_fixture{
	uint8_t storage[2048];
	fdt tree;
	int provider,consumer;
}qcom_gcc_vendor_fixture;

static bool qcom_gcc_vendor_fixture_init(
	qcom_gcc_vendor_fixture*f,const char*compatible,size_t compatible_size,uint32_t phandle,
	const uint32_t*clocks,unsigned nclocks,const uint32_t*resets,unsigned nresets,
	const uint32_t*domains,unsigned ndomains
){
	struct{const char*name;const uint32_t*cells;unsigned count;}lists[]={{
		"clocks",clocks,nclocks},{"resets",resets,nresets},{"power-domains",domains,ndomains},
	};
	f->tree=f->storage;
	if(fdt_create_empty_tree(f->tree,sizeof(f->storage)))return false;
	if((f->provider=fdt_add_subnode(f->tree,0,"clock-controller"))<0||
	   fdt_setprop(f->tree,f->provider,"compatible",compatible,(int)compatible_size)<0||
	   fdt_setprop_u32(f->tree,f->provider,"phandle",phandle)<0||
	   fdt_setprop_u32(f->tree,f->provider,"#clock-cells",1)<0||
	   fdt_setprop_u32(f->tree,f->provider,"#reset-cells",1)<0||
	   fdt_setprop_u32(f->tree,f->provider,"#power-domain-cells",1)<0||
	   (f->consumer=fdt_add_subnode(f->tree,0,"vidc"))<0)return false;
	for(unsigned i=0;i<ARRAY_SIZE(lists);i++){
		fdt32_t cells[32];
		if(!lists[i].count)continue;
		if(lists[i].count*2U>ARRAY_SIZE(cells))return false;
		for(unsigned j=0;j<lists[i].count;j++){
			cells[2*j]=cpu_to_fdt32(phandle);
			cells[2*j+1]=cpu_to_fdt32(lists[i].cells[j]);
		}
		if(fdt_setprop(f->tree,f->consumer,lists[i].name,cells,
			(int)(sizeof(*cells)*2U*lists[i].count))<0)return false;
		f->provider=fdt_node_offset_by_phandle(f->tree,phandle);
		f->consumer=fdt_subnode_offset(f->tree,0,"vidc");
	}
	return f->provider>=0&&f->consumer>=0;
}

static bool qcom_gcc_vendor_arg(qcom_gcc_vendor_fixture*f,const char*property,
	unsigned index,uint32_t*id){
	int length;
	const fdt32_t*cells=fdt_getprop(f->tree,f->consumer,property,&length);
	if(!cells||length<(int)(sizeof(*cells)*2U*(index+1U)))return false;
	if(fdt_node_offset_by_phandle(f->tree,fdt32_to_cpu(cells[2*index]))!=f->provider)return false;
	*id=fdt32_to_cpu(cells[2*index+1]);
	return true;
}

static const driver*qcom_gcc_vendor_driver(qcom_gcc_vendor_fixture*f,of_match**match){
	int count=fdt_stringlist_count(f->tree,f->provider,"compatible");
	for(int i=0;i<count;i++){
		int length;
		const char*compatible=fdt_stringlist_get(f->tree,f->provider,"compatible",i,&length);
		const driver*found=compatible?driver_find_by_compatible(compatible,length,match):NULL;
		if(found)return found;
	}
	return NULL;
}

/* Check the SDM845 vendor VIDEO_CC binding and its consumer clock IDs. */
static int qcom_gcc_sdm845_videocc_selftest(void){
	static const char compatible[]="qcom,video_cc-sdm845-v2\0syscon";
	static const uint32_t vidc_clocks[]={0x0b,0x08,0x0a,0x05,0x04,0x07,0x06};
	static const char*const expected[]={
		"video_cc_venus_ctl_core_clk","video_cc_venus_ahb_clk","video_cc_venus_ctl_axi_clk",
		"video_cc_vcodec0_core_clk","video_cc_vcodec0_axi_clk","video_cc_vcodec1_core_clk",
		"video_cc_vcodec1_axi_clk",
	};
	qcom_gcc_vendor_fixture*f=zalloc(sizeof(*f));
	of_match*match=NULL;
	const driver*found;
	const qcom_gcc_profile*profile=NULL;
	clk_hw*clocks=NULL,**hws=NULL;
	qcom_gcc_data data={0};
	device dev={0};
	clk_provider provider={0};
	unsigned passed=0,failed=0;
	#define check(cond,message)do{\
		if(cond){passed++;log_debug("pass: %s",message);}\
		else{failed++;log_error("FAIL: %s",message);}\
	}while(0)
	if(!f||!qcom_gcc_vendor_fixture_init(f,compatible,sizeof(compatible),0xa4,
		vidc_clocks,ARRAY_SIZE(vidc_clocks),NULL,0,NULL,0)){
		check(false,"build the SDM845 vendor videocc fixture");
		goto done;
	}
	found=qcom_gcc_vendor_driver(f,&match);
	check(found&&!strcmp(found->id,"qcom-gcc")&&match&&
		!strcmp(match->compatible,"qcom,video_cc-sdm845-v2")&&
		match->data==&qcom_gcc_sdm845_profiles,
		"match the vendor qcom,video_cc-sdm845-v2 node to the SDM845 tables");
	if(match&&match->data)profile=qcom_gcc_find_compatible_profile(match->data,match->compatible);
	check(profile&&!strcmp(profile->compatible,"qcom,sdm845-videocc"),
		"resolve the vendor compatible to the SDM845 VIDEO_CC profile");
	if(!profile)goto done;
	clocks=zalloc(sizeof(*clocks)*profile->num_clocks);
	hws=zalloc(sizeof(*hws)*profile->num_clocks);
	if(!clocks||!hws){check(false,"allocate the SDM845 VIDEO_CC clocks");goto done;}
	for(unsigned id=0;id<profile->num_clocks;id++){
		clocks[id].name=profile->clocks[id].name;
		hws[id]=&clocks[id];
	}
	data.profile=profile;
	data.hws=hws;
	dev.data=&data;
	dev.of.match=match;
	provider.dev=&dev;
	provider.clock_cells=1;
	for(unsigned i=0;i<ARRAY_SIZE(expected);i++){
		uint32_t id;
		clk_hw*hw=qcom_gcc_vendor_arg(f,"clocks",i,&id)?qcom_gcc_xlate(&provider,&id,1):NULL;
		if(!hw||!hw->name||strcmp(hw->name,expected[i])){
			log_error("FAIL: vidc clock %u -> %s, want %s",i,
				hw&&hw->name?hw->name:"(none)",expected[i]);
			failed++;
		}else passed++;
	}
done:
	log_info("=== Qualcomm SDM845 vendor VIDEO_CC self test: %u passed, %u failed ===",passed,failed);
	#undef check
	free(hws);
	free(clocks);
	free(f);
	return failed?EIO:0;
}

#define PARK_TEST_RCG 0x00U
#define PARK_TEST_BOOT 0x20U
#define PARK_TEST_MARKED 0x40U
#define PARK_TEST_STUCK 0x60U
#define PARK_TEST_GDSCR 0x80U
#define PARK_TEST_PLL_SOURCE 1U
#define PARK_TEST_KEPT_PLL_A 0x200U
#define PARK_TEST_KEPT_PLL_B 0x300U

typedef struct qcom_gcc_park_fixture{
	uint32_t regs[0x400U/sizeof(uint32_t)];
	uint32_t latched_source;
	bool pll_on;
	bool pll_off_at_switch;
	bool power_down_completes;
	bool power_down_seen;
	unsigned power_down_polls;
	/* The stuck root finishes an update only once released. */
	bool stuck_released;
}qcom_gcc_park_fixture;

/* The domain root has a clock only from XO or from a running PLL. */
static bool qcom_gcc_park_root_clocked(qcom_gcc_park_fixture*f){
	uint32_t source=(f->regs[(PARK_TEST_RCG+QCOM_RCG_CFG_REG)/4U]&QCOM_RCG_CFG_SRC_SEL_MASK)>>8;
	if(source==PARK_TEST_PLL_SOURCE)
		return f->pll_on;
	return source==0U;
}

static bool qcom_gcc_park_source_runs(qcom_gcc_park_fixture*f,uint32_t source){
	if(source==PARK_TEST_PLL_SOURCE)
		return f->pll_on;
	return source==0U;
}

/*
 * An update completes only while the old and the new source both run; a GDSC
 * finishes power-up only with a clocked root.
 */
static int qcom_gcc_park_read(void*context,uint32_t reg,uint32_t*value){
	qcom_gcc_park_fixture*f=context;
	uint32_t*cell=&f->regs[reg/4U];
	if(reg==PARK_TEST_RCG){
		if(*cell&QCOM_RCG_CMD_UPDATE){
			uint32_t source=(f->regs[(PARK_TEST_RCG+QCOM_RCG_CFG_REG)/4U]&QCOM_RCG_CFG_SRC_SEL_MASK)>>8;
			if(source==PARK_TEST_PLL_SOURCE&&!f->pll_on)
				f->pll_off_at_switch=true;
			if(qcom_gcc_park_source_runs(f,source)&&qcom_gcc_park_source_runs(f,f->latched_source)){
				*cell&=~QCOM_RCG_CMD_UPDATE;
				f->latched_source=source;
			}
		}
		if(*cell&QCOM_RCG_CMD_ROOT_EN)
			*cell&=~QCOM_RCG_CMD_ROOT_OFF;
		else
			*cell|=QCOM_RCG_CMD_ROOT_OFF;
	}
	if(reg==PARK_TEST_STUCK){
		if(f->stuck_released)
			*cell&=~QCOM_RCG_CMD_UPDATE;
		if(*cell&QCOM_RCG_CMD_ROOT_EN)
			*cell&=~QCOM_RCG_CMD_ROOT_OFF;
		else
			*cell|=QCOM_RCG_CMD_ROOT_OFF;
	}
	if(reg==PARK_TEST_MARKED){
		*cell&=~QCOM_RCG_CMD_UPDATE;
		if(*cell&QCOM_RCG_CMD_ROOT_EN)
			*cell&=~QCOM_RCG_CMD_ROOT_OFF;
		else
			*cell|=QCOM_RCG_CMD_ROOT_OFF;
	}
	if(reg==PARK_TEST_GDSCR+QCOM_GDSC_CFG_OFFSET){
		bool collapsed=!!(f->regs[PARK_TEST_GDSCR/4U]&QCOM_GDSC_SW_COLLAPSE);
		*cell&=~(QCOM_GDSC_POWER_UP_COMPLETE|QCOM_GDSC_POWER_DOWN_COMPLETE);
		if(!collapsed)
			f->power_down_polls=0;
		if(!collapsed&&qcom_gcc_park_root_clocked(f))
			*cell|=QCOM_GDSC_POWER_UP_COMPLETE;
		if(collapsed&&f->power_down_completes&&++f->power_down_polls>=3U){
			*cell|=QCOM_GDSC_POWER_DOWN_COMPLETE;
			f->power_down_seen=true;
		}
	}
	*value=*cell;
	return 0;
}

/*
 * Out of line: GCC 16 inlines these where the ops may be another clock's too,
 * and then finds that the private data of that one is no fixture.
 */
static __attribute__((noinline)) int qcom_gcc_park_pll_enable(clk_hw*hw){
	qcom_gcc_park_fixture*f=hw->private;
	f->pll_on=true;
	return 0;
}

static __attribute__((noinline)) void qcom_gcc_park_pll_disable(clk_hw*hw){
	qcom_gcc_park_fixture*f=hw->private;
	f->pll_on=false;
}

static __attribute__((noinline)) int qcom_gcc_park_pll_is_enabled(clk_hw*hw){
	qcom_gcc_park_fixture*f=hw->private;
	return f->pll_on;
}

static uint64_t qcom_gcc_park_pll_rate(clk_hw*hw,uint64_t parent_rate){
	(void)hw;
	(void)parent_rate;
	return 600000000U;
}

static const clk_ops qcom_gcc_park_pll_ops={
	.enable=qcom_gcc_park_pll_enable,
	.disable=qcom_gcc_park_pll_disable,
	.is_enabled=qcom_gcc_park_pll_is_enabled,
	.recalc_rate=qcom_gcc_park_pll_rate,
};

typedef struct unvote_rail{
	bool enabled;
	unsigned disable_failures;
	unsigned disables;
}unvote_rail;

static int unvote_rail_enable(regulator_dev*rdev){
	unvote_rail*rail=regulator_get_drvdata(rdev);
	rail->enabled=true;
	return 0;
}

static int unvote_rail_disable(regulator_dev*rdev){
	unvote_rail*rail=regulator_get_drvdata(rdev);
	rail->disables++;
	if(rail->disable_failures){
		rail->disable_failures--;
		return EIO;
	}
	rail->enabled=false;
	return 0;
}

static int unvote_rail_is_enabled(regulator_dev*rdev){
	unvote_rail*rail=regulator_get_drvdata(rdev);
	return rail->enabled;
}

static const regulator_ops unvote_rail_ops={
	.enable=unvote_rail_enable,
	.disable=unvote_rail_disable,
	.is_enabled=unvote_rail_is_enabled,
};

/* A rail whose disable fails stays held, so the cleanup that follows can retry it. */
static __attribute__((noinline)) bool qcom_gcc_registration_unvote_retry_test(void){
	static device rail_dev;
	static unvote_rail rail;
	static const regulator_desc desc={
		.name="qcom-gcc-unvote-rail",
		.ops=&unvote_rail_ops,
		.fixed_uV=800000,
	};
	regulator_config config={.dev=&rail_dev,.driver_data=&rail};
	qcom_gcc_data data={0};
	regulator_dev*rdev;
	bool ok=false;
	int first;
	int second;
	memset(&rail,0,sizeof(rail));
	rdev=regulator_register(&desc,&config);
	if(!rdev)
		return false;
	data.registration_supplies=zalloc(sizeof(*data.registration_supplies));
	if(!data.registration_supplies)
		goto out;
	data.registration_supplies[0].reg=regulator_get(NULL,desc.name);
	if(!data.registration_supplies[0].reg)
		goto out;
	data.num_registration_supplies=1;
	if(regulator_enable(data.registration_supplies[0].reg)!=0)
		goto out;
	data.registration_supplies[0].enabled=true;
	rail.disable_failures=1;
	first=qcom_gcc_registration_unvote(&data);
	if(first==0||data.num_registration_supplies!=1||!data.registration_supplies||
		!data.registration_supplies[0].enabled||!rail.enabled)
		goto out;
	second=qcom_gcc_registration_unvote(&data);
	ok=second==0&&data.num_registration_supplies==0&&!data.registration_supplies&&
		!rail.enabled&&rail.disables==2;
out:
	if(data.num_registration_supplies){
		rail.disable_failures=0;
		(void)qcom_gcc_registration_unvote(&data);
	}
	free(data.registration_supplies);
	if(regulator_unregister(rdev)!=0)
		ok=false;
	return ok;
}

/* As Linux: a voted domain may stay on for another master and keeps its supply. */
static __attribute__((noinline)) bool qcom_gcc_votable_gdsc_supply_test(void){
	static device rail_dev;
	static unvote_rail rail;
	static const regulator_desc desc={
		.name="qcom-gcc-votable-rail",.ops=&unvote_rail_ops,.fixed_uV=800000,
	};
	static const qcom_gcc_gdsc_desc gdsc_desc={
		.name="gcc-votable-test",.flags=QCOM_GDSC_VOTABLE,
		.pwrsts=QCOM_GDSC_PWRSTS_OFF|QCOM_GDSC_PWRSTS_ON,
	};
	static const qcom_gcc_profile profile={.compatible="test,votable-gdsc"};
	/* The status bit stays set, as when someone else holds the domain. */
	uint32_t regs[1]={BIT(31)};
	qcom_gcc_bank bank={.base=(uint8_t*)regs,.size=sizeof(regs)};
	qcom_gcc_data data={.profile=&profile,.banks=&bank,.num_banks=1};
	qcom_gcc_domain gdsc={.owner=&data,.desc=&gdsc_desc,.configured=true};
	regulator_config config={.dev=&rail_dev,.driver_data=&rail};
	regulator_dev*rdev;
	bool ok=false;
	int r;
	memset(&rail,0,sizeof(rail));
	if(!(rdev=regulator_register(&desc,&config)))return false;
	spinlock_init(&data.lock);
	gdsc.domain.private=&gdsc;
	if(!(gdsc.supply=regulator_get(NULL,desc.name))||regulator_enable(gdsc.supply))goto out;
	gdsc.supply_enabled=true;
	r=qcom_gdsc_ops.power_off(&gdsc.domain);
	if(r||!gdsc.supply_enabled||!rail.enabled||!(regs[0]&QCOM_GDSC_SW_COLLAPSE)){
		log_error("FAIL: a voted domain keeps its supply when powered off: %d",r);
		goto out;
	}
	log_debug("pass: a voted domain keeps its supply when powered off");
	ok=true;
out:
	if(gdsc.supply_enabled)(void)regulator_disable(gdsc.supply);
	if(gdsc.supply)regulator_put(gdsc.supply);
	if(regulator_unregister(rdev))ok=false;
	return ok;
}

typedef struct vote_rail{
	unsigned selector,first_selector,sets,enables;
	bool enabled,unvoted,broken_read;
}vote_rail;

static int vote_rail_get_selector(regulator_dev*rdev){
	vote_rail*rail=regulator_get_drvdata(rdev);
	/* Only one read fails: the vote must stop there, not rely on a later one. */
	if(rail->broken_read){
		rail->broken_read=false;
		return -EIO;
	}
	return rail->unvoted?-ENOTSUP:(int)rail->selector;
}

static int vote_rail_set_selector(regulator_dev*rdev,unsigned selector){
	vote_rail*rail=regulator_get_drvdata(rdev);
	if(!rail->sets++)rail->first_selector=selector;
	rail->selector=selector;
	rail->unvoted=false;
	return 0;
}

static int vote_rail_enable(regulator_dev*rdev){
	vote_rail*rail=regulator_get_drvdata(rdev);
	rail->enables++;
	rail->enabled=true;
	return 0;
}

static int vote_rail_disable(regulator_dev*rdev){
	vote_rail*rail=regulator_get_drvdata(rdev);
	rail->enabled=false;
	return 0;
}

static int vote_rail_is_enabled(regulator_dev*rdev){
	vote_rail*rail=regulator_get_drvdata(rdev);
	return rail->enabled;
}

static const regulator_ops vote_rail_ops={
	.enable=vote_rail_enable,
	.disable=vote_rail_disable,
	.is_enabled=vote_rail_is_enabled,
	.get_voltage_sel=vote_rail_get_selector,
	.set_voltage_sel=vote_rail_set_selector,
};

/* Probe a controller whose only resource is one rail, held for registration or for good. */
static __attribute__((noinline)) bool qcom_gcc_supply_vote_case(bool registration,bool broken){
	static device rail_dev;
	static vote_rail rail;
	static const regulator_desc desc={
		.name="qcom-gcc-vote-rail",.ops=&vote_rail_ops,.n_voltages=4,.min_uV=600000,.uV_step=100000,
	};
	static const qcom_gcc_supply supply={.name="qcom-gcc-vote-rail",.min_uV=800000};
	const qcom_gcc_profile profile={.compatible="qcom,supply-vote-test",.num_banks=1};
	const qcom_gcc_profile*profiles[]={&profile};
	qcom_gcc_profile_group group={.profiles=profiles,.count=1};
	of_match match={profile.compatible,&group},*found=NULL;
	qcom_gcc_data data={0};
	uint32_t regs[16]={0};
	device_mem resource={.base=(uintptr_t)regs,.length=sizeof(regs)};
	device dev={.data=&data,.res=&resource,.of={.match=&match}};
	regulator_config config={.dev=&rail_dev,.driver_data=&rail};
	regulator_dev*rdev;
	char blob[512];
	fdt tree=blob;
	const driver*drv;
	bool ok=false;
	int r;
	if(registration){
		group.registration_supplies=&supply;
		group.num_registration_supplies=1;
	}else{
		group.supplies=&supply;
		group.num_supplies=1;
	}
	memset(&rail,0,sizeof(rail));
	rail.unvoted=!broken;
	rail.broken_read=broken;
	strlcpy(dev.id,"gcc-supply-vote-probe",sizeof(dev.id));
	if(fdt_create_empty_tree(tree,sizeof(blob))||
	   fdt_setprop_string(tree,0,"compatible","qcom,sc8280xp-gpucc")||
	   !(drv=driver_find_by_node(tree,0,&found))||
	   !(rdev=regulator_register(&desc,&config)))return false;
	r=drv->probe(&dev);
	if(broken)ok=r==EIO&&!rail.sets&&!rail.enables;
	else ok=!r&&rail.sets&&rail.first_selector==2&&rail.enables==1;
	if(!ok)log_error("FAIL: %s vote, %s rail: probe %d, %u sets, %u enables",
		registration?"registration":"permanent",broken?"unreadable":"unvoted",r,rail.sets,rail.enables);
	if(!r&&drv->remove(&dev))ok=false;
	/* The rail unregisters only once the probe or the remove let go of its handle. */
	if(rail.enabled||regulator_unregister(rdev))ok=false;
	return ok;
}

static __attribute__((noinline)) bool qcom_gcc_supply_vote_test(void){
	bool ok=true;
	for(unsigned registration=0;registration<2;registration++)
		for(unsigned broken=0;broken<2;broken++)
			ok&=qcom_gcc_supply_vote_case(registration,broken);
	return ok;
}

/* PLLs a NO_INIT_PARK or boot-protected root can select keep their state across a park. */
static __attribute__((noinline)) void qcom_gcc_park_kept_pll_test(clk_hw*xo,unsigned*passed,unsigned*failed){
	static const qcom_gcc_parent_desc parents[]={
		{.name="park-test-xo",.internal=-1,.input=-1,.config=0},
		{.internal=0,.input=-1,.config=1},
		{.internal=1,.input=-1,.config=2},
		{.name="park-test-xo",.internal=-1,.input=-1,.config=0},
		{.internal=1,.input=-1,.config=2},
		{.name="park-test-xo",.internal=-1,.input=-1,.config=0},
	};
	static const qcom_gcc_clock_desc clocks[]={
		{.name="park-test-kept-pll-a",.type=QCOM_CLK_PLL,.reg=PARK_TEST_KEPT_PLL_A,
			.shift=QCOM_PLL_TYPE_LUCID_OLE,.width=16,.parent_start=5,.parent_count=1},
		{.name="park-test-kept-pll-b",.type=QCOM_CLK_PLL,.reg=PARK_TEST_KEPT_PLL_B,
			.shift=QCOM_PLL_TYPE_LUCID_OLE,.width=16,.parent_start=5,.parent_count=1},
		{.name="park-test-video",.type=QCOM_CLK_RCG2,.flags=QCOM_CLK_RCG_SHARED,
			.reg=PARK_TEST_RCG,.width=5,.parent_start=0,.parent_count=3},
		{.name="park-test-display",.type=QCOM_CLK_RCG2,.flags=QCOM_CLK_RCG_SHARED|QCOM_CLK_RCG_NO_INIT_PARK,
			.reg=PARK_TEST_BOOT,.width=5,.parent_start=0,.parent_count=2},
		{.name="park-test-console",.type=QCOM_CLK_RCG2,.flags=QCOM_CLK_RCG_SHARED,
			.reg=PARK_TEST_MARKED,.width=5,.parent_start=3,.parent_count=2},
	};
	static const qcom_gcc_pll_config configs[]={
		{.type=QCOM_PLL_TYPE_LUCID_OLE,.offset=PARK_TEST_KEPT_PLL_A,.l=0x3e},
		{.type=QCOM_PLL_TYPE_LUCID_OLE,.offset=PARK_TEST_KEPT_PLL_B,.l=0x3e},
	};
	static const qcom_gcc_profile profile={
		.compatible="test,park-kept-pll",.clocks=clocks,.num_clocks=ARRAY_SIZE(clocks),
		.parents=parents,.num_parents=ARRAY_SIZE(parents),
		.pll_configs=configs,.num_pll_configs=ARRAY_SIZE(configs),
	};
	const qcom_pll_layout*layout=qcom_pll_layout_for(QCOM_PLL_TYPE_LUCID_OLE);
	qcom_gcc_park_fixture*f=zalloc(sizeof(*f));
	uint32_t*before=zalloc(0x200U);
	device dev={0};
	qcom_gcc_bank bank={0};
	qcom_gcc_data data={0};
	qcom_gcc_clock owned[ARRAY_SIZE(clocks)]={0};
	clk_hw*hws[ARRAY_SIZE(clocks)]={NULL};
	clk_hw*parent_hws[ARRAY_SIZE(clocks)][3]={{NULL}};
	clk*parent_handles[ARRAY_SIZE(clocks)][3]={{NULL}};
	int r;
	#define check(c,w) do{ \
		if(c){ \
			(*passed)++; \
			log_debug("pass: %s",w); \
		}else{ \
			(*failed)++; \
			log_error("FAIL: %s",w); \
		} \
	}while(0)
	check(f&&before&&layout&&xo,"allocate the kept PLL fixture");
	if(!f||!before||!layout||!xo)goto done;
	bank=(qcom_gcc_bank){.base=(uint8_t*)f->regs,.size=sizeof(f->regs),.read=qcom_gcc_park_read,.context=f};
	data=(qcom_gcc_data){.dev=&dev,.profile=&profile,.banks=&bank,.num_banks=1,.clocks=owned,.hws=hws};
	spinlock_init(&data.lock);
	for(unsigned id=0;id<ARRAY_SIZE(clocks);id++){
		owned[id]=(qcom_gcc_clock){.owner=&data,.desc=&clocks[id],
			.parent_hws=parent_hws[id],.parent_handles=parent_handles[id]};
		owned[id].hw=(clk_hw){.name=clocks[id].name,.ops=qcom_clock_ops(clocks[id].type),
			.parents=parent_hws[id],.num_parents=clocks[id].parent_count,.private=&owned[id]};
		hws[id]=&owned[id].hw;
	}
	owned[4].hw.boot_handoff_count=1;
	for(unsigned base=PARK_TEST_KEPT_PLL_A;base<=PARK_TEST_KEPT_PLL_B;base+=0x100U){
		f->regs[base/4U]=QCOM_PLL_OUTCTRL|QCOM_PLL_LOCK_DET;
		f->regs[(base+layout->opmode)/4U]=QCOM_PLL_RUN;
		f->regs[(base+layout->l)/4U]=0x20U;
	}
	memcpy(before,(uint8_t*)f->regs+PARK_TEST_KEPT_PLL_A,0x200U);
	r=qcom_rcg_initialize(&owned[2]);
	check(!r&&owned[2].parked&&!f->regs[(PARK_TEST_RCG+QCOM_RCG_CFG_REG)/4U],
		"park a shared root whose PLLs a kept root can also select");
	check(!memcmp(before,(uint8_t*)f->regs+PARK_TEST_KEPT_PLL_A,0x200U),
		"leave the configuration of PLLs a kept root can select unchanged");
	check(!owned[0].hw.prepare_count&&!owned[0].hw.enable_count&&!owned[1].hw.prepare_count&&
		!owned[1].hw.enable_count&&owned[0].hw.ops->is_enabled(&owned[0].hw)==1&&
		owned[1].hw.ops->is_enabled(&owned[1].hw)==1,
		"leave PLLs a kept root can select running without taking or dropping a vote");
done:
	free(before);
	free(f);
	#undef check
}

/* A voted PLL used for a park keeps our vote afterwards. */
static __attribute__((noinline)) void qcom_gcc_park_voted_pll_test(clk_hw*xo,unsigned*passed,unsigned*failed){
	static const qcom_gcc_parent_desc parents[]={
		{.name="park-test-xo",.internal=-1,.input=-1,.config=0},
		{.internal=0,.input=-1,.config=1},
		{.name="park-test-xo",.internal=-1,.input=-1,.config=0},
	};
	static const qcom_gcc_clock_desc clocks[]={
		{.name="park-test-voted-pll",.type=QCOM_CLK_PLL,.reg=PARK_TEST_KEPT_PLL_A,
			.mask=BIT(0),.vote_reg=PARK_TEST_KEPT_PLL_B,
			.shift=QCOM_PLL_TYPE_LUCID_OLE,.width=16,.parent_start=2,.parent_count=1},
		{.name="park-test-gcc-root",.type=QCOM_CLK_RCG2,.flags=QCOM_CLK_RCG_SHARED,
			.reg=PARK_TEST_RCG,.width=5,.parent_start=0,.parent_count=2},
	};
	static const qcom_gcc_profile profile={
		.compatible="test,park-voted-pll",.clocks=clocks,.num_clocks=ARRAY_SIZE(clocks),
		.parents=parents,.num_parents=ARRAY_SIZE(parents),.num_banks=1,
	};
	qcom_gcc_park_fixture*f=zalloc(sizeof(*f));
	device dev={0};
	qcom_gcc_bank bank={0};
	qcom_gcc_data data={0};
	qcom_gcc_clock owned[ARRAY_SIZE(clocks)]={0};
	clk_hw*hws[ARRAY_SIZE(clocks)]={NULL};
	clk_hw*parent_hws[ARRAY_SIZE(clocks)][2]={{NULL}};
	clk*parent_handles[ARRAY_SIZE(clocks)][2]={{NULL}};
	int r;
	#define check(c,w) do{ \
		if(c){ \
			(*passed)++; \
			log_debug("pass: %s",w); \
		}else{ \
			(*failed)++; \
			log_error("FAIL: %s",w); \
		} \
	}while(0)
	check(f&&xo,"allocate the voted PLL fixture");
	if(!f||!xo)goto done;
	bank=(qcom_gcc_bank){.base=(uint8_t*)f->regs,.size=sizeof(f->regs),.read=qcom_gcc_park_read,.context=f};
	data=(qcom_gcc_data){.dev=&dev,.profile=&profile,.banks=&bank,.num_banks=1,.clocks=owned,.hws=hws};
	spinlock_init(&data.lock);
	for(unsigned id=0;id<ARRAY_SIZE(clocks);id++){
		owned[id]=(qcom_gcc_clock){.owner=&data,.desc=&clocks[id],
			.parent_hws=parent_hws[id],.parent_handles=parent_handles[id]};
		owned[id].hw=(clk_hw){.name=clocks[id].name,.ops=qcom_clock_ops(clocks[id].type),
			.parents=parent_hws[id],.num_parents=clocks[id].parent_count,.private=&owned[id]};
		hws[id]=&owned[id].hw;
	}
	/* Another master already keeps the PLL active; our vote bit starts clear. */
	f->regs[PARK_TEST_KEPT_PLL_A/4U]=QCOM_PLL_VOTE_FSM_ENA|QCOM_PLL_ACTIVE_FLAG;
	r=qcom_rcg_initialize(&owned[1]);
	check(!r&&owned[1].parked&&!f->regs[(PARK_TEST_RCG+QCOM_RCG_CFG_REG)/4U],
		"park a shared root that can select a voted PLL");
	check((f->regs[PARK_TEST_KEPT_PLL_B/4U]&BIT(0))&&owned[0].park_vote.hw==&owned[0].hw&&
		owned[0].hw.enable_count==1U,
		"keep our vote on a voted PLL after the park");
	r=owned[1].hw.ops->enable(&owned[1].hw);
	check(!r&&owned[1].parked_enable_noted,
		"note a parked root a consumer enables before anyone set its rate");
	if(!r)
		owned[1].hw.ops->disable(&owned[1].hw);
	if(owned[0].park_vote.hw)
		clk_disable_unprepare(&owned[0].park_vote);
	memset(f,0,sizeof(*f));
	memset(&data,0,sizeof(data));
	memset(owned,0,sizeof(owned));
	memset(hws,0,sizeof(hws));
	memset(parent_hws,0,sizeof(parent_hws));
	memset(parent_handles,0,sizeof(parent_handles));
	strlcpy(dev.id,"gcc-park-vote-failure",sizeof(dev.id));
	data=(qcom_gcc_data){.dev=&dev,.profile=&profile,.banks=&bank,.num_banks=1,.clocks=owned,.hws=hws};
	spinlock_init(&data.lock);
	for(unsigned id=0;id<ARRAY_SIZE(clocks);id++){
		owned[id]=(qcom_gcc_clock){.owner=&data,.desc=&clocks[id],
			.parent_hws=parent_hws[id],.parent_handles=parent_handles[id]};
		owned[id].hw=(clk_hw){.name=clocks[id].name,.ops=qcom_clock_ops(clocks[id].type),
			.parents=parent_hws[id],.num_parents=clocks[id].parent_count,.private=&owned[id]};
		hws[id]=&owned[id].hw;
	}
	/* The firmware root is on the PLL, but its ACTIVE_FLAG never asserts. */
	f->pll_on=true;
	f->latched_source=PARK_TEST_PLL_SOURCE;
	f->regs[PARK_TEST_RCG/4U]=QCOM_RCG_CMD_ROOT_OFF;
	f->regs[(PARK_TEST_RCG+QCOM_RCG_CFG_REG)/4U]=PARK_TEST_PLL_SOURCE<<8;
	f->regs[PARK_TEST_KEPT_PLL_A/4U]=QCOM_PLL_VOTE_FSM_ENA;
	unsigned xo_enable_count=xo->enable_count;
	r=qcom_rcg_initialize(&owned[1]);
	if(!r)
		r=qcom_gcc_handoff_register(&data);
	check(r==ETIMEDOUT&&!data.handoff.registered&&!owned[1].parked&&
		!owned[0].park_vote.hw&&
		!(f->regs[PARK_TEST_KEPT_PLL_B/4U]&BIT(0))&&
		xo->enable_count==xo_enable_count,
		"fail root registration and unwind parents when a voted PLL never becomes active");
	if(data.handoff.registered)
		(void)device_handoff_unregister(&data.handoff);
done:
	free(f);
	#undef check
}

static int release_handoff_count(of_node*node){
	return of_is_compatible(node,"test,gcc-release-handoff")?1:-ENOENT;
}

static int release_handoff_resolve(of_node*node,const char*name,unsigned int index,of_phandle_args*args){
	if(name||index)
		return ENOENT;
	return of_parse_phandle_with_args(node,"test,clocks","#clock-cells",0,args);
}

static struct clk_firmware_binding release_handoff_binding={
	.count=release_handoff_count,.resolve=release_handoff_resolve,
};

/*
 * A probe that defers after registering a clock a firmware consumer still holds
 * (fastboot: the bootloader's USB) must unwind, or the controller never retries.
 */
static __attribute__((noinline)) bool qcom_gcc_release_handoff_test(void){
	const fdt32_t spec[]={cpu_to_fdt32(1),cpu_to_fdt32(0)};
	fdt tree=malloc(2048);
	device supplier={0};
	device consumer={0};
	clk_fixed_rate fixed={0};
	qcom_gcc_data*data=zalloc(sizeof(*data));
	clk_hw**slots=zalloc(sizeof(*slots));
	clk_hw**registered=zalloc(sizeof(*registered));
	clk_hw*hw=NULL;
	bool hw_registered=false;
	bool ok=false;
	int node;
	int r;
	if(!tree||!data||!slots||!registered)
		goto out;
	if(fdt_create_empty_tree(tree,2048)||(node=fdt_add_subnode(tree,0,"clock-provider"))<0||
	   fdt_setprop_u32(tree,node,"#clock-cells",1)||fdt_setprop_u32(tree,node,"phandle",1))
		goto out;
	if((node=fdt_add_subnode(tree,0,"usb"))<0||fdt_setprop(tree,node,"test,clocks",spec,sizeof(spec))||
	   fdt_setprop_string(tree,node,"compatible","test,gcc-release-handoff"))
		goto out;
	r=clk_firmware_binding_register(&release_handoff_binding);
	if(r&&r!=EEXIST)
		goto out;
	strlcpy(supplier.id,"gcc-release-supplier",sizeof(supplier.id));
	supplier.status=DEVICE_STARTED;
	supplier.of=(of_node){.fdt=&tree,.node=fdt_path_offset(tree,"/clock-provider")};
	consumer.status=DEVICE_STARTED;
	consumer.features.early=true;
	consumer.features.logger=true;
	consumer.of=(of_node){.fdt=&tree,.node=fdt_path_offset(tree,"/usb")};
	hw=clk_fixed_rate_init(&fixed,"gcc-release-held",19200000U);
	if(!hw||clk_hw_register(hw))
		goto out;
	hw_registered=true;
	slots[0]=hw;
	registered[0]=hw;
	data->dev=&supplier;
	data->clock_provider=(clk_provider){.dev=&supplier,.of_fdt=tree,.of_node=supplier.of.node,.of_node_valid=true,
		.clocks=slots,.num_clocks=1,.clock_cells=1};
	data->registered_hws=registered;
	data->registered_count=1;
	if((r=clk_boot_handoff_register(&consumer))!=0){
		log_error("release handoff: consumer handoff registration failed: %s",strerror(r));
		goto out;
	}
	if((r=clk_provider_boot_handoff(&data->clock_provider))!=0){
		log_error("release handoff: provider handoff failed: %s",strerror(r));
		goto out;
	}
	if(!clk_hw_boot_protected(hw)){
		log_error("release handoff: the held clock is not boot protected");
		goto out;
	}
	r=qcom_gcc_release(data,false,false,false);
	ok=!r&&!data->registered_count&&!clk_hw_boot_protected(hw);
	if(!ok)
		log_error("release handoff: release returned %s, %u left, protected %d",strerror(r),data->registered_count,
			clk_hw_boot_protected(hw));
	if(!r){
		registered=NULL;
		hw_registered=false;
	}
out:
	clk_boot_handoff_cancel(&consumer);
	if(data&&hw_registered)
		clk_provider_boot_handoff_abort(&data->clock_provider);
	if(hw_registered&&clk_hw_unregister(hw)!=0)
		ok=false;
	free(registered);
	free(slots);
	free(data);
	free(tree);
	return ok;
}

/* A video-like controller whose firmware left the root on a PLL it turned off. */
static int qcom_gcc_shared_park_selftest(void){
	static const qcom_gcc_parent_desc parents[]={
		{.name="park-test-xo",.internal=-1,.input=-1,.config=0},
		{.name="park-test-pll",.internal=-1,.input=-1,.config=PARK_TEST_PLL_SOURCE},
	};
	static const qcom_gcc_rate rates[]={
		{.rate=19200000U,.source=0},
		{.rate=300000000U,.source=PARK_TEST_PLL_SOURCE,.hid=3},
	};
	static const qcom_gcc_clock_desc clocks[]={
		{.name="park-test-mvs0",.type=QCOM_CLK_RCG2,.flags=QCOM_CLK_RCG_SHARED,
			.reg=PARK_TEST_RCG,.width=5,.rate_count=2,.parent_count=2},
		{.name="park-test-boot",.type=QCOM_CLK_RCG2,.flags=QCOM_CLK_RCG_SHARED,
			.reg=PARK_TEST_BOOT,.width=5,.rate_count=2,.parent_count=2},
		{.name="park-test-marked",.type=QCOM_CLK_RCG2,.flags=QCOM_CLK_RCG_SHARED|QCOM_CLK_RCG_NO_INIT_PARK,
			.reg=PARK_TEST_MARKED,.width=5,.rate_count=2,.parent_count=2},
		{.name="park-test-stuck",.type=QCOM_CLK_RCG2,.flags=QCOM_CLK_RCG_SHARED,
			.reg=PARK_TEST_STUCK,.width=5,.rate_count=2,.parent_count=2},
	};
	static const qcom_gcc_gdsc_desc domain={
		.name="park-test-gdsc",.gdscr=PARK_TEST_GDSCR,
		.pwrsts=QCOM_GDSC_PWRSTS_OFF|QCOM_GDSC_PWRSTS_ON,.flags=QCOM_GDSC_POLL_CFG,
	};
	static const qcom_gcc_profile profile={
		.compatible="test,park-videocc",.clocks=clocks,.num_clocks=ARRAY_SIZE(clocks),
		.parents=parents,.num_parents=ARRAY_SIZE(parents),.rates=rates,.num_rates=ARRAY_SIZE(rates),
		.gdscs=&domain,.num_gdscs=1,
	};
	qcom_gcc_park_fixture*f=zalloc(sizeof(*f));
	device dev={0};
	qcom_gcc_bank bank={0};
	qcom_gcc_data data={0};
	qcom_gcc_clock rcg={0},boot_root={0},marked_root={0},stuck_root={0};
	clk*stuck_handles[2]={NULL};
	qcom_gcc_domain gdsc={0};
	clk_fixed_rate xo={0};
	clk_hw pll={0};
	clk_hw*parent_hws[2]={NULL};
	clk*parent_handles[2]={NULL};
	clk handle={0};
	clk_hw*xo_hw=NULL;
	bool xo_registered=false,pll_registered=false,rcg_registered=false;
	unsigned passed=0,failed=0;
	uint32_t*cfg;
	int r;
	#define check(c,w) do{ \
		if(c){ \
			passed++; \
			log_debug("pass: %s",w); \
		}else{ \
			failed++; \
			log_error("FAIL: %s",w); \
		} \
	}while(0)
	check(f!=NULL,"allocate the shared RCG park fixture");
	if(!f)goto done;
	bank=(qcom_gcc_bank){.base=(uint8_t*)f->regs,.size=sizeof(f->regs),.read=qcom_gcc_park_read,.context=f};
	data=(qcom_gcc_data){.dev=&dev,.profile=&profile,.banks=&bank,.num_banks=1};
	spinlock_init(&data.lock);
	xo_hw=clk_fixed_rate_init(&xo,"park-test-xo",19200000U);
	xo_registered=xo_hw&&clk_hw_register(xo_hw)==0;
	pll=(clk_hw){.name="park-test-pll",.ops=&qcom_gcc_park_pll_ops,.private=f};
	pll_registered=clk_hw_register(&pll)==0;
	check(xo_registered&&pll_registered,"register the XO and PLL inputs");
	if(!xo_registered||!pll_registered)goto done;
	parent_hws[0]=xo_hw;
	parent_hws[1]=&pll;
	rcg=(qcom_gcc_clock){.owner=&data,.desc=&clocks[0],.parent_hws=parent_hws,.parent_handles=parent_handles};
	rcg.hw=(clk_hw){.name=clocks[0].name,.ops=qcom_clock_ops(QCOM_CLK_RCG2),.parents=parent_hws,.num_parents=2,.private=&rcg};
	boot_root=(qcom_gcc_clock){.owner=&data,.desc=&clocks[1]};
	boot_root.hw=(clk_hw){.name=clocks[1].name,.ops=qcom_clock_ops(QCOM_CLK_RCG2),.private=&boot_root};
	boot_root.hw.boot_handoff_count=1;
	marked_root=(qcom_gcc_clock){.owner=&data,.desc=&clocks[2],.parent_hws=parent_hws,.parent_handles=parent_handles};
	marked_root.hw=(clk_hw){.name=clocks[2].name,.ops=qcom_clock_ops(QCOM_CLK_RCG2),.parents=parent_hws,.num_parents=2,.private=&marked_root};
	f->regs[PARK_TEST_RCG/4U]=QCOM_RCG_CMD_ROOT_OFF;
	f->regs[(PARK_TEST_RCG+QCOM_RCG_CFG_REG)/4U]=0x101U;
	f->regs[PARK_TEST_BOOT/4U]=QCOM_RCG_CMD_ROOT_OFF;
	f->regs[(PARK_TEST_BOOT+QCOM_RCG_CFG_REG)/4U]=0x101U;
	f->regs[PARK_TEST_MARKED/4U]=QCOM_RCG_CMD_ROOT_OFF;
	f->regs[(PARK_TEST_MARKED+QCOM_RCG_CFG_REG)/4U]=0x101U;
	f->regs[PARK_TEST_GDSCR/4U]=QCOM_GDSC_SW_COLLAPSE;
	f->power_down_completes=true;
	f->latched_source=PARK_TEST_PLL_SOURCE;
	cfg=&f->regs[(PARK_TEST_RCG+QCOM_RCG_CFG_REG)/4U];
	r=qcom_rcg_initialize(&rcg);
	check(!r&&*cfg==((uint32_t)clocks[0].safe_src<<8)&&rcg.parked&&rcg.parked_valid&&
		rcg.parked_cfg==((uint32_t)clocks[0].safe_src<<8)&&!f->pll_on,
		"park a shared root left on a stopped PLL at its safe source during registration");
	check(!qcom_rcg_initialize(&boot_root)&&!boot_root.parked&&
		f->regs[(PARK_TEST_BOOT+QCOM_RCG_CFG_REG)/4U]==0x101U,
		"leave a boot-protected shared root unchanged during registration");
	check(!qcom_rcg_initialize(&marked_root)&&marked_root.parked&&marked_root.parked_valid&&
		marked_root.parked_cfg==((uint32_t)clocks[2].safe_src<<8)&&
		f->regs[(PARK_TEST_MARKED+QCOM_RCG_CFG_REG)/4U]==0x101U,
		"construct an AuxOS safe state without writing a NO_INIT_PARK root during registration");
	r=marked_root.hw.ops->enable(&marked_root.hw);
	check(r==EINVAL&&f->regs[(PARK_TEST_MARKED+QCOM_RCG_CFG_REG)/4U]==0x101U,
		"refuse to write a NO_INIT_PARK root before a rate or parent transition");
	r=qcom_rcg_configure(&marked_root,true,clocks[2].safe_src,0,0,0,19200000U);
	check(!r&&marked_root.software_cfg_ready&&marked_root.rate_requested&&
		f->regs[(PARK_TEST_MARKED+QCOM_RCG_CFG_REG)/4U]==0x101U,
		"build the NO_INIT_PARK state from an explicit software rate");
	r=marked_root.hw.ops->enable(&marked_root.hw);
	check(!r&&f->regs[(PARK_TEST_MARKED+QCOM_RCG_CFG_REG)/4U]==
		((uint32_t)clocks[2].safe_src<<8),
		"write the NO_INIT_PARK root only after its software state is explicit");
	if(!r)marked_root.hw.ops->disable(&marked_root.hw);
	/* The clock core skips a request that matches what a root reports, so an unclaimed root reports nothing. */
	if(clk_hw_register(&marked_root.hw)==0){
		clk marked_handle={.hw=&marked_root.hw};
		uint32_t*marked_cfg=&f->regs[(PARK_TEST_MARKED+QCOM_RCG_CFG_REG)/4U];
		uint32_t live;
		r=qcom_rcg_initialize(&marked_root);
		check(!r&&!clk_get_rate(&marked_handle)&&!clk_get_parent(&marked_handle),
			"report a NO_INIT_PARK root nobody requested as having no rate and no source");
		live=*marked_cfg;
		r=clk_set_rate(&marked_handle,19200000U);
		check(!r&&marked_root.software_cfg_ready&&*marked_cfg==live,
			"claim a NO_INIT_PARK root by asking for the rate of its safe source");
		r=clk_prepare_enable(&marked_handle);
		check(!r&&*marked_cfg==((uint32_t)clocks[2].safe_src<<8),
			"enable that root through the clock core after the request");
		if(!r)
			clk_disable_unprepare(&marked_handle);
		r=qcom_rcg_initialize(&marked_root);
		live=*marked_cfg;
		check(!r&&!marked_root.software_cfg_ready,"return the NO_INIT_PARK root to its unclaimed state");
		r=clk_set_parent(&marked_handle,xo_hw);
		check(!r&&marked_root.software_cfg_ready&&*marked_cfg==live,
			"claim a NO_INIT_PARK root by selecting the parent of its safe source");
		r=clk_prepare_enable(&marked_handle);
		check(!r&&*marked_cfg==((uint32_t)clocks[2].safe_src<<8),
			"enable that root through the clock core after the parent request");
		if(!r)
			clk_disable_unprepare(&marked_handle);
		if(clk_hw_unregister(&marked_root.hw)!=0)
			failed++;
	}else check(false,"register the NO_INIT_PARK root with the clock core");
	gdsc=(qcom_gcc_domain){.owner=&data,.desc=&domain};
	gdsc.domain=(power_domain){.name=domain.name,.ops=&qcom_gdsc_ops,.private=&gdsc};
	r=qcom_gdsc_ops.power_on(&gdsc.domain);
	check(!r&&!(f->regs[PARK_TEST_GDSCR/4U]&QCOM_GDSC_SW_COLLAPSE),
		"power the domain up after its root was parked at registration");
	rcg_registered=clk_hw_register(&rcg.hw)==0;
	check(rcg_registered,"register the parked shared root");
	if(rcg_registered){
		handle=(clk){.hw=&rcg.hw};
		r=clk_set_rate(&handle,300000000U);
		check(!r&&*cfg==((uint32_t)clocks[0].safe_src<<8)&&!f->pll_on,
			"keep a parked root on its safe source until a consumer enables it");
		r=clk_prepare_enable(&handle);
		check(!r&&(*cfg&QCOM_RCG_CFG_SRC_SEL_MASK)==(PARK_TEST_PLL_SOURCE<<8)&&
			(*cfg&qcom_mask(clocks[0].width))==3U&&f->pll_on&&!f->pll_off_at_switch,
			"start the PLL before switching the root to the requested PLL rate");
		check(!rcg.parked_enable_noted,"stay quiet about a parked root whose rate a consumer set");
		if(!r)
			clk_disable_unprepare(&handle);
		check(!r&&*cfg==((uint32_t)clocks[0].safe_src<<8)&&!f->pll_on,
			"park the root again and release the PLL when the consumer disables it");
	}
	r=qcom_gdsc_ops.power_off(&gdsc.domain);
	check(!r&&(f->regs[PARK_TEST_GDSCR/4U]&QCOM_GDSC_SW_COLLAPSE),"power the domain down");
	/* A root left on the stopped PLL keeps the domain from finishing power-up. */
	*cfg=0x101U;
	f->power_down_seen=false;
	r=qcom_gdsc_ops.power_on(&gdsc.domain);
	check(r==ETIMEDOUT&&(f->regs[PARK_TEST_GDSCR/4U]&QCOM_GDSC_SW_COLLAPSE)&&f->power_down_seen,
		"wait for power-down to complete after a failed power-up");
	f->power_down_completes=false;
	f->power_down_seen=false;
	r=qcom_gdsc_ops.power_on(&gdsc.domain);
	check(r==ENOTRECOVERABLE&&(f->regs[PARK_TEST_GDSCR/4U]&QCOM_GDSC_SW_COLLAPSE)&&!f->power_down_seen,
		"report an unrecoverable domain when power-down does not complete after a failed power-up");
	/* A root whose update never completes, as a CRM-owned camera root after Android. */
	stuck_root=(qcom_gcc_clock){.owner=&data,.desc=&clocks[3],.parent_hws=parent_hws,.parent_handles=stuck_handles};
	stuck_root.hw=(clk_hw){.name=clocks[3].name,.ops=qcom_clock_ops(QCOM_CLK_RCG2),.parents=parent_hws,.num_parents=2,
		.private=&stuck_root};
	f->regs[PARK_TEST_STUCK/4U]=QCOM_RCG_CMD_ROOT_OFF;
	f->regs[(PARK_TEST_STUCK+QCOM_RCG_CFG_REG)/4U]=0x101U;
	r=qcom_rcg_initialize(&stuck_root);
	check(r==ETIMEDOUT&&!stuck_root.parked&&!stuck_root.parked_valid&&
		(f->regs[PARK_TEST_STUCK/4U]&QCOM_RCG_CMD_UPDATE),
		"fail registration when a shared root leaves its update pending");
	r=stuck_root.hw.ops->enable(&stuck_root.hw);
	check(r==EINVAL,"refuse to enable a root left unknown before a consumer sets its rate");
	f->stuck_released=true;
	r=qcom_rcg_configure(&stuck_root,true,0,1U,0,0,19200000U);
	check(!r&&f->regs[(PARK_TEST_STUCK+QCOM_RCG_CFG_REG)/4U]==1U&&stuck_root.parked_valid&&
		stuck_root.parked_cfg==1U&&stuck_root.rate_requested,
		"reprogram the source and divider of a root left unknown when a consumer sets its rate");
	{
		/* The downstream camera CRM owns these roots: software never parks them at registration. */
		static const char*const crm_roots[]={
			"cam_cc_camnoc_rt_axi_clk_src","cam_cc_cphy_rx_clk_src","cam_cc_csid_clk_src",
			"cam_cc_tfe_0_clk_src","cam_cc_tfe_1_clk_src","cam_cc_tfe_2_clk_src",
		};
		const qcom_gcc_profile*camcc=qcom_gcc_find_compatible_profile(&qcom_gcc_sdm845_profiles,"qcom,sm8750-camcc");
		const qcom_gcc_profile*legacy_disp=qcom_gcc_find_compatible_profile(&qcom_gcc_sdm845_profiles,"qcom,sdm845-dispcc");
		const qcom_gcc_profile*dispcc=qcom_gcc_find_compatible_profile(&qcom_gcc_display_profiles,"qcom,sm8750-dispcc");
		unsigned marked=0,legacy_marked=0,disp_marked=0;
		for(unsigned i=0;camcc&&i<ARRAY_SIZE(crm_roots);i++)
			for(unsigned id=0;id<camcc->num_clocks;id++)
				if(camcc->clocks[id].name&&!strcmp(camcc->clocks[id].name,crm_roots[i])&&
				   (camcc->clocks[id].flags&QCOM_CLK_RCG_NO_INIT_PARK))
					marked++;
		for(unsigned id=0;legacy_disp&&id<legacy_disp->num_clocks;id++)
			if(legacy_disp->clocks[id].name&&!strcmp(legacy_disp->clocks[id].name,"disp_cc_mdss_mdp_clk_src")&&
			   (legacy_disp->clocks[id].flags&QCOM_CLK_RCG_NO_INIT_PARK))
				legacy_marked++;
		for(unsigned id=0;dispcc&&id<dispcc->num_clocks;id++)
			if(dispcc->clocks[id].name&&!strcmp(dispcc->clocks[id].name,"disp_cc_mdss_mdp_clk_src")&&
			   (dispcc->clocks[id].flags&QCOM_CLK_RCG_NO_INIT_PARK))
				disp_marked++;
		check(camcc&&marked==ARRAY_SIZE(crm_roots)&&legacy_marked==1U&&disp_marked==1U,
			"leave every retained camera and display root unparked at registration");
		check(qcom_gcc_sdm845_profiles.num_registration_supplies==3&&
			!strcmp(qcom_gcc_sdm845_profiles.registration_supplies[0].name,"vdd_mm")&&
			qcom_gcc_display_profiles.num_registration_supplies==2&&
			!strcmp(qcom_gcc_display_profiles.registration_supplies[0].name,"vdd_mm"),
			"vote the multimedia rails of the SM8750 camera and display controllers while they register");
		check(qcom_gcc_registration_unvote_retry_test(),
			"keep a registration rail whose disable fails so the cleanup can retry it");
	}
	check(qcom_gcc_release_handoff_test(),
		"unwind a probe that defers while a firmware consumer still holds one of its clocks");
	qcom_gcc_park_kept_pll_test(xo_hw,&passed,&failed);
	qcom_gcc_park_voted_pll_test(xo_hw,&passed,&failed);
done:
	if(rcg_registered&&clk_hw_unregister(&rcg.hw)!=0)
		failed++;
	if(pll_registered&&clk_hw_unregister(&pll)!=0)
		failed++;
	if(xo_registered&&clk_hw_unregister(xo_hw)!=0)
		failed++;
	free(f);
	log_info("=== Qualcomm shared RCG park self test: %u passed, %u failed ===",passed,failed);
	#undef check
	return failed?EIO:0;
}

#define HANDOFF_TEST_GDSC_A 0x10U
#define HANDOFF_TEST_GDSC_B 0x20U
#define HANDOFF_TEST_GDSC_C 0x30U
#define HANDOFF_TEST_RCG 0x40U
/* A votable domain reports PWR_ON in its hw_ctrl register, not in GDSCR. */
#define HANDOFF_TEST_GDSC_D 0x60U
#define HANDOFF_TEST_GDSC_D_STATUS 0x68U
/* The register values left behind by a video GDSC whose root had no clock. */
#define HANDOFF_TEST_MID_GDSCR 0x6a226800U
#define HANDOFF_TEST_MID_CFG 0x050e0000U

typedef struct qcom_gcc_handoff_fake{
	uint32_t*regs;
	unsigned drained;
	unsigned stopped;
	bool switch_in_drain;
	bool switch_in_stop;
}qcom_gcc_handoff_fake;

typedef struct qcom_gcc_handoff_regs{
	uint32_t*regs;
	uint32_t toggle_reg;
	unsigned toggle_reads;
	uint32_t error_reg;
	/* The hardware finishes an update of this root by its next read. */
	uint32_t update_reg;
	unsigned updates;
}qcom_gcc_handoff_regs;

static unsigned handoff_sequence;
static unsigned handoff_errors;
static char handoff_error_text[160];
static unsigned handoff_debug_lines;
static char handoff_debug_text[160];
/* Every record of the controller under test, whatever its level. */
static unsigned handoff_records;

static int qcom_gcc_handoff_read(void*context,uint32_t reg,uint32_t*value){
	qcom_gcc_handoff_regs*fixture=context;
	if(fixture->error_reg&&reg==fixture->error_reg)
		return EIO;
	if(fixture->update_reg&&reg==fixture->update_reg&&(fixture->regs[reg/4U]&QCOM_RCG_CMD_UPDATE)){
		fixture->regs[reg/4U]&=~QCOM_RCG_CMD_UPDATE;
		fixture->updates++;
	}
	*value=fixture->regs[reg/4U];
	if(fixture->toggle_reg&&reg==fixture->toggle_reg&&fixture->toggle_reads++==1U)
		*value&=~QCOM_GDSC_POWER_ON;
	return 0;
}

static bool qcom_gcc_handoff_log(log_level level,const char*text,size_t length,void*data){
	(void)data;
	if(strstr(text,"gcc-handoff-test:"))
		handoff_records++;
	if(!strstr(text,"at handoff"))
		return true;
	length=MIN(length,sizeof(handoff_error_text)-1);
	if(level==LOG_DEBUG){
		handoff_debug_lines++;
		memcpy(handoff_debug_text,text,length);
		handoff_debug_text[length]=0;
	}else if(level==LOG_ERROR){
		handoff_errors++;
		memcpy(handoff_error_text,text,length);
		handoff_error_text[length]=0;
	}
	return true;
}

static void qcom_gcc_handoff_set(uint32_t*regs,uint32_t gdscr,uint32_t value,uint32_t cfg){
	regs[gdscr/4U]=value;
	regs[(gdscr+QCOM_GDSC_CFG_OFFSET)/4U]=cfg;
}

/*
 * A stop must fail with the right error and leave the reason in the controller without writing a log line: a line is
 * formatted into an allocation, which a stop must never make, and it is recorded at any level once DEBUG is on.
 */
static bool qcom_gcc_handoff_stop_fails(qcom_gcc_data*data,int error,qcom_gcc_handoff_fault_kind kind,const char*name,
	uint32_t first,uint32_t second){
	const qcom_gcc_handoff_fault*fault=&data->handoff_fault;
	int r;
	handoff_records=handoff_errors=0;
	r=data->handoff.ops->stop(&data->handoff,data);
	return r==error&&!handoff_records&&!handoff_errors&&fault->kind==kind&&fault->error==error&&
		fault->name&&!strcmp(fault->name,name)&&fault->first==first&&fault->second==second;
}

static int qcom_gcc_handoff_fake_prepare(device_handoff_participant*participant,void**prepared){
	*prepared=participant->context;
	return 0;
}

static int qcom_gcc_handoff_fake_drain(device_handoff_participant*participant,void*prepared){
	qcom_gcc_handoff_fake*fake=prepared;
	(void)participant;
	fake->drained=++handoff_sequence;
	if(fake->switch_in_drain)
		qcom_gcc_handoff_set(fake->regs,HANDOFF_TEST_GDSC_A,HANDOFF_TEST_MID_GDSCR,HANDOFF_TEST_MID_CFG);
	return 0;
}

static void qcom_gcc_handoff_fake_rollback(device_handoff_participant*participant,void*prepared){
	(void)participant;
	(void)prepared;
}

static void qcom_gcc_handoff_fake_release(device_handoff_participant*participant,void*prepared){
	(void)participant;
	(void)prepared;
}

/* A consumer that switches a domain while it stops, after the drain checks ran. */
static int qcom_gcc_handoff_fake_stop(device_handoff_participant*participant,void*prepared){
	qcom_gcc_handoff_fake*fake=prepared;
	(void)participant;
	fake->stopped=++handoff_sequence;
	if(fake->switch_in_stop)
		qcom_gcc_handoff_set(fake->regs,HANDOFF_TEST_GDSC_A,HANDOFF_TEST_MID_GDSCR,HANDOFF_TEST_MID_CFG);
	return 0;
}

static const device_handoff_ops qcom_gcc_handoff_fake_ops={
	.prepare=qcom_gcc_handoff_fake_prepare,
	.drain=qcom_gcc_handoff_fake_drain,
	.rollback=qcom_gcc_handoff_fake_rollback,
	.release=qcom_gcc_handoff_fake_release,
	.stop=qcom_gcc_handoff_fake_stop,
};

/* The SM8750 display domains as the tables define them: mdss_gdsc completes through CFG, mdss_int2_gdsc is hardware controlled. */
static __attribute__((noinline)) bool qcom_gcc_display_handoff_test(void){
	const qcom_gcc_profile*profile=qcom_gcc_find_compatible_profile(&qcom_gcc_display_profiles,"qcom,sm8750-dispcc");
	const qcom_gcc_gdsc_desc*mdss=NULL,*int2=NULL;
	qcom_gcc_domain domains[2]={0};
	qcom_gcc_data data={0};
	qcom_gcc_bank bank={0};
	device dev={0};
	uint32_t*regs=zalloc(0x10000U);
	bool registered=false,ok=false;
	for(unsigned id=0;profile&&id<profile->num_gdscs;id++){
		if(!strcmp(profile->gdscs[id].name,"mdss_gdsc"))
			mdss=&profile->gdscs[id];
		if(!strcmp(profile->gdscs[id].name,"mdss_int2_gdsc"))
			int2=&profile->gdscs[id];
	}
	if(!regs||!mdss||!int2||profile->num_gdscs!=ARRAY_SIZE(domains))
		goto out;
	if(!(mdss->flags&QCOM_GDSC_POLL_CFG)||!(int2->flags&QCOM_GDSC_HW_CTRL)||
	   !(int2->flags&QCOM_GDSC_POLL_CFG))
		goto out;
	strlcpy(dev.id,"gcc-display-handoff-test",sizeof(dev.id));
	bank=(qcom_gcc_bank){.base=(uint8_t*)regs,.size=0x10000U};
	data=(qcom_gcc_data){.dev=&dev,.profile=profile,.banks=&bank,.num_banks=1,.domains=domains};
	spinlock_init(&data.lock);
	for(unsigned id=0;id<ARRAY_SIZE(domains);id++)
		domains[id]=(qcom_gcc_domain){.owner=&data,.desc=&profile->gdscs[id],.touched=true};
	if(qcom_gcc_handoff_register(&data))
		goto out;
	registered=true;
	qcom_gcc_handoff_set(regs,mdss->gdscr,QCOM_GDSC_POWER_ON,0);
	qcom_gcc_handoff_set(regs,int2->gdscr,QCOM_GDSC_SW_COLLAPSE,QCOM_GDSC_POWER_DOWN_COMPLETE);
	if(data.handoff.ops->drain(&data.handoff,&data)!=ENOTRECOVERABLE)
		goto out;
	qcom_gcc_handoff_set(regs,mdss->gdscr,QCOM_GDSC_POWER_ON,QCOM_GDSC_POWER_UP_COMPLETE);
	if(data.handoff.ops->drain(&data.handoff,&data))
		goto out;
	ok=true;
out:
	if(registered&&device_handoff_unregister(&data.handoff))
		ok=false;
	free(regs);
	return ok;
}

/* A controller whose only hardware state is a root still registers the handoff check that samples it. */
static __attribute__((noinline)) bool qcom_gcc_root_handoff_probe_test(void){
	static const qcom_gcc_clock_desc root={.name="gcc-root-handoff-rcg",.type=QCOM_CLK_RCG2,.width=5};
	const qcom_gcc_profile profile={.compatible="qcom,root-handoff-test",.num_banks=1,
		.clocks=&root,.num_clocks=1};
	const qcom_gcc_profile*profiles[]={&profile};
	const qcom_gcc_profile_group group={.profiles=profiles,.count=1};
	of_match match={profile.compatible,&group},*found=NULL;
	qcom_gcc_data data={0};
	uint32_t regs[16]={0};
	device_mem resource={.base=(uintptr_t)regs,.length=sizeof(regs)};
	device dev={.data=&data,.res=&resource,.of={.match=&match}};
	char blob[512];
	fdt tree=blob;
	const driver*drv=NULL;
	bool probed=false,ok=false;
	strlcpy(dev.id,"gcc-root-handoff-probe",sizeof(dev.id));
	if(fdt_create_empty_tree(tree,sizeof(blob))||
	   fdt_setprop_string(tree,0,"compatible","qcom,sc8280xp-gpucc"))
		goto out;
	dev.of.fdt=&tree,dev.of.node=0;
	drv=driver_find_by_node(tree,0,&found);
	if(!drv||drv->probe(&dev))
		goto out;
	probed=true;
	if(profile.num_gdscs||!data.handoff.registered)
		goto out;
	if(data.handoff.ops->drain(&data.handoff,&data))
		goto out;
	regs[0]=QCOM_RCG_CMD_UPDATE;
	if(data.handoff.ops->drain(&data.handoff,&data)!=ENOTRECOVERABLE)
		goto out;
	regs[0]=0;
	ok=true;
out:
	if(probed&&drv->remove(&dev))
		ok=false;
	if(data.handoff.registered)
		ok=false;
	return ok;
}

/* The domains AuxOS touched are checked after every other participant, at drain and at stop. */
static int qcom_gcc_handoff_selftest(void){
	static const qcom_gcc_gdsc_desc gdscs[]={
		{.name="handoff-test-a",.gdscr=HANDOFF_TEST_GDSC_A,.flags=QCOM_GDSC_POLL_CFG,
			.pwrsts=QCOM_GDSC_PWRSTS_OFF|QCOM_GDSC_PWRSTS_ON},
		{.name="handoff-test-b",.gdscr=HANDOFF_TEST_GDSC_B,.flags=QCOM_GDSC_POLL_CFG,
			.pwrsts=QCOM_GDSC_PWRSTS_OFF|QCOM_GDSC_PWRSTS_ON},
		{.name="handoff-test-c",.gdscr=HANDOFF_TEST_GDSC_C,
			.pwrsts=QCOM_GDSC_PWRSTS_OFF|QCOM_GDSC_PWRSTS_ON},
		{.name="handoff-test-d",.gdscr=HANDOFF_TEST_GDSC_D,.hw_ctrl=HANDOFF_TEST_GDSC_D_STATUS,
			.flags=QCOM_GDSC_VOTABLE|QCOM_GDSC_HW_CTRL,.pwrsts=QCOM_GDSC_PWRSTS_OFF|QCOM_GDSC_PWRSTS_ON},
	};
	static const qcom_gcc_clock_desc clocks[]={
		{.name="handoff-test-rcg",.type=QCOM_CLK_RCG2,.reg=HANDOFF_TEST_RCG},
	};
	static const qcom_gcc_clock_desc panel_clocks[]={
		{.name="handoff-test-byte",.type=QCOM_CLK_RCG2_BYTE,.reg=HANDOFF_TEST_RCG},
		{.name="handoff-test-pixel",.type=QCOM_CLK_RCG2_PIXEL,.reg=HANDOFF_TEST_RCG},
	};
	static const qcom_gcc_profile profile={
		.compatible="test,handoff-gdsc",.clocks=clocks,.num_clocks=ARRAY_SIZE(clocks),
		.gdscs=gdscs,.num_gdscs=ARRAY_SIZE(gdscs),
	};
	uint32_t*regs=zalloc(0x100U);
	device dev={0};
	qcom_gcc_bank bank={0};
	qcom_gcc_data data={0};
	qcom_gcc_domain domains[ARRAY_SIZE(gdscs)]={0};
	qcom_gcc_clock clock={0};
	qcom_gcc_handoff_regs handoff_regs={0};
	qcom_gcc_handoff_fake consumer_state={0},translator_state={0},iommu_state={0};
	device_handoff_participant*consumer_link[1];
	device_handoff_participant consumer={.name="gcc-handoff-consumer",.ops=&qcom_gcc_handoff_fake_ops,
		.context=&consumer_state};
	device_handoff_participant translator={.name="gcc-handoff-translator",.ops=&qcom_gcc_handoff_fake_ops,
		.context=&translator_state,.phase=DEVICE_HANDOFF_INTERRUPT_TRANSLATOR,
		.suppliers=consumer_link,.supplier_count=1};
	device_handoff_participant iommu={.name="gcc-handoff-iommu",.ops=&qcom_gcc_handoff_fake_ops,
		.context=&iommu_state,.phase=DEVICE_HANDOFF_IOMMU};
	device_handoff_participant*dependent_link[1];
	device_handoff_participant dependent={.name="gcc-handoff-dependent",.ops=&qcom_gcc_handoff_fake_ops,
		.context=&iommu_state,.suppliers=dependent_link,.supplier_count=1};
	const device_handoff_ops*ops;
	log_backend*backend=NULL;
	device_handoff_plan*plan=NULL;
	log_level saved_level=LOG_INFO;
	char expected[96];
	bool level_raised=false;
	bool gcc_registered=false,consumer_registered=false,translator_registered=false,iommu_registered=false;
	unsigned passed=0,failed=0;
	int r;
	#define check(c,w) do{ \
		if(c){ \
			passed++; \
			log_debug("pass: %s",w); \
		}else{ \
			failed++; \
			log_error("FAIL: %s",w); \
		} \
	}while(0)
	check(regs!=NULL,"allocate the handoff GDSC fixture");
	if(!regs)goto done;
	strlcpy(dev.id,"gcc-handoff-test",sizeof(dev.id));
	bank=(qcom_gcc_bank){.base=(uint8_t*)regs,.size=0x100U};
	handoff_regs.regs=regs;
	bank.read=qcom_gcc_handoff_read;
	bank.context=&handoff_regs;
	data=(qcom_gcc_data){.dev=&dev,.profile=&profile,.banks=&bank,.num_banks=1,.clocks=&clock,
		.domains=domains};
	spinlock_init(&data.lock);
	clock=(qcom_gcc_clock){.owner=&data,.desc=&clocks[0]};
	for(unsigned id=0;id<ARRAY_SIZE(gdscs);id++)
		domains[id]=(qcom_gcc_domain){.owner=&data,.desc=&gdscs[id]};
	consumer_state.regs=translator_state.regs=iommu_state.regs=regs;
	backend=log_register_flush_cb_no_replay("gcc-handoff-model",LOG_DEBUG,qcom_gcc_handoff_log,NULL);
	check(backend!=NULL,"capture handoff errors");
	r=qcom_gcc_handoff_register(&data);
	gcc_registered=!r;
	check(gcc_registered&&data.handoff.phase==DEVICE_HANDOFF_CLOCK_POWER,
		"register the GDSC check in the clock/power handoff phase");
	if(!gcc_registered||!backend)goto done;
	ops=data.handoff.ops;
	dependent_link[0]=&data.handoff;
	check(device_handoff_register(&dependent)==EINVAL,"refuse a participant that depends on a clock/power checker");
	handoff_errors=0;
	qcom_gcc_handoff_set(regs,HANDOFF_TEST_GDSC_C,HANDOFF_TEST_MID_GDSCR,HANDOFF_TEST_MID_CFG);
	check(!ops->drain(&data.handoff,&data)&&!ops->stop(&data.handoff,&data)&&!handoff_errors,
		"leave a domain AuxOS never touched unchecked");
	for(unsigned id=0;id<ARRAY_SIZE(domains);id++)
		domains[id].touched=true;
	qcom_gcc_handoff_set(regs,HANDOFF_TEST_GDSC_A,QCOM_GDSC_POWER_ON,QCOM_GDSC_POWER_UP_COMPLETE);
	qcom_gcc_handoff_set(regs,HANDOFF_TEST_GDSC_B,QCOM_GDSC_SW_COLLAPSE,QCOM_GDSC_POWER_DOWN_COMPLETE);
	regs[HANDOFF_TEST_GDSC_C/4U]=QCOM_GDSC_POWER_ON;
	regs[HANDOFF_TEST_GDSC_D/4U]=QCOM_GDSC_SW_COLLAPSE;
	regs[HANDOFF_TEST_GDSC_D_STATUS/4U]=QCOM_GDSC_POWER_ON;
	check(!ops->drain(&data.handoff,&data)&&!ops->stop(&data.handoff,&data)&&!handoff_errors,
		"pass touched domains with completion bits or a stable PWR_ON");
	handoff_errors=0;
	handoff_regs.toggle_reg=HANDOFF_TEST_GDSC_C;
	handoff_regs.toggle_reads=0;
	qcom_gcc_handoff_set(regs,HANDOFF_TEST_GDSC_C,QCOM_GDSC_POWER_ON,0);
	r=ops->drain(&data.handoff,&data);
	check(r==ENOTRECOVERABLE&&handoff_errors>=1U&&strstr(handoff_error_text,"PWR_ON changed"),
		"reject a non-POLL_CFG domain whose PWR_ON changes while sampled");
	handoff_errors=0;
	handoff_regs.toggle_reg=HANDOFF_TEST_GDSC_D_STATUS;
	handoff_regs.toggle_reads=0;
	regs[HANDOFF_TEST_GDSC_C/4U]=QCOM_GDSC_POWER_ON;
	r=ops->drain(&data.handoff,&data);
	check(r==ENOTRECOVERABLE&&handoff_errors==1U&&strstr(handoff_error_text,"handoff-test-d")&&
		strstr(handoff_error_text,"PWR_ON changed"),
		"sample the hw_ctrl status register of a domain that reports PWR_ON there");
	handoff_regs.toggle_reg=0;
	/* The domain's own GDSCR is only recorded: the status register alone decides. */
	saved_level=log_level_get();
	level_raised=!log_level_set(LOG_DEBUG);
	check(level_raised,"raise the log level so the debug record of a domain can be captured");
	handoff_errors=handoff_debug_lines=0;
	handoff_debug_text[0]=0;
	snprintf(expected,sizeof(expected),"handoff-test-d at handoff: GDSCR %#x status %#x",
		(uint32_t)QCOM_GDSC_SW_COLLAPSE,(uint32_t)QCOM_GDSC_POWER_ON);
	r=ops->drain(&data.handoff,&data);
	check(!r&&!handoff_errors&&handoff_debug_lines==1U&&strstr(handoff_debug_text,expected),
		"record both registers of a domain whose GDSCR and status register differ without failing it");
	regs[HANDOFF_TEST_GDSC_D/4U]=QCOM_GDSC_POWER_ON;
	handoff_debug_lines=0;
	handoff_debug_text[0]=0;
	snprintf(expected,sizeof(expected),"handoff-test-d at handoff: GDSCR %#x status %#x",
		(uint32_t)QCOM_GDSC_POWER_ON,(uint32_t)QCOM_GDSC_POWER_ON);
	r=ops->drain(&data.handoff,&data);
	check(!r&&!handoff_errors&&handoff_debug_lines==1U&&strstr(handoff_debug_text,expected),
		"record both registers of a domain that reports PWR_ON in both");
	regs[HANDOFF_TEST_GDSC_D/4U]=QCOM_GDSC_SW_COLLAPSE;
	regs[HANDOFF_TEST_GDSC_D_STATUS/4U]=QCOM_GDSC_SW_COLLAPSE;
	handoff_debug_lines=0;
	r=ops->drain(&data.handoff,&data);
	check(!r&&!handoff_errors&&handoff_debug_lines==1U,"pass a domain that reports PWR_ON in neither register");
	regs[HANDOFF_TEST_GDSC_D_STATUS/4U]=QCOM_GDSC_POWER_ON;
	/* With DEBUG on, a drain of the same state is seen in the record count, so silence from a stop is meaningful. */
	handoff_records=0;
	r=ops->drain(&data.handoff,&data);
	check(!r&&handoff_records>=1U,"count the records a drain writes at DEBUG, as the reference for a silent stop");
	handoff_records=handoff_errors=0;
	r=ops->stop(&data.handoff,&data);
	check(!r&&!handoff_records&&!handoff_errors&&data.handoff_fault.kind==QCOM_GCC_HANDOFF_NONE,
		"stop a healthy handoff at DEBUG without writing any log record");
	handoff_regs.toggle_reg=HANDOFF_TEST_GDSC_D_STATUS;
	handoff_regs.toggle_reads=0;
	check(qcom_gcc_handoff_stop_fails(&data,ENOTRECOVERABLE,QCOM_GCC_HANDOFF_GDSC_PWR_ON_CHANGED,"handoff-test-d",
		QCOM_GDSC_POWER_ON,0),"fail a stop on a changing hw_ctrl PWR_ON and keep both samples without logging");
	handoff_regs.toggle_reg=0;
	handoff_regs.error_reg=HANDOFF_TEST_GDSC_D_STATUS;
	check(qcom_gcc_handoff_stop_fails(&data,EIO,QCOM_GCC_HANDOFF_GDSC_UNREADABLE,"handoff-test-d",0,0),
		"fail a stop on an unreadable status register and keep the error without logging");
	handoff_regs.error_reg=0;
	qcom_gcc_handoff_set(regs,HANDOFF_TEST_GDSC_A,HANDOFF_TEST_MID_GDSCR,HANDOFF_TEST_MID_CFG);
	check(qcom_gcc_handoff_stop_fails(&data,ENOTRECOVERABLE,QCOM_GCC_HANDOFF_GDSC_MIDWAY,"handoff-test-a",
		HANDOFF_TEST_MID_GDSCR,HANDOFF_TEST_MID_CFG),
		"fail a stop on a domain left mid power-up and keep its GDSCR and CFG without logging");
	regs[HANDOFF_TEST_RCG/4U]=QCOM_RCG_CMD_UPDATE;
	check(qcom_gcc_handoff_stop_fails(&data,ENOTRECOVERABLE,QCOM_GCC_HANDOFF_GDSC_MIDWAY,"handoff-test-a",
		HANDOFF_TEST_MID_GDSCR,HANDOFF_TEST_MID_CFG),"keep the first of two faults in a stop");
	qcom_gcc_handoff_set(regs,HANDOFF_TEST_GDSC_A,QCOM_GDSC_POWER_ON,QCOM_GDSC_POWER_UP_COMPLETE);
	check(qcom_gcc_handoff_stop_fails(&data,ENOTRECOVERABLE,QCOM_GCC_HANDOFF_RCG_UPDATE_PENDING,"handoff-test-rcg",
		QCOM_RCG_CMD_UPDATE,0),"fail a stop on a pending RCG update and keep CMD and CFG without logging");
	regs[HANDOFF_TEST_RCG/4U]=0;
	regs[(HANDOFF_TEST_RCG+QCOM_RCG_CFG_REG)/4U]=QCOM_RCG_CFG_HW_CLK_CTRL;
	check(qcom_gcc_handoff_stop_fails(&data,ENOTRECOVERABLE,QCOM_GCC_HANDOFF_RCG_HW_CONTROL,"handoff-test-rcg",0,
		QCOM_RCG_CFG_HW_CLK_CTRL),"fail a stop on RCG hardware control and keep CMD and CFG without logging");
	regs[(HANDOFF_TEST_RCG+QCOM_RCG_CFG_REG)/4U]=0;
	handoff_regs.error_reg=HANDOFF_TEST_RCG;
	check(qcom_gcc_handoff_stop_fails(&data,EIO,QCOM_GCC_HANDOFF_RCG_UNREADABLE,"handoff-test-rcg",0,0),
		"fail a stop on an unreadable RCG and keep the error without logging");
	handoff_regs.error_reg=0;
	if(level_raised)
		(void)log_level_set(saved_level);
	regs[HANDOFF_TEST_RCG/4U]=QCOM_RCG_CMD_UPDATE;
	handoff_errors=0;
	r=ops->drain(&data.handoff,&data);
	check(r==ENOTRECOVERABLE&&handoff_errors==1U&&strstr(handoff_error_text,"handoff-test-rcg"),
		"reject a clock handoff while an RCG update is pending");
	regs[HANDOFF_TEST_RCG/4U]=QCOM_RCG_CMD_ROOT_OFF;
	handoff_regs.update_reg=HANDOFF_TEST_RCG;
	regs[(HANDOFF_TEST_RCG+QCOM_RCG_CFG_REG)/4U]=QCOM_RCG_CFG_HW_CLK_CTRL|1U<<8;
	handoff_errors=0;
	r=ops->drain(&data.handoff,&data);
	check(r==ENOTRECOVERABLE&&handoff_errors==1U&&strstr(handoff_error_text,"handoff-test-rcg")&&!handoff_regs.updates,
		"reject a clock handoff while a stopped root that may lose its source is under hardware control");
	regs[(HANDOFF_TEST_RCG+QCOM_RCG_CFG_REG)/4U]=QCOM_RCG_CFG_HW_CLK_CTRL|1U;
	handoff_errors=0;
	r=ops->drain(&data.handoff,&data);
	check(!r&&!handoff_errors&&handoff_regs.updates==1U&&!ops->stop(&data.handoff,&data)&&
		regs[(HANDOFF_TEST_RCG+QCOM_RCG_CFG_REG)/4U]==1U,
		"end the hardware control a previous system left on a root that always has its source");
	regs[HANDOFF_TEST_RCG/4U]=0;
	regs[(HANDOFF_TEST_RCG+QCOM_RCG_CFG_REG)/4U]=QCOM_RCG_CFG_HW_CLK_CTRL|2U<<8|1U;
	handoff_errors=0;
	r=ops->drain(&data.handoff,&data);
	check(!r&&!handoff_errors&&handoff_regs.updates==2U&&!ops->stop(&data.handoff,&data)&&
		regs[(HANDOFF_TEST_RCG+QCOM_RCG_CFG_REG)/4U]==(2U<<8|1U),
		"end the hardware control of a running root and keep its source and divider");
	r=ops->drain(&data.handoff,&data);
	check(!r&&handoff_regs.updates==2U,"leave a root without hardware control alone");
	for(unsigned bit=4;bit<8U;bit++){
		regs[HANDOFF_TEST_RCG/4U]=BIT(bit);
		regs[(HANDOFF_TEST_RCG+QCOM_RCG_CFG_REG)/4U]=QCOM_RCG_CFG_HW_CLK_CTRL|2U<<8|1U;
		handoff_errors=0;
		snprintf(expected,sizeof(expected),"CMD %#x CFG %#x",
			(unsigned)BIT(bit),(unsigned)(QCOM_RCG_CFG_HW_CLK_CTRL|2U<<8|1U));
		r=ops->drain(&data.handoff,&data);
		check(r==ENOTRECOVERABLE&&handoff_errors==1U&&strstr(handoff_error_text,"handoff-test-rcg")&&
			strstr(handoff_error_text,expected)&&handoff_regs.updates==2U&&regs[HANDOFF_TEST_RCG/4U]==BIT(bit)&&
			regs[(HANDOFF_TEST_RCG+QCOM_RCG_CFG_REG)/4U]==(QCOM_RCG_CFG_HW_CLK_CTRL|2U<<8|1U),
			"refuse a root with settings no update took and leave its registers alone");
	}
	for(unsigned source=0;source<2U;source++){
		uint32_t cfg=QCOM_RCG_CFG_HW_CLK_CTRL|source<<8|1U;
		regs[HANDOFF_TEST_RCG/4U]=QCOM_RCG_CMD_ROOT_OFF|BIT(4);
		regs[(HANDOFF_TEST_RCG+QCOM_RCG_CFG_REG)/4U]=cfg;
		handoff_errors=handoff_regs.updates=0;
		r=ops->drain(&data.handoff,&data);
		check(source?r==ENOTRECOVERABLE&&handoff_errors==1U&&!handoff_regs.updates&&
				regs[(HANDOFF_TEST_RCG+QCOM_RCG_CFG_REG)/4U]==cfg:
			!r&&!handoff_errors&&handoff_regs.updates==1U&&!ops->stop(&data.handoff,&data)&&
				regs[(HANDOFF_TEST_RCG+QCOM_RCG_CFG_REG)/4U]==1U,
			source?"refuse a stopped root with new settings whose source may be off":
				"let a stopped root on the source that always runs take its new settings");
	}
	handoff_regs.updates=2U;
	for(unsigned type=0;type<ARRAY_SIZE(panel_clocks);type++){
		clock.desc=&panel_clocks[type];
		regs[HANDOFF_TEST_RCG/4U]=0;
		regs[(HANDOFF_TEST_RCG+QCOM_RCG_CFG_REG)/4U]=QCOM_RCG_CFG_HW_CLK_CTRL|QCOM_RCG_CFG_MODE_DUAL_EDGE|1U<<8|3U;
		regs[(HANDOFF_TEST_RCG+QCOM_RCG_M_REG)/4U]=0x12U;
		regs[(HANDOFF_TEST_RCG+QCOM_RCG_N_REG)/4U]=0xffd3U;
		regs[(HANDOFF_TEST_RCG+QCOM_RCG_D_REG)/4U]=0xffc1U;
		handoff_errors=0;
		r=ops->drain(&data.handoff,&data);
		check(!r&&!handoff_errors&&handoff_regs.updates==3U+type&&!ops->stop(&data.handoff,&data)&&
			regs[(HANDOFF_TEST_RCG+QCOM_RCG_CFG_REG)/4U]==(QCOM_RCG_CFG_MODE_DUAL_EDGE|1U<<8|3U)&&
			regs[(HANDOFF_TEST_RCG+QCOM_RCG_M_REG)/4U]==0x12U&&
			regs[(HANDOFF_TEST_RCG+QCOM_RCG_N_REG)/4U]==0xffd3U&&
			regs[(HANDOFF_TEST_RCG+QCOM_RCG_D_REG)/4U]==0xffc1U,
			"end the hardware control of a panel root and keep its mode, source, divider, M, N and D");
	}
	clock.desc=&clocks[0];
	regs[HANDOFF_TEST_RCG/4U]=0;
	handoff_regs.update_reg=0;
	regs[(HANDOFF_TEST_RCG+QCOM_RCG_CFG_REG)/4U]=QCOM_RCG_CFG_HW_CLK_CTRL;
	handoff_errors=0;
	r=ops->drain(&data.handoff,&data);
	check(r==ETIMEDOUT&&handoff_errors==1U&&strstr(handoff_error_text,"handoff-test-rcg hardware control did not end at handoff"),
		"reject a clock handoff when ending hardware control does not finish");
	regs[HANDOFF_TEST_RCG/4U]=0;
	regs[(HANDOFF_TEST_RCG+QCOM_RCG_CFG_REG)/4U]=0;
	handoff_errors=0;
	qcom_gcc_handoff_set(regs,HANDOFF_TEST_GDSC_A,HANDOFF_TEST_MID_GDSCR,HANDOFF_TEST_MID_CFG);
	r=ops->drain(&data.handoff,&data);
	check(r==ENOTRECOVERABLE&&handoff_errors==1U&&strstr(handoff_error_text,"handoff-test-a")&&
		strstr(handoff_error_text,"0x6a226800")&&strstr(handoff_error_text,"0x50e0000"),
		"fail the drain with the name, GDSCR and CFG of a touched domain left mid power-up");
	consumer_link[0]=&consumer;
	consumer_registered=!device_handoff_register(&consumer);
	translator_registered=consumer_registered&&!device_handoff_register(&translator);
	iommu_registered=!device_handoff_register(&iommu);
	check(consumer_registered&&translator_registered&&iommu_registered,"register fake handoff participants");
	if(!consumer_registered||!translator_registered||!iommu_registered)goto done;
	/* A consumer that leaves the domain mid power-up while it drains. */
	qcom_gcc_handoff_set(regs,HANDOFF_TEST_GDSC_A,QCOM_GDSC_POWER_ON,QCOM_GDSC_POWER_UP_COMPLETE);
	consumer_state.switch_in_drain=true;
	handoff_sequence=handoff_errors=0;
	plan=device_handoff_prepare();
	check(plan!=NULL,"prepare a handoff with the GDSC check and fake participants");
	if(!plan)goto done;
	r=device_handoff_drain(plan);
	check(r==ENOTRECOVERABLE&&consumer_state.drained&&handoff_errors==1U&&
		device_handoff_get_state(plan)==DEVICE_HANDOFF_CANCELLED,
		"cancel the handoff when a consumer's drain leaves a domain mid power-up");
	(void)device_handoff_destroy(plan);
	plan=NULL;
	consumer_state.switch_in_drain=false;
	consumer_state.switch_in_stop=true;
	consumer_state.drained=consumer_state.stopped=0;
	translator_state.drained=translator_state.stopped=0;
	iommu_state.drained=iommu_state.stopped=0;
	qcom_gcc_handoff_set(regs,HANDOFF_TEST_GDSC_A,QCOM_GDSC_POWER_ON,QCOM_GDSC_POWER_UP_COMPLETE);
	handoff_sequence=handoff_errors=0;
	plan=device_handoff_prepare();
	check(plan!=NULL,"prepare the handoff again");
	if(!plan)goto done;
	{
		size_t gcc_at=SIZE_MAX;
		bool last=true;
		int stop_result=0;
		for(size_t i=0;i<plan->count;i++)
			if(plan->records[i].participant==&data.handoff)
				gcc_at=i;
		for(size_t i=0;i<plan->count;i++)
			if(plan->records[i].participant->phase!=DEVICE_HANDOFF_CLOCK_POWER&&i>gcc_at)
				last=false;
		check(gcc_at!=SIZE_MAX&&last,
			"order the GDSC check after every other participant, including a translator that holds a producer");
		/* Drain and stop walk this same order; run the fake participants' share of both. */
		for(size_t i=0;i<plan->count;i++){
			device_handoff_participant*participant=plan->records[i].participant;
			if(participant->ops!=&qcom_gcc_handoff_fake_ops&&participant!=&data.handoff)
				continue;
			r=participant->ops->drain(participant,participant->context);
			if(participant==&data.handoff)
				check(!r&&consumer_state.drained&&translator_state.drained&&iommu_state.drained,
					"drain the GDSC check after the fake participants drained");
		}
		for(size_t i=0;i<plan->count;i++){
			device_handoff_participant*participant=plan->records[i].participant;
			if(participant->ops!=&qcom_gcc_handoff_fake_ops&&participant!=&data.handoff)
				continue;
			r=participant->ops->stop(participant,participant->context);
			if(participant!=&data.handoff)
				continue;
			stop_result=r;
			check(consumer_state.stopped&&translator_state.stopped&&iommu_state.stopped,
				"stop the GDSC check after every fake participant stopped");
		}
		check(stop_result==ENOTRECOVERABLE&&!handoff_errors&&data.handoff_fault.kind==QCOM_GCC_HANDOFF_GDSC_MIDWAY&&
			data.handoff_fault.name&&!strcmp(data.handoff_fault.name,"handoff-test-a")&&
			data.handoff_fault.first==HANDOFF_TEST_MID_GDSCR&&data.handoff_fault.second==HANDOFF_TEST_MID_CFG,
			"catch a domain a consumer left mid power-up in its own stop and keep why without logging");
	}
	(void)device_handoff_destroy(plan);
	plan=NULL;
	check(qcom_gcc_display_handoff_test(),"check the display domains with the completion rule their table gives them");
	check(qcom_gcc_root_handoff_probe_test(),"register the handoff check for a controller that has roots and no domains");
done:
	if(plan)
		(void)device_handoff_destroy(plan);
	if(translator_registered&&device_handoff_unregister(&translator))
		failed++;
	if(consumer_registered&&device_handoff_unregister(&consumer))
		failed++;
	if(iommu_registered&&device_handoff_unregister(&iommu))
		failed++;
	if(gcc_registered&&device_handoff_unregister(&data.handoff))
		failed++;
	if(backend)
		(void)log_unregister_flush_cb(backend);
	free(regs);
	log_info("=== Qualcomm GCC handoff GDSC self test: %u passed, %u failed ===",passed,failed);
	#undef check
	return failed?EIO:0;
}

/*
 * gcc_video_ahb_clk and gcc_video_xo_clk feed VIDEO_CC: Linux gcc-sdm845.c
 * marks them CLK_IS_CRITICAL, and without them the venus GDSC does not
 * power up. They are switched on at probe and never switched off.
 */
static int qcom_gcc_sdm845_critical_selftest(void){
	static const struct{const char*name;uint32_t reg;}critical[]={
		{"gcc_video_ahb_clk",0xb004U},{"gcc_video_xo_clk",0xb028U},
	};
	const qcom_gcc_profile*profile=qcom_gcc_find_compatible_profile(&qcom_gcc_sdm845_profiles,"qcom,gcc-sdm845-v2");
	const size_t size=0x72000U;
	uint32_t*regs=calloc(1,size);
	qcom_gcc_bank bank={.base=(uint8_t*)regs,.size=size};
	qcom_gcc_data data={.profile=profile,.banks=&bank,.num_banks=1};
	unsigned passed=0,failed=0;
	#define check(cond,message)do{\
		if(cond){passed++;log_debug("pass: %s",message);}\
		else{failed++;log_error("FAIL: %s",message);}\
	}while(0)
	check(profile&&!strcmp(profile->compatible,"qcom,gcc-sdm845"),"resolve the vendor SDM845 GCC profile");
	if(!profile||!regs){
		check(regs!=NULL,"allocate the SDM845 GCC register model");
		goto done;
	}
	check(!qcom_gcc_initialize(&data),"run the SDM845 GCC probe initialization");
	for(unsigned i=0;i<ARRAY_SIZE(critical);i++){
		const qcom_gcc_clock_desc*desc=NULL;
		for(unsigned id=0;id<profile->num_clocks;id++)
			if(profile->clocks[id].name&&!strcmp(profile->clocks[id].name,critical[i].name))desc=&profile->clocks[id];
		check(desc&&desc->reg==critical[i].reg&&(desc->flags&QCOM_CLK_NO_DISABLE),"keep a video GCC clock critical");
		check(regs[critical[i].reg/sizeof(uint32_t)]&1U,"switch a critical video GCC clock on at probe");
		if(desc){
			qcom_gcc_clock clock={.owner=&data,.desc=desc};
			clk_hw hw={.name=desc->name,.private=&clock,.ops=qcom_clock_ops(desc->type)};
			if(hw.ops&&hw.ops->disable)hw.ops->disable(&hw);
			check(regs[critical[i].reg/sizeof(uint32_t)]&1U,"leave a critical video GCC clock on when released");
		}
	}
	for(unsigned id=0;id<profile->num_clocks;id++)
		if(profile->clocks[id].name&&!strcmp(profile->clocks[id].name,"gcc_video_axi_clk"))
			check(!(profile->clocks[id].flags&QCOM_CLK_NO_DISABLE)&&!(regs[0xb01cU/sizeof(uint32_t)]&1U),
				"leave gcc_video_axi_clk to its consumer");
done:
	log_info("=== Qualcomm SDM845 critical GCC clock self test: %u passed, %u failed ===",passed,failed);
	#undef check
	free(regs);
	return failed?EIO:0;
}

/*
 * The SM8750 vendor tree's clock-controller@aaf0000 and what its
 * qcom,vidc@aa00000 node takes from it: clocks video_cc_mvs0c_freerun_clk,
 * video_cc_mvs0_freerun_clk, video_cc_mvs0c_clk, video_cc_mvs0_clk and
 * video_cc_mvs0_clk_src; resets video_mvs0c_freerun_reset and
 * video_mvs0_freerun_reset; power domains iris-ctl and vcodec.
 */
static int qcom_gcc_sm8750_videocc_selftest(void){
	static const char compatible[]="qcom,sun-videocc-v2\0syscon";
	static const uint32_t vidc_clocks[]={0x09,0x05,0x07,0x02,0x03};
	static const uint32_t vidc_resets[]={0x05,0x02};
	static const uint32_t vidc_domains[]={0x01,0x00};
	static const char*const clock_names[]={
		"video_cc_mvs0c_freerun_clk","video_cc_mvs0_freerun_clk","video_cc_mvs0c_clk",
		"video_cc_mvs0_clk","video_cc_mvs0_clk_src",
	};
	/* CBCR and ARES bit each reset lands on: videocc-sun.c video_cc_sun_resets. */
	static const uint32_t reset_regs[]={0x805cU,0x808cU};
	static const char*const domain_names[]={"video_cc_mvs0c_gdsc","video_cc_mvs0_gdsc"};
	const size_t size=0x10000U;
	qcom_gcc_vendor_fixture*f=zalloc(sizeof(*f));
	uint32_t*regs=calloc(1,size);
	qcom_gcc_bank bank={.base=(uint8_t*)regs,.size=size};
	of_match*match=NULL,*upstream=NULL;
	const driver*found;
	const qcom_gcc_profile_group*group=NULL;
	const qcom_gcc_profile*profile=NULL;
	const qcom_gcc_binding*binding=NULL;
	clk_hw*clocks=NULL,**hws=NULL;
	power_domain*domains=NULL,**slots=NULL;
	qcom_gcc_data data={0};
	device dev={0};
	clk_provider provider={0};
	reset_controller resets={0};
	unsigned passed=0,failed=0;
	#define check(cond,message)do{\
		if(cond){passed++;log_debug("pass: %s",message);}\
		else{failed++;log_error("FAIL: %s",message);}\
	}while(0)
	if(!f||!regs||!qcom_gcc_vendor_fixture_init(f,compatible,sizeof(compatible),0x58,
		vidc_clocks,ARRAY_SIZE(vidc_clocks),vidc_resets,ARRAY_SIZE(vidc_resets),
		vidc_domains,ARRAY_SIZE(vidc_domains))){
		check(false,"build the SM8750 vendor videocc fixture");
		goto done;
	}
	found=qcom_gcc_vendor_driver(f,&match);
	check(found&&!strcmp(found->id,"qcom-gcc")&&match&&!strcmp(match->compatible,"qcom,sun-videocc-v2"),
		"match the vendor qcom,sun-videocc-v2 node to the GCC driver");
	check(driver_find_by_compatible("qcom,sm8750-videocc",strlen("qcom,sm8750-videocc"),&upstream)==found&&
		upstream&&match&&upstream->data==match->data,"match the upstream qcom,sm8750-videocc to the same tables");
	group=match?match->data:NULL;
	for(unsigned i=0;group&&i<group->num_bindings;i++)
		if(!strcmp(group->bindings[i].compatible,"qcom,sun-videocc-v2"))binding=&group->bindings[i];
	profile=group?qcom_gcc_find_profile(group,"qcom,sm8750-videocc"):NULL;
	check(profile&&binding&&binding->profile==profile,"bind the vendor compatible to the SM8750 VIDEO_CC profile");
	if(!profile||!binding)goto done;
	check(profile->num_clocks==16&&profile->num_resets==7&&profile->num_gdscs==2,
		"size the SM8750 VIDEO_CC profile like qcom,sm8750-videocc.h");
	data.profile=profile;
	data.banks=&bank;
	data.num_banks=1;
	check(!qcom_gcc_validate(&data),"keep the SM8750 VIDEO_CC tables consistent");
	check(qcom_gcc_parent_mapping_test(binding),"resolve the vendor bi_tcxo, bi_tcxo_ao and sleep_clk inputs by name");
	check(!qcom_gcc_initialize(&data)&&(regs[0x80a4U/4]&1U)&&(regs[0x80f8U/4]&1U)&&(regs[0x80d4U/4]&1U)&&
		(regs[0x9f24U/4]&1U)&&(regs[0x8074U/4]&0x3e00000U)==0x3e00000U&&(regs[0x8040U/4]&0x3e00000U)==0x3e00000U,
		"switch the always-on branches on and set the mvs0 and mvs0c control delays at probe");
	clocks=zalloc(sizeof(*clocks)*profile->num_clocks);
	hws=zalloc(sizeof(*hws)*profile->num_clocks);
	domains=zalloc(sizeof(*domains)*profile->num_gdscs);
	slots=zalloc(sizeof(*slots)*profile->num_gdscs);
	if(!clocks||!hws||!domains||!slots){check(false,"allocate the SM8750 VIDEO_CC model");goto done;}
	for(unsigned id=0;id<profile->num_clocks;id++){
		clocks[id].name=profile->clocks[id].name;
		hws[id]=profile->clocks[id].name?&clocks[id]:NULL;
	}
	for(unsigned id=0;id<profile->num_gdscs;id++){
		domains[id].name=profile->gdscs[id].name;
		slots[id]=&domains[id];
	}
	data.hws=hws;
	data.domain_slots=slots;
	data.binding=binding;
	dev.data=&data;
	dev.of.match=match;
	provider.dev=&dev;
	provider.clock_cells=1;
	for(unsigned i=0;i<ARRAY_SIZE(clock_names);i++){
		uint32_t id;
		clk_hw*hw=qcom_gcc_vendor_arg(f,"clocks",i,&id)?qcom_gcc_xlate(&provider,&id,1):NULL;
		if(!hw||!hw->name||strcmp(hw->name,clock_names[i])){
			log_error("FAIL: vidc clock %u -> %s, want %s",i,hw&&hw->name?hw->name:"(none)",clock_names[i]);
			failed++;
		}else passed++;
	}
	resets.private=&data;
	for(unsigned i=0;i<ARRAY_SIZE(reset_regs);i++){
		uint32_t id;
		memzero(regs,size);
		check(qcom_gcc_vendor_arg(f,"resets",i,&id)&&!qcom_reset_ops.assert_reset(&resets,id)&&
			regs[reset_regs[i]/4]==BIT(2),"land a vidc free-running clock reset on its ARES bit");
	}
	{
		uint32_t vendor=3,upstream_id=2;
		memzero(regs,size);
		check(!qcom_reset_ops.assert_reset(&resets,vendor)&&regs[0x804cU/4]==BIT(2),
			"take vendor reset 3 as VIDEO_CC_MVS0C_CLK_ARES");
		data.binding=NULL;
		memzero(regs,size);
		check(!qcom_reset_ops.assert_reset(&resets,upstream_id)&&regs[0x804cU/4]==BIT(2),
			"take upstream reset 2 as VIDEO_CC_MVS0C_CLK_ARES");
		data.binding=binding;
	}
	{
		unsigned count=0;
		power_domain**mapped=qcom_gcc_domain_slots(&data,&count);
		for(unsigned i=0;i<ARRAY_SIZE(domain_names);i++){
			uint32_t id;
			check(mapped&&qcom_gcc_vendor_arg(f,"power-domains",i,&id)&&id<count&&mapped[id]&&
				!strcmp(mapped[id]->name,domain_names[i]),"resolve a vidc power domain to its GDSC");
		}
		check(profile->gdscs[0].parent==1&&profile->gdscs[1].supply&&
			!strcmp(profile->gdscs[1].supply,"vdd_mm_mxc_voter"),
			"power mvs0 under mvs0c, and mvs0c from the vdd_mm_mxc_voter supply");
	}
	check(group->num_supplies==2&&!strcmp(group->supplies[0].name,"vdd_mm")&&!strcmp(group->supplies[1].name,"vdd_mxc")&&
		group->supplies[0].min_uV==385U&&group->supplies[1].min_uV==385U,
		"hold vdd_mm and vdd_mxc at TURBO, the level the highest mvs0 rate needs");
done:
	log_info("=== Qualcomm SM8750 VIDEO_CC self test: %u passed, %u failed ===",passed,failed);
	#undef check
	free(slots);
	free(domains);
	free(hws);
	free(clocks);
	free(regs);
	free(f);
	return failed?EIO:0;
}

static int qcom_gcc_selftest(void){
	if(!qcom_gcc_gdsc_handoff_test())return EIO;
	if(!qcom_gcc_votable_gdsc_supply_test())return EIO;
	if(!qcom_gcc_supply_vote_test())return EIO;
	int sdm660=qcom_gcc_sdm660_selftest();
	int dispcc=qcom_gcc_sdm845_dispcc_selftest();
	int sm8650=qcom_gcc_sm8650_selftest();
	int park=qcom_gcc_shared_park_selftest();
	int handoff=qcom_gcc_handoff_selftest();
	int rcg=qcom_gcc_rcg_audit_test();
	int sdm845_video=qcom_gcc_sdm845_videocc_selftest();
	int sdm845_critical=qcom_gcc_sdm845_critical_selftest();
	int sm8750_video=qcom_gcc_sm8750_videocc_selftest();
	if(park)
		return park;
	if(handoff)
		return handoff;
	return sdm660?sdm660:dispcc?dispcc:sm8650?sm8650:rcg?rcg:
		sdm845_video?sdm845_video:sdm845_critical?sdm845_critical:sm8750_video;
}

REGISTER_DRIVER_SELFTEST(qcom_gcc,"qcom-gcc","Qualcomm GCC binding self test",qcom_gcc_selftest,SELFTEST_DEFAULT);
