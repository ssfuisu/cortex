// Part of libcortex-hook.so, included by cortex-hook.c (one translation unit, so the
// parts share their static functions and are built with the same command as before).
//
// Name resolution: DNS packets, the network's DNS servers, the fallback resolver, getaddrinfo()
// and the resolver state, and DNS queries to loopback redirected to a real server.

// ---- DNS packets and servers -------------------------------------------------------------
// Pure functions (no syscalls apart from if_nametoindex), so tests/native can check them directly.

#define CORTEX_DNS_TYPE_A 1
#define CORTEX_DNS_TYPE_AAAA 28
#define CORTEX_DNS_MAX_SERVERS 8

typedef struct {
    struct sockaddr_storage addr;
    socklen_t len;
} cortex_dns_server_t;

// Fills `server` with the DNS server `text` (an IPv4 or IPv6 address, IPv6 optionally with a
// "%interface" scope) on port 53. Returns 0 for loopback and unspecified addresses (nothing answers
// there on Android), for a link-local IPv6 address without a scope, and for anything invalid.
static int dns_server_from_string(const char *text, cortex_dns_server_t *server) {
    memset(server, 0, sizeof(*server));
    if (!text) return 0;
    struct in_addr a4;
    if (inet_pton(AF_INET, text, &a4) == 1) {
        if ((ntohl(a4.s_addr) >> 24) == 127 || a4.s_addr == 0) return 0;
        struct sockaddr_in *sin = (struct sockaddr_in *)&server->addr;
        sin->sin_family = AF_INET;
        sin->sin_port = htons(53);
        sin->sin_addr = a4;
        server->len = sizeof(*sin);
        return 1;
    }
    char host[INET6_ADDRSTRLEN + IF_NAMESIZE + 2];
    if (strlen(text) >= sizeof(host)) return 0;
    strcpy(host, text);
    unsigned int scope = 0;
    char *pct = strchr(host, '%');
    if (pct) {
        *pct++ = '\0';
        if (*pct >= '0' && *pct <= '9') {
            scope = (unsigned int)strtoul(pct, NULL, 10);
        } else {
            scope = if_nametoindex(pct);
        }
    }
    struct in6_addr a6;
    if (inet_pton(AF_INET6, host, &a6) != 1) return 0;
    if (IN6_IS_ADDR_LOOPBACK(&a6) || IN6_IS_ADDR_UNSPECIFIED(&a6)) return 0;
    if (IN6_IS_ADDR_V4MAPPED(&a6) && (a6.s6_addr[12] == 127 || (a6.s6_addr[12] | a6.s6_addr[13] | a6.s6_addr[14] | a6.s6_addr[15]) == 0)) return 0;
    if (IN6_IS_ADDR_LINKLOCAL(&a6) && scope == 0) return 0;
    struct sockaddr_in6 *sin6 = (struct sockaddr_in6 *)&server->addr;
    sin6->sin6_family = AF_INET6;
    sin6->sin6_port = htons(53);
    sin6->sin6_addr = a6;
    sin6->sin6_scope_id = scope;
    server->len = sizeof(*sin6);
    return 1;
}

// The "nameserver" lines of a resolv.conf, in order: up to `max` usable servers, IPv4 and IPv6.
static int parse_nameservers(const char *text, cortex_dns_server_t *out, int max) {
    int count = 0;
    const char *line = text;
    while (line && *line && count < max) {
        const char *next = strchr(line, '\n');
        size_t len = next ? (size_t)(next - line) : strlen(line);
        char buf[256];
        if (len >= sizeof(buf)) len = sizeof(buf) - 1;
        memcpy(buf, line, len);
        buf[len] = '\0';
        char *p = buf;
        while (*p == ' ' || *p == '\t') p++;
        if (strncmp(p, "nameserver", 10) == 0 && (p[10] == ' ' || p[10] == '\t')) {
            p += 10;
            while (*p == ' ' || *p == '\t') p++;
            char *end = p;
            while (*end && *end != ' ' && *end != '\t' && *end != '\r' && *end != '#' && *end != ';') end++;
            *end = '\0';
            if (dns_server_from_string(p, &out[count])) count++;
        }
        line = next ? next + 1 : NULL;
    }
    return count;
}

static int dns_server_equal(const cortex_dns_server_t *a, const cortex_dns_server_t *b) {
    return a->len == b->len && memcmp(&a->addr, &b->addr, a->len) == 0;
}

// Builds a recursive query for one name and record type; returns its length, or -1 when the name
// is not a valid DNS name (an empty label, a label over 63 bytes, over 253 bytes in all).
static int dns_build_query(const char *name, int qtype, uint16_t txid, unsigned char *packet, size_t size) {
    if (!name || !packet || size < 12) return -1;
    size_t name_len = strlen(name);
    if (name_len > 0 && name[name_len - 1] == '.') name_len--; // "example.com." is absolute
    if (name_len == 0 || name_len > 253) return -1;
    memset(packet, 0, 12);
    packet[0] = (unsigned char)(txid >> 8);
    packet[1] = (unsigned char)(txid & 0xff);
    packet[2] = 0x01; // recursion desired
    packet[5] = 0x01; // one question
    size_t pos = 12;
    size_t start = 0;
    for (;;) {
        size_t end = start;
        while (end < name_len && name[end] != '.') end++;
        size_t len = end - start;
        if (len == 0 || len > 63 || pos + 1 + len + 1 + 4 > size) return -1;
        packet[pos++] = (unsigned char)len;
        memcpy(packet + pos, name + start, len);
        pos += len;
        if (end == name_len) break;
        start = end + 1;
    }
    packet[pos++] = 0;
    packet[pos++] = (unsigned char)(qtype >> 8);
    packet[pos++] = (unsigned char)(qtype & 0xff);
    packet[pos++] = 0x00;
    packet[pos++] = 0x01; // class IN
    return (int)pos;
}

// Offset after the (possibly compressed) name at `off`, or -1 when it is malformed.
static int dns_skip_name(const unsigned char *msg, int n, int off) {
    for (int labels = 0; labels < 128; labels++) {
        if (off >= n) return -1;
        unsigned char len = msg[off];
        if (len == 0) return off + 1;
        if ((len & 0xc0) == 0xc0) return off + 2 <= n ? off + 2 : -1;
        if (len & 0xc0) return -1;
        off += 1 + len;
    }
    return -1;
}

// Copies the first address of type `qtype` (4 bytes for A, 16 for AAAA) from the reply `msg` to the
// query `txid` and returns 0. Returns 1 when the reply says there is no such address (the name does
// not exist, or has no record of that type): asking other servers would only send the name to more
// of them. Returns -1 for anything that is worth asking another server about: a failure (SERVFAIL,
// REFUSED), a truncated, malformed or foreign reply.
static int dns_parse_answer(const unsigned char *msg, int n, uint16_t txid, int qtype, unsigned char *out) {
    if (!msg || n < 12) return -1;
    if (((msg[0] << 8) | msg[1]) != txid) return -1;
    if (!(msg[2] & 0x80)) return -1; // not a reply
    int rcode = msg[3] & 0x0f;
    if (rcode == 3) return 1;        // NXDOMAIN
    if (rcode != 0) return -1;
    int qdcount = (msg[4] << 8) | msg[5];
    int ancount = (msg[6] << 8) | msg[7];
    int off = 12;
    for (int q = 0; q < qdcount; q++) {
        off = dns_skip_name(msg, n, off);
        if (off < 0 || off + 4 > n) return -1;
        off += 4;
    }
    int want = qtype == CORTEX_DNS_TYPE_AAAA ? 16 : 4;
    for (int a = 0; a < ancount; a++) {
        off = dns_skip_name(msg, n, off);
        if (off < 0 || off + 10 > n) return -1;
        int rtype = (msg[off] << 8) | msg[off + 1];
        int rclass = (msg[off + 2] << 8) | msg[off + 3];
        int rdlen = (msg[off + 8] << 8) | msg[off + 9];
        off += 10;
        if (off + rdlen > n) return -1;
        if (rtype == qtype && rclass == 1 && rdlen == want) {
            memcpy(out, msg + off, (size_t)want);
            return 0;
        }
        off += rdlen;
    }
    return (msg[2] & 0x02) ? -1 : 1; // no such record, unless the reply was truncated
}

// ---- Sockets bound to a port the program chose ----------------------------------------------
// Which descriptors are TCP/UDP sockets that bind() gave a port the program asked for (not 0,
// where the kernel picks one). listen() reports only those to the app, which connects to a
// reported port to see whether it serves web pages (sockets.c). Descriptors past the bitmap
// are taken as not chosen: they are not reported.
#define CORTEX_CHOSEN_PORT_FDS 65536
static unsigned char g_chosen_port_fds[CORTEX_CHOSEN_PORT_FDS / 8];

static void set_chosen_port_fd(int fd, int chosen) {
    if (fd < 0 || fd >= CORTEX_CHOSEN_PORT_FDS) return;
    unsigned char bit = (unsigned char)(1u << (fd & 7));
    // Written only when it changes: a page of the bitmap is copied for a forked child only then
    if (chosen) {
        if (!(__atomic_load_n(&g_chosen_port_fds[fd >> 3], __ATOMIC_RELAXED) & bit))
            __atomic_fetch_or(&g_chosen_port_fds[fd >> 3], bit, __ATOMIC_RELAXED);
    } else if (__atomic_load_n(&g_chosen_port_fds[fd >> 3], __ATOMIC_RELAXED) & bit) {
        __atomic_fetch_and(&g_chosen_port_fds[fd >> 3], (unsigned char)~bit, __ATOMIC_RELAXED);
    }
}

static int is_chosen_port_fd(int fd) {
    if (fd < 0 || fd >= CORTEX_CHOSEN_PORT_FDS) return 0;
    return (__atomic_load_n(&g_chosen_port_fds[fd >> 3], __ATOMIC_RELAXED) >> (fd & 7)) & 1;
}

#ifndef CORTEX_HOST_TEST

