/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"acpi-table.h"
#include"../atomic-write.h"
#include<fcntl.h>
#include<errno.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<sys/stat.h>
#include<unistd.h>

#define ACPI_DT_DIR 4U

static void set_error(char*error,size_t length,const char*text){
	if(!error||!length)return;
	snprintf(error,length,"%s",text);
}

static bool signature_ok(const char*signature){
	for(unsigned index=0;index<ACPI_TABLE_SIGNATURE_MAX;index++){
		unsigned char ch=(unsigned char)signature[index];
		if((ch<'A'||ch>'Z')&&(ch<'0'||ch>'9'))return false;
	}
	return true;
}

static uint32_t read_le32(const uint8_t*data){
	return (uint32_t)data[0]|((uint32_t)data[1]<<8)|
		((uint32_t)data[2]<<16)|((uint32_t)data[3]<<24);
}

bool acpi_table_parse(
	const void*data,size_t size,const char*name,acpi_table_entry*entry
){
	const uint8_t*bytes=data;
	bool facs;
	uint32_t length;
	if(!bytes||!entry||size<ACPI_TABLE_SIGNATURE_MAX)return false;
	if(!signature_ok((const char*)bytes))return false;
	facs=!memcmp(bytes,"FACS",4);
	if(size<(facs?ACPI_TABLE_FACS_SIZE:ACPI_TABLE_HEADER_SIZE))return false;
	length=read_le32(bytes+4);
	if(length<(facs?ACPI_TABLE_FACS_SIZE:ACPI_TABLE_HEADER_SIZE)||
	   length>size)return false;
	memset(entry,0,sizeof(*entry));
	if(name&&name[0])snprintf(entry->path,sizeof(entry->path),"%s",name);
	memcpy(entry->signature,bytes,ACPI_TABLE_SIGNATURE_MAX);
	entry->length=length;
	if(facs)return true;
	entry->revision=bytes[8];
	memcpy(entry->oem_id,bytes+10,ACPI_TABLE_OEM_ID_MAX);
	memcpy(entry->oem_table_id,bytes+16,ACPI_TABLE_OEM_TABLE_ID_MAX);
	return true;
}

int acpi_table_read(
	const char*path,void**data,size_t*size,char*error,size_t length
){
	FILE*file;
	long total;
	void*bytes;
	if(!data||!size){
		errno=EINVAL;
		return -1;
	}
	*data=NULL,*size=0;
	if(!path||!path[0]){
		errno=EINVAL;
		set_error(error,length,"No table path");
		return -1;
	}
	if(acpi_bus_path(path)){
		if(acpi_bus_read(path,data,size)<0){
			set_error(error,length,"Cannot read the generated ACPI table");
			return -1;
		}
		return 0;
	}
	if(!(file=fopen(path,"rb"))){
		set_error(error,length,"Cannot open the ACPI table");
		return -1;
	}
	if(fseek(file,0,SEEK_END)<0||(total=ftell(file))<0||
	   fseek(file,0,SEEK_SET)<0){
		set_error(error,length,"Cannot size the ACPI table");
		fclose(file);
		return -1;
	}
	if((unsigned long)total>ACPI_TABLE_FILE_MAX){
		fclose(file);
		errno=EFBIG;
		set_error(error,length,"The ACPI table is too large");
		return -1;
	}
	if(!(bytes=malloc(total>0?(size_t)total:1U))){
		set_error(error,length,"Not enough memory for the ACPI table");
		fclose(file),errno=ENOMEM;
		return -1;
	}
	if(total>0&&fread(bytes,1,(size_t)total,file)!=(size_t)total){
		set_error(error,length,"Cannot read the ACPI table");
		free(bytes),fclose(file),errno=EIO;
		return -1;
	}
	fclose(file);
	*data=bytes,*size=(size_t)total;
	return 0;
}

struct acpi_dirent64{
	uint64_t inode;
	int64_t offset;
	unsigned short record;
	unsigned char type;
	char name[];
};

