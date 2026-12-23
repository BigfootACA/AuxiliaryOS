/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"pkgd.h"
#include<mbedtls/upstream/include/mbedtls/sha256.h>
#include<zipfs-name.h>
#include<zip.h>
#include<errno.h>
#include<fcntl.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<strings.h>
#include<sys/stat.h>
#include<unistd.h>

typedef struct archive_entries{
	char (*path)[ZIPFS_NAME_MAX];
	bool*directory;
	size_t count;
}archive_entries;

static unsigned char fold(unsigned char c){
	return c>='A'&&c<='Z'?(unsigned char)(c-'A'+'a'):c;
}

static bool same_component(const char*left,const char*right,size_t length){
	for(size_t i=0;i<length;i++)if(fold((unsigned char)left[i])!=fold((unsigned char)right[i]))return false;
	return true;
}

static size_t component_length(const char*path,size_t at){
	const char*slash=strchr(path+at,'/');
	return slash?(size_t)(slash-(path+at)):strlen(path+at)-at;
}

static bool path_collides(const char*left,const char*right){
	size_t a=0,b=0;
	for(;;){
		size_t al=component_length(left,a),bl=component_length(right,b);
		if(al!=bl||!same_component(left+a,right+b,al))return false;
		if(memcmp(left+a,right+b,al))return true;
		bool ae=left[a+al]==0,be=right[b+bl]==0;
		if(ae||be)return ae==be;
		a+=al+1,b+=bl+1;
	}
}

static bool path_depth_ok(const char*path){
	unsigned depth=1;
	for(const char*p=path;*p;p++)if(*p=='/'&&++depth>PKGD_PATH_DEPTH_MAX)return false;
	return true;
}

int pkgd_archive_hash(const void*data,size_t length,char hash[65]){
	unsigned char digest[32];
	if(mbedtls_sha256((const unsigned char*)data,length,digest,0)<0)return -1;
	for(size_t i=0;i<sizeof(digest);i++)snprintf(hash+i*2,3,"%02x",digest[i]);
	hash[64]=0;return 0;
}

static int read_all(int fd,void*buffer,size_t length){
	size_t used=0;
	while(used<length){
		ssize_t got=pread(fd,(char*)buffer+used,length-used,(off_t)used);
		if(got<=0)return -1;
		used+=(size_t)got;
	}
	return 0;
}

static int read_file(const char*path,void**data,size_t*length){
	struct stat st;int fd=open(path,O_RDONLY|O_NOFOLLOW|O_CLOEXEC);void*buffer;
	if(fd<0)return -1;
	if(fstat(fd,&st)<0||!S_ISREG(st.st_mode)||st.st_size<22||
	   (uint64_t)st.st_size>PKGD_ARCHIVE_MAX){close(fd);errno=EFBIG;return -1;}
	if(!(buffer=malloc((size_t)st.st_size))){close(fd);return -1;}
	if(read_all(fd,buffer,(size_t)st.st_size)<0){free(buffer);close(fd);errno=EIO;return -1;}
	close(fd);*data=buffer;*length=(size_t)st.st_size;return 0;
}

static int manifest_read(zip_t*archive,const char*name,char**data,size_t*length){
	zip_stat_t status;zip_file_t*file;
	if(zip_stat(archive,name,0,&status)<0||
	   !(status.valid&ZIP_STAT_SIZE)||status.size>PKGD_MANIFEST_MAX)return -1;
	if(!(file=zip_fopen(archive,name,0)))return -1;
	char*buffer=malloc((size_t)status.size+1U);
	if(!buffer){zip_fclose(file);return -1;}
	zip_int64_t got=zip_fread(file,buffer,(zip_uint64_t)status.size);
	int close_result=zip_fclose(file);
	if(got<(zip_int64_t)status.size||close_result!=0){free(buffer);errno=EIO;return -1;}
	buffer[status.size]=0;*data=buffer;*length=(size_t)status.size;return 0;
}

static int entry_find(const archive_entries*entries,const char*path,bool regular){
	const char*name=path[0]=='/'?path+1:path;
	for(size_t i=0;i<entries->count;i++)
		if(!strcmp(entries->path[i],name))return regular&&entries->directory[i]?-1:0;
	return -1;
}

static int entry_directory(const archive_entries*entries,const char*path){
	const char*name=path[0]=='/'?path+1:path;
	for(size_t i=0;i<entries->count;i++)
		if(!strcmp(entries->path[i],name))return entries->directory[i]?0:-1;
	return -1;
}

