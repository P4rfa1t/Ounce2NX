/* limitlessNX - independent LSFG3-style frame generation for Nintendo Switch (deko3d)
 * SPDX-License-Identifier: MIT
 */
#pragma once

#include <deko3d.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Optional allocator hook for all internal memory blocks.
 * NULL selects deko3d's dkMemBlockCreate. */
typedef DkMemBlock (*limitless_memblock_fn)(const DkMemBlockMaker *maker);

/* Generation cadence. All modes produce generated frames from the current
 * pair of real frames and never buffer a frame behind the caller's back. */
typedef enum LimitlessFgMode {
    /* One generated frame per real frame: 2x (30 -> 60, 25 -> 50, 20 -> 40).
     * After warm-up record() returns true on every call; present generated
     * then real for each source frame. */
    LimitlessFgMode_2X = 0,
    /* Smooth 1.5x cadence (e.g. 20 real -> 30 output, 30 -> 45):
     * After warm-up record() returns true on every source frame with the
     * interpolation phase alternating 2/3, 1/3 (source frame n=1 uses 2/3
     * between frames 0 and 1; n=2 uses 1/3 between frames 1 and 2; ...).
     * Present the generated frame after every call, and also present the real
     * input frame after every second call (even source frame index 2,4,...),
     * held to the following output slot.  Over two real inputs this produces
     * three uniformly spaced outputs: generated(2/3), generated(1/3), real.
     * On a 60 Hz display hold each distinct output frame for two refreshes
     * (30 fps output from 20 fps input). Use record_times() for explicit
     * timestamps or other multipliers. */
    LimitlessFgMode_1_5X = 1,
} LimitlessFgMode;

/* How the compute passes of one record() call are separated (see
 * limitless_fg_set_schedule()). Every schedule keeps dependent passes in
 * order, so each pass reads the same data by construction; on desktop Vulkan
 * the frames were bit-identical. Confirmation on Switch hardware is pending. */
typedef enum LimitlessFgSchedule {
    /* Default. Passes are grouped into dependency stages: a pass waits only
     * for the earlier passes whose images it reads or overwrites, so
     * independent passes (for example the feature passes of all pyramid
     * levels) run concurrently. Stages are separated by a compute
     * wait-for-idle plus texture cache invalidate. */
    LimitlessFgSchedule_Stages = 0,
    /* The same stages, separated by full barriers (deko3d DkBarrier_Full). */
    LimitlessFgSchedule_StagesFull = 1,
    /* A full barrier after every pass, as in a plain dependent pass list. */
    LimitlessFgSchedule_Serial = 2,
} LimitlessFgSchedule;

/* Kernel of the final full-resolution generate pass (see
 * limitless_fg_set_generate_kernel()). Both give the same image within 1-2
 * LSB of 8-bit output; they differ in how they read the flow maps. */
typedef enum LimitlessFgGenerateKernel {
    /* Default. Two filtered RGBA16F texture fetches of the flow maps per
     * pixel (plus the four frame and four logit fetches every kernel does). */
    LimitlessFgGenerate_Texture = 0,
    /* Each 16x16 tile loads the few flow texels it covers into shared memory
     * once and filters them in ALU: 2 fewer texture instructions per pixel,
     * about 70 more ALU instructions, slower than Texture on a Switch. Frames
     * under 128 px wide or high (flow grid larger than the frame) use the
     * texture kernel. */
    LimitlessFgGenerate_Tiled = 1,
    /* The texture kernel with a per-pixel texture size query instead of the
     * frame size from the uniform block. Bit-identical to
     * LimitlessFgGenerate_Texture. */
    LimitlessFgGenerate_TextureQuery = 2,
} LimitlessFgGenerateKernel;

/* One compute pass of a profiled call (see limitless_fg_set_profile()). */
typedef struct LimitlessFgProfilePass {
    uint32_t kernel;   /* kernel index; limitless_fg_kernel_name() names it */
    uint32_t interval; /* ran between report `interval` and report `interval + 1` */
    uint32_t groups_x; /* dispatch size in work groups (one group deep) */
    uint32_t groups_y;
} LimitlessFgProfilePass;