// DNS resolution hooking and localhost DNS redirect. A socket's entry is found by probing from
// fd % DNS_REDIRECT_MAX on, so two resolver sockets whose numbers differ by 64 keep their own
// entries (the second overwrote the first, and the first one's replies lost their loopback source).
#define DNS_REDIRECT_MAX 64
static struct {
    int fd;
    struct sockaddr_storage orig;   // the loopback address the program asked for
    socklen_t orig_len;
    struct sockaddr_storage target; // the server it went to instead: only its replies are restored
    socklen_t target_len;
    uint32_t active;
} g_dns_redirects[DNS_REDIRECT_MAX];
static pthread_mutex_t g_dns_redirect_mutex = PTHREAD_MUTEX_INITIALIZER;

// The slot of fd, or -1; with want_free, the first free slot when fd has none. Under the mutex.
static int dns_redirect_slot(int fd, int want_free) {
    int start = fd % DNS_REDIRECT_MAX, free_slot = -1;
    for (int i = 0; i < DNS_REDIRECT_MAX; i++) {
        int idx = (start + i) % DNS_REDIRECT_MAX;
        if (g_dns_redirects[idx].active) {
            if (g_dns_redirects[idx].fd == fd) return idx;
        } else if (free_slot < 0) {
            free_slot = idx;
        }
    }
    if (!want_free) return -1;
    return free_slot >= 0 ? free_slot : start; // all in use: the home slot is reused, as before
}

// Set by the first redirect: close() asks this first, and most programs never have one (it took the lock and went
// through the whole table for every descriptor)
static int g_dns_redirects_used = 0;

static void record_dns_redirect(int fd, const struct sockaddr *orig, socklen_t orig_len,
                                const struct sockaddr *target, socklen_t target_len) {
    if (fd < 0 || !orig) return;
    if (orig_len > sizeof(struct sockaddr_storage)) orig_len = sizeof(struct sockaddr_storage);
    if (!target) target_len = 0;
    if (target_len > sizeof(struct sockaddr_storage)) target_len = sizeof(struct sockaddr_storage);
    pthread_mutex_lock(&g_dns_redirect_mutex);
    int idx = dns_redirect_slot(fd, 1);
    g_dns_redirects[idx].fd = fd;
    memset(&g_dns_redirects[idx].orig, 0, sizeof(g_dns_redirects[idx].orig));
    memcpy(&g_dns_redirects[idx].orig, orig, orig_len);
    g_dns_redirects[idx].orig_len = orig_len;
    memset(&g_dns_redirects[idx].target, 0, sizeof(g_dns_redirects[idx].target));
    if (target_len) memcpy(&g_dns_redirects[idx].target, target, target_len);
    g_dns_redirects[idx].target_len = target_len;
    g_dns_redirects[idx].active = 1;
    __atomic_store_n(&g_dns_redirects_used, 1, __ATOMIC_RELAXED);
    pthread_mutex_unlock(&g_dns_redirect_mutex);
}

static void clear_dns_redirect(int fd) {
    if (fd < 0 || !__atomic_load_n(&g_dns_redirects_used, __ATOMIC_RELAXED)) return;
    pthread_mutex_lock(&g_dns_redirect_mutex);
    int idx = dns_redirect_slot(fd, 0);
    if (idx >= 0) {
        g_dns_redirects[idx].active = 0;
        g_dns_redirects[idx].fd = -1;
        g_dns_redirects[idx].orig_len = 0;
        g_dns_redirects[idx].target_len = 0;
    }
    pthread_mutex_unlock(&g_dns_redirect_mutex);
}

// memfd_locks.c: a memfd whose locks are on a file of the hook's gives them up when it is closed
static int g_memfd_locks_used;
static void memfd_lock_closing(int fd);

int close(int fd) {
    static int (*orig_close)(int) = NULL;
    if (!orig_close) orig_close = (int (*)(int))dlsym(RTLD_NEXT, "close");
    // The ARM translator's memory file (privileged.c): left open, as if it were closed
    if (g_kept_fd_count > 0 && is_kept_fd(fd)) return 0;
    if (__atomic_load_n(&g_memfd_locks_used, __ATOMIC_RELAXED)) memfd_lock_closing(fd);
    clear_dns_redirect(fd);
    set_chosen_port_fd(fd, 0);
    home_fd_set(fd, 0);
    synth_fd_forget(fd);
    return orig_close ? orig_close(fd) : -1;
}

// What the hook keeps of a descriptor goes with it to its copy: the port it chose, whether it is in
// the home, its synthetic contents.
int dup(int oldfd) {
    static int (*orig_dup)(int) = NULL;
    if (!orig_dup) orig_dup = (int (*)(int))dlsym(RTLD_NEXT, "dup");
    int ret = orig_dup ? orig_dup(oldfd) : -1;
    if (ret >= 0) {
        synth_fd_copy(oldfd, ret);
        home_fd_set(ret, home_fd_is(oldfd));
        set_chosen_port_fd(ret, is_chosen_port_fd(oldfd));
    }
    return ret;
}

// dup2() and dup3() close newfd first when they succeed: what was kept of it goes, and only then
// (a failure, EBADF for oldfd, leaves newfd as it was). A memfd closed that way gives up its locks.
static void dup_closing(int oldfd, int newfd) {
    if (oldfd == newfd || newfd < 0) return;
    if (fcntl(oldfd, F_GETFD) < 0) return; // it will fail: newfd stays open
    if (__atomic_load_n(&g_memfd_locks_used, __ATOMIC_RELAXED)) memfd_lock_closing(newfd);
}

static void dup_copied(int oldfd, int newfd, int chosen, int home) {
    clear_dns_redirect(newfd);
    set_chosen_port_fd(newfd, chosen);
    synth_fd_copy(oldfd, newfd);
    home_fd_set(newfd, home);
}

int dup2(int oldfd, int newfd) {
    static int (*orig_dup2)(int, int) = NULL;
    if (!orig_dup2) orig_dup2 = (int (*)(int, int))dlsym(RTLD_NEXT, "dup2");
    int chosen = is_chosen_port_fd(oldfd);
    int home = home_fd_is(oldfd);
    dup_closing(oldfd, newfd);
    int ret = orig_dup2 ? orig_dup2(oldfd, newfd) : -1;
    if (ret >= 0 && oldfd != newfd) dup_copied(oldfd, newfd, chosen, home);
    return ret;
}

int dup3(int oldfd, int newfd, int flags) {
    static int (*orig_dup3)(int, int, int) = NULL;
    if (!orig_dup3) orig_dup3 = (int (*)(int, int, int))dlsym(RTLD_NEXT, "dup3");
    int chosen = is_chosen_port_fd(oldfd);
    int home = home_fd_is(oldfd);
    if (oldfd != newfd) dup_closing(oldfd, newfd);
    int ret = orig_dup3 ? orig_dup3(oldfd, newfd, flags) : -1;
    if (ret >= 0) dup_copied(oldfd, newfd, chosen, home);
    return ret;
}

static int get_dns_redirect(int fd, struct sockaddr_storage *orig, socklen_t *orig_len,
                            struct sockaddr_storage *target, socklen_t *target_len) {
    if (fd < 0) return 0;
    int found = 0;
    pthread_mutex_lock(&g_dns_redirect_mutex);
    int idx = dns_redirect_slot(fd, 0);
    if (idx >= 0) {
        if (orig) *orig = g_dns_redirects[idx].orig;
        if (orig_len) *orig_len = g_dns_redirects[idx].orig_len;
        if (target) *target = g_dns_redirects[idx].target;
        if (target_len) *target_len = g_dns_redirects[idx].target_len;
        found = 1;
    }
    pthread_mutex_unlock(&g_dns_redirect_mutex);
    return found;
}

// A DNS query to 127.0.0.0/8 or ::1 (or ::ffff:127.x), where nothing listens on Android.
static inline int is_loopback_dns(const struct sockaddr *addr, socklen_t addrlen) {
    if (!addr || addrlen < sizeof(sa_family_t)) return 0;
    if (addr->sa_family == AF_INET && addrlen >= sizeof(struct sockaddr_in)) {
        const struct sockaddr_in *sin = (const struct sockaddr_in *)addr;
        return (sin->sin_port == htons(53) && ((ntohl(sin->sin_addr.s_addr) >> 24) == 127));
    }
    if (addr->sa_family == AF_INET6 && addrlen >= sizeof(struct sockaddr_in6)) {
        const struct sockaddr_in6 *sin6 = (const struct sockaddr_in6 *)addr;
        if (sin6->sin6_port != htons(53)) return 0;
        return IN6_IS_ADDR_LOOPBACK(&sin6->sin6_addr) ||
               (IN6_IS_ADDR_V4MAPPED(&sin6->sin6_addr) && sin6->sin6_addr.s6_addr[12] == 127);
    }
    return 0;
}

static in_addr_t get_primary_dns(void) {
    static in_addr_t cached_dns = 0;
    static time_t last_check = 0;
    static pthread_mutex_t dns_mutex = PTHREAD_MUTEX_INITIALIZER;

    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    time_t now = ts.tv_sec;

    // Fast path: cached value valid within 5s TTL
    if (cached_dns != 0 && (now - last_check < 5)) {
        return cached_dns;
    }

    pthread_mutex_lock(&dns_mutex);
    if (cached_dns != 0 && (now - last_check < 5)) {
        in_addr_t val = cached_dns;
        pthread_mutex_unlock(&dns_mutex);
        return val;
    }
    last_check = now;

    in_addr_t new_dns = 0;
    init_cortex_hook();

    // 1. Check Android system property net.dns1 via Bionic libc
    static int (*orig_sys_prop_get)(const char *, char *) = NULL;
    static int prop_lookup_done = 0;
    if (!prop_lookup_done) {
        orig_sys_prop_get = (int (*)(const char *, char *))dlsym(RTLD_DEFAULT, "__system_property_get");
        prop_lookup_done = 1;
    }
    if (orig_sys_prop_get) {
        char prop_val[256];
        if (orig_sys_prop_get("net.dns1", prop_val) > 0 && prop_val[0] != '\0') {
            struct in_addr a;
            if (inet_aton(prop_val, &a)) {
                if ((ntohl(a.s_addr) >> 24) != 127 && a.s_addr != 0) {
                    new_dns = a.s_addr;
                }
            }
        }
    }

    // 2. Parse /etc/resolv.conf in Cortex rootfs
    char resolv_path[PATH_MAX];
    if (g_cortex_root[0] != '\0') {
        snprintf(resolv_path, sizeof(resolv_path), "%s/etc/resolv.conf", g_cortex_root);
    } else {
        snprintf(resolv_path, sizeof(resolv_path), "/etc/resolv.conf");
    }

    struct stat st;
    if (stat(resolv_path, &st) == 0) {
        if (new_dns == 0) {
            FILE *f = fopen(resolv_path, "r");
            if (f) {
                char line[256];
                while (fgets(line, sizeof(line), f)) {
                    char *p = line;
                    while (*p == ' ' || *p == '\t') p++;
                    if (strncmp(p, "nameserver", 10) == 0) {
                        p += 10;
                        while (*p == ' ' || *p == '\t') p++;
                        char *end = p;
                        while (*end && *end != ' ' && *end != '\t' && *end != '\r' && *end != '\n') end++;
                        *end = '\0';
                        struct in_addr a;
                        if (inet_aton(p, &a)) {
                            // Only accept valid, non-loopback DNS servers
                            if ((ntohl(a.s_addr) >> 24) != 127 && a.s_addr != 0) {
                                new_dns = a.s_addr;
                                break;
                            }
                        }
                    }
                }
                fclose(f);
            }
        }
    }

    if (new_dns == 0) {
        new_dns = inet_addr("8.8.8.8");
    }

    cached_dns = new_dns;
    pthread_mutex_unlock(&dns_mutex);
    return cached_dns;
}


