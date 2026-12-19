/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<kernel/core/cmdline.h>
#include<kernel/core/driver.h>
#include<kernel/core/fdt.h>
#include<kernel/fs/filesystem.h>
#include<kernel/tests/selftest.h>
#include<errno.h>
#include<libfdt.h>
#include<stdlib.h>
#include<string.h>

typedef enum serial_kind{
	SERIAL_WRAPPER,
	SERIAL_UART,
	SERIAL_UARTDM,
	SERIAL_I2C,
	SERIAL_SPI,
	SERIAL_QUP_I2C,
	SERIAL_QUP_SPI,
	SERIAL_GPI,
	SERIAL_BAM,
}serial_kind;

typedef struct serial_stats{
	unsigned seen,enabled,parsed,matched,missing,dependencies,errors;
}serial_stats;

typedef struct serial_seen{
	int node;
	const char*path;
}serial_seen;

static char fixture_path[128];
REGISTER_CMDLINE(qcom_serial_dt_fixture){
	.key="qcom_serial_dt_fixture=",.type=cmd_cb_str,
	.target.ptr=fixture_path,.val_len=sizeof(fixture_path),
};

static const char*serial_kind_name(serial_kind kind){
	switch(kind){
		case SERIAL_WRAPPER:return "wrapper";
		case SERIAL_UART:return "uart";
		case SERIAL_UARTDM:return "uartdm";
		case SERIAL_I2C:return "i2c";
		case SERIAL_SPI:return "spi";
		case SERIAL_QUP_I2C:return "qup-i2c";
		case SERIAL_QUP_SPI:return "qup-spi";
		case SERIAL_GPI:return "gpi";
		case SERIAL_BAM:return "bam";
	}
	return "unknown";
}

static bool classify(fdt tree,int node,serial_kind*kind){
	const char*comp;
	int length;
	for(int i=0;(comp=fdt_stringlist_get(tree,node,"compatible",i,&length))&&length>0;i++){
		if(!strcmp(comp,"qcom,geni-se-qup")||!strcmp(comp,"qcom,qupv3-geni-se")||
			!strcmp(comp,"qcom,geni-se-i2c-master-hub")||
			!strcmp(comp,"qcom,geni-i2c-master-hub")||!strcmp(comp,"qcom,i2c-hub")){
			*kind=SERIAL_WRAPPER;
			return true;
		}
		if(!strcmp(comp,"qcom,msm-uartdm-v1.4")||!strcmp(comp,"qcom,msm-uartdm")){
			*kind=SERIAL_UARTDM;
			return true;
		}
		if(!strcmp(comp,"qcom,geni-uart")||!strcmp(comp,"qcom,geni-debug-uart")||
			!strcmp(comp,"qcom,msm-geni-console")||!strcmp(comp,"qcom,msm-geni-serial-hs")){
			*kind=SERIAL_UART;
			return true;
		}
		if(!strcmp(comp,"qcom,i2c-qup-v2.2.1")){
			*kind=SERIAL_QUP_I2C;
			return true;
		}
		if(!strcmp(comp,"qcom,spi-qup-v2.2.1")){
			*kind=SERIAL_QUP_SPI;
			return true;
		}
		if(!strcmp(comp,"qcom,geni-i2c")||!strcmp(comp,"qcom,i2c-geni")){
			*kind=SERIAL_I2C;
			return true;
		}
		if(!strcmp(comp,"qcom,geni-spi")||!strcmp(comp,"qcom,spi-geni")){
			*kind=SERIAL_SPI;
			return true;
		}
		if(strstr(comp,"gpi-dma")){
			*kind=SERIAL_GPI;
			return true;
		}
		if(!strncmp(comp,"qcom,bam-v",10)){
			*kind=SERIAL_BAM;
			return true;
		}
	}
	return false;
}

static bool node_enabled(fdt tree,int node){
	for(int at=node;at>=0;at=fdt_parent_offset(tree,at))
		if(!fdt_is_enabled(tree,at))return false;
	return true;
}

static int property_count(fdt tree,int node,const char*name){
	int count=fdt_stringlist_count(tree,node,name);
	return count==-FDT_ERR_NOTFOUND?0:count;
}

