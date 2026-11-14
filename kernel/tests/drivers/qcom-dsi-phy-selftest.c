/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"../../drivers/soc/phy/qcom/qcom-dsi-phy/qcom-dsi-phy.h"
#include"../../drivers/soc/clock/qcom/qcom-gcc/core/qcom-gcc-private.h"
#include<kernel/tests/selftest.h>
#include<libfdt.h>
#include<kernel/core/of.h>

static bool qcom_dsi_phy_test_v52_resources(bool downstream){
	uint32_t storage[128];
	fdt tree=storage;
	device dev={0};
	device_mem pll={.base=0x100500,.length=0x400};
	device_mem lane={.base=0x100200,.length=0x300,.next=&pll};
	device_mem base={.base=0x100000,.length=downstream?0xa00:0x200,.next=downstream?&pll:&lane};
	qcom_dsi_phy d={.dev=&dev};
	of_match*match=NULL;
	const char*names=downstream?"dsi_phy\0pll_base\0":"dsi_phy\0dsi_phy_lane\0dsi_pll\0";
	if(fdt_create_empty_tree(tree,sizeof(storage))||
	   fdt_setprop_string(tree,0,"compatible",downstream?"qcom,dsi-phy-v5.2":"qcom,sm8550-dsi-phy-4nm")||
	   fdt_setprop(tree,0,"reg-names",names,downstream?17:29))return false;
	dev.of=(of_node){.fdt=&tree,.node=0};
	dev.res=&base;
	if(!driver_find_by_node(tree,0,&match)||!match||!(d.variant=match->data))return false;
	return !dsi_phy_map_resources(&d)&&d.base==(uint8_t*)0x100000&&
		d.lane_base==(uint8_t*)0x100200&&d.pll_base==(uint8_t*)0x100500&&
		d.variant->quirks==DSI_PHY_QUIRK_V5_2;
}

static bool qcom_dsi_phy_test_clock_lane(bool continuous){
	const qcom_dsi_phy_variant variant={
		.generation=QCOM_DSI_PHY_7NM,.quirks=DSI_PHY_QUIRK_V5_2,
	};
	uint32_t*registers=calloc(1,0x600);
	if(!registers)return false;
	device dev={.id="dsi-phy-clock-lane-test"};
	qcom_dsi_phy state={
		.dev=&dev,.variant=&variant,.base=(uint8_t*)registers,
		.lane_base=(uint8_t*)registers+0x200,.base_length=0x200,.lane_length=0x400,
		.bit_rate=1120861296,.config={.continuous_clock=continuous},
	};
	bool good;

	registers[0x140/4]=BIT(0);
	registers[0xa4/4]=BIT(1)|(continuous?0:BIT(5)|BIT(6));
	good=!dsi_phy_program_hardware(&state)&&
		registers[0xa4/4]==(BIT(1)|(continuous?BIT(5)|BIT(6):0));
	free(registers);
	return good;
}

/* STR_SWI_CAL (0x10c) and HSTX strength (0xec) a 7.2 D-PHY programs. */
static bool qcom_dsi_phy_test_v72_strength(uint64_t rate,uint32_t clk_strength,bool deemph,uint32_t cal,uint32_t strength){
	const qcom_dsi_phy_variant variant={
		.generation=QCOM_DSI_PHY_7NM,.quirks=DSI_PHY_QUIRK_V7_2,
	};
	uint32_t*registers=calloc(1,0x600);
	if(!registers)return false;
	device dev={.id="dsi-phy-strength-test"};
	qcom_dsi_phy state={
		.dev=&dev,.variant=&variant,.base=(uint8_t*)registers,
		.lane_base=(uint8_t*)registers+0x200,.base_length=0x200,.lane_length=0x400,
		.bit_rate=rate,.config={.clk_strength=clk_strength,.deemph=deemph},
	};
	bool good;

	registers[0x140/4]=BIT(0);
	registers[0x10c/4]=0xa5;
	registers[0xec/4]=0xa5;
	good=!dsi_phy_program_hardware(&state)&&
		registers[0x10c/4]==cal&&registers[0xec/4]==strength;
	free(registers);
	return good;
}

/*
 * A C-PHY panel's timing bytes reach TIMING_CTRL as given, byte_intf runs at
 * the byte clock, and lane 3 and the clock lane are set as the boot firmware
 * sets them.
 */
