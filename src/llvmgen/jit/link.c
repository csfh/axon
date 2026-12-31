/*
 * llvmgen/jit/link.c - Links object files in memory, without LLVM.
 *
 * The objects are those of Axon's own functions, so this knows what is in them and no more: code
 * and data at fixed places, and the few kinds of references between them that x86-64 code from LLVM
 * has. When there is anything else, it gives up, and LLVM's own linker takes over. That one takes
 * longer, not least to load.
 */

#include "llvmgen/jit/internal.h"

#include <stdlib.h>
#include <string.h>

#if defined(__x86_64__) && defined(__linux__)

#include <dlfcn.h>
#include <elf.h>
#include <sys/mman.h>

static constexpr size_t PAGE = 4096;
static constexpr size_t STUB_SIZE = 8;

/* What a part of the memory may be used for. Each kind has its own pages. */
typedef enum : uint8_t { PART_CODE, PART_CONST, PART_DATA, NPARTS } part_t;

/* A name that several objects may use. */
typedef struct name_t {
    const char *text;
    uint8_t *at;   /* or null while it is not known */
    uint32_t slot; /* its place in the table of addresses, or 0 */
} name_t;

typedef struct object_t {
    const uint8_t *bytes;
    size_t size;
    const Elf64_Shdr *sections;
    uint32_t nsections;
    uint32_t symtab; /* the section, or 0 */
    const Elf64_Sym *syms;
    uint32_t nsyms;
    const char *strings;
    uint8_t **at;   /* where each section goes, or null */
    name_t **names; /* of each symbol, or null for a local one */
} object_t;

typedef struct linker_t {
    arena_t *arena;
    object_t *objects;
    size_t nobjects;
    name_t *names; /* by hash */
    size_t names_cap;
    uint8_t *mem;
    size_t size;
    uint8_t *stubs;    /* for each slot, a jump to its address */
    void **addresses;  /* slot 0 is not used */
    uint32_t nslots;
} linker_t;

/* ---- Reading ---- */

static bool is_inside(const object_t *o, uint64_t at, uint64_t size) {
    return at <= o->size && size <= o->size - at;
}

static bool read_symbols(object_t *o, const Elf64_Shdr *s) {
    const Elf64_Shdr *strings = &o->sections[s->sh_link < o->nsections ? s->sh_link : 0];
    if (strings->sh_type != SHT_STRTAB || strings->sh_size == 0 ||
        o->bytes[strings->sh_offset + strings->sh_size - 1] != '\0' ||
        s->sh_entsize != sizeof(Elf64_Sym) || s->sh_offset % alignof(Elf64_Sym) != 0) {
        return false;
    }
    o->strings = (const char *)o->bytes + strings->sh_offset;
    o->syms = (const Elf64_Sym *)(const void *)(o->bytes + s->sh_offset);
    o->nsyms = (uint32_t)(s->sh_size / sizeof(Elf64_Sym));
    for (uint32_t i = 0; i < o->nsyms; i++) {
        const Elf64_Sym *sym = &o->syms[i];
        uint8_t type = ELF64_ST_TYPE(sym->st_info);
        if (sym->st_name >= strings->sh_size || type == STT_TLS || type == STT_GNU_IFUNC ||
            (sym->st_shndx >= o->nsections && sym->st_shndx != SHN_ABS) ||
            (sym->st_shndx < o->nsections &&
             sym->st_value > o->sections[sym->st_shndx].sh_size)) {
            return false;
        }
    }
    return true;
}

/* Reads the headers. Returns false if they are wrong or if something is in there that only LLVM
 * can link. */