static int check_phandles(
	fdt tree,int node,const char*name,const char*cells,bool required,
	unsigned*count,const char**problem
){
	int index=0,r;
	of_node from={.fdt=&tree,.node=node};
	of_phandle_args args;
	if(!fdt_getprop(tree,node,name,NULL)){
		if(required){if(problem)*problem="missing named supplier list";return EINVAL;}
		*count=0;
		return 0;
	}
	while(index<64){
		r=cells?of_parse_phandle_with_args(&from,name,cells,index,&args):
			of_parse_phandle_with_fixed_args(&from,name,0,index,&args);
		if(r==ENOENT)break;
		if(r){if(problem)*problem="malformed supplier phandle";return EINVAL;}
		if(args.node.node<0){
			if(problem)*problem="supplier node is outside the tree";
			return EINVAL;
		}
		index++;
	}
	if(index==64){if(problem)*problem="supplier list is unbounded";return EINVAL;}
	*count=(unsigned)index;
	return 0;
}

static int check_named_phandles(
	fdt tree,int node,const char*property,const char*names,const char*cells,
	bool required,const char**problem
){
	unsigned suppliers=0,labels=property_count(tree,node,names);
	int r=check_phandles(tree,node,property,cells,required,&suppliers,problem);
	if(r)return r;
	if(labels<0){if(problem)*problem="malformed supplier name list";return EINVAL;}
	if(suppliers!=(unsigned)labels){
		if(problem)*problem="supplier and name counts differ";
		return EINVAL;
	}
	return 0;
}

static int check_reg(fdt tree,int node,const char**problem){
	int parent=fdt_parent_offset(tree,node),length,ac,sc;
	const void*reg=fdt_getprop(tree,node,"reg",&length);
	if(!reg||length<=0){*problem="missing reg";return EINVAL;}
	ac=fdt_address_cells(tree,parent),sc=fdt_size_cells(tree,parent);
	if(ac<0||ac>2||sc<0||sc>2||length%(4*(ac+sc))){
		*problem="reg does not match its parent address format";
		return EINVAL;
	}
	return 0;
}

static int check_interrupts(fdt tree,int node,const char**problem){
	int length,extended;
	const void*irqs=fdt_getprop(tree,node,"interrupts",&length);
	const void*irqs_ext=fdt_getprop(tree,node,"interrupts-extended",&extended);
	if(!irqs&&!irqs_ext){*problem="missing interrupts";return EINVAL;}
	if(irqs&&(!length||length%4)){*problem="malformed interrupts";return EINVAL;}
	if(irqs_ext&&(!extended||extended%4)){*problem="malformed interrupts-extended";return EINVAL;}
	return 0;
}

