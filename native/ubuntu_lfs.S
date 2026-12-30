.text
.macro largefile name
.global \name\()64
.type \name\()64,%function
\name\()64:
    b \name
.size \name\()64, .-\name\()64
.endm

largefile alphasort
largefile creat
largefile fallocate
largefile fcntl
largefile fopen
largefile freopen
largefile fstat
largefile fstatat
largefile fstatfs
largefile fstatvfs
largefile ftruncate
largefile getrlimit
largefile lseek
largefile lstat
largefile mkostemp
largefile mmap
largefile nftw
largefile open
largefile openat
largefile posix_fallocate
largefile pread
largefile pwrite
largefile readdir
largefile scandir
largefile sendfile
largefile setrlimit
largefile stat
largefile statfs
largefile statvfs
largefile tmpfile
largefile fseeko
largefile ftello
largefile truncate

largefile lockf
largefile posix_fadvise

.global preadv64v2
.type preadv64v2,%function
preadv64v2:
    b preadv2
.size preadv64v2, .-preadv64v2

.global pwritev64v2
.type pwritev64v2,%function
pwritev64v2:
    b pwritev2
.size pwritev64v2, .-pwritev64v2
