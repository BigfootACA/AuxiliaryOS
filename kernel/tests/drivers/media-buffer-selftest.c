/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<errno.h>
#include<fcntl.h>
#include<stdio.h>
#include<sys/mman.h>
#include<sys/socket.h>
#include<kernel/core/log.h>
#include<kernel/dma/buffer-access.h>
#include<kernel/dma/sync-file.h>
#include<kernel/media/buffers.h>
#include<kernel/mm/page.h>
#include<kernel/mm/vma.h>
#include<kernel/task/cgroup.h>
#include<kernel/task/exec.h>
#include<kernel/task/fd.h>
#include<kernel/task/syscall.h>
#include<kernel/task/task-api.h>
#include<kernel/tests/selftest.h>

typedef struct fixture{
	unsigned gets,puts,maps,unmaps,segments,fail_map,begin,end,starts,resets,isolates;
	int reset_error,isolate_error;
	dma_direction sync_dir;
	uintn_t first_phys;
}fixture;

static unsigned passed,failed;
#define check(condition,message) do{if(condition)passed++;else{failed++;log_error("FAIL: media-buffers: %s",message);}}while(0)

static int map(void*device,const dma_sg*sg,unsigned n,dma_direction dir,void**out){
	fixture*f=device;
	(void)dir;
	if(++f->maps==f->fail_map)return ENOSPC;
	f->segments=n;
	f->first_phys=sg[0].addr;
	*out=f;
	return 0;
}

static void unmap(void*device,void*mapping,dma_direction dir){
	fixture*f=device;
	(void)mapping;(void)dir;
	f->unmaps++;
}

static void importer_get(void*device){((fixture*)device)->gets++;}
static void importer_put(void*device){((fixture*)device)->puts++;}

static void cpu_sync(void*device,void*mapping,dma_direction dir){
	fixture*f=device;
	(void)mapping;
	f->begin++;
	f->sync_dir=dir;
}

static void device_sync(void*device,void*mapping,dma_direction dir){
	fixture*f=device;
	(void)mapping;
	f->end++;
	f->sync_dir=dir;
}

static const dma_buf_import_ops importer={
	.map=map,.unmap=unmap,.sync_cpu=cpu_sync,.sync_device=device_sync,
	.get=importer_get,.put=importer_put,
};

static int start(void*work,void*mapping){
	fixture*f=work;
	if(work!=mapping)return EFAULT;
	f->starts++;
	return 0;
}

static int reset(void*work){
	fixture*f=work;
	f->resets++;
	return f->reset_error;
}

static int isolate(void*work){
	fixture*f=work;
	f->isolates++;
	return f->isolate_error;
}

static const dma_buf_access_ops access_ops={.start=start,.reset=reset,.isolate=isolate};

static int new_fd(bool contiguous,cgroup*owner){
	file*fo;
	int r=dma_heap_alloc(2*PAGE_SIZE,contiguous,owner,&fo);
	if(r)return -r;
	r=fd_install(fo,0,FD_CLOEXEC);
	if(r<0)file_unref(fo);
	return r;
}

static media_buffer_item item(int fd,unsigned index){
	media_buffer_item result={.fd=fd,.index=index};
	aux_media_layout_init(&result.layout,AUX_MEDIA_FOURCC_NV12,AUX_MEDIA_MODIFIER_LINEAR,64,32);
	result.lengths[0]=2048;
	result.lengths[1]=1024;
	return result;
}

