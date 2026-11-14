#define TAG "qcom-pil-info-test"
#include<defines.h>
#include<errno.h>
#include<stdlib.h>
#include<string.h>
#include<libfdt.h>
#include<kernel/core/of.h>
#include<kernel/core/driver.h>
#include<kernel/core/log.h>
#include<kernel/soc/dma.h>
#include<kernel/soc/qcom/pil-info.h>
#include<kernel/tests/selftest.h>

static unsigned passed,failed;

static void check(bool success,const char*description){
	if(success)passed++;
	else failed++,log_error("FAIL: %s",description);
}

static int qcom_pil_info_selftest(void){
	const driver*driver=driver_find_by_id("qcom-pil-info");
	dma_addr_t physical=0,decoy_physical=0;
	uint8_t*memory=NULL,*decoy=NULL;
	fdt tree=malloc(4096);
	device*dev=NULL;
	device_mem resource={.real=0x94c,.length=0xc8};
	bool started=false;
	int soc,imem,node,result;
	passed=failed=0;
	if(!driver||!tree){check(false,"allocate PIL relocation fixture");goto out;}
	if(fdt_create_empty_tree(tree,4096)){check(false,"create PIL relocation fixture tree");goto out;}
	dev=device_create_by_driver(driver);
	if(!dev){check(false,"allocate PIL relocation device");goto out;}
	dev->of=(of_node){.fdt=&tree,.node=0};
	memory=dma_alloc_coherent(dev,PAGE_SIZE,&physical);
	decoy=dma_alloc_coherent(dev,PAGE_SIZE,&decoy_physical);
	if(!memory||!decoy){check(false,"allocate PIL relocation memory");goto out;}
	memset(memory,0xa5,PAGE_SIZE);
	memset(decoy,0xa5,PAGE_SIZE);
	fdt32_t ranges[]={cpu_to_fdt32(0),cpu_to_fdt32(physical>>32),
		cpu_to_fdt32(physical),cpu_to_fdt32(PAGE_SIZE)};
	fdt32_t local[]={0,0,cpu_to_fdt32(PAGE_SIZE)};
	fdt32_t reg[]={cpu_to_fdt32(0x94c),cpu_to_fdt32(0xc8)};
	if(fdt_setprop_u32(tree,0,"#address-cells",2)||
	   fdt_setprop_u32(tree,0,"#size-cells",1)||(soc=fdt_add_subnode(tree,0,"soc"))<0||
	   fdt_setprop_u32(tree,soc,"#address-cells",1)||fdt_setprop_u32(tree,soc,"#size-cells",1)||
	   fdt_setprop(tree,soc,"ranges",ranges,sizeof(ranges))||
	   (imem=fdt_add_subnode(tree,soc,"imem@0"))<0||
	   fdt_setprop_u32(tree,imem,"#address-cells",1)||fdt_setprop_u32(tree,imem,"#size-cells",1)||
	   fdt_setprop(tree,imem,"ranges",local,sizeof(local))||
	   (node=fdt_add_subnode(tree,imem,"pil-reloc@94c"))<0||
	   fdt_setprop(tree,node,"reg",reg,sizeof(reg))){check(false,"build nested PIL relocation ranges");goto out;}
	strlcpy(dev->id,"pil-info-model",sizeof(dev->id));
	dev->of=(of_node){.fdt=&tree,.node=of_path_offset(tree,"/soc/imem@0/pil-reloc@94c")};
	resource.base=(uintptr_t)decoy+0x94c;
	dev->res=&resource;
	result=driver->probe(dev);
	check(!result,"probe the translated PIL relocation window");
	if(result)goto out;
	started=true;
	check(memory[0x94b]==0xa5&&memory[0x94c]==0&&memory[0xa13]==0&&memory[0xa14]==0xa5,
		"clear only the DT-translated IMEM child window");
	check(decoy[0x94c]==0xa5&&decoy[0xa13]==0xa5,"never touch an untranslated resource alias");
	check(!qcom_pil_info_store("modem",0x123456789ULL,0x2345),"store firmware relocation metadata");
	uint8_t expected[]={0x89,0x67,0x45,0x23,1,0,0,0,0x45,0x23,0,0};
	check(!memcmp(memory+0x94c,"modem",6)&&!memcmp(memory+0x954,expected,sizeof(expected)),
		"write the relocation address and size little endian in the translated window");
	check(!qcom_pil_info_store("modem",0x987654321ULL,0x4567)&&memory[0x960]==0,
		"update an existing entry without consuming another slot");
	if(SIZE_MAX>UINT32_MAX)check(qcom_pil_info_store("oversize",0,(size_t)UINT32_MAX+1U)==EOVERFLOW,
		"reject sizes not representable in firmware metadata");
out:
	if(started)check(!driver->remove(dev),"remove the PIL mapping and active table");
	if(memory)dma_free_coherent(dev,PAGE_SIZE,memory,physical);
	if(decoy)dma_free_coherent(dev,PAGE_SIZE,decoy,decoy_physical);
	if(dev){dev->res=NULL;free(dev->data);free(dev);}
	free(tree);
	log_info("PIL relocation self test: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(qcom_pil_info,"qcom-pil-info","PIL nested resource translation",
	qcom_pil_info_selftest,SELFTEST_DEFAULT);
