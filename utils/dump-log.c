#include<err.h>
#include<errno.h>
#include<stdio.h>
#include<fcntl.h>
#include<unistd.h>
#include<getopt.h>
#include<string.h>
#include<stdlib.h>
#include<stdbool.h>
#include<limits.h>
#include<assert.h>
#include<sys/mman.h>
#include<sys/stat.h>
#include<inttypes.h>
#include<elf.h>
#include<efi/retained-diagnostic.h>

#define PAGE_SIZE_BITS 12
#define HAVE_uintn_t
#define HAVE_uint32_t
#define HAVE_uint64_t
#define UINTN_MAX UINTPTR_MAX
typedef uintptr_t uintn_t;
#include<defines.h>
#include<arch/arm/context.h>
#undef CTX_OFF_SP
#include<arch/arm64/context.h>
#include<kernel/task/context.h>

#define LOG_ITEM_MAGIC 0xea0a334e
struct file_info{
	const char*file;
	int fd;
	size_t size;
	union{
		void*mem;
		uint8_t*data;
	};
};
static struct kernel_info{
	enum mode{
		KERNEL_UNKNOWN=0,
		KERNEL_32,
		KERNEL_64,
	}mode;
	cpu_context ctx;
	bool have_ctx;
	uint64_t last_crash_pos;
	uint64_t cpu_arch_pos;
	uint64_t load_offset;
	uint64_t cpu_real_el_pos;
	uint64_t boot_status_pos;
	uint64_t log_items_pos;
	uint64_t image_virt_start_pos;
	uint64_t image_phy_start_pos;
	uint64_t kernel_start;
	uint64_t kernel_end;
	uint64_t heap_start_pos;
	uint64_t heap_end_pos;
	uint64_t kernel_size;
	uint64_t heap_size;
	uint64_t image_virt_start;
	uint64_t image_phy_start;
	uint64_t image_virt_end;
	uint64_t image_phy_end;
	uint64_t cpu_real_el;
	uint64_t boot_status;
	uint64_t log_items;
	uint64_t heap_start;
	uint64_t heap_end;
	char*buffer;
	size_t buff_size;
}kern;
static struct file_info elf={NULL,-1,0,{NULL}};
static struct file_info dump={NULL,-1,0,{NULL}};
static uint64_t dump_base;
static uint64_t retained_state_address;
static bool have_retained_state;
const char*size_units_ib[]={"B","KiB","MiB","GiB","TiB","PiB","EiB","ZiB","YiB",NULL};
#define readable_int(buf,val) readable_int_units(buf,sizeof(buff),val,size_units_ib,1024)

const char*readable_int_units(char*buf,size_t len,uint64_t val,const char**units,size_t blk){
	int unit=0;
	if(!buf||len<=0||!units)return NULL;
	memset(buf,0,len);
	if(val==0)return strncpy(buf,"0",len-1);
	while((val>=blk)&&units[unit+1])val/=blk,unit++;
	snprintf(buf,len-1,"%"PRIu64" %s",val,units[unit]);
	return buf;
}

static void close_file(struct file_info*info){
	if(info->mem&&info->mem!=MAP_FAILED&&info->size>0)
		munmap(info->mem,info->size);
	if(info->fd>=0)close(info->fd);
	info->fd=-1,info->file=NULL;
	info->size=0,info->mem=NULL;
}

static void load_file(const char*file,struct file_info*info){
	char buff[64];
	struct stat st;
	close_file(info);
	info->file=file;
	info->fd=open(file,O_RDONLY|O_CLOEXEC);
	if(info->fd<0)err(1,"open %s failed",file);
	if(fstat(info->fd,&st)!=0)err(1,"stat %s failed",file);
	if(!S_ISREG(st.st_mode))errx(1,"file %s is not regular file",file);
	if((info->size=st.st_size)<=0)errx(1,"file %s is empty",file);
	info->mem=mmap(NULL,info->size,PROT_READ,MAP_SHARED,info->fd,0);
	if(!info->mem||info->mem==MAP_FAILED)err(1,"mmap %s failed",file);
	printf(
		"Loaded file %s size %zu bytes (%s)\n",
		info->file,info->size,readable_int(buff,info->size)
	);
}