static bool scm_recipient_rejected(mm_struct*owner_mm,fd_table*owner_files,
	int buffer_fd,mm_struct*recipient_mm,fd_table*recipient_files,uintn_t base){
	struct task*current=task_current();
	uintn_t pair_at=base+0x100,payload_at=base+0x200;
	uintn_t send_iov_at=base+0x300,send_msg_at=base+0x380;
	uintn_t send_ctl_at=base+0x400,recv_iov_at=base+0x500;
	uintn_t recv_msg_at=base+0x580,recv_ctl_at=base+0x600;
	int pair[2]={-1,-1},received=-1;
	bool switched=false;
	struct iovec send_iov={.iov_base=(void*)payload_at,.iov_len=1};
	struct msghdr send_msg={
		.msg_iov=(struct iovec*)send_iov_at,.msg_iovlen=1,
		.msg_control=(void*)send_ctl_at,
		.msg_controllen=CMSG_SPACE(sizeof(int)),
	};
	struct cmsghdr control={.cmsg_len=CMSG_LEN(sizeof(int)),
		.cmsg_level=SOL_SOCKET,.cmsg_type=SCM_RIGHTS};
	char payload='x';
	bool good=false;
	if(syscall_dispatch(SYS_socketpair,AF_UNIX,SOCK_STREAM,0,pair_at,0,0)<0||
		mm_copy_from_user(owner_mm,pair,pair_at,sizeof(pair))!=0)return false;
	if(mm_copy_to_user(owner_mm,payload_at,&payload,1)||
		mm_copy_to_user(owner_mm,send_iov_at,&send_iov,sizeof(send_iov))||
		mm_copy_to_user(owner_mm,send_msg_at,&send_msg,sizeof(send_msg))||
		mm_copy_to_user(owner_mm,send_ctl_at,&control,sizeof(control))||
		mm_copy_to_user(owner_mm,send_ctl_at+CMSG_ALIGN(sizeof(control)),
			&buffer_fd,sizeof(buffer_fd))||
		syscall_dispatch(SYS_sendmsg,pair[0],send_msg_at,0,0,0,0)<0)goto out_owner;
	current->mm=recipient_mm,current->files=recipient_files;
	switched=true;
	struct iovec recv_iov={.iov_base=(void*)(base+0x700),.iov_len=1};
	struct msghdr recv_msg={
		.msg_iov=(struct iovec*)recv_iov_at,.msg_iovlen=1,
		.msg_control=(void*)recv_ctl_at,
		.msg_controllen=CMSG_SPACE(sizeof(int)),
	};
	if(mm_copy_to_user(recipient_mm,recv_iov_at,&recv_iov,sizeof(recv_iov))||
		mm_copy_to_user(recipient_mm,recv_msg_at,&recv_msg,sizeof(recv_msg))||
		syscall_dispatch(SYS_recvmsg,pair[1],recv_msg_at,0,0,0,0)<0)goto out_recipient;
	if(mm_copy_from_user(recipient_mm,&received,
		recv_ctl_at+CMSG_ALIGN(sizeof(struct cmsghdr)),sizeof(received))||
		received<0)goto out_recipient;
	intn_t mapped=syscall_dispatch(SYS_mmap,0,PAGE_SIZE,
		PROT_READ|PROT_WRITE,MAP_SHARED,received,0);
	good=mapped<0&&-mapped==EACCES;
out_recipient:
	if(received>=0)fd_close(received);
	fd_close(pair[0]),fd_close(pair[1]);
	current->mm=owner_mm,current->files=owner_files;
	switched=false;
	fd_close(pair[0]),fd_close(pair[1]);
	return good;
out_owner:
	if(switched)current->mm=owner_mm,current->files=owner_files;
	if(!switched){
		if(pair[0]>=0)fd_close(pair[0]);
		if(pair[1]>=0)fd_close(pair[1]);
	}
	return good;
}

static bool charged_to(page*p,cgroup*owner){
	cgroup*charged=cgroup_memory_page_group(p);
	bool same=charged==owner;
	cgroup_put(charged);
	return same;
}

static bool probe_buffer(file*buffer,int expected){
	file*console=NULL;
	task*child=NULL;
	int code=-1,r=file_open_retry(NULL,&console,"/dev/console",FILE_WRITE);
	if(r)return false;
	char expected_arg[32];
	snprintf(expected_arg,sizeof(expected_arg),"%d",expected);
	char*argv[]={"/usr/bin/linux-static-media-buffers",expected_arg,NULL};
	child=user_task_create_format_args("media-buffer-probe",argv[0],argv,NULL,
		"elf",NULL,NULL);
	if(!child)goto out;
	if(user_task_set_stdio(child,buffer,console,console)||
		task_start(child)||selftest_task_join(child,&code))goto out;
	child=NULL;
out:
	if(child)user_task_discard(child);
	file_unref(console);
	return !r&&!code;
}

