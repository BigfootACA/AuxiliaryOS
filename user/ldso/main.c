/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"ldso.h"

/* The kernel clears the startup argument register; recover the initial SP. */
#if defined(__aarch64__)
__asm__(
".text\n"
".global ldso_entry\n"
".type ldso_entry,@function\n"
"ldso_entry:\n"
"\tmov x0, sp\n"
"\tb ldso_start\n"
".size ldso_entry,.-ldso_entry\n"
);
#elif defined(__arm__)
__asm__(
".text\n"
".global ldso_entry\n"
".type ldso_entry,%function\n"
"ldso_entry:\n"
"\tmov r0, sp\n"
"\tldr r12, =ldso_start\n"
"\tbx r12\n"
".size ldso_entry,.-ldso_entry\n"
);
#elif defined(__x86_64__)
__asm__(
".text\n"
".global ldso_entry\n"
".type ldso_entry,@function\n"
"ldso_entry:\n"
"\tmov %rsp, %rdi\n"
"\tjmp ldso_start\n"
".size ldso_entry,.-ldso_entry\n"
);
#elif defined(__riscv)
__asm__(
".text\n"
".globl ldso_entry\n"
".type ldso_entry,@function\n"
"ldso_entry:\n"
"\tmv a0, sp\n"
"\ttail ldso_start\n"
".size ldso_entry,.-ldso_entry\n"
);
#endif

extern ldso_module ldso_mods[LDSO_MAX_MODULES];
extern size_t ldso_mod_count;

static uintn_t aux_get(uintn_t*auxv,uintn_t key){
	size_t i;
	for(i=0;;i+=2){
		if(auxv[i]==AT_NULL)return 0;
		if(auxv[i]==key)return auxv[i+1];
	}
}

static uintn_t*find_auxv(uintn_t*sp){
	uintn_t argc=sp[0];
	uintn_t*p=sp+1+argc+1;
	while(*p)p++;
	return p+1;
}

static uintn_t compute_main_bias(uintn_t at_phdr,uintn_t at_phnum){
	Elf_Phdr*ph=(Elf_Phdr*)(uintptr_t)at_phdr;
	size_t i;
	for(i=0;i<at_phnum;i++)
		if(ph[i].p_type==PT_PHDR)
			return at_phdr-(uintn_t)ph[i].p_vaddr;
	for(i=0;i<at_phnum;i++){
		Elf_Ehdr*hdr;
		uintn_t bias;
		if(ph[i].p_type!=PT_LOAD||ph[i].p_offset!=0)continue;
		bias=at_phdr-(uintn_t)ph[i].p_vaddr;
		hdr=(Elf_Ehdr*)(uintptr_t)(bias+(uintn_t)ph[i].p_vaddr);
		if(ldso_check_eh(hdr)==0&&
			bias+(uintn_t)ph[i].p_vaddr+(uintn_t)hdr->e_phoff-
				(uintn_t)ph[i].p_offset==at_phdr)
			return bias;
	}
	return 0;
}

static Elf_Addr find_main_dynamic(
	uintn_t bias,uintn_t at_phdr,uintn_t at_phnum,uintn_t*end
){
	Elf_Phdr*ph=(Elf_Phdr*)(uintptr_t)at_phdr;
	size_t i;
	for(i=0;i<at_phnum;i++)
		if(ph[i].p_type==PT_DYNAMIC){
			if(ph[i].p_vaddr+ph[i].p_memsz<ph[i].p_vaddr)return 0;
			*end=bias+(Elf_Addr)ph[i].p_vaddr+(Elf_Addr)ph[i].p_memsz;
			return bias+(Elf_Addr)ph[i].p_vaddr;
		}
	return 0;
}

/*
 * Protected code reads the guard from libc (or the program's copy of it), so
 * give it its value before any library's constructors run.
 */
static void set_stack_guard(uintn_t*auxv){
	const void*random=(const void*)(uintptr_t)aux_get(auxv,AT_RANDOM);
	ldso_module*owner;
	Elf_Sym*symbol;
	uintn_t value;
	if(!random||!ldso_lookup_global("__stack_chk_guard",&owner,&symbol))return;
	ldso_memcpy(&value,random,sizeof(value));
	value&=~(uintn_t)0xff;
	ldso_memcpy((void*)(uintptr_t)(owner->base+(uintn_t)symbol->st_value),&value,sizeof(value));
}

