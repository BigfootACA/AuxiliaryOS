/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"vm-host.h"
#include<errno.h>
#include<string.h>
#include<libfdt.h>

#define FDT_PHANDLE_GIC 1
#define FDT_PHANDLE_CLK 2
#define FDT_PHANDLE_POOL 3

static uint32_t be32(uint32_t v){
	return ((v&0xffU)<<24)|((v&0xff00U)<<8)|((v>>8)&0xff00U)|((v>>24)&0xffU);
}

static int prop_u32(void*fdt,const char*name,uint32_t value){
	uint32_t v=be32(value);
	return fdt_property(fdt,name,&v,sizeof(v));
}

static int prop_cells(void*fdt,const char*name,uint64_t value){
	uint32_t v[2]={be32((uint32_t)(value>>32)),be32((uint32_t)value)};
	return fdt_property(fdt,name,v,sizeof(v));
}

static int prop_reg2(void*fdt,uint64_t address,uint64_t size){
	uint32_t v[4]={be32((uint32_t)(address>>32)),be32((uint32_t)address),
		be32((uint32_t)(size>>32)),be32((uint32_t)size)};
	return fdt_property(fdt,"reg",v,sizeof(v));
}

static int prop_reg4(void*fdt,uint64_t address0,uint64_t size0,
	uint64_t address1,uint64_t size1){
	uint32_t v[8]={be32((uint32_t)(address0>>32)),be32((uint32_t)address0),
		be32((uint32_t)(size0>>32)),be32((uint32_t)size0),
		be32((uint32_t)(address1>>32)),be32((uint32_t)address1),
		be32((uint32_t)(size1>>32)),be32((uint32_t)size1)};
	return fdt_property(fdt,"reg",v,sizeof(v));
}

static int prop_string(void*fdt,const char*name,const char*value){
	return fdt_property_string(fdt,name,value);
}

static int begin(void*fdt,const char*name){
	return fdt_begin_node(fdt,name);
}

static int end(void*fdt){
	return fdt_end_node(fdt);
}

static int emit_cpu(void*fdt,unsigned id){
	char name[32];
	uint32_t reg[2];
	snprintf(name,sizeof(name),"cpu@%x",id);
	if(begin(fdt,name))return -1;
	reg[0]=be32(id>>8);
	reg[1]=be32(id&0xff);
	if(fdt_property(fdt,"reg",reg,sizeof(reg)))return -1;
	if(prop_string(fdt,"device_type","cpu")||
		prop_string(fdt,"compatible","arm,armv8")||
		prop_string(fdt,"enable-method","psci")||
		prop_u32(fdt,"phandle",0x100+id)||
		prop_string(fdt,"status","okay"))return -1;
	return end(fdt);
}

static int emit_serial(void*fdt,const vm_device*d,uint64_t mmio,uint32_t irq){
	static const char pl011_compat[]="arm,pl011\0arm,primecell\0";
	static const char clock_names[]="uartclk\0apb_pclk";
	char name[48];
	uint32_t irqs[3];
	snprintf(name,sizeof(name),"serial@%llx",(unsigned long long)mmio);
	if(begin(fdt,name))return -1;
	if(d->type==VM_DEVICE_PL011){
		if(fdt_property(fdt,"compatible",pl011_compat,sizeof(pl011_compat)))return -1;
	}else{
		if(prop_string(fdt,"compatible","ns16550a")||
			prop_u32(fdt,"clock-frequency",(uint32_t)d->clock_hz)||
			prop_u32(fdt,"reg-shift",d->reg_shift)||
			prop_u32(fdt,"reg-io-width",d->io_width)||
			prop_u32(fdt,"current-speed",(uint32_t)d->baud))return -1;
	}
	if(prop_reg2(fdt,mmio,0x1000))return -1;
	irqs[0]=be32(0);
	irqs[1]=be32(irq);
	irqs[2]=be32(4);
	if(fdt_property(fdt,"interrupts",irqs,sizeof(irqs)))return -1;
	if(d->type==VM_DEVICE_PL011){
		uint32_t clocks[2]={be32(FDT_PHANDLE_CLK),be32(FDT_PHANDLE_CLK)};
		if(fdt_property(fdt,"clocks",clocks,sizeof(clocks))||
			fdt_property(fdt,"clock-names",clock_names,sizeof(clock_names)))return -1;
	}
	if(prop_string(fdt,"status","okay"))return -1;
	return end(fdt);
}

