#pragma once
#include <errno.h>
#include <linux/fsverity.h>
#include <string.h>
#include <sys/ioctl.h>

static int elf_verity_enable(int fd) {
    struct fsverity_enable_arg arg = {
        .version = 1, .hash_algorithm = FS_VERITY_HASH_ALG_SHA256, .block_size = 4096
    };
    return ioctl(fd, FS_IOC_ENABLE_VERITY, &arg) ? errno : 0;
}

static int elf_verity_measure(int fd, unsigned char digest[32]) {
    _Alignas(struct fsverity_digest) unsigned char storage[sizeof(struct fsverity_digest) + 64] = {0};
    struct fsverity_digest *measurement = (struct fsverity_digest *)storage;
    measurement->digest_size = 64;
    if (ioctl(fd, FS_IOC_MEASURE_VERITY, measurement)) return errno;
    if (measurement->digest_algorithm != FS_VERITY_HASH_ALG_SHA256 || measurement->digest_size != 32)
        return ENODATA;
    memcpy(digest, measurement->digest, 32);
    return 0;
}