static void lifetime(mm_struct*mm){
	fixture f={0},contiguous={0};
	media_buffers*t=media_buffers_new(&importer,&f);
	cgroup*owner=cgroup_root_get();
	int fd=new_fd(false,owner),dup=-1,cfd=new_fd(true,owner);
	dma_buf*b=NULL,*c=NULL;
	dma_buf_attachment*a=NULL;
	bool pending=true;
	uint64_t cookie=0;
	intn_t va=-1;
	if(!t||fd<0||cfd<0)goto out;
	dup=syscall_dispatch(SYS_dup,fd,0,0,0,0,0);
	if(dup<0)goto out;
	fd_close(fd);
	fd=-1;
	media_buffer_item input=item(dup,0);
	if(media_buffers_register(t,&input,1,&cookie))goto out;
	check(f.segments==2,"system heap maps two SG entries after original FD closes");
	page*p=phys_to_page(f.first_phys);
	check(charged_to(p,owner),"system heap pages are charged to the allocation owner");
	if(dma_buf_get(dup,true,&b))goto out;
	check(!dma_buf_begin_cpu_mm(b,&f,DMA_BIDIRECTIONAL,mm)&&f.begin==1,
		"BeginCpu establishes the noncoherent CPU owner");
	va=syscall_dispatch(SYS_mmap,0,PAGE_SIZE,PROT_READ|PROT_WRITE,MAP_SHARED,dup,0);
	if(va<0)goto out;
	if(mm_map_area(mm,0x56000000,2*PAGE_SIZE,PROT_READ|PROT_WRITE,
		VM_PRIVATE|VM_ANON,NULL,0)||mm_zero_user(mm,0x56000000,2*PAGE_SIZE))
		goto out;
	uint8_t value=1;
	check(!mm_copy_from_user(mm,&value,va,1)&&!value,"mmap starts with cleared storage");
	value=0x6d;
	check(!mm_copy_to_user(mm,va,&value,1)&&*(uint8_t*)page_to_virt(p)==value,
		"CPU mmap and the DMA mapping refer to the same page");
	check(f.sync_dir==DMA_BIDIRECTIONAL,"noncoherent begin transfers ownership to CPU");
	file*probe_file=fd_get(dup);
	check(probe_file&&probe_buffer(probe_file,EACCES),
		"user fork and SCM_RIGHTS recipient cannot map during BeginCpu");
	file_unref(probe_file);
	mm_struct*recipient=mm_clone(mm);
	fd_table*recipient_files=recipient?fdtable_clone(task_current()->files):NULL;
	if(recipient&&recipient_files){
		mm_struct*saved=task_current()->mm;
		check(scm_recipient_rejected(mm,task_current()->files,dup,recipient,
			recipient_files,0x56000000),
			"fork and SCM_RIGHTS recipient cannot map during BeginCpu");
		task_current()->mm=saved;
		fdtable_unref(recipient_files);
		mm_unref(recipient);
	}else{
		if(recipient)mm_unref(recipient);
		if(recipient_files)fdtable_unref(recipient_files);
		check(false,"clone a fork recipient address space");
	}
	check(dma_buf_end_cpu(b,&contiguous,DMA_BIDIRECTIONAL)==EACCES&&
		dma_buf_end_cpu(b,&f,DMA_FROM_DEVICE)==EINVAL&&!f.end,"CPU end requires the same owner and direction");
	check(!dma_buf_end_cpu(b,&f,DMA_BIDIRECTIONAL)&&f.end==1,"noncoherent end transfers ownership to device");
	fd_close(dup);
	dup=-1;
	check(!media_buffers_unregister(t,0,cookie,&pending)&&!pending&&f.unmaps==1,
		"unregister releases the idle attachment");
	check(charged_to(p,owner),"unregister and descriptor close leave the shared charge intact");
	dma_buf_put(b);
	b=NULL;
	check(charged_to(p,owner),"last VMA keeps the shared charge intact");
	mm_unmap_area(mm,va,PAGE_SIZE);
	va=-1;
	check(charged_to(p,NULL),"the last VMA drops the charge");
	check(!dma_buf_get(cfd,true,&c)&&!dma_buf_attach(c,&importer,&contiguous,DMA_FROM_DEVICE,&a)&&
		contiguous.segments==1,"contiguous heap maps a single physical segment");
	file*ro=fd_get(cfd);
	if(ro){
		ro->flags=FILE_READ;
		dma_buf*unauthorized=NULL;
		check(dma_buf_get(cfd,true,&unauthorized)==EACCES,"read-only FD cannot be used as a DMA target");
		dma_buf_put(unauthorized);
		file_unref(ro);
	}
	goto cleanup;
out:
	check(false,"allocate, duplicate, register and map shared storage");
cleanup:
	if(va>=0)mm_unmap_area(mm,va,PAGE_SIZE);
	if(fd>=0)fd_close(fd);
	if(dup>=0)fd_close(dup);
	if(cfd>=0)fd_close(cfd);
	dma_buf_detach(a);
	dma_buf_put(c);
	dma_buf_put(b);
	media_buffers_free(t);
	cgroup_put(owner);
}

