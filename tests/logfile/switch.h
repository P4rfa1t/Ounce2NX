#pragma once
/* The part of libnx that src/runtime/logfile.c uses, for tests/logfile.c (which
 * plays the clock and the pack store's fsp-srv session). */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef uint8_t u8;
typedef uint32_t u32;
typedef uint64_t u64;
typedef int64_t s64;
typedef u32 Result;

#define R_SUCCEEDED(r) ((r) == 0)
#define R_FAILED(r) ((r) != 0)

typedef struct {
    u32 session, object_id;
} Service;
typedef struct {
    Service s;
} FsFileSystem;
typedef struct {
    Service s;
} FsFile;
enum { FsOpenMode_Read = 1, FsOpenMode_Write = 2, FsOpenMode_Append = 4 };
enum { FsWriteOption_None = 0 };
typedef enum { FsPriority_Normal = 0, FsPriority_Low = 2 } FsPriority;

Result fsFsOpenFile(FsFileSystem *fs, const char *path, u32 mode, FsFile *out);
Result fsFileGetSize(FsFile *f, s64 *out);
Result fsFileWrite(FsFile *f, s64 off, const void *buf, u64 size, u32 option);
Result fsFileFlush(FsFile *f);
void fsFileClose(FsFile *f);
void fsSetPriority(FsPriority p);
u64 armGetSystemTick(void);
u64 armTicksToNs(u64 t);