static int check_type(zip_uint8_t opsys,zip_uint32_t attributes,bool directory){
	zip_uint32_t mode=attributes>>16;
	if(opsys!=ZIP_OPSYS_UNIX)return -1;
	if(S_ISDIR(mode))return directory?0:-1;
	if(S_ISREG(mode))return directory?-1:0;
	return -1;
}

static int manifest_check(const pkgd_manifest*manifest,const archive_entries*entries){
	if((manifest->icon[0]&&entry_find(entries,manifest->icon,true)<0)||
	   (manifest->desktop_entry[0]&&entry_find(entries,manifest->desktop_entry,true)<0))return -1;
	for(size_t i=0;i<manifest->activity_count;i++){
		const pkgd_activity*activity=manifest->activities+i;
		if(entry_find(entries,activity->view,true)<0||
		   (activity->css[0]&&entry_find(entries,activity->css,true)<0)||
		   (activity->script[0]&&entry_find(entries,activity->script,true)<0)||
		   (activity->desktop_entry[0]&&entry_find(entries,activity->desktop_entry,true)<0))return -1;
	}
	for(size_t i=0;i<manifest->service_count;i++)
		if(entry_find(entries,manifest->services[i].entry,true)<0)return -1;
	for(size_t i=0;i<manifest->receiver_count;i++)
		if((manifest->receivers[i].script[0]&&entry_find(entries,manifest->receivers[i].script,true)<0)||
		   (manifest->receivers[i].entry[0]&&entry_find(entries,manifest->receivers[i].entry,true)<0))return -1;
	for (size_t i = 0; i < manifest->native_lib_count; i++) {
		if (entry_find(entries, manifest->native_libs[i], true) < 0)
			return -1;
	}
	for(size_t i=0;i<manifest->config_count;i++){
		const pkgd_config*config=manifest->configs+i;
		if(config->type==PKGD_CONFIG_TZDATA){
			if(!config->entry[0]||entry_directory(entries,config->entry)<0)return -1;
		}else if(config->entry[0]&&entry_find(entries,config->entry,true)<0)return -1;
		if(config->type==PKGD_CONFIG_APP)
			for(size_t j=0;j<config->activity_count;j++)
				if(entry_find(entries,config->activities[j],true)<0)return -1;
	}
	return 0;
}

static int desktop_read(zip_t*archive,const char*path,gui_desktop_entry*entry){
	char*data=NULL;size_t length=0;char id[GUI_DESKTOP_ENTRY_ID_MAX];
	int result=-1;
	if(!path||gui_desktop_entry_id_from_path(id,sizeof(id),path)<0)return -1;
	if(manifest_read(archive,path[0]=='/'?path+1:path,&data,&length)<0)return -1;
	if(length>=GUI_DESKTOP_ENTRY_FILE_MAX){errno=EFBIG;goto done;}
	if(gui_desktop_entry_parse(entry,data,length,id)<0)goto done;
	result=0;
done:
	free(data);return result;
}

static int desktop_fallback(pkgd_manifest*manifest){
	bool fill=!manifest->desktop.name[0];
	if(fill){
		if(!manifest->name[0]){errno=ENOMSG;return -1;}
		fprintf(stderr,"pkgd: %s: desktop entry has no Name, using the manifest label\n",
			manifest->id);
		strcpy(manifest->desktop.name,manifest->name);
		for(size_t i=0;i<manifest->localized_label_count;i++){
			const gui_desktop_entry_name*label=&manifest->localized_labels[i];bool present=false;
			for(size_t j=0;j<manifest->desktop.localized_count;j++)
				if(!strcasecmp(manifest->desktop.localized[j].locale,label->locale))present=true;
			if(present)continue;
			if(manifest->desktop.localized_count>=GUI_DESKTOP_ENTRY_NAMES_MAX){errno=E2BIG;return -1;}
			manifest->desktop.localized[manifest->desktop.localized_count++]=*label;
		}
	}
	return 0;
}

static bool linked_entry(zip_t*archive,zip_uint64_t index){
	zip_uint16_t length=0;
	const zip_uint8_t*extra=zip_file_extra_field_get_by_id(
		archive,index,0x000d,0,&length,ZIP_FL_CENTRAL|ZIP_FL_UNCHANGED
	);
	return extra&&length>12;
}

