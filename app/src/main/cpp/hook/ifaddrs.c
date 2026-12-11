// Part of libcortex-hook.so, included by cortex-hook.c (one translation unit, so the
// parts share their static functions and are built with the same command as before).
//
// The network interfaces and their addresses: getifaddrs() and if_nameindex(). glibc asks the kernel
// for them over a netlink socket that it first bind()s and then asks for the links (RTM_GETLINK):
// Android 11 and newer refuse an app both ("Permission denied"). So Node's os.networkInterfaces()
// threw (and with it the development servers that print their addresses: Vite, webpack's, Next.js),
// Python's socket.if_nameindex(), `hostname -I` and Go's net.Interfaces() failed. What an app may
// still ask for, the way Android's own libc does: the addresses (RTM_GETADDR, without bind()) and,
// for each interface, its name, flags and index (ioctl). An interface's hardware address is not given
// to apps: its AF_PACKET entry has none, as on Android.

#ifndef CORTEX_HOST_TEST

#include <ifaddrs.h>
#include <sys/ioctl.h>
#include <net/if.h>
#include <linux/netlink.h>
#include <linux/rtnetlink.h>
#include <linux/if_packet.h>
#include <linux/if_link.h>

struct cx_ifaddr_rec {
    struct ifaddrs ifa;
    struct sockaddr_storage addr;
    struct sockaddr_storage mask;
    struct sockaddr_storage brd;
    struct rtnl_link_stats stats;
    char name[IF_NAMESIZE];
};

struct cx_addr_info {
    int family;
    int index;
    int prefix;
    int has_brd;
    unsigned char addr[16];
    unsigned char brd[16];
};

#define CX_IFADDR_MAX 256

// The addresses of all interfaces (RTM_GETADDR), at most max; their number, or -1
static int cx_netlink_addrs(struct cx_addr_info *out, int max) {
    int s = socket(AF_NETLINK, SOCK_RAW | SOCK_CLOEXEC, NETLINK_ROUTE);
    if (s < 0) return -1;
    struct {
        struct nlmsghdr h;
        struct ifaddrmsg m;
    } req;
    memset(&req, 0, sizeof(req));
    req.h.nlmsg_len = sizeof(req);
    req.h.nlmsg_type = RTM_GETADDR;
    req.h.nlmsg_flags = NLM_F_REQUEST | NLM_F_DUMP;
    req.h.nlmsg_seq = 1;
    req.m.ifa_family = AF_UNSPEC;
    if (send(s, &req, sizeof(req), 0) < 0) {
        int e = errno;
        close(s);
        errno = e;
        return -1;
    }
    int count = 0, done = 0, failed = 0;
    char *buf = malloc(32768);
    if (!buf) {
        close(s);
        errno = ENOMEM;
        return -1;
    }
    while (!done) {
        ssize_t n = recv(s, buf, 32768, 0);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) {
            failed = 1;
            break;
        }
        // The length left is a signed int, as NLMSG_OK expects it: NLMSG_NEXT takes it below zero
        // after a last message padded past the end, and as a size_t that was a huge length left,
        // and the loop read past the buffer
        int left = (int)n;
        for (struct nlmsghdr *h = (struct nlmsghdr *)buf; NLMSG_OK(h, left); h = NLMSG_NEXT(h, left)) {
            if (h->nlmsg_type == NLMSG_DONE) {
                done = 1;
                break;
            }
            if (h->nlmsg_type == NLMSG_ERROR) {
                struct nlmsgerr *e = (struct nlmsgerr *)NLMSG_DATA(h);
                if (h->nlmsg_len < NLMSG_LENGTH(sizeof(*e))) errno = EIO;
                else errno = e->error < 0 ? -e->error : EIO;
                failed = 1;
                done = 1;
                break;
            }
            if (h->nlmsg_type != RTM_NEWADDR || count >= max) continue;
            if (h->nlmsg_len < NLMSG_LENGTH(sizeof(struct ifaddrmsg))) continue;
            struct ifaddrmsg *m = (struct ifaddrmsg *)NLMSG_DATA(h);
            if (m->ifa_family != AF_INET && m->ifa_family != AF_INET6) continue;
            int alen = m->ifa_family == AF_INET ? 4 : 16;
            struct cx_addr_info *a = &out[count];
            memset(a, 0, sizeof(*a));
            a->family = m->ifa_family;
            a->index = (int)m->ifa_index;
            a->prefix = m->ifa_prefixlen;
            int have_local = 0, have_addr = 0;
            unsigned char local[16], address[16];
            int rlen = (int)IFA_PAYLOAD(h);
            for (struct rtattr *r = IFA_RTA(m); RTA_OK(r, rlen); r = RTA_NEXT(r, rlen)) {
                if ((int)RTA_PAYLOAD(r) < alen) continue;
                if (r->rta_type == IFA_LOCAL) {
                    memcpy(local, RTA_DATA(r), (size_t)alen);
                    have_local = 1;
                } else if (r->rta_type == IFA_ADDRESS) {
                    memcpy(address, RTA_DATA(r), (size_t)alen);
                    have_addr = 1;
                } else if (r->rta_type == IFA_BROADCAST && m->ifa_family == AF_INET) {
                    memcpy(a->brd, RTA_DATA(r), 4);
                    a->has_brd = 1;
                }
            }
            // IFA_LOCAL is the interface's own address (IFA_ADDRESS is the peer's on a point-to-point link)
            if (have_local) memcpy(a->addr, local, (size_t)alen);
            else if (have_addr) memcpy(a->addr, address, (size_t)alen);
            else continue;
            count++;
        }
    }
    free(buf);
    int e = errno;
    close(s);
    if (failed) {
        errno = e;
        return -1;
    }
    return count;
}

