#define TAG "serial-console-test"
#include<errno.h>
#include<stdlib.h>
#include<string.h>
#include<libfdt.h>
#include<kernel/core/of.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/core/boot.h>
#include<kernel/core/cmdline.h>
#include<kernel/core/log.h>
#include<kernel/tests/selftest.h>
#include<kernel/tty/serial.h>
#include<kernel/tty/tty.h>
#include<kernel/tty/tty-stream.h>
#include"../../drivers/serial/msm-geni-private.h"

static unsigned passed,failed;
static fdt source_tree;

static fdt*console_source(const char*selection){
	return source_tree&&selection&&!strcmp(selection,"serial-test")?&source_tree:NULL;
}

REGISTER_BOOT_SERIAL_SOURCE(serial_console_model,console_source);

static void check(bool success,const char*description){
	if(success)passed++;
	else failed++,log_error("FAIL: %s",description);
}

static ssize_t console_write(device*dev,bool nonblock,uint8_t*data,size_t length,uint32_t flags){
	(void)dev;
	(void)nonblock;
	(void)data;
	(void)flags;
	return length;
}

static const serial_driver console_model={
	.driver={
		.id="serial-console-model",
		.name="Serial console selection model",
		.type=DRIVER_SERIAL,
		.features={.logger=true,.console=true},
	},
	.write=console_write,
};

static void remove_fixture(device*dev,bool registered){
	if(!dev)return;
	if(registered&&device_unregister(dev)){
		check(false,"unregister the isolated console fixture");return;
	}
	device_mem_free_all(dev);
	free(dev->data);
	free(dev);
}

static void test_selection(fdt tree){
	int node=-1;
	int chosen=of_path_offset(tree,"/chosen");
	int primary=of_path_offset(tree,"/serial-primary");
	int auxiliary=of_path_offset(tree,"/serial-auxiliary");
	int ramoops=of_path_offset(tree,"/reserved-memory/ramoops@3000");
	check(!boot_serial_find_console(tree,NULL,NULL,&node)&&node==primary,
		"stdout-path resolves an alias and its serial options");
	check(!boot_serial_find_console(tree,"/soc/qcom_ramoops",NULL,&node)&&node==ramoops,
		"explicit ramoops replaces the stdout UART");
	check(boot_serial_find_console(tree,"/missing",NULL,&node)==ENOENT&&node<0,
		"an unavailable explicit selection never falls through to another UART");
	if(fdt_delprop(tree,chosen,"stdout-path")){
		check(false,"remove stdout-path for fallback tests");return;
	}
	auxiliary=of_path_offset(tree,"/serial-auxiliary");
	primary=of_path_offset(tree,"/serial-primary");
	check(!boot_serial_find_console(tree,NULL,"msm_serial_dm,mmio32,0x2000",&node)&&node==auxiliary,
		"an address-selected early console works without stdout-path");
	check(!boot_serial_find_console(tree,NULL,NULL,&node)&&node==primary,
		"serial0 remains the fallback when no earlycon address is specified");
	check(!fdt_setprop_string(tree,of_path_offset(tree,"/chosen"),"stdout-path","serial-test:115200n8"),
		"restore stdout-path for device-probe tests");
	fdt other=malloc(4096);
	if(!other){check(false,"allocate a second console tree");return;}
	memcpy(other,tree,4096);
	source_tree=tree;
	check(!boot_serial_find_console(tree,"serial-test",NULL,&node)&&
		node==of_path_offset(tree,"/serial-primary"),
		"an explicit boot source selects its own console");
	check(boot_serial_find_console(other,"serial-test",NULL,&node)==ENOENT,
		"a boot source suppresses a matching console in another tree");
	source_tree=NULL;
	free(other);
}

struct generic_geni_fixture{
	uint64_t storage[512];
	fdt tree;
	geni_port port;
	device dev;
	device_mem mem;
	uint32_t regs[0x2000/sizeof(uint32_t)];
};

