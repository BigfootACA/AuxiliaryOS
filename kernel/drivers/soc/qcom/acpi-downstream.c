/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Upstream compatibles a vendor kernel's device tree implies. */

#include<kernel/firmware/acpi-dt.h>
#include<kernel/core/of.h>

/*
 * A vendor tree describes the same hardware under compatibles of its own
 * kernel. Each entry lends a node the upstream compatible it stands for,
 * so the tables come out as from the upstream tree. An entry may hold only
 * on one SoC, named by the codename the vendor root carries, only when a
 * property is present or absent, and only with an enabled child of a
 * compatible.
 */
typedef struct downstream_alias{
	const char*soc;
	const char*compatible;
	const char*property;
	const char*value;
	bool absent;
	uint32_t address;
	const char*upstream;
	const char*child;
}downstream_alias;

static const downstream_alias aliases[]={
	{.soc="qcom,sun",.compatible="qcom,sun",.upstream="qcom,sm8750"},
	{.soc="qcom,sun",.compatible="qcom,sun-tlmm",.upstream="qcom,sm8750-tlmm"},
	{.soc="qcom,sun",.compatible="qcom,sun-gcc",.upstream="qcom,sm8750-gcc"},
	{.soc="qcom,sun",.compatible="qcom,sun-camcc",.upstream="qcom,sm8750-camcc"},
	{.soc="qcom,sun",.compatible="qcom,sun-cambistmclkcc-v2",.upstream="qcom,sm8750-cambistmclkcc"},
	{.soc="qcom,sun",.compatible="qcom,sun-dispcc",.upstream="qcom,sm8750-dispcc"},
	{.soc="qcom,sun",.compatible="qcom,sun-videocc-v2",.upstream="qcom,sm8750-videocc"},
	{.soc="qcom,sun",.compatible="qcom,sun-gpucc",.upstream="qcom,sm8750-gpucc"},
	{.soc="qcom,sun",.compatible="qcom,sun-llcc",.upstream="qcom,sm8750-llcc"},
	{.soc="qcom,sun",.compatible="qcom,gpi-dma",.upstream="qcom,sm8750-gpi-dma"},
	{.soc="qcom,sun",.compatible="qcom,cpucp-v2",.upstream="qcom,sm8750-cpucp-mbox"},
	{.soc="qcom,sun",.compatible="qcom,lpass-cdc-va-macro",.upstream="qcom,sm8550-lpass-va-macro"},
	{.soc="qcom,sun",.compatible="qcom,sde-kms",.upstream="qcom,sm8750-mdss"},
	{.soc="qcom,sun",.compatible="qcom,sm8750-vidc-v2",.upstream="qcom,sm8750-iris"},
	{.soc="qcom,kera",.compatible="qcom,kera",.upstream="qcom,eliza"},
	{.soc="qcom,kera",.compatible="qcom,kera-tlmm",.upstream="qcom,eliza-tlmm"},
	{.soc="qcom,kera",.compatible="qcom,kera-llcc",.upstream="qcom,eliza-llcc"},
	{.soc="qcom,kera",.compatible="qcom,kera-adsp-pas",.upstream="qcom,eliza-adsp-pas"},
	{.soc="qcom,kera",.compatible="qcom,kera-cdsp-pas",.upstream="qcom,eliza-cdsp-pas"},
	{.soc="qcom,kera",.compatible="qcom,gpi-dma",.upstream="qcom,eliza-gpi-dma"},
	{.soc="qcom,kera",.compatible="qcom,gpi-dma",.upstream="qcom,sm6350-gpi-dma"},
	{.soc="qcom,kera",.compatible="qcom,sde-kms",.upstream="qcom,eliza-mdss"},
	{.soc="qcom,kera",.compatible="qcom,kera-vidc-v2",.upstream="qcom,eliza-iris"},
	{.soc="qcom,kera",.compatible="qcom,gen7-gmu",.upstream="qcom,adreno-gmu"},
	{.compatible="qcom,bwmon4",.upstream="qcom,sdm845-bwmon"},
	{.compatible="qcom,kgsl-3d0",.upstream="qcom,adreno"},
	{.compatible="qcom,gen8-gmu",.upstream="qcom,adreno-gmu"},
	{.compatible="qcom,kgsl-smmu-v2",.upstream="qcom,adreno-smmu"},
	{.compatible="qcom,qsmmu-v500",.upstream="qcom,smmu-500"},
	{.compatible="qcom,qsmmu-v500",.upstream="arm,mmu-500"},
	{.compatible="qcom,qupv3-geni-se",.upstream="qcom,geni-se-qup"},
	{.compatible="qcom,i2c-geni",.property="qcom,i2c-hub",.upstream="qcom,geni-i2c-master-hub"},
	{.compatible="qcom,i2c-geni",.property="qcom,i2c-hub",.absent=true,.upstream="qcom,geni-i2c"},
	{.compatible="qcom,spi-geni",.upstream="qcom,geni-spi"},
	{.compatible="qcom,msm-geni-serial-hs",.upstream="qcom,geni-uart"},
	{.compatible="novatek,NVT-ts-spi",.property="pinctrl-names",.value="cs_active",.upstream="novatek,nt36536-ts"},
	{.compatible="novatek,NVT-ts-spi",.property="pinctrl-names",.value="cs_active",.absent=true,
		.upstream="novatek,nt36532"},
	{.compatible="ktz,ktz8866",.upstream="kinetic,ktz8866"},
	{.compatible="i2c-backlight",.address=0x11,.upstream="kinetic,ktz8866"},
	{.compatible="i2c-backlight",.address=0x76,.upstream="awinic,aw99706"},
	{.compatible="foursemi,fs16xx",.upstream="foursemi,fs19xx"},
	{.compatible="sc,sc96231-wireless-charger",.upstream="southchip,sc96231"},
	{.compatible="sc8541_master",.upstream="southchip,sc8541"},
	{.compatible="ti,bq27z561_master",.upstream="ti,bq27z561"},
	{.compatible="ti,bq27z561_slave",.upstream="ti,bq27z561"},
	{.compatible="qcom,peach-bt",.upstream="qcom,wcn7860-bt"},
	{.compatible="qcom,cnss-peach",.upstream="qcom,wcn7860-pmu"},
	{.compatible="qcom,cnss-kiwi",.upstream="qcom,wcn7850-pmu"},
	{.soc="qcom,sun",.compatible="qcom,pci-msm",.upstream="qcom,pcie-sm8750"},
	/* Upstream PMIC GPIO blocks all carry the generic fallback; the vendor tree leaves it out. */
	{.compatible="qcom,pm*-gpio",.upstream="qcom,spmi-gpio"},
	/* The PMIC router link, not the log channel that shares its compatible. */
	{.compatible="qcom,qti-pmic-glink",.child="qcom,altmode-glink",.upstream="qcom,pmic-glink"},
	{.compatible="qcom,qti-pmic-glink",.child="mca,adsp_glink",.upstream="xiaomi,mca-pmic-glink"},
};