// The DNS servers in the rootfs resolv.conf (which the app writes from Android's network settings),
// read again at most every 5 seconds.
static int get_dns_servers(cortex_dns_server_t *out, int max) {
    static cortex_dns_server_t cached[CORTEX_DNS_MAX_SERVERS];
    static int cached_count = 0;
    static time_t last_check = 0;
    static int checked = 0;
    static pthread_mutex_t servers_mutex = PTHREAD_MUTEX_INITIALIZER;

    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    pthread_mutex_lock(&servers_mutex);
    if (!checked || ts.tv_sec - last_check >= 5) {
        checked = 1;
        last_check = ts.tv_sec;
        init_cortex_hook();
        char path[PATH_MAX];
        snprintf(path, sizeof(path), "%s/etc/resolv.conf", g_cortex_root[0] ? g_cortex_root : "");
        char text[4096];
        ssize_t n = -1;
        int fd = open(path, O_RDONLY | O_CLOEXEC);
        if (fd >= 0) {
            n = read(fd, text, sizeof(text) - 1);
            close(fd);
        }
        text[n > 0 ? n : 0] = '\0';
        cached_count = parse_nameservers(text, cached, CORTEX_DNS_MAX_SERVERS);
    }
    int count = cached_count < max ? cached_count : max;
    memcpy(out, cached, (size_t)count * sizeof(cached[0]));
    pthread_mutex_unlock(&servers_mutex);
    return count;
}

// Where a DNS query to a loopback address goes instead: the network's DNS server, in the family of
// the socket (an IPv6 socket gets the first IPv6 server, else the IPv4 one as ::ffff:a.b.c.d).
// Returns the length of the address written to `out`.
static socklen_t dns_redirect_target(const struct sockaddr *orig, struct sockaddr_storage *out) {
    memset(out, 0, sizeof(*out));
    if (orig->sa_family == AF_INET) {
        memcpy(out, orig, sizeof(struct sockaddr_in));
        ((struct sockaddr_in *)out)->sin_addr.s_addr = get_primary_dns();
        return sizeof(struct sockaddr_in);
    }
    struct sockaddr_in6 *dst = (struct sockaddr_in6 *)out;
    memcpy(dst, orig, sizeof(*dst));
    cortex_dns_server_t servers[CORTEX_DNS_MAX_SERVERS];
    int n = get_dns_servers(servers, CORTEX_DNS_MAX_SERVERS);
    for (int i = 0; i < n; i++) {
        if (servers[i].addr.ss_family == AF_INET6) {
            const struct sockaddr_in6 *s6 = (const struct sockaddr_in6 *)&servers[i].addr;
            dst->sin6_addr = s6->sin6_addr;
            dst->sin6_scope_id = s6->sin6_scope_id;
            return sizeof(*dst);
        }
    }
    in_addr_t v4 = get_primary_dns();
    memset(&dst->sin6_addr, 0, sizeof(dst->sin6_addr));
    dst->sin6_addr.s6_addr[10] = 0xff;
    dst->sin6_addr.s6_addr[11] = 0xff;
    memcpy(&dst->sin6_addr.s6_addr[12], &v4, 4);
    dst->sin6_scope_id = 0;
    return sizeof(*dst);
}

// Whether a reply's source is the server a redirected query went to (address and port; an IPv4
// server answering an IPv6 socket shows up as ::ffff:a.b.c.d, as the target was written)
static int dns_reply_is_from(const struct sockaddr *addr, const struct sockaddr_storage *target, socklen_t target_len) {
    if (!target_len || target->ss_family != addr->sa_family) return 0;
    if (addr->sa_family == AF_INET) {
        const struct sockaddr_in *a = (const struct sockaddr_in *)addr, *t = (const struct sockaddr_in *)target;
        return a->sin_port == t->sin_port && a->sin_addr.s_addr == t->sin_addr.s_addr;
    }
    const struct sockaddr_in6 *a = (const struct sockaddr_in6 *)addr, *t = (const struct sockaddr_in6 *)target;
    return a->sin6_port == t->sin6_port && memcmp(&a->sin6_addr, &t->sin6_addr, sizeof(a->sin6_addr)) == 0;
}

// Puts the loopback address that a DNS socket was redirected from back into the source address of a
// reply (`cap` is the size of the caller's buffer), so resolvers that check the sender accept it.
static void restore_dns_source(int fd, struct sockaddr *addr, socklen_t cap, socklen_t *len) {
    if (!addr || cap < sizeof(sa_family_t)) return;
    in_port_t port;
    if (addr->sa_family == AF_INET && cap >= sizeof(struct sockaddr_in)) {
        port = ((const struct sockaddr_in *)addr)->sin_port;
    } else if (addr->sa_family == AF_INET6 && cap >= sizeof(struct sockaddr_in6)) {
        port = ((const struct sockaddr_in6 *)addr)->sin6_port;
    } else {
        return;
    }
    if (port != htons(53)) return;
    struct sockaddr_storage orig, target;
    socklen_t orig_len = 0, target_len = 0;
    if (!get_dns_redirect(fd, &orig, &orig_len, &target, &target_len) || orig.ss_family != addr->sa_family) return;
    // Only a reply from the server the query went to stands in for the loopback one: a packet from
    // anywhere else keeps its own source, so the resolver can still refuse it (it took any port 53)
    if (!dns_reply_is_from(addr, &target, target_len)) return;
    memcpy(addr, &orig, orig_len < cap ? orig_len : cap);
    if (len) *len = orig_len;
}

#define CORTEX_ADDRINFO_MAGIC 0x434f5254

// The protocol of a socket type, as glibc fills it in: UDP for datagrams (socat UDP, HTTP/3 got TCP)
static int default_protocol(int socktype) {
    switch (socktype) {
    case SOCK_DGRAM: return IPPROTO_UDP;
    case SOCK_STREAM: return IPPROTO_TCP;
    default: return 0;
    }
}

// One addrinfo for an IPv4 (4 bytes) or IPv6 (16 bytes) address; freed by the freeaddrinfo hook.
static struct addrinfo *alloc_addrinfo(const char *node, int family, const void *addr, int port, int socktype, int protocol) {
    struct addrinfo *ai = (struct addrinfo *)calloc(1, sizeof(struct addrinfo));
    if (!ai) return NULL;
    socklen_t len = family == AF_INET6 ? sizeof(struct sockaddr_in6) : sizeof(struct sockaddr_in);
    void *sa = calloc(1, len);
    if (!sa) {
        free(ai);
        return NULL;
    }
    if (family == AF_INET6) {
        struct sockaddr_in6 *sin6 = (struct sockaddr_in6 *)sa;
        sin6->sin6_family = AF_INET6;
        sin6->sin6_port = htons((uint16_t)port);
        memcpy(&sin6->sin6_addr, addr, 16);
    } else {
        struct sockaddr_in *sin = (struct sockaddr_in *)sa;
        sin->sin_family = AF_INET;
        sin->sin_port = htons((uint16_t)port);
        memcpy(&sin->sin_addr, addr, 4);
    }

    ai->ai_flags = CORTEX_ADDRINFO_MAGIC;
    ai->ai_family = family;
    ai->ai_socktype = socktype ? socktype : SOCK_STREAM;
    ai->ai_protocol = protocol ? protocol : default_protocol(ai->ai_socktype);
    ai->ai_addrlen = len;
    ai->ai_addr = (struct sockaddr *)sa;
    ai->ai_canonname = node ? strdup(node) : NULL;
    ai->ai_next = NULL;
    return ai;
}

static struct addrinfo *alloc_one_addrinfo(const char *node, const char *ip_str, int port, int socktype, int protocol) {
    struct in_addr a;
    if (inet_pton(AF_INET, ip_str, &a) != 1) return NULL;
    return alloc_addrinfo(node, AF_INET, &a, port, socktype, protocol);
}

static uint16_t generate_dns_txid(void) {
    uint16_t txid = 0;
    static ssize_t (*libc_getrandom)(void *, size_t, unsigned int) = NULL;
    static int getrandom_checked = 0;
    if (!getrandom_checked) {
        libc_getrandom = (ssize_t (*)(void *, size_t, unsigned int))dlsym(RTLD_DEFAULT, "getrandom");
        getrandom_checked = 1;
    }
    if (libc_getrandom) {
        if (libc_getrandom(&txid, sizeof(txid), 1 /* GRND_NONBLOCK */) == sizeof(txid) && txid != 0) {
            return txid;
        }
    }
#if defined(SYS_getrandom) || defined(__NR_getrandom)
#ifndef __NR_getrandom
#define __NR_getrandom SYS_getrandom
#endif
    long r = syscall(__NR_getrandom, &txid, sizeof(txid), 1 /* GRND_NONBLOCK */);
    if (r == (long)sizeof(txid) && txid != 0) {
        return txid;
    }
#endif
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    uint32_t val = (uint32_t)(ts.tv_nsec ^ (ts.tv_sec << 16) ^ (uintptr_t)&txid);
    txid = (uint16_t)((val & 0xffff) ^ (val >> 16));
    if (txid == 0) txid = 0x5a6b;
    return txid;
}

