/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "ntfs"
#include"ntfs.h"
#include<kernel/core/log.h>

static int ntfs_identify(void*source,bool*match){
	uint8_t boot[512];
	int r;
	if(!match)return EINVAL;
	*match=false;
	if((r=optical_probe_read(source,0,boot,sizeof(boot))))return r;
	*match=!memcmp(boot+3,"NTFS    ",8)&&optical_le16(boot+510)==0xaa55;
	return 0;
}

static int ntfs_size(unsigned shift,uint32_t cluster,int8_t value,uint32_t*size){
	if(!value)return EINVAL;
	if(value>0){
		if((uint32_t)value>UINT32_MAX/cluster)return EOVERFLOW;
		*size=(uint32_t)value*cluster;
	}else{
		if(-value>(int)shift)return EINVAL;
		*size=1U<<-value;
	}
	if(*size<512U||*size>1024U*1024U||(*size&(*size-1U)))return EINVAL;
	return 0;
}

static int ntfs_boot(optical_super*super,uint8_t*boot){
	uint16_t sector;
	uint64_t clusters;
	int r;
	if((r=optical_read(super,0,boot,512U)))return r;
	if(memcmp(boot+3,"NTFS    ",8)||optical_le16(boot+510)!=0xaa55)return EINVAL;
	sector=optical_le16(boot+11);
	if(sector<512U||sector>4096U||(sector&(sector-1U))||!boot[13]||(boot[13]&(boot[13]-1U)))return EINVAL;
	clusters=optical_le64(boot+40);
	if(!clusters||clusters>super->bytes/sector)return EINVAL;
	return 0;
}

static int ntfs_mft_init(optical_super*super){
	ntfs_volume*volume=ntfs_volume_of(super);
	ntfs_attr*attrs=NULL;
	size_t count=0,total=0,at=0;
	int r;
	if((r=ntfs_load_metadata(super,NTFS_MFT_MFT,&attrs,&count)))goto out;
	for(size_t i=0;i<count;i++)if(attrs[i].type==NTFS_ATTR_DATA){
		if(attrs[i].resident||attrs[i].vcn||!attrs[i].size){
			r=EIO;
			goto out;
		}
		total+=attrs[i].run_count;
		volume->mft_size=attrs[i].size;
	}
	if(!total||!volume->mft_size||volume->mft_size<volume->record_size){
		r=EIO;
		goto out;
	}
	if(!(volume->mft_runs=calloc(total,sizeof(*volume->mft_runs)))){
		r=ENOMEM;
		goto out;
	}
	for(size_t i=0;i<count;i++)if(attrs[i].type==NTFS_ATTR_DATA)
		for(size_t run=0;run<attrs[i].run_count;run++)volume->mft_runs[at++]=attrs[i].runs[run];
	volume->mft_run_count=at;
	volume->mft_records=volume->mft_size/volume->record_size;
out:
	ntfs_attrs_free(attrs,count);
	return r;
}

static int ntfs_volume_info(optical_super*super){
	ntfs_volume*volume=ntfs_volume_of(super);
	ntfs_attr*attrs=NULL;
	size_t count=0;
	bool label=false;
	int r;
	if((r=ntfs_load_metadata(super,NTFS_MFT_VOLUME,&attrs,&count)))goto out;
	for(size_t i=0;i<count;i++){
		ntfs_attr*attr=&attrs[i];
		if(attr->type==NTFS_ATTR_VOLUME&&attr->resident&&attr->resident_size>=12U)
			volume->volume_flags=ntfs_le16(attr->resident+10);
		else if(attr->type==NTFS_ATTR_LABEL&&attr->resident&&attr->resident_size){
			size_t units=attr->resident_size/2U,used=0;
			if(units>128U)units=128U;
			if(!optical_utf16_to_utf8((const uint16_t*)attr->resident,units,super->label,sizeof(super->label),&used))label=true;
		}
	}
	if(!label)super->label[0]=0;
out:
	ntfs_attrs_free(attrs,count);
	return r;
}

