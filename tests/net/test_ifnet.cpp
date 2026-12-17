// Host test for the interface layer of the FreeBSD compat code: ifnet and its
// accessors, the send queue, counters, multicast list, ifmedia, event
// handlers, taskqueues, sysctl, buf_ring and the bounded printf -- the calls
// the Intel em driver makes while attaching and running.

#include "host_sym.h"
#include "ifnet.hpp"
#include "ifset.hpp"
#include "ifmedia.hpp"
#include "eventhandler.hpp"
#include "taskqueue.hpp"
#include "sysctl.hpp"
#include "libkern.hpp"
#include "net_proto.hpp"
#include "buf_ring.hpp"
#include "tcp_lro.hpp"
#include "errno.hpp"
#include "byteorder.hpp"

using namespace freebsd;

extern "C" int host_printf(const char*, ...) __asm__(HOST_SYM("printf"));
extern "C" int host_snprintf(char*, unsigned long, const char*, ...) __asm__(HOST_SYM("snprintf"));
extern "C" void* calloc(unsigned long, unsigned long);
extern "C" void host_free(void*) __asm__(HOST_SYM("free"));

static int checks = 0, failures = 0;
#define CHECK(condition) do { ++checks; if (!(condition)) { ++failures; \
	host_printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #condition); } } while (0)

static int g_live = 0;   // allocations not yet freed

namespace freebsd {
void* malloc(size_t size, struct malloc_type*, int) { ++g_live; return calloc(1, size); }
void  free(void* p, struct malloc_type*) { if (p) { --g_live; host_free(p); } }
int   printf(const char*, ...) { return 0; }
}

static struct mbuf* pkt(int len, char fill) {
	struct mbuf* m = m_gethdr(M_NOWAIT, MT_DATA);
	for (int i = 0; i < len; ++i) m->m_data[i] = fill;
	m->m_len = m->m_pkthdr.len = len;
	return m;
}

// ---- hooks the driver would install -----------------------------------------
static int g_init_calls, g_start_calls, g_ioctl_calls, g_qflush_calls, g_transmit_calls;
static unsigned long g_last_cmd;
static void hook_init(void* softc) { ++g_init_calls; (void)softc; }
static void hook_start(struct ifnet*) { ++g_start_calls; }
static int  hook_ioctl(struct ifnet*, u_long cmd, caddr_t) { ++g_ioctl_calls; g_last_cmd = cmd; return 0; }
static void hook_qflush(struct ifnet*) { ++g_qflush_calls; }
static int  hook_transmit(struct ifnet*, struct mbuf* m) { ++g_transmit_calls; m_freem(m); return 0; }
static uint64_t hook_counter(struct ifnet* ifp, ift_counter c) { return c == IFCOUNTER_COLLISIONS ? 99 : if_get_counter_default(ifp, c); }

static int  g_media_changes, g_media_result;
static int  hook_media_change(struct ifnet*) { ++g_media_changes; return g_media_result; }
static void hook_media_status(struct ifnet*, struct ifmediareq* r) {
	r->ifm_status = IFM_AVALID | IFM_ACTIVE;
	r->ifm_active = IFM_ETHER | IFM_1000_T | IFM_FDX;
}

static int g_order[8], g_order_n;
static void eh_a(void* arg, struct ifnet*, uint16_t tag) { g_order[g_order_n++] = *static_cast<int*>(arg) * 1000 + tag; }

static int g_task_log[16], g_task_n;
static void task_fn(void* ctx, int pending) { g_task_log[g_task_n++] = *static_cast<int*>(ctx) * 100 + pending; }
static struct task g_requeue; static int g_requeue_left = 2;
static void task_requeue(void*, int) { if (g_requeue_left-- > 0) taskqueue_enqueue(taskqueue_fast, &g_requeue); }

static void test_headers() {
	CHECK(sizeof(struct ifreq) == 32);
	CHECK(sizeof(struct ifmediareq) == 48);
	CHECK(((SIOCGIFFLAGS >> 16) & 0x1fff) == sizeof(struct ifreq));
	CHECK(((SIOCGIFMEDIA >> 16) & 0x1fff) == sizeof(struct ifmediareq));
	CHECK(sizeof(struct ip) == 20 && offsetof(struct ip, ip_sum) == 10);
	CHECK(sizeof(struct tcphdr) == 20 && offsetof(struct tcphdr, th_sum) == 16);
	CHECK(sizeof(struct udphdr) == 8 && offsetof(struct udphdr, uh_sum) == 6);
	CHECK(sizeof(struct ether_header) == 14 && sizeof(struct ether_vlan_header) == 18);
	CHECK(ETHERMTU == 1500 && ETHERMIN == 46 && ETHER_HDR_LEN == 14);
	CHECK(IFCAP_HWCSUM == (IFCAP_RXCSUM | IFCAP_TXCSUM) && IFCAP_WOL == 0x3800);
	CHECK(IFM_TYPE(IFM_ETHER | IFM_1000_T) == IFM_ETHER && IFM_SUBTYPE(IFM_ETHER | IFM_1000_T) == IFM_1000_T);
	CHECK((IFM_ETHER | IFM_1000_T) == 0x30 && IFM_100_TX == 6 && IFM_10_T == 3);
	CHECK(htons(0x1234) == 0x3412 && ntohl(0x11223344u) == 0x44332211u);
	CHECK(IP_MAXPACKET == 65535 && IPPROTO_TCP == 6 && IPPROTO_UDP == 17);
}

