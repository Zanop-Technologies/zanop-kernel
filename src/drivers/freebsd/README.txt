FreeBSD network-driver sources (upstream, unmodified)
=====================================================

This directory holds verbatim FreeBSD driver sources: if_em.c/if_em.h,
if_igb.c, if_lem.c and their headers. They are NOT part of the Zanop kernel proper --
they are BSD-licensed files brought in under the BSD-drivers-exception
(LICENSES/exempt/BSD-drivers-exception.txt) and keep their original FreeBSD
license, notices and SVN/CVS revision tags.

Rule: drop upstream files in here unchanged (allowed: adjusting ONLY the
#include block per the compat shim headers below, if the driver cannot
otherwise resolve <sys/mbuf.h> etc.). All behaviour lives in
src/compat/freebsd/ -- never edit the upstream driver logic.

Per-file license: each file keeps its SPDX header (usually BSD-2-Clause or
BSD-3-Clause, (c) The FreeBSD Project / Intel). The glue translation units
that link them to Zanop (src/net/nic_bus.cpp registration) are original to
Zanop and dual-licensed BSD-3-Clause AND BSD-drivers-exception.
