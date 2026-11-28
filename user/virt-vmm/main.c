/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<aux/virt.h>
#include<aux/virt-arm64.h>
#include<aux/virt-guest.h>
#include<sys/eventfd.h>
#include<sys/wait.h>
#include<fcntl.h>
#include<unistd.h>
#include<errno.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<stdbool.h>
#include<time.h>

extern char vmm_guest_start[],vmm_guest_end[];

static int memory_write(int vm,uint64_t offset,const void*data,size_t size){
	aux_virt_memory request={.offset=offset,.address=(uintptr_t)data,.size=size};
	return ioctl(vm,AUX_VIRT_WRITE,&request);
}

static int load_file(int vm,const char*path,uint64_t offset,size_t maximum){
	FILE*file=fopen(path,"rb");
	if(!file)return -1;
	uint8_t buffer[1024];
	size_t bytes,total=0;
	int result=0;
	while((bytes=fread(buffer,1,sizeof(buffer),file))){
		if(bytes>maximum-total){errno=EFBIG;result=-1;break;}
		if(memory_write(vm,offset+total,buffer,bytes)<0){result=-1;break;}
		total+=bytes;
	}
	if(!result&&(ferror(file)||!total)){errno=EIO;result=-1;}
	fclose(file);
	return result;
}

static uint64_t now_ms(void){
	struct timespec ts;
	if(clock_gettime(CLOCK_MONOTONIC,&ts))return 0;
	return (uint64_t)ts.tv_sec*1000+ts.tv_nsec/1000000;
}

static int bank(int cpu,arm64_native_state*state,bool write){
	aux_virt_state request={.address=(uintptr_t)state,.size=sizeof(*state)};
	return ioctl(cpu,write?AUX_VIRT_SET_STATE:AUX_VIRT_GET_STATE,&request);
}

extern char vmm_tiny_guest_start[],vmm_tiny_guest_end[];