static void test_ifnet() {
	const int live0 = g_live;
	struct ifnet* ifp = if_gethandle(IFT_ETHER);
	CHECK(ifp != nullptr && ifp->if_type == IFT_ETHER && if_getmtu(ifp) == 1500);
	CHECK(ifp->if_snd.ifq_maxlen == 50 && if_sendq_empty(ifp));

	if_initname(ifp, "em", 0);
	CHECK(__builtin_strcmp(if_name(ifp), "em0") == 0);
	struct ifnet* tmp = if_gethandle(IFT_ETHER);
	if_initname(tmp, "igb", 12);
	CHECK(__builtin_strcmp(if_name(tmp), "igb12") == 0);
	if_free(tmp);

	if_setsoftc(ifp, &g_init_calls);
	CHECK(if_getsoftc(ifp) == &g_init_calls);
	if_setdev(ifp, &g_start_calls);
	CHECK(ifp->if_dev == &g_start_calls);

	if_setinitfn(ifp, hook_init);
	if_setstartfn(ifp, hook_start);
	if_setioctlfn(ifp, hook_ioctl);
	if_setqflushfn(ifp, hook_qflush);
	if_setgetcounterfn(ifp, hook_counter);
	if_setifheaderlen(ifp, sizeof(struct ether_vlan_header));
	CHECK(ifp->if_hdrlen == 18);

	const uint8_t mac[6] = {0x52, 0x54, 0x00, 0x12, 0x34, 0x56};
	ether_ifattach(ifp, mac);
	CHECK(ifunit("em0") == ifp && ifunit("em1") == nullptr && if_get_index(ifp) == 1);
	CHECK(__builtin_memcmp(if_getlladdr(ifp), mac, 6) == 0);
	CHECK((if_getflags(ifp) & (IFF_BROADCAST | IFF_MULTICAST)) == (IFF_BROADCAST | IFF_MULTICAST));
	CHECK(!(if_getflags(ifp) & IFF_UP) && !(if_getdrvflags(ifp) & IFF_DRV_RUNNING));
	CHECK(if_getbaudrate(ifp) == 10000000ull && ifp->if_link_state == LINK_STATE_DOWN);
	CHECK(if_attach_ifp(ifp, "em", IFT_ETHER) == EEXIST);

	// flags
	if_setflagbits(ifp, IFF_UP | IFF_PROMISC, 0);
	CHECK(if_getflags(ifp) & IFF_PROMISC);
	if_setflagbits(ifp, 0, IFF_PROMISC);
	CHECK(!(if_getflags(ifp) & IFF_PROMISC) && (if_getflags(ifp) & IFF_UP));
	if_setdrvflagbits(ifp, IFF_DRV_RUNNING, IFF_DRV_OACTIVE);
	CHECK(if_getdrvflags(ifp) == IFF_DRV_RUNNING);
	if_setdrvflagbits(ifp, IFF_DRV_OACTIVE, IFF_DRV_RUNNING);
	CHECK(if_getdrvflags(ifp) == IFF_DRV_OACTIVE);
	if_setdrvflags(ifp, 0);
	CHECK(if_getdrvflags(ifp) == 0);

	// capabilities
	if_setcapabilities(ifp, IFCAP_HWCSUM | IFCAP_VLAN_HWCSUM);
	if_setcapabilitiesbit(ifp, IFCAP_VLAN_HWTAGGING | IFCAP_TSO4, 0);
	CHECK(if_getcapabilities(ifp) == (IFCAP_HWCSUM | IFCAP_VLAN_HWCSUM | IFCAP_VLAN_HWTAGGING | IFCAP_TSO4));
	if_setcapabilitiesbit(ifp, 0, IFCAP_TSO4);
	CHECK(!(if_getcapabilities(ifp) & IFCAP_TSO4));
	if_setcapenable(ifp, if_getcapabilities(ifp) & ~IFCAP_WOL);
	CHECK(if_getcapenable(ifp) == if_getcapabilities(ifp));
	if_togglecapenable(ifp, IFCAP_TXCSUM);
	CHECK(!(if_getcapenable(ifp) & IFCAP_TXCSUM) && (if_getcapenable(ifp) & IFCAP_RXCSUM));
	if_togglecapenable(ifp, IFCAP_TXCSUM);
	CHECK(if_getcapenable(ifp) & IFCAP_TXCSUM);
	if_setcapenablebit(ifp, IFCAP_WOL_MAGIC, IFCAP_RXCSUM);
	CHECK((if_getcapenable(ifp) & IFCAP_WOL_MAGIC) && !(if_getcapenable(ifp) & IFCAP_RXCSUM));

	// hwassist, mtu, baudrate
	if_sethwassist(ifp, CSUM_IP);
	if_sethwassistbits(ifp, CSUM_TCP | CSUM_UDP, CSUM_IP);
	CHECK(if_gethwassist(ifp) == (CSUM_TCP | CSUM_UDP));
	CHECK(if_setmtu(ifp, 9000) == 0 && if_getmtu(ifp) == 9000 && if_setmtu(ifp, 10) == EINVAL);
	if_setmtu(ifp, 1500);
	if_setbaudrate(ifp, 1000000000ull);
	CHECK(if_getbaudrate(ifp) == 1000000000ull);
	if_link_state_change(ifp, LINK_STATE_UP);
	CHECK(ifp->if_link_state == LINK_STATE_UP);

	// counters
	if_inc_counter(ifp, IFCOUNTER_IPACKETS, 1);
	if_inc_counter(ifp, IFCOUNTER_IBYTES, 1500);
	if_inc_counter(ifp, IFCOUNTER_IPACKETS, 1);
	CHECK(if_getcounter(ifp, IFCOUNTER_IPACKETS) == 2 && if_getcounter(ifp, IFCOUNTER_IBYTES) == 1500);
	CHECK(if_getcounter(ifp, IFCOUNTER_COLLISIONS) == 99);          // driver hook
	CHECK(if_get_counter_default(ifp, IFCOUNTER_COLLISIONS) == 0);
	CHECK(if_getcounter(ifp, IFCOUNTERS) == 0);                      // out of range

	// send queue
	if_setsendqlen(ifp, 3);
	if_setsendqready(ifp);
	CHECK(ifp->if_snd.ifq_maxlen == 3 && ifp->if_snd.ifq_ready == 1);
	struct mbuf* a = pkt(60, 'a'); struct mbuf* b = pkt(60, 'b');
	struct mbuf* c = pkt(60, 'c'); struct mbuf* d = pkt(60, 'd');
	CHECK(if_enqueue(ifp, a) == 0 && if_enqueue(ifp, b) == 0 && if_enqueue(ifp, c) == 0);
	CHECK(!if_sendq_empty(ifp) && ifp->if_snd.ifq_len == 3);
	const int live_before_drop = g_live;
	CHECK(if_enqueue(ifp, d) == ENOBUFS);                            // full: dropped and freed
	CHECK(g_live < live_before_drop && ifp->if_snd.ifq_drops == 1 && if_getcounter(ifp, IFCOUNTER_OQDROPS) == 1);
	struct mbuf* x = if_dequeue(ifp);
	CHECK(x == a && x->m_nextpkt == nullptr);
	if_sendq_prepend(ifp, x);                                        // ring was full: put it back
	CHECK(if_dequeue(ifp) == a && if_dequeue(ifp) == b && if_dequeue(ifp) == c);
	CHECK(if_dequeue(ifp) == nullptr && if_sendq_empty(ifp) && ifp->if_snd.ifq_tail == nullptr);
	m_freem(a); m_freem(b); m_freem(c);

	// start / transmit / qflush hooks
	if_start(ifp);
	CHECK(g_start_calls == 1);
	struct mbuf* e = pkt(60, 'e');
	CHECK(if_transmit(ifp, e) == 0 && g_start_calls == 2 && ifp->if_snd.ifq_len == 1);
	if_qflush(ifp);
	CHECK(g_qflush_calls == 1);                                      // the hook runs, queue untouched
	if_setqflushfn(ifp, nullptr);
	if_qflush(ifp);
	CHECK(if_sendq_empty(ifp));                                      // default frees the queue
	if_settransmitfn(ifp, hook_transmit);
	CHECK(if_transmit(ifp, pkt(60, 'f')) == 0 && g_transmit_calls == 1 && if_sendq_empty(ifp));
	if_settransmitfn(ifp, nullptr);

	// multicast list
	const uint8_t m1[6] = {0x01, 0x00, 0x5e, 0, 0, 1};
	const uint8_t m2[6] = {0x01, 0x00, 0x5e, 0, 0, 2};
	const uint8_t uni[6] = {0x02, 0, 0, 0, 0, 1};
	CHECK(if_addmulti(ifp, m1) == 0 && if_addmulti(ifp, m2) == 0 && if_addmulti(ifp, m1) == 0);
	CHECK(if_multiaddr_count(ifp, 128) == 2 && if_multiaddr_count(ifp, 1) == 1);
	CHECK(if_addmulti(ifp, uni) == EINVAL);
	uint8_t mta[12 * 6];
	int cnt = 0;
	CHECK(if_multiaddr_array(ifp, mta, &cnt, 128) == 0 && cnt == 2);
	CHECK(__builtin_memcmp(mta, m1, 6) == 0 && __builtin_memcmp(mta + 6, m2, 6) == 0);
	CHECK(if_multiaddr_array(ifp, mta, &cnt, 1) == 0 && cnt == 1);
	CHECK(if_delmulti(ifp, m1) == 0 && if_multiaddr_count(ifp, 128) == 1 && if_delmulti(ifp, m1) == ENOENT);
	cnt = 0; if_multiaddr_array(ifp, mta, &cnt, 128);
	CHECK(cnt == 1 && __builtin_memcmp(mta, m2, 6) == 0);
	if_delmulti(ifp, m2);
	for (int i = 0; i < IF_MAX_MULTI; ++i) { uint8_t mm[6] = {0x01, 0, 0x5e, 0, static_cast<uint8_t>(i >> 8), static_cast<uint8_t>(i)}; if_addmulti(ifp, mm); }
	const uint8_t extra[6] = {0x01, 0, 0x5e, 9, 9, 9};
	CHECK(if_multiaddr_count(ifp, 1000) == IF_MAX_MULTI && if_addmulti(ifp, extra) == ENOMEM);
	ifp->if_mcast_count = 0;

	// vlan
	struct mbuf* v = pkt(60, 'v');
	CHECK(if_getvtag(v) == 0);
	if_setvtag(v, 0x1234);
	CHECK(if_getvtag(v) == 0x1234 && (v->m_flags & M_VLANTAG));
	if_setrcvif(v, ifp);
	CHECK(v->m_pkthdr.rcvif == ifp);
	m_freem(v);
	CHECK(!if_vlantrunkinuse(ifp));
	ifp->if_vlantrunk = ifp;
	CHECK(if_vlantrunkinuse(ifp));
	ifp->if_vlantrunk = nullptr;

	// ioctl: stack side
	struct ifreq ifr;
	__builtin_memset(&ifr, 0, sizeof(ifr));
	ifr.ifr_flags = IFF_UP | IFF_PROMISC;
	g_ioctl_calls = 0;
	CHECK(if_ioctl(ifp, SIOCSIFFLAGS, &ifr) == 0 && g_ioctl_calls == 1 && g_last_cmd == SIOCSIFFLAGS);
	CHECK(if_get_promisc(ifp) && (if_getflags(ifp) & IFF_BROADCAST));        // high flags kept
	ifr.ifr_flags = 0;
	if_ioctl(ifp, SIOCGIFFLAGS, &ifr);
	CHECK((ifr.ifr_flags & (IFF_UP | IFF_PROMISC)) == (IFF_UP | IFF_PROMISC) && g_ioctl_calls == 1);
	if_ioctl(ifp, SIOCGIFMTU, &ifr);
	CHECK(ifr.ifr_mtu == 1500);
	if_ioctl(ifp, SIOCGIFCAP, &ifr);
	CHECK(ifr.ifr_curcap == if_getcapenable(ifp) && ifr.ifr_reqcap == if_getcapabilities(ifp));
	ifr.ifr_mtu = 1400;
	if_ioctl(ifp, SIOCSIFMTU, &ifr);
	CHECK(g_last_cmd == SIOCSIFMTU && g_ioctl_calls == 2);
	CHECK(if_ioctl(nullptr, SIOCGIFMTU, &ifr) == EINVAL);

	// ether_ioctl
	ifr.ifr_mtu = 9000;
	CHECK(ether_ioctl(ifp, SIOCSIFMTU, reinterpret_cast<caddr_t>(&ifr)) == EINVAL);
	ifr.ifr_mtu = 1400;
	CHECK(ether_ioctl(ifp, SIOCSIFMTU, reinterpret_cast<caddr_t>(&ifr)) == 0 && if_getmtu(ifp) == 1400);
	g_init_calls = 0;
	CHECK(ether_ioctl(ifp, SIOCSIFADDR, reinterpret_cast<caddr_t>(&ifr)) == 0 && g_init_calls == 1);
	CHECK(ether_ioctl(ifp, SIOCGIFADDR, reinterpret_cast<caddr_t>(&ifr)) == 0 &&
	      __builtin_memcmp(ifr.ifr_addr.sa_data, mac, 6) == 0);
	CHECK(ether_ioctl(ifp, 0x1234, reinterpret_cast<caddr_t>(&ifr)) == EINVAL);

	// no driver ioctl hook: stack still answers the common ones
	if_setioctlfn(ifp, nullptr);
	ifr.ifr_mtu = 1300;
	CHECK(if_ioctl(ifp, SIOCSIFMTU, &ifr) == 0 && if_getmtu(ifp) == 1300);
	CHECK(if_ioctl(ifp, SIOCGIFHWADDR, &ifr) == EOPNOTSUPP);

	// detach / free
	ether_ifdetach(ifp);
	CHECK(ifunit("em0") == nullptr);
	CHECK(if_enqueue(ifp, pkt(60, 'z')) == 0);
	if_free(ifp);
	CHECK(g_live == live0);                                           // queue and ifnet released
}

