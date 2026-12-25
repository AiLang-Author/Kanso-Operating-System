// Saves a CodyCam-sized file through BFile, the call CodyCam's writer uses.
// About 3 MB, under /users, then checks the size and removes it.
#include <Entry.h>
#include <File.h>

#include <stdio.h>
#include <string.h>

#include <vector>

int
main()
{
	const char* path = "/users/admin/Desktop/codycam-sized.bin";
	const size_t bytes = 3000000;
	std::vector<char> data(bytes);
	for (size_t i = 0; i < bytes; i++)
		data[i] = (char)((i * 17 + 3) & 0xff);
	ssize_t wrote = 0;
	{
		BFile file(path, B_READ_WRITE | B_CREATE_FILE | B_ERASE_FILE);
		if (file.InitCheck() != B_OK) {
			fprintf(stderr, "FAIL bfile open %ld\n", (long)file.InitCheck());
			return 1;
		}
		wrote = file.Write(data.data(), data.size());
	}
	if (wrote != (ssize_t)bytes) {
		fprintf(stderr, "FAIL bfile write %ld\n", (long)wrote);
		return 1;
	}
	BFile check(path, B_READ_ONLY);
	off_t size = 0;
	if (check.InitCheck() != B_OK || check.GetSize(&size) != B_OK
		|| size != (off_t)bytes) {
		fprintf(stderr, "FAIL bfile size %ld\n", (long)size);
		return 1;
	}
	char head[4];
	char tail[4];
	if (check.ReadAt(0, head, 4) != 4
		|| check.ReadAt(size - 4, tail, 4) != 4
		|| memcmp(head, data.data(), 4) != 0
		|| memcmp(tail, data.data() + data.size() - 4, 4) != 0) {
		fprintf(stderr, "FAIL bfile bytes\n");
		return 1;
	}
	check.Unset();
	BEntry entry(path);
	if (entry.Remove() != B_OK) {
		fprintf(stderr, "FAIL bfile remove\n");
		return 1;
	}
	printf("kanso app saved %ld bytes\n", (long)bytes);
	return 0;
}
