// Host test for the FreeBSD-style mbuf of the compat layer
// (src/compat/freebsd/mbuf.cpp): allocation, chains, trimming, pullup,
// duplication and collapsing -- the calls the Intel driver makes.

#include "mbuf.hpp"

extern "C" int printf(const char* format, ...);
extern "C" void* calloc(unsigned long, unsigned long);
extern "C" void free(void*);

static int checks = 0, failures = 0;
#define CHECK(condition) do { ++checks; if (!(condition)) { ++failures; \
	printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #condition); } } while (0)

static int g_live = 0;   // allocations not yet freed

namespace freebsd {
void* malloc(size_t size, struct malloc_type*, int) { ++g_live; return calloc(1, size); }
void  free(void* p, struct malloc_type*) { if (p) { --g_live; ::free(p); } }
}

// A chain of `count` mbufs holding `each` bytes, byte i of the chain == i % 251.
static struct mbuf* make_chain(int count, int each) {
	struct mbuf* head = nullptr;
	struct mbuf* tail = nullptr;
	int n = 0;
	for (int i = 0; i < count; ++i) {
		struct mbuf* m = i == 0 ? m_gethdr(M_NOWAIT, MT_DATA) : m_get(M_NOWAIT, MT_DATA);
		for (int b = 0; b < each; ++b) m->m_data[b] = static_cast<char>(n++ % 251);
		m->m_len = each;
		if (!head) head = m; else tail->m_next = m;
		tail = m;
	}
	head->m_pkthdr.len = count * each;
	return head;
}

static bool chain_is_sequence(const struct mbuf* m, int total) {
	char buf[512];
	if (total > static_cast<int>(sizeof(buf))) return false;
	m_copydata(m, 0, total, buf);
	for (int i = 0; i < total; ++i) if (buf[i] != static_cast<char>(i % 251)) return false;
	return true;
}

