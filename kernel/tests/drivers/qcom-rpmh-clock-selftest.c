/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"../../drivers/soc/clock/qcom/qcom-rpmh-clock/rpmh-clock.h"
#include<kernel/core/of.h>
#include<kernel/tests/selftest.h>

static const rpmh_clock_profile*qcom_rpmh_clock_find_profile(const char*compatible){
	for(const of_match*match=rpmh_clock_of_match;match->compatible;match++)
		if(strcmp(match->compatible,compatible)==0)return match->data;
	return NULL;
}

static const rpmh_clock_binding*qcom_rpmh_clock_find_binding(const char*compatible){
	for(unsigned i=0;i<rpmh_clock_binding_count;i++)
		if(strcmp(rpmh_clock_bindings[i].compatible,compatible)==0)return &rpmh_clock_bindings[i];
	return NULL;
}

typedef struct rpmh_clock_register_fixture{
	clk_fixed_rate xo;
	clk_fixed_factor pad[2];
	clk_fixed_factor cxo[2];
	rpmh_clock_data data;
	device dev;
	clk_hw conflict;
	uint8_t storage[1024];
	fdt tree;
	int node;
	int consumer;
	bool dev_registered;
}rpmh_clock_register_fixture;

static int qcom_rpmh_clock_fixture_probe(device*dev){
	return rpmh_clock_register(dev->data);
}

static int qcom_rpmh_clock_fixture_remove(device*dev){
	return rpmh_clock_remove(dev);
}

static const driver qcom_rpmh_clock_fixture_driver={
	.id="qcom-rpmh-clock-selftest",
	.type=DRIVER_CLOCK,
	.probe=qcom_rpmh_clock_fixture_probe,
	.remove=qcom_rpmh_clock_fixture_remove,
};

static bool qcom_rpmh_clock_fixture_init(rpmh_clock_register_fixture*f){
	uint32_t clocks[2]={cpu_to_fdt32(1),0};
	f->tree=f->storage;
	if(fdt_create_empty_tree(f->tree,sizeof(f->storage))<0)return false;
	f->consumer=fdt_add_subnode(f->tree,0,"clock-consumer");
	if(f->consumer<0||
	   fdt_setprop(f->tree,f->consumer,"clocks",clocks,sizeof(clocks))<0||
	   fdt_setprop(f->tree,f->consumer,"clock-names","cxo",sizeof("cxo"))<0)
		return false;
	f->node=fdt_add_subnode(f->tree,0,"clock-controller");
	if(f->node<0||fdt_setprop_u32(f->tree,f->node,"phandle",1)<0||
	   fdt_setprop_u32(f->tree,f->node,"#clock-cells",1)<0)return false;
	f->consumer=of_path_offset(f->tree,"/clock-consumer");
	if(f->consumer<0)return false;
	clk_fixed_rate_init(&f->xo,"rpmh-test-xo",76800000ULL);
	f->data.hws[RPMH_CXO_PAD_CLK]=clk_fixed_factor_init(
		&f->pad[0],"rpmh-test-pad",&f->xo.hw,1,2,0
	);
	f->data.hws[RPMH_CXO_PAD_CLK_A]=clk_fixed_factor_init(
		&f->pad[1],"rpmh-test-pad-ao",&f->xo.hw,1,2,0
	);
	if(!f->data.hws[RPMH_CXO_PAD_CLK]||!f->data.hws[RPMH_CXO_PAD_CLK_A])return false;
	f->data.hws[RPMH_CXO_CLK]=clk_fixed_factor_init(
		&f->cxo[0],"rpmh-test-cxo",f->data.hws[RPMH_CXO_PAD_CLK],1,2,0
	);
	f->data.hws[RPMH_CXO_CLK_A]=clk_fixed_factor_init(
		&f->cxo[1],"rpmh-test-cxo-ao",f->data.hws[RPMH_CXO_PAD_CLK_A],1,2,0
	);
	if(!f->data.hws[RPMH_CXO_CLK]||!f->data.hws[RPMH_CXO_CLK_A])return false;
	f->dev.status=DEVICE_STOPPED;
	f->dev.data=&f->data;
	f->dev.driver=(driver*)&qcom_rpmh_clock_fixture_driver;
	f->dev.of=(of_node){.fdt=&f->tree,.node=f->node};
	f->data.dev=&f->dev;
	if(!f->dev.id[0])strlcpy(f->dev.id,"rpmh-clock-selftest",sizeof(f->dev.id));
	return true;
}

