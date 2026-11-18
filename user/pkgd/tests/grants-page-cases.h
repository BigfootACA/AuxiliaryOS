static int grants_page(int64_t cursor,int64_t*next,size_t*count){
	int bus=ipcbus_create(),result=-1,saved=0;
	ipcbus_writer writer;ipcbus_result reply={.timeout_ms=PKGD_CALL_TIMEOUT};
	if(bus<0)return -1;
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"cursor");ipcbus_write_int(&writer,cursor);
	ipcbus_write_map_end(&writer);
	if(ipcbus_call_method_writer(bus,PKGD_PATH,"Grants",&writer,&reply)<0)saved=errno;
	else if(reply.status<0)saved=-reply.status;
	else if(!ipcbus_view_int(ipcbus_view_get(reply.value,"next"),next))saved=EINVAL;
	else{
		ipcbus_view entries=ipcbus_view_get(reply.value,"entries");
		if(!entries.at)saved=EINVAL;
		else{*count=ipcbus_view_count(entries);result=0;}
	}
	ipcbus_result_release(bus,&reply);ipcbus_writer_fini(&writer);ipcbus_destroy(bus);
	if(saved){errno=saved;return -1;}
	return result;
}

static void grants_page_tests(void){
	int64_t next=0;size_t count=0;
	check(grants_page(0,&next,&count)==0&&count==1&&next==1,
		"a nonempty grants page advances its cursor");
	check(grants_page(next,&next,&count)==0&&count==0&&next==0,
		"the final grants page terminates pagination");
	check(grants_page(-1,&next,&count)<0&&errno==EINVAL,
		"negative grants cursors are rejected");
}

static bool grants_contains(const char*package_id,const char*permission){
	int bus=ipcbus_create();bool found=false;
	ipcbus_writer writer;ipcbus_result reply={.timeout_ms=PKGD_CALL_TIMEOUT};
	if(bus<0)return false;
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"cursor");ipcbus_write_int(&writer,0);
	ipcbus_write_map_end(&writer);
	if(ipcbus_call_method_writer(bus,PKGD_PATH,"Grants",&writer,&reply)>=0&&reply.status>=0){
		ipcbus_view entries=ipcbus_view_get(reply.value,"entries");
		for(size_t index=0;entries.at&&index<ipcbus_view_count(entries);index++){
			ipcbus_view entry=ipcbus_view_at(entries,index);
			const char*id=ipcbus_view_string(ipcbus_view_get(entry,"id"),NULL);
			if(!id||strcmp(id,package_id))continue;
			ipcbus_view grants=ipcbus_view_get(entry,"grants");
			for(size_t grant=0;grants.at&&grant<ipcbus_view_count(grants);grant++){
				const char*name=ipcbus_view_string(ipcbus_view_get(ipcbus_view_at(grants,grant),"name"),NULL);
				if(name&&!strcmp(name,permission))found=true;
			}
		}
	}
	ipcbus_result_release(bus,&reply);ipcbus_writer_fini(&writer);ipcbus_destroy(bus);
	return found;
}
