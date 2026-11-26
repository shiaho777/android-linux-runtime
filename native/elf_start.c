#include <elf.h>
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/auxv.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#define MAX_HEADERS 96
#define MAX_ARGUMENTS 64
#define MAX_IMAGE (512UL * 1024 * 1024)
#define STACK_SIZE (1024UL * 1024)

struct image {
    Elf64_Ehdr header;
    Elf64_Phdr segments[MAX_HEADERS];
    uintptr_t bias;
    uintptr_t phdr;
    int interpreter;
};

extern _Noreturn void enter_elf(uintptr_t stack, uintptr_t entry);

static size_t page_size;

static _Noreturn void fail(const char *reason) {
    dprintf(STDERR_FILENO, "ELF startup: %s\n", reason);
    _exit(126);
}

static uintptr_t down(uintptr_t value, size_t alignment) {
    return value & ~(uintptr_t)(alignment - 1);
}

static uintptr_t up(uintptr_t value, size_t alignment) {
    return down(value + alignment - 1, alignment);
}

static void map_image(const char *path, struct image *image) {
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) fail(strerror(errno));

    struct stat stat;
    Elf64_Ehdr *header = &image->header;
    if (fstat(fd, &stat) || stat.st_size <= 0 || (uint64_t)stat.st_size > MAX_IMAGE
        || pread(fd, header, sizeof(*header), 0) != sizeof(*header)
        || memcmp(header->e_ident, ELFMAG, SELFMAG) != 0
        || header->e_ident[EI_CLASS] != ELFCLASS64 || header->e_ident[EI_DATA] != ELFDATA2LSB
        || header->e_machine != EM_AARCH64 || header->e_phnum == 0 || header->e_phnum > MAX_HEADERS
        || (header->e_type != ET_DYN && header->e_type != ET_EXEC)
        || header->e_phentsize != sizeof(Elf64_Phdr)
        || header->e_phoff > (size_t)stat.st_size) {
        fail("invalid ARM64 ELF");
    }
    size_t headers_size = header->e_phnum * sizeof(Elf64_Phdr);
    if (pread(fd, image->segments, headers_size, header->e_phoff) != (ssize_t)headers_size) fail("program headers");

    size_t alignment = page_size;
    uintptr_t first = UINTPTR_MAX;
    uintptr_t last = 0;
    int has_entry = 0;

    for (size_t index = 0; index < header->e_phnum; index++) {
        const Elf64_Phdr *segment = &image->segments[index];
        if (segment->p_type == PT_INTERP) image->interpreter = 1;
        if (segment->p_type != PT_LOAD || segment->p_memsz == 0) continue;
        if (segment->p_vaddr > MAX_IMAGE || segment->p_memsz > MAX_IMAGE
            || segment->p_offset > (size_t)stat.st_size || segment->p_filesz > (size_t)stat.st_size - segment->p_offset
            || segment->p_filesz > segment->p_memsz
            || (segment->p_vaddr & (page_size - 1)) != (segment->p_offset & (page_size - 1))
            || !segment->p_align || segment->p_align > MAX_IMAGE || (segment->p_align & (segment->p_align - 1))
            || (segment->p_flags & (PF_X | PF_W)) == (PF_X | PF_W)) {
            fail("unsupported load segment");
        }
        uintptr_t start = down(segment->p_vaddr, page_size);
        uintptr_t end = up(segment->p_vaddr + segment->p_memsz, page_size);
        if (start < first) first = start;
        if (end > last) last = end;
        if (segment->p_align > alignment) alignment = segment->p_align;
        if (header->e_entry >= segment->p_vaddr && header->e_entry < segment->p_vaddr + segment->p_filesz
            && (segment->p_flags & PF_X)) has_entry = 1;
    }
    if (!has_entry || last <= first || last - first > MAX_IMAGE) fail("missing load range or entry");

    size_t span = last - first;
    int fixed = header->e_type == ET_EXEC;
    size_t reserve_length = fixed ? span : span + alignment;
    void *reserved = mmap(fixed ? (void *)first : NULL, reserve_length, PROT_NONE,
                          MAP_PRIVATE | MAP_ANONYMOUS | (fixed ? MAP_FIXED_NOREPLACE : 0), -1, 0);
    if (reserved == MAP_FAILED || (fixed && (uintptr_t)reserved != first)) fail("cannot reserve ELF address range");
    image->bias = fixed ? 0 : up((uintptr_t)reserved - first, alignment);

    for (size_t index = 0; index < header->e_phnum; index++) {
        const Elf64_Phdr *segment = &image->segments[index];
        if (segment->p_type != PT_LOAD || segment->p_memsz == 0) continue;
        uintptr_t address = image->bias + segment->p_vaddr;
        uintptr_t start = down(address, page_size);
        uintptr_t file_end = address + segment->p_filesz;
        uintptr_t mem_end = address + segment->p_memsz;
        uintptr_t anonymous = segment->p_filesz ? up(file_end, page_size) : start;
        int protection = 0;
        if (segment->p_flags & PF_R) protection |= PROT_READ;
        if (segment->p_flags & PF_W) protection |= PROT_WRITE;
        if (segment->p_flags & PF_X) protection |= PROT_EXEC;
        if (segment->p_filesz && mmap((void *)start, anonymous - start, protection, MAP_PRIVATE | MAP_FIXED,
                                    fd, down(segment->p_offset, page_size)) == MAP_FAILED) fail(strerror(errno));
        if (segment->p_filesz && mem_end > file_end && anonymous > file_end) {
            if (!(protection & PROT_WRITE)) fail("read-only load segment requires zero filling");
            memset((void *)file_end, 0, anonymous - file_end);
        }
        if (up(mem_end, page_size) > anonymous
            && mmap((void *)anonymous, up(mem_end, page_size) - anonymous, protection,
                    MAP_PRIVATE | MAP_FIXED | MAP_ANONYMOUS, -1, 0) == MAP_FAILED) fail(strerror(errno));
        if (header->e_phoff >= segment->p_offset
            && header->e_phoff - segment->p_offset < segment->p_filesz
            && headers_size <= segment->p_filesz - (header->e_phoff - segment->p_offset)) {
            image->phdr = address + header->e_phoff - segment->p_offset;
        }
    }
    close(fd);
    if (!image->phdr) fail("program headers are not in a loadable segment");
}