static bool has_child(const void*fdt,int node,const char*compatible){
	int child;
	fdt_for_each_subnode(child,fdt,node)
		if(!fdt_node_check_compatible(fdt,child,compatible)&&acpi_dt_is_enabled(fdt,child))return true;
	return false;
}

/*
 * Properties a vendor binding names its own way, by the upstream compatible
 * lent to the node. Where the vendor splits one upstream node in two, the
 * property may sit on the enabled node of another compatible.
 */
static const struct{
	const char*compatible;
	const char*property;
	const char*vendor;
	const char*holder;
}properties[]={
	{.compatible="xiaomi,xiaomi-fp",.property="irq-gpios",.vendor="xiaomi,gpio_irq"},
	{.compatible="xiaomi,xiaomi-fp",.property="vdd-supply",.vendor="fp_3v3_vreg-supply"},
	{.compatible="xiaomi,xiaomi-fp",.property="xiaomi,vendor-name",.vendor="xiaomi,vendor_names"},
	/* Microphones are fitted when the macro clocks them, whatever the values. */
	{.compatible="qcom,sm8550-lpass-va-macro",.property="qcom,dmic-sample-rate",.vendor="qcom,va-dmic-clk-div-factor"},
	/* The touch half of a TDDI shares the display's I/O rail, which the vendor binding lists on the display. */
	{.compatible="novatek,nt36532",.property="vddio-supply",.vendor="vddio-supply",.holder="qcom,dsi-display"},
	{.compatible="qcom,geni-i2c",.property="clock-frequency",.vendor="qcom,clk-freq-out"},
	{.compatible="qcom,geni-i2c-master-hub",.property="clock-frequency",.vendor="qcom,clk-freq-out"},
	/* The WLAN half of the WCN power sequencer; the RF clock is voted by the Bluetooth half. */
	{.compatible="qcom,wcn7860-pmu",.property="vddaon-supply",.vendor="vdd-wlan-aon-supply"},
	{.compatible="qcom,wcn7860-pmu",.property="vdddig-supply",.vendor="vdd-wlan-dig-supply"},
	{.compatible="qcom,wcn7860-pmu",.property="vddio-supply",.vendor="vdd-wlan-io-supply"},
	{.compatible="qcom,wcn7860-pmu",.property="vddio1p2-supply",.vendor="vdd-wlan-io12-supply"},
	{.compatible="qcom,wcn7860-pmu",.property="vddrfa1p2-supply",.vendor="vdd-wlan-rfa2-supply"},
	{.compatible="qcom,wcn7860-pmu",.property="vddrfa1p8-supply",.vendor="vdd-wlan-rfa1-supply"},
	{.compatible="qcom,wcn7860-pmu",.property="wlan-enable-gpios",.vendor="wlan-en-gpio"},
	{.compatible="qcom,wcn7860-pmu",.property="bt-enable-gpios",.vendor="qcom,bt-en-gpio"},
	{.compatible="qcom,wcn7860-pmu",.property="clocks",.vendor="clocks",.holder="qcom,peach-bt"},
	/* QPMX names the WCN7850 binding's supplies as it does; the enable line and RF clock it maps. */
	{.compatible="qcom,wcn7850-pmu",.property="wlan-enable-gpios",.vendor="wlan-en-gpio"},
	{.compatible="qcom,wcn7850-pmu",.property="clocks",.vendor="clocks",.holder="qcom,kiwi"},
};

