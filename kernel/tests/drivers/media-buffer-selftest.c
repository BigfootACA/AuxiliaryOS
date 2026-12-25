/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<errno.h>
#include<fcntl.h>
#include<stdio.h>
#include<sys/mman.h>
#include<sys/socket.h>
#include<kernel/core/log.h>
#include<kernel/dma/buffer-access.h>
#include<kernel/dma/sync-file.h>
#include<kernel/ipc/ipcbus.h>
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

static int replaced_start(void*work,void*mapping){
	fixture*f=work;
	(void)mapping;
	f->starts+=100;
	return EIO;
}

static int replaced_reset(void*work){
	fixture*f=work;
	f->resets+=100;
	return 0;
}

static int replaced_isolate(void*work){
	fixture*f=work;
	f->isolates+=100;
	return 0;
}

static void charge_release(void*context,size_t bytes){
	*(size_t*)context=bytes;
}

static int new_fd_access(bool contiguous,cgroup*owner,file_flag access);

static int new_fd(bool contiguous,cgroup*owner){
	return new_fd_access(contiguous,owner,FILE_READ|FILE_WRITE);
}

static int new_fd_access(bool contiguous,cgroup*owner,file_flag access){
	file*fo;
	int r=dma_heap_alloc_access(2*PAGE_SIZE,contiguous,owner,access,&fo);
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

static bool charged_to(page*p,cgroup*owner){
	cgroup*charged=cgroup_memory_page_group(p);
	bool same=charged==owner;
	cgroup_put(charged);
	return same;
}

static int heap_call_path(const char*path,size_t size,int fd_flags,file**out,int*status){
	ipcbus_writer writer;
	const void*request;
	size_t request_len,reply_len=0;
	uint8_t reply[128];
	ipcbus_khandle handle={0};
	size_t handle_count=0;
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"fd_flags");
	ipcbus_write_int(&writer,fd_flags);
	ipcbus_write_key(&writer,"size");
	ipcbus_write_int(&writer,size);
	ipcbus_write_map_end(&writer);
	int r=ipcbus_writer_finish(&writer,&request,&request_len);
	if(!r)r=ipcbus_kconn_call_handles(NULL,path,
		"Allocate",request,request_len,NULL,0,reply,sizeof(reply),&reply_len,
		status,0,&handle,1,&handle_count);
	ipcbus_writer_fini(&writer);
	if(!r&&handle_count==1)*out=handle.file;
	else if(handle_count)file_unref(handle.file);
	if(r)return r;
	return handle_count==1?0:EMFILE;
}

static int heap_call(size_t size,int fd_flags,file**out,int*status){
	return heap_call_path("/kernel/memory/heaps/system",size,fd_flags,out,status);
}

static int heap_call_user(mm_struct*mm,uintn_t base,size_t size,int fd_flags,
	file**out,int*status,uint32_t*descriptor_flags){
	uint64_t request_words[64];
	const void*request;
	size_t request_len;
	struct ipcbus_call_args args={
		.path=base,.name=base+128,.data=base+512,
		.reply=base+1024,.reply_cap=128,
		.reply_fds=base+2048,.reply_fds_cap=1,
	};
	int32_t received=-1;
	int bus=-1,r;
	ipcbus_writer writer;
	file*result=NULL;
	ipcbus_writer_init(&writer,request_words,sizeof(request_words));
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"fd_flags");
	ipcbus_write_int(&writer,fd_flags);
	ipcbus_write_key(&writer,"size");
	ipcbus_write_int(&writer,size);
	ipcbus_write_map_end(&writer);
	r=ipcbus_writer_finish(&writer,&request,&request_len);
	if(!r)r=mm_copy_to_user(mm,base,"/kernel/memory/heaps/system",
		sizeof("/kernel/memory/heaps/system"));
	if(!r)r=mm_copy_to_user(mm,base+128,"Allocate",sizeof("Allocate"));
	if(!r)r=mm_copy_to_user(mm,base+512,request,request_len);
	if(!r)r=mm_copy_to_user(mm,base+2048,&received,sizeof(received));
	if(!r)bus=syscall_dispatch(SYS_ipcbus_create,0,0,0,0,0,0);
	if(bus<0){r=-bus;bus=-1;}
	if(!r){
		args.len=request_len;
		r=mm_copy_to_user(mm,base+256,&args,sizeof(args));
	}
	if(!r){
		intn_t result_code=syscall_dispatch(SYS_ipcbus_call,
			(uintn_t)bus,base+256,0,0,0,0);
		if(result_code<0)r=-result_code;
	}
	if(!r)r=mm_copy_from_user(mm,&args,base+256,sizeof(args));
	if(!r)r=mm_copy_from_user(mm,&received,base+2048,sizeof(received));
	if(status)*status=r?0:args.status;
	if(!r&&args.reply_nfds==1&&received>=0){
		result=fd_get(received);
		if(!result)r=EBADF;
		else if(descriptor_flags)r=fd_get_flags(received,descriptor_flags);
	}
	if(received>=0)fd_close(received);
	if(bus>=0)fd_close(bus);
	ipcbus_writer_fini(&writer);
	if(r){
		file_unref(result);
		return r;
	}
	*out=result;
	return 0;
}