static bool read_phys(uint64_t address,void*output,size_t length){
	if(address<dump_base)return false;
	uint64_t offset=address-dump_base;
	if(offset>dump.size||length>dump.size-offset)return false;
	memcpy(output,dump.mem+offset,length);
	return true;
}

static void parse_retained(void){
	uint8_t head[EFI_RETAINED_STATE_HEAD_BYTES];
	if(!read_phys(retained_state_address,head,sizeof(head)))
		errx(3,"retained EFI state 0x%"PRIx64" is outside memory dump %s",
			retained_state_address,dump.file);
	uint32_t disabled=0,reason=0,phase=0;
	efi_retained_diagnostic diagnostic;
	memcpy(&disabled,head+EFI_RETAINED_STATE_DISABLED_OFFSET,sizeof(disabled));
	memcpy(&reason,head+EFI_RETAINED_STATE_REASON_OFFSET,sizeof(reason));
	memcpy(&phase,head+EFI_RETAINED_STATE_PHASE_OFFSET,sizeof(phase));
	memcpy(&diagnostic,head+EFI_RETAINED_STATE_DIAGNOSTIC_OFFSET,sizeof(diagnostic));
	printf(
		"Retained EFI state at 0x%"PRIx64": phase=%u disabled=%u reason=%u attempts=%u\n",
		retained_state_address,phase,disabled,reason,diagnostic.attempts
	);
	if(diagnostic.reason==EFI_RETAINED_REASON_RTCODE_RTDATA_OFFSET)
		printf(
			"WARN: EFI retained Runtime: RtCode/RtData virtual offset mismatch "
			"(code=0x%"PRIx64" dispatch=0x%"PRIx64" proposed_code=0x%"PRIx64" "
			"proposed_dispatch=0x%"PRIx64" attempts=%u)\n",
			diagnostic.code,diagnostic.dispatch,diagnostic.code_virtual,
			diagnostic.dispatch_virtual,diagnostic.attempts
		);
	else if(reason==EFI_RETAINED_REASON_RTCODE_RTDATA_OFFSET)
		printf("WARN: EFI retained Runtime: RtCode/RtData virtual offset mismatch (attempts=%u)\n",
			diagnostic.attempts);
	else if(diagnostic.reason==EFI_RETAINED_REASON_MAP_INVALID)
		printf("WARN: EFI retained Runtime: virtual map validation failed (attempts=%u)\n",
			diagnostic.attempts);
}

static void clean_up(void){
	close_file(&elf);
	close_file(&dump);
	if(kern.buffer)free(kern.buffer);
	memset(&kern,0,sizeof(kern));
}

static inline void kern_read_off(void*out,uint64_t off,uint64_t len,const char*name){
	if(off>=kern.kernel_start&&off+len<=kern.kernel_end)
		off-=kern.kernel_start;
	off+=kern.load_offset;
	if(off>=dump.size||off+len>=dump.size)errx(
		3,"read offset 0x%"PRIx64" (%s) "
		"size %"PRIu64" out of dump file %s",
		off,name?:"unknown",len,dump.file
	);
	memcpy(out,dump.mem+off,len);
}

static inline void kern_read_heap(void*out,uint64_t addr,uint64_t len,const char*name){
	uint64_t off;
	if(addr>=kern.image_virt_start&&addr+len<kern.image_virt_end){
		off=addr-kern.image_virt_start;
	}else if(addr>=kern.image_phy_start&&addr+len<kern.image_phy_end){
		off=addr-kern.image_phy_start;
	}else errx(
		3,"read address 0x%"PRIx64" (%s) "
		"size %"PRIu64" out of kernel",
		addr,name?:"unknown",len
	);
	kern_read_off(out,off,len,name);
}