static int emit_virtio(void*fdt,uint64_t mmio,uint32_t irq,bool coherent,
	bool restricted){
	char name[48];
	uint32_t irqs[3];
	snprintf(name,sizeof(name),"virtio_mmio@%llx",(unsigned long long)mmio);
	if(begin(fdt,name))return -1;
	if(prop_string(fdt,"compatible","virtio,mmio")||prop_reg2(fdt,mmio,0x1000))
		return -1;
	irqs[0]=be32(0);
	irqs[1]=be32(irq);
	irqs[2]=be32(4);
	if(fdt_property(fdt,"interrupts",irqs,sizeof(irqs)))return -1;
	if(coherent&&fdt_property(fdt,"dma-coherent",NULL,0))return -1;
	if(restricted&&prop_u32(fdt,"memory-region",FDT_PHANDLE_POOL))return -1;
	if(prop_string(fdt,"status","okay"))return -1;
	return end(fdt);
}

static int emit_reserved(void*fdt,const vm_layout*l){
	char name[48];
	if(begin(fdt,"reserved-memory"))return -1;
	if(prop_u32(fdt,"#address-cells",2)||prop_u32(fdt,"#size-cells",2)||
		fdt_property(fdt,"ranges",NULL,0))return -1;
	snprintf(name,sizeof(name),"dma-pool@%llx",(unsigned long long)l->shared_base);
	if(begin(fdt,name))return -1;
	if(prop_string(fdt,"compatible","restricted-dma-pool")||
		prop_reg2(fdt,l->shared_base,l->shared_size)||
		prop_u32(fdt,"phandle",FDT_PHANDLE_POOL))return -1;
	if(end(fdt))return -1;
	return end(fdt);
}

static int emit_gunyah(void*fdt,const vm_platform*p){
	char name[32],generate[40];
	if(begin(fdt,"gunyah-vm-config"))return -1;
	if(prop_string(fdt,"compatible","gunyah-vm-config")||
		prop_string(fdt,"image-name","auxiliary-vm")||
		prop_string(fdt,"os-type","linux"))return -1;
	if(begin(fdt,"memory"))return -1;
	if(prop_u32(fdt,"#address-cells",2)||prop_u32(fdt,"#size-cells",2)||
		prop_cells(fdt,"base-address",p->gunyah_ipa_base)||
		prop_cells(fdt,"size-max",p->gunyah_memory_size))return -1;
	if(end(fdt))return -1;
	if(begin(fdt,"interrupts"))return -1;
	if(prop_u32(fdt,"config",1)||end(fdt))return -1;
	if(begin(fdt,"vcpus"))return -1;
	if(prop_string(fdt,"affinity","proxy")||end(fdt))return -1;
	if(begin(fdt,"vdevices"))return -1;
	if(prop_string(fdt,"generate","/hypervisor"))return -1;
	snprintf(name,sizeof(name),"bell-%llu",
		(unsigned long long)p->gunyah_doorbell_label);
	snprintf(generate,sizeof(generate),"/hypervisor/%s",name);
	if(begin(fdt,name))return -1;
	{
		uint32_t irqs[3]={0,be32(1),be32(1)};
		if(prop_string(fdt,"vdevice-type","doorbell")||
			prop_string(fdt,"generate",generate)||
			prop_u32(fdt,"label",(uint32_t)p->gunyah_doorbell_label)||
			fdt_property(fdt,"peer-default",NULL,0)||
			fdt_property(fdt,"source-can-clear",NULL,0)||
			fdt_property(fdt,"interrupts",irqs,sizeof(irqs)))return -1;
	}
	return end(fdt)||end(fdt)||end(fdt)?-1:0;
}

static uint32_t get_be32(const void*p){
	const uint8_t*b=p;
	return ((uint32_t)b[0]<<24)|((uint32_t)b[1]<<16)|((uint32_t)b[2]<<8)|b[3];
}

static bool node_enabled(const void*fdt,int node){
	const char*status=fdt_getprop(fdt,node,"status",NULL);
	return !status||!strcmp(status,"okay")||!strcmp(status,"ok");
}

static bool compatible_has(const void*fdt,int node,const char*name){
	const char*value=fdt_getprop(fdt,node,"compatible",NULL);
	if(!value)return false;
	for(;;){
		if(!strcmp(value,name))return true;
		value+=strlen(value)+1;
		if(!*value)return false;
	}
}

static int prop_cell(const void*fdt,int node,const char*name,uint32_t*want){
	const uint32_t*value=fdt_getprop(fdt,node,name,NULL);
	if(!value||get_be32(value)!=*want)return -1;
	return 0;
}

