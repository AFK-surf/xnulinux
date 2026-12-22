// SPDX-License-Identifier: GPL-2.0-only
// Writes an APFS image's first volume, or the given paths of it, to stdout as a GNU tar: owners, modes, symbolic and hard links
// kept, transparent compression undone. It reads the image with apfs-fuse's library (https://github.com/sgan81/apfs-fuse),
// which scripts/x86-macos.sh fetches, and mounts nothing.
//
//   apfs-tar [--forks FILE] IMAGE [PATH...]
//
// --forks: the contents of the files system.py marks in the image it makes of the system cryptex.
// Extended attributes are left out (GNU tar has no place for them that Linux's hfsplus would take). Anything that cannot be read
// is named on stderr and makes the exit status 1.
#include <ApfsLib/ApfsContainer.h>
#include <ApfsLib/ApfsDir.h>
#include <ApfsLib/ApfsVolume.h>
#include <ApfsLib/Decmpfs.h>
#include <ApfsLib/Device.h>
#include <ApfsLib/GptPartitionMap.h>
#include <sys/stat.h>
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <string>
#include <vector>

struct Entry {
	std::string name, link;
	char type;
	unsigned mode, uid, gid;
	uint64_t size, mtime;
};

static ApfsDir *dir;
static std::vector<std::string> wanted;
static std::map<uint64_t, std::string> written;	// inode -> its first path, for hard links
static FILE *forks;
static int errors;

static void fail(const char *what, const std::string &path)
{
	fprintf(stderr, "apfs-tar: %s: %s\n", what, path.c_str());
	errors++;
}

static void put(const void *data, size_t n)
{
	if (fwrite(data, 1, n, stdout) != n) {
		perror("apfs-tar: write");
		exit(1);
	}
}

static void pad(uint64_t size)
{
	static const char zero[512] = {0};

	if (size & 511)
		put(zero, 512 - (size & 511));
}

static void header(const Entry &e)
{
	// names of 100 bytes and more go before the header, as GNU tar's long-name entries
	for (int k = 0; k < 2; k++) {
		const std::string &s = k ? e.link : e.name;

		if (s.size() > 99) {
			header(Entry{"././@LongLink", "", k ? 'K' : 'L', 0, 0, 0, s.size() + 1, 0});
			put(s.c_str(), s.size() + 1);
			pad(s.size() + 1);
		}
	}
	char h[513] = {0};
	unsigned sum = 0;

	strncpy(h, e.name.c_str(), 99);
	snprintf(h + 100, 8, "%07o", e.mode & 07777);
	snprintf(h + 108, 8, "%07o", e.uid & 07777777);
	snprintf(h + 116, 8, "%07o", e.gid & 07777777);
	snprintf(h + 124, 13, "%011llo ", (unsigned long long)e.size);
	snprintf(h + 136, 13, "%011llo ", (unsigned long long)e.mtime);
	memset(h + 148, ' ', 8);
	h[156] = e.type;
	strncpy(h + 157, e.link.c_str(), 99);
	memcpy(h + 257, "ustar  ", 8);
	for (int i = 0; i < 512; i++)
		sum += (unsigned char)h[i];
	snprintf(h + 148, 8, "%06o", sum);
	h[155] = ' ';
	put(h, 512);
}

static bool below(const std::string &path, const std::string &parent)
{
	return path == parent || (path.size() > parent.size() && !path.compare(0, parent.size(), parent) && path[parent.size()] == '/');
}

static bool is_wanted(const std::string &path)
{
	return wanted.empty() || std::any_of(wanted.begin(), wanted.end(), [&](const std::string &w) { return below(path, w) || below(w, path); });
}

/*
 * A file system.py left uncompressed: its resource fork starts with a mark, and its contents are in the --forks file.
 * False when it is not one.
 */
static bool put_fork(const std::string &path, uint64_t id, Entry &e)
{
	std::vector<uint8_t> fork;
	uint64_t at[2];

	if (!forks || !dir->GetAttribute(fork, id, "com.apple.ResourceFork") || fork.size() < 24 || memcmp(fork.data(), "XNULFORK", 8))
		return false;
	memcpy(at, fork.data() + 8, sizeof(at));
	if (at[1] != e.size || fseeko(forks, at[0], SEEK_SET)) {
		fail("not the size its mark says", path);
		return true;
	}
	header(e);
	fork.resize(1 << 20);
	for (uint64_t left = e.size; left;) {
		size_t m = std::min<uint64_t>(left, fork.size());

		if (fread(fork.data(), 1, m, forks) != m) {
			fail("the --forks file ends early", path);
			memset(fork.data(), 0, m);
		}
		put(fork.data(), m);
		left -= m;
	}
	return true;
}