#define kern_reads_off(w)\
	static inline __attribute__((unused)) \
	uint##w##_t kern_read##w##_off(uint64_t off,const char*name){\
		uint##w##_t val=0;\
		kern_read_off(&val,off,sizeof(val),name);\
		return val;\
	}\
	static inline __attribute__((unused)) \
	uint##w##_t kern_read##w##_heap(uint64_t addr,const char*name){\
		uint##w##_t val=0;\
		kern_read_heap(&val,addr,sizeof(val),name);\
		return val;\
	}

kern_reads_off(8)
kern_reads_off(16)
kern_reads_off(32)
kern_reads_off(64)

static inline uint64_t kern_ptr_size(void){
	switch(kern.mode){
		case KERNEL_32:return sizeof(uint32_t);
		case KERNEL_64:return sizeof(uint64_t);
		default:errx(3,"Unknown kernel mode");
	}
}

static inline uint64_t kern_readn_off(uint64_t off,const char*name){
	switch(kern.mode){
		case KERNEL_32:return kern_read32_off(off,name);
		case KERNEL_64:return kern_read64_off(off,name);
		default:errx(3,"Unknown kernel mode");
	}
}

static inline uint64_t kern_readn_heap(uint64_t addr,const char*name){
	switch(kern.mode){
		case KERNEL_32:return kern_read32_heap(addr,name);
		case KERNEL_64:return kern_read64_heap(addr,name);
		default:errx(3,"Unknown kernel mode");
	}
}

static void fill_symbol(const char*name,uint64_t val){
	if((strcmp(name,"cpu_arch"))==0)
		kern.cpu_arch_pos=val;
	if((strcmp(name,"last_crash"))==0)
		kern.last_crash_pos=val;
	if((strcmp(name,"image_phy_start"))==0)
		kern.image_phy_start_pos=val;
	if((strcmp(name,"image_virt_start"))==0)
		kern.image_virt_start_pos=val;
	if((strcmp(name,"boot_status"))==0)
		kern.boot_status_pos=val;
	if((strcmp(name,"cpu_real_el"))==0)
		kern.cpu_real_el_pos=val;
	if((strcmp(name,"log_items"))==0)
		kern.log_items_pos=val;
	if((strcmp(name,"setupheap_end"))==0)
		kern.heap_end_pos=val;
	if((strcmp(name,"setupheap_start"))==0)
		kern.heap_start_pos=val;
	if((strcmp(name,"kernel_end"))==0)
		kern.kernel_end=val;
	if((strcmp(name,"kernel_start"))==0)
		kern.kernel_start=val;
}

static void done_fill_symbol(void){
	char buff[64];
	if(kern.image_phy_start_pos<=0)
		errx(2,"ELF %s symbol image_phy_start not found",elf.file);
	if(kern.image_virt_start_pos<=0)
		errx(2,"ELF %s symbol image_virt_start not found",elf.file);
	if(kern.heap_start_pos<=0)
		errx(2,"ELF %s symbol setupheap_start not found",elf.file);
	if(kern.heap_end_pos<=0)
		errx(2,"ELF %s symbol setupheap_end not found",elf.file);
	if(kern.log_items_pos<=0)
		errx(2,"ELF %s symbol log_items not found",elf.file);
	if(kern.heap_start_pos>=kern.heap_end_pos||kern.heap_end_pos>kern.kernel_end)
		errx(2,"ELF %s invalid heap range",elf.file);
	kern.heap_size=kern.heap_end_pos-kern.heap_start_pos;
	kern.kernel_size=kern.kernel_end-kern.kernel_start;
	printf("Kernel heap size: %zu bytes / %s\n",kern.heap_size,readable_int(buff,kern.heap_size));
	printf("Kernel image size: %zu bytes / %s\n",kern.kernel_size,readable_int(buff,kern.kernel_size));
}