static bool read_object(object_t *o, const uint8_t *bytes, size_t size) {
    *o = (object_t){.bytes = bytes, .size = size};
    const Elf64_Ehdr *head = (const Elf64_Ehdr *)(const void *)bytes;
    if (bytes == nullptr || (uintptr_t)bytes % alignof(Elf64_Ehdr) != 0 || size < sizeof *head ||
        memcmp(head->e_ident, ELFMAG, SELFMAG) != 0 || head->e_ident[EI_CLASS] != ELFCLASS64 ||
        head->e_ident[EI_DATA] != ELFDATA2LSB || head->e_type != ET_REL ||
        head->e_machine != EM_X86_64 || head->e_shentsize != sizeof(Elf64_Shdr) ||
        head->e_shoff % alignof(Elf64_Shdr) != 0 || head->e_shnum == 0 ||
        !is_inside(o, head->e_shoff, (uint64_t)head->e_shnum * sizeof(Elf64_Shdr))) {
        return false;
    }
    o->sections = (const Elf64_Shdr *)(const void *)(bytes + head->e_shoff);
    o->nsections = head->e_shnum;
    for (uint32_t i = 0; i < o->nsections; i++) {
        const Elf64_Shdr *s = &o->sections[i];
        if (s->sh_type != SHT_NOBITS && !is_inside(o, s->sh_offset, s->sh_size)) {
            return false;
        }
    }
    for (uint32_t i = 0; i < o->nsections; i++) {
        const Elf64_Shdr *s = &o->sections[i];
        if ((s->sh_flags & SHF_ALLOC) != 0 &&
            ((s->sh_type != SHT_PROGBITS && s->sh_type != SHT_NOBITS) ||
             (s->sh_flags & SHF_TLS) != 0 || s->sh_addralign > PAGE ||
             (s->sh_addralign & (s->sh_addralign - 1)) != 0 || s->sh_size > (1u << 30))) {
            return false;
        }
        if (s->sh_type == SHT_SYMTAB) {
            if (o->symtab != 0 || !read_symbols(o, s)) {
                return false;
            }
            o->symtab = i;
        }
        if (s->sh_type == SHT_REL ||
            (s->sh_type == SHT_RELA &&
             (s->sh_entsize != sizeof(Elf64_Rela) || s->sh_offset % alignof(Elf64_Rela) != 0 ||
              s->sh_info >= o->nsections))) {
            return false;
        }
    }
    return true;
}

bool lg_can_link(const uint8_t *bytes, size_t size) {
    object_t o;
    return read_object(&o, bytes, size);
}

/* ---- Names ---- */

/* Most names end in a hash. */
static uint64_t hash_name(const char *text) {
    size_t len = strlen(text);
    uint64_t first = 0;
    uint64_t last = 0;
    memcpy(&first, text, len < 8 ? len : 8);
    memcpy(&last, text + (len < 8 ? 0 : len - 8), len < 8 ? len : 8);
    uint64_t h = (first ^ len) * UINT64_C(0x9E3779B97F4A7C15);
    h = (h ^ h >> 32 ^ last) * UINT64_C(0xD6E8FEB86659FD93);
    return h ^ h >> 32;
}

static name_t *name_of(linker_t *l, const char *text) {
    for (size_t i = hash_name(text) & (l->names_cap - 1);; i = (i + 1) & (l->names_cap - 1)) {
        name_t *n = &l->names[i];
        if (n->text == nullptr) {
            n->text = text;
        }
        if (n->text == text || strcmp(n->text, text) == 0) {
            return n;
        }
    }
}

/* Makes the names of all symbols, those of the runtime, and those of C functions. */
static bool collect_names(linker_t *l, const lg_symbol_t *known, size_t nknown, size_t *nnames) {
    size_t n = nknown;
    for (size_t i = 0; i < l->nobjects; i++) {
        n += l->objects[i].nsyms;
    }
    *nnames = n;
    l->names_cap = 64;
    while (l->names_cap < n * 2) {
        l->names_cap *= 2;
    }
    l->names = arena_alloc_zeroed(l->arena, l->names_cap * sizeof *l->names);
    if (l->names == nullptr) {
        return false;
    }
    for (size_t i = 0; i < nknown; i++) {
        name_of(l, known[i].name)->at = (uint8_t *)known[i].address;
    }
    for (size_t i = 0; i < l->nobjects; i++) {
        object_t *o = &l->objects[i];
        o->names = arena_alloc_zeroed(l->arena, (o->nsyms + 1) * sizeof *o->names);
        if (o->names == nullptr) {
            return false;
        }
        for (uint32_t k = 1; k < o->nsyms; k++) {
            if (ELF64_ST_BIND(o->syms[k].st_info) != STB_LOCAL) {
                o->names[k] = name_of(l, o->strings + o->syms[k].st_name);
            }
        }
    }
    return true;
}

/* ---- Memory ---- */

static part_t part_of(const Elf64_Shdr *s) {
    return (s->sh_flags & SHF_EXECINSTR) != 0 ? PART_CODE
           : (s->sh_flags & SHF_WRITE) != 0   ? PART_DATA
                                              : PART_CONST;
}

