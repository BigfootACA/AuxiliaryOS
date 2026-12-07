/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<ctype.h>
#include<errno.h>
#include<fcntl.h>
#include<inttypes.h>
#include<ipcbus.h>
#include<stdbool.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<sys/capability.h>
#include<sys/ioctl.h>
#include<sys/stat.h>
#include<unistd.h>
#include<auxinstall/errors.h>
#include<auxinstall/meta.h>
#include<auxinstall/slot-backend.h>
#include<install-stream.h>
#include<gpt.h>
#include<bootctrl.h>

#define PRIORITY BOOTCTRL_SLOT_PRIORITY
#define ACTIVE BOOTCTRL_SLOT_ACTIVE
#define RETRY BOOTCTRL_SLOT_RETRY
#define SUCCESSFUL BOOTCTRL_SLOT_SUCCESSFUL
#define UNBOOTABLE BOOTCTRL_SLOT_UNBOOTABLE
#define LOCK_PATH "/run/bootctrl.lock"
#define BLKSSZGET 0x1268U
#define BLKROGET 0x125eU

typedef enum operation {
	STATUS, MARK, ACTIVATE, ACTIVATE_VERIFIED, SLOT_CHECK, REBOOT_OTHER,
	STAGE_VERIFIED, BOOT_FAILED
} operation;

typedef struct disk {
	char*path;
	gpt*table;
	int fd;
	dev_t device;
	bool writable,changed;
	uint64_t instance;
	unsigned int gpt_status;
	bool boot_lun_valid;
	uint8_t boot_lun;
	char name[64];
} disk;

typedef struct devices {
	disk*disks;
	size_t count;
} devices;

typedef struct boot_options {
	int slot;
	bool disabled,dry,ufs;
} boot_options;

static int slot_number(const char*value,size_t length){
	if(length==2&&value[0]=='_')value++,length--;
	if(length!=1||(*value!='a'&&*value!='b'))return -1;
	return *value-'a';
}

typedef struct slot_entry {
	disk*disk;
	size_t index;
	gpt_entry entry;
} slot_entry;

static int fail(int error){
	errno=error;
	return -1;
}

static bool slot_write_capable(void)
{
	struct __user_cap_header_struct header = {
		.version = _LINUX_CAPABILITY_VERSION_3,
		.pid = 0,
	};
	struct __user_cap_data_struct data[2] = {0};

	return !capget(&header, data) &&
		(data[CAP_SYS_BOOT / 32U].effective &
			(1U << (CAP_SYS_BOOT % 32U)));
}

static int boot_options_read(int bus,boot_options*options){
	ipcbus_result result={0};
	options->slot=-1;
	if(ipcbus_read_property(bus,"/kernel/boot","CommandLine",&result)<0)return -1;
	const char*p=ipcbus_view_string(result.value,NULL);
	int r=p?0:EPROTO;
	if(p){
		int current=bootctrl_get_current_slot(p);
		if(current>=0)options->slot=current;
		else if(current!= -ENOENT)r=-current;
	}
	while(!r&&*p){
		while(isspace((unsigned char)*p))p++;
		const char*end=p;
		while(*end&&!isspace((unsigned char)*end))end++;
		static const char bootdev[]="androidboot.bootdevice=";
		size_t length=end-p;
		if(length==12&&!memcmp(p,"bootctrl=off",12))options->disabled=true;
		else if(length==16&&!memcmp(p,"bootctrl=dry-run",16))options->dry=true;
		else if(length>=sizeof(bootdev)-1&&!memcmp(p,bootdev,sizeof(bootdev)-1)&&
			memmem(p+sizeof(bootdev)-1,length-sizeof(bootdev)+1,"ufs",3))options->ufs=true;
		p=end;
	}
	ipcbus_result_release(bus,&result);
	return r?fail(r):0;
}

static int load_disk(devices*set,const char*path,bool write,uint64_t instance,
	bool boot_lun_valid,uint8_t boot_lun){
	int fd=open(path,(write?O_RDWR:O_RDONLY)|O_CLOEXEC),ro=0;
	bool writable=write&&fd>=0;
	struct stat st;
	gpt*table=NULL;
	int error;
	unsigned int gpt_status = 0;
	if(fd<0&&write&&(errno==EROFS||errno==EACCES))fd=open(path,O_RDONLY|O_CLOEXEC);
	if(fd<0)return -1;
	if(fstat(fd,&st)<0)goto error;
	if(!S_ISBLK(st.st_mode)){errno=ENOTBLK;goto error;}
	for(size_t i=0;i<set->count;i++)if(set->disks[i].device==st.st_rdev){
		close(fd);
		return 0;
	}
	if (!write) {
		if (gpt_load(fd, 0, &table) < 0)
			goto error;
	} else {
		/* Degraded reads are a probe only; repair follows ownership proof. */
		if (gpt_load_ex(fd, 0, GPT_LOAD_DEGRADED, &table, &gpt_status) < 0)
			goto error;
	}
	if(writable&&(ioctl(fd,BLKROGET,&ro)<0||ro))writable=false;
	disk*next=realloc(set->disks,(set->count+1)*sizeof(*next));
	if(!next)goto error;
	set->disks=next;
	char*name=strdup(path);
	if(!name)goto error;
	set->disks[set->count++]=(disk){.path=name,.table=table,.fd=fd,
		.device=st.st_rdev,.writable=writable,.instance=instance,
		.gpt_status = gpt_status,
		.boot_lun_valid=boot_lun_valid,.boot_lun=boot_lun};
	strncpy(set->disks[set->count-1].name,
		strrchr(name,'/') ? strrchr(name,'/') + 1 : name,
		sizeof(set->disks[set->count-1].name)-1);
	return 0;
error:
	error=errno;
	gpt_free(table);
	close(fd);
	return fail(error);
}