typedef struct LimitlessFgConfig {
    DkDevice device;
    uint32_t width;   /* real frame width in pixels (>= 64) */
    uint32_t height;  /* real frame height in pixels (>= 64) */
    uint32_t quality; /* 0 = performance network (2 feature maps), 1 = quality network (4 maps) */
    uint32_t mode;    /* LimitlessFgMode value; 0 = 2x */
    limitless_memblock_fn memblock_create; /* optional, may be NULL */

    /* ---- Extended LSFG3-equivalent options (zero selects the default) ---- */
    /* Output flow grid scale: flow = floor(flow_scale * W/H). Default 0.25.
     * As in LSFG3, if the quarter flow grid would be smaller than 32 pixels
     * in either dimension, flow_scale is raised to ceil(100*max(128/W,128/H))/100. */
    float flow_scale;
    /* Delta refinement depth = clamp(3 + iteration_delta, 1, levels-1).
     * Default 0 (3 refined levels). */
    int32_t iteration_delta;
    /* 0 = enable the beta/guide (UI detection) subsystem (default),
     * nonzero = skip it (flow attenuation input is treated as zero). */
    uint32_t guide_disable;
    /* Guide sigmoid threshold used by the beta.4 pass. 0 selects 0.5. */
    float ui_threshold;
    /* AdvancedColorKind passed to the luma pyramid: 0 = SDR (default),
     * 1 = gamma 2.2 luma (LSFG3 HDR10-style input). */
    uint32_t advanced_color_kind;
    /* nonzero = HDR frame path: history/generated frames are RGBA16F and
     * mipmap luma applies the LSFG3 HDR transfer scale; 0 = RGBA8 SDR. */
    uint32_t hdr_support;
    /* Number of generated output images (0 = 1, max 4). A value >= 2 gives
     * a ping-pong output ring; set >= 3/4 to record multi-timestamp frames
     * (3x/4x) in one record_times() call. */
    uint32_t generated_images;
    /* The network pack (below): required, read only during
     * limitless_fg_create(), so the caller may free it afterwards. 4-byte
     * aligned at least (deko3d reads each module's header in place). */
    const void *network_pack;
    size_t network_pack_size;
    /* nonzero = UI masks: the host may give each real frame a mask of the
     * UI drawn over its scene (limitless_fg_ui_input(), below). Adds two R8
     * images of limitless_fg_ui_width() x limitless_fg_ui_height(). 0 = none:
     * no extra images or passes. */
    uint32_t ui_mask;
} LimitlessFgConfig;

/* ---- Network pack ----
 * limitlessNX contains no part of Lossless Scaling. Its 46 network shaders
 * carry LSFG3's weights, so tools/lsfg_convert.py makes them on the user's
 * PC from the Lossless.dll of their own copy of Lossless Scaling, into one
 * file: limitlessnx-network.pack. The host reads that file and passes it in
 * LimitlessFgConfig. A pack works only with a limitlessNX built from the
 * same converter (its version is part of the pack); after an update it is
 * refused as LimitlessFgPack_OtherVersion and has to be made again. */
typedef enum LimitlessFgPackStatus {
    LimitlessFgPack_Ok = 0,
    LimitlessFgPack_Missing,      /* no pack given (NULL or size 0) */
    LimitlessFgPack_NotAPack,     /* not a network pack */
    LimitlessFgPack_OtherFormat,  /* a pack format this build does not read */
    LimitlessFgPack_OtherVersion, /* made by another limitlessNX version's converter */
    LimitlessFgPack_Damaged,      /* truncated, or a bad table entry or module */
    LimitlessFgPack_WrongModules, /* a network module missing, doubled or unknown */
} LimitlessFgPackStatus;

/* Checks a pack as limitless_fg_create() would, so the host can say why a
 * generator could not be made. */
LimitlessFgPackStatus limitless_fg_check_pack(const void *pack, size_t size);
/* A short English reason for a status, for logs. */
const char *limitless_fg_pack_status_text(LimitlessFgPackStatus status);

typedef struct LimitlessFg LimitlessFg;

/* Command memory for the DkQueue that submits frame-gen command lists
 * (DkQueueMaker.commandMemorySize). With deko3d's default, 64 KiB, each
 * frame-gen submit waits for command memory and blocks the CPU for tens of
 * milliseconds per real frame; 1 MiB never waits, in every mode. The game's
 * own command lists share this memory. See docs/integration.md, "Queue
 * setup". */
