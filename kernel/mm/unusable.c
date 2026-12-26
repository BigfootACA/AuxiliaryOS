/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* The pages of a kexec handover AuxOS must not touch (kernel/mm/unusable.h). */

#define TAG "mm-unusable"
#include<defines.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stdbool.h>
#include<string.h>
#include<crc.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/kernel.h>
#include<kernel/core/sections.h>
#include<kernel/core/log.h>
#include<kernel/mm/memory.h>
#include<kernel/mm/unusable.h>

typedef struct unusable_range{
	uintn_t start_pfn;
	uintn_t end_pfn;
	uint64_t first_bit;
}unusable_range;

static const uint8_t*unusable_bits;
static unusable_range unusable_ranges[MM_UNUSABLE_MAX_RANGES];
static unsigned unusable_count;
static uint64_t unusable_marked;

#define MM_UNUSABLE_RELEASE_MAX 16384U
typedef struct unusable_released_range{
	uint64_t first_bit,end_bit;
}unusable_released_range;
static unusable_released_range unusable_released[MM_UNUSABLE_RELEASE_MAX];
static unsigned unusable_released_count;

static uint32_t be32(const uint8_t*p){
	return (uint32_t)p[0]<<24|(uint32_t)p[1]<<16|(uint32_t)p[2]<<8|p[3];
}

static uint64_t be64(const uint8_t*p){
	return (uint64_t)be32(p)<<32|be32(p+4);
}

int mm_unusable_check(const void*data,size_t len){
	const uint8_t*bytes=data;
	uint64_t prev_end=0,total=0;
	uint32_t count;
	size_t table;
	if(!data||len<MM_UNUSABLE_HEADER)return EINVAL;
	if(be32(bytes)!=MM_UNUSABLE_MAGIC)return EINVAL;
	if(be32(bytes+4)!=MM_UNUSABLE_VERSION||be32(bytes+8)!=PAGE_SIZE)return EPROTONOSUPPORT;
	count=be32(bytes+12);
	if(!count||count>MM_UNUSABLE_MAX_RANGES)return EINVAL;
	table=MM_UNUSABLE_HEADER+(size_t)count*16U;
	if(table>len)return EINVAL;
	for(uint32_t i=0;i<count;i++){
		uint64_t base=be64(bytes+MM_UNUSABLE_HEADER+i*16U);
		uint64_t bits=be64(bytes+MM_UNUSABLE_HEADER+i*16U+8U);
		if(base%PAGE_SIZE||!bits||bits>(UINT64_MAX-base)/PAGE_SIZE)return EINVAL;
		if(i&&base<prev_end)return EINVAL;
		if(bits>UINT64_MAX-total)return EINVAL;
		prev_end=base+bits*PAGE_SIZE;
		total+=bits;
	}
	if((total+7U)/8U>(uint64_t)(len-table))return EINVAL;
	/* the CRC covers the header with its own field as zero, the table and the bits */
	static const uint8_t zero[4];
	uint32_t crc=crc32_update(0,bytes,16);
	crc=crc32_update(crc,zero,4);
	crc=crc32_update(crc,bytes+20,table-20+(size_t)((total+7U)/8U));
	if(crc!=be32(bytes+16))return EBADMSG;
	return 0;
}

/* Adopt a checked bitmap. */
static void unusable_adopt(const uint8_t*bytes){
	uint32_t count=be32(bytes+12);
	uint64_t bit=0;
	unusable_count=0;
	unusable_marked=0;
	__atomic_store_n(&unusable_released_count,0U,__ATOMIC_RELEASE);
	for(uint32_t i=0;i<count;i++){
		uint64_t base=be64(bytes+MM_UNUSABLE_HEADER+i*16U);
		uint64_t bits=be64(bytes+MM_UNUSABLE_HEADER+i*16U+8U);
		unusable_ranges[i]=(unusable_range){
			.start_pfn=(uintn_t)(base>>PAGE_SIZE_BITS),
			.end_pfn=(uintn_t)((base>>PAGE_SIZE_BITS)+bits),
			.first_bit=bit,
		};
		bit+=bits;
	}
	unusable_bits=bytes+MM_UNUSABLE_HEADER+(size_t)count*16U;
	unusable_count=count;
	for(uint64_t i=0;i<(bit+7U)/8U;i++){
		uint8_t b=unusable_bits[i];
		if(i==bit/8U&&bit%8U)b&=(uint8_t)((1U<<(bit%8U))-1U);
		unusable_marked+=__builtin_popcount(b);
	}
	unusable_marked*=PAGE_SIZE;
}