static int scan_disks(int bus,devices*set,bool write){
	ipcbus_writer query={0};
	ipcbus_result result={0};
	int error=0;
	bool more;
	ipcbus_writer_init(&query,NULL,0);
	do{
		int r=query.len?
			ipcbus_call_method_writer(bus,"/kernel/block","BlockListPage",&query,&result):
			ipcbus_call_method(bus,"/kernel/block","BlockListPage",NULL,&result);
		if(r<0||result.status<0){error=r<0?errno:-result.status;break;}
		ipcbus_view entries=ipcbus_view_get(result.value,"entries");
		ipcbus_view next=ipcbus_view_get(result.value,"next");
		if(ipcbus_view_type(entries)!=IPCBUS_TYPE_ARRAY||!next.at){error=EPROTO;break;}
		for(size_t i=0;i<ipcbus_view_count(entries);i++){
			ipcbus_view entry=ipcbus_view_at(entries,i);
			bool removable;
			int64_t instance,boot_lun;
			if(!ipcbus_view_is_null(ipcbus_view_get(entry,"parent")))continue;
			if(!ipcbus_view_bool(ipcbus_view_get(entry,"removable"),&removable)){error=EPROTO;break;}
			if(removable)continue;
			if(!ipcbus_view_int(ipcbus_view_get(entry,"instance"),&instance) ||
				instance<0){error=EPROTO;break;}
			bool boot_lun_valid=ipcbus_view_int(
				ipcbus_view_get(entry,"boot_lun"),&boot_lun) &&
				boot_lun>=1 && boot_lun<=2;
			const char*name=ipcbus_view_string(ipcbus_view_get(entry,"name"),NULL);
			char path[256];
			if(!name||!*name||strchr(name,'/')||snprintf(path,sizeof(path),"/dev/%s",name)>=(int)sizeof(path)){
				error=EPROTO;
				break;
			}
			if(load_disk(set,path,write,(uint64_t)instance,boot_lun_valid,
				(uint8_t)boot_lun)<0){
				error=errno;
				if(error==ENOMEM||error==EMFILE||error==ENFILE){
					fprintf(stderr,"bootctrl: %s: %s\n",path,strerror(error));
					break;
				}
				if(error==ENODATA||error==EILSEQ)
					fprintf(stderr,"bootctrl: skipping %s: invalid GPT\n",path);
				else
					fprintf(stderr,"bootctrl: warning: skipping %s: %s\n",path,strerror(error));
				error=0;
			}
		}
		more=!ipcbus_view_is_null(next);
		ipcbus_writer_reset(&query);
		if(more&&!error){
			ipcbus_write_map_begin(&query);
			ipcbus_write_key(&query,"cursor");
			ipcbus_write_view(&query,next);
			ipcbus_write_map_end(&query);
			if(query.error)error=query.error;
		}
		ipcbus_result_release(bus,&result);
	}while(more&&!error);
	ipcbus_result_release(bus,&result);
	ipcbus_writer_fini(&query);
	return error?fail(error):0;
}

static int inventory(devices*set,int current,slot_entry slots[2],bool list);

static int measure_entry(disk*d,const gpt_entry*entry,
	install_stream_measurement*measurement)
{
	int sector=512;
	if(ioctl(d->fd,BLKSSZGET,&sector)<0||sector<512)
		sector=512;
	return install_stream_measure_fd(INSTALL_STREAM_TARGET_RANGE,d->fd,
		entry->first_lba*(uint64_t)sector,
		(entry->last_lba-entry->first_lba+1U)*(uint64_t)sector,
		measurement);
}

static int read_slot_manifest(struct aux_install_slot_manifest *manifest,
	uint8_t digest[AUX_INSTALL_SHA256_SIZE])
{
	uint8_t *data;
	size_t size = 0, signed_size = 0;
	int meta, error;

	if (!manifest || !digest)
		return -EINVAL;
	data = malloc(AUX_INSTALL_MANIFEST_ENVELOPE_MAX);
	if (!data)
		return -ENOMEM;
	meta = open(AUX_INSTALL_META_PATH, O_RDONLY | O_DIRECTORY |
		O_NOFOLLOW | O_CLOEXEC);
	if (meta < 0) {
		error = -errno;
		free(data);
		return error;
	}
	error = aux_install_meta_read(meta, AUX_INSTALL_META_MANIFEST_NAME,
		data, AUX_INSTALL_MANIFEST_MAX, &size);
	if (error > 0)
		error = -EILSEQ;
	if (error) {
		free(data);
		close(meta);
		return error;
	}
	error = aux_install_slot_manifest_digest(data, size, manifest, digest);
	if (error > 0)
		error = -EILSEQ;
	if (error)
		goto out;
	error = aux_install_meta_read(meta, AUX_INSTALL_META_SIGNED_MANIFEST_NAME,
		data, AUX_INSTALL_MANIFEST_ENVELOPE_MAX, &signed_size);
	if (!error)
		error = aux_install_manifest_digest(data, signed_size, digest);
	if (error > 0)
		error = -EILSEQ;
out:
	free(data);
	close(meta);
	return error;
}

static int read_activation_record(int bus, disk *d,
	struct aux_slot_activation_record *record)
{
	struct aux_slot_backend *backend;
	struct aux_slot_transaction_ops operations;
	int meta, journal, error;

	(void)bus;
	if (!d || !record)
		return -EINVAL;
	meta = open(AUX_INSTALL_META_PATH, O_RDONLY | O_DIRECTORY |
		O_NOFOLLOW | O_CLOEXEC);
	if (meta < 0)
		return -errno;
	journal = openat(meta, "slot-transaction.journal", O_RDONLY |
		O_CLOEXEC | O_NOFOLLOW);
	if (journal < 0) {
		error = -errno;
		close(meta);
		return error;
	}
	backend = calloc(1, sizeof(*backend));
	if (!backend) {
		close(journal);
		close(meta);
		return -ENOMEM;
	}
	error = aux_slot_backend_init(backend, d->fd, -1, d->instance,
		journal, d->name);
	if (!error) {
		operations = aux_slot_backend_operations(backend);
		error = operations.activation_read(operations.opaque, record);
	}
	aux_slot_backend_close(backend);
	free(backend);
	close(journal);
	close(meta);
	return error;
}