static int check_gpi(fdt tree,int node,const char**problem){
	const fdt32_t*cells=fdt_getprop(tree,node,"#dma-cells",NULL);
	const fdt32_t*channels=fdt_getprop(tree,node,"dma-channels",NULL);
	const fdt32_t*mask=fdt_getprop(tree,node,"dma-channel-mask",NULL);
	const fdt32_t*downstream_channels=fdt_getprop(tree,node,"qcom,max-num-gpii",NULL);
	const fdt32_t*downstream_mask=fdt_getprop(tree,node,"qcom,gpii-mask",NULL);
	const fdt32_t*statics=fdt_getprop(tree,node,"qcom,static-gpii-mask",NULL);
	const fdt32_t*factor=fdt_getprop(tree,node,"qcom,ev-factor",NULL);
	uint32_t number,mask_value,enabled=0,highest=0;
	uint64_t base=0,size=0;
	int length=0;
	const void*irqs;
	if(!cells||(fdt32_to_cpu(*cells)!=3&&fdt32_to_cpu(*cells)!=5)){
		*problem="#dma-cells must be 3 or 5";
		return EINVAL;
	}
	if((channels&&downstream_mask)||(downstream_channels&&mask)){
		*problem="cannot mix the upstream and downstream GPI capacity properties";
		return EINVAL;
	}
	if(fdt32_to_cpu(*cells)==5&&(!downstream_channels||!downstream_mask)){
		*problem="5-cell requests require the downstream capacity properties";
		return EINVAL;
	}
	if(fdt32_to_cpu(*cells)==3&&(!channels||!mask)){
		*problem="3-cell requests require dma-channels and dma-channel-mask";
		return EINVAL;
	}
	if(!channels){channels=downstream_channels;mask=downstream_mask;}
	number=fdt32_to_cpu(*channels),mask_value=fdt32_to_cpu(*mask);
	if(!number||number>32||!mask_value||(number<32&&(mask_value>>number))){
		*problem="DMA channel mask exceeds the declared capacity";
		return EINVAL;
	}
	enabled=mask_value;
	if(statics){
		uint32_t static_value=fdt32_to_cpu(*statics);
		if(static_value&(number<32?~((uint32_t)BIT(number)-1U):0)){
			*problem="static instance mask exceeds the declared capacity";
			return EINVAL;
		}
		enabled|=static_value;
	}
	if(factor){
		uint32_t value=fdt32_to_cpu(*factor);
		if(value>=32U||number>(UINT32_MAX>>value)){
			*problem="event ring factor overflows the instance count";
			return EINVAL;
		}
	}
	for(unsigned bit=0;bit<32;bit++)if(enabled&BIT(bit))highest=bit+1U;
	if(check_reg(tree,node,problem))return EINVAL;
	if(!fdt_get_reg(tree,node,0,&base,&size)||size<0x4000ULL*highest){
		*problem="register window does not cover every enabled instance";
		return EINVAL;
	}
	if((irqs=fdt_getprop(tree,node,"interrupts",&length))){
		if(!length||length%4||(unsigned)length/4U<highest){
			*problem="interrupt list does not cover every enabled instance";
			return EINVAL;
		}
	}
	return 0;
}

static int check_bam(fdt tree,int node,const char**problem){
	const fdt32_t*cells=fdt_getprop(tree,node,"#dma-cells",NULL);
	const fdt32_t*channels=fdt_getprop(tree,node,"num-channels",NULL);
	const fdt32_t*ees=fdt_getprop(tree,node,"qcom,num-ees",NULL);
	if(!cells||fdt32_to_cpu(*cells)!=1){*problem="BAM must expose one DMA cell";return EINVAL;}
	if(!fdt_getprop(tree,node,"clocks",NULL)&&
		(!channels||!fdt32_to_cpu(*channels)||!ees||!fdt32_to_cpu(*ees))){
		*problem="missing BAM channel or execution-environment count";
		return EINVAL;
	}
	return check_reg(tree,node,problem);
}

static int check_node(
	fdt tree,int node,serial_kind kind,const char**problem
){
	if(kind!=SERIAL_BAM&&kind!=SERIAL_GPI)if(check_reg(tree,node,problem))return EINVAL;
	if(kind==SERIAL_GPI)return check_gpi(tree,node,problem);
	if(kind==SERIAL_BAM)return check_bam(tree,node,problem);
	if(kind!=SERIAL_WRAPPER&&check_interrupts(tree,node,problem))return EINVAL;
	if(kind!=SERIAL_UART&&kind!=SERIAL_I2C&&kind!=SERIAL_SPI){
		if(check_named_phandles(tree,node,"clocks","clock-names","#clock-cells",true,problem))
			return EINVAL;
	}
	if(kind==SERIAL_I2C||kind==SERIAL_SPI||kind==SERIAL_UART){
		if(check_named_phandles(tree,node,"clocks","clock-names","#clock-cells",true,problem))
			return EINVAL;
	}
	if(fdt_getprop(tree,node,"dmas",NULL)){
		if(check_named_phandles(tree,node,"dmas","dma-names","#dma-cells",false,problem))
			return EINVAL;
	}
	if(fdt_getprop(tree,node,"interconnects",NULL)){
		unsigned count=0;
		int names=property_count(tree,node,"interconnect-names");
		if(check_phandles(tree,node,"interconnects","#interconnect-cells",false,&count,problem))
			return EINVAL;
		if(names<0||count!=2U*(unsigned)names){
			if(problem)*problem="interconnect paths do not match their names";
			return EINVAL;
		}
	}
	if(fdt_getprop(tree,node,"iommus",NULL)){
		unsigned count=0;
		if(check_phandles(tree,node,"iommus","#iommu-cells",false,&count,problem))return EINVAL;
	}
	if(fdt_getprop(tree,node,"pinctrl-0",NULL)){
		unsigned count=0;
		if(check_phandles(tree,node,"pinctrl-0",NULL,false,&count,problem))return EINVAL;
	}
	return 0;
}