static int qcom_rpmh_clock_fixture_start(rpmh_clock_register_fixture*f){
	int r;
	if(!f->dev_registered){
		if((r=device_register(drv_system,&f->dev))!=0)return r;
		f->dev_registered=true;
	}
	return driver_call_probe(&f->dev);
}

static int qcom_rpmh_clock_fixture_stop(rpmh_clock_register_fixture*f){
	return driver_call_remove(&f->dev);
}

static int qcom_rpmh_clock_fixture_unregister(rpmh_clock_register_fixture*f){
	int r;
	if(!f->dev_registered)return 0;
	if((r=device_unregister(&f->dev))!=0)return r;
	f->dev_registered=false;
	return 0;
}

static int qcom_rpmh_clock_fixture_consumer(rpmh_clock_register_fixture*f){
	device consumer={0};
	device*provider;
	of_phandle_args args;
	uint64_t rate;
	clk*clock;
	int r;
	consumer.of=(of_node){.fdt=&f->tree,.node=f->consumer};
	provider=device_find_by_node(f->tree,f->node);
	if(provider!=&f->dev||!f->data.provider.registered||
	   f->data.provider.dev!=&f->dev||f->dev.status!=DEVICE_STARTED){
		log_error("FAIL: RPMh provider state: lookup %d/%d id %d node %d/%d registered %d status %lu pending %d",
			provider!=NULL,provider==&f->dev,
			device_find_by_id("rpmh-clock-selftest")==&f->dev,
			f->dev.of.node,f->node,
			f->data.provider.registered,(unsigned long)f->dev.status,
			f->dev.remove_pending);
		return EIO;
	}
	if(!(clock=clk_get(&consumer,"cxo"))){
		r=errno?:ENOENT;
		if(of_parse_phandle_with_args_by_name(&consumer.of,"clocks","#clock-cells",
		   "clock-names","cxo",&args)!=0)
			log_error("FAIL: parse RPMh consumer clock");
		else log_error("FAIL: get RPMh consumer clock: %s fdt %d node %d/%d",
			strerror(r),of_node_get_fdt(&args.node)==f->tree,args.node.node,f->node);
		return r;
	}
	if((r=clk_prepare_enable(clock))==0){
		rate=clk_get_rate(clock);
		if(rate!=19200000ULL||clock->hw!=f->data.hws[RPMH_CXO_CLK]||
		   clock->hw->prepare_count!=1||clock->hw->enable_count!=1){
			log_error("FAIL: use RPMh consumer clock: rate %llu, prepare %u, enable %u",
				(unsigned long long)rate,clock->hw->prepare_count,
				clock->hw->enable_count);
			r=EIO;
		}
		clk_disable_unprepare(clock);
	}else log_error("FAIL: prepare/enable RPMh consumer clock: %s",strerror(r));
	clk_put(clock);
	return r;
}

static bool qcom_rpmh_clock_fixture_absent(void){
	return !clk_hw_get_by_name("rpmh-test-cxo")&&
		!clk_hw_get_by_name("rpmh-test-cxo-ao")&&
		!clk_hw_get_by_name("rpmh-test-pad")&&
		!clk_hw_get_by_name("rpmh-test-pad-ao");
}