#define LIMITLESS_FG_QUEUE_COMMAND_MEMORY (1024u * 1024u)

LimitlessFg *limitless_fg_create(const LimitlessFgConfig *config);
void limitless_fg_destroy(LimitlessFg *fg);

/* The internal history image for the next real frame. The host draws or
 * blits the real frame into this image before calling record()/record_times().
 * It alternates between two internal images every real frame. */
const DkImage *limitless_fg_input(const LimitlessFg *fg);

/* Latest generated frame image (or guide mip0 when guide debug is enabled).
 * Valid until subsequent generation overwrites that output slot. */
const DkImage *limitless_fg_generated(const LimitlessFg *fg);

/* Generated output image for timestamp index [0, count) of the most recent
 * generating record_times() call. Returns NULL if index is out of range. */
const DkImage *limitless_fg_generated_at(const LimitlessFg *fg, uint32_t index);

/* Guide/UI mask mip0 image (R8), or NULL when the guide subsystem is disabled. */
const DkImage *limitless_fg_guide(const LimitlessFg *fg);

uint32_t limitless_fg_width(const LimitlessFg *fg);
uint32_t limitless_fg_height(const LimitlessFg *fg);
uint32_t limitless_fg_flow_width(const LimitlessFg *fg);
uint32_t limitless_fg_flow_height(const LimitlessFg *fg);
uint32_t limitless_fg_levels(const LimitlessFg *fg);
uint32_t limitless_fg_delta_levels(const LimitlessFg *fg);
float limitless_fg_flow_scale(const LimitlessFg *fg);
LimitlessFgMode limitless_fg_mode(const LimitlessFg *fg);

/* Number of generated timestamps in the most recent generating call. */
uint32_t limitless_fg_generated_count(const LimitlessFg *fg);

/* Interpolation phase t in (0, 1) used by subsequent record() calls in 2x
 * mode: t = 0 is the previous real frame, t = 1 is the current real frame.
 * Default is 0.5. Invalid values (NaN, <= 0, >= 1) are ignored; values very
 * close to 0/1 are clamped to [0.001, 0.999]. In 1.5x mode record() uses its
 * automatic alternating 2/3, 1/3 cadence (record_times() still honors the
 * explicit timestamps passed by the caller). */
void limitless_fg_set_phase(LimitlessFg *fg, float t);
float limitless_fg_phase(const LimitlessFg *fg);

/* Guide/UI threshold used by the beta.4 pass (LSFG3 ui_detection_threshold).
 * Values are clamped to [0, 1]. */
void limitless_fg_set_ui_threshold(LimitlessFg *fg, float threshold);
float limitless_fg_ui_threshold(const LimitlessFg *fg);

/* When enabled (LSFG3 ui_detection_debug), limitless_fg_generated() returns
 * the guide mip0 image instead of the generated frame. */
void limitless_fg_set_guide_debug(LimitlessFg *fg, bool enabled);
bool limitless_fg_guide_debug(const LimitlessFg *fg);

/* Pass schedule for subsequent record() calls (default
 * LimitlessFgSchedule_Stages; the development reference backend defaults to
 * LimitlessFgSchedule_Serial). Passes that depend on each other keep their
 * order in every schedule, so each pass reads the same data; the other
 * schedules are there to compare GPU time. Every call starts
 * and ends with a full barrier in all schedules. Invalid values are ignored. */
void limitless_fg_set_schedule(LimitlessFg *fg, LimitlessFgSchedule schedule);
LimitlessFgSchedule limitless_fg_schedule(const LimitlessFg *fg);

/* Generate kernel for subsequent record() calls (default
 * LimitlessFgGenerate_Texture). Invalid values are ignored. The development
 * reference backend accepts the call but always runs the Lossless kernel. */
void limitless_fg_set_generate_kernel(LimitlessFg *fg, LimitlessFgGenerateKernel kernel);
LimitlessFgGenerateKernel limitless_fg_generate_kernel(const LimitlessFg *fg);