static bool activation_in_flight(unsigned int target)
{
	struct aux_slot_activation_record record;
	int meta, journal;
	ssize_t count;

	meta = open(AUX_INSTALL_META_PATH, O_RDONLY | O_DIRECTORY |
		O_NOFOLLOW | O_CLOEXEC);
	if (meta < 0)
		return false;
	journal = openat(meta, "slot-transaction.journal", O_RDONLY |
		O_CLOEXEC | O_NOFOLLOW);
	close(meta);
	if (journal < 0)
		return false;
	count = pread(journal, &record, sizeof(record),
		AUX_SLOT_ACTIVATION_RECORD_OFFSET);
	close(journal);
	return count == (ssize_t)sizeof(record) &&
		aux_slot_activation_valid(&record) && record.target_slot == target;
}

static int boot_completed_gate(int bus, disk *d, unsigned current)
{
	struct aux_install_slot_manifest manifest;
	struct aux_slot_activation_record activation;
	uint8_t digest[AUX_INSTALL_SHA256_SIZE];
	int error;

	(void)bus;
	if (current >= AUX_SLOT_COUNT)
		return -EINVAL;
	error = read_slot_manifest(&manifest, digest);
	if (error)
		return error;
	error = read_activation_record(bus, d, &activation);
	if (error)
		return error;
	if (activation.state != AUX_SLOT_ACTIVATION_COMPLETE ||
		activation.target_slot != current ||
		memcmp(activation.install_id, manifest.install_id,
			sizeof(activation.install_id)) ||
		memcmp(activation.manifest_sha256, digest, sizeof(digest)))
		return -EUCLEAN;
	return 0;
}

static int slot_check_json(int bus, disk *d, slot_entry slots[2], int cmdline_slot,
	bool emit)
{
	static const char*const bases[]={"boot","init_boot","vendor_boot",
		"dtbo","vbmeta"};
	unsigned int current = 0;
	uint64_t attributes[AUX_SLOT_COUNT];
	uint8_t boot_lun = 0;
	struct aux_install_slot_manifest manifest;
	uint8_t manifest_digest[AUX_INSTALL_SHA256_SIZE];
	int manifest_error;
	bool have_manifest;

	manifest_error = read_slot_manifest(&manifest, manifest_digest);
	have_manifest = !manifest_error;
	if (manifest_error && manifest_error != -ENOENT)
		return fail(manifest_error < 0 ? -manifest_error : EILSEQ);
	(void)manifest_digest;
	for(unsigned i=0;i<2;i++)
		if(slots[i].entry.attributes&AUX_SLOT_ACTIVE_BIT)current=i;
	if (cmdline_slot < 0 || (unsigned int)cmdline_slot != current)
		return fail(ESTALE);
	for(unsigned i=0;i<AUX_SLOT_COUNT;i++)
		attributes[i]=slots[i].entry.attributes;
	if(aux_slot_validate_pair(attributes,current)<0)
		return fail(EPERM);
	if (d->boot_lun_valid) {
		struct aux_slot_backend *backend = calloc(1, sizeof(*backend));
		struct aux_slot_transaction_ops operations;

		if (!backend)
			return fail(ENOMEM);
		if (aux_slot_backend_init(backend, d->fd, bus, d->instance, -1,
			d->name) < 0) {
			free(backend);
			return fail(ENOTSUP);
		}
		operations = aux_slot_backend_operations(backend);
		if (operations.boot_lun_read(operations.opaque, &boot_lun) < 0) {
			aux_slot_backend_close(backend);
			free(backend);
			return fail(EIO);
		}
		if (boot_lun != current + 1U) {
			aux_slot_backend_close(backend);
			free(backend);
			return fail(ESTALE);
		}
		aux_slot_backend_close(backend);
		free(backend);
	}
	if (emit) {
		printf("{\"version\":1,\"current_slot\":\"%c\",",
			'a'+current);
		if(d->boot_lun_valid)
			printf("\"boot_lun\":%u,", boot_lun);
		else
			printf("\"boot_lun\":null,");
		printf("\"reference_manifest\":\"%s\",\"partitions\":[",
			have_manifest ? "slot-manifest.json" : "none");
	}
	for(unsigned i=0;i<sizeof(bases)/sizeof(*bases);i++){
		char name[64];
		gpt_entry entry;
		install_stream_measurement measurement;
		install_stream_measurement image_measurement;
		uint64_t image_bytes, partition_bytes;
		const uint8_t *image_sha256, *partition_sha256;
		if(snprintf(name,sizeof(name),"%s_%c",bases[i],'a'+current)>=
			(int)sizeof(name)||gpt_count(d->table)==0)
			return fail(EOVERFLOW);
		bool found=false;
		for(size_t j=0;j<gpt_count(d->table);j++)
			if(gpt_get(d->table,j,&entry)==0&&!strcmp(entry.name,name)){
				found=true;break;
			}
		if(!found||measure_entry(d,&entry,&measurement)<0)
			return fail(EIO);
		image_bytes = measurement.length;
		image_sha256 = measurement.sha256;
		partition_bytes = measurement.length;
		partition_sha256 = measurement.sha256;
		if (have_manifest) {
			const struct aux_install_slot_manifest_partition *expected =
				&manifest.partitions[i];
			int sector = 512;
			uint64_t first;

			if (ioctl(d->fd, BLKSSZGET, &sector) < 0 || sector < 512)
				sector = 512;
			first = entry.first_lba * (uint64_t)sector;

			if (expected->partition_bytes != measurement.length ||
				memcmp(expected->partition_sha256, measurement.sha256,
					sizeof(expected->partition_sha256)))
				return fail(EILSEQ);
			image_bytes = expected->image_bytes;
			image_sha256 = expected->image_sha256;
			partition_bytes = expected->partition_bytes;
			partition_sha256 = expected->partition_sha256;
			if (image_bytes > measurement.length ||
				install_stream_measure_fd(INSTALL_STREAM_TARGET_RANGE, d->fd,
					first, image_bytes, &image_measurement) < 0 ||
				image_measurement.length != image_bytes ||
				memcmp(image_measurement.sha256, image_sha256,
					sizeof(image_measurement.sha256)))
				return fail(EILSEQ);
		}
		if (emit) {
			if(i)putchar(',');
			printf("{\"name\":\"%s\",\"image_bytes\":%llu,"
				"\"image_sha256\":\"",
				name,(unsigned long long)image_bytes);
			for(unsigned j=0;j<sizeof(measurement.sha256);j++)
				printf("%02x",image_sha256[j]);
			printf("\",\"partition_bytes\":%llu,\"partition_sha256\":\"",
				(unsigned long long)partition_bytes);
			for(unsigned j=0;j<sizeof(measurement.sha256);j++)
				printf("%02x",partition_sha256[j]);
			printf("\"}");
		}
	}
	if (emit)
		puts("]}");
	return 0;
}