static bool qcom_dsi_phy_test_cphy_panel(bool panel_timing){
	const qcom_dsi_phy_variant variant={
		.generation=QCOM_DSI_PHY_7NM,.supports_cphy=true,.quirks=DSI_PHY_QUIRK_V7_2,
	};
	static const uint8_t bytes[QCOM_DSI_DPHY_TIMING_COUNT]={
		0,0,0,0,0x23,0x23,0x08,0x19,0x08,0x02,0x04,0,
	};
	uint32_t*registers=calloc(1,0x600);
	if(!registers)return false;
	device dev={.id="dsi-phy-cphy-panel-test"};
	qcom_dsi_phy state={
		.dev=&dev,.variant=&variant,.base=(uint8_t*)registers,
		.lane_base=(uint8_t*)registers+0x200,.base_length=0x200,.lane_length=0x400,
	};
	qcom_dsi_phy_timing timing={
		.dphy_timing_valid=panel_timing,.clk_pre_valid=panel_timing,.clk_post_valid=panel_timing,
	};
	qcom_dsi_phy_config config={
		.bit_rate=662000000,.pixel_rate=172992000,.esc_rate=19200000,.lanes=3,.cphy=true,
		.usecase=QCOM_DSI_PHY_STANDALONE,.timing=&timing,
	};
	bool good;

	memcpy(timing.dphy_timing,bytes,sizeof(bytes));
	state.lane.ops=&qcom_dsi_phy_ops;
	state.lane.private=&state;
	registers[0x140/4]=BIT(0);
	for(unsigned lane=3;lane<5;lane++){
		registers[(0x208+lane*0x80)/4]=0xa5;
		registers[(0x218+lane*0x80)/4]=0xa5;
	}
	good=!qcom_dsi_phy_ops.configure(&state.lane,&config)&&
		!timing.byte_intf_clk_div_2&&
		!dsi_phy_program_hardware(&state)&&
		registers[0x208/4]==0x0a&&registers[0x218/4]==0x40&&
		registers[0x388/4]==0&&registers[0x398/4]==0x06&&
		registers[0x408/4]==0&&registers[0x418/4]==0;
	if(panel_timing)
		good=good&&registers[0xb4/4]==0&&
			registers[0xc4/4]==0x23&&registers[0xc8/4]==0x23&&registers[0xcc/4]==0x08&&
			registers[0xd0/4]==0x19&&registers[0xd4/4]==0x08&&
			registers[0xd8/4]==0x02&&registers[0xdc/4]==0x04&&registers[0xe0/4]==0;
	free(registers);
	return good;
}

static bool qcom_dsi_phy_test_clock_ids(const char*soc,const char*compatible,unsigned id,unsigned base){
	uint32_t storage[256];
	fdt tree=storage;
	device dev={.id="dsi-phy-clock-id-test",.status=DEVICE_STARTED};
	device consumer={.status=DEVICE_STARTED,.features={.early=true,.console=true}};
	qcom_dsi_phy d={.dev=&dev,.id=id};
	of_match*match=NULL;
	clk*byte=NULL,*pixel=NULL;
	fdt32_t clocks[]={cpu_to_fdt32(0x100),cpu_to_fdt32(base),
		cpu_to_fdt32(0x100),cpu_to_fdt32(base+1)};
	int node,provider,r;
	bool valid=false;
	if(fdt_create_empty_tree(tree,sizeof(storage))||
	   fdt_setprop_string(tree,0,"compatible",soc)||
	   (provider=fdt_add_subnode(tree,0,"phy"))<0||
	   fdt_setprop_string(tree,provider,"compatible",compatible)||
	   fdt_setprop_u32(tree,provider,"phandle",0x100)||
	   fdt_setprop_u32(tree,provider,"#clock-cells",1))return false;
	if((node=fdt_add_subnode(tree,0,"consumer"))<0||
	   fdt_setprop(tree,node,"clocks",clocks,sizeof(clocks)))return false;
	provider=fdt_path_offset(tree,"/phy");
	dev.of=(of_node){.fdt=&tree,.node=provider};
	consumer.of=(of_node){.fdt=&tree,.node=node};
	if(!driver_find_by_node(tree,provider,&match)||!match||!(d.variant=match->data))return false;
	if(clk_boot_handoff_register(&consumer))return false;
	if((r=dsi_phy_register_clocks(&d))!=0){
		log_error("%s PHY%u clock handoff: %s",soc,id,strerror(r));
		clk_boot_handoff_cancel(&consumer);
		return false;
	}
	byte=clk_get_index(&consumer,0);
	pixel=clk_get_index(&consumer,1);
	valid=byte&&pixel&&byte->hw==d.clock_hws[DSI_PHY_BYTE_PLL_CLK]&&
		pixel->hw==d.clock_hws[DSI_PHY_PIXEL_PLL_CLK]&&
		clk_hw_boot_protected(byte->hw)&&clk_hw_boot_protected(pixel->hw);
	uint32_t wrong=base?0:2;
	valid=valid&&!clk_provider_simple_xlate(&d.clock_provider,&wrong,1);
	clk_put(pixel);
	clk_put(byte);
	clk_boot_handoff_cancel(&consumer);
	if(dsi_phy_unregister_clocks(&d))valid=false;
	return valid;
}