static void cx_fill_sockaddr(struct sockaddr_storage *ss, int family, const unsigned char *bytes, int index) {
    memset(ss, 0, sizeof(*ss));
    if (family == AF_INET) {
        struct sockaddr_in *sin = (struct sockaddr_in *)ss;
        sin->sin_family = AF_INET;
        memcpy(&sin->sin_addr, bytes, 4);
    } else {
        struct sockaddr_in6 *sin6 = (struct sockaddr_in6 *)ss;
        sin6->sin6_family = AF_INET6;
        memcpy(&sin6->sin6_addr, bytes, 16);
        // link-local addresses name their interface, as glibc's do
        if (bytes[0] == 0xfe && (bytes[1] & 0xc0) == 0x80) sin6->sin6_scope_id = (uint32_t)index;
    }
}

static void cx_fill_mask(struct sockaddr_storage *ss, int family, int prefix) {
    unsigned char m[16];
    int len = family == AF_INET ? 4 : 16;
    memset(m, 0, sizeof(m));
    for (int i = 0; i < len; i++) {
        int bits = prefix - i * 8;
        m[i] = bits >= 8 ? 0xff : (bits <= 0 ? 0 : (unsigned char)(0xff << (8 - bits)));
    }
    cx_fill_sockaddr(ss, family, m, 0);
}

// Name and flags of the interface with this index; 0, or -1
static int cx_if_name_flags(int sock, int index, char *name, unsigned int *flags) {
    struct ifreq r;
    memset(&r, 0, sizeof(r));
    r.ifr_ifindex = index;
    if (ioctl(sock, SIOCGIFNAME, &r) != 0) return -1;
    memcpy(name, r.ifr_name, IF_NAMESIZE);
    name[IF_NAMESIZE - 1] = '\0';
    *flags = 0;
    if (ioctl(sock, SIOCGIFFLAGS, &r) == 0) *flags = (unsigned short)r.ifr_flags;
    return 0;
}

// The interfaces that have an address, in the order of their first one (glibc lists by index)
static int cx_collect_indexes(const struct cx_addr_info *addrs, int n, int *idx, int max) {
    int k = 0;
    for (int i = 0; i < n; i++) {
        int seen = 0;
        for (int j = 0; j < k; j++) {
            if (idx[j] == addrs[i].index) seen = 1;
        }
        if (!seen && k < max) idx[k++] = addrs[i].index;
    }
    // sorted by index
    for (int i = 1; i < k; i++) {
        int v = idx[i], j = i - 1;
        while (j >= 0 && idx[j] > v) {
            idx[j + 1] = idx[j];
            j--;
        }
        idx[j + 1] = v;
    }
    return k;
}

