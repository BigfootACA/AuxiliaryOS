/* SPDX-License-Identifier: LGPL-3.0-or-later */
#define TAG "uefi-pci"
#include"uefi_loader.h"
#include<efi/protocols/pci_io.h>
#include<efi/protocols/pci_root_bridge_io.h>
#include<kernel/firmware/acpi.h>
#include<kernel/pci/handoff.h>
#include<libfdt.h>

#define PCI_COMMAND 0x04
#define PCI_COMMAND_MASTER 0x04
#define PCI_CLASS_DEVICE 0x0a
#define PCI_CLASS_DISPLAY_BASE 0x0300
#define PCI_HEADER_TYPE 0x0e
#define PCI_SECONDARY_BUS 0x19
#define PCI_ECAM_BUS_SIZE (1U<<20)

static struct pci_window{
	uintptr_t base;
	uint32_t segment,first,last;
}windows[32];
static unsigned window_count;
static unsigned stopped_count,stopped_active;
static unsigned failures;
static efi_boot_services*pci_bs;
#if defined(__x86_64__) || defined(__riscv)
static uint64_t delay_ticks_per_us;
#endif
static efi_status quiesce(efi_system_table*st);
static const efi_guid root_guid={0x2f707ebb,0x4a1a,0x11d4,{0x9a,0x38,0,0x90,0x27,0x3f,0xc1,0x4d}};

static bool covered(uint32_t segment,uint64_t first,uint64_t last){
	if(first>last||last>255)return false;
	for(unsigned bus=first;bus<=last;bus++){
		unsigned i;
		for(i=0;i<window_count;i++)
			if(windows[i].segment==segment&&bus>=windows[i].first&&bus<=windows[i].last)break;
		if(i==window_count)return false;
	}
	return true;
}

static bool root_covered(efi_pci_root_bridge_io_protocol*root){
	uint8_t*resources=NULL;
	if(!root||!root->configuration||efi_error(root->configuration(root,(void**)&resources))||!resources)return false;
	bool buses=false;
	/* Configuration returns QWORD address descriptors followed by an end tag. */
	for(unsigned i=0;i<256;i++){
		if(resources[0]==0x79)return buses;
		if(resources[0]!=0x8a||resources[1]!=43||resources[2])return false;
		if(resources[3]==2){
			uint64_t first,last,length,translation;
			memcpy(&first,resources+14,8);memcpy(&last,resources+22,8);
			memcpy(&translation,resources+30,8);memcpy(&length,resources+38,8);
			if(translation||!covered(root->segment,first,last)||length!=last-first+1)return false;
			buses=true;
		}
		resources+=46;
	}
	return false;
}

static efi_status check_roots(efi_system_table*st){
	efi_boot_services*bs=st->boot_services;
	efi_handle*roots=NULL;
	uintn_t count=0;
	efi_status status=bs->locate_handle_buffer(search_by_protocol,&root_guid,NULL,&count,&roots);
	if(status==efi_not_found)return window_count?efi_unsupported:EFI_SUCCESS;
	if(efi_error(status))return status;
	if(!roots||!count)return efi_device_error;
	for(uintn_t i=0;i<count;i++){
		efi_pci_root_bridge_io_protocol*root=NULL;
		status=bs->handle_proto(roots[i],&root_guid,(void**)&root);
		if(efi_error(status)||!root_covered(root)){status=efi_unsupported;break;}
	}
	bs->free_pool(roots);
	return status;
}

static bool add_window(uint64_t base,uint32_t segment,uint32_t first,uint32_t last){
	if(!base||base>UINTPTR_MAX||base%PCI_ECAM_BUS_SIZE||last>255||first>last||
		(last-first+1ULL)*PCI_ECAM_BUS_SIZE>UINTPTR_MAX-base||window_count>=ARRAYLEN(windows))return false;
	for(unsigned i=0;i<window_count;i++){
		const struct pci_window*w=&windows[i];
		if(w->segment==segment&&w->first<=last&&first<=w->last)
			return w->base==base&&w->first==first&&w->last==last;
	}
	windows[window_count++]=(struct pci_window){base,segment,first,last};
	return true;
}