static int qcom_dsi_phy_build_clock_tree(fdt tree,size_t size,int*phy_node,int*consumer_node){
	const fdt32_t clocks[]={cpu_to_fdt32(0x100),cpu_to_fdt32(16),cpu_to_fdt32(0x100),cpu_to_fdt32(19)};
	int root;
	int pll;
	int r;
	if(unlikely(!tree||!size||!phy_node||!consumer_node))return EINVAL;
	if((r=fdt_create_empty_tree(tree,(int)size))<0)return r;
	if((root=of_path_offset(tree,"/"))<0)return root;
	if(fdt_add_subnode(tree,root,"consumer")<0)return EIO;
	if(fdt_add_subnode(tree,root,"qcom,mdss_dsi_phy0@ae96400")<0)return EIO;
	if(fdt_add_subnode(tree,root,"qcom,mdss_dsi_pll@ae96a00")<0)return EIO;
	pll=of_path_offset(tree,"/qcom,mdss_dsi_pll@ae96a00");
	if(
		pll<0||fdt_setprop_string(tree,pll,"compatible","qcom,mdss_dsi_pll_10nm")<0||
		fdt_setprop_u32(tree,pll,"cell-index",1)<0||fdt_setprop_u32(tree,pll,"#clock-cells",1)<0||
		fdt_setprop_u32(tree,pll,"phandle",0x100)<0
	)return EIO;
	*consumer_node=of_path_offset(tree,"/consumer");
	if(*consumer_node<0||fdt_setprop(tree,*consumer_node,"clocks",clocks,sizeof(clocks))<0)return EIO;
	*phy_node=of_path_offset(tree,"/qcom,mdss_dsi_phy0@ae96400");
	*consumer_node=of_path_offset(tree,"/consumer");
	return *phy_node<0||*consumer_node<0?EIO:0;
}

static bool qcom_dsi_phy_test_index(uint64_t address,unsigned shift,unsigned expected){
	const qcom_dsi_phy_variant variant={
		.generation=QCOM_DSI_PHY_7NM,.lane_offset=0x200,.id_shift=shift,
	};
	device_mem pll={.base=address+0x500,.length=0x400};
	device_mem base={.base=address,.length=0xa00,.next=&pll};
	device dev={.res=&base};
	qcom_dsi_phy state={.dev=&dev,.variant=&variant};
	return !dsi_phy_map_resources(&state)&&state.id==expected;
}

static bool qcom_dsi_phy_test_variant_index(const char*compatible,uint64_t address,unsigned expected){
	uint32_t storage[128];
	fdt tree=storage;
	device_mem pll={.base=address+0x500,.length=0x400};
	device_mem lane={.base=address+0x200,.length=0x300,.next=&pll};
	device_mem base={.base=address,.length=0xa00};
	device dev={.res=&base};
	qcom_dsi_phy state={.dev=&dev};
	of_match*match=NULL;
	if(fdt_create_empty_tree(tree,sizeof(storage))||
	   fdt_setprop_string(tree,0,"compatible",compatible))return false;
	dev.of=(of_node){.fdt=&tree,.node=0};
	if(!driver_find_by_node(tree,0,&match)||!match||!(state.variant=match->data))return false;
	base.next=state.variant->has_lane_resource?&lane:&pll;
	return !dsi_phy_map_resources(&state)&&state.id==expected;
}