static int run_reboot_slot(int bus,devices*set,int requested_target,
	bool dry,bool execute)
{
	slot_entry slots[2]={0};
	disk*d;
	unsigned source,target;
	int meta=-1,journal=-1,error;
	struct aux_slot_backend *backend = NULL;
	struct aux_slot_transaction transaction;
	struct aux_slot_transaction_ops operations;
	if(!set->count||inventory(set,-1,slots,false)<0||!slots[0].disk||
		!slots[1].disk||slots[0].disk!=slots[1].disk)
		return fail(ENOTSUP);
	d=slots[0].disk;
	if(!d->boot_lun_valid)
		return fail(ENOTSUP);
	for(source=0;source<AUX_SLOT_COUNT;source++)
		if(slots[source].entry.attributes&AUX_SLOT_ACTIVE_BIT)break;
	if(source>=AUX_SLOT_COUNT||d->boot_lun!=(uint8_t)(source+1U))
		return fail(EPERM);
	target=source^1U;
	if(requested_target>=0){
		if((unsigned)requested_target>=AUX_SLOT_COUNT)
			return fail(EINVAL);
		if((unsigned)requested_target==source)
			return 0;
		target=(unsigned)requested_target;
	}
	if(!aux_slot_plan_reboot_other((uint64_t[]){
		slots[0].entry.attributes,slots[1].entry.attributes},source,
		d->boot_lun,&transaction))
		;
	else
		return fail(EPERM);
	if(transaction.target_slot!=target)
		return fail(EPERM);
	if (execute) {
		meta = open(AUX_INSTALL_META_PATH, O_RDONLY | O_DIRECTORY |
			O_NOFOLLOW | O_CLOEXEC);
		if (meta < 0)
			return fail(errno);
		journal = openat(meta, "slot-transaction.journal", O_RDWR | O_CREAT |
			O_CLOEXEC | O_NOFOLLOW, 0600);
		if (journal < 0) {
			error = errno;
			close(meta);
			return fail(error);
		}
	}
	backend = calloc(1, sizeof(*backend));
	if (!backend)
		error = -ENOMEM;
	else
		error=aux_slot_backend_init(backend,d->fd,bus,d->instance,
			journal,d->name);
	if(!error){
		operations=aux_slot_backend_operations(backend);
		error=aux_slot_transaction_run(&transaction,&operations,dry);
		aux_slot_backend_close(backend);
	}
	free(backend);
	if(journal>=0)close(journal);
	if(meta>=0)close(meta);
	return error?fail(-error):0;
}

static int run_reboot_other(int bus,devices*set,bool dry,bool execute)
{
	return run_reboot_slot(bus,set,-1,dry,execute);
}

static int change(slot_entry*slot, uint64_t attributes);
static int apply_changes(devices *set);

static int run_stage_verified(int bus, devices *set, int requested_target,
	bool dry)
{
	slot_entry slots[2] = {0};
	uint64_t current[AUX_SLOT_COUNT], staged[AUX_SLOT_COUNT];
	uint64_t verified[AUX_SLOT_COUNT];
	unsigned int source, target;

	(void)bus;

	if (!set->count || inventory(set, -1, slots, false) < 0 ||
		!slots[0].disk || !slots[1].disk ||
		slots[0].disk != slots[1].disk)
		return fail(ENOTSUP);
	if (requested_target < 0 ||
		(unsigned int)requested_target >= AUX_SLOT_COUNT)
		return fail(EINVAL);
	source = AUX_SLOT_COUNT;
	for (unsigned int index = 0; index < AUX_SLOT_COUNT; index++) {
		current[index] = slots[index].entry.attributes;
		if (current[index] & AUX_SLOT_ACTIVE_BIT) {
			if (source != AUX_SLOT_COUNT)
				return fail(ESTALE);
			source = index;
		}
	}
	if (source >= AUX_SLOT_COUNT)
		return fail(ESTALE);
	target = (unsigned int)requested_target;
	if (target == source || aux_slot_plan_new_install(current, source, target,
		false, staged, verified))
		return fail(EPERM);
	(void)verified;
	if (change(&slots[0], staged[0]) < 0 || change(&slots[1], staged[1]) < 0)
		return -1;
	if (dry) {
		puts("bootctrl: dry run");
		return 0;
	}
	if (apply_changes(set) < 0)
		return -1;
	puts("bootctrl: staged slot remains unbootable until verification");
	return 0;
}

static unsigned int no_firmware_count(void *opaque)
{
	(void)opaque;
	return 0;
}

