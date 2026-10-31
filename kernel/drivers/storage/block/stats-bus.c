/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<kernel/storage/block-registry.h>
#include<kernel/ipc/ipcbus.h>

static mutex stats_bus_lock=mutex_initiator("block-stats-bus");
static ipcbus_kmethod*stats_method;

static int get_stats(ipcbus_kcall*call,void*private){
	ipcbus_view request=ipcbus_kcall_request(call);
	const char*name=ipcbus_view_string(ipcbus_view_get(request,"name"),NULL);
	blk_stat_summary stats;
	ipcbus_writer writer;
	const void*data;
	size_t length;
	gendisk*disk;
	int r;
	(void)private;
	if(!name||!name[0])return EINVAL;
	if(!(disk=blk_disk_get_by_name(name)))return ENODEV;
	blk_disk_stats_get(disk,&stats);
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"name");ipcbus_write_string(&writer,disk->name);
	ipcbus_write_key(&writer,"id");ipcbus_write_int(&writer,disk->registry_id);
	ipcbus_write_key(&writer,"reads");ipcbus_write_int(&writer,stats.reads);
	ipcbus_write_key(&writer,"read_merges");ipcbus_write_int(&writer,stats.read_merges);
	ipcbus_write_key(&writer,"read_sectors");ipcbus_write_int(&writer,stats.read_sectors);
	ipcbus_write_key(&writer,"read_ms");ipcbus_write_int(&writer,stats.read_ticks);
	ipcbus_write_key(&writer,"writes");ipcbus_write_int(&writer,stats.writes);
	ipcbus_write_key(&writer,"write_merges");ipcbus_write_int(&writer,stats.write_merges);
	ipcbus_write_key(&writer,"write_sectors");ipcbus_write_int(&writer,stats.write_sectors);
	ipcbus_write_key(&writer,"write_ms");ipcbus_write_int(&writer,stats.write_ticks);
	ipcbus_write_key(&writer,"in_flight");ipcbus_write_int(&writer,stats.in_flight);
	ipcbus_write_key(&writer,"reads_in_flight");ipcbus_write_int(&writer,stats.reads_in_flight);
	ipcbus_write_key(&writer,"writes_in_flight");ipcbus_write_int(&writer,stats.writes_in_flight);
	ipcbus_write_key(&writer,"busy_ms");ipcbus_write_int(&writer,stats.io_ticks);
	ipcbus_write_key(&writer,"total_ms");ipcbus_write_int(&writer,stats.total_ticks);
	ipcbus_write_key(&writer,"weighted_ms");ipcbus_write_int(&writer,stats.time_in_queue);
	ipcbus_write_key(&writer,"discards");ipcbus_write_int(&writer,stats.discards);
	ipcbus_write_key(&writer,"discard_merges");ipcbus_write_int(&writer,stats.discard_merges);
	ipcbus_write_key(&writer,"discard_sectors");ipcbus_write_int(&writer,stats.discard_sectors);
	ipcbus_write_key(&writer,"discard_ms");ipcbus_write_int(&writer,stats.discard_ticks);
	ipcbus_write_key(&writer,"flushes");ipcbus_write_int(&writer,stats.flushes);
	ipcbus_write_key(&writer,"flush_ms");ipcbus_write_int(&writer,stats.flush_ticks);
	ipcbus_write_map_end(&writer);
	blk_disk_put(disk);
	r=ipcbus_writer_finish(&writer,&data,&length);
	if(!r)r=ipcbus_kcall_reply(call,data,length);
	ipcbus_writer_fini(&writer);
	return r;
}

static int stats_bus_init(void){
	int r=0;
	mutex_lock_uninterruptible(&stats_bus_lock);
	if(!stats_method){
		r=ipcbus_kmethod_create("/kernel/block","GetStats",get_stats,NULL,&stats_method);
		if(!r)r=ipcbus_kmethod_set_perm(stats_method,0,0,0555,NULL,0);
		if(r){ipcbus_kmethod_destroy(stats_method);stats_method=NULL;}
	}
	mutex_unlock(&stats_bus_lock);
	return r;
}

REGISTER_IPCBUS_NAMESPACE(block_stats,"/kernel/block",stats_bus_init);
