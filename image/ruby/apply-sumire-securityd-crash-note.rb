path = File.join(ARGV.fetch(0), 'osfmk/kern/exception.c')
source = File.read(path)
exit if source.include?('Sumire securityd crash note:')

anchor = "\tprintf(\"Sumire stack %s[%d] slide=%x threads=%u\\n\", name, pid, slide, count);\n"
abort 'Stack trace anchor missing or ambiguous' unless source.scan(anchor).length == 1
source.sub!(anchor) { anchor + <<~'C' }
  	/* iOS 12.5.7: libc++abi stores its abort text pointer in __crash_info + 8. */
  	if (slide && strcmp(name, "securityd") == 0) {
  		uint64_t annotation[2];
  		const uint64_t address = 0x1b828d240ULL + slide;
  		if (vm_map_read_user(map, address, annotation, sizeof(annotation)) == KERN_SUCCESS &&
  		    annotation[0] == 5 && annotation[1] != 0) {
  			char note[192];
  			unsigned n = 0;
  			while (n < sizeof(note) - 1) {
  				char byte;
  				if (vm_map_read_user(map, annotation[1] + n, &byte, 1) != KERN_SUCCESS || !byte)
  					break;
  				note[n++] = byte >= ' ' && byte <= '~' ? byte : ' ';
  			}
  			note[n] = '\0';
  			if (n)
  				printf("Sumire securityd crash note: %s\n", note);
  		}
  	}
C
File.write(path, source)