/*
 * The old system's list of the memory other owners may write (its format is in
 * arch/arm64/cpu/fmreclaim-internal.h) against the bitmap in force. Only told:
 * a page that is free there may be one its driver gave back and still names.
 */
int mm_shared_check(const void*data,size_t len,unsigned*unmarked){
	static const uint8_t zero[4];
	const uint8_t*list=data;
	size_t header=8U;
	uint32_t version,count;
	*unmarked=0;
	if(len<header)return EINVAL;
	version=be32(list),count=be32(list+4);
	/* the old system could not make it; the count says why */
	if(!version)return ENODATA;
	if(version>2U)return EPROTONOSUPPORT;
	if(version==2U){
		header=16U;
		if(len<header)return EINVAL;
		uint32_t crc=crc32_update(crc32_update(0,list,8),zero,4);
		if(crc32_update(crc,list+12,len-12U)!=be32(list+8))return EBADMSG;
	}
	if((len-header)%16U||count>(len-header)/16U)return EINVAL;
	for(uint32_t i=0;i<count;i++){
		uint64_t base=be64(list+header+i*16U),size=be64(list+header+i*16U+8U);
		if(base>UINT64_MAX-2U*PAGE_SIZE||size>UINT64_MAX-2U*PAGE_SIZE-base)return EINVAL;
		/* without a length, only the page the address lies in is known */
		uintn_t at=(uintn_t)round_down(base,PAGE_SIZE),end=(uintn_t)round_up(base+(size?size:1U),PAGE_SIZE);
		if(!mm_usable_next(&at,end))continue;
		if((*unmarked)++<8U)log_warn("the old system shares 0x%"FMT_HN" with another owner, but its bitmap leaves 0x%"FMT_HN" free",
			(uintn_t)base,at);
	}
	return 0;
}

static void shared_report(int chosen){
	int len=0,r;
	unsigned unmarked=0;
	const void*list=fdt_getprop(fdt_address,chosen,MM_SHARED_PROP,&len);
	if(!list){
		log_warn("the old system gives no list of the memory it shares with other owners");
		return;
	}
	r=mm_shared_check(list,(size_t)MAX(len,0),&unmarked);
	if(r)log_warn("list of the memory the old system shares with other owners not used: %s",strerror(r));
	else if(unmarked)log_warn("%u entries of the list of shared memory are not marked unusable",unmarked);
}

/* A handover whose bitmap cannot be used, before the boot may say so: every page counts as unusable. */
static bool unusable_refused;

void mm_unusable_init(bool fatal){
	const void*data;
	bool handover;
	int chosen,len=0,r;
	if(unlikely(!fdt_address)||fdt_check_header(fdt_address))return;
	chosen=fdt_path_offset(fdt_address,"/chosen");
	if(chosen<0)return;
	handover=fdt_getprop(fdt_address,chosen,MM_KEXEC_HANDOVER_PROP,NULL)!=NULL;
	data=fdt_getprop(fdt_address,chosen,MM_UNUSABLE_PROP,&len);
	if(!data&&!handover)return;
	r=data&&len>0?mm_unusable_check(data,(size_t)len):ENOENT;
	if(r){
		/* without the marker an unreadable bitmap is only reported, and /memory is used as it is */
		if(handover&&!fatal){
			unusable_refused=true;
			return;
		}
		if(handover)PANIC_IF(true,"kexec handover without a usable unusable-memory bitmap (%s): refusing to use the old system's memory",
			r==EPROTONOSUPPORT?"unknown version or granule":r==EBADMSG?"checksum mismatch":strerror(r));
		log_warn("unusable-memory bitmap ignored: %s",strerror(r));
		return;
	}
	bool again=unusable_bits!=NULL;
	unusable_adopt(data);
	/* again: the tree was mapped anew since; only the pointers change */
	if(!again)log_info("unusable-memory bitmap: %u ranges, %llu MiB the old system keeps",
		unusable_count,(unsigned long long)(unusable_marked>>20));
	if(handover&&fatal)shared_report(chosen);
}

bool mm_unusable_active(void){
	return unusable_bits!=NULL;
}