static void batch(void){
	fixture f={0};
	media_buffers*t=media_buffers_new(&importer,&f);
	media_buffer_item inputs[MEDIA_BUFFER_BATCH];
	int fds[MEDIA_BUFFER_BATCH];
	uint64_t cookies[MEDIA_BUFFER_BATCH]={0};
	for(unsigned i=0;i<MEDIA_BUFFER_BATCH;i++){
		fds[i]=new_fd(false,NULL);
		inputs[i]=item(fds[i],i);
	}
	if(!t||fds[MEDIA_BUFFER_BATCH-1]<0){check(false,"allocate batch fixture");goto out;}
	media_buffer_item*last=&inputs[MEDIA_BUFFER_BATCH-1],saved=*last;
	last->lengths[1]--;
	check(media_buffers_register(t,inputs,MEDIA_BUFFER_BATCH,cookies)==EINVAL&&
		f.maps==15&&f.unmaps==15&&!cookies[0],"bad second plane rolls back the first fifteen maps");
	*last=saved;
	int alias=syscall_dispatch(SYS_dup,fds[0],0,0,0,0,0);
	last->fd=alias;
	check(alias>=0&&media_buffers_register(t,inputs,MEDIA_BUFFER_BATCH,cookies)==EBUSY&&
		f.maps==30&&f.unmaps==30&&!cookies[0],"duplicated backing is rejected and the batch rolls back");
	if(alias>=0)fd_close(alias);
	last->fd=-1;
	check(media_buffers_register(t,inputs,MEDIA_BUFFER_BATCH,cookies)==EBADF&&
		f.maps==45&&f.unmaps==45&&!cookies[0],"invalid sixteenth FD rolls back the entire batch");
	*last=saved;
	f.fail_map=f.maps+16;
	check(media_buffers_register(t,inputs,MEDIA_BUFFER_BATCH,cookies)==ENOSPC&&
		f.maps==61&&f.unmaps==60&&!cookies[0],"IOVA failure unwinds all successful maps");
	check(!media_buffers_register(t,inputs,MEDIA_BUFFER_BATCH,cookies)&&cookies[0]&&cookies[15],
		"the same slots are available after each failure");
out:
	media_buffers_free(t);
	for(unsigned i=0;i<MEDIA_BUFFER_BATCH;i++)if(fds[i]>=0)fd_close(fds[i]);
}

static const char*test_fence_name(dma_fence*f){(void)f;return "media-test";}
static void never_free(dma_fence*f){(void)f;}
static const dma_fence_ops fence_ops={
	.get_driver_name=test_fence_name,.get_timeline_name=test_fence_name,.release=never_free,
};