int pkgd_archive_validate_context(const void*data,size_t length,pkgd_manifest*manifest,
	char hash[65],const pkgd_manifest_context*context){
	archive_entries entries={0};
	zip_source_t*source=NULL;zip_t*archive=NULL;zip_error_t error;
	char*manifest_data=NULL;size_t manifest_length=0;
	uint64_t total=0;int result=-1;
	if(!data||!manifest||!hash||length<22||length>PKGD_ARCHIVE_MAX){errno=EINVAL;return -1;}
	zip_error_init(&error);
	if(!(source=zip_source_buffer_create(data,(zip_uint64_t)length,0,&error)))goto done;
	if(!(archive=zip_open_from_source(source,ZIP_RDONLY|ZIP_CHECKCONS,&error))){errno=EINVAL;goto done;}
	zip_int64_t count=zip_get_num_entries(archive,0);
	if(count<=0||count>PKGD_ENTRY_COUNT_MAX){errno=EFBIG;goto done;}
	entries.count=(size_t)count;
	entries.path=calloc(entries.count,sizeof(*entries.path));
	entries.directory=calloc(entries.count,sizeof(*entries.directory));
	if(!entries.path||!entries.directory){errno=ENOMEM;goto done;}
	for(zip_uint64_t i=0;i<(zip_uint64_t)count;i++){
		zip_stat_t status;zip_uint8_t opsys=0;zip_uint32_t attributes=0;
		const char*name=zip_get_name(archive,i,ZIP_FL_ENC_RAW);
		bool directory;
		if(!name||zip_stat_index(archive,i,ZIP_FL_UNCHANGED,&status)<0||
		   !(status.valid&ZIP_STAT_SIZE)||status.size>PKGD_ENTRY_MAX){errno=EFBIG;goto done;}
		for(const unsigned char*p=(const void*)name;*p;p++)if(*p>=128){errno=EINVAL;goto done;}
		if(zipfs_name_normalize(name,strlen(name),entries.path[i],sizeof(entries.path[i]),&directory)!=0){errno=EINVAL;goto done;}
		if(!path_depth_ok(entries.path[i])){errno=EINVAL;goto done;}
		if(zip_file_get_external_attributes(archive,i,ZIP_FL_UNCHANGED,&opsys,&attributes)<0){errno=EINVAL;goto done;}
		if(linked_entry(archive,i)){errno=EINVAL;goto done;}
		if(check_type(opsys,attributes,directory)<0){errno=EINVAL;goto done;}
		entries.directory[i]=directory;
		if(entries.directory[i]&&status.size){errno=EINVAL;goto done;}
		if((status.valid&ZIP_STAT_ENCRYPTION_METHOD)&&status.encryption_method!=ZIP_EM_NONE){errno=EINVAL;goto done;}
		if((status.valid&ZIP_STAT_COMP_METHOD)&&status.comp_method!=ZIP_CM_STORE&&status.comp_method!=ZIP_CM_DEFLATE){errno=EINVAL;goto done;}
		if(status.size>PKGD_EXPANDED_MAX-total||(total+=status.size)>PKGD_EXPANDED_MAX){errno=EFBIG;goto done;}
		for(size_t j=0;j<i;j++)if(path_collides(entries.path[j],entries.path[i])){errno=EEXIST;goto done;}
	}
	if(entry_find(&entries,"manifest.json",true)==0){
		if(manifest_read(archive,"manifest.json",&manifest_data,&manifest_length)<0){errno=EINVAL;goto done;}
		if(pkgd_manifest_parse_context(manifest,manifest_data,manifest_length,context)<0)goto done;
		if(manifest->desktop_entry[0]&&(desktop_read(archive,manifest->desktop_entry,
		   &manifest->desktop)<0||desktop_fallback(manifest)<0))goto done;
		for(size_t i=0;i<manifest->activity_count;i++)if(manifest->activities[i].desktop_entry[0]){
			gui_desktop_entry entry={0};
			if(desktop_read(archive,manifest->activities[i].desktop_entry,&entry)<0)goto done;
			/* The package runs as one user, which only its own entry names. */
			if(entry.session_identity){errno=EPERM;goto done;}
			if(!entry.name[0]){
				if(!manifest->name[0]){errno=ENOMSG;goto done;}
				strcpy(entry.name,manifest->name);
			}
		}
	}else{
		if(entry_find(&entries,"icon-theme.xml",true)<0){errno=EINVAL;goto done;}
		if(manifest_read(archive,"icon-theme.xml",&manifest_data,&manifest_length)<0){errno=EINVAL;goto done;}
		if(pkgd_manifest_legacy_icon(manifest,manifest_data,manifest_length,"archive.zip")<0)goto done;
	}
	if(manifest_check(manifest,&entries)<0){errno=EINVAL;goto done;}
	if(pkgd_archive_hash(data,length,hash)<0)goto done;
	result=0;
done:
	free(manifest_data);free(entries.directory);free(entries.path);
	if(archive){zip_discard(archive);source=NULL;}
	if(source)zip_source_free(source);
	zip_error_fini(&error);
	return result;
}