static uintptr_t push_string(uintptr_t *top, uintptr_t bottom, const char *value) {
    size_t length = strlen(value) + 1;
    if (length > *top - bottom) fail("argument data exceeds the guest stack");
    *top -= length;
    memcpy((void *)*top, value, length);
    return *top;
}

static uintptr_t guest_stack(const struct image *program, uintptr_t loader, int argc, char **argv) {
    char *base = mmap(NULL, STACK_SIZE, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_STACK, -1, 0);
    if (base == MAP_FAILED || mprotect(base, page_size, PROT_NONE)) fail("guest stack");
    uintptr_t top = (uintptr_t)base + STACK_SIZE - 16;
    uintptr_t random = top;
    int fd = open("/dev/urandom", O_RDONLY | O_CLOEXEC);
    if (fd < 0 || read(fd, (void *)random, 16) != 16) fail("guest random seed");
    close(fd);

    uintptr_t bottom = (uintptr_t)base + STACK_SIZE / 2;
    uintptr_t platform = push_string(&top, bottom, "aarch64");
    uintptr_t home = push_string(&top, bottom, "HOME=/");
    uintptr_t path = push_string(&top, bottom, "PATH=/usr/bin:/bin");
    uintptr_t arguments[MAX_ARGUMENTS];
    for (int index = 0; index < argc; index++) arguments[index] = push_string(&top, bottom, argv[index]);

    const uintptr_t auxiliary[] = {
        AT_PHDR, program->phdr, AT_PHENT, sizeof(Elf64_Phdr), AT_PHNUM, program->header.e_phnum,
        AT_PAGESZ, page_size, AT_BASE, loader, AT_ENTRY, program->bias + program->header.e_entry,
        AT_UID, getuid(), AT_EUID, geteuid(), AT_GID, getgid(), AT_EGID, getegid(),
        AT_HWCAP, getauxval(AT_HWCAP), AT_HWCAP2, getauxval(AT_HWCAP2), AT_CLKTCK, getauxval(AT_CLKTCK),
        AT_SECURE, 0, AT_RANDOM, random, AT_EXECFN, arguments[0], AT_PLATFORM, platform,
        AT_SYSINFO_EHDR, getauxval(AT_SYSINFO_EHDR), AT_NULL, 0,
    };
    size_t frame_size = (argc + 5) * sizeof(uintptr_t) + sizeof(auxiliary);
    uintptr_t *stack = (uintptr_t *)down(top - frame_size, 16);
    uintptr_t *slot = stack;
    *slot++ = argc;
    for (int index = 0; index < argc; index++) *slot++ = arguments[index];
    *slot++ = 0;
    *slot++ = path;
    *slot++ = home;
    *slot++ = 0;
    memcpy(slot, auxiliary, sizeof(auxiliary));
    return (uintptr_t)stack;
}

int main(int argc, char **argv) {
    if (argc < 4 || argc - 3 > MAX_ARGUMENTS) return 2;
    page_size = sysconf(_SC_PAGESIZE);
    if (page_size < 4096 || page_size > 65536) return 2;
    struct image program = {0};
    struct image interpreter = {0};
    map_image(argv[1], &program);
    uintptr_t entry = program.bias + program.header.e_entry;
    if (program.interpreter) {
        if (strcmp(argv[2], "-") == 0) fail("missing explicit musl interpreter fixture");
        map_image(argv[2], &interpreter);
        if (interpreter.interpreter) fail("nested interpreter");
        entry = interpreter.bias + interpreter.header.e_entry;
    }
    enter_elf(guest_stack(&program, interpreter.bias, argc - 3, argv + 3), entry);
}