int main(int argc,char**argv){
	const char*image=NULL,*dtb=NULL;
	size_t memory=2*1024*1024;
	unsigned engine=0;
	bool lend=false,memory_set=false,model_guest=false;
	for(int i=1;i<argc;i++){
		if(!strcmp(argv[i],"--tiny"))continue;
		if(!strcmp(argv[i],"--test")){model_guest=true;continue;}
		if(!strcmp(argv[i],"--lend")){lend=true;continue;}
		if(!strcmp(argv[i],"--image")&&i+1<argc){image=argv[++i];continue;}
		if(!strcmp(argv[i],"--dtb")&&i+1<argc){dtb=argv[++i];continue;}
		if(!strcmp(argv[i],"--memory")&&i+1<argc){memory=strtoull(argv[++i],NULL,0);memory_set=true;continue;}
		if(!strcmp(argv[i],"--engine")&&i+1<argc){engine=strtoul(argv[++i],NULL,0);continue;}
		fprintf(stderr,"Usage: virt-vmm [--tiny] [--lend] [--engine ID] [--memory BYTES]\n"
			"                [--image RAW-EL1-IMAGE --dtb VM-CONFIG-DTB]\n");
		return 2;
	}
	if(!!image!=!!dtb||!memory||(memory&4095))return 2;
	int device=-1,vm=-1,cpu=-1,kick=-1,notify=-1,result=1;
	const char*operation="setup";
	void*tree=NULL;
	bool managed=false,irq_bound=false,io_bound=false;
	uint64_t notifications=0;
	aux_virt_event irq={0},io={0};
	device=open("/dev/virt",O_RDWR|O_CLOEXEC);
	if(device<0)goto done;
	aux_virt_info info={.version=AUX_VIRT_VERSION,.engine=engine};
	if(ioctl(device,AUX_VIRT_QUERY,&info)<0){
		if(errno==ENODEV||errno==ENOTSUP){puts("virt-vmm: no supported execution engine");result=77;}
		goto done;
	}
	managed=!!(info.capabilities&AUX_VIRT_CAP_IMAGE_BOOT);
	if(managed&&!image&&!memory_set)memory=model_guest?2*1024*1024:AUX_VIRT_TINY_MEMORY;
	bool no_mmio_guest=managed&&!image&&!(info.capabilities&AUX_VIRT_CAP_MMIO);
	unsigned required=AUX_VIRT_CAP_MEMORY|(managed?((image||!no_mmio_guest)?AUX_VIRT_CAP_MMIO:0):AUX_VIRT_CAP_STATE);
	if(info.architecture!=1||(info.capabilities&required)!=required||memory>info.max_memory_size||(!managed&&(image||lend))){errno=ENOTSUP;goto done;}
	if(managed&&!(info.capabilities&(lend?AUX_VIRT_CAP_LEND:AUX_VIRT_CAP_SHARE))){errno=ENOTSUP;goto done;}
	printf("virt-vmm: engine %u, capabilities %#x, run model %u\n",info.engine,info.capabilities,info.run_model);
	aux_virt_create create={.engine=info.engine,.ipa_bits=40};
	vm=ioctl(device,AUX_VIRT_CREATE,&create);
	if(vm<0||ioctl(vm,AUX_VIRT_ALLOC,memory)<0)goto done;
	uint8_t probe=0;
	aux_virt_memory bounds={.offset=memory,.address=(uintptr_t)&probe,.size=1};
	if(ioctl(vm,AUX_VIRT_READ,&bounds)>=0||errno!=EINVAL){errno=EINVAL;goto done;}
	bounds.offset=memory-1;
	bounds.size=2;
	if(ioctl(vm,AUX_VIRT_READ,&bounds)>=0||errno!=EINVAL){errno=EINVAL;goto done;}
	bounds.offset=0;
	bounds.size=memory+1;
	if(ioctl(vm,AUX_VIRT_READ,&bounds)>=0||errno!=EINVAL){errno=EINVAL;goto done;}
	bounds.size=2;
	bounds.address=UINT64_MAX;
	if(ioctl(vm,AUX_VIRT_READ,&bounds)>=0||errno!=EINVAL){errno=EINVAL;goto done;}
	if(ioctl(vm,AUX_VIRT_CPU,info.max_vcpus)>=0||errno!=EINVAL){errno=EINVAL;goto done;}
	uint64_t address=managed&&!image?AUX_VIRT_TINY_BASE:AUX_VIRT_RAM_BASE;
	bool full_layout=managed&&memory>=AUX_VIRT_TINY_MEMORY;
	uint64_t dtb_offset=image?memory-1024*1024:full_layout?AUX_VIRT_TINY_DTB_OFFSET:0x10000;
	size_t dtb_size=image?memory-dtb_offset:full_layout?AUX_VIRT_TINY_DTB_SIZE:16384;
	if(memory<dtb_offset+dtb_size){errno=EINVAL;goto done;}
	uint64_t nonce=UINT64_C(0x47554e5941480001);
	if(image){
		if(load_file(vm,image,0,dtb_offset)||load_file(vm,dtb,dtb_offset,memory-dtb_offset))goto done;
	}else{
		tree=malloc(dtb_size);
		if(!tree)goto done;
		int error=aux_virt_guest_fdt(tree,dtb_size,address,memory,1);
		if(error){errno=error;goto done;}
		if(no_mmio_guest){
			if(memory_write(vm,0,vmm_tiny_guest_start,vmm_tiny_guest_end-vmm_tiny_guest_start))goto done;
			if(memory_write(vm,0x3000,&nonce,sizeof(nonce)))goto done;
		}else if(memory_write(vm,0,vmm_guest_start,vmm_guest_end-vmm_guest_start))goto done;
		if(memory_write(vm,dtb_offset,tree,dtb_size))goto done;
	}
	cpu=ioctl(vm,AUX_VIRT_CPU,0);
	if(cpu<0)goto done;
	if(managed){
		aux_virt_boot invalid={.address=address,.entry=address,
			.dtb_offset=memory,.dtb_size=4096};
		if(ioctl(vm,AUX_VIRT_BOOT,&invalid)>=0||errno!=EINVAL){errno=EINVAL;goto done;}
		invalid.dtb_offset=memory-1;
		if(ioctl(vm,AUX_VIRT_BOOT,&invalid)>=0||errno!=EINVAL){errno=EINVAL;goto done;}
		invalid.dtb_offset=0;
		invalid.dtb_size=UINT64_MAX;
		if(ioctl(vm,AUX_VIRT_BOOT,&invalid)>=0||errno!=EINVAL){errno=EINVAL;goto done;}
		pid_t child=fork();
		if(child<0)goto done;
		if(!child){
			aux_virt_run run={0};
			if(ioctl(vm,AUX_VIRT_CAPABILITY,0)>=0||errno!=EIO)_exit(3);
			if(ioctl(cpu,AUX_VIRT_STOP,0)>=0||errno!=EIO)_exit(4);
			if(ioctl(cpu,AUX_VIRT_RUN,&run)>=0||errno!=EIO)_exit(5);
			_exit(0);
		}
		int status=0;
		if(waitpid(child,&status,0)!=child||!WIFEXITED(status)||WEXITSTATUS(status)){errno=EIO;goto done;}
		aux_virt_state unsupported={0};
		if(ioctl(cpu,AUX_VIRT_GET_STATE,&unsupported)>=0||errno!=ENOTSUP){errno=EIO;goto done;}
		aux_virt_boot boot={.address=address,.entry=address,.dtb_offset=dtb_offset,
			.dtb_size=dtb_size,.flags=lend?AUX_VIRT_BOOT_LEND:0};
		if(ioctl(vm,AUX_VIRT_BOOT,&boot)<0)goto done;
		if(!no_mmio_guest&&(info.capabilities&(AUX_VIRT_CAP_IRQFD|AUX_VIRT_CAP_IOEVENTFD))==(AUX_VIRT_CAP_IRQFD|AUX_VIRT_CAP_IOEVENTFD)){
			kick=eventfd(0,EFD_NONBLOCK|EFD_CLOEXEC);
			notify=eventfd(0,EFD_NONBLOCK|EFD_CLOEXEC);
			if(kick<0||notify<0)goto done;
			irq=(aux_virt_event){.fd=kick,.label=1};
			io=(aux_virt_event){.fd=notify,.address=0x9000008,.size=4,.data=1,.flags=AUX_VIRT_EVENT_MATCH};
			if(ioctl(vm,AUX_VIRT_IRQFD,&irq)<0)goto done;
			irq_bound=true;
			if(ioctl(vm,AUX_VIRT_IOEVENTFD,&io)<0)goto done;
			io_bound=true;
		}
	}else{
		if(info.state_size!=sizeof(arm64_native_state)){errno=ENOTSUP;goto done;}
		arm64_native_state state;
		if(bank(cpu,&state,false)<0)goto done;
		state.pc=AUX_VIRT_RAM_BASE;
		state.x[0]=AUX_VIRT_RAM_BASE+dtb_offset;
		state.sp_el1=AUX_VIRT_RAM_BASE+memory-16;
		state.pstate=0x3c5;
		state.sys[NATIVE_SCTLR]=0x30d00800;
		if(bank(cpu,&state,true)<0)goto done;
	}
	uint64_t start=now_ms();
	bool shutdown=false;
	aux_virt_run run={0};
	while(now_ms()-start<10000){
		operation="run";
		run.budget_us=info.run_model?0:info.max_budget_us;
		if(ioctl(cpu,AUX_VIRT_RUN,&run)<0)goto done;
		if(notify>=0){
			eventfd_t value;
			if(!eventfd_read(notify,&value)){
				notifications+=value;
				if(eventfd_write(kick,value))goto done;
				aux_virt_event flush=irq;flush.data=notifications;
				operation="doorbell event";
				if(ioctl(vm,AUX_VIRT_IRQFD_FLUSH,&flush)<0)goto done;
			}
		}
		if(run.reason==AUX_VIRT_EXIT_SHUTDOWN){shutdown=true;break;}
		if(managed){
			if(no_mmio_guest){
				if(run.reason!=AUX_VIRT_EXIT_INTERRUPT&&run.reason!=5&&run.reason!=8){errno=EIO;goto done;}
				continue;
			}
			run.flags=0;
			if(run.reason==AUX_VIRT_EXIT_MMIO){
				if(!run.write){errno=ENOTSUP;goto done;}
				if(run.address==0x9000000&&run.size==1)putchar(run.data&255);
				else if(run.address==0x9000008&&run.size==4){
					aux_virt_event bell={.label=1,.data=1};
					operation="doorbell";
					if(ioctl(vm,AUX_VIRT_DOORBELL,&bell)<0)goto done;
				}else{errno=ENOTSUP;goto done;}
				run.flags=AUX_VIRT_RUN_COMPLETE;
				run.data=0;
			}else if(run.reason!=AUX_VIRT_EXIT_INTERRUPT&&run.reason!=5&&run.reason!=8){errno=EIO;goto done;}
		}else{
			arm64_native_state state;
			if(run.reason==1||run.reason==2){
				if(bank(cpu,&state,false)<0)goto done;
				if((uint32_t)state.x[0]==0x84000008){shutdown=true;break;}
				errno=ENOTSUP;goto done;
			}
			if(run.reason==3||run.reason==AUX_VIRT_EXIT_FAULT){
				if((run.syndrome>>26)!=0x24||!(run.syndrome&(UINT64_C(1)<<24))||!(run.syndrome&64)){errno=ENOTSUP;goto done;}
				if(bank(cpu,&state,false)<0)goto done;
				uint64_t address=((run.fault_ipa&UINT64_C(0xfffffffff0))<<8)|(run.fault_address&4095);
				unsigned reg=(run.syndrome>>16)&31;
				if(address==0x9000000)putchar(reg==31?0:state.x[reg]&255);
				else if(address!=0x9000008){errno=ENOTSUP;goto done;}
				state.pc+=4;
				if(bank(cpu,&state,true)<0)goto done;
			}else if(run.reason!=AUX_VIRT_EXIT_INTERRUPT&&run.reason!=5&&run.reason!=8){errno=EIO;goto done;}
		}
	}
	if(!shutdown){errno=ETIMEDOUT;goto done;}
	if(no_mmio_guest){
		uint64_t response=0;
		aux_virt_memory result_memory={.offset=0x4000,.address=(uintptr_t)&response,.size=sizeof(response)};
		if(ioctl(vm,AUX_VIRT_READ,&result_memory)<0||response!=(nonce^0x5a)){errno=EIO;goto done;}
	}
	puts("VIRT_VMM_EXIT: shutdown");
	fflush(stdout);
	operation="events";
	if(io_bound){io.flags|=AUX_VIRT_EVENT_REMOVE;if(ioctl(vm,AUX_VIRT_IOEVENTFD,&io)<0)goto done;io_bound=false;}
	if(irq_bound){irq.flags=AUX_VIRT_EVENT_REMOVE;if(ioctl(vm,AUX_VIRT_IRQFD,&irq)<0)goto done;irq_bound=false;}
	operation="stop";
	if(ioctl(vm,AUX_VIRT_STOP,0)<0)goto done;
	operation="reset";
	if(managed&&ioctl(vm,AUX_VIRT_RESET,0)<0)goto done;
	operation="reclaim";
	if(ioctl(vm,AUX_VIRT_RECLAIM,0)<0)goto done;
	operation="destroy";
	if(ioctl(vm,AUX_VIRT_DESTROY,0)<0)goto done;
	if(ioctl(vm,AUX_VIRT_ALLOC,4096)>=0||errno!=ESHUTDOWN){errno=EIO;goto done;}
	if(managed&&(ioctl(vm,AUX_VIRT_RESET,0)>=0||errno!=ESHUTDOWN)){errno=EIO;goto done;}
	printf("VIRT_VMM_DONE: stopped, memory reclaimed, VM destroyed; ioeventfd/irqfd %llu\n",(unsigned long long)notifications);
	result=0;
done:
	if(result&&result!=77)fprintf(stderr,"virt-vmm: %s: %s\n",operation,strerror(errno));
	if(vm>=0&&result)(void)ioctl(vm,AUX_VIRT_DESTROY,0);
	if(cpu>=0)close(cpu);
	if(vm>=0)close(vm);
	if(kick>=0)close(kick);
	if(notify>=0)close(notify);
	if(device>=0)close(device);
	free(tree);
	return result;
}