int pkgd_archive_validate(const void*data,size_t length,pkgd_manifest*manifest,char hash[65]){
	return pkgd_archive_validate_context(data,length,manifest,hash,NULL);
}

int pkgd_read_archive(const char*path,pkgd_manifest*manifest,char hash[65]){
	void*data=NULL;size_t length=0;int result;
	if(read_file(path,&data,&length)<0)return -1;
	result=pkgd_archive_validate(data,length,manifest,hash);
	free(data);return result;
}

static int archive_mkdir_parents(int directory,const char*path){
	char parent[ZIPFS_NAME_MAX];size_t length=strlen(path);
	if(length>=sizeof(parent)){errno=ENAMETOOLONG;return -1;}
	memcpy(parent,path,length+1U);
	for(char*at=parent;*at;at++)if(*at=='/'){
		*at=0;
		if(mkdirat(directory,parent,0755)<0&&errno!=EEXIST)return -1;
		*at='/';
	}
	return 0;
}

static int archive_write(int fd,const void*data,size_t length){
	size_t used=0;
	while(used<length){
		ssize_t wrote=write(fd,(const char*)data+used,length-used);
		if(wrote<0&&errno==EINTR)continue;
		if(wrote<=0)return -1;
		used+=(size_t)wrote;
	}
	return 0;
}

static int archive_extract_entry(zip_t*archive,zip_uint64_t index,
	const char*path,bool directory,int destination,size_t*total)
{
	zip_stat_t status;zip_file_t*file=NULL;
	zip_uint8_t opsys=0;zip_uint32_t attributes=0;
	unsigned char buffer[4096];int fd=-1,result=-1,failure=0;bool created=false;
	if(zip_stat_index(archive,index,ZIP_FL_UNCHANGED,&status)<0||
	   !(status.valid&ZIP_STAT_SIZE)||status.size>PKGD_ENTRY_MAX||
	   status.size>PKGD_EXPANDED_MAX-*total||
	   zip_file_get_external_attributes(archive,index,ZIP_FL_UNCHANGED,&opsys,&attributes)<0||
	   linked_entry(archive,index)||check_type(opsys,attributes,directory)<0){
		errno=EINVAL;return -1;
	}
	if(archive_mkdir_parents(destination,path)<0)return -1;
	if(directory){
		if(mkdirat(destination,path,0755)<0&&errno!=EEXIST)return -1;
		*total+=(size_t)status.size;
		return 0;
	}
	if((fd=openat(destination,path,O_WRONLY|O_CREAT|O_EXCL|O_NOFOLLOW|O_CLOEXEC,0444))<0)
		return -1;
	created=true;
	if(!(file=zip_fopen_index(archive,index,0))){failure=errno?errno:EIO;goto done;}
	for(;;){
		zip_int64_t got=zip_fread(file,buffer,sizeof(buffer));
		if(got<0||(got>0&&archive_write(fd,buffer,(size_t)got)<0)){
			failure=errno?errno:EIO;goto done;
		}
		if(!got)break;
	}
	if(zip_fclose(file)!=0){file=NULL;failure=EIO;goto done;}
	file=NULL;
	if(fchmod(fd,0444)<0||fsync(fd)<0){failure=errno;goto done;}
	*total+=(size_t)status.size;result=0;
done:
	if(result<0&&!failure)failure=EIO;
	if(file)zip_fclose(file);
	if(fd>=0)close(fd);
	if(result<0){
		if(created)unlinkat(destination,path,0);
		errno=failure;
	}
	return result;
}