static void parse_elf32(void){
	size_t cnt;
	Elf32_Sym*sym;
	Elf32_Shdr*sh;
	Elf32_Shdr*symtab=NULL;
	Elf32_Shdr*strtab=NULL;
	Elf32_Ehdr*hdr=elf.mem;
	const char*str;
	puts("Found 32-bit kernel");
	kern.mode=KERNEL_32;
	if(elf.size<=sizeof(Elf32_Ehdr))
		errx(2,"ELF32 %s too short",elf.file);
	if(hdr->e_version!=EV_CURRENT)
		errx(2,"Unknown ELF32 %s version: 0x%02x",elf.file,hdr->e_version);
	if(hdr->e_shentsize!=sizeof(Elf32_Shdr))
		errx(2,"ELF64 %s section header size invalid",elf.file);
	if(hdr->e_shoff+hdr->e_shnum*sizeof(Elf32_Shdr)>elf.size)
		errx(2,"ELF32 %s section header out of file",elf.file);
	sh=elf.mem+hdr->e_shoff;
	printf("ELF32 have %u sections\n",hdr->e_shnum);
	for(size_t i=0;i<hdr->e_shnum;i++)
		if(sh[i].sh_type==SHT_SYMTAB&&!symtab)symtab=&sh[i];
	if(!symtab)errx(2,"ELF32 %s symbol table not found",elf.file);
	if(symtab->sh_link>=hdr->e_shnum)
		errx(2,"ELF32 %s invalid linked string table",elf.file);
	strtab=&sh[symtab->sh_link];
	if(strtab->sh_type!=SHT_STRTAB)
		errx(2,"ELF32 %s linked not a string table",elf.file);
	if(symtab->sh_offset+symtab->sh_size>elf.size)
		errx(2,"ELF32 %s symbol table out of file",elf.file);
	if(strtab->sh_offset+strtab->sh_size>elf.size)
		errx(2,"ELF32 %s string table out of file",elf.file);
	if(symtab->sh_entsize!=sizeof(Elf32_Sym))
		errx(2,"ELF64 %s symbol table size invalid",elf.file);
	sym=elf.mem+symtab->sh_offset,str=elf.mem+strtab->sh_offset;
	cnt=symtab->sh_size/symtab->sh_entsize;
	printf("ELF32 have %zu symbols\n",cnt);
	for(size_t i=0;i<cnt;i++){
		if(sym[i].st_name<=0)continue;
		if(sym[i].st_name>=strtab->sh_offset)continue;
		fill_symbol(str+sym[i].st_name,sym[i].st_value);
	}
	done_fill_symbol();
}

static void parse_elf64(void){
	size_t cnt;
	Elf64_Sym*sym;
	Elf64_Shdr*sh;
	Elf64_Shdr*symtab=NULL;
	Elf64_Shdr*strtab=NULL;
	Elf64_Ehdr*hdr=elf.mem;
	const char*str;
	puts("Found 64-bit kernel");
	kern.mode=KERNEL_64;
	if(elf.size<=sizeof(Elf64_Ehdr))
		errx(2,"ELF64 %s too short",elf.file);
	if(hdr->e_version!=EV_CURRENT)
		errx(2,"Unknown ELF64 %s version: 0x%02x",elf.file,hdr->e_version);
	if(hdr->e_shentsize!=sizeof(Elf64_Shdr))
		errx(2,"ELF64 %s section header size invalid",elf.file);
	if(hdr->e_shoff+hdr->e_shnum*sizeof(Elf64_Shdr)>elf.size)
		errx(2,"ELF64 %s section header out of file",elf.file);
	sh=elf.mem+hdr->e_shoff;
	printf("ELF64 have %u sections\n",hdr->e_shnum);
	for(size_t i=0;i<hdr->e_shnum;i++)
		if(sh[i].sh_type==SHT_SYMTAB&&!symtab)symtab=&sh[i];
	if(!symtab)errx(2,"ELF64 %s symbol table not found",elf.file);
	if(symtab->sh_link>=hdr->e_shnum)
		errx(2,"ELF64 %s invalid linked string table",elf.file);
	strtab=&sh[symtab->sh_link];
	if(strtab->sh_type!=SHT_STRTAB)
		errx(2,"ELF64 %s linked not a string table",elf.file);
	if(symtab->sh_offset+symtab->sh_size>elf.size)
		errx(2,"ELF64 %s symbol table out of file",elf.file);
	if(strtab->sh_offset+strtab->sh_size>elf.size)
		errx(2,"ELF64 %s string table out of file",elf.file);
	if(symtab->sh_entsize!=sizeof(Elf64_Sym))
		errx(2,"ELF64 %s symbol table size invalid",elf.file);
	sym=elf.mem+symtab->sh_offset,str=elf.mem+strtab->sh_offset;
	cnt=symtab->sh_size/symtab->sh_entsize;
	printf("ELF64 have %zu symbols\n",cnt);
	for(size_t i=0;i<cnt;i++){
		if(sym[i].st_name<=0)continue;
		if(sym[i].st_name>=strtab->sh_offset)continue;
		fill_symbol(str+sym[i].st_name,sym[i].st_value);
	}
	done_fill_symbol();
}