static int cortex_getifaddrs_fallback(struct ifaddrs **ifap) {
    struct cx_addr_info *addrs = malloc(sizeof(struct cx_addr_info) * CX_IFADDR_MAX);
    if (!addrs) {
        errno = ENOMEM;
        return -1;
    }
    int n = cx_netlink_addrs(addrs, CX_IFADDR_MAX);
    if (n < 0) {
        int e = errno;
        free(addrs);
        errno = e;
        return -1;
    }
    int idx[CX_IFADDR_MAX];
    int nif = cx_collect_indexes(addrs, n, idx, CX_IFADDR_MAX);
    int sock = socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0);
    // One block, the entries first, as glibc's: its own freeifaddrs() frees it
    size_t total = (size_t)(nif + n);
    struct cx_ifaddr_rec *recs = calloc(total ? total : 1, sizeof(struct cx_ifaddr_rec));
    if (!recs) {
        if (sock >= 0) close(sock);
        free(addrs);
        errno = ENOMEM;
        return -1;
    }
    size_t used = 0;
    // AF_PACKET: one per interface (glibc's come first), then the addresses
    for (int i = 0; i < nif; i++) {
        struct cx_ifaddr_rec *r = &recs[used];
        unsigned int flags = 0;
        if (sock < 0 || cx_if_name_flags(sock, idx[i], r->name, &flags) != 0) {
            snprintf(r->name, sizeof(r->name), "if%d", idx[i]);
        }
        struct sockaddr_ll *ll = (struct sockaddr_ll *)&r->addr;
        ll->sll_family = AF_PACKET;
        ll->sll_ifindex = idx[i];
        ll->sll_hatype = (flags & IFF_LOOPBACK) ? 772 /* ARPHRD_LOOPBACK */ : 1 /* ARPHRD_ETHER */;
        ll->sll_halen = 6;
        r->ifa.ifa_name = r->name;
        r->ifa.ifa_flags = flags;
        r->ifa.ifa_addr = (struct sockaddr *)&r->addr;
        r->ifa.ifa_data = &r->stats;
        used++;
    }
    for (int i = 0; i < n; i++) {
        struct cx_ifaddr_rec *r = &recs[used];
        const struct cx_addr_info *a = &addrs[i];
        const char *name = NULL;
        unsigned int flags = 0;
        for (int j = 0; j < nif; j++) {
            if (idx[j] == a->index) {
                name = recs[j].name;
                flags = recs[j].ifa.ifa_flags;
            }
        }
        snprintf(r->name, sizeof(r->name), "%s", name ? name : "?");
        cx_fill_sockaddr(&r->addr, a->family, a->addr, a->index);
        cx_fill_mask(&r->mask, a->family, a->prefix);
        r->ifa.ifa_name = r->name;
        r->ifa.ifa_flags = flags;
        r->ifa.ifa_addr = (struct sockaddr *)&r->addr;
        r->ifa.ifa_netmask = (struct sockaddr *)&r->mask;
        if (a->has_brd && (flags & IFF_BROADCAST)) {
            cx_fill_sockaddr(&r->brd, a->family, a->brd, a->index);
            r->ifa.ifa_broadaddr = (struct sockaddr *)&r->brd;
        }
        used++;
    }
    for (size_t i = 0; i + 1 < used; i++) recs[i].ifa.ifa_next = &recs[i + 1].ifa;
    if (sock >= 0) close(sock);
    free(addrs);
    if (used == 0) {
        free(recs);
        *ifap = NULL;
        return 0;
    }
    *ifap = &recs[0].ifa;
    return 0;
}

int getifaddrs(struct ifaddrs **ifap) {
    static int (*orig)(struct ifaddrs **) = NULL;
    if (!orig) orig = (int (*)(struct ifaddrs **))dlsym(RTLD_NEXT, "getifaddrs");
    if (!ifap) {
        errno = EFAULT;
        return -1;
    }
    int saved = errno;
    if (orig && orig(ifap) == 0) return 0;
    int e = errno;
    if (e != EACCES && e != EPERM && orig) return -1;
    if (cortex_getifaddrs_fallback(ifap) != 0) {
        errno = e;
        return -1;
    }
    errno = saved;
    return 0;
}

struct if_nameindex *if_nameindex(void) {
    static struct if_nameindex *(*orig)(void) = NULL;
    if (!orig) orig = (struct if_nameindex *(*)(void))dlsym(RTLD_NEXT, "if_nameindex");
    int saved = errno;
    struct if_nameindex *res = orig ? orig() : NULL;
    if (res) return res;
    int e = errno;
    if (e != EACCES && e != EPERM && orig) return NULL;
    // The interfaces with an address (an app is not told of the others), as glibc builds the list:
    // each name malloc()ed, the array ended by {0, NULL}; its if_freenameindex() frees them
    struct cx_addr_info *addrs = malloc(sizeof(struct cx_addr_info) * CX_IFADDR_MAX);
    if (!addrs) {
        errno = ENOMEM;
        return NULL;
    }
    int n = cx_netlink_addrs(addrs, CX_IFADDR_MAX);
    if (n < 0) {
        free(addrs);
        errno = e;
        return NULL;
    }
    int idx[CX_IFADDR_MAX];
    int nif = cx_collect_indexes(addrs, n, idx, CX_IFADDR_MAX);
    free(addrs);
    res = calloc((size_t)nif + 1, sizeof(struct if_nameindex));
    int sock = socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0);
    if (!res || sock < 0) {
        free(res);
        if (sock >= 0) close(sock);
        errno = ENOBUFS;
        return NULL;
    }
    int k = 0;
    for (int i = 0; i < nif; i++) {
        char name[IF_NAMESIZE];
        unsigned int flags;
        if (cx_if_name_flags(sock, idx[i], name, &flags) != 0) continue;
        res[k].if_index = (unsigned int)idx[i];
        res[k].if_name = strdup(name);
        if (!res[k].if_name) {
            res[k].if_index = 0;
            for (int j = 0; j < k; j++) free(res[j].if_name);
            free(res);
            close(sock);
            errno = ENOBUFS;
            return NULL;
        }
        k++;
    }
    close(sock);
    errno = saved;
    return res;
}

#endif /* !CORTEX_HOST_TEST */