/* GPU time per pass (measurement). With profiling on, each record, push and
 * generate call writes DkCounter_Timestamp reports to `reports`: report i at
 * reports + 16 * i, each 16 bytes (the 64-bit counter, then the 64-bit GPU
 * timestamp; dkTimestampToNs() converts a difference). Report 0 is written
 * right before the call's first pass, after its opening barrier, and one
 * more after every barrier that follows a pass. Interval i, from report i to
 * report i + 1, is one stage of the pass schedule with the barrier that ends
 * it:
 * - LimitlessFgSchedule_Serial: one pass each, so passes + 1 reports.
 * - LimitlessFgSchedule_Stages and _StagesFull: the passes of one dependency
 *   stage, which run together, so stages + 1 reports.
 * The reports add commands but change no other: the same passes and
 * barriers in the same order.
 *
 * Every call writes from report 0 again. To read several calls of one
 * command list (push() then generate()), call this before each one with its
 * own area, and read limitless_fg_profile_info() after each one. Reports
 * past max_reports are not written and the call is flagged (see
 * limitless_fg_profile_reports()). Read the reports once the GPU has
 * finished the command list (after its fence, for example), from memory the
 * CPU reads uncached (DkMemBlockFlags_CpuUncached | DkMemBlockFlags_GpuUncached).
 *
 * reports == 0 or max_reports == 0 turns profiling off, the default: calls
 * then record exactly what they record without it, and the information of
 * the last profiled call stays readable. The first call that turns profiling
 * on allocates the pass table (16 bytes for each pass a call can have);
 * record calls never allocate. Returns false, with profiling off, if fg is
 * NULL or that allocation fails. */
bool limitless_fg_set_profile(LimitlessFg *fg, DkGpuAddr reports, uint32_t max_reports);

/* Reports written by the last call recorded with profiling on (0 if none, or
 * if that call failed before its passes; a call refused before recording
 * anything leaves the information unchanged). *overflow, if not NULL, is set
 * to whether that call needed more than max_reports. */
uint32_t limitless_fg_profile_reports(const LimitlessFg *fg, bool *overflow);

/* The passes of that call, in the order the GPU runs them, each with the
 * interval it ran in. Writes the first min(count, max) to out (which may be
 * NULL when max is 0) and returns count. */
uint32_t limitless_fg_profile_info(const LimitlessFg *fg, LimitlessFgProfilePass *out,
                                   uint32_t max);

/* Name of kernel index `kernel` (LimitlessFgProfilePass.kernel), as the
 * shader and network pack modules are named: "generate", "mipmaps6",
 * "conv_m4_o4__q_gamma2" (network kernels end in __q_ for the quality network
 * or __p_ for performance, then the pass). NULL past the last kernel, so a
 * loop from 0 lists them all. */
const char *limitless_fg_kernel_name(uint32_t kernel);

/* Forget temporal history (call after a pause, resize, or swapchain rebuild). */
void limitless_fg_reset(LimitlessFg *fg);

/* Record the frame-generation pipeline for the real frame drawn into input().
 * Returns true when generated output(s) are available; see generated() and
 * generated_at(). All work is compute on the caller's queue: no CPU sync,
 * readback or extra frame buffering. The first call after create/reset is a
 * warm-up and returns false. After warm-up every call records a full
 * generation chain in both 2x and 1.5x modes (see LimitlessFgMode for the 1.5x
 * presentation cadence). */
bool limitless_fg_record(LimitlessFg *fg, DkCmdBuf cmd);

/* Multi-timestamp generation (LSFG3 multi-generated / 3x / 4x cadence):
 * records one prepass for the real frame and one full generation chain per
 * timestamp, writing to distinct output images. `count` must be 1..generated_images.
 * Timestamps must be finite and in (0,1); invalid input returns false without
 * recording anything. */
bool limitless_fg_record_times(LimitlessFg *fg, DkCmdBuf cmd,
                               const float *timestamps, uint32_t count);

/* Same as record_times(), but copies the real frame from an external image
 * region instead of using input(). `source` must be a view of an image in the
 * same format as the history images (RGBA8 SDR or RGBA16F HDR) and large enough
 * for offset_x + width by offset_y + height. The copy runs through the
 * LSFG3-style InputOffset copy shader. */
bool limitless_fg_record_times_copy(LimitlessFg *fg, DkCmdBuf cmd,
                                    const DkImageView *source,
                                    uint32_t offset_x, uint32_t offset_y,
                                    const float *timestamps, uint32_t count);