static void add_dns_server(cortex_dns_server_t *list, int *count, int max, const cortex_dns_server_t *server) {
    if (*count >= max) return;
    for (int i = 0; i < *count; i++) {
        if (dns_server_equal(&list[i], server)) return;
    }
    list[(*count)++] = *server;
}

// Looks one address of `name` up itself, for when glibc found none: asks the network's DNS servers,
// then public ones (IPv4 first, then IPv6, for IPv6-only networks without IPv4 translation), and
// stops at the first that answers. `qtype` is CORTEX_DNS_TYPE_A (4 bytes into `out`) or
// CORTEX_DNS_TYPE_AAAA (16 bytes). `*server` is -1 to ask them in turn, or the index of the only
// server to ask; on return it holds the server that answered (-1 when none did). Returns 0 with an
// address, 1 when a server said the name does not exist (NXDOMAIN), -1 when no server answered.
static int dns_lookup(const char *name, int qtype, unsigned char *out, int *server) {
    if (!name || !out) return -1;
    int family = qtype == CORTEX_DNS_TYPE_AAAA ? AF_INET6 : AF_INET;
    if (inet_pton(family, name, out) == 1) return 0;

    static const char *const k_public_dns[] = {
        "8.8.8.8", "1.1.1.1", "9.9.9.9", "2001:4860:4860::8888", "2606:4700:4700::1111",
    };
    cortex_dns_server_t servers[CORTEX_DNS_MAX_SERVERS + 6];
    int max = (int)(sizeof(servers) / sizeof(servers[0]));
    int count = 0;
    cortex_dns_server_t s;
    char primary[INET_ADDRSTRLEN];
    in_addr_t p_dns = get_primary_dns(); // also covers net.dns1 of older Android versions
    if (inet_ntop(AF_INET, &p_dns, primary, sizeof(primary)) && dns_server_from_string(primary, &s)) {
        add_dns_server(servers, &count, max, &s);
    }
    cortex_dns_server_t network[CORTEX_DNS_MAX_SERVERS];
    int network_count = get_dns_servers(network, CORTEX_DNS_MAX_SERVERS);
    for (int i = 0; i < network_count; i++) add_dns_server(servers, &count, max, &network[i]);
    for (size_t i = 0; i < sizeof(k_public_dns) / sizeof(k_public_dns[0]); i++) {
        if (dns_server_from_string(k_public_dns[i], &s)) add_dns_server(servers, &count, max, &s);
    }

    unsigned char packet[512];
    uint16_t txid = generate_dns_txid();
    int packet_len = dns_build_query(name, qtype, txid, packet, sizeof(packet));
    if (packet_len < 0) return -1;

    int only = *server;
    *server = -1;
    for (int i = (only >= 0 ? only : 0); i < count && (only < 0 || i == only); i++) {
        int sock = socket(servers[i].addr.ss_family, SOCK_DGRAM | SOCK_CLOEXEC, 0);
        if (sock < 0) continue;

        struct timeval tv;
        tv.tv_sec = 0;
        tv.tv_usec = 600000; // 600ms fast failover
        setsockopt(sock, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));

        // A connected socket only receives datagrams from that server.
        if (connect(sock, (const struct sockaddr *)&servers[i].addr, servers[i].len) != 0 ||
            send(sock, packet, (size_t)packet_len, 0) != packet_len) {
            close(sock);
            continue;
        }
        unsigned char resp[1500];
        ssize_t n = recv(sock, resp, sizeof(resp), 0);
        close(sock);
        int result = n > 0 ? dns_parse_answer(resp, (int)n, txid, qtype, out) : -1;
        if (result >= 0) {
            *server = i;
            return result == 0 ? 0 : 1; // 1: the server says there is no such name
        }
    }
    return -1;
}

// Whether the network's DNS servers are all IPv6 ones, as on an IPv6-only mobile network.
static int network_dns_is_ipv6_only(void) {
    cortex_dns_server_t servers[CORTEX_DNS_MAX_SERVERS];
    int n = get_dns_servers(servers, CORTEX_DNS_MAX_SERVERS);
    for (int i = 0; i < n; i++) {
        if (servers[i].addr.ss_family != AF_INET6) return 0;
    }
    return n > 0;
}

static int domain_matches(const char *node, const char *suffix) {
    if (!node || !suffix) return 0;
    size_t nlen = strlen(node);
    size_t slen = strlen(suffix);
    if (nlen < slen) return 0;
    if (strcasecmp(node + (nlen - slen), suffix) != 0) return 0;
    if (nlen == slen) return 1;
    return (node[nlen - slen - 1] == '.');
}

static int synthesize_fallback_addrinfo(const char *node, const char *service,
                                        const struct addrinfo *hints,
                                        struct addrinfo **res) {
    if (!node || !res) return EAI_NONAME;

    int socktype = (hints && hints->ai_socktype) ? hints->ai_socktype : SOCK_STREAM;
    int protocol = (hints && hints->ai_protocol) ? hints->ai_protocol : default_protocol(socktype);
    int family = hints ? hints->ai_family : AF_UNSPEC;
    // Only the internet families have addresses here (glibc: EAI_FAMILY for any other)
    if (family != AF_UNSPEC && family != AF_INET && family != AF_INET6) return EAI_FAMILY;

    int port = 0; // no service: port 0, as glibc gives it
    if (service) {
        const char *sp = service;
        while (*sp >= '0' && *sp <= '9') sp++;
        if (sp != service && *sp == '\0') {
            // A number, all of it: up to 65535 (glibc takes no "80abc" and no 70000)
            long p = 0;
            for (const char *d = service; *d && p <= 65535; d++) p = p * 10 + (*d - '0');
            if (p > 65535) return EAI_SERVICE;
            port = (int)p;
        } else if (hints && (hints->ai_flags & AI_NUMERICSERV)) {
            return EAI_NONAME;
        } else if (strcmp(service, "https") == 0) {
            port = 443;
        } else if (strcmp(service, "http") == 0) {
            port = 80;
        } else {
            // A service name such as "ssh" or "domain", from /etc/services
            struct servent se, *found = NULL;
            char se_buf[1024];
            if (getservbyname_r(service, socktype == SOCK_DGRAM ? "udp" : "tcp", &se, se_buf, sizeof(se_buf), &found) == 0 && found) {
                port = ntohs((uint16_t)found->s_port);
            } else {
                return EAI_SERVICE; // an unknown name, as glibc answers it (it was port 80)
            }
        }
    }

    // The address families the caller asked for: an IPv6-only caller must not get an IPv4 address,
    // and AF_UNSPEC gets both, IPv6 first on a network whose DNS servers are all IPv6 ones. The second
    // lookup only asks the server that answered the first, and is skipped when none answered.
    int want4 = family == AF_UNSPEC || family == AF_INET;
    int want6 = family == AF_UNSPEC || family == AF_INET6;
    int v6_first = want6 && (!want4 || network_dns_is_ipv6_only());
    unsigned char resolved[16];
    int server = -1;
    struct addrinfo *first = NULL;
    struct addrinfo *second = NULL;
    int looked = dns_lookup(node, v6_first ? CORTEX_DNS_TYPE_AAAA : CORTEX_DNS_TYPE_A, resolved, &server);
    if (looked == 0) {
        first = alloc_addrinfo(node, v6_first ? AF_INET6 : AF_INET, resolved, port, socktype, protocol);
    }
    if (want4 && want6 && server >= 0 &&
        dns_lookup(node, v6_first ? CORTEX_DNS_TYPE_A : CORTEX_DNS_TYPE_AAAA, resolved, &server) == 0) {
        second = alloc_addrinfo(node, v6_first ? AF_INET : AF_INET6, resolved, port, socktype, protocol);
    }
    if (first && second) {
        first->ai_next = second;
    }
    struct addrinfo *ai = first ? first : second;
    if (ai) {
        *res = ai;
        return 0;
    }

    // The built-in addresses below are IPv4 ones, for when no DNS server could be asked at all: a
    // server that said the name does not exist is believed (typo.github.com is not GitHub's address)
    if (family == AF_INET6) return EAI_NONAME;
    if (looked == 1) return EAI_NONAME;

    if (domain_matches(node, "ubuntu.com")) {
        struct addrinfo *ai1 = alloc_one_addrinfo(node, "91.189.91.103", port, socktype, protocol);
        if (!ai1) return EAI_MEMORY;
        struct addrinfo *ai2 = alloc_one_addrinfo(node, "91.189.92.21", port, socktype, protocol);
        if (ai2) {
            ai1->ai_next = ai2;
        }
        *res = ai1;
        return 0;
    }

    if (domain_matches(node, "debian.org")) {
        struct addrinfo *ai1 = alloc_one_addrinfo(node, "151.101.130.132", port, socktype, protocol);
        if (!ai1) return EAI_MEMORY;
        struct addrinfo *ai2 = alloc_one_addrinfo(node, "151.101.2.132", port, socktype, protocol);
        if (ai2) {
            ai1->ai_next = ai2;
        }
        *res = ai1;
        return 0;
    }

    if (domain_matches(node, "opencode.ai")) {
        struct addrinfo *ai1 = alloc_one_addrinfo(node, "172.65.90.22", port, socktype, protocol);
        if (!ai1) return EAI_MEMORY;
        struct addrinfo *ai2 = alloc_one_addrinfo(node, "172.65.90.23", port, socktype, protocol);
        if (ai2) {
            ai1->ai_next = ai2;
        }
        *res = ai1;
        return 0;
    }

    if (domain_matches(node, "github.com")) {
        struct addrinfo *ai1 = alloc_one_addrinfo(node, "140.82.121.6", port, socktype, protocol);
        if (!ai1) return EAI_MEMORY;
        struct addrinfo *ai2 = alloc_one_addrinfo(node, "140.82.121.4", port, socktype, protocol);
        if (ai2) {
            ai1->ai_next = ai2;
        }
        *res = ai1;
        return 0;
    }

    if (domain_matches(node, "githubusercontent.com")) {
        struct addrinfo *ai1 = alloc_one_addrinfo(node, "185.199.110.133", port, socktype, protocol);
        if (!ai1) return EAI_MEMORY;
        struct addrinfo *ai2 = alloc_one_addrinfo(node, "185.199.108.133", port, socktype, protocol);
        if (ai2) {
            ai1->ai_next = ai2;
        }
        *res = ai1;
        return 0;
    }

    if (domain_matches(node, "npmjs.org") || domain_matches(node, "npmjs.com")) {
        struct addrinfo *ai1 = alloc_one_addrinfo(node, "104.16.2.34", port, socktype, protocol);
        if (!ai1) return EAI_MEMORY;
        struct addrinfo *ai2 = alloc_one_addrinfo(node, "104.16.3.34", port, socktype, protocol);
        if (ai2) {
            ai1->ai_next = ai2;
        }
        *res = ai1;
        return 0;
    }

    if (domain_matches(node, "googleapis.com") || domain_matches(node, "accounts.google.com")) {
        struct addrinfo *ai1 = alloc_one_addrinfo(node, "142.251.127.95", port, socktype, protocol);
        if (!ai1) return EAI_MEMORY;
        struct addrinfo *ai2 = alloc_one_addrinfo(node, "142.251.127.84", port, socktype, protocol);
        if (ai2) {
            ai1->ai_next = ai2;
        }
        *res = ai1;
        return 0;
    }

    if (domain_matches(node, "meta.ai") || domain_matches(node, "meta.com") || domain_matches(node, "facebook.com")) {
        const char *ip = domain_matches(node, "lookaside.facebook.com") ? "57.144.36.128" : "57.144.36.141";
        struct addrinfo *ai = alloc_one_addrinfo(node, ip, port, socktype, protocol);
        if (ai) {
            *res = ai;
            return 0;
        }
    }

    return EAI_NONAME;
}

