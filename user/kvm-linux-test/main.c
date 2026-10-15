/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* A firmware-independent Linux VMM using only the public Linux KVM ABI. */
#include<linux/kvm.h>
#include<sys/ioctl.h>
#include<sys/mman.h>
#include<sys/stat.h>
#include<fcntl.h>
#include<unistd.h>
#include<getopt.h>
#include<errno.h>
#include<stdio.h>
#include<stdlib.h>
#include<stdint.h>
#include<string.h>

#define GUEST_RAM UINT64_C(0x40000000)
#define GUEST_SIZE (64U*1024*1024)
#define GUEST_INITRD (40U*1024*1024)
#define GUEST_DTB (48U*1024*1024)
#define GUEST_UART UINT64_C(0x09000000)
#define GUEST_DIST UINT64_C(0x08000000)
#define GUEST_GICC UINT64_C(0x08010000)
#define CORE(_field) (KVM_REG_ARM64|KVM_REG_SIZE_U64|KVM_REG_ARM_CORE|KVM_REG_ARM_CORE_REG(_field))

typedef enum uart_register{
	UART_DATA=0x000,
	UART_FLAGS=0x018,
	UART_PID0=0xfe0,
	UART_PID1=0xfe4,
	UART_PID2=0xfe8,
	UART_PID3=0xfec,
	UART_CID0=0xff0,
	UART_CID1=0xff4,
	UART_CID2=0xff8,
	UART_CID3=0xffc,
}uart_register;

static uint64_t little64(const uint8_t*data){
	uint64_t value=0;
	for(unsigned index=0;index<8;index++)value|=(uint64_t)data[index]<<(8*index);
	return value;
}

static int load(const char*path,uint8_t*destination,size_t limit,size_t*length){
	int fd=open(path,O_RDONLY|O_CLOEXEC);
	if(fd<0)return -1;
	struct stat info;
	int result=-1;
	if(fstat(fd,&info)||info.st_size<=0||(uint64_t)info.st_size>limit){
		errno=EFBIG;
		goto done;
	}
	*length=(size_t)info.st_size;
	for(size_t offset=0;offset<*length;){
		ssize_t size=read(fd,destination+offset,*length-offset);
		if(size<0&&errno==EINTR)continue;
		if(size<=0){
			if(!size)errno=EIO;
			goto done;
		}
		offset+=size;
	}
	result=0;
done:
	close(fd);
	return result;
}

static int set(int cpu,uint64_t id,uint64_t value){
	struct kvm_one_reg reg={.id=id,.addr=(uintptr_t)&value};
	return ioctl(cpu,KVM_SET_ONE_REG,&reg);
}

static uint64_t get(int cpu,uint64_t id){
	uint64_t value=0;
	struct kvm_one_reg reg={.id=id,.addr=(uintptr_t)&value};
	ioctl(cpu,KVM_GET_ONE_REG,&reg);
	return value;
}

static int attribute(int fd,unsigned group,uint64_t index,void*value){
	struct kvm_device_attr attr={.group=group,.attr=index,.addr=(uintptr_t)value};
	return ioctl(fd,KVM_SET_DEVICE_ATTR,&attr);
}

static int uart(struct kvm_run*run,uint32_t*registers){
	uint64_t address=run->mmio.phys_addr;
	unsigned size=run->mmio.len;
	if(address<GUEST_UART||address>=GUEST_UART+4096||size>4||!size||((address-GUEST_UART)&3))return -1;
	unsigned offset=address-GUEST_UART;
	uint32_t value=0;
	memcpy(&value,run->mmio.data,size);
	if(run->mmio.is_write){
		registers[offset/4]=value;
		if(offset==UART_DATA){
			putchar(value&255);
			if((value&255)=='\n')fflush(stdout);
		}
		return 0;
	}
	value=registers[offset/4];
	switch((uart_register)offset){
		case UART_FLAGS:value=0x90;break; /* RXFE/TXFE, no input source. */
		case UART_PID0:value=0x11;break;
		case UART_PID1:value=0x10;break;
		case UART_PID2:value=0x14;break;
		case UART_PID3:value=0;break;
		case UART_CID0:value=0x0d;break;
		case UART_CID1:value=0xf0;break;
		case UART_CID2:value=0x05;break;
		case UART_CID3:value=0xb1;break;
		default:break;
	}
	memset(run->mmio.data,0,sizeof(run->mmio.data));
	memcpy(run->mmio.data,&value,size);
	return 0;
}