static int run_boot_failure(int bus, devices *set, bool dry, bool ufs)
{
	slot_entry slots[2] = {0};
	disk *disk;
	struct aux_slot_backend *backend = NULL;
	struct aux_slot_transaction_ops operations;
	struct aux_slot_transaction transaction;
	uint64_t current[AUX_SLOT_COUNT], next[AUX_SLOT_COUNT];
	unsigned int source, fallback;
	bool use_boot_lun;
	int meta = -1, journal = -1, error;

	if (!set->count || inventory(set, -1, slots, false) < 0 ||
		!slots[0].disk || !slots[1].disk)
		return fail(ENOTSUP);
	disk = slots[0].disk;
	if (!ufs && slots[0].disk != slots[1].disk)
		return fail(ENOTSUP);
	use_boot_lun = ufs && disk->boot_lun_valid &&
		slots[0].disk == slots[1].disk;
	if (ufs && (!use_boot_lun || disk->boot_lun == 0))
		return fail(ENOTSUP);
	source = AUX_SLOT_COUNT;
	for (unsigned int index = 0; index < AUX_SLOT_COUNT; index++) {
		current[index] = slots[index].entry.attributes;
		if (current[index] & AUX_SLOT_ACTIVE_BIT) {
			if (source != AUX_SLOT_COUNT)
				return fail(ESTALE);
			source = index;
		}
	}
	if (source >= AUX_SLOT_COUNT)
		return fail(ESTALE);
	error = aux_slot_plan_boot_failure(current, source, next, &fallback);
	if (error)
		return fail(-error);
	if (ufs && disk->boot_lun != source + 1U)
		return fail(ESTALE);
	if (!use_boot_lun) {
		if (change(&slots[0], next[0]) < 0 ||
			change(&slots[1], next[1]) < 0)
			return -1;
		if (dry) {
			puts("bootctrl: dry run");
			return 0;
		}
		if (apply_changes(set) < 0)
			return -1;
		puts(fallback == source ?
			"bootctrl: decremented failed-slot retry budget" :
			"bootctrl: failed slot rolled back");
		return 0;
	}
	if (disk->boot_lun != source + 1U)
		return fail(ESTALE);
	if (fallback == source) {
		if (change(&slots[0], next[0]) < 0 || change(&slots[1], next[1]) < 0)
			return -1;
		if (dry) {
			puts("bootctrl: dry run");
			return 0;
		}
		if (apply_changes(set) < 0)
			return -1;
		puts("bootctrl: decremented failed-slot retry budget");
		return 0;
	}
	transaction = (struct aux_slot_transaction){
		.old_attributes = {current[0], current[1]},
		.new_attributes = {next[0], next[1]},
		.source_slot = source,
		.target_slot = fallback,
		.old_boot_lun = disk->boot_lun,
		.target_boot_lun = (uint8_t)(fallback + 1U),
	};
	if (!dry) {
		meta = open(AUX_INSTALL_META_PATH, O_RDONLY | O_DIRECTORY |
			O_NOFOLLOW | O_CLOEXEC);
		if (meta < 0)
			return fail(errno);
		journal = openat(meta, "slot-transaction.journal", O_RDWR | O_CREAT |
			O_CLOEXEC | O_NOFOLLOW, 0600);
		if (journal < 0) {
			error = errno;
			close(meta);
			return fail(error);
		}
	}
	backend = calloc(1, sizeof(*backend));
	if (!backend)
		error = -ENOMEM;
	else
		error = aux_slot_backend_init(backend, disk->fd, bus, disk->instance,
			journal, disk->name);
	if (!error) {
		operations = aux_slot_backend_operations(backend);
		operations.firmware_count = no_firmware_count;
		error = aux_slot_transaction_run(&transaction, &operations, dry);
		aux_slot_backend_close(backend);
	}
	free(backend);
	if (journal >= 0)
		close(journal);
	if (meta >= 0)
		close(meta);
	if (error)
		return fail(-error);
	puts(dry ? "bootctrl: dry run" : "bootctrl: failed slot rolled back");
	return 0;
}