static void retirement(void){
	fixture writer={0},reader={0};
	dma_buf_attachment*wa=NULL,*ra=NULL;
	dma_buf_access*w=NULL,*rd=NULL,*reuse=NULL,*timeout=NULL,*fail=NULL;
	media_buffers*t=media_buffers_new(&importer,&writer);
	int fd=new_fd(false,NULL);
	dma_buf*b=NULL;
	file*ready=NULL,*release=NULL,*timed=NULL,*error=NULL,*probe_file=NULL;
	uint64_t cookie=0;
	bool pending=false;
	spinlock lock=spinlock_initiator;
	dma_fence fence;
	dma_fence_init(&fence,&fence_ops,&lock,dma_fence_context_alloc(1),1);
	if(!t||fd<0)goto fixture_error;
	media_buffer_item input=item(fd,0);
	if(dma_buf_get(fd,true,&b)||media_buffers_register(t,&input,1,&cookie)||
		media_buffers_get(t,0,cookie,&wa)||dma_buf_attach(b,&importer,&reader,DMA_TO_DEVICE,&ra))
		goto fixture_error;
	ready=sync_file_create(&fence);
	if(!ready||dma_buf_access_new(wa,true,ready,1,&access_ops,&writer,&timeout)||
		!(timed=dma_buf_access_export(timeout)))goto fixture_error;
	check(dma_buf_access_try_start(timeout)==ETIMEDOUT&&sync_file_status(timed)==-ETIMEDOUT&&
		!writer.starts,"expired acquire reports ETIMEDOUT and zero DMA");
	if(dma_buf_access_new(wa,true,ready,0,&access_ops,&writer,&fail)||
		!(error=dma_buf_access_export(fail)))goto fixture_error;
	check(dma_buf_access_try_start(fail)==EAGAIN&&!writer.starts&&!sync_file_status(error),
		"unsignaled acquire leaves DMA and the release fence pending");
	dma_fence_set_error(&fence,-EREMOTEIO);
	dma_fence_signal(&fence);
	check(dma_buf_access_try_start(fail)==EREMOTEIO&&sync_file_status(error)==-EREMOTEIO&&
		!writer.starts,"acquire error propagates exactly and never starts DMA");
	if(dma_buf_access_new(wa,true,NULL,0,&access_ops,&writer,&w)||
		dma_buf_access_new(ra,false,NULL,0,&access_ops,&reader,&rd)||
		dma_buf_access_new(wa,true,NULL,0,&access_ops,&writer,&reuse)||
		!(release=dma_buf_access_export(reuse)))goto fixture_error;
	check(dma_buf_access_try_start(rd)==EAGAIN&&!reader.starts&&
		!dma_buf_access_try_start(w)&&writer.starts==1,"reader waits for the earlier writer");
	check(!dma_buf_access_complete(w,0)&&!dma_buf_access_try_start(rd)&&reader.starts==1&&
		dma_buf_access_try_start(reuse)==EAGAIN&&writer.starts==1,"buffer reuse waits for the reader to retire");
	check(!dma_buf_access_complete(rd,0)&&!dma_buf_access_try_start(reuse)&&writer.starts==2,
		"the next writer can start after reader retirement");
	check(!media_buffers_unregister(t,0,cookie,&pending)&&pending&&!writer.unmaps,
		"unregister retires a busy slot without unmapping it");
	writer.reset_error=EIO;
	writer.isolate_error=EIO;
	media_buffers_free(t);
	t=NULL;
	check(writer.resets==1&&writer.isolates==1&&!sync_file_status(release)&&
		!writer.unmaps&&!reader.unmaps,"owner death keeps both mappings if reset and isolation fail");
	intn_t quarantine_map=syscall_dispatch(SYS_mmap,0,PAGE_SIZE,
		PROT_READ|PROT_WRITE,MAP_SHARED,fd,0);
	check(quarantine_map<0&&-quarantine_map==EIO,
		"reset quarantine refuses a new writable mapping");
	probe_file=fd_get(fd);
	check(probe_file&&probe_buffer(probe_file,EIO),
		"user fork and SCM_RIGHTS recipient sees reset quarantine");
	file_unref(probe_file);
	writer.isolate_error=0;
	check(!dma_buf_access_cancel(reuse,ETIMEDOUT)&&sync_file_status(release)==-ECANCELED&&
		!writer.unmaps,"confirmed isolation preserves the owner death error before unmap");
	dma_buf_access_put(reuse);
	reuse=NULL;
	dma_buf_access_put(w);
	w=NULL;
	dma_buf_access_put(timeout);
	timeout=NULL;
	dma_buf_access_put(fail);
	fail=NULL;
	dma_buf_detach(wa);
	wa=NULL;
	check(writer.unmaps==1&&!reader.unmaps,"retiring one device leaves the other attachment mapped");
	goto out;
fixture_error:
	check(false,"build DMA retirement fixture");
out:
	dma_buf_access_put(w);
	dma_buf_access_put(rd);
	dma_buf_access_put(reuse);
	dma_buf_access_put(timeout);
	dma_buf_access_put(fail);
	file_unref(ready);
	file_unref(release);
	file_unref(timed);
	file_unref(error);
	dma_fence_put(&fence);
	media_buffers_free(t);
	dma_buf_detach(wa);
	dma_buf_detach(ra);
	dma_buf_put(b);
	if(fd>=0)fd_close(fd);
}

static int selftest(void){
	task*current=task_current();
	mm_struct*old_mm=current->mm,*mm=mm_new();
	fd_table*old_files=current->files,*table=fdtable_new();
	passed=failed=0;
	if(!mm||!table)check(false,"create private MM and descriptor table");
	else{
		current->mm=mm;
		current->files=table;
		lifetime(mm);
		batch();
		retirement();
		current->files=old_files;
		current->mm=old_mm;
	}
	fdtable_unref(table);
	if(mm)mm_unref(mm);
	log_info("media buffer self test: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(media_buffers,"media-buffers","shared DMA buffers and retirement",selftest,SELFTEST_DEFAULT);