static const char*node_compatible(fdt tree,int node){
	int length;
	const char*comp=fdt_stringlist_get(tree,node,"compatible",0,&length);
	return comp&&length>0?comp:"unknown";
}

static void report_kind(serial_kind kind,serial_stats*stats){
	log_info("  %-9s seen %u enabled %u parsed %u matched %u missing %u dependency %u errors %u",
		serial_kind_name(kind),stats->seen,stats->enabled,stats->parsed,stats->matched,
		stats->missing,stats->dependencies,stats->errors);
}

static unsigned property_words(fdt tree,int node,const char*name){
	int length=0;
	if(!fdt_getprop(tree,node,name,&length)||length<=0)return 0;
	return (unsigned)length/4U;
}

static void report_node(fdt tree,int node,serial_kind kind,const char*path){
	uint64_t base=0,size=0;
	if(!fdt_get_reg(tree,node,0,&base,&size))base=size=0;
	if(kind==SERIAL_GPI){
		const fdt32_t*channels=fdt_getprop(tree,node,"dma-channels",NULL);
		const fdt32_t*mask=fdt_getprop(tree,node,"dma-channel-mask",NULL);
		const fdt32_t*statics=fdt_getprop(tree,node,"qcom,static-gpii-mask",NULL);
		if(!channels){
			channels=fdt_getprop(tree,node,"qcom,max-num-gpii",NULL);
			mask=fdt_getprop(tree,node,"qcom,gpii-mask",NULL);
		}
		log_info("%s: %s %s reg=%#llx+%#llx irq=%u clocks=%u icc=%u dmas=%u channels=%u mask=%#x static=%#x",
			path,serial_kind_name(kind),node_compatible(tree,node),
			(unsigned long long)base,(unsigned long long)size,
			property_words(tree,node,"interrupts"),property_words(tree,node,"clock-names"),
			property_words(tree,node,"interconnects"),property_words(tree,node,"dmas"),
			channels?fdt32_to_cpu(*channels):0U,mask?fdt32_to_cpu(*mask):0U,
			statics?fdt32_to_cpu(*statics):0U);
	}else if(kind==SERIAL_BAM){
		const fdt32_t*ee=fdt_getprop(tree,node,"qcom,ee",NULL);
		log_info("%s: %s %s reg=%#llx+%#llx irq=%u clocks=%u dmas=%u ee=%u",
			path,serial_kind_name(kind),node_compatible(tree,node),
			(unsigned long long)base,(unsigned long long)size,
			property_words(tree,node,"interrupts"),property_words(tree,node,"clock-names"),
			property_words(tree,node,"dmas"),ee?fdt32_to_cpu(*ee):0U);
	}else log_info("%s: %s %s reg=%#llx+%#llx irq=%u clocks=%u icc=%u dmas=%u",
		path,serial_kind_name(kind),node_compatible(tree,node),
		(unsigned long long)base,(unsigned long long)size,
		property_words(tree,node,"interrupts"),property_words(tree,node,"clock-names"),
		property_words(tree,node,"interconnects"),property_words(tree,node,"dmas"));
}