static bool checksum(const void*data,size_t size){
	const uint8_t*bytes=data;
	uint8_t sum=0;
	while(size--)sum+=*bytes++;
	return !sum;
}

static bool acpi_windows(efi_system_table*st){
	static const efi_guid guid={0x8868e871,0xe4f1,0x11d3,{0xbc,0x22,0,0x80,0xc7,0x3c,0x88,0x81}};
	const acpi_rsdp*rsdp=uefi_get_cfg_table(st,&guid);
	if(!rsdp||rsdp->revision<2||!rsdp->xsdt)return true;
	const acpi_header*xsdt=(void*)(uintptr_t)rsdp->xsdt;
	if(memcmp(xsdt->signature,"XSDT",4)||xsdt->length<sizeof(*xsdt)||xsdt->length>65536||
		!checksum(xsdt,xsdt->length))return false;
	for(size_t offset=sizeof(*xsdt);offset+8<=xsdt->length;offset+=8){
		uint64_t address;
		memcpy(&address,(const uint8_t*)xsdt+offset,8);
		const acpi_header*table=(void*)(uintptr_t)address;
		if(!table||memcmp(table->signature,"MCFG",4))continue;
		if(table->length<44||table->length>65536||(table->length-44)%16||
			!checksum(table,table->length))return false;
		for(size_t i=44;i<table->length;i+=16){
			const uint8_t*entry=(const uint8_t*)table+i;
			uint64_t base;
			uint16_t segment;
			memcpy(&base,entry,8);
			memcpy(&segment,entry+8,2);
			if(base>UINT64_MAX-(uint64_t)entry[10]*PCI_ECAM_BUS_SIZE||
				!add_window(base+(uint64_t)entry[10]*PCI_ECAM_BUS_SIZE,segment,entry[10],entry[11]))return false;
		}
	}
	return true;
}

static bool dt_windows(void){
	fdt tree=fdt_phy_address;
	if(!tree)return true;
	for(int node=-1;(node=fdt_node_offset_by_compatible(tree,node,"pci-host-ecam-generic"))>=0;){
		uint32_t first=0,last=255,segment=0;
		uint64_t base,size;
		const char*status=fdt_getprop(tree,node,"status",NULL);
		if(status&&strcmp(status,"okay")&&strcmp(status,"ok"))continue;
		(void)fdt_getprop_u32(tree,node,"linux,pci-domain",0,&segment);
		(void)fdt_getprop_u32(tree,node,"bus-range",0,&first);
		if(!fdt_get_reg(tree,node,0,&base,&size)||size<PCI_ECAM_BUS_SIZE||first>255)return false;
		if(fdt_getprop_u32(tree,node,"bus-range",1,&last)<0)
			last=first+MIN(255U-first,size/PCI_ECAM_BUS_SIZE-1);
		if(first>last||(last-first+1ULL)*PCI_ECAM_BUS_SIZE>size||!add_window(base,segment,first,last))return false;
	}
	return true;
}

static uintptr_t config(const struct pci_window*w,unsigned bus,unsigned dev,unsigned fun){
	return w->base+((bus-w->first)<<20)+(dev<<15)+(fun<<12);
}

static uint16_t read16(uintptr_t address){return *(volatile uint16_t*)address;}
static uint8_t read8(uintptr_t address){return *(volatile uint8_t*)address;}