static bool qcom_dsi_phy_test_adopt_state(unsigned mux,bool cphy,bool valid,uint64_t pixel,unsigned dividers,bool v7,int delta,unsigned missing){
	const qcom_dsi_phy_variant variant={
		.generation=v7?QCOM_DSI_PHY_7NM:QCOM_DSI_PHY_10NM,
		.supports_cphy=true,
		.min_pll_rate=600000000ULL,
		.max_pll_rate=5000000000ULL,
	};
	uint32_t registers[0x400/sizeof(uint32_t)]={0};
	uint32_t saved[ARRAY_SIZE(registers)];
	device dev={.id="dsi-phy-selftest"};
	qcom_dsi_phy d={
		.dev=&dev,.variant=&variant,.base=(uint8_t*)registers,
		.base_length=0x200,.pll_base=(uint8_t*)registers+0x200,.pll_length=0x200,
		.bit_rate=756840000,.pixel_rate=pixel?:189210000,.cphy=cphy,
	};
	qcom_dsi_phy_config config={
		.bit_rate=d.bit_rate,.pixel_rate=d.pixel_rate,.lanes=cphy?3U:4U,
		.cphy=cphy,.usecase=QCOM_DSI_PHY_STANDALONE,.adopt=true,
	};
	uint64_t scaled=d.bit_rate*BIT(18)/(19200000U*2U);
	uint64_t running=scaled+delta,vco=running*(19200000U*2U)/BIT(18);
	uint64_t bit=vco/(dividers&15U),byte=bit/(cphy?7U:8U);
	uint64_t input=mux==3?vco*2/7:bit;
	uint64_t actual=input/(((dividers>>4)?:1U)*(mux==1?2U:1U));
	int r;
	phy_write(&d,0x10,dividers);
	phy_write(&d,0x14,0x30|mux);
	phy_write(&d,0x24,missing==1?0:0x7f);
	phy_write(&d,v7?0x3c:0x38,missing==2?0:1);
	phy_write(&d,v7?0x140:0xec,missing==3?0:1);
	pll_write(&d,v7?0xe0:0xcc,running>>18);
	pll_write(&d,v7?0xe4:0xd0,running&0xffU);
	pll_write(&d,v7?0xe8:0xd4,(running>>8)&0xffU);
	pll_write(&d,v7?0xec:0xd8,(running>>16)&3U);
	pll_write(&d,v7?0x1b0:0x1a0,missing==4?0:1);
	memcpy(saved,registers,sizeof(saved));
	r=dsi_phy_check_adoption(&d,&config);
	if((valid&&r)||(!valid&&!r)||memcmp(saved,registers,sizeof(saved)))return false;
	r=dsi_phy_adopt_pll(&d);
	if(memcmp(saved,registers,sizeof(saved)))return false;
	return valid?!r&&d.pll_on&&d.vco_rate==vco&&d.bit_rate==bit&&
		d.byte_rate==byte&&d.pixel_rate==actual:r==ENXIO&&!d.pll_on;
}

static bool qcom_dsi_phy_test_adopt(unsigned mux,bool cphy,bool valid,uint64_t pixel,unsigned dividers){
	return qcom_dsi_phy_test_adopt_state(mux,cphy,valid,pixel,dividers,true,0,0);
}

