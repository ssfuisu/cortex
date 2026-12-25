// The table of the owners of files ($CORTEX_ROOT/var/lib/cortex/owners, see hook/ids.c), which every
// process of the rootfs maps: its layout, and how it is read and written. The hook, the runner (for
// static and musl programs, cortex-exec.c) and the code added to static Go programs (gosys/gosys.c) all
// use it, so this has no dependencies beyond <stdint.h>, no data of its own and calls nothing.

#ifndef CORTEX_OWNERS_TABLE_H
#define CORTEX_OWNERS_TABLE_H

#include <stdint.h>

#define CORTEX_OW_MAGIC 0x6e774f43u // "COwn"
#define CORTEX_OW_VERSION 1u
#define CORTEX_OW_SLOTS 8192u      // a power of two
#define CORTEX_OW_MAX_USED 6144u   // at most 3/4 full
#define CORTEX_OW_EMPTY 0u
#define CORTEX_OW_USED 1u
#define CORTEX_OW_DELETED 2u
#define CORTEX_OW_REL_PATH "/var/lib/cortex/owners"

typedef struct {
    uint64_t dev, ino;
    uint32_t uid, gid;
    uint32_t state;
    uint32_t pad;
} cortex_ow_slot_t;

typedef struct {
    uint32_t magic, version;
    uint32_t seq;                  // odd while a writer changes the table
    uint32_t used, deleted;
    uint32_t pad[11];
    cortex_ow_slot_t slots[CORTEX_OW_SLOTS];
} cortex_ow_table_t;

#define CORTEX_OW_MAP_SIZE ((sizeof(cortex_ow_table_t) + 0xffff) & ~(unsigned long)0xffff)

// What a reader does while a writer holds the table for longer than a moment
#ifndef CORTEX_OW_YIELD
#define CORTEX_OW_YIELD() do { } while (0)
#endif

static inline uint32_t ow_hash(uint64_t dev, uint64_t ino) {
    uint64_t h = (dev * 0x9e3779b97f4a7c15ULL) ^ (ino * 0xc2b2ae3d27d4eb4fULL);
    h ^= h >> 29;
    return (uint32_t)h & (CORTEX_OW_SLOTS - 1);
}

// The recorded owner of a file: 1 and its ids, or 0
static inline int ow_table_get(const cortex_ow_table_t *t, uint64_t dev, uint64_t ino, uint32_t *uid, uint32_t *gid) {
    if (__atomic_load_n(&t->used, __ATOMIC_RELAXED) == 0) return 0;
    // Writers hold the table for a moment; a sequence that stays odd is one a writer left when it
    // died (the next writer repairs it): after a while the table is read as it is
    for (int attempt = 0; attempt < 4096; attempt++) {
        uint32_t seq = __atomic_load_n(&t->seq, __ATOMIC_ACQUIRE);
        int last = attempt == 4095;
        if ((seq & 1) && !last) {
            if ((attempt & 63) == 63) CORTEX_OW_YIELD();
            continue;
        }
        int found = 0;
        uint32_t u = 0, g = 0;
        uint32_t i = ow_hash(dev, ino);
        for (uint32_t n = 0; n < CORTEX_OW_SLOTS; n++, i = (i + 1) & (CORTEX_OW_SLOTS - 1)) {
            const cortex_ow_slot_t *s = &t->slots[i];
            uint32_t state = __atomic_load_n(&s->state, __ATOMIC_RELAXED);
            if (state == CORTEX_OW_EMPTY) break;
            if (state == CORTEX_OW_USED && s->dev == dev && s->ino == ino) {
                u = s->uid;
                g = s->gid;
                found = 1;
                break;
            }
        }
        __atomic_thread_fence(__ATOMIC_ACQUIRE);
        if (!last && __atomic_load_n(&t->seq, __ATOMIC_RELAXED) != seq) continue;
        if (found) {
            *uid = u;
            *gid = g;
        }
        return found;
    }
    return 0;
}

// Before and after a change, with the lock of the table's file held
static inline void ow_table_begin(cortex_ow_table_t *t) {
    // A writer that died while it wrote left the sequence odd: make it even again
    if (t->seq & 1) __atomic_store_n(&t->seq, t->seq + 1, __ATOMIC_RELEASE);
    __atomic_store_n(&t->seq, t->seq + 1, __ATOMIC_RELEASE);
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
}

static inline void ow_table_end(cortex_ow_table_t *t) {
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    __atomic_store_n(&t->seq, t->seq + 1, __ATOMIC_RELEASE);
}

// Records the owner of a file (set), or takes its record away; between ow_table_begin and _end
static inline void ow_table_put(cortex_ow_table_t *t, uint64_t dev, uint64_t ino, uint32_t uid, uint32_t gid, int set) {
    uint32_t i = ow_hash(dev, ino);
    cortex_ow_slot_t *free_slot = 0;
    cortex_ow_slot_t *hit = 0;
    for (uint32_t n = 0; n < CORTEX_OW_SLOTS; n++, i = (i + 1) & (CORTEX_OW_SLOTS - 1)) {
        cortex_ow_slot_t *s = &t->slots[i];
        if (s->state == CORTEX_OW_EMPTY) {
            if (!free_slot) free_slot = s;
            break;
        }
        if (s->state == CORTEX_OW_DELETED) {
            if (!free_slot) free_slot = s;
            continue;
        }
        if (s->dev == dev && s->ino == ino) {
            hit = s;
            break;
        }
    }
    if (hit) {
        if (set) {
            hit->uid = uid;
            hit->gid = gid;
        } else {
            __atomic_store_n(&hit->state, CORTEX_OW_DELETED, __ATOMIC_RELAXED);
            t->used--;
            t->deleted++;
        }
    } else if (set && free_slot && t->used < CORTEX_OW_MAX_USED) {
        if (free_slot->state == CORTEX_OW_DELETED) t->deleted--;
        free_slot->dev = dev;
        free_slot->ino = ino;
        free_slot->uid = uid;
        free_slot->gid = gid;
        __atomic_store_n(&free_slot->state, CORTEX_OW_USED, __ATOMIC_RELAXED);
        t->used++;
    }
}

#endif