static efi_status check_handles(efi_system_table*st){
	efi_boot_services*bs=st->boot_services;
	efi_handle*handles=NULL;
	uintn_t count=0;
	efi_status status=bs->locate_handle_buffer(search_by_protocol,&gEfiPciIoProtocolGuid,NULL,&count,&handles);
	if(status==efi_not_found)return EFI_SUCCESS;
	if(efi_error(status))return status;
	if(!handles)return efi_device_error;
	for(uintn_t i=0;i<count;i++){
		efi_pci_io_protocol*proto=NULL;
		uintn_t seg,bus,dev,fun;
		status=bs->handle_proto(handles[i],&gEfiPciIoProtocolGuid,(void**)&proto);
		if(efi_error(status)||!proto){status=efi_device_error;break;}
		status=proto->get_location(proto,&seg,&bus,&dev,&fun);
		if(efi_error(status))break;
		unsigned j;
		for(j=0;j<window_count;j++){
			const struct pci_window*w=&windows[j];
			if(seg!=w->segment||bus<w->first||bus>w->last||dev>=32||fun>=8)continue;
			uint16_t vendor=0;
			status=proto->pci.read(proto,efi_pci_io_width_uint16,0,1,&vendor);
			if(efi_error(status)||vendor!=read16(config(w,bus,dev,fun)))status=efi_device_error;
			break;
		}
		if(j==window_count){status=efi_unsupported;break;}
		if(efi_error(status))break;
	}
	bs->free_pool(handles);
	return status;
}

efi_status uefi_loader_prepare_pci(efi_system_table*st){
	window_count=0;failures=0;
	if(!acpi_windows(st)||!dt_windows())failures|=PCI_HANDOFF_COVERAGE;
	int chosen=fdt_path_offset(fdt_phy_address,"/chosen");
	/* The tree made for firmware without one has only a root. */
	if(chosen==-FDT_ERR_NOTFOUND)chosen=fdt_add_subnode(fdt_phy_address,0,"chosen");
	if(chosen<0||fdt_setprop_u32(fdt_phy_address,chosen,"auxiliaryos,pci-dma-stopped",0)||
		fdt_setprop_u32(fdt_phy_address,chosen,"auxiliaryos,pci-dma-functions",0)||
		fdt_setprop_u32(fdt_phy_address,chosen,"auxiliaryos,pci-dma-disabled",0)||
		fdt_setprop_u32(fdt_phy_address,chosen,"auxiliaryos,pci-dma-failures",0))return efi_out_of_resources;
	efi_status status=check_roots(st);
	if(efi_error(status))failures|=PCI_HANDOFF_COVERAGE;
	status=check_handles(st);
	if(efi_error(status))failures|=PCI_HANDOFF_COVERAGE;
	if(efi_error(quiesce(st)))failures|=PCI_HANDOFF_DRIVER;
	return EFI_SUCCESS;
}

static uint32_t config_read(void*context,unsigned bus,unsigned devfn,unsigned reg,unsigned size){
	uintptr_t address=config(context,bus,devfn>>3,devfn&7)+reg;
	return size==1?read8(address):size==2?read16(address):*(volatile uint32_t*)address;
}

static void config_write(void*context,unsigned bus,unsigned devfn,unsigned reg,uint16_t value){
	uintptr_t address=config(context,bus,devfn>>3,devfn&7)+reg;
	*(volatile uint16_t*)address=value;
}

#if defined(__x86_64__) || defined(__riscv)
static uint64_t delay_counter(void)
{
#if defined(__x86_64__)
	uint32_t lo, hi;
	uint64_t value;

	__asm__ volatile("rdtsc":"=a"(lo), "=d"(hi));
	value = ((uint64_t)hi << 32) | lo;
	return value;
#elif defined(__riscv)
	uint64_t value;

	__asm__ volatile("rdtime %0":"=r"(value));
	return value;
#else
	return 0;
#endif
}
#endif