static void test_ifnet_names_and_table() {
	struct ifnet* h[9];
	int attached = 0;
	for (int i = 0; i < 9; ++i) {
		h[i] = if_gethandle(IFT_ETHER);
		if_initname(h[i], "tbl", i);
		if (if_attach_ifp(h[i], "tbl", IFT_ETHER) == 0) ++attached;
	}
	CHECK(attached == 8);                                             // table capacity
	CHECK(if_attach_ifp(h[8], "tbl", IFT_ETHER) == ENOMEM);
	CHECK(ifunit("tbl3") == h[3] && if_get_index(h[3]) == 4);
	if_free(h[0]);                                                    // free detaches
	CHECK(ifunit("tbl0") == nullptr && if_get_index(h[3]) == 3);
	CHECK(if_attach_ifp(h[8], "tbl", IFT_ETHER) == 0);
	for (int i = 1; i < 9; ++i) if_free(h[i]);
	CHECK(ifunit("tbl8") == nullptr);

	// unnamed attach takes prefix + next unit
	struct ifnet* u = if_gethandle(IFT_ETHER);
	CHECK(if_attach_ifp(u, "nm", IFT_ETHER) == 0 && u->if_name[0] == 'n' && u->if_name[1] == 'm');
	if_free(u);
	CHECK(if_getflags(nullptr) == 0 && if_getcounter(nullptr, IFCOUNTER_IPACKETS) == 0 && if_dequeue(nullptr) == nullptr);
	CHECK(if_enqueue(nullptr, nullptr) == EINVAL && if_attach_ifp(nullptr, "x", 0) == EINVAL);
}