int vm_dtb_validate(const vm_config*cfg,const vm_platform*p,const vm_layout*l,
	const void*tree,size_t size,char*err,size_t errsize){
	int root,cpus,node,memory=-1,intc=-1,timer=-1,psci=-1;
	unsigned cpu_count=0;
	uint32_t want;
	if(size<sizeof(struct fdt_header)||fdt_check_header(tree)||
		(size_t)fdt_totalsize(tree)>size||fdt_check_full(tree,size)){
		vm_error(err,errsize,"external DTB is not a complete valid blob");
		return -1;
	}
	root=fdt_path_offset(tree,"/");
	want=2;
	if(root<0||prop_cell(tree,root,"#address-cells",&want))goto bad;
	want=2;
	if(prop_cell(tree,root,"#size-cells",&want))goto bad;
	cpus=fdt_path_offset(tree,"/cpus");
	if(cpus<0)goto bad;
	for(node=fdt_first_subnode(tree,cpus);node>=0;node=fdt_next_subnode(tree,node)){
		const char*device_type=fdt_getprop(tree,node,"device_type",NULL);
		if(!device_type||strcmp(device_type,"cpu")||!node_enabled(tree,node))continue;
		if(fdt_getprop(tree,node,"reg",NULL))cpu_count++;
	}
	if(cpu_count!=cfg->cpus){
		vm_error(err,errsize,"external DTB CPU count does not match the configuration");
		return -1;
	}
	for(node=fdt_next_node(tree,0,NULL);node>=0;node=fdt_next_node(tree,node,NULL)){
		if(!node_enabled(tree,node))continue;
		if(compatible_has(tree,node,"arm,gic-v3")||
			compatible_has(tree,node,"arm,cortex-a15-gic")){
			if(intc>=0)goto bad;
			intc=node;
		}else if(compatible_has(tree,node,"arm,armv8-timer")){
			if(timer>=0)goto bad;
			timer=node;
		}else if(compatible_has(tree,node,"arm,psci-1.0")||
			compatible_has(tree,node,"arm,psci-0.2")){
			if(psci>=0)goto bad;
			psci=node;
		}else if(compatible_has(tree,node,"arm,smmu-v3")||
			compatible_has(tree,node,"arm,mmu-500"))goto bad;
		if(fdt_getprop(tree,node,"iommus",NULL))goto bad;
	}
	if(intc<0||timer<0||psci<0)goto bad;
	if(p->gic_version==3){
		if(!compatible_has(tree,intc,"arm,gic-v3"))goto bad;
		{
			uint64_t regs[8]={p->dist_base>>32,p->dist_base,
				p->dist_size>>32,p->dist_size,p->redist_base>>32,
				p->redist_base,p->redist_size>>32,p->redist_size};
			const uint32_t*reg=fdt_getprop(tree,intc,"reg",NULL);
			if(!reg||get_be32(&reg[0])!=regs[0]||get_be32(&reg[1])!=regs[1]||
				get_be32(&reg[2])!=regs[2]||get_be32(&reg[3])!=regs[3]||
				get_be32(&reg[4])!=regs[4]||get_be32(&reg[5])!=regs[5]||
				get_be32(&reg[6])!=regs[6]||get_be32(&reg[7])!=regs[7])goto bad;
		}
	}else if(p->gic_version==2){
		uint64_t regs[8]={p->dist_base>>32,p->dist_base,
			p->dist_size>>32,p->dist_size,p->cpuif_base>>32,p->cpuif_base,
			p->cpuif_size>>32,p->cpuif_size};
		const uint32_t*reg=fdt_getprop(tree,intc,"reg",NULL);
		if(!compatible_has(tree,intc,"arm,cortex-a15-gic")||!reg||
			get_be32(&reg[0])!=regs[0]||get_be32(&reg[1])!=regs[1]||
			get_be32(&reg[2])!=regs[2]||get_be32(&reg[3])!=regs[3]||
			get_be32(&reg[4])!=regs[4]||get_be32(&reg[5])!=regs[5]||
			get_be32(&reg[6])!=regs[6]||get_be32(&reg[7])!=regs[7])goto bad;
	}else goto bad;
	want=3;
	if(prop_cell(tree,intc,"#interrupt-cells",&want)||
		!fdt_getprop(tree,intc,"interrupt-controller",NULL))goto bad;
	{
		const char*method=fdt_getprop(tree,psci,"method",NULL);
		if(!method||strcmp(method,p->psci_conduit))goto bad;
	}
	{
		const uint32_t*irqs=fdt_getprop(tree,timer,"interrupts",NULL);
		if(!irqs)goto bad;
		for(unsigned i=0;i<4;i++){
			if(p->timer_ppis[i]<0)goto bad;
			if(get_be32(&irqs[i*3])!=(i==0)||
				get_be32(&irqs[i*3+1])!=(uint32_t)(p->timer_ppis[i]-16)||
				get_be32(&irqs[i*3+2])!=(uint32_t)p->timer_flags[i])goto bad;
		}
	}
	for(node=fdt_next_node(tree,0,NULL);node>=0;node=fdt_next_node(tree,node,NULL)){
		const char*device_type=fdt_getprop(tree,node,"device_type",NULL);
		const void*reg;
		if(!node_enabled(tree,node)||!device_type||strcmp(device_type,"memory"))continue;
		reg=fdt_getprop(tree,node,"reg",NULL);
		if(reg&&get_be32((const uint32_t*)reg+0)==(uint32_t)(l->ram_base>>32)&&
			get_be32((const uint32_t*)reg+1)==(uint32_t)l->ram_base&&
			get_be32((const uint32_t*)reg+2)==(uint32_t)(l->ram_size>>32)&&
			get_be32((const uint32_t*)reg+3)==(uint32_t)l->ram_size)memory=node;
	}
	if(memory<0)goto bad;
	return 0;
bad:
	vm_error(err,errsize,"external DTB contradicts the configured virtual platform");
	return -1;
}