static bool config_delay(void*context,unsigned microseconds){
	(void)context;
	if(pci_bs){pci_bs->stall(microseconds);return true;}
#if defined(__aarch64__)
	uint64_t frequency,start,now;
	__asm__ volatile("mrs %0,cntfrq_el0":"=r"(frequency));
	__asm__ volatile("mrs %0,cntvct_el0":"=r"(start));
	if(!frequency)return false;
	uint64_t ticks=(frequency/1000000)*microseconds+(frequency%1000000)*microseconds/1000000;
	do{
		__asm__ volatile("yield; mrs %0,cntvct_el0":"=r"(now));
	}while(now-start<ticks);
	return true;
#elif defined(__x86_64__) || defined(__riscv)
	uint64_t start, now, ticks;

	if (!delay_ticks_per_us ||
		microseconds > UINT64_MAX / delay_ticks_per_us)
		return false;
	start = delay_counter();
	ticks = delay_ticks_per_us * microseconds;
	do {
#if defined(__x86_64__)
		__asm__ volatile("pause");
#else
		__asm__ volatile("nop");
#endif
		now = delay_counter();
	} while (now - start < ticks);
	return true;
#else
	/* No initialized clocksource or firmware calls after EBS. */
	(void)microseconds;
	return false;
#endif
}

static void calibrate_delay(efi_boot_services *bs)
{
#if defined(__x86_64__) || defined(__riscv)
	uint64_t start = delay_counter();
	uint64_t end;

	bs->stall(1000);
	end = delay_counter();
	if (end > start)
		delay_ticks_per_us = (end - start + 999) / 1000;
#else
	(void) bs;
#endif
}

static void stop_functions(bool fence){
	for(unsigned i=0;i<window_count;i++){
		pci_handoff handoff={.context=&windows[i],.first=windows[i].first,.last=windows[i].last,
			.read=config_read,.write=config_write,.delay=config_delay};
		for(unsigned bus=handoff.first;bus<=handoff.last;bus++){
			if(fence)pci_handoff_fence_bus(&handoff,bus);
			else (void)pci_handoff_stop_bus(&handoff,bus);
		}
		failures|=handoff.failures;
		if(!fence){stopped_count+=handoff.count;stopped_active+=handoff.active;}
	}
}

static void count_functions(void)
{
	stopped_count = 0;
	for (unsigned int i = 0; i < window_count; i++) {
		const struct pci_window *w = &windows[i];

		for (unsigned int bus = w->first; bus <= w->last; bus++)
			for (unsigned int devfn = 0; devfn < 256; devfn++)
				if (config_read((void *)w, bus, devfn, 0, 2) != UINT16_MAX)
					stopped_count++;
	}
}

static efi_status disconnect_children(efi_boot_services *bs,
					     efi_handle controller)
{
	efi_open_proto_info *info = NULL;
	uintn_t count = 0;
	efi_status status;

	if (!bs->open_proto_info)
		return efi_unsupported;
	status = bs->open_proto_info(controller, &gEfiPciIoProtocolGuid,
					     &info, &count);
	if (status == efi_not_found)
		return EFI_SUCCESS;
	if (efi_error(status))
		return status;
	if (!info && count)
		return efi_device_error;
	for (uintn_t i = 0; i < count; i++) {
		if (!(info[i].attrs & EFI_OPEN_PROTOCOL_BY_CHILD_CONTROLLER))
			continue;
		status = bs->disconnect_controller(controller, NULL,
						   info[i].controller);
		if (efi_error(status) && status != efi_not_found)
			break;
	}
	if (info)
		bs->free_pool(info);
	return status;
}