static void heap_contract(mm_struct*mm){
	file*readonly=NULL;
	int status=0;
	check(!heap_call(PAGE_SIZE,O_RDONLY,&readonly,&status)&&!status&&readonly&&
		!(readonly->flags&FILE_WRITE),
		"heap Allocate publishes an FD with requested read-only access");
	dma_buf*target=NULL;
	check(readonly&&dma_buf_get_file(readonly,true,&target)==EACCES,
		"read-only heap allocation is refused as a DMA target");
	dma_buf_put(target);
	file_unref(readonly);
	file*held[32]={0};
	unsigned count=0;
	for(;count<ARRAY_SIZE(held);count++){
		status=0;
		int r=heap_call(DMA_HEAP_MAX_PAGES*PAGE_SIZE,O_RDWR,&held[count],&status);
		if(r||status)break;
	}
	check(status==-EDQUOT&&count>1,"heap cumulative quota stops repeated allocations");
	while(count)file_unref(held[--count]);
	file*oversized=NULL;
	status=0;
	size_t too_large=(size_t)PAGE_SIZE<<32;
	int oversized_result=heap_call_path("/kernel/memory/heaps/contiguous",
		too_large,O_RDWR,&oversized,&status);
	check(oversized_result==ENOMEM||status==-ENOMEM,
		"contiguous heap rejects an oversized request before order rounding");
	if(oversized)file_unref(oversized);
	file*limit=NULL;
	status=0;
	int limit_result=heap_call_path("/kernel/memory/heaps/contiguous",
		(size_t)(DMA_HEAP_MAX_PAGES+1)*PAGE_SIZE,O_RDWR,&limit,&status);
	check(limit_result==ENOMEM||status==-ENOMEM,
		"contiguous heap reports ENOMEM at its allocation limit");
	if(limit)file_unref(limit);
	file*invalid=NULL;
	status=0;
	int invalid_result=heap_call(PAGE_SIZE,O_CLOEXEC|4,&invalid,&status);
	check(invalid_result==EINVAL||status==-EINVAL,
		"heap Allocate rejects invalid descriptor flags with EINVAL");
	if(invalid)file_unref(invalid);
	uintn_t user_base=0x52000000;
	if(!mm_map_area(mm,user_base,2*PAGE_SIZE,PROT_READ|PROT_WRITE,
		MAP_PRIVATE|MAP_ANONYMOUS,NULL,0)){
		file*requested=NULL;
		uint32_t descriptor_flags=0;
		status=0;
		int user_result=heap_call_user(mm,user_base,PAGE_SIZE,
			O_RDONLY|O_CLOEXEC,&requested,&status,&descriptor_flags);
		check(!user_result&&!status&&requested&&
			(descriptor_flags&FD_CLOEXEC),
			"heap Allocate applies requested CLOEXEC to its reply FD");
		file_unref(requested);
		mm_unmap_area(mm,user_base,2*PAGE_SIZE);
	}else check(false,"map user heap flag fixture");
	size_t released=0;
	file*padded=NULL;
	int r=dma_heap_alloc_accounted(3*PAGE_SIZE,true,NULL,
		FILE_READ|FILE_WRITE,&released,charge_release,&padded);
	check(!r&&padded,"contiguous heap accepts a non-power-of-two allocation");
	if(padded)file_unref(padded);
	check(released==4*PAGE_SIZE,
		"contiguous heap charge includes the padding pages");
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
	int rofd=new_fd_access(true,owner,FILE_READ);
	dma_buf*b=NULL,*c=NULL;
	dma_buf_attachment*a=NULL;
	bool pending=true;
	uint64_t cookie=0;
	intn_t va=-1;
	if(!t||fd<0||cfd<0||rofd<0)goto out;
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
	dma_buf*unauthorized=NULL;
	check(dma_buf_get(rofd,true,&unauthorized)==EACCES&&
		syscall_dispatch(SYS_mmap,0,PAGE_SIZE,PROT_READ|PROT_WRITE,
			MAP_SHARED,rofd,0)<0,
		"read-only heap FD cannot be used as a DMA target or writable mapping");
	goto cleanup;
out:
	check(false,"allocate, duplicate, register and map shared storage");
cleanup:
	if(va>=0)mm_unmap_area(mm,va,PAGE_SIZE);
	if(fd>=0)fd_close(fd);
	if(dup>=0)fd_close(dup);
	if(cfd>=0)fd_close(cfd);
	if(rofd>=0)fd_close(rofd);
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
	dma_buf_access*w=NULL,*rd=NULL,*reuse=NULL,*timeout=NULL,*fail=NULL,*callbacks=NULL;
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
	dma_buf_access_ops transient=access_ops;
	if(!dma_buf_access_new(wa,true,NULL,0,&transient,&writer,&callbacks)){
		transient.start=replaced_start;
		transient.reset=replaced_reset;
		transient.isolate=replaced_isolate;
		check(!dma_buf_access_try_start(callbacks)&&writer.starts==1,
			"DMA access copies callbacks before the importer can tear them down");
		check(!dma_buf_access_cancel(callbacks,ETIMEDOUT)&&writer.resets==1,
			"DMA access cancellation uses the copied reset callback");
		dma_buf_access_put(callbacks);
		callbacks=NULL;
		writer.starts=writer.resets=writer.isolates=0;
	}else check(false,"create callback lifetime access");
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
	dma_buf_access_put(callbacks);
	file_unref(ready);
	file_unref(release);
	file_unref(timed);
	file_unref(error);
	dma_fence_put(&fence);
	media_buffers_free(t);
	dma_buf_detach(wa);
	dma_buf_detach(ra);
	dma_buf_put(b);
	check(writer.gets&&writer.gets==writer.puts&&reader.gets&&reader.gets==reader.puts,
		"importer references balance after deferred retirement");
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
		heap_contract(mm);
		current->files=old_files;
		current->mm=old_mm;
	}
	fdtable_unref(table);
	if(mm)mm_unref(mm);
	log_info("media buffer self test: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(media_buffers,"media-buffers","shared DMA buffers and retirement",selftest,SELFTEST_DEFAULT);