int main(int argc,char**argv){
	static const struct option options[]={
		{"kernel",required_argument,NULL,'k'},
		{"initrd",required_argument,NULL,'i'},
		{"dtb",required_argument,NULL,'d'},
		{"help",no_argument,NULL,'h'},
		{"test",no_argument,NULL,'t'},
		{0,0,0,0},
	};
	const char*kernel="/guest/Image",*initrd="/guest/initramfs.cpio",*dtb="/guest/guest.dtb";
	int option;
	while((option=getopt_long(argc,argv,"k:i:d:ht",options,NULL))!=-1)switch(option){
		case 'k':kernel=optarg;break;
		case 'i':initrd=optarg;break;
		case 'd':dtb=optarg;break;
		case 't':break;
		case 'h':
			puts("Usage: kvm-linux-test --kernel Image --initrd FILE --dtb FILE\n\n"
				"Boot an ARM64 Linux guest with64MiB RAM, one vCPU, GICv2 and a PL011 output console.\n\n"
				"  -k, --kernel FILE  ARM64 Linux Image\n  -i, --initrd FILE  initramfs archive\n"
				"  -d, --dtb FILE     guest device tree\n  -t, --test         use fixtures from /guest (default)\n"
				"  -h, --help         display this help and exit");
			return 0;
		default:return 2;
	}
	if(!kernel||!initrd||!dtb||optind!=argc)return 2;
	int device=-1,vm=-1,cpu=-1,gic=-1,result=1;
	uint8_t*ram=MAP_FAILED;
	struct kvm_run*run=MAP_FAILED;
	uint32_t*registers=calloc(1024,sizeof(*registers));
	if(!registers)goto done;
	device=open("/dev/kvm",O_RDWR|O_CLOEXEC);
	if(device<0)goto done;
	vm=ioctl(device,KVM_CREATE_VM,0);
	if(vm<0)goto done;
	ram=mmap(NULL,GUEST_SIZE,PROT_READ|PROT_WRITE,MAP_PRIVATE|MAP_ANONYMOUS,-1,0);
	if(ram==MAP_FAILED)goto done;
	size_t length;
	/* Inspect the little-endian Image header, then place its complete file
	 * at text_offset from the2MiB-aligned RAM base (ARM64 boot protocol). */
	if(load(kernel,ram,GUEST_INITRD,&length)||length<64||memcmp(ram+56,"ARM\x64",4))goto done;
	uint64_t offset=little64(ram+8),image_size=little64(ram+16);
	if(offset>GUEST_INITRD-length||image_size>GUEST_INITRD-offset)goto done;
	memmove(ram+offset,ram,length);
	if(offset)memset(ram,0,offset);
	if(load(initrd,ram+GUEST_INITRD,GUEST_DTB-GUEST_INITRD,&length))goto done;
	if(load(dtb,ram+GUEST_DTB,GUEST_SIZE-GUEST_DTB,&length))goto done;
	struct kvm_userspace_memory_region region={
		.guest_phys_addr=GUEST_RAM,
		.memory_size=GUEST_SIZE,
		.userspace_addr=(uintptr_t)ram,
	};
	if(ioctl(vm,KVM_SET_USER_MEMORY_REGION,&region))goto done;
	cpu=ioctl(vm,KVM_CREATE_VCPU,0);
	if(cpu<0)goto done;
	struct kvm_vcpu_init init={.target=KVM_ARM_TARGET_GENERIC_V8,.features={1U<<KVM_ARM_VCPU_PSCI_0_2}};
	if(ioctl(cpu,KVM_ARM_VCPU_INIT,&init))goto done;
	struct kvm_create_device create={.type=KVM_DEV_TYPE_ARM_VGIC_V2};
	if(ioctl(vm,KVM_CREATE_DEVICE,&create))goto done;
	gic=create.fd;
	uint64_t address=GUEST_DIST;
	if(attribute(gic,KVM_DEV_ARM_VGIC_GRP_ADDR,KVM_VGIC_V2_ADDR_TYPE_DIST,&address))goto done;
	address=GUEST_GICC;
	if(attribute(gic,KVM_DEV_ARM_VGIC_GRP_ADDR,KVM_VGIC_V2_ADDR_TYPE_CPU,&address))goto done;
	if(attribute(gic,KVM_DEV_ARM_VGIC_GRP_CTRL,KVM_DEV_ARM_VGIC_CTRL_INIT,NULL))goto done;
	if(set(cpu,CORE(regs.pc),GUEST_RAM+offset)||set(cpu,CORE(regs.regs[0]),GUEST_RAM+GUEST_DTB))goto done;
	run=mmap(NULL,4096,PROT_READ|PROT_WRITE,MAP_SHARED,cpu,0);
	if(run==MAP_FAILED)goto done;
	puts("KVM_LINUX_BOOT_START");
	fflush(stdout);
	for(;;){
		if(ioctl(cpu,KVM_RUN,0)){
			if(errno==EINTR)continue;
			break;
		}
		if(run->exit_reason==KVM_EXIT_MMIO){
			if(!uart(run,registers))continue;
			fprintf(stderr,"Unhandled MMIO: 0x%llx len%u write%u\n",(unsigned long long)run->mmio.phys_addr,run->mmio.len,run->mmio.is_write);
			break;
		}
		if(run->exit_reason==KVM_EXIT_SYSTEM_EVENT&&run->system_event.type==KVM_SYSTEM_EVENT_SHUTDOWN){
			puts("KVM_LINUX_SHUTDOWN");
			result=0;
			break;
		}
		fprintf(
			stderr,"Linux exit%u ESR0x%llx FAR0x%llx HPFAR0x%llx PC0x%llx\n",run->exit_reason,
			(unsigned long long)run->internal.data[1],(unsigned long long)run->internal.data[2],
			(unsigned long long)run->internal.data[3],(unsigned long long)get(cpu,CORE(regs.pc))
		);
		break;
	}
done:
	if(result)fprintf(stderr,"kvm-linux-test failed: errno%d\n",errno);
	if(run!=MAP_FAILED)munmap(run,4096);
	if(gic>=0)close(gic);
	if(cpu>=0)close(cpu);
	if(vm>=0)close(vm);
	if(device>=0)close(device);
	if(ram!=MAP_FAILED)munmap(ram,GUEST_SIZE);
	free(registers);
	fflush(stdout);
	return result;
}
