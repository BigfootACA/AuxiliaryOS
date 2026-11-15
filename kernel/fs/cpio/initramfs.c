/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * initramfs: unpack every segment of the initrd into the running root.
 *
 * The bootloader may hand us several ramdisks back to back: plain cpio
 * archives and compressed ones, with zero padding in between. Walk the
 * image, decompress one segment at a time through the compression layer
 * and feed the result to the streaming cpio parser. Later entries replace
 * earlier ones, as they do in Linux.
 */

#define TAG "initramfs"
#include<assert.h>
#include<errno.h>
#include<defines.h>
#include<limits.h>
#include<stdint.h>
#include<stdbool.h>
#include<stddef.h>
#include<stdlib.h>
#include<string.h>
#include<readable.h>
#include<libfdt.h>
#include<compress.h>
#include<kernel/core/log.h>
#include<kernel/core/cmdline.h>
#include<kernel/core/fdt.h>
#include<kernel/core/kernel.h>
#include<kernel/mm/memory.h>
#include<kernel/core/sections.h>
#include<kernel/fs/filesystem.h>
#include<kernel/fs/cpio.h>
#include"cpio-private.h"

#define INITRAMFS_IO_SIZE 16384U

static size_t initrd_expected_size;
static char initrd_expected_magic[33];
#ifdef CONFIG_INITRAMFS_EXTERNAL
static bool initrd_unpack=true;
#else
static bool initrd_unpack;
#endif

REGISTER_EARLY_CMDLINE(initrd_unpack){
	.key="initrd_unpack=",.type=cmd_cb_bool,
	.target.boolean=&initrd_unpack,.val_len=sizeof(initrd_unpack),
};

REGISTER_EARLY_CMDLINE(initrd_expected_size){
	.key="initrd_expected_size=",.type=cmd_cb_unsigned,
	.target.ptr=&initrd_expected_size,.val_len=sizeof(initrd_expected_size),
	.max.uint64=SIZE_MAX,
};

REGISTER_EARLY_CMDLINE(initrd_expected_magic){
	.key="initrd_expected_magic=",.type=cmd_cb_str,
	.target.ptr=initrd_expected_magic,.val_len=sizeof(initrd_expected_magic),
};

static int initramfs_hex_digit(char c){
	if(c>='0'&&c<='9')return c-'0';
	if(c>='a'&&c<='f')return c-'a'+10;
	if(c>='A'&&c<='F')return c-'A'+10;
	return -1;
}

int initramfs_validate(const void*image,size_t size,size_t expected_size,const char*magic){
	const uint8_t*data=image;
	size_t length=magic?strlen(magic):0;
	if(expected_size&&size!=expected_size)return ESTALE;
	if(!data||!size)return EINVAL;
	if(length>32||(length&1U))return EINVAL;
	if(length/2>size)return ESTALE;
	for(size_t i=0;i<length;i+=2){
		int high=initramfs_hex_digit(magic[i]),low=initramfs_hex_digit(magic[i+1]);
		if(high<0||low<0)return EINVAL;
		if(data[i/2]!=(uint8_t)((high<<4)|low))return ESTALE;
	}
	while(size&&!*data)data++,size--;
	if(!size)return EBADMSG;
	if(!cpio_variant_find(data,size)&&!compressor_get_by_format(data,MIN(size,64U)))return EBADMSG;
	return 0;
}

bool initramfs_range_ok(fdt tree,uint64_t start,uint64_t size){
	uint64_t base,length;
	memory_map item;
	if(!tree||!size||start>UINT64_MAX-size)return false;
	if(start>UINTN_MAX||size>UINTN_MAX-start)return false;
	if(!mm_check_boot_initrd((uintn_t)start,(size_t)size))return true;
	for(;;){
		if(!mm_lookup_phy_map_item(&item,(uintn_t)start)||!item.flags.bits.readable)return false;
		if(item.type!=MEM_AVAILABLE&&item.type!=MEM_HEAP&&item.type!=MEM_KERNEL)
			return false;
		base=item.base,length=item.size;
		if(start>=base&&start-base<=length&&
			start-base<length&&size<=length-(start-base))return true;
		uint64_t span=length-(start-base);
		start+=span,size-=span;
	}
}

static void magic_string(char*out,size_t size,const uint8_t*data,size_t len){
	static const char hex[]="0123456789abcdef";
	size_t used=0;
	if(len>16)len=16;
	for(size_t i=0;i<len&&used+2<size;i++){
		out[used++]=hex[data[i]>>4];
		out[used++]=hex[data[i]&0xf];
	}
	out[used]=0;
}