int pkgd_archive_extract(const void*data,size_t length,const char*entry,int directory){
	zip_t*archive=NULL;zip_source_t*source=NULL;zip_error_t error;
	size_t prefix,total=0;bool found=false;
	int result=-1,failure=0;
	if(!data||!length||!entry||entry[0]!='/'||!entry[1]){errno=EINVAL;return -1;}
	prefix=strlen(entry+1);
	if(prefix>=ZIPFS_NAME_MAX){errno=ENAMETOOLONG;return -1;}
	zip_error_init(&error);
	if(!(source=zip_source_buffer_create(data,length,0,&error))){errno=EINVAL;goto done;}
	if(!(archive=zip_open_from_source(source,ZIP_RDONLY|ZIP_CHECKCONS,&error))){
		zip_source_free(source);source=NULL;errno=EINVAL;goto done;
	}
	source=NULL;
	zip_int64_t count=zip_get_num_entries(archive,0);
	if(count<=0||count>PKGD_ENTRY_COUNT_MAX){errno=EFBIG;goto done;}
	for(zip_uint64_t i=0;i<(zip_uint64_t)count;i++){
		const char*name=zip_get_name(archive,i,ZIP_FL_ENC_RAW),*relative;
		char normalized[ZIPFS_NAME_MAX];bool is_directory;
		if(!name||zipfs_name_normalize(name,strlen(name),normalized,sizeof(normalized),
		   &is_directory)!=0||!path_depth_ok(normalized)){errno=EINVAL;goto done;}
		if(strncmp(normalized,entry+1,prefix))continue;
		if(normalized[prefix]==0){
			if(!is_directory){errno=EINVAL;goto done;}
			found=true;continue;
		}
		if(normalized[prefix]!='/')continue;
		relative=normalized+prefix+1U;
		if(!*relative){errno=EINVAL;goto done;}
		if(archive_extract_entry(archive,i,relative,is_directory,directory,&total)<0)
			goto done;
	}
	if(!found){errno=ENOENT;goto done;}
	result=0;
done:
	failure=result<0?errno:0;
	if(archive)zip_discard(archive);
	if(source)zip_source_free(source);
	zip_error_fini(&error);
	if(result<0)errno=failure;
	return result;
}

int pkgd_archive_extract_file(
	const void *data, size_t length, const char *entry,
	int directory, const char *dest_name, mode_t mode, bool require_elf
)
{
	zip_t *archive = NULL;
	zip_source_t *source = NULL;
	zip_file_t *file = NULL;
	zip_stat_t status;
	zip_uint8_t opsys = 0;
	zip_uint32_t attributes = 0;
	zip_error_t error;
	unsigned char buffer[4096];
	int fd = -1, result = -1, failure = 0;
	bool created = false;
	size_t total = 0;

	if (!data || !length || !entry || entry[0] != '/' || !entry[1] ||
	    !dest_name || !dest_name[0] || strchr(dest_name, '/')) {
		errno = EINVAL;
		return -1;
	}
	zip_error_init(&error);
	source = zip_source_buffer_create(data, length, 0, &error);
	if (!source) {
		errno = EINVAL;
		goto done;
	}
	archive = zip_open_from_source(source, ZIP_RDONLY | ZIP_CHECKCONS, &error);
	if (!archive) {
		zip_source_free(source);
		source = NULL;
		errno = EINVAL;
		goto done;
	}
	source = NULL;
	if (zip_stat(archive, entry + 1, ZIP_FL_ENC_RAW | ZIP_FL_UNCHANGED,
		     &status) < 0 ||
	    !(status.valid & (ZIP_STAT_SIZE | ZIP_STAT_INDEX)) ||
	    status.size == 0 || status.size > PKGD_ENTRY_MAX ||
	    zip_file_get_external_attributes(archive, status.index,
					     ZIP_FL_UNCHANGED,
					     &opsys, &attributes) < 0 ||
	    linked_entry(archive, status.index) ||
	    check_type(opsys, attributes, false) < 0) {
		errno = EINVAL;
		goto done;
	}
	fd = openat(directory, dest_name,
		    O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC,
		    mode);
	if (fd < 0)
		goto done;
	created = true;
	file = zip_fopen_index(archive, status.index, 0);
	if (!file) {
		failure = errno ? errno : EIO;
		goto done;
	}
	for (;;) {
		zip_int64_t got = zip_fread(file, buffer, sizeof(buffer));

		if (got < 0) {
			failure = errno ? errno : EIO;
			goto done;
		}
		if (got == 0)
			break;
		if (total == 0 && require_elf) {
			if (got < 4 || buffer[0] != 0x7f ||
			    buffer[1] != 'E' || buffer[2] != 'L' ||
			    buffer[3] != 'F') {
				failure = ENOEXEC;
				goto done;
			}
		}
		if (archive_write(fd, buffer, (size_t)got) < 0) {
			failure = errno ? errno : EIO;
			goto done;
		}
		total += (size_t)got;
	}
	if (zip_fclose(file) != 0) {
		file = NULL;
		failure = EIO;
		goto done;
	}
	file = NULL;
	if (total != (size_t)status.size || fchmod(fd, mode) < 0 ||
	    fsync(fd) < 0) {
		failure = errno ? errno : EIO;
		goto done;
	}
	result = 0;
done:
	if (result < 0 && !failure)
		failure = errno ? errno : EIO;
	if (file)
		zip_fclose(file);
	if (fd >= 0)
		close(fd);
	if (result < 0 && created)
		unlinkat(directory, dest_name, 0);
	if (archive)
		zip_discard(archive);
	if (source)
		zip_source_free(source);
	zip_error_fini(&error);
	if (result < 0)
		errno = failure;
	return result;
}