int main() {
	// -- allocation --------------------------------------------------------
	{
		struct mbuf* m = m_gethdr(M_NOWAIT, MT_DATA);
		CHECK(m && (m->m_flags & M_PKTHDR) && !(m->m_flags & M_EXT));
		CHECK(m->m_data == m->m_dat && m->m_len == 0);
		CHECK(M_TRAILINGSPACE(m) == MLEN);
		CHECK(M_WRITABLE(m));
		m_freem(m);
	}
	{
		struct mbuf* m = m_getjcl(M_NOWAIT, MT_DATA, M_PKTHDR, MCLBYTES);
		CHECK(m && (m->m_flags & M_EXT) && (m->m_flags & M_PKTHDR));
		CHECK(m->m_ext.ext_size == MCLBYTES && m->m_data == m->m_ext.ext_buf);
		CHECK(M_TRAILINGSPACE(m) == MCLBYTES);
		CHECK(mtod(m, char*) == m->m_data);
		m_freem(m);
	}
	{   // a size that fits inline needs no cluster; M_ZERO clears the cluster
		struct mbuf* m = m_getjcl(M_NOWAIT, MT_DATA, 0, 64);
		CHECK(m && !(m->m_flags & M_EXT));
		m_freem(m);
		m = m_getjcl(M_NOWAIT, MT_DATA, M_ZERO, MJUMPAGESIZE);
		bool zero = true;
		for (int i = 0; i < MJUMPAGESIZE; ++i) if (mtod(m, char*)[i] != 0) zero = false;
		CHECK(zero);
		m_freem(m);
	}
	CHECK(g_live == 0);   // nothing leaked so far

	// -- chains: length, freeing, copydata ------------------------------------
	{
		struct mbuf* m = make_chain(3, 100);
		CHECK(m_length(m) == 300);
		CHECK(chain_is_sequence(m, 300));
		char part[50];
		m_copydata(m, 90, 30, part);            // crosses the first boundary
		bool ok = true;
		for (int i = 0; i < 30; ++i) if (part[i] != static_cast<char>((90 + i) % 251)) ok = false;
		CHECK(ok);
		m_freem(m);
		CHECK(g_live == 0);
	}
	{   // m_free returns the next mbuf
		struct mbuf* m = make_chain(2, 10);
		struct mbuf* next = m_free(m);
		CHECK(next != nullptr && next->m_next == nullptr);
		m_freem(next);
		CHECK(g_live == 0);
	}

	// -- m_adj ----------------------------------------------------------------
	{
		struct mbuf* m = make_chain(3, 100);
		m_adj(m, 130);                           // drops the first mbuf and 30 bytes of the second
		CHECK(m_length(m) == 170 && m->m_pkthdr.len == 170);
		char first;
		m_copydata(m, 0, 1, &first);
		CHECK(first == static_cast<char>(130 % 251));
		m_adj(m, -20);                           // from the tail
		CHECK(m_length(m) == 150 && m->m_pkthdr.len == 150);
		m_adj(m, 1000);                          // more than there is
		CHECK(m_length(m) == 0 && m->m_pkthdr.len == 0);
		m_freem(m);
		struct mbuf* t = make_chain(1, 60);
		m_adj(t, -1000);
		CHECK(m_length(t) == 0);
		m_freem(t);
	}

	// -- m_pullup -----------------------------------------------------------------
	{
		struct mbuf* m = make_chain(3, 10);
		CHECK(m_pullup(m, 8) == m);              // already contiguous: same mbuf
		m = m_pullup(m, 25);                     // spans three mbufs
		CHECK(m && m->m_len >= 25);
		CHECK((m->m_flags & M_PKTHDR) && m->m_pkthdr.len == 30);
		CHECK(m_length(m) == 30 && chain_is_sequence(m, 30));
		m_freem(m);
		CHECK(m_pullup(make_chain(2, 5), 50) == nullptr);   // asks for more than exists: chain freed
		CHECK(g_live == 0);
	}

	// -- m_dup, m_collapse -----------------------------------------------------------
	{
		struct mbuf* m = make_chain(4, 60);
		m->m_pkthdr.csum_flags = CSUM_IP | CSUM_IP_TCP;
		m->m_pkthdr.tso_segsz = 1448;
		struct mbuf* d = m_dup(m, M_NOWAIT);
		CHECK(d && d != m && d->m_next == nullptr && d->m_len == 240);
		CHECK(d->m_pkthdr.csum_flags == (CSUM_IP | CSUM_IP_TCP) && d->m_pkthdr.tso_segsz == 1448);
		CHECK(d->m_pkthdr.len == 240 && chain_is_sequence(d, 240));
		m_freem(d);

		struct mbuf* c = m_collapse(m, M_NOWAIT, 2);   // 4 fragments -> 1
		CHECK(c && c->m_next == nullptr && c->m_len == 240 && chain_is_sequence(c, 240));
		CHECK(c->m_pkthdr.csum_flags == (CSUM_IP | CSUM_IP_TCP));
		m_freem(c);
		struct mbuf* two = make_chain(2, 20);
		CHECK(m_collapse(two, M_NOWAIT, 4) == two);    // already few enough: untouched
		m_freem(two);
		CHECK(g_live == 0);
	}

	// -- packet header, append -----------------------------------------------------------
	{
		struct mbuf* a = m_gethdr(M_NOWAIT, MT_DATA);
		a->m_pkthdr.len = 5; a->m_pkthdr.csum_flags = CSUM_IP; a->m_pkthdr.ether_vtag = 7;
		a->m_flags |= M_VLANTAG;
		struct mbuf* b = m_get(M_NOWAIT, MT_DATA);
		M_MOVE_PKTHDR(b, a);
		CHECK((b->m_flags & M_PKTHDR) && !(a->m_flags & M_PKTHDR));
		CHECK(b->m_pkthdr.len == 5 && b->m_pkthdr.ether_vtag == 7 && (b->m_flags & M_VLANTAG));
		CHECK(m_append(b, 4, "abcd") == 1 && b->m_len == 4 && b->m_pkthdr.len == 9);
		char big[MLEN + 1] = {0};
		CHECK(m_append(b, MLEN + 1, big) == 0);          // does not fit: refused, nothing changed
		CHECK(b->m_len == 4);
		m_freem(a); m_freem(b);
		CHECK(g_live == 0);
	}

	printf("mbuf: %d checks, %d failures\n", checks, failures);
	return failures == 0 ? 0 : 1;
}