static void parse_elf(void){
	if(elf.size<=EI_NIDENT)errx(
		2,"ELF %s too short",elf.file
	);
	if(memcmp(elf.mem,ELFMAG,SELFMAG)!=0)errx(
		2,"Bad ELF %s magic",elf.file
	);
	if(elf.data[EI_VERSION]!=EV_CURRENT)errx(
		2,"Unknown ELF %s version: 0x%02x",
		elf.file,elf.data[EI_VERSION]
	);
	switch(elf.data[EI_CLASS]){
		case ELFCLASS32:parse_elf32();return;
		case ELFCLASS64:parse_elf64();return;
		default:errx(
			2,"Unknown ELF %s class: 0x%02x",
			elf.file,elf.data[EI_CLASS]
		);
	}
}

static void print_item(uint64_t item){
	if(item==0)return;
	uint8_t level,flushed;
	uint32_t magic,res;
	uint64_t off=item,sec,usec,length,bt;
	size_t log=24+kern_ptr_size()*2,size;
	magic   = kern_read32_heap(off, "log_item->magic"),     off+=4;
	res     = kern_read32_heap(off, "log_item->reserved"),  off+=3;
	level   = kern_read8_heap(off,  "log_item->level"),     off+=1;
	sec     = kern_read64_heap(off, "log_item->time.sec"),  off+=8;
	usec    = kern_read64_heap(off, "log_item->time.usec"), off+=8;
	bt      = kern_readn_heap(off,  "log_item->backtrace"), off+=kern_ptr_size();
	length  = kern_readn_heap(off,  "log_item->length"),    off+=kern_ptr_size();
	if(magic!=LOG_ITEM_MAGIC){warnx("log item magic mismatch, skip");return;}
	if(length<=log){warnx("log item to small, skip");return;}
	size=length-log;
	if(kern.buff_size<=size+1||!kern.buffer){
		if(kern.buffer)free(kern.buffer);
		if(!(kern.buffer=malloc(size+1)))return;
		kern.buff_size=size+1;
	}
	memset(kern.buffer,0,size+1);
	kern_read_heap(kern.buffer,off,size,"log_item->string");
	(void)level;(void)flushed;(void)res;(void)bt;
	printf(
		"[%5"PRIu64".%06"PRIu64"] %s\n",
		sec,usec,kern.buffer
	);
}

static void parse_item(uint64_t item){
	if(item==0)return;
	print_item(kern_readn_heap(item+kern_ptr_size()*2,"list->data"));
	parse_item(kern_readn_heap(item+kern_ptr_size(),"list->next"));
}

static void parse_items(void){
	uint64_t x,items=kern.log_items;
	while(items!=0&&(x=kern_readn_heap(items,"list->prev"))!=0)items=x;
	if(items!=0){
		puts("-------- Start of dump log records --------");
		parse_item(items);
		puts("--------- End of dump log records ---------");
	}else warnx("no any log records found");
}