static bool qcom_dsi_phy_test_bonded_pixel(bool video){
	const qcom_dsi_phy_variant variant={
		.generation=QCOM_DSI_PHY_7NM,.supports_cphy=true,.quirks=DSI_PHY_QUIRK_V7_2,
		.min_pll_rate=600000000ULL,.max_pll_rate=5000000000ULL,
	};
	struct{
		qcom_dsi_phy phy[2];
		uint32_t registers[2][0x400/sizeof(uint32_t)];
		uint32_t saved[2][0x400/sizeof(uint32_t)];
	}*f=zalloc(sizeof(*f));
	device dev={.id="dsi-phy-bonded-test"};
	bool valid=false;
	if(!f)return false;
	for(unsigned i=0;i<2;i++){
		qcom_dsi_phy*d=&f->phy[i];
		d->dev=&dev;
		d->variant=&variant;
		d->id=i;
		d->base=(uint8_t*)f->registers[i];
		d->base_length=0x200;
		d->pll_base=d->base+0x200;
		d->pll_length=0x200;
		d->lane.ops=&qcom_dsi_phy_ops;
		d->lane.private=d;
		d->cphy=true;
		d->bit_rate=756840000;
		d->byte_rate=108120000;
		d->pixel_rate=172992000;
		d->config=(qcom_dsi_phy_config){
			.video_mode=video,
			.bit_rate=d->bit_rate,.pixel_rate=d->pixel_rate,.lanes=3,.cphy=true,
			.usecase=i?QCOM_DSI_PHY_SLAVE:QCOM_DSI_PHY_MASTER,
			.pll_peer=&f->phy[1-i].lane,.adopt=true,
		};
		phy_write(d,0x10,0x21);
		phy_write(d,0x14,i?0x34:0x30);
		phy_write(d,0x24,0x7f);
		phy_write(d,0x3c,1);
		phy_write(d,0x140,0x1f);
		pll_write(d,0xe0,0x13);
		pll_write(d,0xe4,0x0f);
		pll_write(d,0xe8,0xd7);
		pll_write(d,0xec,2);
		pll_write(d,0x1b0,0x51);
	}
	memcpy(f->saved,f->registers,sizeof(f->saved));
	if(dsi_phy_check_adoption(&f->phy[0],&f->phy[0].config)||
	   dsi_phy_check_adoption(&f->phy[1],&f->phy[1].config)||
	   dsi_phy_adopt_pll(&f->phy[0]))goto out;
	valid=f->phy[0].vco_rate==(video?756840000U:756864697U)&&
		f->phy[0].byte_rate==(video?108120000U:108123528U)&&
		f->phy[0].pixel_rate==(video?378420000U:378432348U)&&
		f->phy[1].pixel_rate==f->phy[0].pixel_rate&&
		!memcmp(f->saved,f->registers,sizeof(f->saved));
	if(valid&&video){
		pll_write(&f->phy[0],0xe4,0xff);
		pll_write(&f->phy[0],0xe8,0xff);
		pll_write(&f->phy[0],0xec,3);
		memcpy(f->saved,f->registers,sizeof(f->saved));
		valid=!dsi_phy_adopt_pll(&f->phy[0])&&
			dsi_phy_check_adoption(&f->phy[0],&f->phy[0].config)==ENXIO&&
			!memcmp(f->saved,f->registers,sizeof(f->saved));
	}
out:
	free(f);
	return valid;
}

static bool qcom_dsi_phy_test_10nm_outdiv(void)
{
	const qcom_dsi_phy_variant variant = {
		.name = "10nm outdiv selftest",
		.generation = QCOM_DSI_PHY_10NM,
		.min_pll_rate = 1000000000ULL,
		.max_pll_rate = 3500000000ULL,
	};
	struct {
		qcom_dsi_phy phy;
		uint32_t registers[0x400 / sizeof(uint32_t)];
	} *f = zalloc(sizeof(*f));
	device dev = { .id = "dsi-phy-10nm-outdiv-test" };
	uint64_t scaled;
	uint32_t dec, frac;
	bool valid = false;

	if (!f)
		return false;
	f->phy.dev = &dev;
	f->phy.variant = &variant;
	f->phy.base = (uint8_t *)f->registers;
	f->phy.base_length = 0x200;
	f->phy.pll_base = f->phy.base + 0x200;
	f->phy.pll_length = 0x200;
	f->phy.bit_rate = 737466000ULL;
	f->phy.byte_rate = f->phy.bit_rate / 8U;
	f->phy.pixel_rate = 245822000ULL;
	f->phy.config = (qcom_dsi_phy_config) {
		.bit_rate = f->phy.bit_rate,
		.pixel_rate = f->phy.pixel_rate,
		.lanes = 4,
		.usecase = QCOM_DSI_PHY_STANDALONE,
		.adopt = true,
	};
	scaled = (f->phy.bit_rate * 2U) * BIT(18) / (DSI_PHY_REF_RATE * 2U);
	dec = (uint32_t)(scaled >> 18);
	frac = (uint32_t)(scaled & BITMASK(18));
	phy_write(&f->phy, 0x10, 0x31);
	phy_write(&f->phy, 0x14, 0x20);
	phy_write(&f->phy, 0x24, BIT(5));
	phy_write(&f->phy, 0x38, 1);
	phy_write(&f->phy, 0xec, 1);
	pll_write(&f->phy, 0xcc, dec);
	pll_write(&f->phy, 0xd0, frac & 0xffU);
	pll_write(&f->phy, 0xd4, (frac >> 8) & 0xffU);
	pll_write(&f->phy, 0xd8, (frac >> 16) & 3U);
	pll_write(&f->phy, 0x140, 1);
	pll_write(&f->phy, 0x1a0, 1);
	valid = !dsi_phy_check_adoption(&f->phy, &f->phy.config) &&
		!dsi_phy_adopt_pll(&f->phy) &&
		f->phy.bit_rate >= 737000000ULL &&
		f->phy.bit_rate <= 738000000ULL;
	pll_write(&f->phy, 0x140, 2);
	valid = valid && dsi_phy_check_adoption(&f->phy, &f->phy.config) == ENXIO;
	free(f);
	return valid;
}