static int verify_tree(fdt tree,bool quiet,unsigned*all_parsed,unsigned*all_missing,unsigned*all_errors){
	serial_stats stats[9]={0};
	serial_seen enabled[128];
	unsigned enabled_count=0;
	int depth=0,r=0;
	for(int node=fdt_next_node(tree,-1,&depth);node>=0;node=fdt_next_node(tree,node,&depth)){
		serial_kind kind;
		const char*problem=NULL;
		char path[256];
		of_match*match=NULL;
		const driver*driver;
		bool on=node_enabled(tree,node);
		if(!classify(tree,node,&kind))continue;
		stats[kind].seen++;
		if(on)stats[kind].enabled++;
		if(fdt_get_path(tree,node,path,sizeof(path)))strlcpy(path,"<path unavailable>",sizeof(path));
		if(check_node(tree,node,kind,&problem)){
			stats[kind].errors++;
			if(!quiet)log_error("%s: %s (%s)",path,problem,node_compatible(tree,node));
			r=EINVAL;
			continue;
		}
		stats[kind].parsed++;
		if(!quiet)report_node(tree,node,kind,path);
		driver=driver_find_by_node(tree,node,&match);
		if(!driver)for(int i=0;;i++){
			int length;
			const char*comp=fdt_stringlist_get(tree,node,"compatible",i,&length);
			if(!comp||length<=0)break;
			if((driver=driver_find_by_compatible(comp,length,&match)))break;
		}
		if(driver)stats[kind].matched++;
		else if(on){
			stats[kind].missing++;
			if(!quiet)log_warn("%s: no driver for %s",path,node_compatible(tree,node));
		}
		if(on){
			if(kind==SERIAL_I2C||kind==SERIAL_SPI||kind==SERIAL_UART||kind==SERIAL_QUP_I2C||
				kind==SERIAL_QUP_SPI||kind==SERIAL_UARTDM){
				if(enabled_count<ARRAY_SIZE(enabled))
					enabled[enabled_count++]=(serial_seen){.node=node,.path=path};
				else{
					stats[kind].errors++;
					if(!quiet)log_error("%s: too many enabled serial engines",path);
					r=EIO;
				}
			}
		}
	}
	for(unsigned i=0;i<enabled_count;i++)for(unsigned j=i+1;j<enabled_count;j++){
		int a=enabled[i].node,b=enabled[j].node;
		serial_kind ka,kb;
		if(fdt_parent_offset(tree,a)!=fdt_parent_offset(tree,b))continue;
		if(!classify(tree,a,&ka)||!classify(tree,b,&kb))continue;
		uint64_t aba,asz,abb,bsz;
		if(!fdt_get_reg(tree,a,0,&aba,&asz)||!fdt_get_reg(tree,b,0,&abb,&bsz))continue;
		if(aba!=abb)continue;
		stats[ka].errors++,stats[kb].errors++;
		if(!quiet)log_error("%s and %s enable two protocols in one serial engine",enabled[i].path,enabled[j].path);
		r=EINVAL;
	}
	if(!quiet)for(unsigned kind=0;kind<ARRAY_SIZE(stats);kind++)report_kind(kind,&stats[kind]);
	for(unsigned kind=0;kind<ARRAY_SIZE(stats);kind++){
		*all_parsed+=stats[kind].parsed;
		*all_missing+=stats[kind].missing;
		*all_errors+=stats[kind].errors;
	}
	return r;
}

static int verify_fixture(const char*path,unsigned*parsed,unsigned*missing,unsigned*errors){
	file*handle=NULL;
	fdt tree=NULL;
	size_t length=0,done=0;
	int r;
	if((r=file_open(NULL,&handle,path,FILE_READ))!=0)return r;
	if((r=file_get_size(handle,&length))!=0)goto out;
	if(length<sizeof(struct fdt_header)||length>4U*1024U*1024U){r=EINVAL;goto out;}
	if(!(tree=malloc(length))){r=ENOMEM;goto out;}
	if((r=file_read(handle,tree,length,&done))!=0)goto out;
	if(done!=length||fdt_check_header(tree)||fdt_totalsize(tree)>length){r=EINVAL;goto out;}
	log_info("fixture %s: %u bytes",path,(unsigned)length);
	r=verify_tree(tree,false,parsed,missing,errors);
out:
	file_close(handle);
	free(tree);
	return r;
}

typedef struct dt_negative_fixture{
	uint64_t storage[512];
	fdt tree;
	int soc;
}dt_negative_fixture;

