#include"fs.h"

static file*fs_root=NULL;

void filesystem_init(void){
	if(unlikely(fs_root))return;
	fs_root=file_new();
	PANIC_IF(!fs_root,"cannot initialize filesystem");
	fs_root->type=FILE_FOLDER;
	log_info("Initialized filesystem");
}

file*filesystem_get_root(void){
	return fs_root;
}
