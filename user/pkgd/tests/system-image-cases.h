static void system_image_tests(void){
	static const char path[]="/tmp/pkgd-system-image-test";
	static const char digest[]=
		"0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef";
	static const char other[]=
		"1123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef";
	check(write_test_file(path,
		"# immutable image packages\n"
		"0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef\n")==0,
		"write system image inventory");
	check(pkgd_system_image_contains(path,digest)==1,
		"an exact image archive digest has system provenance");
	check(pkgd_system_image_contains(path,other)==0,
		"an archive absent from the image has no system provenance");
	check(write_test_file(path,
		"0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef\n"
		"invalid\n")==0&&pkgd_system_image_contains(path,digest)<0,
		"malformed inventory data after a match rejects provenance");
	check(write_test_file(path,
		"0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef\n"
		"truncated")==0&&pkgd_system_image_contains(path,digest)<0,
		"truncated inventory data after a match rejects provenance");
	unlink(path);
	check(pkgd_system_image_contains(path,digest)<0,
		"a missing system image inventory rejects provenance");
}