static void disconnect_functions(efi_boot_services*bs,efi_handle*handles,uintn_t count){
	for(uintn_t i=0;i<count;i++){
		efi_pci_io_protocol*proto=NULL;
		uintn_t segment,bus,device,function;
		uint16_t class;
		efi_status status=bs->handle_proto(handles[i],&gEfiPciIoProtocolGuid,(void**)&proto);
		if (efi_error(status) || !proto) {
			if (status != efi_not_found)
				failures |= PCI_HANDOFF_DRIVER;
			continue;
		}
		status=proto->get_location(proto,&segment,&bus,&device,&function);
		if (efi_error(status)) {
			if (status != efi_not_found)
				failures |= PCI_HANDOFF_DRIVER;
			continue;
		}
		status=proto->pci.read(proto,efi_pci_io_width_uint16,PCI_CLASS_DEVICE,1,&class);
		if (efi_error(status)) {
			if (status != efi_not_found)
				failures |= PCI_HANDOFF_DRIVER;
			continue;
		}
		if ((class & 0xff00) == PCI_CLASS_DISPLAY_BASE)
			continue;
		status=bs->disconnect_controller(handles[i],NULL,NULL);
		if (efi_error(status) && status != efi_not_found) {
			efi_status child = disconnect_children(bs, handles[i]);
			efi_status controller = bs->disconnect_controller(handles[i],
								 NULL, NULL);

			if (efi_error(controller) && controller != efi_not_found)
				status = controller;
			else if (efi_error(child) && child != efi_not_found)
				status = child;
			else
				status = controller;
		}
		if (efi_error(status) && status != efi_not_found)
			failures |= PCI_HANDOFF_DRIVER;
	}
}

static efi_status quiesce(efi_system_table*st){
	efi_boot_services*bs=st->boot_services;
	efi_handle*handles=NULL;
	uintn_t count=0;
	efi_status status=bs->locate_handle_buffer(search_by_protocol,&gEfiPciIoProtocolGuid,NULL,&count,&handles);
	if(efi_error(status)&&status!=efi_not_found)failures|=PCI_HANDOFF_DRIVER;
	if(status==EFI_SUCCESS&&!handles)failures|=PCI_HANDOFF_DRIVER;
	if(status==EFI_SUCCESS&&handles){
		/* Let firmware drivers quiesce through the UEFI driver model. */
		disconnect_functions(bs,handles,count);
		bs->free_pool(handles);
	}
	/* Count without changing BME; firmware still owns these devices until EBS. */
	count_functions();
	pci_bs = bs;
	if (window_count)
		calibrate_delay(bs);
	handles=NULL;count=0;
	status=bs->locate_handle_buffer(search_by_protocol,&root_guid,NULL,&count,&handles);
	if(status==efi_not_found)return window_count?efi_unsupported:EFI_SUCCESS;
	if(efi_error(status))return status;
	if(!handles||!count)return efi_device_error;
	for(uintn_t i=0;i<count;i++){
		efi_pci_root_bridge_io_protocol*root=NULL;
		status=bs->handle_proto(handles[i],&root_guid,(void**)&root);
		if(efi_error(status)||!root||!root->flush){status=efi_unsupported;break;}
		/* Only the host-bridge queue is covered by this pre-EBS operation. */
		status=root->flush(root);
		if(efi_error(status))break;
	}
	bs->free_pool(handles);
	return status;
}

bool uefi_loader_stop_pci(void){
	unsigned int expected = stopped_count;
	pci_bs=NULL;
	stopped_count=stopped_active=0;
	/* Stop every reachable function only after ExitBootServices returns. */
	stop_functions(false);
	if (stopped_count != expected)
		failures |= PCI_HANDOFF_CONFIG;
	stop_functions(true);
#if defined(__aarch64__)||defined(__arm__)
	__asm__ volatile("dsb sy":::"memory");
#elif defined(__riscv)
	__asm__ volatile("fence iorw,iorw":::"memory");
#else
	__atomic_thread_fence(__ATOMIC_SEQ_CST);
#endif
	int chosen=fdt_path_offset(fdt_phy_address,"/chosen");
	return chosen>=0&&!fdt_setprop_inplace_u32(fdt_phy_address,chosen,"auxiliaryos,pci-dma-functions",stopped_count)&&
		!fdt_setprop_inplace_u32(fdt_phy_address, chosen,
			"auxiliaryos,pci-dma-disabled", stopped_active) &&
		!fdt_setprop_inplace_u32(fdt_phy_address,chosen,"auxiliaryos,pci-dma-failures",failures)&&
		!fdt_setprop_inplace_u32(fdt_phy_address,chosen,"auxiliaryos,pci-dma-stopped",!failures);
}