/* Split API for frame pacing (see limitless/pacer.h): push real frames and
 * generate single frames on demand, so a pacer can decide per display
 * refresh. record()/record_times() are push + generate in one call and are
 * unchanged.
 *
 * push() records the prepass for the real frame in input() (push_copy():
 * copied from `source`, as record_times_copy()). The generator then holds the
 * pair (previous push, this push). Returns true once a pair exists (the first
 * push after create/reset is a warm-up and returns false).
 *
 * generate() records one generation chain at t in (0,1) between the pair's
 * frames into the next output image and returns that image (NULL if there is
 * no pair yet or t is invalid). Any number of generate() calls may follow one
 * push, each into the next of generated_images output images: an output is
 * overwritten generated_images generate() calls later, so keep that many
 * above the number of generated frames queued for display.
 *
 * Rules:
 * - Push real frames in order, one push per real frame, only when a decision
 *   first needs the new pair. After a skip (hitch) push only the two frames
 *   of the new pair.
 * - input() is the image the next push() reads. Until that push it still
 *   holds the older frame of the current pair, which generate() samples: with
 *   push(), write input() only right before push(), after the last generate()
 *   for the current pair is recorded. Hosts that keep their own frames use
 *   push_copy().
 * - Each record/push/generate call uses one of 8 uniform buffer slots: at
 *   most 8 such calls may be queued on the GPU and not yet complete.
 * - LimitlessFg is not thread safe: make every call from one thread (in a
 *   paced host, the thread that presents at each vblank). */
bool limitless_fg_push(LimitlessFg *fg, DkCmdBuf cmd);
bool limitless_fg_push_copy(LimitlessFg *fg, DkCmdBuf cmd, const DkImageView *source,
                            uint32_t offset_x, uint32_t offset_y);
const DkImage *limitless_fg_generate(LimitlessFg *fg, DkCmdBuf cmd, float t);

/* ---- UI masks (LimitlessFgConfig.ui_mask) ----
 * A game draws its HUD and text over the finished scene; warped with the
 * scene, they wobble, and a warped sample that lands on them drags pieces
 * of them over the scene. A host that knows which pixels are UI (the game
 * draws them after a point it can see) passes a mask with the frame: R8,
 * 0 scene to 1 UI, the same picture as the frame at limitless_fg_ui_width()
 * x limitless_fg_ui_height() (half the frame size, rounded up), written into
 * limitless_fg_ui_input() before the frame's push, in that push's command
 * list or one before it on the same queue, as limitless_fg_input().
 *
 * limitless_fg_push_ui(fg, cmd, true) pushes the frame with its mask;
 * limitless_fg_push() or push_ui(..., false) pushes it without one. While
 * the pair's two frames have no mask, generate() is the same as without UI
 * masks (the same kernel and bindings). Else it runs generate_ui: a warped
 * sample on a mask pixel of its frame has its weight taken away (in part,
 * for a mask value between 0 and 1), where at most a quarter of the
 * weight is left the pixel goes over to the nearer frame's own pixel
 * (previous for t < 0.5, else current), and a mask pixel of either frame
 * is that own pixel: the UI stays as drawn, changed once in the middle.
 * A frame without a mask counts as all scene. The guide (beta) subsystem
 * is not changed. generate_ui is used whatever the generate kernel is.
 * The push of a frame whose pair has a mask also runs ui_blocks: which
 * 16x16 blocks of mask texels (32 pixels) have UI in either frame (one
 * thread a block, no shared memory or barrier). Far
 * from them generate_ui reads one texture more than generate; within a
 * block of them it reads the masks too (18 reads against 10).
 * Without ui_mask, ui_input() is NULL, the sizes 0, and push_ui() is
 * push(). record() and record_times() push frames without a mask. */
const DkImage *limitless_fg_ui_input(const LimitlessFg *fg);
uint32_t limitless_fg_ui_width(const LimitlessFg *fg);
uint32_t limitless_fg_ui_height(const LimitlessFg *fg);
bool limitless_fg_push_ui(LimitlessFg *fg, DkCmdBuf cmd, bool ui);

/* Like push_ui, with guide evaluation on the first generate for this pair.
 * A new push supersedes the pair and its deferred guide. The guide debug
 * image reflects the last evaluated guide until generate is called. */
bool limitless_fg_push_deferred(LimitlessFg *fg, DkCmdBuf cmd, bool ui);

#ifdef __cplusplus
}
#endif
