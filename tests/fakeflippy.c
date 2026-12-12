/*
 * Host-test stand-in for the FlippyDrive firmware file API (flippy.c).
 * Backed by the directory ./flippyroot. It mimics the FatFs behaviour the real
 * firmware is expected to have, and it is strict about handle use so that
 * leaks and double closes in the FTP server show up in the test log.
 *
 * Assumptions baked in here that only real hardware can confirm:
 *   - open with FLIPPY_FLAG_WRITE creates a missing file
 *   - unlink removes files and empty directories
 *   - rename fails when the target exists
 */
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <fcntl.h>
#include <unistd.h>
#include <dirent.h>
#include <time.h>
#include <sys/stat.h>
#include "flippy.h"

#define ROOT "flippyroot"

static struct { int used; int fd; DIR *dir; int zerofault; } H[FLIPPY_MAX_HANDLES + 1];
static int open_count, max_open, problems;

static void report(void)
{
	fprintf(stderr, "FAKEFLIPPY handles open at exit: %d, max open at once: %d, misuse: %d\n",
	        open_count, max_open, problems);
}

static void misuse(const char *what)
{
	problems++;
	fprintf(stderr, "FAKEFLIPPY MISUSE: %s\n", what);
}

static int alloc_handle(void)
{
	for (int i = 1; i <= FLIPPY_MAX_HANDLES; i++) {
		if (!H[i].used) {
			H[i].used = 1;
			H[i].fd = -1;
			H[i].dir = NULL;
			H[i].zerofault = 0;
			if (++open_count > max_open) max_open = open_count;
			return i;
		}
	}
	misuse("out of handles (leak)");
	return 0;
}

static void free_handle(int h)
{
	H[h].used = 0;
	open_count--;
}

static int host_path(const char *path, char *out, size_t len)
{
	if (!path || path[0] != '/') { misuse("path does not start with /"); return -1; }
	if (strlen(path) >= FLIPPY_MAX_PATH) return -1;
	/* characters FAT cannot store */
	if (strpbrk(path, "\\:*?\"<>|")) return -1;
	snprintf(out, len, ROOT "%s", path);
	return 0;
}

static flippyresult from_errno(void)
{
	switch (errno) {
		case ENOENT:       return FLIPPY_RESULT_NO_FILE;
		case ENOTDIR:      return FLIPPY_RESULT_NO_PATH;
		case EEXIST:       return FLIPPY_RESULT_EXIST;
		case ENAMETOOLONG: return FLIPPY_RESULT_INVALID_NAME;
		default:           return FLIPPY_RESULT_DENIED;
	}
}

/* FatFs gives NO_PATH when the parent folder is missing, NO_FILE when only the leaf is. */
static flippyresult missing(const char *hp)
{
	char parent[4096];
	struct stat st;
	snprintf(parent, sizeof(parent), "%s", hp);
	char *slash = strrchr(parent, '/');
	if (slash) *slash = 0;
	return (stat(parent, &st) == 0 && S_ISDIR(st.st_mode)) ? FLIPPY_RESULT_NO_FILE : FLIPPY_RESULT_NO_PATH;
}

flippyresult flippy_init(void)
{
	static int once;
	struct stat st;
	if (!once) { atexit(report); once = 1; }
	return (stat(ROOT, &st) == 0 && S_ISDIR(st.st_mode)) ? FLIPPY_RESULT_OK : FLIPPY_RESULT_NOT_READY;
}

flippyresult flippy_open(flippyfileinfo *info, const char *path, u32 flags)
{
	flippyfile *f = &info->file;
	char hp[4096];
	struct stat st;

	if (((uintptr_t)info & 31) != 0) misuse("flippyfileinfo not 32-byte aligned");
	memset(f, 0, sizeof(*f));
	if (host_path(path, hp, sizeof(hp)) < 0) return f->result = FLIPPY_RESULT_INVALID_NAME;
	if (stat(hp, &st) == 0 && S_ISDIR(st.st_mode)) return f->result = FLIPPY_RESULT_NO_FILE;

	int fd = open(hp, (flags & FLIPPY_FLAG_WRITE) ? (O_RDWR | O_CREAT) : O_RDONLY, 0644);
	if (fd < 0) return f->result = (errno == ENOENT ? missing(hp) : from_errno());

	int h = alloc_handle();
	if (!h) { close(fd); return f->result = FLIPPY_RESULT_TOO_MANY_OPEN_FILES; }
	H[h].fd = fd;
	H[h].zerofault = strstr(path, "zerofault") != NULL;   /* like the real drive at its worst: 0 for the first byte of every 16 KiB of a transfer */
	fstat(fd, &st);
	f->size = st.st_size;
	f->handle = h;
	f->flags = flags;
	return f->result = FLIPPY_RESULT_OK;
}