static bool qcom_rpmh_clock_fixture_present(const rpmh_clock_register_fixture*f){
	return clk_hw_get_by_name("rpmh-test-cxo")==f->data.hws[RPMH_CXO_CLK]&&
		clk_hw_get_by_name("rpmh-test-cxo-ao")==f->data.hws[RPMH_CXO_CLK_A]&&
		clk_hw_get_by_name("rpmh-test-pad")==f->data.hws[RPMH_CXO_PAD_CLK]&&
		clk_hw_get_by_name("rpmh-test-pad-ao")==f->data.hws[RPMH_CXO_PAD_CLK_A];
}

static bool qcom_rpmh_clock_rollback_test(void){
	rpmh_clock_register_fixture*f=zalloc(sizeof(*f));
	clk blocked={0};
	const char*stage="init";
	uint32_t assigned[1]={cpu_to_fdt32(1)};
	bool blocked_prepared=false,ok=false;
	int cleanup=0,r;
	if(!f)return false;
	if(!qcom_rpmh_clock_fixture_init(f))goto done;
	stage="partial conflict";
	f->conflict=(clk_hw){
		.name=f->data.hws[RPMH_CXO_PAD_CLK_A]->name,
		.ops=f->data.hws[RPMH_CXO_PAD_CLK_A]->ops,
	};
	stage="conflict registration";
	if(clk_hw_register(&f->conflict)!=0)goto done;
	stage="rollback blocker";
	blocked.hw=f->data.hws[RPMH_CXO_CLK];
	if(clk_prepare(&blocked)!=0)goto done;
	blocked_prepared=true;
	stage="partial registration";
	r=qcom_rpmh_clock_fixture_start(f);
	if(r!=EBUSY||f->dev.status!=DEVICE_FAILED||
	   f->data.registered_count!=3||!f->dev.remove_pending||
	   clk_hw_get_by_name("rpmh-test-cxo")!=f->data.hws[RPMH_CXO_CLK]||
	   clk_hw_get_by_name("rpmh-test-cxo-ao")!=f->data.hws[RPMH_CXO_CLK_A]||
	   clk_hw_get_by_name("rpmh-test-pad")!=f->data.hws[RPMH_CXO_PAD_CLK]||
	   clk_hw_get_by_name(f->conflict.name)!=&f->conflict)goto done;
	clk_unprepare(&blocked);
	blocked_prepared=false;
	stage="retryable removal";
	if(qcom_rpmh_clock_fixture_stop(f)!=0||f->dev.status!=DEVICE_STOPPED||
	   f->dev.remove_pending||clk_hw_get_by_name("rpmh-test-cxo")||
	   clk_hw_get_by_name("rpmh-test-cxo-ao")||
	   clk_hw_get_by_name("rpmh-test-pad")||
	   clk_hw_get_by_name(f->conflict.name)!=&f->conflict)goto done;
	if(clk_hw_unregister(&f->conflict)!=0)goto done;
	f->conflict=(clk_hw){0};
	stage="successful reprobe";
	if(!qcom_rpmh_clock_fixture_init(f))goto done;
	if(qcom_rpmh_clock_fixture_start(f)!=0||f->dev.status!=DEVICE_STARTED||
	   f->dev.remove_pending||!qcom_rpmh_clock_fixture_present(f))goto done;
	stage="consumer access after reprobe";
	if(qcom_rpmh_clock_fixture_consumer(f)!=0)goto done;
	stage="reprobe cleanup";
	if(qcom_rpmh_clock_fixture_stop(f)!=0||f->dev.status!=DEVICE_STOPPED||
	   f->dev.remove_pending||!qcom_rpmh_clock_fixture_absent())goto done;
	if(!qcom_rpmh_clock_fixture_init(f))goto done;
	f->conflict=(clk_hw){
		.name=f->data.hws[RPMH_CXO_PAD_CLK_A]->name,
		.ops=f->data.hws[RPMH_CXO_PAD_CLK_A]->ops,
	};
	stage="immediate rollback conflict";
	if(clk_hw_register(&f->conflict)!=0)goto done;
	stage="immediate rollback";
	r=qcom_rpmh_clock_fixture_start(f);
	if(r!=EEXIST||f->dev.status!=DEVICE_FAILED||f->dev.remove_pending||
	   f->data.registered_count||clk_hw_get_by_name("rpmh-test-cxo")||
	   clk_hw_get_by_name("rpmh-test-cxo-ao")||
	   clk_hw_get_by_name("rpmh-test-pad")||
	   clk_hw_get_by_name(f->conflict.name)!=&f->conflict)goto done;
	stage="immediate rollback cleanup";
	if(qcom_rpmh_clock_fixture_stop(f)!=0||f->dev.status!=DEVICE_STOPPED)goto done;
	if(clk_hw_unregister(&f->conflict)!=0)goto done;
	f->conflict=(clk_hw){0};
	stage="post rollback registration";
	if(!qcom_rpmh_clock_fixture_init(f))goto done;
	if(qcom_rpmh_clock_fixture_start(f)!=0||f->dev.status!=DEVICE_STARTED||
	   f->dev.remove_pending||!qcom_rpmh_clock_fixture_present(f))goto done;
	stage="consumer access after rollback";
	if(qcom_rpmh_clock_fixture_consumer(f)!=0)goto done;
	stage="post rollback cleanup";
	if(qcom_rpmh_clock_fixture_stop(f)!=0||f->dev.status!=DEVICE_STOPPED||
	   f->dev.remove_pending||!qcom_rpmh_clock_fixture_absent())goto done;
	stage="clock defaults failure";
	if(!qcom_rpmh_clock_fixture_init(f))goto done;
	if(fdt_setprop_u32(f->tree,f->node,"assigned-clock-rates",1)<0||
	   fdt_setprop(f->tree,f->node,"assigned-clocks",assigned,sizeof(assigned))<0)
		goto done;
	r=rpmh_clock_register(&f->data);
	if(r!=EINVAL||f->data.registered_count||f->data.provider.registered||
	   f->dev.remove_pending||!qcom_rpmh_clock_fixture_absent())goto done;
	if(fdt_delprop(f->tree,f->node,"assigned-clock-rates")<0||
	   fdt_delprop(f->tree,f->node,"assigned-clocks")<0)goto done;
	stage="post defaults reprobe";
	if(qcom_rpmh_clock_fixture_start(f)!=0||f->dev.status!=DEVICE_STARTED||
	   f->dev.remove_pending||!qcom_rpmh_clock_fixture_present(f))goto done;
	stage="consumer access after defaults failure";
	if(qcom_rpmh_clock_fixture_consumer(f)!=0)goto done;
	stage="final cleanup";
	if(qcom_rpmh_clock_fixture_stop(f)!=0||f->dev.status!=DEVICE_STOPPED||
	   f->dev.remove_pending||!qcom_rpmh_clock_fixture_absent())goto done;
	ok=true;
done:
	if(f){
		if(blocked_prepared)clk_unprepare(&blocked);
		if(f->conflict.name&&(r=clk_hw_unregister(&f->conflict))!=0)
			cleanup=cleanup?:r;
		if(f->dev_registered){
			if((r=qcom_rpmh_clock_fixture_stop(f))!=0)cleanup=cleanup?:r;
			else if((r=qcom_rpmh_clock_fixture_unregister(f))!=0)cleanup=cleanup?:r;
		}
		if(!ok)log_error("FAIL: RPMh clock rollback test at %s",stage);
		if(cleanup)log_error("FAIL: retain RPMh clock fixture after cleanup error: %s",strerror(cleanup));
		else free(f);
	}
	return ok&&!cleanup;
}