static int decode_segment(cpio_parser*parser,compressor*codec,
	const uint8_t*data,size_t size,size_t*consumed,size_t*entries
){
	compressor_options opts;
	compressor_stream*stream=NULL;
	compressor_io io={.input=data,.input_size=size};
	compressor_step step=COMPRESSOR_STEP_MORE;
	uint8_t*output;
	size_t used=0,entry_count=0;
	bool finished=false;
	int r;
	if(!(output=malloc(INITRAMFS_IO_SIZE)))return ENOMEM;
	if((r=compressor_options_init(codec,&opts)))goto out;
	opts.flags=COMPRESSOR_F_ALLOW_TRAILING;
	opts.output_limit=SIZE_MAX;
	if((r=compressor_stream_open(codec,COMPRESSOR_OP_DECOMPRESS,&opts,&stream)))
		goto out;
	if((r=cpio_parser_begin(parser,true)))goto out;
	for(;;){
		io.output=output;
		io.output_size=INITRAMFS_IO_SIZE;
		io.output_used=0;
		r=compressor_stream_process(stream,&io,&step);
		if(io.output_used){
			int feed=cpio_parser_feed(parser,output,io.output_used,&used);
			if(!r)r=feed;
		}
		if(r)goto out;
		if(step==COMPRESSOR_STEP_DONE||step==COMPRESSOR_STEP_MEMBER){
			finished=true;
			break;
		}
		if(step==COMPRESSOR_STEP_OUTPUT)continue;
		if(step!=COMPRESSOR_STEP_INPUT)break;
		for(;;){
			io.output=output;
			io.output_size=INITRAMFS_IO_SIZE;
			io.output_used=0;
			r=compressor_stream_finish(stream,&io,&step);
			if(io.output_used){
				int feed=cpio_parser_feed(parser,output,io.output_used,&used);
				if(!r)r=feed;
			}
			if(r)break;
			if(step==COMPRESSOR_STEP_DONE){finished=true;break;}
			if(step==COMPRESSOR_STEP_OUTPUT)continue;
			r=EIO;
			break;
		}
		if(finished)break;
		break;
	}
	if(!finished){
		if(!r)r=EBADMSG;
		goto out;
	}
	if((r=cpio_parser_end(parser,&entry_count)))goto out;
	*consumed=io.input_used;
	*entries=entry_count;
	r=0;
out:
	compressor_stream_close(stream);
	free(output);
	return r;
}

int initramfs_extract(file*root,const void*image,size_t size,size_t*entries){
	const uint8_t*data=image;
	cpio_parser*parser;
	size_t off=0,total=0;
	char magic[3*16+1];
	int r=0;
	if(!root||(!image&&size))return EINVAL;
	if(entries)*entries=0;
	if(!(parser=cpio_parser_create(root)))return ENOMEM;
	cpio_parser_use_fs_config(parser);
	while(off<size){
		size_t padding=0,count=0,consumed=0,remaining;
		const cpio_variant*variant;
		compressor*codec;
		while(off+padding<size&&data[off+padding]==0)padding++;
		if(padding){
			log_debug("%zu bytes padding at offset %zu",
				padding,off);
			off+=padding;
			if(off==size)break;
		}
		remaining=size-off;
		/*
		 * Firmware may report a boot-image extent that also contains the
		 * verified-boot footer. A valid ramdisk ends before AVB0; bytes after
		 * that marker are not another cpio segment.
		 */
		if(total&&remaining>=4U&&!memcmp(data+off,"AVB0",4)){
			log_info("boot payload ends before AVB footer at offset %zu",off);
			off=size;
			break;
		}
		if((variant=cpio_variant_find(data+off,remaining))){
			if((r=cpio_parser_begin(parser,false)))break;
			if((r=cpio_parser_feed(parser,data+off,remaining,&consumed)))break;
			if((r=cpio_parser_end(parser,&count)))break;
			if(!consumed||consumed>remaining){r=EINVAL;break;}
			log_info("segment at %zu: %s, %zu bytes, %zu entries",
				off,variant->name,consumed,count);
			total+=count;
			off+=consumed;
			continue;
		}
		if(!(codec=compressor_get_by_format(data+off,
			remaining<64U?remaining:64U))){
			magic_string(magic,sizeof(magic),data+off,remaining);
			log_error("unknown segment at offset %zu, %zu bytes, magic %s",
				off,remaining,magic);
			r=EBADMSG;
			break;
		}
		if((r=decode_segment(parser,codec,data+off,remaining,&consumed,
			&count)))break;
		if(!consumed||consumed>remaining){r=EINVAL;break;}
		log_info("segment at %zu: %s, %zu bytes, %zu entries",
			off,compressor_name(codec),consumed,count);
		total+=count;
		off+=consumed;
	}
	cpio_parser_destroy(parser);
	if(r)log_error("cannot unpack segment at offset %zu: %s",
		off,strerror(r));
	if(entries)*entries=total;
	return r;
}