static int run_verified_slot(int bus, devices *set, int requested_target,
	bool dry, bool execute)
{
	slot_entry slots[2] = {0};
	disk *disk;
	unsigned source, target;
	int meta = -1, journal = -1, error;
	struct aux_slot_backend *backend = NULL;
	struct aux_slot_transaction transaction;
	struct aux_slot_transaction_ops operations;
	struct aux_install_slot_manifest manifest;
	uint8_t manifest_digest[AUX_INSTALL_SHA256_SIZE];
	struct aux_slot_activate_partition partitions[AUX_INSTALL_SLOT_PARTITION_COUNT];
	struct aux_slot_activate_req request;
	struct aux_slot_activate_result result;
	static const char *const partition_names[] = {
		"boot", "init_boot", "vendor_boot", "dtbo", "vbmeta",
	};
	if (!set->count || inventory(set, -1, slots, false) < 0 ||
		!slots[0].disk || !slots[1].disk || slots[0].disk != slots[1].disk)
		return fail(ENOTSUP);
	disk = slots[0].disk;
	if (!disk->boot_lun_valid)
		return fail(ENOTSUP);
	for (source = 0; source < AUX_SLOT_COUNT; source++)
		if (slots[source].entry.attributes & AUX_SLOT_ACTIVE_BIT)
			break;
	if (source >= AUX_SLOT_COUNT || disk->boot_lun != source + 1U)
		return fail(EPERM);
	target = source ^ 1U;
	if (requested_target >= 0) {
		if ((unsigned)requested_target >= AUX_SLOT_COUNT ||
			(unsigned)requested_target == source)
			return fail(EINVAL);
		target = (unsigned)requested_target;
	}
	if (aux_slot_plan_verified_activation((uint64_t[]){
		slots[0].entry.attributes, slots[1].entry.attributes}, source,
		target, disk->boot_lun, &transaction))
		return fail(EPERM);
	error = read_slot_manifest(&manifest, manifest_digest);
	if (error)
		return fail(error < 0 ? -error : EILSEQ);
	for (unsigned index = 0; index < AUX_INSTALL_SLOT_PARTITION_COUNT;
		index++) {
		partitions[index] = (struct aux_slot_activate_partition){
			.name = partition_names[index],
			.name_length = strlen(partition_names[index]),
			.image_bytes = manifest.partitions[index].image_bytes,
			.partition_bytes = manifest.partitions[index].partition_bytes,
		};
		memcpy(partitions[index].image_sha256,
			manifest.partitions[index].image_sha256,
			sizeof(partitions[index].image_sha256));
		memcpy(partitions[index].partition_sha256,
			manifest.partitions[index].partition_sha256,
			sizeof(partitions[index].partition_sha256));
	}
	if (execute) {
		meta = open(AUX_INSTALL_META_PATH, O_RDONLY | O_DIRECTORY | O_NOFOLLOW |
			O_CLOEXEC);
		if (meta < 0)
			return fail(errno);
		journal = openat(meta, "slot-transaction.journal", O_RDWR | O_CREAT |
			O_CLOEXEC | O_NOFOLLOW, 0600);
		if (journal < 0) {
			error = errno;
			close(meta);
			return fail(error);
		}
	}
	backend = calloc(1, sizeof(*backend));
	if (!backend)
		error = -ENOMEM;
	else
		error = aux_slot_backend_init(backend, disk->fd, bus, disk->instance,
			journal, disk->name);
	if (!error) {
		operations = aux_slot_backend_operations(backend);
		error = aux_slot_backend_verify_partitions(backend, partitions,
			AUX_INSTALL_SLOT_PARTITION_COUNT, target);
		if (!error && execute) {
			request = (struct aux_slot_activate_req){
				.target_slot = (char)('a' + target),
				.partitions = partitions,
				.partition_count = AUX_INSTALL_SLOT_PARTITION_COUNT,
				.operations = &operations,
			};
			memcpy(request.install_id, manifest.install_id,
				sizeof(request.install_id));
			memcpy(request.manifest_sha256, manifest_digest,
				sizeof(request.manifest_sha256));
			error = aux_slot_activate_verified(&request, &result);
		} else if (!error) {
			error = aux_slot_transaction_run(&transaction, &operations, dry);
		}
		aux_slot_backend_close(backend);
	}
	free(backend);
	if (journal >= 0)
		close(journal);
	if (meta >= 0)
		close(meta);
	return error ? fail(-error) : 0;
}

static void free_disks(devices*set){
	for(size_t i=0;i<set->count;i++){
		disk*d=&set->disks[i];
		gpt_free(d->table);
		close(d->fd);
		free(d->path);
	}
	free(set->disks);
}

static int repair_owned_disk(disk *disk)
{
	gpt *table = NULL;
	unsigned int valid;
	unsigned int preferred;

	if (!disk)
		return fail(EINVAL);
	valid = disk->gpt_status &
		(GPT_STATUS_PRIMARY_VALID | GPT_STATUS_BACKUP_VALID);
	if (valid == (GPT_STATUS_PRIMARY_VALID | GPT_STATUS_BACKUP_VALID) &&
		!(disk->gpt_status & GPT_STATUS_DIVERGED))
		return 0;
	if (disk->gpt_status & GPT_STATUS_DIVERGED) {
		preferred = valid & GPT_STATUS_BACKUP_VALID ? GPT_COPY_BACKUP :
			GPT_COPY_PRIMARY;
		if (gpt_load_recover_prefer(disk->fd, 0, preferred, &table) < 0)
			return -1;
	} else if (gpt_load_recover(disk->fd, 0, &table) < 0) {
		return -1;
	}
	gpt_free(disk->table);
	disk->table = table;
	disk->gpt_status = GPT_STATUS_PRIMARY_VALID | GPT_STATUS_BACKUP_VALID;
	return 0;
}

static int inventory(devices*set,int current,slot_entry slots[2],bool list){
	if(list)printf("current-slot %c\n",current>=0?'a'+current:'-');
	for(size_t i=0;i<set->count;i++){
		disk*d=&set->disks[i];
		if(list)for(unsigned j=0;j<2;j++){
			gpt_region h,e;
			gpt_regions(d->table,j,&h,&e);
			printf("region %s %s-header %" PRIu64 " %zu\n",d->path,j?"backup":"primary",h.offset,h.size);
			printf("region %s %s-entries %" PRIu64 " %zu\n",d->path,j?"backup":"primary",e.offset,e.size);
		}
		for(size_t j=0;j<gpt_count(d->table);j++){
			gpt_entry e;
			if(gpt_get(d->table,j,&e)<0){
				if(errno==EILSEQ){
					fprintf(stderr,"bootctrl: skipping invalid entry %s %zu\n",d->path,j+1);
					continue;
				}
				if(errno!=ENOENT)return -1;
				continue;
			}
			uint64_t attr=e.attributes;
			bootctrl_slot_info slot_info;
			int known_slot=-1;
			for(unsigned slot=0;slot<BOOTCTRL_SLOT_COUNT;slot++)
				if(bootctrl_get_slot_info(&e,slot,&slot_info)==0){known_slot=(int)slot;break;}
			if(list)printf("entry %s %zu %s 0x%016" PRIx64 " priority=%u active=%u retry=%u successful=%u unbootable=%u\n",
				d->path,j+1,e.name,attr,(unsigned)((attr&PRIORITY)>>48),!!(attr&ACTIVE),
				(unsigned)((attr&RETRY)>>51),!!(attr&SUCCESSFUL),!!(attr&UNBOOTABLE));
			if(known_slot<0)continue;
			int slot=known_slot;
			if(slots[slot].disk)return fail(ENOTUNIQ);
			slots[slot]=(slot_entry){.disk=d,.index=j,.entry=e};
		}
	}
	{
		disk *owned = slots[0].disk ? slots[0].disk : slots[1].disk;

		if (owned && slots[0].disk && slots[1].disk &&
			slots[0].disk == slots[1].disk &&
			repair_owned_disk(owned) < 0)
			return -1;
	}
	return 0;
}