static void parse_dump(void){
	kern.image_virt_start=kern_readn_off(kern.image_virt_start_pos,"image_virt_start");
	kern.image_phy_start=kern_readn_off(kern.image_phy_start_pos,"image_phy_start");
	kern.boot_status=kern_readn_off(kern.boot_status_pos,"boot_status");
	kern.cpu_real_el=kern_readn_off(kern.cpu_real_el_pos,"cpu_real_el");
	kern.log_items=kern_readn_off(kern.log_items_pos,"log_items");
	kern.image_virt_end=kern.image_virt_start+kern.kernel_size;
	kern.image_phy_end=kern.image_phy_start+kern.kernel_size;
	kern.heap_start=kern.image_virt_start+kern.heap_start_pos;
	kern.heap_end=kern.image_virt_start+kern.heap_end_pos;
	printf("Kernel boot EL: 0x%"PRIx64"\n",kern.cpu_real_el);
	printf("Kernel boot status: 0x%"PRIx64"\n",kern.boot_status);
	printf("Kernel run at virtual 0x%"PRIx64"\n",kern.image_virt_start);
	printf("Kernel run at physical 0x%"PRIx64"\n",kern.image_phy_start);
	printf("Kernel heap at 0x%"PRIx64" - 0x%"PRIx64"\n",kern.heap_start,kern.heap_end);
	if(kern.kernel_size>dump.size)warnx("Dump file small than kernel image size");
	printf("log_items = 0x%"PRIx64"\n",kern.log_items);
	if(kern.image_virt_start==0&&kern.log_items==0){
		if(kern.image_phy_start==0)
			warnx("kernel does not run?");
		else warnx("kernel crash before mmu setup?");
	}
}

static void print_crash_arm64(cpu_context_arm64*ctx){
	puts("Found crash context for ARM64");
	(void)ctx;
}

static void parse_crash(void){
	cpu_architecture arch;
	if(kern.cpu_arch_pos<=0)return;
	if(kern.last_crash_pos<=0)return;
	kern_read_off(&kern.ctx,kern.last_crash_pos,sizeof(kern.ctx),"last_crash");
	kern_read_off(&arch,kern.cpu_arch_pos,sizeof(arch),"cpu_arch");
	if(kern.ctx.arch!=arch)return;
	switch(kern.ctx.arch){
		case ARCH_ARM64:
			if(kern.ctx.size!=sizeof(cpu_context_arm64))return;
			print_crash_arm64(&kern.ctx.arm64);
			kern.have_ctx=true;
		break;
		default:return;
	}
}

struct elf_prstatus_aarch64{
	int si_signo,si_code,si_errno;
	short pr_cursig;
	unsigned long pr_sigpend,pr_sighold;
	pid_t pr_pid,pr_ppid,pr_pgrp,pr_sid;
	struct timeval pr_utime,pr_stime,pr_cutime,pr_cstime;
	struct{
		uint64_t regs[31];
		uint64_t sp;
		uint64_t pc;
		uint64_t pstate;
	}pr_reg;
	int pr_fpvalid;
};
static_assert(sizeof(struct elf_prstatus_aarch64)==0x188,"struct elf_prstatus_aarch64 size mismatch");
struct elf_fpregset_aarch64{
	uint64_t vregs[64];
	uint64_t fpsr;
	uint64_t fpcr;
};
static_assert(sizeof(struct elf_fpregset_aarch64)==0x210,"struct elf_fpregset_aarch64 size mismatch");
struct elf_prpsinfo{
	char pr_state;
	char pr_sname;
	char pr_zomb;
	char pr_nice;
	uint64_t pr_flag;
	uid_t pr_uid;
	gid_t pr_gid;
	pid_t pr_pid,pr_ppid,pr_pgrp,pr_sid;
	char pr_fname[16];
	char pr_psargs[80];
};
static_assert(sizeof(struct elf_prpsinfo)==0x88,"struct elf_prpsinfo size mismatch");

static void write_note64(
	int fd,size_t off,size_t*i,
	const char*name,
	Elf64_Word type,
	void*desc,size_t desc_len
){
	Elf64_Nhdr nhdr;
	lseek(fd,off+*i,SEEK_SET);
	memset(&nhdr,0,sizeof(nhdr));
	nhdr.n_namesz=strlen(name)+1;
	nhdr.n_descsz=desc_len;
	nhdr.n_type=type;
	write(fd,&nhdr,sizeof(nhdr));
	*i+=sizeof(nhdr);
	lseek(fd,off+*i,SEEK_SET);
	write(fd,name,nhdr.n_namesz);
	*i=round_up(*i+nhdr.n_namesz,4);
	lseek(fd,off+*i,SEEK_SET);
	write(fd,desc,nhdr.n_descsz);
	*i=round_up(*i+nhdr.n_descsz,4);
}