static int ntfs_hibernated(optical_super*super,optical_node*root,bool*result){
	ntfs_directory*directory=root?root->private:NULL;
	uint8_t*header;
	size_t done=0,length;
	uint64_t record=0;
	*result=false;
	if(!directory)return 0;
	for(size_t i=0;i<directory->count;i++)if(!strcasecmp(directory->entries[i].name,"hiberfil.sys")){
		record=directory->entries[i].record;
		break;
	}
	if(!record)return 0;
	if(!(header=malloc(4096U)))return ENOMEM;
	{
		optical_node*hiber=NULL;
		int r=ntfs_load_record(super,record,&hiber);
		if(r){free(header);return r;}
		if(!hiber->size){
			optical_node_put(hiber);
			free(header);
			return 0;
		}
		length=MIN((size_t)4096U,(size_t)hiber->size);
		r=optical_node_read(hiber,0,header,length,&done);
		optical_node_put(hiber);
	if(r||done!=length){free(header);return r?:EIO;}
	}
	*result=length>=4U&&!memcmp(header,"hibr",4);
	for(size_t i=0;!*result&&i<length;i++)if(header[i])*result=true;
	free(header);
	return 0;
}

static int ntfs_probe(optical_super*super){
	ntfs_volume*volume;
	optical_node*root=NULL;
	uint8_t boot[512];
	int8_t record_clusters,index_clusters;
	uint32_t cluster_bytes;
	bool hibernate=false;
	int r;
	if((r=ntfs_boot(super,boot)))return r;
	if(!(volume=zalloc(sizeof(*volume))))return ENOMEM;
	volume->bytes_per_sector=optical_le16(boot+11);
	volume->sectors_per_cluster=boot[13];
	volume->cluster_size=volume->bytes_per_sector*volume->sectors_per_cluster;
	volume->total_sectors=optical_le64(boot+40);
	volume->mft_cluster=optical_le64(boot+48);
	volume->serial=optical_le32(boot+72);
	cluster_bytes=volume->cluster_size;
	record_clusters=(int8_t)boot[64];
	index_clusters=(int8_t)boot[68];
	if((r=ntfs_size(31U,cluster_bytes,record_clusters,&volume->record_size)))goto fail;
	if((r=ntfs_size(31U,cluster_bytes,index_clusters,&volume->index_size)))goto fail;
	if(volume->mft_cluster>=volume->total_sectors/volume->sectors_per_cluster||
		(uint64_t)volume->mft_cluster*cluster_bytes+volume->record_size>super->bytes){
		r=EINVAL;
		goto fail;
	}
	super->private=volume;
	super->block_size=cluster_bytes;
	super->blocks=volume->total_sectors/volume->sectors_per_cluster;
	if((r=ntfs_mft_init(super)))goto fail;
	if((r=ntfs_load_upcase(super)))goto fail;
	if((r=ntfs_volume_info(super)))goto fail;
	if((r=ntfs_load_record(super,NTFS_MFT_ROOT,&root)))goto fail;
	if((r=ntfs_hibernated(super,root,&hibernate)))goto fail;
	if(volume->volume_flags&1U||hibernate){
		if(!optical_option(super->mount_options,"force")){
			log_warn("%s: %s NTFS volume needs -o force",super->disk->name,hibernate?"hibernated":"dirty");
			r=EROFS;
			goto fail;
		}
		log_warn("%s: mounting %s NTFS volume with -o force",super->disk->name,hibernate?"hibernated":"dirty");
	}
	root->ino=NTFS_ROOT_INO;
	super->root=root;
	return 0;
fail:
	optical_node_put(root);
	free(volume->mft_runs);
	free(volume->upcase);
	free(volume);
	super->private=NULL;
	return r;
}

static void ntfs_destroy(optical_super*super){
	ntfs_volume*volume=ntfs_volume_of(super);
	if(!volume)return;
	free(volume->mft_runs);
	free(volume->upcase);
	free(volume);
	super->private=NULL;
}

static const optical_format ntfs_format={
	.probe=ntfs_probe,
	.next=ntfs_next,
	.load=ntfs_load_record,
	.load_entry=ntfs_load_entry,
	.name_equal=ntfs_name_equal,
	.destroy=ntfs_destroy,
	.case_insensitive=true,
};

static int ntfs_mount(filesystem*fs,file*root){
	if(!fs)return EINVAL;
	if(optical_option(fs->mount_options,"rw"))return EROFS;
	return optical_mount(fs,root,&ntfs_format);
}

static fs_driver ntfs_driver=OPTICAL_DRIVER_OPTIONS("ntfs",NTFS_MAGIC,ntfs_mount,ntfs_identify,true);
REGISTER_FILESYSTEM_DRIVER(ntfs_driver);