static int file_handle(flippyfileinfo *info)
{
	int h = info->file.handle;
	if (h < 1 || h > FLIPPY_MAX_HANDLES || !H[h].used || H[h].fd < 0) {
		misuse("file call on a handle that is not open");
		return 0;
	}
	return h;
}

flippyresult flippy_pread(flippyfileinfo *info, void *buf, u32 len, u32 offset)
{
	int h = file_handle(info);
	if (!h) return info->file.result = FLIPPY_RESULT_INVALID_OBJECT;
	const char *delay = getenv("GCREMOTE_TEST_FLIPPY_READ_US");
	if (delay && len >= 32768) usleep(atoi(delay));
	ssize_t n = pread(H[h].fd, buf, len, offset);
	if (H[h].zerofault && len > 32 && n == (ssize_t)len) {
		u32 body = -(uintptr_t)buf & 31;                /* flippy.c sends the unaligned head on its own */
		((u8 *)buf)[0] = 0;
		for (u32 p = body; p < len - 32; p += 16384) ((u8 *)buf)[p] = 0;
		u32 tail = body + ((len - body) & ~31u);
		if (tail < len) ((u8 *)buf)[tail] = 0;
	}
	return info->file.result = (n == (ssize_t)len ? FLIPPY_RESULT_OK : FLIPPY_RESULT_DISK_ERR);
}

flippyresult flippy_pwrite(flippyfileinfo *info, const void *buf, u32 len, u32 offset)
{
	int h = file_handle(info);
	if (!h) return info->file.result = FLIPPY_RESULT_INVALID_OBJECT;
	if (!(info->file.flags & FLIPPY_FLAG_WRITE)) return info->file.result = FLIPPY_RESULT_DENIED;
	ssize_t n = pwrite(H[h].fd, buf, len, offset);
	if (n != (ssize_t)len) return info->file.result = FLIPPY_RESULT_DISK_ERR;
	if ((u64)offset + len > info->file.size) info->file.size = (u64)offset + len;
	return info->file.result = FLIPPY_RESULT_OK;
}

flippyresult flippy_close(flippyfileinfo *info)
{
	int h = file_handle(info);
	if (!h) return info->file.result = FLIPPY_RESULT_INVALID_OBJECT;
	close(H[h].fd);
	free_handle(h);
	return info->file.result = FLIPPY_RESULT_OK;
}

flippyresult flippy_opendir(flippydirinfo *info, const char *path)
{
	flippyfile *d = &info->dir;
	char hp[4096];

	if (((uintptr_t)info & 31) != 0) misuse("flippydirinfo not 32-byte aligned");
	memset(d, 0, sizeof(*d));
	if (host_path(path, hp, sizeof(hp)) < 0) return d->result = FLIPPY_RESULT_INVALID_NAME;
	DIR *dir = opendir(hp);
	if (!dir) return d->result = FLIPPY_RESULT_NO_PATH;
	int h = alloc_handle();
	if (!h) { closedir(dir); return d->result = FLIPPY_RESULT_TOO_MANY_OPEN_FILES; }
	H[h].dir = dir;
	d->handle = h;
	return d->result = FLIPPY_RESULT_OK;
}

static int dir_handle(flippydirinfo *info)
{
	int h = info->dir.handle;
	if (h < 1 || h > FLIPPY_MAX_HANDLES || !H[h].used || !H[h].dir) {
		misuse("dir call on a handle that is not open");
		return 0;
	}
	return h;
}