static void write_prpsinfo64(int fd,size_t off,size_t*i){
	struct elf_prpsinfo prpsinfo;
	memset(&prpsinfo,0,sizeof(prpsinfo));
	prpsinfo.pr_sname='R';
	strcpy(prpsinfo.pr_fname,"kernel");
	write_note64(
		fd,off,i,"CORE",NT_PRPSINFO,
		&prpsinfo,sizeof(prpsinfo)
	);
}

static void write_regs_arm64(int fd,size_t off,size_t*i){
	struct elf_prstatus_aarch64 prstatus;
	struct elf_fpregset_aarch64 fpregset;
	memset(&prstatus,0,sizeof(prstatus));
	memcpy(prstatus.pr_reg.regs,kern.ctx.arm64.gregs,sizeof(prstatus.pr_reg.regs));
	prstatus.pr_reg.sp=kern.ctx.arm64.sp;
	prstatus.pr_reg.pc=kern.ctx.arm64.elr;
	write_note64(fd,off,i,"CORE",NT_PRSTATUS,&prstatus,sizeof(prstatus));
	memset(&fpregset,0,sizeof(fpregset));
	memcpy(fpregset.vregs,kern.ctx.arm64.vregs,sizeof(fpregset.vregs));
	fpregset.fpsr=kern.ctx.arm64.fpsr;
	write_note64(fd,off,i,"CORE",NT_FPREGSET,&fpregset,sizeof(fpregset));
}

static void write_regs64(int fd,size_t off,size_t*i){
	if(!kern.have_ctx)return;
	switch(kern.ctx.arch){
		case ARCH_ARM64:write_regs_arm64(fd,off,i);break;
		default:return;
	}
}

static void write_core64(int fd){
	size_t len=0;
	Elf64_Phdr phdr[2];
	Elf64_Ehdr hdr,*e_hdr=elf.mem;
	memset(phdr,0,sizeof(phdr));
	memset(&hdr,0,sizeof(hdr));

	memcpy(hdr.e_ident,ELFMAG,SELFMAG);
	hdr.e_ident[EI_CLASS]=e_hdr->e_ident[EI_CLASS];
	hdr.e_ident[EI_DATA]=e_hdr->e_ident[EI_DATA];
	hdr.e_ident[EI_VERSION]=EV_CURRENT;
	hdr.e_ident[EI_OSABI]=ELFOSABI_NONE;
	hdr.e_type=ET_CORE;
	hdr.e_phoff=sizeof(hdr);
	hdr.e_phentsize=sizeof(Elf64_Phdr);
	hdr.e_phnum=sizeof(phdr)/hdr.e_phentsize;
	hdr.e_machine=e_hdr->e_machine;
	hdr.e_version=e_hdr->e_version;
	write(fd,&hdr,sizeof(hdr));

	phdr[0].p_type=PT_NOTE;
	phdr[0].p_offset=round_up(sizeof(hdr)+sizeof(phdr),PAGE_SIZE);
	write_prpsinfo64(fd,phdr[0].p_offset,&len);
	write_regs64(fd,phdr[0].p_offset,&len);
	phdr[0].p_memsz=len,phdr[0].p_filesz=len;

	phdr[1].p_offset=round_up(phdr[0].p_offset+len,PAGE_SIZE);
	phdr[1].p_type=PT_LOAD;
	phdr[1].p_flags=PF_R|PF_W|PF_X;
	phdr[1].p_vaddr=kern.image_virt_start-kern.load_offset;
	phdr[1].p_paddr=kern.image_phy_start-kern.load_offset;
	phdr[1].p_filesz=dump.size;
	phdr[1].p_memsz=dump.size;
	lseek(fd,phdr[1].p_offset,SEEK_SET);
	write(fd,dump.mem,dump.size);

	lseek(fd,hdr.e_phoff,SEEK_SET);
	write(fd,phdr,sizeof(phdr));
}