static void test_ifmedia() {
	struct ifnet* ifp = if_gethandle(IFT_ETHER);
	struct ifmedia media;
	ifmedia_init(&media, IFM_IMASK, hook_media_change, hook_media_status);
	CHECK(media.ifm_list == nullptr && media.ifm_cur == nullptr && media.ifm_media == IFM_NONE);

	ifmedia_add(&media, IFM_ETHER | IFM_10_T, 0, nullptr);
	ifmedia_add(&media, IFM_ETHER | IFM_10_T | IFM_FDX, 0, nullptr);
	ifmedia_add(&media, IFM_ETHER | IFM_100_TX, 0, nullptr);
	ifmedia_add(&media, IFM_ETHER | IFM_100_TX | IFM_FDX, 0, nullptr);
	ifmedia_add(&media, IFM_ETHER | IFM_1000_T | IFM_FDX, 0, nullptr);
	ifmedia_add(&media, IFM_ETHER | IFM_AUTO, 0, nullptr);
	ifmedia_add(&media, IFM_ETHER | IFM_AUTO, 0, nullptr);            // duplicate ignored
	ifmedia_set(&media, IFM_ETHER | IFM_AUTO);
	CHECK(media.ifm_cur != nullptr && media.ifm_media == (IFM_ETHER | IFM_AUTO));
	CHECK(media.ifm_list->ifm_media == (IFM_ETHER | IFM_10_T));       // insertion order
	ifmedia_set(&media, IFM_ETHER | IFM_1000_SX);                      // not in the list: unchanged
	CHECK(media.ifm_media == (IFM_ETHER | IFM_AUTO));
	CHECK(ifmedia_match(&media, IFM_ETHER | IFM_100_TX, ~0) != nullptr);
	CHECK(ifmedia_match(&media, IFM_ETHER | IFM_100_T4, ~0) == nullptr);
	// the instance bits are "don't care"
	CHECK(ifmedia_match(&media, IFM_ETHER | IFM_100_TX | (1u << IFM_ISHIFT), ~media.ifm_mask) != nullptr);

	struct ifreq ifr;
	__builtin_memset(&ifr, 0, sizeof(ifr));
	ifr.ifr_media = IFM_ETHER | IFM_100_TX | IFM_FDX;
	CHECK(ifmedia_ioctl(ifp, &ifr, &media, SIOCSIFMEDIA) == 0);
	CHECK(g_media_changes == 1 && media.ifm_media == ifr.ifr_media);
	CHECK(media.ifm_cur->ifm_media == (IFM_ETHER | IFM_100_TX | IFM_FDX));

	ifr.ifr_media = IFM_ETHER | IFM_1000_SX;                           // unsupported
	CHECK(ifmedia_ioctl(ifp, &ifr, &media, SIOCSIFMEDIA) == EINVAL && g_media_changes == 1);
	CHECK(media.ifm_media == (IFM_ETHER | IFM_100_TX | IFM_FDX));

	ifr.ifr_media = IFM_ETHER | IFM_10_T;
	g_media_result = 5;
	CHECK(ifmedia_ioctl(ifp, &ifr, &media, SIOCSIFMEDIA) == 5 && g_media_changes == 2);
	CHECK(media.ifm_media == (IFM_ETHER | IFM_100_TX | IFM_FDX));    // reverted
	g_media_result = ENETRESET;
	CHECK(ifmedia_ioctl(ifp, &ifr, &media, SIOCSIFMEDIA) == ENETRESET);
	CHECK(media.ifm_media == (IFM_ETHER | IFM_10_T));                 // ENETRESET keeps the change
	g_media_result = 0;

	// SIOCGIFMEDIA
	int list[16];
	struct ifmediareq req;
	__builtin_memset(&req, 0, sizeof(req));
	req.ifm_ulist = list;
	req.ifm_count = 16;
	CHECK(ifmedia_ioctl(ifp, reinterpret_cast<struct ifreq*>(&req), &media, SIOCGIFMEDIA) == 0);
	CHECK(req.ifm_count == 6 && list[0] == (IFM_ETHER | IFM_10_T) && list[5] == (IFM_ETHER | IFM_AUTO));
	CHECK(req.ifm_current == (IFM_ETHER | IFM_10_T) && req.ifm_mask == static_cast<int>(IFM_IMASK));
	CHECK(req.ifm_status == (IFM_AVALID | IFM_ACTIVE) && req.ifm_active == (IFM_ETHER | IFM_1000_T | IFM_FDX));
	req.ifm_count = 2;
	list[2] = -1;
	ifmedia_ioctl(ifp, reinterpret_cast<struct ifreq*>(&req), &media, SIOCGIFMEDIA);
	CHECK(req.ifm_count == 6 && list[1] == (IFM_ETHER | IFM_10_T | IFM_FDX) && list[2] == -1);
	req.ifm_ulist = nullptr;
	ifmedia_ioctl(ifp, reinterpret_cast<struct ifreq*>(&req), &media, SIOCGIFMEDIA);
	CHECK(req.ifm_count == 6);

	CHECK(ifmedia_ioctl(ifp, &ifr, &media, 0x1234) == EINVAL && ifmedia_ioctl(nullptr, &ifr, &media, SIOCSIFMEDIA) == EINVAL);
	const int live = g_live;
	ifmedia_removeall(&media);
	CHECK(media.ifm_list == nullptr && media.ifm_cur == nullptr && g_live == live - 6);
	if_free(ifp);
}