/* The range holding pfn, or NULL. The ranges are sorted and few. */
static const unusable_range*range_of(uintn_t pfn){
	for(unsigned i=0;i<unusable_count;i++){
		if(pfn<unusable_ranges[i].start_pfn)return NULL;
		if(pfn<unusable_ranges[i].end_pfn)return &unusable_ranges[i];
	}
	return NULL;
}

static bool bit_set(uint64_t bit){
	if(!((unusable_bits[bit/8U]>>(bit%8U))&1U))return false;
	unsigned count=__atomic_load_n(&unusable_released_count,__ATOMIC_ACQUIRE);
	for(unsigned i=0;i<count;i++)
		if(bit>=unusable_released[i].first_bit&&bit<unusable_released[i].end_bit)
			return false;
	return true;
}

static bool released_intersects(uint64_t first,uint64_t end){
	unsigned count=__atomic_load_n(&unusable_released_count,__ATOMIC_ACQUIRE);
	for(unsigned i=0;i<count;i++)
		if(first<unusable_released[i].end_bit&&
			unusable_released[i].first_bit<end)return true;
	return false;
}

int mm_unusable_release(uintn_t base,size_t len){
	uintn_t end;
	uint64_t first=0,last=0;
	unsigned segments=0,count=__atomic_load_n(&unusable_released_count,__ATOMIC_ACQUIRE);
	unsigned out=count;
	bool active=false;
	if(!len||base%PAGE_SIZE||len%PAGE_SIZE||len>UINTN_MAX-base)RET(EINVAL);
	if(unusable_refused)RET(ENOTSUP);
	if(!unusable_bits)return 0;
	end=base+len;
	for(uintn_t phys=base;phys<end;phys+=PAGE_SIZE){
		const unusable_range*r=range_of(phys>>PAGE_SIZE_BITS);
		if(!r)RET(ENOENT);
		uint64_t bit=r->first_bit+((phys>>PAGE_SIZE_BITS)-r->start_pfn);
		if(!((unusable_bits[bit/8U]>>(bit%8U))&1U))RET(EALREADY);
		for(unsigned i=0;i<count;i++)
			if(bit>=unusable_released[i].first_bit&&bit<unusable_released[i].end_bit)
				RET(EALREADY);
		if(!active||bit!=last)segments++;
		active=true;
		last=bit+1U;
	}
	if(segments>MM_UNUSABLE_RELEASE_MAX-count)RET(ENOSPC);
	active=false;
	for(uintn_t phys=base;phys<end;phys+=PAGE_SIZE){
		const unusable_range*r=range_of(phys>>PAGE_SIZE_BITS);
		uint64_t bit=r->first_bit+((phys>>PAGE_SIZE_BITS)-r->start_pfn);
		if(!active||bit!=last){
			if(active)unusable_released[out-1].end_bit=last;
			first=bit;
			unusable_released[out++].first_bit=first;
			active=true;
		}
		last=bit+1U;
	}
	unusable_released[out-1].end_bit=last;
	__atomic_store_n(&unusable_released_count,out,__ATOMIC_RELEASE);
	return 0;
}

bool mm_page_unusable(uintn_t pfn){
	const unusable_range*r;
	if(!unusable_bits)return false;
	r=range_of(pfn);
	/* a bank page the old system never listed is not AuxOS's */
	if(!r)return true;
	return bit_set(r->first_bit+(pfn-r->start_pfn));
}

/* In range r from pfn on: the first pfn of the wanted kind (usable or not), or end. */
static uintn_t scan_to(const unusable_range*r,uintn_t pfn,uintn_t end,bool want_set){
	uintn_t stop=MIN(end,r->end_pfn);
	while(pfn<stop){
		uint64_t bit=r->first_bit+(pfn-r->start_pfn);
		/* a whole byte at once where it cannot hold the change */
		if(!(bit&7U)&&pfn+8U<=stop){
			uint8_t b=unusable_bits[bit/8U];
			if(b==(want_set?0x00U:0xffU)&&!released_intersects(bit,bit+8U)){
				pfn+=8U;
				continue;
			}
		}
		if(bit_set(bit)==want_set)return pfn;
		pfn++;
	}
	return stop;
}