// The services of Ubuntu's /etc/services that programs ask for most, for a rootfs without that file
// (it comes with netbase, which the bootstrap does not have, as Ubuntu's base image does not): a
// name there was unknown, and getaddrinfo(host, "ssh") gave port 80 without a word.
static const char k_builtin_services[] =
    "echo 7/tcp\necho 7/udp\nftp-data 20/tcp\nftp 21/tcp\nssh 22/tcp\ntelnet 23/tcp\n"
    "smtp 25/tcp mail\ndomain 53/tcp\ndomain 53/udp\nbootps 67/udp\nbootpc 68/udp\ntftp 69/udp\n"
    "gopher 70/tcp\nfinger 79/tcp\nhttp 80/tcp www\nkerberos 88/tcp kerberos5 krb5 kerberos-sec\n"
    "kerberos 88/udp kerberos5 krb5 kerberos-sec\npop3 110/tcp pop-3\nsunrpc 111/tcp portmapper\n"
    "sunrpc 111/udp portmapper\nauth 113/tcp authentication tap ident\nnntp 119/tcp readnews untp\n"
    "ntp 123/udp\nimap2 143/tcp imap\nsnmp 161/tcp\nsnmp 161/udp\nbgp 179/tcp\nirc 194/tcp\n"
    "ldap 389/tcp\nldap 389/udp\nhttps 443/tcp\nhttps 443/udp\nmicrosoft-ds 445/tcp\n"
    "submissions 465/tcp ssmtp smtps urd\nsyslog 514/udp\nprinter 515/tcp spooler\n"
    "submission 587/tcp\nipp 631/tcp\nldaps 636/tcp\nldaps 636/udp\nrsync 873/tcp\nftps-data 989/tcp\n"
    "ftps 990/tcp\ntelnets 992/tcp\nimaps 993/tcp\npop3s 995/tcp\nsocks 1080/tcp\nopenvpn 1194/tcp\n"
    "openvpn 1194/udp\nms-sql-s 1433/tcp\nmysql 3306/tcp\nsvn 3690/tcp subversion\n"
    "sip 5060/tcp\nsip 5060/udp\nxmpp-client 5222/tcp jabber-client\npostgresql 5432/tcp postgres\n"
    "x11 6000/tcp x11-0\nredis 6379/tcp\nirc 6667/tcp\nhttp-alt 8080/tcp webcache\nmongodb 27017/tcp\n";

// The next line of `*text` into line; 0 at its end
static int cx_next_text_line(const char **text, char *line, size_t size) {
    const char *p = *text;
    if (!p || !*p) return 0;
    const char *nl = strchr(p, '\n');
    size_t len = nl ? (size_t)(nl - p) : strlen(p);
    size_t n = len < size - 1 ? len : size - 1;
    memcpy(line, p, n);
    line[n] = '\0';
    *text = nl ? nl + 1 : p + len;
    return 1;
}

// Cortex's /etc/services. glibc reads /etc/services from inside itself, and Android has none: every
// service name was unknown (getservbyname("https") failed, getaddrinfo(host, "ssh") was refused or,
// through the fallback above, gave port 80). Where glibc finds nothing they are answered from the
// rootfs's file. The line for `name` (or for `port`, in host order, when name is NULL) and `proto`
// (any when NULL): its fields into ret, its strings into buf. 0, ERANGE (buf too small) or ENOENT.
static int cx_fill_servent(const char *name, int port, const char *proto, struct servent *ret, char *buf, size_t buflen) {
    if (!ret || !buf || !g_cortex_root[0]) return ENOENT;
    char path[PATH_MAX];
    if (snprintf(path, sizeof(path), "%s/etc/services", g_cortex_root) >= (int)sizeof(path)) return ENOENT;
    FILE *f = fopen(path, "re");
    const char *builtin = f ? NULL : k_builtin_services;
    char line[1024];
    int rc = ENOENT;
    while (f ? fgets(line, sizeof(line), f) != NULL : cx_next_text_line(&builtin, line, sizeof(line))) {
        char *hash = strchr(line, '#');
        if (hash) *hash = '\0';
        char *save = NULL;
        char *sname = strtok_r(line, " \t\r\n", &save);
        char *pp = sname ? strtok_r(NULL, " \t\r\n", &save) : NULL;
        if (!pp) continue;
        char *slash = strchr(pp, '/');
        if (!slash) continue;
        *slash = '\0';
        char *sproto = slash + 1;
        char *end = NULL;
        long sport = strtol(pp, &end, 10);
        if (!end || *end || sport <= 0 || sport > 65535) continue;
        if (proto && strcmp(proto, sproto) != 0) continue;
        char *aliases[32];
        int na = 0;
        int match = name ? strcmp(sname, name) == 0 : sport == port;
        for (char *a = strtok_r(NULL, " \t\r\n", &save); a && na < 31; a = strtok_r(NULL, " \t\r\n", &save)) {
            aliases[na++] = a;
            if (name && strcmp(a, name) == 0) match = 1;
        }
        if (!match) continue;
        // buf: the alias pointers, then the strings
        size_t pad = (sizeof(char *) - ((uintptr_t)buf % sizeof(char *))) % sizeof(char *);
        size_t need = pad + sizeof(char *) * (size_t)(na + 1) + strlen(sname) + 1 + strlen(sproto) + 1;
        for (int i = 0; i < na; i++) need += strlen(aliases[i]) + 1;
        if (need > buflen) {
            rc = ERANGE;
            break;
        }
        char **list = (char **)(void *)(buf + pad);
        char *p = (char *)(list + na + 1);
        ret->s_name = p;
        p = stpcpy(p, sname) + 1;
        ret->s_proto = p;
        p = stpcpy(p, sproto) + 1;
        for (int i = 0; i < na; i++) {
            list[i] = p;
            p = stpcpy(p, aliases[i]) + 1;
        }
        list[na] = NULL;
        ret->s_aliases = list;
        ret->s_port = (int)htons((uint16_t)sport);
        rc = 0;
        break;
    }
    if (f) fclose(f);
    return rc;
}

#define CX_SERVENT_BUF 4096

struct servent *getservbyname(const char *name, const char *proto) {
    static struct servent *(*orig)(const char *, const char *) = NULL;
    if (!orig) orig = (struct servent *(*)(const char *, const char *))dlsym(RTLD_NEXT, "getservbyname");
    struct servent *r = orig ? orig(name, proto) : NULL;
    if (r || !name) return r;
    static __thread struct servent se;
    static __thread char buf[CX_SERVENT_BUF];
    init_cortex_hook();
    return cx_fill_servent(name, 0, proto, &se, buf, sizeof(buf)) == 0 ? &se : NULL;
}

struct servent *getservbyport(int port, const char *proto) {
    static struct servent *(*orig)(int, const char *) = NULL;
    if (!orig) orig = (struct servent *(*)(int, const char *))dlsym(RTLD_NEXT, "getservbyport");
    struct servent *r = orig ? orig(port, proto) : NULL;
    if (r) return r;
    static __thread struct servent se;
    static __thread char buf[CX_SERVENT_BUF];
    init_cortex_hook();
    return cx_fill_servent(NULL, ntohs((uint16_t)port), proto, &se, buf, sizeof(buf)) == 0 ? &se : NULL;
}

int getservbyname_r(const char *name, const char *proto, struct servent *ret, char *buf, size_t buflen, struct servent **result) {
    static int (*orig)(const char *, const char *, struct servent *, char *, size_t, struct servent **) = NULL;
    if (!orig) orig = (int (*)(const char *, const char *, struct servent *, char *, size_t, struct servent **))dlsym(RTLD_NEXT, "getservbyname_r");
    int rc = orig ? orig(name, proto, ret, buf, buflen, result) : ENOENT;
    if ((rc == 0 && result && *result) || rc == ERANGE || !name || !result) return rc;
    init_cortex_hook();
    int fill = cx_fill_servent(name, 0, proto, ret, buf, buflen);
    if (fill == 0) {
        *result = ret;
        return 0;
    }
    *result = NULL;
    return fill == ERANGE ? ERANGE : rc;
}