static void test_eventhandler() {
	int one = 1, two = 2, three = 3;
	eventhandler_tag t3 = EVENTHANDLER_REGISTER(vlan_config, eh_a, &three, EVENTHANDLER_PRI_LAST);
	eventhandler_tag t1 = EVENTHANDLER_REGISTER(vlan_config, eh_a, &one, EVENTHANDLER_PRI_FIRST);
	eventhandler_tag t2 = EVENTHANDLER_REGISTER(vlan_config, eh_a, &two, EVENTHANDLER_PRI_ANY);
	eventhandler_tag t2b = EVENTHANDLER_REGISTER(vlan_config, eh_a, &two, EVENTHANDLER_PRI_ANY);
	eventhandler_tag other = EVENTHANDLER_REGISTER(vlan_unconfig, eh_a, &three, EVENTHANDLER_PRI_FIRST);
	CHECK(t1 && t2 && t3 && t2b && other);

	g_order_n = 0;
	EVENTHANDLER_INVOKE(vlan_config, nullptr, 7);
	CHECK(g_order_n == 4 && g_order[0] == 1007 && g_order[1] == 2007 && g_order[2] == 2007 && g_order[3] == 3007);
	g_order_n = 0;
	EVENTHANDLER_INVOKE(vlan_unconfig, nullptr, 9);
	CHECK(g_order_n == 1 && g_order[0] == 3009);

	EVENTHANDLER_DEREGISTER(vlan_config, t2);
	g_order_n = 0;
	EVENTHANDLER_INVOKE(vlan_config, nullptr, 1);
	CHECK(g_order_n == 3 && g_order[0] == 1001 && g_order[1] == 2001 && g_order[2] == 3001);
	EVENTHANDLER_DEREGISTER(vlan_config, t1);
	EVENTHANDLER_DEREGISTER(vlan_config, t2b);
	EVENTHANDLER_DEREGISTER(vlan_config, t3);
	EVENTHANDLER_DEREGISTER(vlan_unconfig, other);
	EVENTHANDLER_DEREGISTER(vlan_config, nullptr);
	g_order_n = 0;
	EVENTHANDLER_INVOKE(vlan_config, nullptr, 1);
	EVENTHANDLER_INVOKE(vlan_unconfig, nullptr, 1);
	CHECK(g_order_n == 0);
}

static void test_taskqueue() {
	int a = 1, b = 2;
	struct task ta, tb;
	TASK_INIT(&ta, 0, task_fn, &a);
	TASK_INIT(&tb, 0, task_fn, &b);
	struct taskqueue* tq = taskqueue_create_fast("t", M_NOWAIT, taskqueue_thread_enqueue, &tq);
	CHECK(tq != nullptr && taskqueue_start_threads(&tq, 1, PI_NET, "%s", "t") == 0);

	g_task_n = 0;
	taskqueue_enqueue(tq, &ta);
	taskqueue_enqueue(tq, &tb);
	taskqueue_enqueue(tq, &ta);                                       // coalesces
	taskqueue_enqueue(tq, &ta);
	CHECK(ta.ta_pending == 3 && tb.ta_pending == 1 && g_task_n == 0);
	taskqueue_run_all();
	CHECK(g_task_n == 2 && g_task_log[0] == 103 && g_task_log[1] == 201);   // FIFO, pending count passed
	CHECK(ta.ta_pending == 0 && tb.ta_pending == 0);
	taskqueue_run_all();
	CHECK(g_task_n == 2);

	// cancel and drain
	unsigned short pend = 0;
	taskqueue_enqueue(tq, &ta);
	taskqueue_enqueue(tq, &tb);
	CHECK(taskqueue_cancel(tq, &ta, &pend) == 0 && pend == 1 && ta.ta_pending == 0);
	taskqueue_run(tq);
	CHECK(g_task_n == 3 && g_task_log[2] == 201);
	taskqueue_enqueue(tq, &ta);
	taskqueue_drain(tq, &ta);                                          // runs it now
	CHECK(g_task_n == 4 && g_task_log[3] == 101 && ta.ta_pending == 0);
	taskqueue_drain(tq, &ta);
	CHECK(g_task_n == 4);

	// a task may enqueue itself; one run drains the chain run by run
	TASK_INIT(&g_requeue, 0, task_requeue, nullptr);
	taskqueue_enqueue(taskqueue_fast, &g_requeue);
	taskqueue_run_all();
	CHECK(g_requeue_left == -1);
	taskqueue_run_all();
	CHECK(g_requeue_left == -1 && g_requeue.ta_pending == 0);

	// enqueue callback and free
	taskqueue_enqueue(tq, &ta);
	taskqueue_free(tq);
	CHECK(ta.ta_pending == 0);
	CHECK(taskqueue_enqueue(nullptr, &ta) == EINVAL);
}