int ldso_main(void*sp_arg){
	uintn_t*sp=(uintn_t*)sp_arg;
	uintn_t*auxv;
	uintn_t at_phdr,at_phnum,at_entry;
	char message[LDSO_ERROR_MAX];
	ldso_module*main_mod;
	ldso_load_context context;
	size_t i;
	void(*entry)(void*);

	ldso_rt_init(sp_arg);
	auxv=find_auxv(sp);
	at_phdr=aux_get(auxv,AT_PHDR);
	at_phnum=aux_get(auxv,AT_PHNUM);
	at_entry=aux_get(auxv,AT_ENTRY);
	if(!at_phdr||!at_phnum||!at_entry){
		ldso_write_err("ld.so: missing auxv\n");
		ldso_exit(127);
	}

	main_mod=&ldso_mods[0];
	ldso_memset(main_mod,0,sizeof(*main_mod));
	main_mod->used=true;
	main_mod->executable=true;
	main_mod->order=ldso_order_next();
	ldso_strlcpy(main_mod->name_buf,ldso_program,sizeof(main_mod->name_buf));
	main_mod->name=main_mod->name_buf;
	main_mod->soname=main_mod->soname_buf;
	main_mod->base=compute_main_bias(at_phdr,at_phnum);
	main_mod->dynamic=find_main_dynamic(
		main_mod->base,at_phdr,at_phnum,&main_mod->dynamic_end
	);
	main_mod->phdr=at_phdr;
	main_mod->phnum=at_phnum;
	{
		Elf_Phdr*ph=(Elf_Phdr*)(uintptr_t)at_phdr;
		for(i=0;i<at_phnum;i++){
			if(ph[i].p_type!=PT_LOAD||!ph[i].p_memsz)continue;
			if(main_mod->segment_count>=LDSO_MAX_SEGMENTS||
				ph[i].p_memsz>~(uintn_t)0-(uintn_t)ph[i].p_vaddr){
				ldso_write_err("ld.so: invalid main program headers\n");
				ldso_exit(127);
			}
			main_mod->segments[main_mod->segment_count].vaddr=ph[i].p_vaddr;
			main_mod->segments[main_mod->segment_count].memsz=ph[i].p_memsz;
			main_mod->segments[main_mod->segment_count].offset=ph[i].p_offset;
			main_mod->segments[main_mod->segment_count].filesz=ph[i].p_filesz;
			main_mod->segments[main_mod->segment_count].flags=ph[i].p_flags;
			main_mod->segment_count++;
		}
	}
	main_mod->refcount=1;
	main_mod->global=true;
	main_mod->nodelete=true;
	ldso_mod_count=1;
	if(!main_mod->dynamic){
		ldso_write_err("ld.so: main has no PT_DYNAMIC\n");
		ldso_exit(127);
	}
	if(ldso_parse_dynamic(main_mod)!=0){
		ldso_write_err("ld.so: cannot parse main dynamic section\n");
		ldso_exit(127);
	}
	ldso_load_context_init(&context);
	if(ldso_load_dependencies(main_mod,&context)!=0){
		(void)ldso_error_copy(message,sizeof(message));
		ldso_write_err("ld.so: cannot load main dependencies: ");
		ldso_write_err(message);
		ldso_write_err("\n");
		ldso_load_rollback(&context);
		ldso_exit(127);
	}
	for(i=0;i<context.new_count;i++){
		context.new_mods[i]->global=true;
		context.new_mods[i]->nodelete=true;
	}

	if(ldso_relocate_tree(&context)!=0){
		(void)ldso_error_copy(message,sizeof(message));
		ldso_write_err("ld.so: cannot relocate dependencies: ");
		ldso_write_err(message);
		ldso_write_err("\n");
		ldso_exit(127);
	}
	if(ldso_relocate(main_mod)!=0){
		(void)ldso_error_copy(message,sizeof(message));
		ldso_write_err("ld.so: cannot relocate main program: ");
		ldso_write_err(message);
		ldso_write_err("\n");
		ldso_exit(127);
	}

	set_stack_guard(auxv);
	ldso_init_tree(&context);
	ldso_run_init(main_mod);

	entry=(void(*)(void*))at_entry;
	entry(sp_arg);
	ldso_exit(0);
	return 0;
}

#if defined(__aarch64__)
/* The kernel zeroes EL0 registers; the initial stack pointer carries argc. */
__asm__(
	".global ldso_start\n"
	".type ldso_start, %function\n"
	"ldso_start:\n"
	"mov x0, sp\n"
	"b ldso_main\n"
	".size ldso_start, .-ldso_start\n"
);
#elif defined(__x86_64__)
__attribute__((force_align_arg_pointer))
void ldso_start(void*sp){
	ldso_main(sp);
}
#else
void ldso_start(void*sp){
	ldso_main(sp);
}
#endif
