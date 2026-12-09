/*-
 * Copyright (c) 1997, 1998-2003
 *	Bill Paul <wpaul@ctr.columbia.edu>.  All rights reserved.
 *
 * Redistribution and use in source and binary forms, with or without
 * modification, are permitted provided that the following conditions
 * are met:
 * 1. Redistributions of source code must retain the above copyright
 *    notice, this list of conditions and the following disclaimer.
 * 2. Redistributions in binary form must reproduce the above copyright
 *    notice, this list of conditions and the following disclaimer in the
 *    documentation and/or other materials provided with the distribution.
 * 3. All advertising materials mentioning features or use of this software
 *    must display the following acknowledgement:
 *	This product includes software developed by Bill Paul.
 * 4. Neither the name of the author nor the names of any co-contributors
 *    may be used to endorse or promote products derived from this software
 *    without specific prior written permission.
 *
 * THIS SOFTWARE IS PROVIDED BY Bill Paul AND CONTRIBUTORS ``AS IS'' AND
 * ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE
 * IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE
 * ARE DISCLAIMED.  IN NO EVENT SHALL Bill Paul OR THE VOICES IN HIS HEAD
 * BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR
 * CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF
 * SUBSTITUTE GOODS OR SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS
 * INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN
 * CONTRACT, STRICT LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE)
 * ARISING IN ANY WAY OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF
 * THE POSSIBILITY OF SUCH DAMAGE.
 */

/*
 * Realtek 8139 register definitions, taken from FreeBSD's sys/dev/rl/if_rlreg.h
 * (only the ones the Zanop port uses). Values are unchanged.
 */
#ifndef DRIVERS_FREEBSD_IF_RLREG_H
#define DRIVERS_FREEBSD_IF_RLREG_H

#define	RL_IDR0		0x0000		/* ID register 0 (station addr) */
#define	RL_IDR4		0x0004
#define	RL_TXSTAT0	0x0010		/* status of TX descriptor 0 */
#define	RL_TXADDR0	0x0020		/* address of TX descriptor 0 */
#define	RL_RXADDR		0x0030	/* RX ring start address */
#define	RL_COMMAND	0x0037		/* command register */
#define	RL_CURRXADDR	0x0038		/* current address of packet read */
#define	RL_CURRXBUF	0x003A		/* current RX buffer address */
#define	RL_IMR		0x003C		/* interrupt mask register */
#define	RL_ISR		0x003E		/* interrupt status register */
#define	RL_TXCFG	0x0040		/* transmit config */
#define	RL_RXCFG	0x0044		/* receive config */
#define	RL_MISSEDPKT	0x004C		/* missed packet counter */
#define	RL_EECMD	0x0050		/* EEPROM command register */
#define	RL_BMCR		0x0062		/* PHY basic mode control */
#define	RL_BMSR		0x0064		/* PHY basic mode status */
#define	RL_TXCFG_IFG		0x03000000	/* interframe gap */
#define	RL_TXDMA_2048BYTES	0x00000700
#define	RL_TXSTAT_LENMASK	0x00001FFF
#define	RL_TXSTAT_OWN		0x00002000
#define	RL_TXSTAT_TX_UNDERRUN	0x00004000
#define	RL_TXSTAT_TX_OK		0x00008000
#define	RL_TXSTAT_COLLCNT	0x0F000000
#define	RL_TXSTAT_OUTOFWIN	0x20000000
#define	RL_TXSTAT_TXABRT	0x40000000
#define	RL_RXCFG_RX_ALLPHYS	0x00000001	/* accept all nodes */
#define	RL_RXCFG_RX_INDIV	0x00000002	/* match filter */
#define	RL_RXCFG_RX_MULTI	0x00000004	/* accept all multicast */
#define	RL_RXCFG_RX_BROAD	0x00000008	/* accept all broadcast */
#define	RL_RXCFG_RX_RUNT	0x00000010
#define	RL_RXCFG_RX_ERRPKT	0x00000020
#define	RL_RXCFG_WRAP		0x00000080
#define	RL_RXDMA_UNLIMITED	0x00000700
#define	RL_RXBUF_32		0x00001000
#define	RL_RXFIFO_NOTHRESH	0x0000E000
#define	RL_RXSTAT_RXOK		0x00000001
#define	RL_RXSTAT_UNFINISHED	0x0000FFF0	/* DMA still in progress */
#define	RL_CMD_EMPTY_RXBUF	0x0001
#define	RL_CMD_TX_ENB		0x0004
#define	RL_CMD_RX_ENB		0x0008
#define	RL_CMD_RESET		0x0010
#define	RL_EEMODE_OFF		0x00
#define	RL_EEMODE_WRITECFG	(0x80|0x40)
#define	RL_CFG1_DRVLOAD		0x20
#define	RL_8139_CFG1	0x0052		/* config register #1 */
#define	RL_MEDIASTAT	0x0058		/* media status register (8139) */
#define	RL_MEDIASTAT_LINK	0x04

/* Port-specific sizes (FreeBSD: RL_RXBUFLEN etc.). A 32K receive ring fits the
 * 64 KiB block the compat layer's bus_dmamem_alloc() hands out. */
#define	RL_RX_BUF_SZ		RL_RXBUF_32
#define	RL_RXBUFLEN		(1 << ((RL_RX_BUF_SZ >> 11) + 13))
#define	RL_TX_LIST_CNT		4
#define	RL_MIN_FRAMELEN		60
#define	RL_RX_8139_BUF_RESERVE	8
#define	RL_TXTHRESH(x)		((x) << 11)
#define	RL_TX_THRESH_INIT	96
#define	RL_RXCFG_CONFIG		(RL_RXFIFO_NOTHRESH|RL_RXDMA_UNLIMITED|RL_RX_BUF_SZ)
#define	RL_TXCFG_CONFIG		(RL_TXCFG_IFG|RL_TXDMA_2048BYTES)
#define	RL_TIMEOUT		1000
#define	RT_VENDORID		0x10EC
#define	RT_DEVICEID_8139	0x8139

#endif