/* Gives every section a place, and copies it there. */
static bool place_sections(linker_t *l, size_t nnames, size_t starts[NPARTS + 1]) {
    size_t sizes[NPARTS] = {[PART_CODE] = (nnames + 1) * STUB_SIZE,
                            [PART_CONST] = (nnames + 1) * sizeof(void *)};
    for (size_t i = 0; i < l->nobjects; i++) {
        object_t *o = &l->objects[i];
        o->at = arena_alloc_zeroed(l->arena, o->nsections * sizeof *o->at);
        if (o->at == nullptr) {
            return false;
        }
        for (uint32_t k = 0; k < o->nsections; k++) {
            const Elf64_Shdr *s = &o->sections[k];
            if ((s->sh_flags & SHF_ALLOC) != 0) {
                size_t *size = &sizes[part_of(s)];
                size_t align = s->sh_addralign > 0 ? s->sh_addralign : 1;
                *size = (*size + align - 1) & ~(align - 1);
                o->at[k] = (uint8_t *)*size; /* from the start of its part */
                *size += s->sh_size;
            }
        }
    }
    starts[0] = 0;
    for (size_t p = 0; p < NPARTS; p++) {
        starts[p + 1] = starts[p] + ((sizes[p] + PAGE - 1) & ~(PAGE - 1));
    }
    l->size = starts[NPARTS];
    if (l->size > (1u << 30)) {
        return false;
    }
    /* Near the runtime if there is room, so that its functions can be called directly. */
    uintptr_t near = ((uintptr_t)&lg_can_link & ~(PAGE - 1)) - (256u << 20) - l->size;
    void *mem = mmap((void *)near, l->size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS,
                     -1, 0);
    if (mem == MAP_FAILED) {
        return false;
    }
    l->mem = mem;
    l->stubs = l->mem;
    l->addresses = (void **)(void *)(l->mem + starts[PART_CONST]);
    for (size_t i = 0; i < l->nobjects; i++) {
        object_t *o = &l->objects[i];
        for (uint32_t k = 0; k < o->nsections; k++) {
            const Elf64_Shdr *s = &o->sections[k];
            if ((s->sh_flags & SHF_ALLOC) != 0) {
                o->at[k] = l->mem + starts[part_of(s)] + (size_t)o->at[k];
                if (s->sh_type != SHT_NOBITS) {
                    memcpy(o->at[k], o->bytes + s->sh_offset, s->sh_size);
                }
            }
        }
    }
    return true;
}

/* ---- Linking ---- */

/* Finds out where all names are. Returns false when one is nowhere or in two places. */
static bool resolve_names(linker_t *l) {
    for (size_t i = 0; i < l->nobjects; i++) {
        const object_t *o = &l->objects[i];
        for (uint32_t k = 1; k < o->nsyms; k++) {
            const Elf64_Sym *sym = &o->syms[k];
            if (o->names[k] == nullptr || sym->st_shndx == SHN_UNDEF) {
                continue;
            }
            if (o->names[k]->at != nullptr || sym->st_shndx == SHN_ABS ||
                o->at[sym->st_shndx] == nullptr) {
                return false;
            }
            o->names[k]->at = o->at[sym->st_shndx] + sym->st_value;
        }
    }
    for (size_t i = 0; i < l->names_cap; i++) {
        name_t *n = &l->names[i];
        if (n->text != nullptr && n->text[0] != '\0' && n->at == nullptr) {
            n->at = dlsym(RTLD_DEFAULT, n->text);
            if (n->at == nullptr) {
                return false;
            }
        }
    }
    return true;
}

static bool put_distance(uint8_t *place, const uint8_t *to, int64_t addend) {
    int64_t distance = (int64_t)((uintptr_t)to - (uintptr_t)place + (uint64_t)addend);
    int32_t val = (int32_t)distance;
    memcpy(place, &val, sizeof val);
    return val == distance;
}

/* The place in the table with the address of `n`. */
static uint32_t slot_of(linker_t *l, name_t *n) {
    if (n->slot == 0) {
        n->slot = ++l->nslots;
        l->addresses[n->slot] = n->at;
        uint8_t *stub = l->stubs + n->slot * STUB_SIZE;
        stub[0] = 0xFF; /* jmp *address(%rip) */
        stub[1] = 0x25;
        (void)put_distance(stub + 2, (const uint8_t *)&l->addresses[n->slot], -4);
    }
    return n->slot;
}