static bool qcom_dsi_phy_test_cold_pixel(void){
	qcom_dsi_phy_variant variant={
		.generation=QCOM_DSI_PHY_7NM,.supports_cphy=true,
		.min_pll_rate=600000000ULL,.max_pll_rate=5000000000ULL,
	};
	qcom_gcc_parent_desc parent={.name="pixel-parent-test",.internal=-1,.input=-1,.config=0};
	qcom_gcc_profile profile={.parents=&parent,.num_parents=1};
	qcom_gcc_clock_desc desc={.type=QCOM_CLK_RCG2_PIXEL,.parent_count=1,.width=5,.shift=8};
	uint32_t registers[8]={0,1};
	qcom_gcc_bank bank={.base=(uint8_t*)registers,.size=sizeof(registers)};
	qcom_gcc_data data={.profile=&profile,.banks=&bank,.num_banks=1};
	qcom_dsi_phy*d=zalloc(sizeof(*d));
	qcom_gcc_clock rcg={.owner=&data,.desc=&desc};
	clk*handles[1]={0};
	device dev={.id="dsi-phy-cold-clock-test",.status=DEVICE_STARTED};
	uint64_t parent_rate=0;
	bool valid=false;
	if(!d)return false;
	d->variant=&variant;
	d->dev=&dev;
	d->cphy=true;
	d->bit_rate=756840000;
	d->pixel_rate=172992000;
	if(dsi_phy_register_clocks(d))goto out;
	rcg.hw.private=&rcg;
	rcg.parent_hws=&d->clock_hws[DSI_PHY_PIXEL_PLL_CLK];
	rcg.parent_handles=handles;
	valid=qcom_pixel_round_rate(&rcg.hw,172992000,&parent_rate)==172992000&&
		parent_rate==378420000;
	variant.generation=QCOM_DSI_PHY_10NM;
	valid=valid&&qcom_pixel_round_rate(&rcg.hw,172992000,&parent_rate)==-EINVAL;
out:
	if(d->clock_provider_registered&&dsi_phy_unregister_clocks(d))valid=false;
	free(d);
	return valid;
}