/* A property by its upstream name, else by the vendor binding's name for it. */
const void*acpi_dt_getprop(const void*fdt,int node,const char*name,int*length){
	const void*value=fdt_getprop(fdt,node,name,length);
	for(size_t i=0;!value&&i<ARRAY_SIZE(properties);i++){
		int holder=node;
		if(strcmp(properties[i].property,name)||!acpi_dt_is_compatible(fdt,node,properties[i].compatible))continue;
		if(properties[i].holder){
			for(holder=of_node_offset_by_compatible(fdt,-1,properties[i].holder);holder>=0&&!acpi_dt_is_enabled(fdt,holder);
				holder=of_node_offset_by_compatible(fdt,holder,properties[i].holder));
			if(holder<0)continue;
		}
		value=fdt_getprop(fdt,holder,properties[i].vendor,length);
	}
	return value;
}

/* Register windows a vendor binding opens before the block upstream describes; the block starts @skip bytes in. */
static const struct{
	const char*compatible;
	size_t index;
	uint64_t skip;
}reg_windows[]={
	{.compatible="qcom,sun-tlmm",.index=0,.skip=0x100000},
	{.compatible="qcom,kera-tlmm",.index=0,.skip=0x100000},
	/* crypto-base is the crypto block; the engine's registers start 0x1a000 in. */
	{.compatible="qcom,qcedev",.index=0,.skip=0x1a000},
};

void acpi_dt_downstream_reg(const void*fdt,int node,size_t index,uint64_t*base,uint64_t*size){
	for(size_t i=0;i<ARRAY_SIZE(reg_windows);i++){
		if(reg_windows[i].index!=index||fdt_node_check_compatible(fdt,node,reg_windows[i].compatible))continue;
		if(size&&*size<=reg_windows[i].skip)return;
		*base+=reg_windows[i].skip;
		if(size)*size-=reg_windows[i].skip;
		return;
	}
}

/* The name @name goes by on @node itself: the upstream one, the vendor binding's, or NULL when neither is there. */
const char*acpi_dt_property_name(const void*fdt,int node,const char*name){
	if(fdt_getprop(fdt,node,name,NULL))return name;
	for(size_t i=0;i<ARRAY_SIZE(properties);i++)
		if(!properties[i].holder&&!strcmp(properties[i].property,name)&&acpi_dt_is_compatible(fdt,node,properties[i].compatible)&&
			fdt_getprop(fdt,node,properties[i].vendor,NULL))return properties[i].vendor;
	return NULL;
}

/*
 * Vendor bindings hang a device's streams on context bank nodes of their
 * own instead of its iommus; the secure bank stays with the hypervisor.
 */
static const struct{
	const char*compatible;
	const char*bank;
	const char*secure;
}iommu_banks[]={
	{"qcom,sde-kms","qcom,smmu_sde_unsec",NULL},
	{"qcom,kgsl-3d0","qcom,smmu-kgsl-cb","gfx3d_secure"},
};

