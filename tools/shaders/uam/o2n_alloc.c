/* uam's memory allocator in the Windows and macOS builds: mimalloc in place
 * of the system's. On Linux mimalloc defines malloc and free itself, and this
 * file is not used.
 *
 * The system's libraries still hand out memory of their own (_wcsdup,
 * asprintf): free and realloc give that back to them. mi_is_in_heap_region
 * knows every block mimalloc handed out, of any size. */
#include <mimalloc.h>
#include <stddef.h>

#ifdef __APPLE__
/* uam's own calls find these before the system's; the system's libraries keep
 * theirs. new and delete are the exception: C++ has the program's in every
 * library. Those for overaligned types stay the system's, as a pair. */
#include <malloc/malloc.h>

void *malloc(size_t size) { return mi_malloc(size); }

void *calloc(size_t count, size_t size) { return mi_calloc(count, size); }

void free(void *p)
{
    malloc_zone_t *zone;
    if (!p)
        return;
    if (mi_is_in_heap_region(p))
        mi_free(p);
    else if ((zone = malloc_zone_from_ptr(p)))
        malloc_zone_free(zone, p);
}

void *realloc(void *p, size_t size)
{
    malloc_zone_t *zone;
    if (!p || mi_is_in_heap_region(p))
        return mi_realloc(p, size);
    zone = malloc_zone_from_ptr(p);
    return zone ? malloc_zone_realloc(zone, p, size) : NULL;
}

char *strdup(const char *s) { return mi_strdup(s); }

char *strndup(const char *s, size_t n) { return mi_strndup(s, n); }

/* operator new and new[], also (std::nothrow), and delete and delete[], also
 * with a size: their names in the C++ ABI. */
void *_Znwm(size_t size) { return mi_new(size); }
void *_Znam(size_t size) { return mi_new(size); }
void *_ZnwmRKSt9nothrow_t(size_t size, const void *tag) { (void)tag; return mi_new_nothrow(size); }
void *_ZnamRKSt9nothrow_t(size_t size, const void *tag) { (void)tag; return mi_new_nothrow(size); }
void _ZdlPv(void *p) { free(p); }
void _ZdaPv(void *p) { free(p); }
void _ZdlPvm(void *p, size_t size) { (void)size; free(p); }
void _ZdaPvm(void *p, size_t size) { (void)size; free(p); }
void _ZdlPvRKSt9nothrow_t(void *p, const void *tag) { (void)tag; free(p); }
void _ZdaPvRKSt9nothrow_t(void *p, const void *tag) { (void)tag; free(p); }

#else
/* Windows: the linker's --wrap (scripts/build-shader-tools.sh) sends every
 * call here, libstdc++'s new and delete too (it is linked in). */
void *__real_realloc(void *p, size_t size);
void __real_free(void *p);
size_t __real__msize(void *p);

void *__wrap_malloc(size_t size) { return mi_malloc(size); }

void *__wrap_calloc(size_t count, size_t size) { return mi_calloc(count, size); }

void *__wrap_realloc(void *p, size_t size)
{
    return !p || mi_is_in_heap_region(p) ? mi_realloc(p, size) : __real_realloc(p, size);
}

void __wrap_free(void *p)
{
    if (!p)
        return;
    if (mi_is_in_heap_region(p))
        mi_free(p);
    else
        __real_free(p);
}

char *__wrap_strdup(const char *s) { return mi_strdup(s); }

char *__wrap__strdup(const char *s) { return mi_strdup(s); }

size_t __wrap__msize(void *p)
{
    return p && mi_is_in_heap_region(p) ? mi_usable_size(p) : __real__msize(p);
}
#endif