static int qcom_dsi_phy_clock_selftest(void){
	static const qcom_dsi_phy_variant variant={
		.name="10nm downstream selftest",
		.generation=QCOM_DSI_PHY_10NM,
		.min_pll_rate=1000000000ULL,
		.max_pll_rate=3500000000ULL,
		.downstream_pll_provider=true,
	};
	void*storage=zalloc(4096);
	fdt tree=storage;
	fdt holder=tree;
	device provider_dev={.id="qcom,mdss_dsi_phy0@ae96400",.status=DEVICE_STARTED};
	device consumer={.id="consumer",.status=DEVICE_STARTED};
	qcom_dsi_phy d={.dev=&provider_dev,.variant=&variant,.id=1};
	clk*byte_clock=NULL;
	clk*pixel_clock=NULL;
	uint32_t missing_id=0;
	int phy_node;
	int consumer_node;
	int r=0;
	int passed=0;
	int failed=0;
	#define check(_condition,_message) do{ \
		if(_condition){ \
			passed++; \
			log_debug("pass: %s",_message); \
		}else{ \
			failed++; \
			log_error("FAIL: %s",_message); \
		} \
	}while(0)
	if(unlikely(!storage))return ENOMEM;
	check(qcom_dsi_phy_test_v52_resources(false),"map separate mainline V5.2 PHY, lane and PLL windows");
	check(qcom_dsi_phy_test_v52_resources(true),"map downstream V5.2 embedded lanes and PLL window");
	check(qcom_dsi_phy_test_clock_lane(false),"clear inherited PHY forced-HS bits for burst clocking");
	check(qcom_dsi_phy_test_clock_lane(true),"set PHY forced-HS bits only for continuous clocking");
	check(qcom_dsi_phy_test_v72_strength(1120861296ULL,0,false,0,0x88),
		"a 7.2 D-PHY without panel clk-strength keeps STR_SWI_CAL 0 and 0x88");
	check(qcom_dsi_phy_test_v72_strength(1500000000ULL,0x99,false,1,0x99),
		"panel clk-strength at 1.5 Gbps selects STR_SWI_CAL 1 and that strength");
	check(qcom_dsi_phy_test_10nm_outdiv(),
		"10nm firmware adoption combines PLL_OUTDIV_RATE with CMN_CLK_CFG0 bit divider");
	check(qcom_dsi_phy_test_v72_strength(1120861296ULL,0x99,true,7,0x99),
		"de-emphasis with panel clk-strength selects STR_SWI_CAL 7");
	check(qcom_dsi_phy_test_v72_strength(1500000001ULL,0x99,true,0,0x88),
		"above 1.5 Gbps panel clk-strength is ignored");
	check(qcom_dsi_phy_test_cphy_panel(true),"write a C-PHY panel's timing bytes and leave lane 3 and the clock lane unused");
	check(qcom_dsi_phy_test_cphy_panel(false),"leave lane 3 and the clock lane unused with calculated C-PHY timing");
	check(qcom_dsi_phy_test_clock_ids("qcom,eliza","qcom,sm8650-dsi-phy-4nm",0,0),"resolve mainline PHY0 clock IDs 0 and 1");
	check(qcom_dsi_phy_test_clock_ids("qcom,eliza","qcom,sm8650-dsi-phy-4nm",1,0),"resolve mainline PHY1 clock IDs 0 and 1");
	check(qcom_dsi_phy_test_clock_ids("qcom,kalama","qcom,dsi-phy-v5.2",0,0),"resolve downstream PHY0 clock IDs 0 and 1");
	check(qcom_dsi_phy_test_clock_ids("qcom,kalama","qcom,dsi-phy-v5.2",1,2),"resolve downstream PHY1 clock IDs 2 and 3");
	check(qcom_dsi_phy_test_clock_ids("qcom,kera","qcom,dsi-phy-v5.2",1,0),"protect Kera PHY1 clock IDs 0 and 1 for splash handoff");
	if((r=qcom_dsi_phy_build_clock_tree(tree,4096,&phy_node,&consumer_node))!=0)goto out;
	provider_dev.of=(of_node){.fdt=&holder,.node=phy_node};
	consumer.of=(of_node){.fdt=&holder,.node=consumer_node};
	if((r=dsi_phy_register_clocks(&d))!=0)goto out;
	check(
		d.clock_provider.of_node_valid&&d.clock_provider.num_clocks==DSI_PHY_DOWNSTREAM_CLOCK_COUNT,
		"register downstream PLL node as the DSI clock provider"
	);
	check(
		d.clock_provider.clocks[16]==d.clock_hws[DSI_PHY_BYTE_PLL_CLK]&&
		d.clock_provider.clocks[19]==d.clock_hws[DSI_PHY_PIXEL_PLL_CLK]&&
		!clk_provider_simple_xlate(&d.clock_provider,&missing_id,1),
		"translate downstream DSI1 byte and pixel clock IDs"
	);
	byte_clock=clk_get_index(&consumer,0);
	if(!byte_clock)log_error("failed to acquire downstream DSI byte clock: %s",strerror(errno));
	pixel_clock=clk_get_index(&consumer,1);
	if(!pixel_clock)log_error("failed to acquire downstream DSI pixel clock: %s",strerror(errno));
	check(
		byte_clock&&pixel_clock&&!strcmp(byte_clock->hw->name,"dsi1_phy_pll_out_byteclk")&&
		!strcmp(pixel_clock->hw->name,"dsi1_phy_pll_out_dsiclk"),
		"resolve canonical DSI1 PLL output clock names"
	);
	if(byte_clock&&pixel_clock){
		r=clk_set_rate(byte_clock,100000000ULL);
		if(!r)r=clk_set_rate(pixel_clock,250000000ULL);
	}
	check(!r && d.byte_rate == 100000000ULL && d.bit_rate == 800000000ULL &&
	      d.pixel_rate == 266666666ULL,
	      "propagate byte rates and round pixel output to a real PHY postdivider");
	check(qcom_dsi_phy_test_index(0x9ac1000,14,0),"identify the first 3nm PHY register window");
	check(qcom_dsi_phy_test_index(0x9ac4000,14,1),"identify the second 3nm PHY register window");
	check(qcom_dsi_phy_test_index(0xae96400,0,1),"preserve the existing PHY register-window stride");
	check(qcom_dsi_phy_test_variant_index("qcom,sm8750-dsi-phy-3nm",0xae95000,0),"map SM8750 DSI0 to PHY0 through its compatible");
	check(qcom_dsi_phy_test_variant_index("qcom,sm8750-dsi-phy-3nm",0xae97000,1),"map SM8750 DSI1 to PHY1 through its compatible");
	check(qcom_dsi_phy_test_variant_index("qcom,kaanapali-dsi-phy-3nm",0x9ac1000,0),"map Kaanapali DSI0 to PHY0 through its compatible");
	check(qcom_dsi_phy_test_variant_index("qcom,kaanapali-dsi-phy-3nm",0x9ac4000,1),"map Kaanapali DSI1 to PHY1 through its compatible");
	check(qcom_dsi_phy_test_variant_index("qcom,dsi-phy-v7.2",0xae95000,0),"keep the generic 7.2 variant on the SM8750 stride");
	check(qcom_dsi_phy_test_adopt(1,false,true,189210000,0x21),"adopt D-PHY from the divided bit-clock mux");
	check(qcom_dsi_phy_test_adopt(3,true,true,108120000,0x21),"adopt C-PHY from the VCO two-sevenths mux");
	check(qcom_dsi_phy_test_adopt(0,false,true,378420000,0x21),"adopt D-PHY from the direct bit-clock mux");
	check(qcom_dsi_phy_test_adopt(0,true,true,378420000,0x21),"adopt C-PHY from the direct bit-clock mux");
	check(qcom_dsi_phy_test_adopt_state(0,true,true,172992000,0x21,true,169,0),"adopt a 7nm pixel parent through the 16/35 RCG ratio");
	check(qcom_dsi_phy_test_bonded_pixel(false),"preserve captured 4nm bonded C-PHY PLL rates without writes");
	check(qcom_dsi_phy_test_bonded_pixel(true),"keep established 7nm video PLL acceptance and nominal clock publication");
	check(qcom_dsi_phy_test_cold_pixel(),"cold 7nm C-PHY pixel RCG selects the direct parent without changing 10nm");
	check(qcom_dsi_phy_test_adopt_state(0,true,false,180000000,0x21,true,169,0),"reject an unsupported 7nm pixel parent to host ratio");
	check(qcom_dsi_phy_test_adopt_state(0,true,false,172992000,0x21,true,30000,0),"reject fractional pixel adoption with an incompatible VCO");
	check(qcom_dsi_phy_test_adopt_state(0,true,false,172992000,0x21,false,169,0),"keep the 10nm pixel-rate comparison unchanged");
	check(qcom_dsi_phy_test_adopt(2,false,false,0,0x21),"reject an unsupported pixel mux");
	check(qcom_dsi_phy_test_adopt(1,true,false,0,0x21),"reject the D-PHY pixel mux on C-PHY");
	check(qcom_dsi_phy_test_adopt(2,true,false,0,0x21),"reject an unsupported C-PHY pixel mux");
	check(qcom_dsi_phy_test_adopt(3,false,false,0,0x21),"reject the C-PHY-only mux on D-PHY");
	check(qcom_dsi_phy_test_adopt(1,false,false,0,0x01),"reject a missing pixel divider");
	check(qcom_dsi_phy_test_adopt(1,false,false,0,0x22),"reject a mismatched bit divider");
	check(qcom_dsi_phy_test_adopt_state(1,false,true,189210000,0x21,false,-240,0),"adopt 10nm firmware fractional rounding without PLL writes");
	check(qcom_dsi_phy_test_adopt_state(1,false,false,189210000,0x21,false,-30000,0),"reject firmware PLL rate outside 0.5 percent");
	check(qcom_dsi_phy_test_adopt_state(1,false,false,180000000,0x21,false,0,0),"reject firmware pixel rate outside panel tolerance");
	for(unsigned missing=1;missing<=4;missing++)
		check(qcom_dsi_phy_test_adopt_state(1,false,false,189210000,0x21,false,0,missing),"reject unpowered, disabled, unready or unlocked 10nm PLL");
	r=failed?EIO:0;
out:
	clk_put(pixel_clock);
	clk_put(byte_clock);
	if(d.clock_provider_registered){
		int cleanup=dsi_phy_unregister_clocks(&d);
		if(!r&&cleanup)r=cleanup;
	}
	free(storage);
	log_info("=== Qualcomm DSI PHY self test: %d passed, %d failed ===",passed,failed);
	#undef check
	return r;
}

REGISTER_DRIVER_SELFTEST(qcom_dsi_phy,"qcom-dsi-phy","Qualcomm downstream DSI PLL clock self test",qcom_dsi_phy_clock_selftest,SELFTEST_DEFAULT);