int getservbyport_r(int port, const char *proto, struct servent *ret, char *buf, size_t buflen, struct servent **result) {
    static int (*orig)(int, const char *, struct servent *, char *, size_t, struct servent **) = NULL;
    if (!orig) orig = (int (*)(int, const char *, struct servent *, char *, size_t, struct servent **))dlsym(RTLD_NEXT, "getservbyport_r");
    int rc = orig ? orig(port, proto, ret, buf, buflen, result) : ENOENT;
    if ((rc == 0 && result && *result) || rc == ERANGE || !result) return rc;
    init_cortex_hook();
    int fill = cx_fill_servent(NULL, ntohs((uint16_t)port), proto, ret, buf, buflen);
    if (fill == 0) {
        *result = ret;
        return 0;
    }
    *result = NULL;
    return fill == ERANGE ? ERANGE : rc;
}

// getnameinfo(): glibc looks for the service's name in Android's /etc/services (there is none), so
// it gave every port as a number ("22" for ssh). The name comes from Cortex's file (or the built-in
// list) instead.
int getnameinfo(const struct sockaddr *sa, socklen_t salen, char *host, socklen_t hostlen,
                char *serv, socklen_t servlen, int flags) {
    static int (*orig)(const struct sockaddr *, socklen_t, char *, socklen_t, char *, socklen_t, int) = NULL;
    if (!orig) orig = (int (*)(const struct sockaddr *, socklen_t, char *, socklen_t, char *, socklen_t, int))dlsym(RTLD_NEXT, "getnameinfo");
    if (!orig) return EAI_FAIL;
    int is_ip = sa && (sa->sa_family == AF_INET || sa->sa_family == AF_INET6);
    if (!serv || servlen == 0 || (flags & NI_NUMERICSERV) || !is_ip) return orig(sa, salen, host, hostlen, serv, servlen, flags);
    // The service into a buffer of its own: the caller's length applies to the name chosen here
    char num[NI_MAXSERV];
    int ret = orig(sa, salen, host, hostlen, num, sizeof(num), flags);
    if (ret != 0) return ret;
    const char *result = num;
    struct servent se;
    char buf[CX_SERVENT_BUF];
    int all_digits = num[0] != '\0';
    for (const char *p = num; *p; p++) {
        if (*p < '0' || *p > '9') all_digits = 0;
    }
    long port = all_digits ? strtol(num, NULL, 10) : 0;
    if (port > 0 && port <= 65535) {
        int saved = errno;
        init_cortex_hook();
        if (cx_fill_servent(NULL, (int)port, (flags & NI_DGRAM) ? "udp" : "tcp", &se, buf, sizeof(buf)) == 0) result = se.s_name;
        errno = saved;
    }
    if (strlen(result) >= (size_t)servlen) return EAI_OVERFLOW;
    strcpy(serv, result);
    return 0;
}

// Cortex's /etc/protocols, for the same reason as /etc/services: Android has none, so
// getprotobyname("tcp") failed (Python's socket.getprotobyname(), PHP's, getent protocols).
// The line for `name` (or for `number` when name is NULL): 0, ERANGE or ENOENT.
static int cx_fill_protoent(const char *name, int number, struct protoent *ret, char *buf, size_t buflen) {
    if (!ret || !buf || !g_cortex_root[0]) return ENOENT;
    char path[PATH_MAX];
    if (snprintf(path, sizeof(path), "%s/etc/protocols", g_cortex_root) >= (int)sizeof(path)) return ENOENT;
    FILE *f = fopen(path, "re");
    if (!f) return ENOENT;
    char line[1024];
    int rc = ENOENT;
    while (fgets(line, sizeof(line), f)) {
        char *hash = strchr(line, '#');
        if (hash) *hash = '\0';
        char *save = NULL;
        char *pname = strtok_r(line, " \t\r\n", &save);
        char *num = pname ? strtok_r(NULL, " \t\r\n", &save) : NULL;
        if (!num) continue;
        char *end = NULL;
        long pnum = strtol(num, &end, 10);
        if (!end || *end || pnum < 0 || pnum > 255) continue;
        char *aliases[32];
        int na = 0;
        int match = name ? strcmp(pname, name) == 0 : pnum == number;
        for (char *a = strtok_r(NULL, " \t\r\n", &save); a && na < 31; a = strtok_r(NULL, " \t\r\n", &save)) {
            aliases[na++] = a;
            if (name && strcmp(a, name) == 0) match = 1;
        }
        if (!match) continue;
        size_t pad = (sizeof(char *) - ((uintptr_t)buf % sizeof(char *))) % sizeof(char *);
        size_t need = pad + sizeof(char *) * (size_t)(na + 1) + strlen(pname) + 1;
        for (int i = 0; i < na; i++) need += strlen(aliases[i]) + 1;
        if (need > buflen) {
            rc = ERANGE;
            break;
        }
        char **list = (char **)(void *)(buf + pad);
        char *p = (char *)(list + na + 1);
        ret->p_name = p;
        p = stpcpy(p, pname) + 1;
        for (int i = 0; i < na; i++) {
            list[i] = p;
            p = stpcpy(p, aliases[i]) + 1;
        }
        list[na] = NULL;
        ret->p_aliases = list;
        ret->p_proto = (int)pnum;
        rc = 0;
        break;
    }
    fclose(f);
    return rc;
}

struct protoent *getprotobyname(const char *name) {
    static struct protoent *(*orig)(const char *) = NULL;
    if (!orig) orig = (struct protoent *(*)(const char *))dlsym(RTLD_NEXT, "getprotobyname");
    struct protoent *r = orig ? orig(name) : NULL;
    if (r || !name) return r;
    static __thread struct protoent pe;
    static __thread char buf[CX_SERVENT_BUF];
    init_cortex_hook();
    return cx_fill_protoent(name, 0, &pe, buf, sizeof(buf)) == 0 ? &pe : NULL;
}

struct protoent *getprotobynumber(int proto) {
    static struct protoent *(*orig)(int) = NULL;
    if (!orig) orig = (struct protoent *(*)(int))dlsym(RTLD_NEXT, "getprotobynumber");
    struct protoent *r = orig ? orig(proto) : NULL;
    if (r) return r;
    static __thread struct protoent pe;
    static __thread char buf[CX_SERVENT_BUF];
    init_cortex_hook();
    return cx_fill_protoent(NULL, proto, &pe, buf, sizeof(buf)) == 0 ? &pe : NULL;
}

int getprotobyname_r(const char *name, struct protoent *ret, char *buf, size_t buflen, struct protoent **result) {
    static int (*orig)(const char *, struct protoent *, char *, size_t, struct protoent **) = NULL;
    if (!orig) orig = (int (*)(const char *, struct protoent *, char *, size_t, struct protoent **))dlsym(RTLD_NEXT, "getprotobyname_r");
    int rc = orig ? orig(name, ret, buf, buflen, result) : ENOENT;
    if ((rc == 0 && result && *result) || rc == ERANGE || !name || !result) return rc;
    init_cortex_hook();
    int fill = cx_fill_protoent(name, 0, ret, buf, buflen);
    if (fill == 0) {
        *result = ret;
        return 0;
    }
    *result = NULL;
    return fill == ERANGE ? ERANGE : rc;
}

int getprotobynumber_r(int proto, struct protoent *ret, char *buf, size_t buflen, struct protoent **result) {
    static int (*orig)(int, struct protoent *, char *, size_t, struct protoent **) = NULL;
    if (!orig) orig = (int (*)(int, struct protoent *, char *, size_t, struct protoent **))dlsym(RTLD_NEXT, "getprotobynumber_r");
    int rc = orig ? orig(proto, ret, buf, buflen, result) : ENOENT;
    if ((rc == 0 && result && *result) || rc == ERANGE || !result) return rc;
    init_cortex_hook();
    int fill = cx_fill_protoent(NULL, proto, ret, buf, buflen);
    if (fill == 0) {
        *result = ret;
        return 0;
    }
    *result = NULL;
    return fill == ERANGE ? ERANGE : rc;
}

// The port of a service name for getaddrinfo(): from Cortex's /etc/services, for the protocol of the
// socket type (tcp, then udp, for any). -1 when unknown.
static int rootfs_service_port(const char *service, int socktype, int protocol) {
    struct servent se;
    char buf[CX_SERVENT_BUF];
    // The transport the hints ask for: the socket type's, else the protocol's, else tcp then udp
    const char *protos[2] = { "tcp", "udp" };
    int count = 2;
    if (socktype == SOCK_DGRAM || (socktype == 0 && protocol == IPPROTO_UDP)) {
        protos[0] = "udp";
        count = 1;
    } else if (socktype != 0 || protocol == IPPROTO_TCP) {
        count = 1;
    }
    for (int i = 0; i < count; i++) {
        if (cx_fill_servent(service, 0, protos[i], &se, buf, sizeof(buf)) == 0) return ntohs((uint16_t)se.s_port);
    }
    return -1;
}

// Cortex's /etc/hosts. glibc reads Android's (it opens /etc/hosts from inside itself, where the hook
// does not reach), so names added to the rootfs's were never found. The addresses of `name`, in
// the order of the file, at most max: each as text into out[i]; *canon gets the line's first name.
#define CX_HOSTS_MAX 16
static int rootfs_hosts_lookup(const char *name, char out[][INET6_ADDRSTRLEN], int max, char *canon, size_t canon_size) {
    if (!name || !*name || !g_cortex_root[0]) return 0;
    char path[PATH_MAX];
    if (snprintf(path, sizeof(path), "%s/etc/hosts", g_cortex_root) >= (int)sizeof(path)) return 0;
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return 0;
    // As much memory as the file needs (it was 1 MiB for every lookup of every name); a hosts file
    // larger than 1 MiB is read up to there
    struct stat st;
    size_t cap = (fstat(fd, &st) == 0 && st.st_size > 0) ? (size_t)st.st_size : 4096, len = 0;
    if (cap > (1 << 20)) cap = 1 << 20;
    char *text = malloc(cap + 1);
    if (!text) {
        close(fd);
        return 0;
    }
    for (;;) {
        ssize_t r = read(fd, text + len, cap - len);
        if (r < 0 && errno == EINTR) continue;
        if (r <= 0) break;
        len += (size_t)r;
        if (len == cap) break;
    }
    close(fd);
    text[len] = '\0';
    int n = 0;
    char *save_line = NULL;
    for (char *line = strtok_r(text, "\n", &save_line); line && n < max; line = strtok_r(NULL, "\n", &save_line)) {
        char *hash = strchr(line, '#');
        if (hash) *hash = '\0';
        char *save_tok = NULL;
        char *addr = strtok_r(line, " \t\r", &save_tok);
        if (!addr) continue;
        unsigned char bin[16];
        if (inet_pton(AF_INET, addr, bin) != 1 && inet_pton(AF_INET6, addr, bin) != 1) continue;
        const char *first = NULL;
        int match = 0;
        for (char *h = strtok_r(NULL, " \t\r", &save_tok); h; h = strtok_r(NULL, " \t\r", &save_tok)) {
            if (!first) first = h;
            if (strcasecmp(h, name) == 0) match = 1;
        }
        if (!match) continue;
        if (n == 0 && canon && canon_size) snprintf(canon, canon_size, "%s", first);
        snprintf(out[n++], INET6_ADDRSTRLEN, "%s", addr);
    }
    free(text);
    return n;
}