int vm_dtb_generate(const vm_config*cfg,const vm_platform*p,const vm_layout*l,
	void*buffer,size_t capacity,size_t*size,char*err,size_t errsize){
	void*fdt=buffer;
	uint64_t uart_clock=24000000;
	uint64_t console_baud=115200;
	unsigned serial_index=0;
	bool restricted=l->shared_size>0;
	int r=-1;
	if(capacity<l->dtb_size){
		vm_error(err,errsize,"DTB buffer is smaller than the layout reservation");
		return -1;
	}
	for(unsigned i=0;i<cfg->n_devices;i++)
		if(uart_kind(cfg->devices[i].type)){
			uart_clock=cfg->devices[i].clock_hz;
			console_baud=cfg->devices[i].baud;
			break;
		}
	if((r=fdt_create(fdt,capacity)))goto bad;
	if((r=fdt_finish_reservemap(fdt)))goto bad;
	if((r=begin(fdt,"")))goto bad;
	if(prop_string(fdt,"compatible","auxiliary,virtual-machine")||
		prop_string(fdt,"model","Auxiliary Virtual Machine")||
		prop_u32(fdt,"#address-cells",2)||prop_u32(fdt,"#size-cells",2)||
		prop_u32(fdt,"interrupt-parent",FDT_PHANDLE_GIC))goto bad;
	if((r=begin(fdt,"cpus")))goto bad;
	if(prop_u32(fdt,"#address-cells",2)||prop_u32(fdt,"#size-cells",0))goto bad;
	for(unsigned i=0;i<cfg->cpus;i++)
		if((r=emit_cpu(fdt,i)))goto bad;
	if((r=end(fdt)))goto bad;
	{
		char name[48];
		snprintf(name,sizeof(name),"memory@%llx",(unsigned long long)l->ram_base);
		if((r=begin(fdt,name)))goto bad;
		if(prop_string(fdt,"device_type","memory")||
			prop_reg2(fdt,l->ram_base,l->ram_size))goto bad;
		if((r=end(fdt)))goto bad;
	}
	if((r=begin(fdt,"intc")))goto bad;
	if(p->gic_version==3){
		if(prop_string(fdt,"compatible","arm,gic-v3")||
			fdt_property(fdt,"interrupt-controller",NULL,0)||
			prop_u32(fdt,"#interrupt-cells",3)||
			prop_u32(fdt,"phandle",FDT_PHANDLE_GIC)||
			prop_reg4(fdt,p->dist_base,p->dist_size,p->redist_base,p->redist_size)||
			prop_u32(fdt,"redistributor-stride",(uint32_t)p->redist_stride)||
			prop_u32(fdt,"#redistributor-regions",1))goto bad;
	}else if(p->gic_version==2){
		if(prop_string(fdt,"compatible","arm,cortex-a15-gic")||
			fdt_property(fdt,"interrupt-controller",NULL,0)||
			prop_u32(fdt,"#interrupt-cells",3)||
			prop_u32(fdt,"phandle",FDT_PHANDLE_GIC)||
			prop_reg4(fdt,p->dist_base,p->dist_size,p->cpuif_base,p->cpuif_size))
			goto bad;
	}else{
		vm_error(err,errsize,"unsupported irqchip version %u",p->gic_version);
		return -1;
	}
	if((r=end(fdt)))goto bad;
	if((r=begin(fdt,"timer")))goto bad;
	if(prop_string(fdt,"compatible","arm,armv8-timer"))goto bad;
	{
		uint32_t irqs[12];
		unsigned n=0;
		for(unsigned i=0;i<4;i++){
			if(p->timer_ppis[i]<0){
				vm_error(err,errsize,"the platform has no complete timer profile");
				return -1;
			}
			irqs[n*3+0]=be32(i==0?1:0);
			irqs[n*3+1]=be32((uint32_t)(p->timer_ppis[i]-16));
			irqs[n*3+2]=be32((uint32_t)p->timer_flags[i]);
			n++;
		}
		if(fdt_property(fdt,"interrupts",irqs,n*3*4))goto bad;
	}
	if((r=end(fdt)))goto bad;
	if((r=begin(fdt,"psci")))goto bad;
	if(prop_string(fdt,"compatible","arm,psci-1.0")||
		prop_string(fdt,"method",p->psci_conduit))goto bad;
	if((r=end(fdt)))goto bad;
	if((r=begin(fdt,"clk-uart")))goto bad;
	if(prop_string(fdt,"compatible","fixed-clock")||
		prop_u32(fdt,"#clock-cells",0)||prop_u32(fdt,"phandle",FDT_PHANDLE_CLK)||
		prop_u32(fdt,"clock-frequency",(uint32_t)uart_clock))goto bad;
	if((r=end(fdt)))goto bad;
	if((r=begin(fdt,"soc")))goto bad;
	if(prop_string(fdt,"compatible","simple-bus")||
		prop_u32(fdt,"#address-cells",2)||prop_u32(fdt,"#size-cells",2)||
		fdt_property(fdt,"ranges",NULL,0))goto bad;
	for(unsigned i=0;i<cfg->n_devices;i++){
		const vm_device*d=&cfg->devices[i];
		uint64_t mmio=l->device_mmio[i];
		uint32_t irq=(uint32_t)(l->device_irq[i]-32);
		if(uart_kind(d->type)){
			if((r=emit_serial(fdt,d,mmio,irq)))goto bad;
			serial_index++;
		}else if(virtio_kind(d->type)){
			if((r=emit_virtio(fdt,mmio,irq,p->dma_coherent,restricted)))goto bad;
		}
	}
	if((r=end(fdt)))goto bad;
	if(restricted&&(r=emit_reserved(fdt,l)))goto bad;
	if((r=begin(fdt,"aliases")))goto bad;
	{
		unsigned serial=0;
		for(unsigned i=0;i<cfg->n_devices;i++){
			const vm_device*d=&cfg->devices[i];
			char key[16],path[64];
			if(!uart_kind(d->type))continue;
			snprintf(key,sizeof(key),"serial%u",serial++);
			snprintf(path,sizeof(path),"/soc/serial@%llx",
				(unsigned long long)l->device_mmio[i]);
			if(prop_string(fdt,key,path))goto bad;
		}
	}
	if((r=end(fdt)))goto bad;
	if((r=begin(fdt,"chosen")))goto bad;
	if(*cfg->cmdline&&prop_string(fdt,"bootargs",cfg->cmdline))goto bad;
	if(serial_index){
		char path[32];
		snprintf(path,sizeof(path),"serial0:%llun8",(unsigned long long)console_baud);
		if(prop_string(fdt,"stdout-path",path))goto bad;
	}
	if(l->initrd_size){
		uint32_t start[2]={be32((uint32_t)(l->initrd_address>>32)),
			be32((uint32_t)l->initrd_address)};
		uint32_t finish[2]={be32((uint32_t)((l->initrd_address+l->initrd_size)>>32)),
			be32((uint32_t)(l->initrd_address+l->initrd_size))};
		if(fdt_property(fdt,"linux,initrd-start",start,sizeof(start))||
			fdt_property(fdt,"linux,initrd-end",finish,sizeof(finish)))goto bad;
	}
	if((r=end(fdt)))goto bad;
	if(p->gunyah_config&&(r=emit_gunyah(fdt,p)))goto bad;
	if((r=end(fdt)))goto bad;
	if((r=fdt_finish(fdt)))goto bad;
	*size=(size_t)fdt_totalsize(fdt);
	if(p->dtb_capacity&&*size>p->dtb_capacity){r=-FDT_ERR_NOSPACE;goto bad;}
	return 0;
bad:
	vm_error(err,errsize,"cannot build the guest DTB: %d",r);
	return -1;
}