static void put_file(const std::string &path, uint64_t id, const ApfsDir::Inode &n, Entry &e)
{
	auto first = written.find(id);

	if (first != written.end()) {
		e.type = '1';
		e.link = first->second;
		header(e);
		return;
	}
	written[id] = path;
	if (n.bsd_flags & APFS_UF_COMPRESSED) {
		std::vector<uint8_t> attribute, data;

		if (!dir->GetAttribute(attribute, id, "com.apple.decmpfs") || attribute.size() < sizeof(CompressionHeader))
			return fail("compressed, without the attribute that says how", path);
		const CompressionHeader *how = (const CompressionHeader *)attribute.data();
		e.size = how->size;
		if (put_fork(path, id, e)) {
			pad(e.size);
			return;
		}
		if ((how->algo == 9 || how->algo == 13) && attribute.size() == sizeof(*how) + 1 + e.size) {	// in the attribute, stored: one byte, then the data
			header(e);
			put(attribute.data() + sizeof(*how) + 1, e.size);
			pad(e.size);
			return;
		}
		if (!DecompressFile(*dir, id, data, attribute) || data.size() != e.size)
			return fail("cannot decompress", path);
		header(e);
		put(data.data(), data.size());
	} else {
		std::vector<uint8_t> data(1 << 20);

		e.size = (n.optional_present_flags & ApfsDir::Inode::INO_HAS_DSTREAM) ? n.ds_size : 0;
		header(e);
		for (uint64_t off = 0; off < e.size;) {
			size_t m = std::min<uint64_t>(data.size(), e.size - off);

			if (!dir->ReadFile(data.data(), n.private_id, off, m))
				fail("cannot read", path);
			put(data.data(), m);
			off += m;
		}
	}
	pad(e.size);
}

static void walk(uint64_t parent, const std::string &prefix)
{
	std::vector<ApfsDir::DirRec> list;

	if (!dir->ListDirectory(list, parent))
		return fail("cannot list", prefix);
	for (const auto &d : list) {
		std::string path = prefix + d.name;
		ApfsDir::Inode n;

		if (!is_wanted(path))
			continue;
		if (!dir->GetInode(n, d.file_id)) {
			fail("no inode", path);
			continue;
		}
		Entry e{path, "", '0', n.mode, n.owner, n.group, 0, n.mod_time / 1000000000};

		if (S_ISDIR(n.mode)) {
			e.name += '/';
			e.type = '5';
			header(e);
			walk(d.file_id, path + "/");
		} else if (S_ISLNK(n.mode)) {
			std::vector<uint8_t> target;

			if (!dir->GetAttribute(target, d.file_id, "com.apple.fs.symlink")) {
				fail("no link target", path);
				continue;
			}
			e.type = '2';
			e.link.assign((const char *)target.data(), strnlen((const char *)target.data(), target.size()));
			header(e);
		} else if (S_ISREG(n.mode)) {
			put_file(path, d.file_id, n, e);
		} else {
			fail("neither a file, a directory nor a link", path);
		}
	}
}

int main(int argc, char **argv)
{
	if (argc > 2 && !strcmp(argv[1], "--forks")) {
		forks = fopen(argv[2], "rb");
		if (!forks) {
			perror(argv[2]);
			return 1;
		}
		argv += 2;
		argc -= 2;
	}
	if (argc < 2) {
		fprintf(stderr, "usage: apfs-tar [--forks FILE] IMAGE [PATH...]\n");
		return 2;
	}
	wanted.assign(argv + 2, argv + argc);
	Device *device = Device::OpenDevice(argv[1]);
	if (!device) {
		fprintf(stderr, "apfs-tar: cannot open %s\n", argv[1]);
		return 1;
	}
	uint64_t off = 0, size = device->GetSize();
	GptPartitionMap gpt;
	if (gpt.LoadAndVerify(*device)) {
		int p = gpt.FindFirstAPFSPartition();
		if (p >= 0)
			gpt.GetPartitionOffsetAndSize(p, off, size);
	}
	ApfsContainer container(device, off, size);
	ApfsVolume *volume = container.Init() ? container.GetVolume(0) : nullptr;
	if (!volume) {
		fprintf(stderr, "apfs-tar: no APFS volume in %s\n", argv[1]);
		return 1;
	}
	ApfsDir d(*volume);
	dir = &d;
	walk(ROOT_DIR_INO_NUM, "");
	static const char end[1024] = {0};
	put(end, sizeof(end));
	if (fflush(stdout)) {
		perror("apfs-tar: write");
		return 1;
	}
	return errors != 0;
}