// getaddrinfo() for a name of Cortex's /etc/hosts: glibc's own answer for each of its addresses
// (as numbers, so the socket types, ports and errors are glibc's), joined. EAI_NONAME when the file
// does not name it or no address fits the hints.
static int rootfs_hosts_addrinfo(int (*orig)(const char *, const char *, const struct addrinfo *, struct addrinfo **),
                                 const char *node, const char *service, const struct addrinfo *hints, struct addrinfo **res) {
    char addrs[CX_HOSTS_MAX][INET6_ADDRSTRLEN];
    char canon[256] = "";
    int n = rootfs_hosts_lookup(node, addrs, CX_HOSTS_MAX, canon, sizeof(canon));
    if (n == 0 || !orig) return EAI_NONAME;
    struct addrinfo h;
    memcpy(&h, hints, sizeof(h));
    h.ai_flags |= AI_NUMERICHOST;
    struct addrinfo *head = NULL, *tail = NULL;
    int last = EAI_NONAME;
    // AF_INET6 with AI_V4MAPPED but not AI_ALL: the IPv4 addresses (mapped) only when the name has
    // no IPv6 one. So the IPv6 lines are taken first, then the IPv4 ones only if none fitted.
    int mapped_if_none = h.ai_family == AF_INET6 && (h.ai_flags & AI_V4MAPPED) && !(h.ai_flags & AI_ALL);
    int passes = mapped_if_none ? 2 : 1;
    for (int pass = 0; pass < passes && !(pass == 1 && head); pass++) {
        for (int i = 0; i < n; i++) {
            if (mapped_if_none && (strchr(addrs[i], ':') != NULL) != (pass == 0)) continue;
            struct addrinfo *part = NULL;
            last = orig(addrs[i], service, &h, &part);
            if (last != 0 || !part) {
                if (last == EAI_SERVICE || last == EAI_SOCKTYPE || last == EAI_BADFLAGS) {
                    if (head) freeaddrinfo(head);
                    return last;
                }
                continue;
            }
            if (!head) {
                head = part;
                if ((hints->ai_flags & AI_CANONNAME) && part->ai_canonname && canon[0]) {
                    char *c = strdup(canon);
                    if (c) {
                        free(part->ai_canonname); // glibc's freeaddrinfo() frees it with free()
                        part->ai_canonname = c;
                    }
                }
            } else {
                if (part->ai_canonname) {
                    free(part->ai_canonname);
                    part->ai_canonname = NULL;
                }
                tail->ai_next = part;
            }
            tail = part;
            while (tail->ai_next) tail = tail->ai_next;
        }
    }
    if (!head) return last == 0 ? EAI_NONAME : last;
    *res = head;
    return 0;
}

int getaddrinfo(const char *node, const char *service,
                const struct addrinfo *hints,
                struct addrinfo **res) {
    static int (*orig_getaddrinfo)(const char *, const char *, const struct addrinfo *, struct addrinfo **) = NULL;
    if (!orig_getaddrinfo) orig_getaddrinfo = (int (*)(const char *, const char *, const struct addrinfo *, struct addrinfo **))dlsym(RTLD_NEXT, "getaddrinfo");

    struct addrinfo mod_hints;
    if (hints) {
        mod_hints = *hints;
        // On Android, unprivileged apps are blocked by SELinux from querying netlink routing interfaces.
        // Glibc's AI_ADDRCONFIG flag causes getaddrinfo to fail or return no addresses when netlink fails.
        // Clearing AI_ADDRCONFIG ensures normal, robust DNS resolution.
        mod_hints.ai_flags &= ~AI_ADDRCONFIG;
    } else {
        memset(&mod_hints, 0, sizeof(mod_hints));
        mod_hints.ai_family = AF_UNSPEC;
        mod_hints.ai_flags = 0;
    }

    // A service name as its number from Cortex's /etc/services (glibc would look in Android's /etc,
    // which has none)
    char port_text[8];
    if (service && *service && !(mod_hints.ai_flags & AI_NUMERICSERV)) {
        char *end = NULL;
        (void)strtol(service, &end, 10);
        if (end && *end) {
            init_cortex_hook();
            int port = rootfs_service_port(service, mod_hints.ai_socktype, mod_hints.ai_protocol);
            if (port > 0) {
                snprintf(port_text, sizeof(port_text), "%d", port);
                service = port_text;
            }
        }
    }

    // Cortex's /etc/hosts first, as nsswitch.conf's "files dns". localhost is left to glibc, which
    // finds it in Android's /etc/hosts as before (127.0.0.1 only: servers that listen on 127.0.0.1
    // are still reached through it).
    if (node && res && !(mod_hints.ai_flags & AI_NUMERICHOST) && strcasecmp(node, "localhost") != 0) {
        unsigned char bin[16];
        if (inet_pton(AF_INET, node, bin) != 1 && inet_pton(AF_INET6, node, bin) != 1) {
            init_cortex_hook();
            if (rootfs_hosts_addrinfo(orig_getaddrinfo, node, service, &mod_hints, res) == 0) return 0;
        }
    }

    int ret = orig_getaddrinfo ? orig_getaddrinfo(node, service, &mod_hints, res) : EAI_FAIL;
    // A numeric-only lookup must never turn into a DNS query.
    if ((ret != 0 || !res || !*res) && node && !(hints && (hints->ai_flags & AI_NUMERICHOST))) {
        int fallback = synthesize_fallback_addrinfo(node, service, hints, res);
        // When the fallback finds nothing either, glibc's own error (EAI_AGAIN: try again later,
        // EAI_NONAME: no such name) is the more precise one.
        if (fallback == 0 || ret == 0) ret = fallback;
    }
    return ret;
}

void freeaddrinfo(struct addrinfo *res) {
    static void (*orig_freeaddrinfo)(struct addrinfo *) = NULL;
    if (!orig_freeaddrinfo) orig_freeaddrinfo = (void (*)(struct addrinfo *))dlsym(RTLD_NEXT, "freeaddrinfo");

    if (!res) return;
    if (res->ai_flags == CORTEX_ADDRINFO_MAGIC) {
        struct addrinfo *curr = res;
        while (curr) {
            struct addrinfo *next = curr->ai_next;
            if (curr->ai_canonname) free(curr->ai_canonname);
            if (curr->ai_addr) free(curr->ai_addr);
            free(curr);
            curr = next;
        }
        return;
    }
    if (orig_freeaddrinfo) orig_freeaddrinfo(res);
}

// Whether a resolver state names a server other than loopback. glibc keeps IPv6 servers in the
// extension (their nsaddr_list entry has family 0), so an IPv6-only resolv.conf counts too.
static int res_state_has_usable_server(res_state statp) {
    for (int i = 0; i < statp->nscount && i < MAXNS; i++) {
        if (statp->nsaddr_list[i].sin_family == AF_INET) {
            in_addr_t a = statp->nsaddr_list[i].sin_addr.s_addr;
            if ((ntohl(a) >> 24) != 127 && a != 0) return 1;
        } else if (statp->_u._ext.nsaddrs[i] != NULL) {
            const struct in6_addr *a6 = &statp->_u._ext.nsaddrs[i]->sin6_addr;
            if (!IN6_IS_ADDR_LOOPBACK(a6) && !IN6_IS_ADDR_UNSPECIFIED(a6)) return 1;
        }
    }
    return 0;
}

int res_init(void) {
    static int (*orig_res_init)(void) = NULL;
    if (!orig_res_init) orig_res_init = (int (*)(void))dlsym(RTLD_NEXT, "res_init");
    int ret = orig_res_init ? orig_res_init() : 0;
    res_state statp = __res_state();
    if (statp) {
        if (!res_state_has_usable_server(statp)) {
            statp->nscount = 2;
            statp->nsaddr_list[0].sin_family = AF_INET;
            statp->nsaddr_list[0].sin_port = htons(53);
            statp->nsaddr_list[0].sin_addr.s_addr = get_primary_dns();
            statp->nsaddr_list[1].sin_family = AF_INET;
            statp->nsaddr_list[1].sin_port = htons(53);
            inet_pton(AF_INET, "8.8.8.8", &statp->nsaddr_list[1].sin_addr);
        }
        statp->retrans = 1;
        statp->retry = 2;
    }
    return ret;
}

int res_ninit(res_state statp) {
    static int (*orig_res_ninit)(res_state) = NULL;
    if (!orig_res_ninit) orig_res_ninit = (int (*)(res_state))dlsym(RTLD_NEXT, "res_ninit");
    if (statp) {
        // Never closed first, whatever its options say: res_ninit is given uninitialized memory
        // (apt's SRV lookup passes a fresh stack struct), and glibc's own res_ninit does not look
        // at it either. Taking leftover bytes for RES_INIT and calling res_nclose freed garbage
        // pointers: "free(): invalid pointer" in apt's http method, every other run (#95).
        memset(statp, 0, sizeof(*statp));
        statp->_vcsock = -1;
        for (int i = 0; i < MAXNS; i++) {
            statp->_u._ext.nssocks[i] = -1;
        }
    }
    int ret = orig_res_ninit ? orig_res_ninit(statp) : 0;
    if (statp) {
        if (!res_state_has_usable_server(statp)) {
            statp->nscount = 2;
            statp->nsaddr_list[0].sin_family = AF_INET;
            statp->nsaddr_list[0].sin_port = htons(53);
            statp->nsaddr_list[0].sin_addr.s_addr = get_primary_dns();
            statp->nsaddr_list[1].sin_family = AF_INET;
            statp->nsaddr_list[1].sin_port = htons(53);
            inet_pton(AF_INET, "8.8.8.8", &statp->nsaddr_list[1].sin_addr);
        }
        statp->retrans = 1;
        statp->retry = 2;
    }
    return ret;
}