flippyresult flippy_readdir(flippydirinfo *info, flippyfilestat *entry, flippyfilestat **result)
{
	int h = dir_handle(info);
	memset(entry, 0, sizeof(*entry));
	*result = NULL;
	if (!h) return entry->result = FLIPPY_RESULT_INVALID_OBJECT;

	struct dirent *e;
	do { e = readdir(H[h].dir); } while (e && (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")));
	if (!e) {
		if (getenv("GCREMOTE_TEST_FLIPPY_AUTOCLOSE")) {
			closedir(H[h].dir);
			free_handle(h);
			info->dir.handle = 0;
		}
		return entry->result = FLIPPY_RESULT_OK;
	}

	struct stat st;
	if (fstatat(dirfd(H[h].dir), e->d_name, &st, 0) != 0) memset(&st, 0, sizeof(st));
	struct tm *t = localtime(&st.st_mtime);
	snprintf(entry->name, sizeof(entry->name), "%s", e->d_name);
	entry->type = S_ISDIR(st.st_mode) ? FLIPPY_TYPE_DIR : FLIPPY_TYPE_FILE;
	entry->attributes = S_ISDIR(st.st_mode) ? FLIPPY_ATTRIBUTE_DIRECTORY : FLIPPY_ATTRIBUTE_ARCHIVE;
	entry->size = S_ISDIR(st.st_mode) ? 0 : (u64)st.st_size;
	entry->date = ((t->tm_year - 80) << 9) | ((t->tm_mon + 1) << 5) | t->tm_mday;
	entry->time = (t->tm_hour << 11) | (t->tm_min << 5) | (t->tm_sec / 2);
	*result = entry;
	return entry->result = FLIPPY_RESULT_OK;
}

flippyresult flippy_closedir(flippydirinfo *info)
{
	if (!info->dir.handle && getenv("GCREMOTE_TEST_FLIPPY_AUTOCLOSE")) return FLIPPY_RESULT_INVALID_OBJECT;
	int h = dir_handle(info);
	if (!h) return info->dir.result = FLIPPY_RESULT_INVALID_OBJECT;
	closedir(H[h].dir);
	free_handle(h);
	return info->dir.result = FLIPPY_RESULT_OK;
}

flippyresult flippy_mkdir(const char *path)
{
	char hp[4096];
	if (host_path(path, hp, sizeof(hp)) < 0) return FLIPPY_RESULT_INVALID_NAME;
	if (mkdir(hp, 0755) == 0) return FLIPPY_RESULT_OK;
	return errno == ENOENT ? FLIPPY_RESULT_NO_PATH : from_errno();
}

flippyresult flippy_unlink(const char *path)
{
	char hp[4096];
	struct stat st;
	if (host_path(path, hp, sizeof(hp)) < 0) return FLIPPY_RESULT_INVALID_NAME;
	if (stat(hp, &st) != 0) return missing(hp);
	if (S_ISDIR(st.st_mode)) return rmdir(hp) == 0 ? FLIPPY_RESULT_OK : FLIPPY_RESULT_DENIED;
	return unlink(hp) == 0 ? FLIPPY_RESULT_OK : from_errno();
}

flippyresult flippy_rename(const char *old, const char *new)
{
	char a[4096], b[4096];
	struct stat st;
	if (host_path(old, a, sizeof(a)) < 0 || host_path(new, b, sizeof(b)) < 0) return FLIPPY_RESULT_INVALID_NAME;
	if (stat(a, &st) != 0) return missing(a);
	if (stat(b, &st) == 0) return FLIPPY_RESULT_EXIST;
	return rename(a, b) == 0 ? FLIPPY_RESULT_OK : (errno == ENOENT ? FLIPPY_RESULT_NO_PATH : from_errno());
}

flippyresult flippy_closefrom(u8 low)
{
	for (int h = low < 1 ? 1 : low; h <= FLIPPY_MAX_HANDLES; h++) {
		if (!H[h].used) continue;
		if (H[h].dir) closedir(H[h].dir);
		else if (H[h].fd >= 0) close(H[h].fd);
		free_handle(h);
	}
	return FLIPPY_RESULT_OK;
}