static int negative_fixture_init(dt_negative_fixture*f){
	int root,soc,clk,dma;
	f->tree=f->storage;
	if(fdt_create_empty_tree(f->storage,sizeof(f->storage)))return EINVAL;
	root=fdt_path_offset(f->tree,"/");
	if(root<0||fdt_setprop_u32(f->tree,root,"#address-cells",2)||
		fdt_setprop_u32(f->tree,root,"#size-cells",2))return EINVAL;
	if((soc=fdt_add_subnode(f->tree,root,"soc"))<0)return EINVAL;
	f->soc=soc;
	if(fdt_setprop_u32(f->tree,soc,"#address-cells",2)||
		fdt_setprop_u32(f->tree,soc,"#size-cells",2)||
		fdt_setprop(f->tree,soc,"ranges",NULL,0)||
		(clk=fdt_add_subnode(f->tree,soc,"clock"))<0||
		fdt_setprop_u32(f->tree,clk,"#clock-cells",0)||
		fdt_setprop_u32(f->tree,clk,"phandle",1)||
		fdt_setprop_string(f->tree,clk,"compatible","fixed-clock"))return EINVAL;
	if((dma=fdt_add_subnode(f->tree,soc,"dma"))<0||
		fdt_setprop_u32(f->tree,dma,"#dma-cells",3)||
		fdt_setprop_u32(f->tree,dma,"phandle",2)||
		fdt_setprop_string(f->tree,dma,"compatible","selftest,dma"))return EINVAL;
	return 0;
}

static int negative_serial_node(dt_negative_fixture*f,const char*name,const char*compatible,int clocks,int dmas){
	fdt32_t reg[]={cpu_to_fdt32(0),cpu_to_fdt32(0x1000),cpu_to_fdt32(0),cpu_to_fdt32(0x100)};
	fdt32_t irqs[]={cpu_to_fdt32(0),cpu_to_fdt32(1),cpu_to_fdt32(4)};
	fdt32_t clk[]={cpu_to_fdt32(1),cpu_to_fdt32(1)};
	fdt32_t dma[]={cpu_to_fdt32(2),cpu_to_fdt32(0),cpu_to_fdt32(0),cpu_to_fdt32(0),
		cpu_to_fdt32(2),cpu_to_fdt32(1),cpu_to_fdt32(0),cpu_to_fdt32(0)};
	static const char clock_names[]="core\0iface";
	static const char dma_names[]="tx\0rx";
	int node=fdt_add_subnode(f->tree,f->soc,name);
	if(node<0||fdt_setprop_string(f->tree,node,"compatible",compatible)||
		fdt_setprop(f->tree,node,"reg",reg,sizeof(reg))||
		fdt_setprop(f->tree,node,"interrupts",irqs,sizeof(irqs)))return EINVAL;
	if(clocks>=0&&fdt_setprop(f->tree,node,"clocks",clk,(size_t)clocks*sizeof(clk[0])))return EINVAL;
	if(fdt_setprop(f->tree,node,"clock-names",clock_names,sizeof(clock_names)))return EINVAL;
	if(dmas>=0&&fdt_setprop(f->tree,node,"dmas",dma,(size_t)dmas*sizeof(dma[0])))return EINVAL;
	if(fdt_setprop(f->tree,node,"dma-names",dma_names,sizeof(dma_names)))return EINVAL;
	return 0;
}