static void test_generic_geni_late(void){
	static char saved[8192];
	struct generic_geni_fixture*f=zalloc(sizeof(*f));
	const driver*drv;
	of_match*match=NULL;
	int aliases,chosen,uart,r;
	if(!f){check(false,"allocate a late generic GENI fixture");return;}
	f->tree=f->storage;
	chosen=uart=-1;
	if(fdt_create_empty_tree(f->tree,sizeof(f->storage))||
	   (chosen=fdt_add_subnode(f->tree,0,"chosen"))<0||
	   (uart=fdt_add_subnode(f->tree,0,"uart"))<0||
	   (aliases=fdt_add_subnode(f->tree,0,"aliases"))<0||
	   fdt_setprop_string(f->tree,aliases,"serial0","/uart")||
	   fdt_setprop_string(f->tree,chosen,"stdout-path","/uart")){
		check(false,"build a late generic GENI console tree");goto out;
	}
	uart=fdt_path_offset(f->tree,"/uart");
	drv=driver_find_by_compatible("qcom,geni-uart",strlen("qcom,geni-uart"),&match);
	if(!drv||!match||!drv->probe){check(false,"find the production generic GENI UART driver");goto out;}
	f->dev=(device){
		.driver=drv,.data=&f->port,.res=&f->mem,
		.of={.fdt=&f->tree,.node=uart,.match=match},
	};
	strlcpy(f->dev.id,"serial-generic-geni-late",sizeof(f->dev.id));
	f->mem=(device_mem){.base=(uint64_t)(uintptr_t)f->regs,.real=(uint64_t)(uintptr_t)f->regs,.length=sizeof(f->regs)};
	f->port.runtime_ready=true;
	cmdline_copy(saved,sizeof(saved));
	cmdline_set("loglevel=6",0);
	r=drv->probe(&f->dev);
	cmdline_set(saved,0);
	check(!r&&f->dev.features.logger&&f->dev.features.console,
		"a late generic GENI UART preserves its console logger capability");
	cmdline_set("loglevel=6",0);
	check(!r&&boot_serial_console_selected(&f->dev),
		"the probed generic GENI UART remains selected for late replay");
	cmdline_set(saved,0);
out:
	free(f);
}

