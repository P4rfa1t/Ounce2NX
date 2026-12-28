// Pokopia: the thread that waits for parallel work helps with it. The code is
// games/pokopia/asm/parallel.inc, the same for every version; here are its
// places in this one. Source of patches/87-parallel.ini: run
// scripts/o2n_cave.py on this file after a change to either.
//! base = 0x730
//! patch = main+0x113eb40 0x3904e01f b:{work_start} parallel work: start
//! patch = main+0x113eac0 0xb9413008 b:{work_wait} parallel work: wait for the helpers

.macro WAKE_HELPER
    bl      main_13f05c
.endm
.macro RUN_ITEMS
    bl      main_113e940
.endm
.macro SIGNAL_FINISHED
    bl      main_112f99c
.endm
// the game's own wait: a loop over all helpers
.macro WAIT_FOR_HELPERS
    b       main_113eac4
.endm
// Is this the thread of the frame's update, which registered itself?
.macro IS_UPDATE_THREAD
    bl      main_1128d00
.endm
// Where the registered thread is kept: the function that registers the
// current thread (here it is registered already) leaves the place, less 39,
// in x8.
.macro REGISTERED_THREAD reg
    bl      main_1128d40
    add     \reg, x8, #39
.endm
// nn::os::GetCurrentThread, TryWaitEvent, LockMutex, UnlockMutex
.macro CURRENT_THREAD
    bl      main_2745f70
.endm
.macro TRY_WAIT_EVENT
    bl      main_2746cc0
.endm
.macro LOCK
    bl      main_2745de0
.endm
.macro UNLOCK
    bl      main_2745dd0
.endm

    .include "parallel.inc"