/* The nodes whose iommus carry the streams of @node: itself, else the context banks its vendor binding names. */
size_t acpi_dt_iommu_sources(const void*fdt,int node,int*sources,size_t max){
	size_t count=0;
	if(fdt_getprop(fdt,node,"iommus",NULL)){
		if(max)sources[count++]=node;
		return count;
	}
	for(size_t i=0;i<ARRAY_SIZE(iommu_banks);i++){
		if(fdt_node_check_compatible(fdt,node,iommu_banks[i].compatible))continue;
		for(int bank=of_node_offset_by_compatible(fdt,-1,iommu_banks[i].bank);bank>=0&&count<max;
			bank=of_node_offset_by_compatible(fdt,bank,iommu_banks[i].bank)){
			const char*name=fdt_get_name(fdt,bank,NULL);
			if(!acpi_dt_is_enabled(fdt,bank)||!fdt_getprop(fdt,bank,"iommus",NULL))continue;
			if(iommu_banks[i].secure&&name&&!strcmp(name,iommu_banks[i].secure))continue;
			sources[count++]=bank;
		}
	}
	return count;
}

static bool soc_holds(const void*fdt,const char*soc){
	int length;
	const char*list;
	if(!soc)return true;
	list=fdt_getprop(fdt,0,"compatible",&length);
	for(int used=0;list&&used<length;used+=(int)strlen(list+used)+1)
		if(!strcmp(list+used,soc))return true;
	return false;
}

/* A compatible against a pattern whose one '*' stands for any run of characters. */
static bool matches(const char*compatible,const char*pattern){
	const char*star=strchr(pattern,'*');
	size_t head,tail,length=strlen(compatible);
	if(!star)return !strcmp(compatible,pattern);
	head=(size_t)(star-pattern),tail=strlen(star+1);
	return length>=head+tail&&!strncmp(compatible,pattern,head)&&!strcmp(compatible+length-tail,star+1);
}

static bool lists(const char*list,int length,const char*compatible){
	for(int used=0;list&&used<length;used+=(int)strlen(list+used)+1)
		if(matches(list+used,compatible))return true;
	return false;
}

static int bus_address(const void*fdt,int node,uint32_t*address){
	int length,parent=fdt_parent_offset(fdt,node);
	const fdt32_t*reg=fdt_getprop(fdt,node,"reg",&length);
	if(!reg)return -FDT_ERR_NOTFOUND;
	int sizes=parent>=0?fdt_size_cells(fdt,parent):-1;
	if(parent<0||fdt_address_cells(fdt,parent)!=1||sizes<0||length!=(int)sizeof(*reg)*(1+sizes))
		return -FDT_ERR_BADVALUE;
	*address=fdt32_to_cpu(reg[0]);
	return 0;
}

/* Only an address-qualified alias can supply the descriptor for a
 * probe-only owner. Leave ordinary compatible precedence unchanged. */
bool acpi_dt_address_alias(const void*fdt,int node,const char*name,const char*list,int length){
	uint32_t address;
	if(bus_address(fdt,node,&address))return false;
	for(size_t i=0;i<ARRAY_SIZE(aliases);i++){
		const downstream_alias*alias=aliases+i;
		if(alias->address&&alias->address==address&&!strcmp(name,alias->compatible)&&
			lists(list,length,alias->upstream))return true;
	}
	return false;
}

size_t acpi_dt_downstream_aliases(const void*fdt,int node,const char*list,int length,const char**upstream,size_t max){
	size_t count=0;
	const char*addressed=NULL;
	bool placed=false;
	int located=1;
	uint32_t address=0;
	for(size_t i=0;i<ARRAY_SIZE(aliases)&&count<max;i++){
		const downstream_alias*alias=aliases+i;
		if(!lists(list,length,alias->compatible)||lists(list,length,alias->upstream))continue;
		if(alias->property&&alias->value&&
			(fdt_stringlist_search(fdt,node,alias->property,alias->value)<0)!=alias->absent)continue;
		if(alias->property&&!alias->value&&(fdt_getprop(fdt,node,alias->property,NULL)==NULL)!=alias->absent)continue;
		if(alias->child&&!has_child(fdt,node,alias->child))continue;
		if(!soc_holds(fdt,alias->soc))continue;
		if(alias->address){
			if(!addressed)located=bus_address(fdt,node,&address);
			addressed=alias->compatible;
			if(located||address!=alias->address)continue;
			placed=true;
		}
		upstream[count++]=alias->upstream;
	}
	if(!addressed||placed)return count;
	const char*name=fdt_get_name(fdt,node,NULL);
	if(located==-FDT_ERR_NOTFOUND)acpi_dt_warn("%s: %s has no reg; not published",name,addressed);
	else if(located)acpi_dt_warn("%s: %s reg is not one single-cell address; not published",name,addressed);
	else acpi_dt_warn("%s: no %s part is known at address 0x%x; not published",name,addressed,(unsigned)address);
	return count;
}