int res_nquery(res_state statp, const char *dname, int class, int type,
               unsigned char *answer, int anslen) {
    static int (*orig_res_nquery)(res_state, const char *, int, int, unsigned char *, int) = NULL;
    if (!orig_res_nquery) orig_res_nquery = (int (*)(res_state, const char *, int, int, unsigned char *, int))dlsym(RTLD_NEXT, "res_nquery");
    // DNS SRV queries are optional for APT mirrors and frequently cause delays or issues
    if (type == 33 /* T_SRV */) {
        h_errno = NO_DATA;
        return -1;
    }
    return orig_res_nquery ? orig_res_nquery(statp, dname, class, type, answer, anslen) : -1;
}

int res_query(const char *dname, int class, int type,
              unsigned char *answer, int anslen) {
    static int (*orig_res_query)(const char *, int, int, unsigned char *, int) = NULL;
    if (!orig_res_query) orig_res_query = (int (*)(const char *, int, int, unsigned char *, int))dlsym(RTLD_NEXT, "res_query");
    if (type == 33 /* T_SRV */) {
        h_errno = NO_DATA;
        return -1;
    }
    return orig_res_query ? orig_res_query(dname, class, type, answer, anslen) : -1;
}

int res_nsearch(res_state statp, const char *dname, int class, int type,
                unsigned char *answer, int anslen) {
    static int (*orig_res_nsearch)(res_state, const char *, int, int, unsigned char *, int) = NULL;
    if (!orig_res_nsearch) orig_res_nsearch = (int (*)(res_state, const char *, int, int, unsigned char *, int))dlsym(RTLD_NEXT, "res_nsearch");
    if (type == 33 /* T_SRV */) {
        h_errno = NO_DATA;
        return -1;
    }
    return orig_res_nsearch ? orig_res_nsearch(statp, dname, class, type, answer, anslen) : -1;
}

int res_search(const char *dname, int class, int type,
               unsigned char *answer, int anslen) {
    static int (*orig_res_search)(const char *, int, int, unsigned char *, int) = NULL;
    if (!orig_res_search) orig_res_search = (int (*)(const char *, int, int, unsigned char *, int))dlsym(RTLD_NEXT, "res_search");
    if (type == 33 /* T_SRV */) {
        h_errno = NO_DATA;
        return -1;
    }
    return orig_res_search ? orig_res_search(dname, class, type, answer, anslen) : -1;
}

// gethostbyname() and its kin. glibc reads /etc/resolv.conf and /etc/hosts from inside itself,
// where the hook does not reach: it reads Android's /etc (no resolv.conf there, so it asks
// 127.0.0.1, where nothing answers), and these failed for every name ("Host name lookup failure"
// from Python's socket.gethostbyname_ex(), getent hosts, Perl's and PHP's gethostbyname()). Where
// glibc finds nothing they answer from getaddrinfo() above, which knows Cortex's /etc/hosts and
// asks the network's DNS servers.
#define CX_HOSTENT_MAX_ADDRS 16

// Fills `ret` for `name` in the family `af` with buf as its storage. 0, ERANGE (buf too small), or
// ENOENT with *herr set (no address)
static int cx_fill_hostent(const char *name, int af, struct hostent *ret, char *buf, size_t buflen, int *herr) {
    if (!name || !ret || !buf || (af != AF_INET && af != AF_INET6)) {
        if (herr) *herr = HOST_NOT_FOUND;
        return ENOENT;
    }
    struct addrinfo hints, *res = NULL;
    memset(&hints, 0, sizeof(hints));
    hints.ai_family = af;
    hints.ai_socktype = SOCK_STREAM;
    hints.ai_flags = AI_CANONNAME;
    int gai = getaddrinfo(name, NULL, &hints, &res);
    if (gai != 0 || !res) {
        if (herr) *herr = gai == EAI_AGAIN ? TRY_AGAIN : HOST_NOT_FOUND;
        return ENOENT;
    }
    size_t alen = af == AF_INET ? 4 : 16;
    unsigned char addrs[CX_HOSTENT_MAX_ADDRS][16];
    int n = 0;
    for (struct addrinfo *ai = res; ai && n < CX_HOSTENT_MAX_ADDRS; ai = ai->ai_next) {
        if (ai->ai_family != af || !ai->ai_addr) continue;
        const void *src = af == AF_INET ? (const void *)&((struct sockaddr_in *)ai->ai_addr)->sin_addr
                                        : (const void *)&((struct sockaddr_in6 *)ai->ai_addr)->sin6_addr;
        int dup = 0;
        for (int i = 0; i < n; i++) {
            if (memcmp(addrs[i], src, alen) == 0) dup = 1;
        }
        if (!dup) memcpy(addrs[n++], src, alen);
    }
    const char *canon = (res->ai_canonname && res->ai_canonname[0]) ? res->ai_canonname : name;
    size_t canon_len = strlen(canon) + 1;
    // buf: the aliases (none) and address pointers, the addresses, the name
    size_t ptrs = sizeof(char *) * (size_t)(1 + n + 1);
    size_t pad = (sizeof(char *) - ((uintptr_t)buf % sizeof(char *))) % sizeof(char *);
    size_t need = pad + ptrs + alen * (size_t)n + canon_len;
    if (n == 0) {
        freeaddrinfo(res);
        if (herr) *herr = NO_DATA;
        return ENOENT;
    }
    if (buflen < need) {
        freeaddrinfo(res);
        if (herr) *herr = NETDB_INTERNAL;
        return ERANGE;
    }
    char **aliases = (char **)(void *)(buf + pad);
    char **list = aliases + 1;
    char *data = (char *)(list + n + 1);
    aliases[0] = NULL;
    for (int i = 0; i < n; i++) {
        memcpy(data + alen * (size_t)i, addrs[i], alen);
        list[i] = data + alen * (size_t)i;
    }
    list[n] = NULL;
    char *hname = data + alen * (size_t)n;
    memcpy(hname, canon, canon_len);
    freeaddrinfo(res);
    ret->h_name = hname;
    ret->h_aliases = aliases;
    ret->h_addrtype = af;
    ret->h_length = (int)alen;
    ret->h_addr_list = list;
    return 0;
}

static struct hostent *cx_static_hostent(const char *name, int af) {
    static __thread struct hostent he;
    static __thread char buf[sizeof(char *) * (CX_HOSTENT_MAX_ADDRS + 3) + 16 * CX_HOSTENT_MAX_ADDRS + 1100];
    int herr = HOST_NOT_FOUND;
    if (!name || strlen(name) > 1024 || cx_fill_hostent(name, af, &he, buf, sizeof(buf), &herr) != 0) return NULL;
    return &he;
}

struct hostent *gethostbyname(const char *name) {
    static struct hostent *(*orig_gethostbyname)(const char *) = NULL;
    if (!orig_gethostbyname) orig_gethostbyname = (struct hostent *(*)(const char *))dlsym(RTLD_NEXT, "gethostbyname");
    struct hostent *ret = orig_gethostbyname ? orig_gethostbyname(name) : NULL;
    if (ret || !name) return ret;
    int saved_herr = h_errno;
    ret = cx_static_hostent(name, AF_INET);
    if (!ret) h_errno = saved_herr;
    return ret;
}

struct hostent *gethostbyname2(const char *name, int af) {
    static struct hostent *(*orig_gethostbyname2)(const char *, int) = NULL;
    if (!orig_gethostbyname2) orig_gethostbyname2 = (struct hostent *(*)(const char *, int))dlsym(RTLD_NEXT, "gethostbyname2");
    struct hostent *ret = orig_gethostbyname2 ? orig_gethostbyname2(name, af) : NULL;
    if (ret || !name) return ret;
    int saved_herr = h_errno;
    ret = cx_static_hostent(name, af);
    if (!ret) h_errno = saved_herr;
    return ret;
}

int gethostbyname2_r(const char *name, int af, struct hostent *ret, char *buf, size_t buflen,
                     struct hostent **result, int *h_errnop) {
    static int (*orig)(const char *, int, struct hostent *, char *, size_t, struct hostent **, int *) = NULL;
    if (!orig) orig = (int (*)(const char *, int, struct hostent *, char *, size_t, struct hostent **, int *))dlsym(RTLD_NEXT, "gethostbyname2_r");
    int rc = orig ? orig(name, af, ret, buf, buflen, result, h_errnop) : ENOENT;
    if ((rc == 0 && result && *result) || rc == ERANGE || !name || !result) return rc;
    int herr = HOST_NOT_FOUND;
    int fill = cx_fill_hostent(name, af, ret, buf, buflen, &herr);
    if (fill == 0) {
        *result = ret;
        if (h_errnop) *h_errnop = 0;
        return 0;
    }
    if (fill == ERANGE) {
        *result = NULL;
        if (h_errnop) *h_errnop = NETDB_INTERNAL;
        errno = ERANGE;
        return ERANGE;
    }
    return rc;
}

int gethostbyname_r(const char *name, struct hostent *ret, char *buf, size_t buflen,
                    struct hostent **result, int *h_errnop) {
    static int (*orig)(const char *, struct hostent *, char *, size_t, struct hostent **, int *) = NULL;
    if (!orig) orig = (int (*)(const char *, struct hostent *, char *, size_t, struct hostent **, int *))dlsym(RTLD_NEXT, "gethostbyname_r");
    int rc = orig ? orig(name, ret, buf, buflen, result, h_errnop) : ENOENT;
    if ((rc == 0 && result && *result) || rc == ERANGE || !name || !result) return rc;
    int herr = HOST_NOT_FOUND;
    int fill = cx_fill_hostent(name, AF_INET, ret, buf, buflen, &herr);
    if (fill == 0) {
        *result = ret;
        if (h_errnop) *h_errnop = 0;
        return 0;
    }
    if (fill == ERANGE) {
        *result = NULL;
        if (h_errnop) *h_errnop = NETDB_INTERNAL;
        errno = ERANGE;
        return ERANGE;
    }
    return rc;
}

#endif /* !CORTEX_HOST_TEST */
