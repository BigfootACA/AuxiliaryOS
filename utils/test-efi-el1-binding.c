#define KERNEL_UEFI_ARM64_EL1_PRIVATE_H
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<errno.h>
#include<stdio.h>

#define MIN(a,b) ((a)<(b)?(a):(b))
#define container_of(p,t,m) ((t*)((char*)(p)-offsetof(t,m)))
#define EPRET(e) do{errno=(e);return NULL;}while(0)
#define zalloc(n) calloc(1,(n))
#define VIRT_USER_START 0
#define VIRT_USER_END 1
#define ARM64_NATIVE_MAX_VCPUS 64
#define EFI_SUCCESS 0
#define EFI_EXECUTION_NATIVE 2

typedef uintptr_t uintn_t;
typedef enum { VIRT_ENGINE_AUTO, VIRT_ENGINE_ARM64_NVHE, VIRT_ENGINE_ARM64_VHE } virt_engine_kind;
typedef struct { virt_engine_kind kind; unsigned max_ipa_bits; } virt_engine_info;
typedef struct { int unused; } virt_vm,virt_vcpu,virt_identity_memory,mm_invalidation,spinlock,arm64_guest_machine;
typedef struct mm_notifier mm_notifier;
typedef struct { int(*start)(mm_notifier*,const mm_invalidation*); void(*end)(mm_notifier*,const mm_invalidation*); } mm_notifier_ops;
struct mm_notifier { const mm_notifier_ops*ops; void*private; uint64_t start,end; };
typedef struct efi_domain_attachment efi_domain_attachment;
struct efi_domain_attachment { const void*key; void(*release)(efi_domain_attachment*); };
typedef struct { virt_engine_kind engine; void*physical_mm; void*mm; int lifecycle_lock; int execution; } efi_domain;
typedef struct {
	efi_domain_attachment attachment;
	virt_vm*vm;
	virt_identity_memory*memory;
	mm_notifier firmware_mappings;
	spinlock ids_lock;
	uint64_t ids[1];
} efi_el1_domain;
typedef struct { efi_el1_domain*domain; virt_vcpu*vcpu; arm64_guest_machine*guest; unsigned id; bool native; } efi_el1_thread;
typedef struct { efi_domain*domain; efi_el1_thread*el1; } efi_execution;

static virt_engine_kind queried;
static virt_vm test_vm;
static virt_identity_memory test_memory;
static int virt_engine_query(virt_engine_kind kind,virt_engine_info*info){queried=kind;*info=(virt_engine_info){VIRT_ENGINE_ARM64_VHE,48};return 0;}
static virt_vm*virt_vm_create(virt_engine_kind kind,unsigned bits){return kind==VIRT_ENGINE_ARM64_VHE&&bits==48?&test_vm:NULL;}
static int virt_vm_get_info(virt_vm*vm,virt_engine_info*info){(void)vm;*info=(virt_engine_info){VIRT_ENGINE_ARM64_VHE,48};return 0;}
static int virt_vm_invalidate_start(virt_vm*vm){(void)vm;return 0;}
static void virt_vm_invalidate_end(virt_vm*vm){(void)vm;}
static void virt_vm_unref(virt_vm*vm){(void)vm;}
static virt_identity_memory*virt_identity_memory_create(void*mm,virt_vm*vm){(void)mm;(void)vm;return &test_memory;}
static void virt_identity_memory_destroy(virt_identity_memory*memory){(void)memory;}
static int mm_notifier_register(void*mm,mm_notifier*notifier){(void)mm;(void)notifier;return 0;}
static void mm_notifier_unregister(mm_notifier*notifier){(void)notifier;}
static efi_domain_attachment*efi_domain_attachment_find(efi_domain*owner,const void*key){(void)owner;(void)key;return NULL;}
static int efi_domain_attachment_install(efi_domain*owner,efi_domain_attachment*attachment){(void)owner;(void)attachment;return 0;}
static void spinlock_init(spinlock*lock){(void)lock;}
static uintn_t spinlock_lock_irqsave(spinlock*lock){(void)lock;return 0;}
static void spinlock_unlock_irqrestore(spinlock*lock,uintn_t flags){(void)lock;(void)flags;}
static void mutex_lock_uninterruptible(int*lock){(void)lock;}
static void mutex_unlock(int*lock){(void)lock;}
static bool efi_execution_el1(int execution){return execution!=0;}
static int efi_native_prepare(efi_domain*domain){(void)domain;return 0;}
static virt_vcpu*virt_vcpu_create(virt_vm*vm,unsigned id){(void)vm;(void)id;return NULL;}
static void virt_vcpu_unref(virt_vcpu*vcpu){(void)vcpu;}
static void efi_el1_release_lease(efi_el1_thread*thread){(void)thread;}
static void arm64_guest_machine_destroy(arm64_guest_machine*machine){(void)machine;}

#ifdef EFI_BINDING_TEST_AUTO
#define virt_engine_query(kind,info) virt_engine_query(VIRT_ENGINE_AUTO,info)
#endif
#include"../kernel/uefi/execution/arm64/el1-domain.c"

int main(void){
	efi_domain owner={.engine=VIRT_ENGINE_ARM64_VHE};
	efi_el1_domain*domain=prepare_domain(&owner);
	int failed=!domain||queried!=VIRT_ENGINE_ARM64_VHE;
	if(failed)fprintf(stderr,"engine query used kind %d; expected VHE (2)\n",queried);
	if(domain)release_domain(&domain->attachment);
	return failed;
}
