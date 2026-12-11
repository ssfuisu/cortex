// Part of libcortex-hook.so, included by cortex-hook.c (one translation unit, so the
// parts share their static functions and are built with the same command as before).
//
// xz and zstd limited to one thread (threads of forked dpkg-deb children fail on Android).

#ifndef CORTEX_HOST_TEST

// Hook lzma multi-threaded routines to enforce single-threaded execution
// This prevents clone/pthread_create failures in forked dpkg-deb child processes on Android
typedef struct {
    const uint8_t *next_in;
    size_t avail_in;
    uint64_t total_in;
    uint8_t *next_out;
    size_t avail_out;
    uint64_t total_out;
    const void *allocator;
    void *internal;
    void *reserved_ptr1;
    void *reserved_ptr2;
    void *reserved_ptr3;
    void *reserved_ptr4;
    uint64_t reserved_int1;
    uint64_t reserved_int2;
    size_t reserved_int3;
    size_t reserved_int4;
    uint32_t reserved_enum1;
    uint32_t reserved_enum2;
} cortex_lzma_stream;

typedef struct {
    uint32_t flags;
    uint32_t threads;
    uint64_t block_size;
    uint32_t timeout;
    uint32_t preset;
    const void *filters;
    int check;
    uint64_t memlimit_threading;
    uint64_t memlimit_stop;
} cortex_lzma_mt;

int lzma_stream_decoder_mt(cortex_lzma_stream *strm, const cortex_lzma_mt *options) {
    static int (*orig_decoder)(cortex_lzma_stream *, uint64_t, uint32_t) = NULL;
    if (!orig_decoder) {
        orig_decoder = (int (*)(cortex_lzma_stream *, uint64_t, uint32_t))dlsym(RTLD_DEFAULT, "lzma_stream_decoder");
        if (!orig_decoder) {
            orig_decoder = (int (*)(cortex_lzma_stream *, uint64_t, uint32_t))dlsym(RTLD_NEXT, "lzma_stream_decoder");
        }
    }
    uint64_t memlimit = (options && options->memlimit_threading > 0) ? options->memlimit_threading : UINT64_MAX;
    uint32_t flags = options ? options->flags : 0;
    if (orig_decoder) {
        return orig_decoder(strm, memlimit, flags);
    }
    static int (*orig_mt)(cortex_lzma_stream *, const cortex_lzma_mt *) = NULL;
    if (!orig_mt) {
        orig_mt = (int (*)(cortex_lzma_stream *, const cortex_lzma_mt *))dlsym(RTLD_NEXT, "lzma_stream_decoder_mt");
    }
    return orig_mt ? orig_mt(strm, options) : -1;
}

int lzma_stream_encoder_mt(cortex_lzma_stream *strm, const cortex_lzma_mt *options) {
    // Cortex encodes on one thread. The single-thread encoders take the same settings: xz passes its
    // compression level as a filter chain (its preset field is unused), other programs a preset.
    // Honouring only the preset made `xz -T4 -9` (and -T0) compress like `xz -0`.
    if (options && options->filters) {
        static int (*orig_stream)(cortex_lzma_stream *, const void *, int) = NULL;
        if (!orig_stream) {
            orig_stream = (int (*)(cortex_lzma_stream *, const void *, int))dlsym(RTLD_DEFAULT, "lzma_stream_encoder");
            if (!orig_stream) {
                orig_stream = (int (*)(cortex_lzma_stream *, const void *, int))dlsym(RTLD_NEXT, "lzma_stream_encoder");
            }
        }
        if (orig_stream) return orig_stream(strm, options->filters, options->check);
    }
    static int (*orig_easy)(cortex_lzma_stream *, uint32_t, int) = NULL;
    if (!orig_easy) {
        orig_easy = (int (*)(cortex_lzma_stream *, uint32_t, int))dlsym(RTLD_DEFAULT, "lzma_easy_encoder");
        if (!orig_easy) {
            orig_easy = (int (*)(cortex_lzma_stream *, uint32_t, int))dlsym(RTLD_NEXT, "lzma_easy_encoder");
        }
    }
    if (orig_easy) {
        uint32_t preset = options ? options->preset : 6;
        int check = options ? options->check : 4; // LZMA_CHECK_CRC64
        return orig_easy(strm, preset, check);
    }
    static int (*orig_mt)(cortex_lzma_stream *, const cortex_lzma_mt *) = NULL;
    if (!orig_mt) {
        orig_mt = (int (*)(cortex_lzma_stream *, const cortex_lzma_mt *))dlsym(RTLD_NEXT, "lzma_stream_encoder_mt");
    }
    return orig_mt ? orig_mt(strm, options) : -1;
}

uint32_t lzma_cputhreads(void) {
    return 1;
}

// The real ZSTD_CCtx_setParameter: the next definition after the hook's own, or libzstd's when the
// library was loaded on its own (RTLD_LOCAL, as Python's modules are). Never this one: looked up with
// RTLD_DEFAULT the name is the hook's (the preload comes first), and the function called itself until
// the stack ran out (dpkg-deb -b, rsync --compress-choice=zstd, Python's zstandard).
static void *cortex_real_zstd_symbol(const char *name, void *self) {
    void *p = dlsym(RTLD_NEXT, name);
    if (p == self) p = NULL;
    if (!p) {
        void *h = dlopen("libzstd.so.1", RTLD_NOLOAD | RTLD_LAZY);
        if (h) {
            p = dlsym(h, name);
            if (p == self) p = NULL;
            dlclose(h);
        }
    }
    return p;
}

// zstd returns size_t: an error is a value near SIZE_MAX, which an int would have cut to a number the
// caller took for success.
size_t ZSTD_CCtx_setParameter(void *cctx, int param, int value) {
    static size_t (*orig_param)(void *, int, int) = NULL;
    if (!orig_param) {
        orig_param = (size_t (*)(void *, int, int))cortex_real_zstd_symbol("ZSTD_CCtx_setParameter", (void *)ZSTD_CCtx_setParameter);
    }
    if (param == 400 /* ZSTD_c_nbWorkers */ && value > 1) {
        value = 1;
    }
    return orig_param ? orig_param(cctx, param, value) : (size_t)-1 /* ZSTD_error_GENERIC */;
}

#endif /* !CORTEX_HOST_TEST */