int acpi_tables_scan(
	const char*dir,acpi_table_entry*entries,size_t capacity,size_t*count,
	size_t*rejected
){
	char buffer[2048];
	int descriptor;
	size_t found=0,bad=0;
	if(!entries||!count){
		errno=EINVAL;
		return -1;
	}
	*count=0;
	if(rejected)*rejected=0;
	if(!dir||!dir[0]){
		errno=EINVAL;
		return -1;
	}
	if((descriptor=open(dir,O_RDONLY|O_DIRECTORY|O_CLOEXEC))<0){
		/* Without firmware tables, list the ones the kernel generated. */
		if(errno==ENOENT&&!strcmp(dir,ACPI_TABLE_DIR))
			return acpi_bus_scan(entries,capacity,count,rejected);
		return -1;
	}
	for(;;){
		ssize_t length=getdents64(descriptor,buffer,sizeof(buffer));
		if(length<0){
			int saved=errno;
			close(descriptor);
			errno=saved;
			return -1;
		}
		if(!length)break;
		for(ssize_t offset=0;offset<length;){
			const struct acpi_dirent64*item=
				(const struct acpi_dirent64*)(buffer+offset);
			char path[ACPI_TABLE_PATH_MAX];
			void*data=NULL;
			size_t size=0;
			acpi_table_entry parsed;
			int written;
			if(item->record<=offsetof(struct acpi_dirent64,name)||
			   offset+item->record>length){
				bad++;
				break;
			}
			offset+=item->record;
			if(item->name[0]=='.'||item->type==ACPI_DT_DIR)continue;
			written=snprintf(path,sizeof(path),"%s/%s",dir,item->name);
			if(written<0||(size_t)written>=sizeof(path)){
				bad++;
				continue;
			}
			if(acpi_table_read(path,&data,&size,NULL,0)<0){
				bad++;
				continue;
			}
			if(!acpi_table_parse(data,size,path,&parsed)){
				free(data),bad++;
				continue;
			}
			free(data);
			if(found<capacity)entries[found]=parsed;
			found++;
		}
	}
	close(descriptor);
	if(found>capacity){
		if(rejected)*rejected=bad+found-capacity;
		found=capacity;
	}else if(rejected)*rejected=bad;
	*count=found;
	return 0;
}

int acpi_table_append(
	const char*path,acpi_table_entry*entries,size_t capacity,size_t*count
){
	acpi_table_entry parsed;
	void*data=NULL;
	size_t size=0;
	if(!path||!path[0]||!entries||!count){
		errno=EINVAL;
		return -1;
	}
	if(*count>=capacity){
		errno=ENOSPC;
		return -1;
	}
	if(acpi_table_read(path,&data,&size,NULL,0)<0)return -1;
	if(!acpi_table_parse(data,size,path,&parsed)){
		free(data),errno=EINVAL;
		return -1;
	}
	free(data);
	entries[(*count)++]=parsed;
	return 0;
}

static int transfer(int fd,void*data,size_t size,off_t offset,bool out){
	size_t done=0;
	while(done<size){
		ssize_t count=out?
			pwrite(fd,(uint8_t*)data+done,size-done,offset+(off_t)done):
			pread(fd,(uint8_t*)data+done,size-done,offset+(off_t)done);
		if(count<0&&errno==EINTR)continue;
		if(count<=0){
			if(!count)errno=EIO;
			return -1;
		}
		done+=(size_t)count;
	}
	return 0;
}

int acpi_table_replace(int fd,const void*data,size_t size){
	struct stat status;
	uint8_t*bytes=(uint8_t*)data,*old=NULL;
	size_t kept;
	int saved;
	if(!data||!size){
		errno=EINVAL;
		return -1;
	}
	if(fstat(fd,&status)<0)return -1;
	kept=(uint64_t)status.st_size<size?(size_t)status.st_size:size;
	if(kept){
		if(!(old=malloc(kept)))return -1;
		if(transfer(fd,old,kept,0,false)<0){
			saved=errno,free(old),errno=saved;
			return -1;
		}
	}
	/* Grown first: a full disk fails here, before the old bytes are touched. */
	if((size>kept&&transfer(fd,bytes+kept,size-kept,(off_t)kept,true)<0)||
		transfer(fd,bytes,kept,0,true)<0||fsync(fd)<0||
		((uint64_t)status.st_size>size&&ftruncate(fd,(off_t)size)<0)){
		saved=errno;
		if((uint64_t)status.st_size<size)(void)ftruncate(fd,status.st_size);
		(void)transfer(fd,old,kept,0,true);
		(void)fsync(fd);
		free(old),errno=saved;
		return -1;
	}
	free(old);
	return (uint64_t)status.st_size>size?fsync(fd):0;
}

int acpi_table_save(
	const char*path,const char*destination,char*error,size_t length
){
	void*data=NULL;
	size_t size=0;
	int result;
	acpi_table_entry entry;
	if(acpi_table_read(path,&data,&size,error,length)<0)return -1;
	if(!destination||!destination[0]){
		free(data);
		errno=EINVAL;
		set_error(error,length,"Enter a file to save the table to");
		return -1;
	}
	if(!acpi_table_parse(data,size,path,&entry)){
		free(data);
		errno=EINVAL;
		set_error(error,length,"Invalid ACPI table");
		return -1;
	}
	result=user_atomic_write(destination,data,entry.length);
	free(data);
	if(result<0){
		set_error(error,length,"Cannot write the ACPI table");
		return -1;
	}
	return 0;
}