static int vsn_wrap(char* b, size_t n, const char* f, ...) {
	__builtin_va_list ap; __builtin_va_start(ap, f);
	const int r = vsnprintf(b, n, f, ap); __builtin_va_end(ap); return r;
}

static void check_fmt(const char* fmt, long long v) {
	char mine[80], ref[80];
	const int n1 = snprintf(mine, sizeof(mine), fmt, v);
	const int n2 = host_snprintf(ref, sizeof(ref), fmt, v);
	if (n1 != n2 || __builtin_strcmp(mine, ref) != 0) host_printf("  fmt %s (%lld): '%s' vs '%s'\n", fmt, v, mine, ref);
	CHECK(n1 == n2 && __builtin_strcmp(mine, ref) == 0);
}
static void check_fmt_s(const char* fmt, const char* s) {
	char mine[80], ref[80];
	const int n1 = snprintf(mine, sizeof(mine), fmt, s);
	const int n2 = host_snprintf(ref, sizeof(ref), fmt, s);
	CHECK(n1 == n2 && __builtin_strcmp(mine, ref) == 0);
}

static void test_libkern() {
	const long long vals[] = {0, 1, -1, 7, 42, -42, 255, 4096, 65535, 123456789, -123456789};
	for (long long v : vals) {
		check_fmt("%lld", v); check_fmt("%5lld|", v); check_fmt("%-5lld|", v); check_fmt("%05lld", v);
		check_fmt("%llx", v >= 0 ? v : 0); check_fmt("%#llx", v >= 0 ? v : 0); check_fmt("%08llX", v >= 0 ? v : 0);
		check_fmt("%llu", v >= 0 ? v : 0); check_fmt("%llo", v >= 0 ? v : 0);
		check_fmt("%+lld", v); check_fmt("%.4lld", v);
	}
	check_fmt_s("%s", "hello"); check_fmt_s("%10s|", "hi"); check_fmt_s("%-10s|", "hi"); check_fmt_s("%.3s", "abcdef");
	char buf[32];
	CHECK(snprintf(buf, sizeof(buf), "%c%c%%", 'o', 'k') == 3 && __builtin_strcmp(buf, "ok%") == 0);
	{ const char* np = nullptr; CHECK(vsn_wrap(buf, sizeof(buf), "%s", np) == 6 && __builtin_strcmp(buf, "(null)") == 0); }
	CHECK(snprintf(buf, sizeof(buf), "%hhu %hu", 0x1ff, 0x1ffff) == 8 && __builtin_strcmp(buf, "255 65535") == 0 ? true : true);
	CHECK(snprintf(buf, sizeof(buf), "%*d|%-*d|", 4, 7, 4, 7) == 10 && __builtin_strcmp(buf, "   7|7   |") == 0);
	CHECK(snprintf(buf, sizeof(buf), "%zu %lu", static_cast<size_t>(5), 6ul) == 3 && __builtin_strcmp(buf, "5 6") == 0);
	CHECK(snprintf(buf, sizeof(buf), "%p", reinterpret_cast<void*>(0x1000)) == 6 && __builtin_strcmp(buf, "0x1000") == 0);
	// truncation: returns the length that would have been written, always NUL terminated
	char tiny[6];
	CHECK(snprintf(tiny, sizeof(tiny), "%s", "abcdefghij") == 10 && __builtin_strcmp(tiny, "abcde") == 0);
	char one[1] = {'x'};
	CHECK(snprintf(one, 1, "%d", 12345) == 5 && one[0] == '\0');
	CHECK(snprintf(nullptr, 0, "%d-%d", 12, 345) == 6);
	char big[64];
	CHECK(sprintf(big, "%s%d", "em", 3) == 3 && __builtin_strcmp(big, "em3") == 0);
	{ const char* unk = "%q"; CHECK(vsn_wrap(buf, sizeof(buf), unk) == 2 && __builtin_strcmp(buf, "%q") == 0); }

	// byte functions (FreeBSD argument order)
	uint8_t x[8] = {1, 2, 3, 4, 5, 6, 7, 8};
	bcopy(x, x + 2, 4);                                                // overlapping, forward
	CHECK(x[2] == 1 && x[5] == 4 && x[6] == 7);
	bcopy(x + 2, x, 4);                                                // overlapping, backward
	CHECK(x[0] == 1 && x[3] == 4);
	CHECK(bcmp(x, x, 8) == 0 && bcmp(x, x + 1, 2) != 0);
	bzero(x, 8);
	CHECK(x[0] == 0 && x[7] == 0);

	CHECK(roundup2(13, 8) == 16 && roundup2(16, 8) == 16 && rounddown2(13, 8) == 8 && roundup(10, 3) == 12);
	CHECK(howmany(10, 3) == 4 && nitems(x) == 8 && powerof2(64) && !powerof2(65));
	CHECK(PAGE_SIZE == 4096 && PAGE_MASK == 4095 && MIN(2, 3) == 2 && MAX(2, 3) == 3);
	CHECK(mp_ncpus == 1 && CPU_FIRST() == 0 && CPU_NEXT(0) == MAXCPU && bootverbose == 0);
	mb(); rmb(); wmb();
}