static int change(slot_entry*s,uint64_t attributes){
	uint64_t old=s->entry.attributes;
	if(old==attributes)return 0;
	printf("change %s %zu %s 0x%016" PRIx64 " -> 0x%016" PRIx64 "\n",
		s->disk->path,s->index+1,s->entry.name,old,attributes);
	if(gpt_set_attributes(s->disk->table,s->index,attributes)<0)return -1;
	s->disk->changed=true;
	return 0;
}

static int apply_changes(devices*set){
	for(size_t i=0;i<set->count;i++)
		if(set->disks[i].changed&&!set->disks[i].writable)return fail(EROFS);
	for(size_t i=0;i<set->count;i++){
		disk*d=&set->disks[i];
		if(!d->changed||gpt_commit(d->table)==0)continue;
		int error=errno;
		while(i--){
			disk*previous=&set->disks[i];
			if(previous->changed&&gpt_revert(previous->table)<0)error=EUCLEAN;
		}
		return fail(error);
	}
	return 0;
}

static int run(devices*set,operation op,int slot,bool dry,bool ufs){
	slot_entry slots[2]={0};
	if(inventory(set,slot,slots,op==STATUS)<0)return -1;
	if(op==STATUS)return 0;
	if(!slots[slot].disk)return fail(ENOENT);
	if(op==ACTIVATE&&!slots[!slot].disk)return fail(ENOENT);
	slot_entry *target=&slots[slot],*other=&slots[!slot];
	uint64_t attr=target->entry.attributes;
	if(op==MARK){
		if((attr&SUCCESSFUL)&&!(attr&UNBOOTABLE)){
			puts("bootctrl: current slot already successful");
			return 0;
		}
		if(change(target,(attr|SUCCESSFUL)&~UNBOOTABLE)<0)return -1;
	}else{
		/* UFS firmware can also require changing its boot LUN. */
		if (op == ACTIVATE && target->disk != other->disk)
			return fail(ENOTSUP);
		if(ufs||memcmp(target->entry.type,other->entry.type,sizeof(target->entry.type)))return fail(EOPNOTSUPP);
		if(change(target,(attr|PRIORITY|ACTIVE|RETRY)&~(SUCCESSFUL|UNBOOTABLE))<0||
			change(other,(other->entry.attributes&~(PRIORITY|ACTIVE))|(UINT64_C(2)<<48))<0)return -1;
	}
	if(dry){puts("bootctrl: dry run");return 0;}
	if(apply_changes(set)<0)return -1;
	puts("bootctrl: GPT update verified");
	return 0;
}