size_t mm_usable_next(uintn_t*base,uintn_t end){
	uintn_t pfn,end_pfn,stop;
	if(!base||*base>=end)return 0;
	if(!unusable_bits)return end-*base;
	pfn=round_up(*base,PAGE_SIZE)>>PAGE_SIZE_BITS;
	end_pfn=end>>PAGE_SIZE_BITS;
	while(pfn<end_pfn){
		const unusable_range*r=range_of(pfn);
		if(!r){
			/* outside every range: jump to the next range's start */
			uintn_t next=end_pfn;
			for(unsigned i=0;i<unusable_count;i++)
				if(unusable_ranges[i].start_pfn>pfn){
					next=MIN(next,unusable_ranges[i].start_pfn);
					break;
				}
			pfn=next;
			continue;
		}
		pfn=scan_to(r,pfn,end_pfn,false);
		if(pfn>=MIN(end_pfn,r->end_pfn))continue;
		stop=scan_to(r,pfn,end_pfn,true);
		*base=pfn<<PAGE_SIZE_BITS;
		return (size_t)(stop-pfn)<<PAGE_SIZE_BITS;
	}
	*base=end;
	return 0;
}

size_t mm_unmarked_next(uintn_t*base,uintn_t end){
	uintn_t pfn,end_pfn,start;
	if(!base||*base>=end)return 0;
	if(!unusable_bits)return end-*base;
	pfn=round_up(*base,PAGE_SIZE)>>PAGE_SIZE_BITS;
	end_pfn=end>>PAGE_SIZE_BITS;
	/* the first page no bit marks */
	for(;;){
		if(pfn>=end_pfn){
			*base=end;
			return 0;
		}
		const unusable_range*r=range_of(pfn);
		if(!r)break;
		pfn=scan_to(r,pfn,end_pfn,false);
		if(pfn<MIN(end_pfn,r->end_pfn))break;
	}
	/* and on to the next marked page */
	start=pfn;
	while(pfn<end_pfn){
		const unusable_range*r=range_of(pfn);
		if(!r){
			uintn_t next=end_pfn;
			for(unsigned i=0;i<unusable_count;i++)
				if(unusable_ranges[i].start_pfn>pfn){
					next=MIN(next,unusable_ranges[i].start_pfn);
					break;
				}
			pfn=next;
			continue;
		}
		uintn_t stop=scan_to(r,pfn,end_pfn,true);
		if(stop<MIN(end_pfn,r->end_pfn)){
			pfn=stop;
			break;
		}
		pfn=MIN(end_pfn,r->end_pfn);
	}
	*base=start<<PAGE_SIZE_BITS;
	return (size_t)(pfn-start)<<PAGE_SIZE_BITS;
}

bool mm_unusable_same_range(uintn_t a,uintn_t b){
	const unusable_range*r;
	if(!unusable_bits)return true;
	r=range_of(a>>PAGE_SIZE_BITS);
	return r&&r==range_of(b>>PAGE_SIZE_BITS);
}

bool mm_range_marked(uintn_t base,size_t len){
	uintn_t at=round_down(base,PAGE_SIZE);
	/* a refused bitmap says nothing is safe: any range may be the old system's */
	if(unusable_refused)return len!=0;
	if(!unusable_bits||!len)return false;
	if(len>UINTN_MAX-base)return true;
	uintn_t end=round_up(base+len,PAGE_SIZE);
	size_t run=mm_unmarked_next(&at,end);
	return at!=round_down(base,PAGE_SIZE)||run<end-at;
}

bool mm_range_has_unusable(uintn_t base,size_t len){
	uintn_t at=base;
	if(unusable_refused)return len!=0;
	if(!unusable_bits||!len)return false;
	if(len>UINTN_MAX-base)return true;
	/* One usable run ends at its bank boundary. Require exact coverage
	 * through the next bank instead of allowing a gap or a marked page. */
	uintn_t end=base+len;
	while(at<end){
		uintn_t expected=at;
		size_t run=mm_usable_next(&at,end);
		if(!run||at!=expected)return true;
		at+=run;
	}
	return false;
}

uint64_t mm_unusable_bytes(void){
	return unusable_marked;
}

#ifdef CONFIG_MM_SELFTEST
void mm_unusable_test_refuse(bool refused){
	unusable_refused=refused;
}

int mm_unusable_test_set(const void*data,size_t len){
	int r;
	if(!data){
		unusable_bits=NULL;
		unusable_count=0;
		unusable_marked=0;
		__atomic_store_n(&unusable_released_count,0U,__ATOMIC_RELEASE);
		return 0;
	}
	if((r=mm_unusable_check(data,len)))return r;
	unusable_adopt(data);
	return 0;
}
#endif