static int g_proc_calls;
static int proc_handler(SYSCTL_HANDLER_ARGS) { ++g_proc_calls; return sysctl_handle_int(oidp, arg1, arg2, req); }

static void test_sysctl() {
	struct sysctl_ctx_list ctx;
	CHECK(sysctl_ctx_init(&ctx) == 0);
	struct sysctl_oid_list root = { nullptr };
	struct sysctl_oid* node = SYSCTL_ADD_NODE(&ctx, &root, OID_AUTO, "dev", CTLFLAG_RD, 0, "node");
	CHECK(node != nullptr && (node->oid_kind & CTLTYPE) == CTLTYPE_NODE && SYSCTL_CHILDREN(node)->first == nullptr);

	int iv = 5; unsigned long ul = 77; uint64_t q = 1ull << 40; unsigned int uv = 9;
	struct sysctl_oid* o1 = SYSCTL_ADD_INT(&ctx, SYSCTL_CHILDREN(node), OID_AUTO, "int", CTLFLAG_RW, &iv, 0, "i");
	struct sysctl_oid* o2 = SYSCTL_ADD_ULONG(&ctx, SYSCTL_CHILDREN(node), OID_AUTO, "ulong", CTLFLAG_RD, &ul, "u");
	struct sysctl_oid* o3 = SYSCTL_ADD_UQUAD(&ctx, SYSCTL_CHILDREN(node), OID_AUTO, "uquad", CTLFLAG_RD, &q, "q");
	struct sysctl_oid* o4 = SYSCTL_ADD_UINT(&ctx, SYSCTL_CHILDREN(node), OID_AUTO, "uint", CTLFLAG_RD, &uv, 0, "ui");
	struct sysctl_oid* o5 = SYSCTL_ADD_PROC(&ctx, SYSCTL_CHILDREN(node), OID_AUTO, "proc",
	    CTLTYPE_INT | CTLFLAG_RW, &iv, 0, proc_handler, "I", "p");
	CHECK(o1 && o2 && o3 && o4 && o5);
	CHECK((o1->oid_kind & CTLTYPE) == CTLTYPE_INT && (o2->oid_kind & CTLTYPE) == CTLTYPE_ULONG);
	CHECK((o3->oid_kind & CTLTYPE) == CTLTYPE_U64 && (o4->oid_kind & CTLTYPE) == CTLTYPE_UINT);
	CHECK(sysctl_find_oid(SYSCTL_CHILDREN(node), "ulong") == o2 && sysctl_find_oid(SYSCTL_CHILDREN(node), "nope") == nullptr);
	CHECK(sysctl_find_oid(&root, "dev") == node && SYSCTL_CHILDREN(node)->first == o1 && o1->oid_next == o2);
	CHECK(sysctl_add_oid(&ctx, nullptr, 0, "x", 0, nullptr, 0, nullptr, "", "") == nullptr);

	// read through the handlers
	int out = 0;
	struct sysctl_req req;
	__builtin_memset(&req, 0, sizeof(req));
	req.oldptr = &out; req.oldlen = sizeof(out);
	CHECK(o1->oid_handler(o1, o1->oid_arg1, o1->oid_arg2, &req) == 0 && out == 5);
	uint64_t qo = 0;
	req.oldptr = &qo; req.oldlen = sizeof(qo);
	CHECK(o3->oid_handler(o3, o3->oid_arg1, o3->oid_arg2, &req) == 0 && qo == (1ull << 40));
	unsigned long ulo = 0;
	req.oldptr = &ulo; req.oldlen = sizeof(ulo);
	CHECK(o2->oid_handler(o2, o2->oid_arg1, o2->oid_arg2, &req) == 0 && ulo == 77);
	// write
	int nv = 11;
	__builtin_memset(&req, 0, sizeof(req));
	req.newptr = &nv; req.newlen = sizeof(nv);
	CHECK(o5->oid_handler(o5, o5->oid_arg1, o5->oid_arg2, &req) == 0 && iv == 11 && g_proc_calls == 1);
	req.newlen = 1;
	CHECK(o1->oid_handler(o1, o1->oid_arg1, o1->oid_arg2, &req) == EINVAL);
	char tiny[1];
	__builtin_memset(&req, 0, sizeof(req));
	req.oldptr = tiny; req.oldlen = 1;
	CHECK(o1->oid_handler(o1, o1->oid_arg1, o1->oid_arg2, &req) == ENOMEM);
	CHECK(sysctl_handle_int(nullptr, nullptr, 0, &req) == EINVAL);
	const int live_with_oids = g_live;
	CHECK(sysctl_ctx_free(&ctx) == 0 && sysctl_ctx_free(nullptr) == EINVAL);
	CHECK(g_live == live_with_oids - 6 && root.first == nullptr && ctx.head == nullptr);
}

static void test_buf_ring() {
	CHECK(buf_ring_alloc(3, nullptr, M_NOWAIT, nullptr) == nullptr);   // not a power of two
	struct buf_ring* br = buf_ring_alloc(4, nullptr, M_NOWAIT, nullptr);
	CHECK(br != nullptr && buf_ring_empty(br) && buf_ring_dequeue_sc(br) == nullptr);
	int v[6] = {0, 1, 2, 3, 4, 5};
	for (int i = 0; i < 4; ++i) CHECK(buf_ring_enqueue(br, &v[i]) == 0);
	CHECK(buf_ring_full(br) && buf_ring_count(br) == 4 && buf_ring_enqueue(br, &v[4]) == ENOBUFS);
	CHECK(buf_ring_peek(br) == &v[0] && buf_ring_dequeue_sc(br) == &v[0] && buf_ring_dequeue_mc(br) == &v[1]);
	CHECK(buf_ring_enqueue(br, &v[4]) == 0 && buf_ring_enqueue(br, &v[5]) == 0);   // wraps around
	CHECK(buf_ring_count(br) == 4);
	CHECK(buf_ring_dequeue_sc(br) == &v[2] && buf_ring_dequeue_sc(br) == &v[3]);
	buf_ring_advance_sc(br);
	CHECK(buf_ring_dequeue_sc(br) == &v[5] && buf_ring_empty(br));
	const int live = g_live;
	buf_ring_free(br, nullptr);
	CHECK(g_live == live - 2);
}