static int serial_console_selftest(void){
	static char saved[8192];
	fdt tree=calloc(1,4096);
	serial_driver auxiliary=console_model;
	serial_driver unrelated=console_model;
	device*dormant=NULL;
	device*parent=NULL;
	size_t tty_before=0,tty_after=0,written=0;
	device*ports[2]={0};
	bool registered[2]={0};
	bool handoff=false;
	int nodes[2],aliases,chosen,reserved,node;
	passed=failed=0;
	test_generic_geni_late();
	cmdline_copy(saved,sizeof(saved));
	check(!tty_inventory_snapshot(NULL,0,&written,&tty_before),"snapshot the initial TTY inventory");
	unrelated.tty=(serial_tty){.name_prefix="ttyIsolationProbe",.major=241,.count=1};
	dormant=device_create_by_driver(&unrelated.driver);
	if(dormant)strlcpy(dormant->id,"serial-isolation-dormant",sizeof(dormant->id));
	if(!dormant||device_register(drv_system,dormant)){
		check(false,"register an unrelated dormant serial device");goto done;
	}
	parent=device_create_by_driver(&console_model.driver);
	if(parent)strlcpy(parent->id,"serial-console-fixture",sizeof(parent->id));
	if(!parent||device_register(drv_system,parent)||driver_call_probe(parent)){
		check(false,"start the isolated serial fixture parent");goto done;
	}
	if(!tree){check(false,"allocate console fixture");goto done;}
	if(fdt_create_empty_tree(tree,4096)||
	   fdt_setprop_u32(tree,0,"#address-cells",1)||
	   fdt_setprop_u32(tree,0,"#size-cells",1)||
	   fdt_add_subnode(tree,0,"serial-primary")<0||
	   fdt_add_subnode(tree,0,"serial-auxiliary")<0||
	   (reserved=fdt_add_subnode(tree,0,"reserved-memory"))<0||
	   (node=fdt_add_subnode(tree,reserved,"ramoops@3000"))<0||
	   fdt_setprop_string(tree,node,"compatible","ramoops")||
	   fdt_setprop_u32(tree,node,"console-size",0x1000)||
	   (aliases=fdt_add_subnode(tree,0,"aliases"))<0||
	   fdt_setprop_string(tree,aliases,"serial-test","/serial-primary")||
	   fdt_setprop_string(tree,aliases,"serial0","/serial-primary")||
	   (chosen=fdt_add_subnode(tree,0,"chosen"))<0||
	   fdt_setprop_string(tree,chosen,"stdout-path","serial-test:115200n8")){
		check(false,"build console fixture");goto done;
	}
	for(unsigned index=0;index<2;index++){
		fdt32_t reg[]={cpu_to_fdt32(index?0x2000:0x1000),cpu_to_fdt32(0x100)};
		node=of_path_offset(tree,index?"/serial-auxiliary":"/serial-primary");
		if(fdt_setprop(tree,node,"reg",reg,sizeof(reg))){
			check(false,"give fallback UARTs register addresses");goto done;
		}
	}
	test_selection(tree);
	auxiliary.tty=(serial_tty){.name_prefix="ttyConsoleTest",.major=240,.count=1};
	nodes[0]=of_path_offset(tree,"/serial-primary");
	nodes[1]=of_path_offset(tree,"/serial-auxiliary");
	for(unsigned index=0;index<2;index++){
		of_node node={.fdt=&tree,.node=nodes[index]};
		ports[index]=device_create_by_driver(index?&auxiliary.driver:&console_model.driver);
		if(!ports[index]||device_fill_of_node(ports[index],&node)||
		   device_register(parent,ports[index])){
			check(false,"register model UARTs");goto done;
		}
		registered[index]=true;
	}
	(void)device_probe_subtree(parent);
	check(dormant->status==DEVICE_STOPPED,"console fixtures leave unrelated devices unprobed");
	check(ports[0]->status==DEVICE_STARTED&&ports[1]->status==DEVICE_STARTED,
		"both console and ordinary serial ports probe");
	check(log_unregister_flush_cb_by_name(ports[1]->id)==ENOENT,
		"a non-stdout serial port receives no log backend");
	check(log_unregister_flush_cb_by_name(ports[0]->id)==0,
		"the aliased stdout console receives a log backend");
	cmdline_set("console=ttyConsoleTest0,115200n8",0);
	check(boot_serial_console_selected(ports[0])&&!boot_serial_console_selected(ports[1]),
		"an unresolved TTY console name preserves the stdout fallback");
	check(!serial_logger_register(ports[0],LOG_ALL),"restore the fallback logger before handoff");
	handoff=true;
	check(!tty_populate_backend(ports[1]),"publish only the requested fixture TTY console");
	check(!boot_serial_console_selected(ports[0])&&boot_serial_console_selected(ports[1]),
		"a resolved TTY console replaces the stdout selection");
	check(log_unregister_flush_cb_by_name(ports[0]->id)==ENOENT,
		"TTY handoff removes the previous console logger");
	check(log_unregister_flush_cb_by_name(ports[1]->id)==0,
		"TTY handoff attaches exactly the requested logger");
done:
	cmdline_set(saved,0);
	for(unsigned index=0;index<2;index++)if(ports[index]){
		(void)log_unregister_flush_cb_by_name(ports[index]->id);
		remove_fixture(ports[index],registered[index]);
	}
	if(handoff)for(list_ext*entry=list_first_ext(drv_devices);entry;entry=list_next_ext(entry)){
		device*dev=LIST_DATA(entry,device*);
		if(dev->status==DEVICE_STARTED&&boot_serial_console_selected(dev))
			(void)serial_logger_register(dev,LOG_ALL);
	}
	check(!tty_inventory_snapshot(NULL,0,&written,&tty_after)&&tty_before==tty_after,
		"console fixtures leave no extra TTY endpoints behind");
	remove_fixture(dormant,dormant&&dormant->bus_registered);
	remove_fixture(parent,parent&&parent->bus_registered);
	free(tree);
	log_info("Serial console selection self test: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(serial_console,"serial-console",
	"Only selected serial consoles become log backends",
	serial_console_selftest,SELFTEST_DEFAULT);