int main(int argc,char**argv){
	if(getuid()!=0||geteuid()!=0){
		fprintf(stderr,"bootctrl: root required\n");
		return 1;
	}
	int arg=1,slot=-1,bus=-1,error=0;
	bool dry = false, execute = false, automatic = false, locked = false,
		write;
	bool mutating;
	operation op;
	boot_options options={0};
	devices set={0};
	while(arg<argc){
		if(!strcmp(argv[arg],"--dry-run"))dry=true;
		else if(!strcmp(argv[arg],"--execute"))execute=true;
		else break;
		arg++;
	}
	if (arg == argc)
		goto usage;
	if (!strcmp(argv[arg], "status"))
		op = STATUS;
	else if (!strcmp(argv[arg], "mark-successful"))
		op = MARK;
	else if (!strcmp(argv[arg], "boot-completed")) {
		op = MARK;
		automatic = true;
	} else if (!strcmp(argv[arg], "set-active"))
		op = ACTIVATE;
	else if (!strcmp(argv[arg], "activate-verified"))
		op = ACTIVATE_VERIFIED;
	else if (!strcmp(argv[arg], "slot-check"))
		op = SLOT_CHECK;
	else if (!strcmp(argv[arg], "reboot-other"))
		op = REBOOT_OTHER;
	else if (!strcmp(argv[arg], "stage-verified"))
		op = STAGE_VERIFIED;
	else if (!strcmp(argv[arg], "boot-failed"))
		op = BOOT_FAILED;
	else goto usage;
	arg++;
	while(arg<argc){
		if(!strcmp(argv[arg],"--dry-run"))dry=true;
		else if(!strcmp(argv[arg],"--execute"))execute=true;
		else break;
		arg++;
	}
	if ((dry && execute) || (execute && op != REBOOT_OTHER &&
		op != ACTIVATE_VERIFIED && op != ACTIVATE &&
		op != STAGE_VERIFIED && op != BOOT_FAILED &&
		!(op == MARK && !automatic)) ||
		(op == SLOT_CHECK && arg != argc))
		goto usage;
	if ((op == REBOOT_OTHER || op == ACTIVATE_VERIFIED || op == ACTIVATE ||
		op == STAGE_VERIFIED || op == BOOT_FAILED ||
		(op == MARK && !automatic)) && !execute)
		dry = true;
	if (execute && !slot_write_capable()) {
		errno = EPERM;
		goto failed;
	}
	if (op == ACTIVATE || op == ACTIVATE_VERIFIED || op == STAGE_VERIFIED) {
		if (arg == argc)
			goto usage;
		slot = slot_number(argv[arg], strlen(argv[arg]));
		if (slot < 0)
			goto usage;
		arg++;
	}
	if (automatic && arg != argc)
		goto usage;
	bus = ipcbus_create();
	if (bus < 0)
		goto failed;
	if (boot_options_read(bus, &options) < 0)
		goto failed;
	if (op != ACTIVATE && op != ACTIVATE_VERIFIED && op != STAGE_VERIFIED)
		slot = options.slot;
	if (op == SLOT_CHECK || op == REBOOT_OTHER)
		slot = -1;
	if (automatic && (options.disabled || slot < 0)) {
		if (options.disabled)
			puts("bootctrl: automatic completion disabled by bootctrl=off");
		goto out;
	}
	if (op == MARK && slot < 0) {
		errno = ENOENT;
		goto failed;
	}
	if (automatic)
		dry |= options.dry;
	if (automatic && !dry && !slot_write_capable()) {
		errno = EPERM;
		goto failed;
	}
	mutating = op == MARK || op == ACTIVATE || op == ACTIVATE_VERIFIED ||
		op == STAGE_VERIFIED || op == BOOT_FAILED ||
		(op == REBOOT_OTHER && execute);
	if (mutating && !dry) {
		if (mkdir(LOCK_PATH, 0700) < 0)
			goto failed;
		locked = true;
	}
	write = mutating && !dry;
	if ((op == SLOT_CHECK || op == REBOOT_OTHER) && arg != argc)
		goto usage;
	if (arg == argc) {
		if (scan_disks(bus, &set, write) < 0)
			goto failed;
	} else {
		for (; arg < argc; arg++) {
			if (load_disk(&set, argv[arg], write, 0, false, 0) < 0) {
				fprintf(stderr, "bootctrl: %s: %s\n", argv[arg],
					strerror(errno));
				goto failed;
			}
		}
	}
	if (op == SLOT_CHECK) {
		slot_entry slots[2]={0};
		if (inventory(&set, -1, slots, false) < 0 || !slots[0].disk ||
			!slots[1].disk || slots[0].disk != slots[1].disk ||
			slot_check_json(bus, slots[0].disk, slots, options.slot, true) < 0)
			goto failed;
	} else if (op == REBOOT_OTHER) {
		if (run_reboot_other(bus, &set, dry, execute) < 0)
			goto failed;
	} else if (op == ACTIVATE_VERIFIED) {
		if (run_verified_slot(bus, &set, slot, dry, execute) < 0)
			goto failed;
	} else if (op == STAGE_VERIFIED) {
		if (run_stage_verified(bus, &set, slot, dry) < 0)
			goto failed;
	} else if (op == BOOT_FAILED) {
		if (run_boot_failure(bus, &set, dry, options.ufs) < 0)
			goto failed;
	} else if (op == MARK && automatic) {
		slot_entry slots[2] = {0};
		int gate_error;

		if (inventory(&set, -1, slots, false) < 0 || !slots[0].disk ||
			!slots[1].disk || slots[0].disk != slots[1].disk || slot < 0 ||
			(unsigned int)slot >= AUX_SLOT_COUNT)
			goto failed;
		gate_error = boot_completed_gate(bus, slots[slot].disk,
			(unsigned int)slot);
		if (gate_error) {
			int saved_errno = gate_error == -1 ? (errno ?: EIO) :
				gate_error < 0 ? -gate_error : gate_error;

			int rollback_error = 0;
			bool rollback_allowed = (saved_errno == ENOENT &&
				activation_in_flight((unsigned int)slot)) ||
				saved_errno == EUCLEAN ||
				saved_errno == EILSEQ || saved_errno == EPERM ||
				saved_errno == ESTALE;

			if (rollback_allowed &&
				(slots[slot].entry.attributes & ACTIVE) &&
				!(slots[slot].entry.attributes & SUCCESSFUL) &&
				run_boot_failure(bus, &set, dry, options.ufs) < 0)
				rollback_error = errno;
			if (rollback_error)
				saved_errno = rollback_error;
			errno = saved_errno;
			goto failed;
		}
		gate_error = slot_check_json(bus, slots[slot].disk, slots,
			options.slot, false);
		if (gate_error) {
			int saved_errno = gate_error == -1 ? (errno ?: EIO) :
				gate_error < 0 ? -gate_error : gate_error;
			int rollback_error = 0;
			bool rollback_allowed = saved_errno == EUCLEAN ||
				saved_errno == EILSEQ || saved_errno == EPERM ||
				saved_errno == ESTALE;

			if (rollback_allowed &&
				(slots[slot].entry.attributes & ACTIVE) &&
				!(slots[slot].entry.attributes & SUCCESSFUL) &&
				run_boot_failure(bus, &set, dry, options.ufs) < 0)
				rollback_error = errno;
			if (saved_errno == ESTALE &&
				!(slots[slot].entry.attributes & ACTIVE))
				fprintf(stderr,
					"bootctrl: slot-check rollback guard: inactive (ESTALE)\n");
			if (rollback_error)
				saved_errno = rollback_error;
			errno = saved_errno;
			goto failed;
		}
		if (run(&set, op, slot, dry, options.ufs) < 0)
			goto failed;
	} else if (op == ACTIVATE && options.ufs) {
		if (run_reboot_slot(bus, &set, slot, dry, !dry) < 0)
			goto failed;
	} else if (run(&set, op, slot, dry, options.ufs) < 0) {
		goto failed;
	}
	goto out;
failed:
	error=errno;
	fprintf(stderr,"bootctrl: %s\n",strerror(error));
out:
	free_disks(&set);
	if(locked)rmdir(LOCK_PATH);
	if(bus>=0)ipcbus_destroy(bus);
	return error?1:0;
usage:
	fputs("usage: bootctrl status | slot-check | boot-completed\n", stderr);
	fputs("       bootctrl [--dry-run|--execute] mark-successful\n", stderr);
	fputs("       bootctrl [--dry-run|--execute] set-active a|b\n", stderr);
	fputs("       bootctrl [--dry-run|--execute] activate-verified a|b\n", stderr);
	fputs("       bootctrl [--dry-run|--execute] reboot-other\n", stderr);
	fputs("       bootctrl [--dry-run|--execute] stage-verified a|b\n", stderr);
	fputs("       bootctrl [--dry-run|--execute] boot-failed\n", stderr);
	return 2;
}