static int initramfs_map_range(void*phys,size_t size,size_t limit,const void**image){
	memory_map_flags flags={.num=MEM_FLAG_READABLE};
	uintn_t virt;
	int r;
	if((r=mm_check_boot_initrd((uintn_t)phys,size))){
		log_error("reject linux,initrd physical range at 0x%"FMT_HN", %zu bytes: %s",
			(uintn_t)phys,size,strerror(r));
		return r;
	}
	virt=mm_map_kernel_phy_mem((uintn_t)phys,MIN(size,limit),MEM_KERNEL,flags);
	if(unlikely(!virt)){
		r=errno?:ENOMEM;
		log_error("cannot map the initrd: %s",strerror(r));
		return r;
	}
	*image=(void*)virt;
	return 0;
}

int initramfs_map_payload(void*phys,size_t size,const void**image,size_t*payload){
	const void*data;
	int r;
	if(initrd_expected_size&&(size<initrd_expected_size||
	   size-initrd_expected_size>32767U+20U+3U)){
		log_error("reject stale linux,initrd bounds: %zu bytes, boot payload expects %zu plus bootconfig",
			size,initrd_expected_size);
		return ESTALE;
	}
	if((r=initramfs_map_range(phys,size,size,&data)))return r;
	if((r=initramfs_payload_size(data,size,payload))!=0){
		log_error("reject initrd with invalid bootconfig: %s",strerror(r));
		return r;
	}
	if((r=initramfs_validate(data,*payload,initrd_expected_size,initrd_expected_magic))!=0){
		log_error("reject initrd at 0x%"FMT_HN": payload size/magic validation failed: %s",
			(uintn_t)phys,strerror(r));
		return r;
	}
	if(initrd_expected_size)
		log_info("verified expected initrd payload size: %zu bytes",*payload);
	*image=data;
	return 0;
}

/*
 * Boot image v4 loaders pass androidboot.* only in the bootconfig, also when
 * this initrd is not unpacked; the slot suffix there picks the partitions.
 */
static void initramfs_apply_bootconfig(void*phys,size_t size){
	const void*image;
	const char*text;
	size_t length;
	if(initramfs_map_range(phys,size,size,&image))
		return;
	if(initramfs_bootconfig_text(image,size,&text,&length)||!length)
		return;
	cmdline_apply_lines(text,length,"androidboot.",INITDATA_CMDLINE);
	log_debug("applied androidboot keys from a %zu byte bootconfig",length);
}

static bool initramfs_load_external(void){
	int r;
	void*phys=NULL;
	const void*image;
	size_t size=0,count=0,payload;
	char buff[32];
	file*root;
	if(unlikely(!fdt_address))return false;
	if(!fdt_get_initrd(fdt_address,&phys,&size)){
		log_debug("no initrd in the device tree");
		return false;
	}
	if(unlikely(!phys||size==0))return false;
	if(unlikely(!initramfs_range_ok(fdt_address,(uint64_t)(uintn_t)phys,size))){
		log_error("initrd is outside available memory");
		return false;
	}
	initramfs_apply_bootconfig(phys,size);
	if(!initrd_unpack){
		const char*layout;
		size_t probe=MIN(size,64U);
		if(initramfs_map_range(phys,size,probe,&image))return false;
		const cpio_variant*variant=cpio_variant_find(image,probe);
		compressor*codec=compressor_get_by_format(image,probe);
		layout=variant?variant->name:codec?compressor_name(codec):"unrecognized";
		log_info("foreign bootloader initrd: %zu bytes at 0x%"FMT_HN", first segment %s; skipping overlay",
			size,(uintn_t)phys,layout);
		return false;
	}
	log_info(
		"initrd at 0x%"FMT_HN" size %s (%"FMT_S" bytes)",
		(uintn_t)phys,readable_float(buff,size),size
	);
	if(initramfs_map_payload(phys,size,&image,&payload))
		return false;
	if(unlikely(!(root=filesystem_get_root()))){
		log_error("no filesystem root to mount on");
		return false;
	}
	if(unlikely((r=initramfs_extract(root,image,payload,&count))!=0)){
		log_error("cannot unpack the initrd: %s",strerror(r));
		return false;
	}
	log_info("unpacked %"FMT_S" entries into the root filesystem",count);
	return true;
}

#ifdef CONFIG_INITRAMFS_BUILTIN
extern const uint8_t initramfs_builtin_data[];
extern const uint64_t initramfs_builtin_size;

static bool initramfs_load_builtin(void){
	size_t count=0;
	file*root;
	int r;
	if(unlikely(!(root=filesystem_get_root()))){
		log_error("no filesystem root to mount on");
		return false;
	}
	if((r=initramfs_extract(root,initramfs_builtin_data,
		(size_t)initramfs_builtin_size,&count))){
		log_error("cannot unpack the built-in initramfs: %s",strerror(r));
		return false;
	}
	log_info("unpacked %zu entries from the built-in initramfs",count);
	return true;
}
#else
static bool initramfs_load_builtin(void){return false;}
#endif

bool initramfs_load(void){
	bool builtin=initramfs_load_builtin();
	return initramfs_load_external()||builtin;
}