static int negative_contract_tests(void){
	static dt_negative_fixture f;
	unsigned parsed=0,missing=0,errors=0;
	int node,other;
	fdt32_t truncated_dmas[]={cpu_to_fdt32(2),cpu_to_fdt32(0),cpu_to_fdt32(0)};
	if(negative_fixture_init(&f))return EINVAL;
	node=fdt_add_subnode(f.tree,f.soc,"serial@1000");
	if(node<0)return EINVAL;
	if(fdt_setprop_string(f.tree,node,"compatible","qcom,i2c-qup-v2.2.1")||
		fdt_setprop_u32(f.tree,node,"clocks",99))return EINVAL;
	log_info("S01 negative: missing supplier");
	if(verify_tree(f.tree,true,&parsed,&missing,&errors)!=EINVAL)return EIO;

	if(negative_fixture_init(&f))return EINVAL;
	if(negative_serial_node(&f,"serial@1000","qcom,i2c-qup-v2.2.1",1,2))return EINVAL;
	log_info("S01 negative: truncated clocks");
	if(verify_tree(f.tree,true,&parsed,&missing,&errors)!=EINVAL)return EIO;

	if(negative_fixture_init(&f))return EINVAL;
	if(negative_serial_node(&f,"serial@1000","qcom,i2c-qup-v2.2.1",2,1))return EINVAL;
	log_info("S01 negative: truncated dma names");
	if(verify_tree(f.tree,true,&parsed,&missing,&errors)!=EINVAL)return EIO;

	if(negative_fixture_init(&f))return EINVAL;
	if(negative_serial_node(&f,"serial@1000","qcom,i2c-qup-v2.2.1",2,2))return EINVAL;
	node=fdt_path_offset(f.tree,"/soc/serial@1000");
	if(node<0||fdt_setprop(f.tree,node,"dmas",truncated_dmas,sizeof(truncated_dmas)))return EINVAL;
	log_info("S01 negative: truncated dma specifier");
	if(verify_tree(f.tree,true,&parsed,&missing,&errors)!=EINVAL)return EIO;

	if(negative_fixture_init(&f))return EINVAL;
	if(negative_serial_node(&f,"i2c@1000","qcom,i2c-qup-v2.2.1",2,2)||
		negative_serial_node(&f,"spi@1000","qcom,spi-qup-v2.2.1",2,2))return EINVAL;
	log_info("S01 negative: two enabled protocols");
	if(verify_tree(f.tree,true,&parsed,&missing,&errors)!=EINVAL)return EIO;

	if(negative_fixture_init(&f))return EINVAL;
	if(negative_serial_node(&f,"i2c@1000","qcom,i2c-qup-v2.2.1",2,-1))return EINVAL;
	node=fdt_path_offset(f.tree,"/soc/i2c@1000");
	if(node<0||fdt_setprop_string(f.tree,node,"status","disabled"))return EINVAL;
	if(negative_serial_node(&f,"spi@1000","qcom,spi-qup-v2.2.1",2,-1))return EINVAL;
	other=fdt_path_offset(f.tree,"/soc/spi@1000");
	if(other<0||fdt_setprop_string(f.tree,other,"status","disabled"))return EINVAL;
	log_info("S01 positive: two disabled protocols");
	if(verify_tree(f.tree,true,&parsed,&missing,&errors))return EIO;
	return 0;
}

static int qcom_serial_dt_selftest(void){
	char*manifest=NULL;
	file*handle=NULL;
	size_t length=0,done=0;
	unsigned parsed=0,missing=0,errors=0;
	int r=ENODEV;
	if(!fixture_path[0])return ENODEV;
	if((r=negative_contract_tests()))return r;
	if(strstr(fixture_path,".dtb")){
		r=verify_fixture(fixture_path,&parsed,&missing,&errors);
	}else{
		if((r=file_open(NULL,&handle,fixture_path,FILE_READ))!=0)return r;
		if((r=file_get_size(handle,&length))!=0||!length||length>16384){r=EINVAL;goto out;}
		if(!(manifest=malloc(length+1))){r=ENOMEM;goto out;}
		if((r=file_read(handle,manifest,length,&done))!=0)goto out;
		manifest[length]=0;
		for(char*line=manifest,*next;line&&*line;line=next){
			unsigned line_parsed=0,line_missing=0,line_errors=0;
			next=strchr(line,'\n');
			if(next)*next++=0;
			if(*line==0)continue;
			if(*line=='#'||*line=='\r')continue;
			char*end=line+strlen(line);
			while(end>line&&(end[-1]=='\r'||end[-1]==' '))end--;
			*end=0;
			if(!*line)continue;
			if((r=verify_fixture(line,&line_parsed,&line_missing,&line_errors))!=0)break;
			parsed+=line_parsed,missing+=line_missing,errors+=line_errors;
		}
	}
	log_info("Qualcomm serial DT check: %u parsed, %u drivers missing, %u errors",parsed,missing,errors);
	if(!r&&errors)r=EIO;
out:
	file_close(handle);
	free(manifest);
	return r;
}

REGISTER_DRIVER_SELFTEST(qcom_serial_dt,"qcom-serial-dt",
	"Qualcomm serial device-tree resources",qcom_serial_dt_selftest,
	SELFTEST_ALLOW_ENODEV);