static void write_core(const char*file_core){
	int fd;
	if((fd=open(file_core,O_WRONLY|O_TRUNC|O_CREAT,0644))<0)
		err(1,"open core file %s failed",file_core);
	switch(kern.mode){
		case KERNEL_64:write_core64(fd);break;
		default:err(1,"unsupported class for write core");
	}
	close(fd);
	printf("wrote core file %s\n",file_core);
}

static int usage(int err){
	printf(
		"Usage: dump-log -e <kernel.elf> -m <dump-file>\n"
		"Read kernel log from memory dump file\n"
		"Options:\n"
		"\t-e, --elf <ELF>        Kernel ELF with debugging info and symbol table\n"
		"\t-m, --memory <MEM>     Memory dump file from target device\n"
		"\t-o, --offset <OFFSET>  Kernel load address offset to dump file (Default: 0)\n"
		"\t-r, --retained <ADDR>  Retained EFI state physical address in the dump\n"
		"\t-b, --base <ADDR>      Physical address of dump byte 0 (Default: 0)\n"
		"\t-c, --core <CORE>      Convert memory dump to core file\n"
		"\t-h, --help             Show this help\n"
		"Example:\n"
		"\t$ fastboot boot ./kernel\n"
		"\t// kernel loaded to 0x80008000 and executed\n"
		"\t$ fastboot oem read-memory 0x80008000 $(stat -c %%s ./kernel)\n"
		"\t$ fastboot get_staged ./kernel-memory\n"
		"\t$ ./utils/dump-log -e ./kernel.elf -m ./kernel-memory\n"
	);
	return err;
}

static struct option lopts[]={
	{"elf",    required_argument, NULL, 'e'},
	{"memory", required_argument, NULL, 'm'},
	{"offset", required_argument, NULL, 'o'},
	{"retained", required_argument, NULL, 'r'},
	{"base",   required_argument, NULL, 'b'},
	{"core",   required_argument, NULL, 'c'},
	{"help",   no_argument,       NULL, 'h'},
	{NULL, 0, NULL, 0}
};

int main(int argc,char**argv){
	int o;
	char*end=NULL;
	const char*file_elf=NULL,*file_mem=NULL,*file_core=NULL;
	uint64_t retained_address=0,base_address=0;
	bool retained_given=false,base_given=false;
	memset(&kern,0,sizeof(kern));
	while((o=getopt_long(argc,argv,"e:m:o:r:b:c:h",lopts,NULL))>0)switch(o){
		case 'e':
			if(file_elf)goto conflicts;
			else file_elf=optarg;
		break;
		case 'm':
			if(file_mem)goto conflicts;
			else file_mem=optarg;
		break;
		case 'c':
			if(file_core)goto conflicts;
			else file_core=optarg;
		break;
		case 'o':
			end=NULL,errno=0;
			kern.load_offset=strtoll(optarg,&end,0);
			if(errno!=0||end==optarg||*end)return usage(1);
		break;
		case 'r':
			if(retained_given)goto conflicts;
			end=NULL,errno=0;
			retained_address=strtoull(optarg,&end,0);
			if(errno!=0||end==optarg||*end)return usage(1);
			retained_given=true;
		break;
		case 'b':
			if(base_given)goto conflicts;
			end=NULL,errno=0;
			base_address=strtoull(optarg,&end,0);
			if(errno!=0||end==optarg||*end)return usage(1);
			base_given=true;
		break;
		case 'h':return usage(0);
		default:return usage(1);
	}
	if(!file_mem||(!file_elf&&!retained_given))return usage(1);
	if(file_core&&!file_elf)return usage(1);
	atexit(clean_up);
	load_file(file_mem,&dump);
	dump_base=base_address;
	retained_state_address=retained_address;
	have_retained_state=retained_given;
	if(file_elf){
		load_file(file_elf,&elf);
		parse_elf();
		parse_dump();
		parse_items();
		parse_crash();
	}
	if(have_retained_state)parse_retained();
	if(file_core)write_core(file_core);
	(void)file_core;
	(void)write_core;
	return 0;
	conflicts:errx(1,"conflict option: %c",o);
}
