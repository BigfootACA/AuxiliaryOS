/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<linux/kvm.h>
#include<sys/mman.h>
#include<sys/ioctl.h>
#include<sys/auxv.h>
#include<fcntl.h>
#include<unistd.h>
#include<stdio.h>
#include<errno.h>
#include<ipcbus.h>

int main(void){
	int bus=-1,device=-1,vm=-1,cpu=-1,result=1;
	size_t page=getauxval(AT_PAGESZ);
	struct kvm_run*a=MAP_FAILED,*b=MAP_FAILED;
	void*fixed=MAP_FAILED;
	if((bus=ipcbus_create())<0)goto done;
	ipcbus_destroy(bus),bus=-1;
	puts("mmap pinned: ipcbus callback passed");
	if((device=open("/dev/kvm",O_RDWR|O_CLOEXEC))<0)goto done;
	if((vm=ioctl(device,KVM_CREATE_VM,0))<0)goto done;
	if((cpu=ioctl(vm,KVM_CREATE_VCPU,0))<0)goto done;
	a=mmap(NULL,page,PROT_READ|PROT_WRITE,MAP_SHARED,cpu,0);
	if(a==MAP_FAILED)goto done;
	a->immediate_exit=0x5a;
	b=mmap(a,page,PROT_READ|PROT_WRITE,MAP_SHARED,cpu,0);
	if(b==MAP_FAILED||a==b||b->immediate_exit!=0x5a)goto done;
	fixed=mmap(NULL,page,PROT_READ|PROT_WRITE,MAP_PRIVATE|MAP_ANONYMOUS,-1,0);
	if(fixed==MAP_FAILED)goto done;
	if(mmap(fixed,page,PROT_READ|PROT_WRITE,MAP_SHARED|MAP_FIXED,cpu,0)!=fixed)goto done;
	if(((struct kvm_run*)fixed)->immediate_exit!=0x5a)goto done;
	close(cpu),cpu=-1;
	close(vm),vm=-1;
	b->immediate_exit=0x31;
	if(a->immediate_exit!=0x31||((struct kvm_run*)fixed)->immediate_exit!=0x31)goto done;
	puts("mmap pinned: KVM callback, aliases, fixed replacement and fd close passed");
	result=0;
done:
	if(bus>=0)ipcbus_destroy(bus);
	if(cpu>=0)close(cpu);
	if(vm>=0)close(vm);
	if(device>=0)close(device);
	if(fixed!=MAP_FAILED)munmap(fixed,page);
	if(b!=MAP_FAILED)munmap(b,page);
	if(a!=MAP_FAILED)munmap(a,page);
	printf("mmap pinned: %s (errno %d)\n",result?"FAIL":"PASS",result?errno:0);
	return result;
}