static int qcom_rpmh_clock_selftest(void){
	const rpmh_clock_profile*profile=qcom_rpmh_clock_find_profile("qcom,canoe-rpmh-clk");
	const rpmh_clock_profile*kaanapali=qcom_rpmh_clock_find_profile("qcom,kaanapali-rpmh-clk");
	const rpmh_clock_profile*sun=qcom_rpmh_clock_find_profile("qcom,sun-rpmh-clk");
	const rpmh_clock_binding*canoe=qcom_rpmh_clock_find_binding("qcom,canoe-rpmh-clk");
	const rpmh_clock_binding*sun_binding=qcom_rpmh_clock_find_binding("qcom,sun-rpmh-clk");
	clk_fixed_rate xo;
	clk_fixed_factor pad[2];
	rpmh_clock_data*data=zalloc(sizeof(*data));
	clk cxo0={0},cxo1={0},pad0={0};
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
	check(profile&&kaanapali&&sun&&canoe&&sun_binding&&data,"find Canoe, Kaanapali and Sun RPMh clock bindings");
	if(!profile||!kaanapali||!sun||!canoe||!sun_binding||!data)goto done;
	check(profile->xo_board_required&&
	      profile->sources[RPMH_CXO_CLK].type==RPMH_CLOCK_FIXED&&
	      profile->sources[RPMH_CXO_CLK].parent==RPMH_CXO_PAD_CLK&&
	      profile->sources[RPMH_CXO_CLK_A].type==RPMH_CLOCK_FIXED&&
	      profile->sources[RPMH_CXO_CLK_A].parent==RPMH_CXO_PAD_CLK_A&&
	      profile->sources[RPMH_CXO_PAD_CLK].div==2U&&
	      profile->sources[RPMH_CXO_PAD_CLK_A].div==2U&&
	      !profile->sources[RPMH_CXO_CLK].resource&&!profile->sources[RPMH_CXO_CLK_A].resource,
	      "derive Canoe CXO from the PAD divider chain");
	check(!kaanapali->xo_board_required&&
	      kaanapali->sources[RPMH_CXO_CLK].type==RPMH_CLOCK_ARC&&
	      kaanapali->sources[RPMH_CXO_CLK].div==2U&&
	      !kaanapali->sources[RPMH_CXO_PAD_CLK].resource,
	      "preserve the mainline Kaanapali CXO rate");
	check(qcom_rpmh_clock_rollback_test(),
	      "reprobe clears removal and exposes usable clocks");
	check(canoe->ids[RPMH_CXO_PAD_CLK]==RPMH_CXO_PAD_CLK&&
	      canoe->ids[RPMH_CXO_PAD_CLK_A]==RPMH_CXO_PAD_CLK_A&&
	      canoe->ids[29]==UINT8_MAX&&canoe->ids[30]==UINT8_MAX,
	      "translate Canoe PAD and reject absent clocks");
	check(sun_binding->ids[RPMH_CXO_PAD_CLK]==RPMH_CXO_CLK&&
	      sun_binding->ids[RPMH_CXO_PAD_CLK_A]==RPMH_CXO_CLK_A,
	      "preserve existing Sun RPMh clock aliases");
	{
		/* Kera's stock tree binds the Tuna RPMh clocks; its USB PHYs reference the PAD. */
		const rpmh_clock_profile*tuna=qcom_rpmh_clock_find_profile("qcom,tuna-rpmh-clk");
		const rpmh_clock_binding*tuna_binding=qcom_rpmh_clock_find_binding("qcom,tuna-rpmh-clk");
		check(tuna&&tuna_binding,"find the downstream Tuna RPMh clock binding");
		check(tuna&&!tuna->xo_board_required&&tuna->xo_rate==76800000ULL&&
		      tuna->sources[RPMH_CXO_CLK].type==RPMH_CLOCK_FIXED&&
		      tuna->sources[RPMH_CXO_CLK].parent==RPMH_CXO_PAD_CLK&&
		      tuna->sources[RPMH_CXO_CLK_A].parent==RPMH_CXO_PAD_CLK_A&&
		      tuna->sources[RPMH_CXO_PAD_CLK].type==RPMH_CLOCK_ARC&&
		      tuna->sources[RPMH_CXO_PAD_CLK].div==2U,
		      "derive Tuna CXO from a 76.8 MHz board PAD without an xo_board input");
		check(tuna&&tuna->sources[RPMH_LN_BB_CLK1].resource&&tuna->sources[RPMH_LN_BB_CLK3].resource&&
		      tuna->sources[RPMH_RF_CLK1].resource&&tuna->sources[RPMH_IPA_CLK].resource&&
		      !tuna->sources[RPMH_LN_BB_CLK2].resource&&!tuna->sources[RPMH_RF_CLK3].resource,
		      "ask only for the RPMh clock resources Eliza has");
		check(tuna_binding&&tuna_binding->count==31&&
		      tuna_binding->ids[RPMH_CXO_CLK]==RPMH_CXO_CLK&&
		      tuna_binding->ids[RPMH_CXO_PAD_CLK]==RPMH_CXO_PAD_CLK&&
		      tuna_binding->ids[RPMH_CXO_PAD_CLK_A]==RPMH_CXO_PAD_CLK_A&&
		      tuna_binding->ids[29]==UINT8_MAX&&tuna_binding->ids[30]==UINT8_MAX,
		      "keep the Tuna PAD numbers and reject absent clocks");
	}
	clk_fixed_rate_init(&xo,"xo_board",76800000ULL);
	data->hws[RPMH_CXO_PAD_CLK]=clk_fixed_factor_init(&pad[0],"cxo_pad",&xo.hw,1,2,0);
	data->hws[RPMH_CXO_PAD_CLK_A]=clk_fixed_factor_init(&pad[1],"cxo_pad_ao",&xo.hw,1,2,0);
	check(data->hws[27]&&data->hws[28]&&rpmh_clock_setup_fixed(data,profile)==0,
	      "build Canoe PAD and CXO clock outputs");
	cxo0.hw=data->hws[RPMH_CXO_CLK];
	cxo1.hw=data->hws[RPMH_CXO_CLK_A];
	pad0.hw=data->hws[RPMH_CXO_PAD_CLK];
	check(cxo0.hw&&cxo1.hw&&pad0.hw&&clk_get_rate(&pad0)==38400000ULL&&
	      clk_get_rate(&cxo0)==19200000ULL&&clk_get_rate(&cxo1)==19200000ULL,
	      "report 38.4 MHz PAD and 19.2 MHz CXO rates");
	{
		int r0=clk_prepare(&cxo0),r1=clk_prepare(&cxo1);
		if(r0||r1||pad[0].hw.prepare_count!=1||pad[1].hw.prepare_count!=1)
			log_error("FAIL: prepare Canoe CXO clocks: %s, %s, PAD counts %u/%u",strerror(r0),
				strerror(r1),pad[0].hw.prepare_count,pad[1].hw.prepare_count);
		check(!r0&&!r1&&pad[0].hw.prepare_count==1&&pad[1].hw.prepare_count==1,
	      "prepare each CXO PAD source with its peer");
	}
	check(!clk_prepare(&pad0)&&pad[0].hw.prepare_count==2&&pad[1].hw.prepare_count==1,
	      "account direct PAD users separately");
	clk_unprepare(&cxo0);
	check(pad[0].hw.prepare_count==1,"keep the PAD vote for the direct PAD user");
	clk_unprepare(&cxo1);
	check(pad[1].hw.prepare_count==0,"release the peer PAD vote after its CXO user");
	clk_unprepare(&pad0);
	check(pad[0].hw.prepare_count==0,"release the shared PAD vote after the last user");
done:
	free(data);
	log_info("=== Qualcomm RPMh clock self test: %u passed, %u failed ===",passed,failed);
	#undef check
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(qcom_rpmh_clock,"qcom-rpmh-clk","Qualcomm RPMh clock binding self test",qcom_rpmh_clock_selftest,SELFTEST_DEFAULT);
