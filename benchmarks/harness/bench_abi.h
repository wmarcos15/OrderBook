#ifndef BENCH_ABI_H
#define BENCH_ABI_H

/* The contract between the driver and every tag library. Compiles as C and as C++. */

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
#define BENCH_STATIC_ASSERT(cond, text) static_assert(cond, text)
extern "C" {
#else
#define BENCH_STATIC_ASSERT(cond, text) _Static_assert(cond, text)
#endif

#define BENCH_ABI_VERSION 1

enum { BENCH_MODE_CHECK, BENCH_MODE_SPEED, BENCH_MODE_LATENCY, BENCH_MODE_MEMORY, BENCH_MODE_LABELS };
enum { BENCH_KIND_ADD, BENCH_KIND_CANCEL, BENCH_KIND_MODIFY_KEEP, BENCH_KIND_MODIFY_MOVE, BENCH_KIND_IOC, BENCH_KINDS };
enum { BENCH_OK = 0, BENCH_CHECK_FAILED = 4, BENCH_MEMORY_CAP = 5, BENCH_ENGINE_THREW = 6, BENCH_SKIPPED = 10 };
enum { BENCH_CAP_OWNERS = 1, BENCH_CAP_DEPTH = 2, BENCH_CAP_WINDOW = 4, BENCH_CAP_LABELS = 8 };

/* Record ops and flags (replay format 1.3) */
enum { BENCH_OP_ADD = 1, BENCH_OP_IOC = 2, BENCH_OP_CANCEL = 3, BENCH_OP_MODIFY = 4 };
enum { BENCH_FLAG_SELL = 1, BENCH_FLAG_NEW_ID = 2, BENCH_FLAG_FROM_EXEC = 4, BENCH_FLAG_MODIFY_MOVE = 8 };

typedef struct {
    uint8_t op;
    uint8_t flags;
    uint16_t book;
    int32_t price;
    uint32_t qty;
    uint32_t aux;
    uint64_t id;
} bench_record;

typedef struct {
    uint64_t record;
    uint16_t book;
    uint16_t pad;
    int32_t best_bid;
    int32_t best_ask;
    uint32_t bid_qty;
    uint32_t ask_qty;
    uint32_t resting;
} bench_checkpoint;

typedef struct {
    char symbol[16];
    int32_t source_tick;
    int32_t min_price;
    int32_t max_price;
    uint32_t pad;
    uint64_t snapshot_records;
    uint64_t timed_records;
} bench_book_entry;

BENCH_STATIC_ASSERT(sizeof(bench_record) == 24, "bench_record must be 24 bytes");
BENCH_STATIC_ASSERT(offsetof(bench_record, op) == 0, "op offset");
BENCH_STATIC_ASSERT(offsetof(bench_record, flags) == 1, "flags offset");
BENCH_STATIC_ASSERT(offsetof(bench_record, book) == 2, "book offset");
BENCH_STATIC_ASSERT(offsetof(bench_record, price) == 4, "price offset");
BENCH_STATIC_ASSERT(offsetof(bench_record, qty) == 8, "qty offset");
BENCH_STATIC_ASSERT(offsetof(bench_record, aux) == 12, "aux offset");
BENCH_STATIC_ASSERT(offsetof(bench_record, id) == 16, "id offset");

BENCH_STATIC_ASSERT(sizeof(bench_checkpoint) == 32, "bench_checkpoint must be 32 bytes");
BENCH_STATIC_ASSERT(offsetof(bench_checkpoint, record) == 0, "record offset");
BENCH_STATIC_ASSERT(offsetof(bench_checkpoint, book) == 8, "book offset");
BENCH_STATIC_ASSERT(offsetof(bench_checkpoint, pad) == 10, "pad offset");
BENCH_STATIC_ASSERT(offsetof(bench_checkpoint, best_bid) == 12, "best_bid offset");
BENCH_STATIC_ASSERT(offsetof(bench_checkpoint, best_ask) == 16, "best_ask offset");
BENCH_STATIC_ASSERT(offsetof(bench_checkpoint, bid_qty) == 20, "bid_qty offset");
BENCH_STATIC_ASSERT(offsetof(bench_checkpoint, ask_qty) == 24, "ask_qty offset");
BENCH_STATIC_ASSERT(offsetof(bench_checkpoint, resting) == 28, "resting offset");

BENCH_STATIC_ASSERT(sizeof(bench_book_entry) == 48, "bench_book_entry must be 48 bytes");
BENCH_STATIC_ASSERT(offsetof(bench_book_entry, symbol) == 0, "symbol offset");
BENCH_STATIC_ASSERT(offsetof(bench_book_entry, source_tick) == 16, "source_tick offset");
BENCH_STATIC_ASSERT(offsetof(bench_book_entry, min_price) == 20, "min_price offset");
BENCH_STATIC_ASSERT(offsetof(bench_book_entry, max_price) == 24, "max_price offset");
BENCH_STATIC_ASSERT(offsetof(bench_book_entry, pad) == 28, "pad offset");
BENCH_STATIC_ASSERT(offsetof(bench_book_entry, snapshot_records) == 32, "snapshot_records offset");
BENCH_STATIC_ASSERT(offsetof(bench_book_entry, timed_records) == 40, "timed_records offset");

typedef struct { int32_t tick, min_price, max_price; uint32_t window; } bench_book_config;

typedef struct {
    const char* variant;
    uint32_t phase;  /* 0 replay, 1 do, 2 undo, 3 calibration */
    uint64_t index, first_op, ops, ticks, cycles, pcycles, instructions, cpu_ns, new_calls, new_bytes;
    uint32_t cpu0, cpu1;
} bench_sample;

typedef struct bench_host {
    void* ctx;
    size_t (*next_snapshot)(void* ctx, const bench_record** out);   /* untimed section; 0 = end */
    size_t (*next_chunk)(void* ctx, const bench_record** out);      /* timed section; valid until next call */
    int    (*rewind)(void* ctx);                                     /* nonzero: not possible (pipe) */
    const bench_checkpoint* checkpoints; size_t checkpoint_count;
    const bench_book_config* books; uint32_t book_count;
    const uint64_t *new_calls, *new_bytes, *live_bytes;              /* driver's operator new */
    int  (*memory_ok)(void* ctx);           /* 0 = over the cap: stop with BENCH_MEMORY_CAP */
    uint64_t (*footprint)(void* ctx);
    void (*sample)(void* ctx, const bench_sample*);
    void (*blocks)(void* ctx, const uint32_t* ticks, size_t n);     /* tick deltas, one per 1,000 ops */
    void (*memory_row)(void* ctx, uint64_t op, uint64_t ticks, uint64_t footprint, uint64_t resting);
    void (*latency)(void* ctx, const uint32_t* r0, const uint32_t* r1, const uint8_t* kinds,
                    const uint8_t* allocs, size_t n, uint64_t overhead, int unit_cycles);
    void (*labels)(void* ctx, const uint8_t* bits, size_t n);       /* per chunk */
    void (*message)(void* ctx, const char* text);
} bench_host;

typedef struct {
    uint32_t abi, mode;
    const char* scenario;
    const char* variant;
    uint64_t ops_per_sample, samples, warmup_ops, latency_max_ops, seed;
    uint32_t latency_stride, latency_repeats, window;
    const bench_host* host;
} bench_job;

typedef struct { uint64_t ops, checksum, expected, mismatches, first_mismatch; char message[256]; } bench_result;

typedef struct {
    uint32_t abi;
    const char *name, *commit, *api, *flags;
    uint32_t caps;
    uint64_t max_band_prices;
    uint32_t max_window;
} bench_info;

/* exported with default visibility, everything else hidden */
const bench_info* bench_lib_info(void);
int bench_run_replay(const bench_job*, bench_result*);
int bench_run_scenario(const bench_job*, bench_result*);

#ifdef __cplusplus
}
#endif

#endif