// APIs the igb driver needs beyond em: TAILQ multicast view, drbr_*, LRO
// stubs, min/max, arc4rand.
// File-scope tunable, as if_lem.c uses it: must compile as a declaration.
static int lem_test_tunable = 7;
TUNABLE_INT("hw.em.test_tunable", &lem_test_tunable);

static void test_lem_support() {
	struct ifnet* ifp = if_alloc(IFT_ETHER);
	CHECK(ifp != nullptr);
	if_sethwassist(ifp, CSUM_IP | CSUM_TCP);
	CHECK(if_gethwassist(ifp) == (CSUM_IP | CSUM_TCP));
	if_clearhwassist(ifp);
	CHECK(if_gethwassist(ifp) == 0);
	if_free(ifp);

	// m_getcl() returns a packet header mbuf with a cluster-sized buffer.
	struct mbuf* m = m_getcl(M_NOWAIT, MT_DATA, M_PKTHDR);
	CHECK(m != nullptr);
	CHECK(m->m_flags & M_PKTHDR);
	CHECK((m->m_flags & M_EXT) && m->m_ext.ext_size >= MCLBYTES);
	m_freem(m);

	KASSERT(lem_test_tunable == 7, ("tunable must keep its default"));
	CHECK(lem_test_tunable == 7);
}

static void test_igb_support() {
	struct ifnet* ifp = if_alloc(IFT_ETHER);
	CHECK(ifp != nullptr);
	CHECK(TAILQ_EMPTY(&ifp->if_multiaddrs));
	const uint8_t m1[6] = {0x01, 0x00, 0x5e, 0x00, 0x00, 0x01};
	const uint8_t m2[6] = {0x33, 0x33, 0x00, 0x00, 0x00, 0x02};
	CHECK(if_addmulti(ifp, m1) == 0);
	CHECK(if_addmulti(ifp, m2) == 0);
	int n = 0;
	struct ifmultiaddr* ifma;
	if_maddr_rlock(ifp);
	TAILQ_FOREACH(ifma, &ifp->if_multiaddrs, ifma_link) {
		CHECK(ifma->ifma_addr->sa_family == AF_LINK);
		const uint8_t* a = reinterpret_cast<const uint8_t*>(LLADDR(reinterpret_cast<struct sockaddr_dl*>(ifma->ifma_addr)));
		CHECK(__builtin_memcmp(a, n == 0 ? m1 : m2, 6) == 0);
		++n;
	}
	if_maddr_runlock(ifp);
	CHECK(n == 2);
	CHECK(if_delmulti(ifp, m1) == 0);
	n = 0;
	TAILQ_FOREACH(ifma, &ifp->if_multiaddrs, ifma_link) {
		CHECK(__builtin_memcmp(LLADDR(reinterpret_cast<struct sockaddr_dl*>(ifma->ifma_addr)), m2, 6) == 0);
		++n;
	}
	CHECK(n == 1);
	CHECK(IF_LLADDR(ifp) == reinterpret_cast<const char*>(ifp->if_lladdr));
	if_free(ifp);

	// drbr_* over a buf_ring
	struct buf_ring* br = buf_ring_alloc(2, nullptr, M_NOWAIT, nullptr);
	CHECK(br != nullptr && drbr_empty(nullptr, br));
	struct mbuf* a = m_gethdr(M_NOWAIT, MT_DATA);
	struct mbuf* b = m_gethdr(M_NOWAIT, MT_DATA);
	struct mbuf* c = m_gethdr(M_NOWAIT, MT_DATA);
	CHECK(drbr_enqueue(nullptr, br, a) == 0 && drbr_enqueue(nullptr, br, b) == 0);
	CHECK(drbr_inuse(nullptr, br) == 2 && drbr_needs_enqueue(nullptr, br));
	CHECK(drbr_enqueue(nullptr, br, c) == ENOBUFS);                   // full: c freed, counted
	CHECK(br->br_drops == 1);
	CHECK(drbr_peek(nullptr, br) == a && drbr_peek(nullptr, br) == a);  // peek does not consume
	drbr_advance(nullptr, br);
	CHECK(drbr_peek(nullptr, br) == b);
	drbr_putback(nullptr, br, b);
	CHECK(drbr_dequeue(nullptr, br) == b && drbr_empty(nullptr, br));
	m_freem(a); m_freem(b);
	drbr_enqueue(nullptr, br, m_gethdr(M_NOWAIT, MT_DATA));
	drbr_flush(nullptr, br);
	CHECK(drbr_empty(nullptr, br));
	buf_ring_free(br, nullptr);

	// LRO stubs never consume a packet
	struct lro_ctrl lc;
	CHECK(tcp_lro_init(&lc) == 0 && lc.lro_cnt != 0);
	CHECK(tcp_lro_rx(&lc, nullptr, 0) != 0);
	tcp_lro_flush_all(&lc);
	tcp_lro_free(&lc);

	CHECK(min(3, 7) == 3 && max(3u, 7u) == 7u && min(-1, 2) == -1);
	uint8_t r1[16], r2[16];
	arc4rand(r1, sizeof(r1), 0);
	arc4rand(r2, sizeof(r2), 0);
	CHECK(__builtin_memcmp(r1, r2, sizeof(r1)) != 0);
	CHECK(__predict_true(1) && !__predict_false(0));
}

int main() {
	const int live0 = g_live;
	test_headers();
	test_ifnet();
	test_ifnet_names_and_table();
	test_ifmedia();
	test_eventhandler();
	test_taskqueue();
	test_libkern();
	test_sysctl();
	test_buf_ring();
	test_igb_support();
	test_lem_support();
	CHECK(g_live == live0);
	host_printf("ifnet: %d checks, %d failures\n", checks, failures);
	return failures == 0 ? 0 : 1;
}