static bool relocate(linker_t *l, const object_t *o, const Elf64_Shdr *s) {
    uint8_t *base = o->at[s->sh_info];
    uint64_t size = o->sections[s->sh_info].sh_size;
    const Elf64_Rela *relas = (const Elf64_Rela *)(const void *)(o->bytes + s->sh_offset);
    for (size_t i = 0; i < s->sh_size / sizeof *relas; i++) {
        const Elf64_Rela *r = &relas[i];
        uint32_t k = ELF64_R_SYM(r->r_info);
        uint32_t type = ELF64_R_TYPE(r->r_info);
        size_t width = type == R_X86_64_64 ? 8 : 4;
        if (s->sh_link != o->symtab || k == 0 || k >= o->nsyms || size < width ||
            r->r_offset > size - width) {
            return false;
        }
        name_t *n = o->names[k];
        const Elf64_Sym *sym = &o->syms[k];
        if (n == nullptr && (sym->st_shndx >= o->nsections || o->at[sym->st_shndx] == nullptr)) {
            return false;
        }
        const uint8_t *to = n != nullptr ? n->at : o->at[sym->st_shndx] + sym->st_value;
        uint8_t *place = base + r->r_offset;
        switch (type) {
        case R_X86_64_64: {
            uint64_t val = (uintptr_t)to + (uint64_t)r->r_addend;
            memcpy(place, &val, sizeof val);
            break;
        }
        case R_X86_64_PC32:
            if (!put_distance(place, to, r->r_addend)) {
                return false;
            }
            break;
        case R_X86_64_PLT32:
            if (!put_distance(place, to, r->r_addend) &&
                (n == nullptr ||
                 !put_distance(place, l->stubs + slot_of(l, n) * STUB_SIZE, r->r_addend))) {
                return false;
            }
            break;
        case R_X86_64_GOTPCREL:
        case R_X86_64_GOTPCRELX:
        case R_X86_64_REX_GOTPCRELX:
            /* A load of an address that is near enough becomes an instruction that works it out. */
            if (type == R_X86_64_REX_GOTPCRELX && r->r_offset >= 2 && place[-2] == 0x8B &&
                r->r_addend == -4 && put_distance(place, to, r->r_addend)) {
                place[-2] = 0x8D;
            } else if (n == nullptr ||
                       !put_distance(place, (const uint8_t *)&l->addresses[slot_of(l, n)],
                                     r->r_addend)) {
                return false;
            }
            break;
        default:
            return false;
        }
    }
    return true;
}

bool lg_link(arena_t *arena, const llvmgen_obj_t *objs, size_t nobjs, const lg_symbol_t *known,
             size_t nknown, const char *entry, lg_linked_t *out) {
    linker_t l = {.arena = arena, .nobjects = nobjs};
    l.objects = arena_alloc_zeroed(arena, nobjs * sizeof *l.objects);
    if (l.objects == nullptr) {
        return false;
    }
    for (size_t i = 0; i < nobjs; i++) {
        if (!read_object(&l.objects[i], objs[i].bytes, objs[i].size)) {
            return false;
        }
    }
    size_t nnames = 0;
    size_t starts[NPARTS + 1];
    if (!collect_names(&l, known, nknown, &nnames) || !place_sections(&l, nnames, starts)) {
        return false;
    }
    *out = (lg_linked_t){.mem = l.mem, .size = l.size};
    bool ok = resolve_names(&l);
    for (size_t i = 0; i < nobjs && ok; i++) {
        const object_t *o = &l.objects[i];
        for (uint32_t k = 0; k < o->nsections && ok; k++) {
            const Elf64_Shdr *s = &o->sections[k];
            if (s->sh_type == SHT_RELA && o->at[s->sh_info] != nullptr) {
                ok = relocate(&l, o, s);
            }
        }
    }
    out->entry = ok ? name_of(&l, entry)->at : nullptr;
    ok = ok && out->entry != nullptr &&
         mprotect(l.mem, starts[PART_CONST], PROT_READ | PROT_EXEC) == 0 &&
         mprotect(l.mem + starts[PART_CONST], starts[PART_DATA] - starts[PART_CONST], PROT_READ) == 0;
    if (!ok) {
        lg_unlink(out);
    }
    return ok;
}

void lg_unlink(lg_linked_t *linked) {
    if (linked->mem != nullptr) {
        (void)munmap(linked->mem, linked->size);
    }
    *linked = (lg_linked_t){0};
}

#else

bool lg_can_link(const uint8_t *bytes, size_t size) {
    (void)bytes;
    (void)size;
    return false;
}

bool lg_link(arena_t *arena, const llvmgen_obj_t *objs, size_t nobjs, const lg_symbol_t *known,
             size_t nknown, const char *entry, lg_linked_t *out) {
    (void)arena;
    (void)objs;
    (void)nobjs;
    (void)known;
    (void)nknown;
    (void)entry;
    *out = (lg_linked_t){0};
    return false;
}

void lg_unlink(lg_linked_t *linked) {
    (void)linked;
}

#endif
