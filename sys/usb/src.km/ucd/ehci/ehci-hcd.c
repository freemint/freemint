/*
 * Copyright (c) 2026 The FreeMiNT development team
 *
 * Adapted for FreeMiNT by David Galvez 2014
 * Ported for Atari by Didier Mequignon
 *
 * Copyright (c) 2007-2008, Juniper Networks, Inc.
 * Copyright (c) 2008, Excito Elektronik i Skåne AB
 * Copyright (c) 2008, Michael Trimarchi <trimarchimichael@yahoo.it>
 *
 * All rights reserved.
 *
 * This program is free software; you can redistribute it and/or
 * modify it under the terms of the GNU General Public License as
 * published by the Free Software Foundation version 2 of
 * the License.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program; if not, write to the Free Software
 * Foundation, Inc., 59 Temple Place, Suite 330, Boston,
 * MA 02111-1307 USA
 */

#ifndef TOSONLY
#if 0
# define DEV_DEBUG
#endif
#endif

#include <stddef.h>
#ifndef TOSONLY
#include "mint/mint.h"
#endif
#include "mint/dcntl.h"
#include "mint/ssystem.h"
#include "mint/pcibios.h"

#include "../../global.h"

#ifndef TOSONLY
#include "mint/time.h"
#include "arch/timer.h"
#include "mint/mdelay.h"
#endif

#include "mint/endian.h"
#include "../../usb.h"
#include "../../usb_api.h"

#include "ehci.h"
#include "libkern/ikbd_poll.h"


#define VER_MAJOR	0
#define VER_MINOR	1
#define VER_STATUS

#ifdef TOSONLY
#define MSG_VERSION    "TOS"
#else
#define MSG_VERSION    "FreeMiNT"
#endif
#define MSG_BUILDDATE	__DATE__

#define MSG_BOOT	\
	"\033p EHCI USB controller driver " MSG_VERSION " \033q\r\n"

#define MSG_GREET	\
	"Ported by David Galvez.\r\n" \
	"Compiled " MSG_BUILDDATE ".\r\n\r\n"

#define MSG_MINT	\
	"\033pMiNT too old!\033q\r\n"

#define MSG_FAILURE	\
	"\7\r\nSorry, failed!\r\n\r\n"

/*
 * kernel interface
 */

#ifndef TOSONLY
struct kentry	*kentry;
struct ucdinfo	*uinf;
#else
extern unsigned long _PgmSize;
extern void cpush(void *base, long size);
#endif
struct usb_module_api   *api;

/*
 * USB controller interface
 */

static long _cdecl	ehci_open		(struct ucdif *);
static long _cdecl	ehci_close		(struct ucdif *);
static long _cdecl	ehci_ioctl		(struct ucdif *, short, long);

static char lname[] = "EHCI-PCI USB driver\0";

/*
 * Function prototypes
 */

void		ehci_usb_enable_interrupt	(long);
void		ehci_show_registers	(struct ehci *);
void		ehci_show_qh		(struct QH *, struct ehci *);
void		__ehci_powerup_fixup	(unsigned long *, unsigned long *);

long		submit_bulk_msg		(struct usb_device *, unsigned long, void *, long, long, unsigned long);
long		submit_control_msg	(struct usb_device *, unsigned long, void *, long, struct devrequest *);
long		submit_int_msg		(struct usb_device *, unsigned long, void *, long, long);

void flush_dcache_range(void *begin, long size);

/*
 * Structures
 */

#if __GNUC_PREREQ(8,1)
#pragma GCC diagnostic ignored "-Wpacked-not-aligned"
#endif

struct descriptor {
	struct usb_hub_descriptor hub;
	struct usb_device_descriptor device;
	struct usb_config_descriptor config;
	struct usb_interface_descriptor interface;
	struct usb_endpoint_descriptor endpoint;
} __attribute__ ((packed));

static struct descriptor rom_descriptor = {
	{
		0x8,		/* bDescLength */
		0x29,		/* bDescriptorType: hub descriptor */
		2,		/* bNrPorts -- runtime modified */
		0,		/* wHubCharacteristics */
		10,		/* bPwrOn2PwrGood */
		0,		/* bHubCntrCurrent */
		{},		/* Device removable */
		{}		/* at most 7 ports! XXX */
	},
	{
		0x12,		/* bLength */
		1,		/* bDescriptorType: UDESC_DEVICE */
		0x0002,		/* bcdUSB: v2.0 cpu2le16(0x0200)*/
		9,		/* bDeviceClass: UDCLASS_HUB */
		0,		/* bDeviceSubClass: UDSUBCLASS_HUB */
		1,		/* bDeviceProtocol: UDPROTO_HSHUBSTT */
		64,		/* bMaxPacketSize: 64 bytes */
		0x0000,		/* idVendor */
		0x0000,		/* idProduct */
		0x0001,		/* bcdDevice cpu2le16(0x0100)*/
		1,		/* iManufacturer */
		2,		/* iProduct */
		0,		/* iSerialNumber */
		1		/* bNumConfigurations: 1 */
	},
	{
		0x9,
		2,		/* bDescriptorType: UDESC_CONFIG */
		(0x19 << 8),	/* cpu_to_le16(0x19), */
		1,		/* bNumInterface */
		1,		/* bConfigurationValue */
		0,		/* iConfiguration */
		0x40,		/* bmAttributes: UC_SELF_POWER */
		0		/* bMaxPower */
	},
	{
		0x9,		/* bLength */
		4,		/* bDescriptorType: UDESC_INTERFACE */
		0,		/* bInterfaceNumber */
		0,		/* bAlternateSetting */
		1,		/* bNumEndpoints */
		9,		/* bInterfaceClass: UICLASS_HUB */
		0,		/* bInterfaceSubClass: UISUBCLASS_HUB */
		0,		/* bInterfaceProtocol: UIPROTO_HSHUBSTT */
		0		/* iInterface */
	},
	{
		0x7,		/* bLength */
		5,		/* bDescriptorType: UDESC_ENDPOINT */
		0x81,		/* bEndpointAddress: UE_DIR_IN | EHCI_INTR_ENDPT */
		3,		/* bmAttributes: UE_INTERRUPT */
		8, 0,		/* wMaxPacketSize */
		255		/* bInterval */
	},
};

#ifdef TOSONLY
/* Global variables for tosdelay.c. Should be defined here to avoid
 * "multiple definition" errors from the linker with -fno-common.
 */
unsigned long loopcount_1_msec;
unsigned long delay_1usec;
#endif

#if defined(CONFIG_EHCI_IS_TDI)
#define ehci_is_TDI()	(1)
#else
#define ehci_is_TDI()	(0)
#endif

/*
 * Debug functions
 */

void ehci_show_registers(struct ehci *gehci)
{
	int i = gehci->descriptor->hub.bNbrPorts;

	DEBUG(("--- REGISTERS ---"));
	DEBUG(("[CAPBAS] %08lx", ehci_readl(&gehci->hccr->cr_capbase)));
	DEBUG(("[HCSPAR] %08lx", ehci_readl(&gehci->hccr->cr_hcsparams)));
	DEBUG(("[HCCPAR] %08lx", ehci_readl(&gehci->hccr->cr_hccparams)));

	while (i) {
		unsigned long *ptr = (unsigned long *)&gehci->hccr->cr_hcsp_portrt[i - 1];
		(void)ptr;
		
		DEBUG(("capability reg port[%d] 0x%08lx",
			i, ehci_readl(ptr)));
		i--;
	};

	DEBUG(("[USBCMD] %08lx", ehci_readl(&gehci->hcor->or_usbcmd)));
	DEBUG(("[USBSTS] %08lx", ehci_readl(&gehci->hcor->or_usbsts)));
	DEBUG(("[USBINR] %08lx", ehci_readl(&gehci->hcor->or_usbintr)));
	DEBUG(("[FRIDNX] %08lx", ehci_readl(&gehci->hcor->or_frindex)));
	DEBUG(("[CTRLDS] %08lx", ehci_readl(&gehci->hcor->or_ctrldssegment)));
	DEBUG(("[PERDLB] %08lx", ehci_readl(&gehci->hcor->or_periodiclistbase)));
	DEBUG(("[ASYNCL] %08lx", ehci_readl(&gehci->hcor->or_asynclistaddr)));
	DEBUG(("[CNFLAG] %08lx", ehci_readl(&gehci->hcor->or_configflag)));
	i = gehci->descriptor->hub.bNbrPorts;
	while (i) {
		DEBUG(("status reg port[%d] 0x%08lx",
			i, ehci_readl(&gehci->hcor->or_portsc[i - 1])));
		i--;
	};
	DEBUG(("[SYSTUN] %08lx", ehci_readl(&gehci->hcor->or_systune)));
}

void ehci_show_qh(struct QH *qh, struct ehci *gehci)
{
	DEBUG(("--- QUEUE HEAD ---"));
	DEBUG(("[0x%08lx] %08lx", ((unsigned long)qh) + 0, hc32_to_cpu(qh->qh_link)));
	DEBUG(("[0x%08lx] %08lx", ((unsigned long)qh) + 4, hc32_to_cpu(qh->qh_endpt1)));
	DEBUG(("[0x%08lx] %08lx", ((unsigned long)qh) + 8, hc32_to_cpu(qh->qh_endpt2)));
	DEBUG(("[0x%08lx] %08lx - current qTD", ((unsigned long)qh) + 12, hc32_to_cpu(qh->qh_curtd)));
	DEBUG(("[0x%08lx] %08lx - next qtd", ((unsigned long)qh) + 16, hc32_to_cpu(qh->qh_overlay.qt_next)));
	DEBUG(("[0x%08lx] %08lx", ((unsigned long)qh) + 20, hc32_to_cpu(qh->qh_overlay.qt_altnext)));
	DEBUG(("[0x%08lx] %08lx - token", ((unsigned long)qh) + 24, hc32_to_cpu(qh->qh_overlay.qt_token)));
	DEBUG(("[0x%08lx] %08lx - buffer", ((unsigned long)qh) + 28, hc32_to_cpu(qh->qh_overlay.qt_buffer[0])));

	if (qh->qh_curtd != 0) {
		DEBUG(("--- current qTD ---"));
		DEBUG(("[0x%08lx] [0x%08lx]- next qTD",
					hc32_to_cpu(qh->qh_curtd + gehci->dma_offset),
					hc32_to_cpu(qh->qh_curtd)));
		DEBUG(("[0x%08lx] %08lx",
					(((unsigned long)hc32_to_cpu(qh->qh_curtd)) + 4),
					hc32_to_cpu(*(((unsigned long *)hc32_to_cpu(qh->qh_curtd)) + 1))));
		DEBUG(("[0x%08lx] %08lx - token",
					(((unsigned long)hc32_to_cpu(qh->qh_curtd)) + 8),
					hc32_to_cpu(*(((unsigned long *)hc32_to_cpu(qh->qh_curtd)) + 2))));
		DEBUG(("[0x%08lx] %08lx - buffer",
					(((unsigned long)hc32_to_cpu(qh->qh_curtd)) + 12),
					hc32_to_cpu(*(((unsigned long *)hc32_to_cpu(qh->qh_curtd)) + 3))));
	}
}

/*
 * Cache functions
 */

void flush_dcache_range(void *begin, long size)
{
#if defined(__mc68040__) || defined(__mc68060__)
	cpush(begin, size);
#elif defined(__mcoldfire__)
	/* On ColdFire the kernel-exported cpush() ignores the range arguments
	 * entirely and flushes the whole D+I cache, so we provide our own
	 * range-aware version here.
	 */
	unsigned long p = (unsigned long)begin & ~15UL;
	unsigned long end = (unsigned long)begin + (unsigned long)size;
	unsigned short saved_sr;
	/* Mask IRQs across the cpushl loop so a handler can't dirty
	 * cache lines (or evict ours) mid-flush. The D-cache is 4-way
	 * set-associative and cpushl encodes the way in bits 1:0 of its
	 * operand, so each line needs four cpushls (at +0/+1/+2/+3) to
	 * cover all four ways. A single cpushl at the aligned line address
	 * would only flush way 0 and miss the line if it sits in a
	 * different way.
	 */
	__asm__ __volatile__("move.w %%sr,%0\n\t"
	                     "move.w #0x2700,%%sr"
	                     : "=d"(saved_sr) : : "memory");
	__asm__ __volatile__("nop" : : : "memory");
	while (p < end)
	{
		__asm__ __volatile__(
			"move.l %0,%%a0\n\t"
			"cpushl %%dc,(%%a0)\n\t"   /* way 0 */
			"addq.l #1,%%a0\n\t"
			"cpushl %%dc,(%%a0)\n\t"   /* way 1 */
			"addq.l #1,%%a0\n\t"
			"cpushl %%dc,(%%a0)\n\t"   /* way 2 */
			"addq.l #1,%%a0\n\t"
			"cpushl %%dc,(%%a0)"       /* way 3 */
			: : "g"(p) : "a0", "memory");
		p += 16;
	}
	__asm__ __volatile__("move.w %0,%%sr" : : "d"(saved_sr) : "memory");
#endif
}

/* Push and invalidate every line in the D-cache. On 68040/060 a single
 * cpusha %dc does this. On ColdFire V4e there is no cpusha, so we walk
 * every set/way index by hand. Kept available for callers that need a
 * whole-cache push without enumerating ranges; not currently used.
 */
static void ehci_flush_dcache_all(void) __attribute__((unused));
static void ehci_flush_dcache_all(void)
{
#if defined(__mc68040__) || defined(__mc68060__)
	__asm__ __volatile__("cpusha %%dc" : : : "memory");
#elif defined(__mcoldfire__)
	__asm__ __volatile__(
		"nop\n\t"
		"move.w  %%sr, %%d2\n\t"    /* save IRQ state */
		"move.w  #0x2700, %%sr\n\t" /* mask IRQs so handlers can't dirty
		                              cache lines mid-walk */
		"moveq.l #0, %%d0\n\t"      /* way counter */
		"moveq.l #0, %%d1\n\t"      /* set counter */
		"move.l  %%d0, %%a0\n"      /* a0 starts at way index */
	"1:\n\t"
		"cpushl  %%dc, (%%a0)\n\t"
		"add.l   #0x10, %%a0\n\t"   /* next set */
		"addq.l  #1, %%d1\n\t"
		"cmpi.l  #512, %%d1\n\t"
		"bne     1b\n\t"
		"moveq.l #0, %%d1\n\t"
		"addq.l  #1, %%d0\n\t"
		"move.l  %%d0, %%a0\n\t"    /* next way, set back to 0 */
		"cmpi.l  #4, %%d0\n\t"
		"bne     1b\n\t"
		"move.w  %%d2, %%sr\n\t"    /* restore IRQ state */
		: : : "d0", "d1", "d2", "a0", "memory"
	);
#endif
}

/* The kernel doesn't export a function in kentry to invalidate caches,
 * so until then we have our own function.
 */
static void invalidate_dcache_range(void *begin, long size)
{
#if defined(__mc68040__) || defined(__mc68060__)
	/* cinvl invalidates without pushing dirty data to RAM.
	 * Caller must ensure flush_dcache_range() was called on this range
	 * before DMA started, otherwise dirty lines are silently discarded.
	 */
	unsigned long p = (unsigned long)begin & ~15UL;
	unsigned long end = (unsigned long)begin + (unsigned long)size;
	while (p < end)
	{
		__asm__ __volatile__("cinvl %%dc,(%0)" : : "a"(p) : "memory");
		p += 16;
	}
#elif defined(__mcoldfire__)
	/* ColdFire has no invalidate-without-push instruction. cpushl pushes
	 * any dirty lines to RAM before invalidating. If the cache has dirty
	 * data in this range it will overwrite what DMA wrote to RAM.
	 * Caller MUST call flush_dcache_range() on this range before DMA
	 * starts and must not write to it again until DMA completes. The
	 * D-cache is 4-way set-associative and cpushl encodes the way in
	 * bits 1:0 of its operand, so each line needs four cpushls (at
	 * +0/+1/+2/+3) to cover all four ways. A single cpushl at the
	 * aligned line address would only flush way 0 and miss the line if
	 * it sits in a different way.
	 */
	unsigned long p = (unsigned long)begin & ~15UL;
	unsigned long end = (unsigned long)begin + (unsigned long)size;
	__asm__ __volatile__("nop" : : : "memory");
	while (p < end)
	{
		__asm__ __volatile__(
			"move.l %0,%%a0\n\t"
			"cpushl %%dc,(%%a0)\n\t"   /* way 0 */
			"addq.l #1,%%a0\n\t"
			"cpushl %%dc,(%%a0)\n\t"   /* way 1 */
			"addq.l #1,%%a0\n\t"
			"cpushl %%dc,(%%a0)\n\t"   /* way 2 */
			"addq.l #1,%%a0\n\t"
			"cpushl %%dc,(%%a0)"       /* way 3 */
			: : "g"(p) : "a0", "memory");
		p += 16;
	}
#endif
}


/* locking functions */
inline static char lock_usb(char *lock) {
	char ret = 0;

	__asm("tas %1\n\t"
	      "seq %0"
	      : "=d" (ret)   /* outputs */
	      : "m"  (*lock) /* inputs, note that this really has to be "*lock", not "lock" */
	      : "cc");       /* clobbers condition codes */

	return ret;
}

inline static void unlock_usb(char *lock) {
	*lock = 0;
#ifdef __mcoldfire__
	/* tas bypasses the D-cache on ColdFire (MCF547x RM: a tas not
	 * hitting a RAMBAR is non-cacheable and precise), so this cached
	 * write to *lock is invisible to the next tas until the dirty line
	 * reaches RAM. Push it now via cpushl on the cache line containing
	 * the lock byte.
	 *
	 * IMPORTANT: cpushl encodes the cache "way" in bits 1:0 of its
	 * operand. The D-cache is 4-way set-associative, so a single cpushl
	 * at the line-aligned address only flushes way 0. To guarantee the
	 * dirty line is pushed regardless of which way the cache placed it
	 * in, we have to issue cpushl four times — at aligned+0, +1, +2,
	 * +3 — to walk all four ways of this set. The other three ways
	 * also get flushed as a side effect (pushed and invalidated).
	 * Safe to push the whole 16-byte lines because the gehci allocation
	 * is cache-line aligned and padded (see ehci_alloc_ucdif), so the
	 * line is exclusively ours.
	 */
	{
		unsigned long line = ((unsigned long)lock) & ~15UL;
		__asm__ __volatile__(
			"move.l %0,%%a0\n\t"
			"nop\n\t"
			"cpushl %%dc,(%%a0)\n\t"   /* way 0 */
			"addq.l #1,%%a0\n\t"
			"cpushl %%dc,(%%a0)\n\t"   /* way 1 */
			"addq.l #1,%%a0\n\t"
			"cpushl %%dc,(%%a0)\n\t"   /* way 2 */
			"addq.l #1,%%a0\n\t"
			"cpushl %%dc,(%%a0)"       /* way 3 */
			: : "g"(line)
			: "a0", "memory");
	}
#endif
}

/*
 * IKBD polling functions
 */

#ifdef TOSONLY
/* Read the current IPL from SR. Supervisor-only instruction; safe here
 * because the EHCI submit paths enter supervisor mode via Super() first.
 */
static inline unsigned int get_int_lvl(void)
{
	unsigned int sr;
	__asm("move %%sr,%0" : "=d"(sr));
	return (sr >> 8) & 7;
}

/* 1 ms wait that services the IKBD ACIA every µs while spinning. Used
 * in place of plain mdelay(1), so legacy IKBD mouse/keyboard bytes
 * don't overrun the 1-byte ACIA FIFO when the caller holds IPL >= 6
 */
static void ehci_mdelay_1_ikbd(void)
{
	if (get_int_lvl() >= 6) {
		int i;
		for (i = 0; i < 1000; i++) {
			if (ikbd_int_pending())
				fake_ikbd_int();
			udelay(1);
		}
	} else {
		mdelay(1);
	}
}
#endif /* TOSONLY */


/*
 * EHCI functions
 */

/* Return non-zero when an OHCI companion driver is currently registered
 * with the USB stack. Each registered UCD owns a root-hub usb_device,
 * so walking the device table via the exported usb_get_dev_index() is
 * enough -- we do not need the core's internal allucdifs list (which
 * is not exported to loadable UCD modules).
 */
static int
ehci_has_companion(void)
{
	long i;

	for (i = 0; i < USB_MAX_DEVICE; i++)
	{
		struct usb_device *dev = usb_get_dev_index(i);
		struct ucdif *u;

		if (!dev)
			continue;
		u = dev->controller;
		if (u && strncmp(u->name, "ohci", 4) == 0)
			return 1;
	}
	return 0;
}

/* Called when an OHCI companion registers after us.
 * Walk ports we flagged as "logically on the companion" with PO
 * still clear and perform the postponed hand-off now that the
 * companion driver is operational.
 */
static void
ehci_release_pending_to_companion(struct ehci *gehci)
{
	unsigned long reg;
	volatile unsigned long *status_reg;
	long nports;
	long port;

#ifdef TOSONLY
	unsigned long oldmode = (Super(1L) ? 0L: Super(0L));
#endif

	nports = HCS_N_PORTS(ehci_readl(&gehci->hccr->cr_hcsparams));

	for (port = 1; port <= nports; port++)
	{
		unsigned short mask = 1 << (port - 1);

		if (!(gehci->companion & mask))
			continue;

		status_reg = (unsigned long *)&gehci->hcor->or_portsc[port - 1];
		reg = ehci_readl(status_reg);

		if (reg & EHCI_PS_PO)        /* already handed-off */
			continue;
		if (!(reg & EHCI_PS_CS))
		{
			gehci->companion &= ~mask;
			continue;
		}

		FORCE(("ehci: port %ld deferred hand-off to companion", port));
		reg = (reg & ~EHCI_PS_CLEAR) | EHCI_PS_PO;
		ehci_writel(status_reg, reg);
	}
	(void)ehci_readl(&gehci->hcor->or_usbcmd); /* unblock posted writes */

#ifdef TOSONLY
	if (oldmode) SuperToUser(oldmode);
#endif
}


static inline long max_transfer_len(struct ehci *gehci,void *buf)
{
	unsigned long maxlen, first_page_offset;
	unsigned long addr;
	long r;

	r = ehci_bus_getaddr(gehci, (unsigned long)buf, &addr);
	if (r < 0)
	{
		DEBUG(("EHCI_HCD: Unable to get bus address"));
		return -1;
	}

	/* One qTD can transfer 5 * 4K, but this is with a perfect 4k aligment,
	 * note that only the first 4k page is allowed to be unaligned.
	 */
	maxlen = 5 * 4096;
	first_page_offset = addr & 4095;
	maxlen -= first_page_offset;

	/*
	 * In order to keep each USB packet within a qTD transfer,
	 * align the qTD transfer size to 512 bytes.
	 */
	maxlen &= ~(512 - 1);

	return maxlen;
}

void __ehci_powerup_fixup(unsigned long *status_reg, unsigned long *reg)
{
	mdelay(50);
}
void ehci_powerup_fixup(unsigned long *status_reg, unsigned long *reg)
	__attribute__((weak, alias("__ehci_powerup_fixup")));

static long handshake(unsigned long *ptr, unsigned long mask, unsigned long done, long usec)
{
	unsigned long result;
#ifdef TOSONLY
	/* If this loop is entered at IPL >= 6 (e.g. from the storage
	 * driver's ETV_TIMER polling ISR), drain any IKBD ACIA byte in
	 * each iteration so keyboard/mouse packets are not overrun
	 * during the udelay(5) spin.
	 */
	int at_high_ipl = (get_int_lvl() >= 6);
#endif
	do
	{
		result = ehci_readl(ptr);
#ifdef TOSONLY
		if (at_high_ipl && ikbd_int_pending())
			fake_ikbd_int();
#endif
		udelay(5);
		if(result == ~(unsigned long)0)
			return -1;
		result &= mask;
		if(result == done)
			return 0;
		usec--;
	}
	while(usec > 0);
	return -1;
}

static long ehci_reset(struct ehci *gehci)
{
	unsigned long cmd;
	unsigned long tmp;
	unsigned long *reg_ptr;
	long ret = 0;

	ehci_bus_reset(gehci);

	cmd = ehci_readl(&gehci->hcor->or_usbcmd);
	cmd = (cmd & ~CMD_RUN) | CMD_RESET;
	ehci_writel(&gehci->hcor->or_usbcmd, cmd);
	ret = handshake((unsigned long *)&gehci->hcor->or_usbcmd, CMD_RESET, 0, 250L * 1000L);
	if(ret < 0)
	{
		ALERT(("EHCI fail to reset"));
		goto out;
	}
	if(ehci_is_TDI())
	{
		reg_ptr = (unsigned long *)((unsigned char *)gehci->hcor + USBMODE);
		tmp = ehci_readl(reg_ptr);
		tmp |= USBMODE_CM_HC;
#if defined(CONFIG_EHCI_MMIO_BIG_ENDIAN)
		tmp |= USBMODE_BE;
#endif
		ehci_writel(reg_ptr, tmp);
	}
out:
	return ret;
}

static void *ehci_alloc(struct ehci *gehci, size_t sz, size_t align, unsigned long *td_offset)
{
	static long ntds;
	void *p;
	switch(sz)
	{
		case sizeof(struct QH):
			p = gehci->qh;
			ntds = 0;
			break;
		case sizeof(struct qTD):
			if(ntds == 3)
			{
				DEBUG(("out of TDs"));
				return NULL;
			}
			p = gehci->td[ntds];
			*td_offset = gehci->td_offset[ntds];
			ntds++;
			break;
		default:
			DEBUG(("unknown allocation size"));
			return NULL;
	}
	memset(p, 0, sz);
	return p;
}

static long ehci_td_buffer(struct ehci *gehci, struct qTD *td, void *buf, size_t sz)
{
	unsigned long delta, next;
	unsigned long addr;
	long idx, r;

	r = ehci_bus_getaddr(gehci, (unsigned long)buf, &addr);
	if (r < 0)
	{
		DEBUG(("EHCI_HCD: Unable to get bus address"));
		return -1;
	}

	if (addr & (M68K_CACHE_LINE_SIZE - 1))
		DEBUG(("EHCI-HCD: Misaligned buffer address (0x%08lx)", (unsigned long)buf));

	flush_dcache_range(buf, sz);

	idx = 0;
	while(idx < 5)
	{
		td->qt_buffer[idx] = cpu_to_hc32(addr);
		next = (addr + 4096) & ~4095;
		delta = next - addr;
		if (delta >= sz)
			break;
		sz -= delta;
		addr = next;
		idx++;
	}
	if(idx == 5)
	{
		DEBUG(("out of buffer pointers (%lu bytes left)", sz));
		return -1;
	}
	return 0;
}

static inline unsigned char ehci_encode_speed(enum usb_device_speed speed)
{
	#define QH_HIGH_SPEED	2
	#define QH_FULL_SPEED	0
	#define QH_LOW_SPEED	1
	if (speed == USB_SPEED_HIGH)
		return QH_HIGH_SPEED;
	if (speed == USB_SPEED_LOW)
		return QH_LOW_SPEED;
	return QH_FULL_SPEED;
}

static void *bounce_alloc(struct ehci *gehci, long size)
{
#ifdef TOSONLY
	if (size > EHCI_TOS_BOUNCE_SIZE) {
		ALERT(("EHCI: static bounce too small (need %ld, have %ld)", size, (long)EHCI_TOS_BOUNCE_SIZE));
		return NULL;
	}
	return (void *)gehci->tos_bounce;
#else
	return (void *)kmalloc(size);
#endif
}

static void bounce_free(void *ptr)
{
#ifndef TOSONLY
	kfree(ptr);
#else
	(void)ptr;
#endif
}

static long ehci_submit_async(struct usb_device *dev, unsigned long pipe, void *buffer, long length, struct devrequest *req, unsigned long timeout)
{
	struct QH *qh;
	struct qTD *td;
	volatile struct qTD *vtd;
	unsigned long ts;
	unsigned long *tdp;
	unsigned long endpt, token, usbsts;
	unsigned long c, toggle;
	unsigned long cmd;
	long ret = 0;
	unsigned long td_offset = 0;	/* make compiler happy */
	void *bounce_buf = NULL;
	void *orig_buffer = buffer;
	int bounce_is_in = 0;

	struct ehci *gehci = (struct ehci *)dev->controller->ucd_priv;

	/* Another job in progress */
	if (!lock_usb(&gehci->job_in_progress))
	{
		DEBUG(("Another USB job in progress -- must not happen"));
		dev->status = USB_ST_NOT_PROC;
		return -1;
	}

	/* The data buffer is flushed before DMA and invalidated after.
	 *
	 * On ColdFire both ops are cpushl (push-then-invalidate), even on
	 * 040/060 the post-DMA invalidate must not share a cache line with
	 * memory the CPU dirties during the transfer.
	 *
	 * Callers hand us 8-byte setup packets and stack-allocated
	 * non-cache-line-sized buffers (e.g.the 31-byte CBW in usb_storage.c),
	 * both can share cache-line edges with neighbour memory, which can
	 * let cpushl either clobber RAM EHCI just DMA'd (data buffer post-DMA)
	 * or RAM some other DMA agent wrote (req pre-DMA).
	 *
	 * Bounce req and/or the data buffer through a scratch buffer so the
	 * pre-DMA flush and post-DMA invalidate only touch cache lines we
	 * exclusively own. The data buffer lands on a 4K page boundary (see
	 * EHCI_BOUNCE_BUF_ALIGN) so ehci_td_buffer() always has 5 full page
	 * pointers of capacity, independent of the caller buffer's first-page
	 * offset.
	 */
	{
		long req_pad = (req != NULL) ? M68K_CACHE_LINE_SIZE : 0;
		long buf_pad = 0;
		int need_buf_bounce = (buffer != NULL && length > 0
		                       && (((unsigned long)buffer & (M68K_CACHE_LINE_SIZE - 1))
		                           || (length & (M68K_CACHE_LINE_SIZE - 1))));
		if (need_buf_bounce)
			buf_pad = (length + (M68K_CACHE_LINE_SIZE - 1))
			          & ~((long)M68K_CACHE_LINE_SIZE - 1);
		if (req_pad || buf_pad)
		{
			char *base;
			bounce_buf = bounce_alloc(gehci, req_pad + buf_pad + EHCI_BOUNCE_BUF_ALIGN);
			if (bounce_buf == NULL)
			{
				DEBUG(("EHCI: bounce alloc failed (%ld bytes)",
				       req_pad + buf_pad + EHCI_BOUNCE_BUF_ALIGN));
				unlock_usb(&gehci->job_in_progress);
				dev->status = USB_ST_BUF_ERR;
				return -1;
			}
			base = (char *)(((unsigned long)bounce_buf
			                 + (EHCI_BOUNCE_BUF_ALIGN - 1))
			                & ~((unsigned long)EHCI_BOUNCE_BUF_ALIGN - 1));
			/* Data buffer goes first so it lands on the page boundary.
			 * req follows on the next cache line (buf_pad is a multiple
			 * of M68K_CACHE_LINE_SIZE), which keeps req on its own
			 * cache lines for coherent pre-DMA flush.
			 */
			if (buf_pad)
			{
				buffer = base;
				bounce_is_in = usb_pipein(pipe) ? 1 : 0;
				if (!bounce_is_in)
					memcpy(buffer, orig_buffer, length);
				base += buf_pad;
			}
			if (req_pad)
			{
				memcpy(base, req, sizeof(*req));
				req = (struct devrequest *)base;
			}
		}
	}

	DEBUG(("dev=0x%lx, pipe=0x%lx, buffer=0x%lx, length=%ld, req=0x%lx", (unsigned long)dev, pipe, (unsigned long)buffer, length, (unsigned long)req));
	if(req != NULL)
		DEBUG(("ehci_submit_async req=%u (0x%x), type=%u (0x%x), value=%u (0x%x), index=%u",
		req->request, req->request, req->requesttype, req->requesttype,
		le2cpu16(req->value), le2cpu16(req->value), le2cpu16(req->index)));
	qh = ehci_alloc(gehci, sizeof(struct QH), 32, &td_offset);

	if(qh == NULL)
	{
		DEBUG(("unable to allocate QH"));
		if (bounce_buf != NULL)
			bounce_free(bounce_buf);
		unlock_usb(&gehci->job_in_progress);
		return -1;
	}
#ifdef TOSONLY
	unsigned long oldmode = (Super(1L) ? 0L: Super(0L));
#endif
	toggle = usb_gettoggle(dev, usb_pipeendpoint(pipe), usb_pipeout(pipe));

	qh->qh_link = cpu_to_hc32(((unsigned long)gehci->qh_list_busaddr) | QH_LINK_TYPE_QH);
	c = (usb_pipespeed(pipe) != USB_SPEED_HIGH && usb_pipeendpoint(pipe) == 0) ? 1 : 0;

	endpt = (8UL << 28) | (c << 27) | (usb_maxpacket(dev, pipe) << 16) |
		(0 << 15) | (1 << 14) | (ehci_encode_speed(usb_pipespeed(pipe)) << 12) |
		(usb_pipeendpoint(pipe) << 8) | (0 << 7) | (usb_pipedevice(pipe) << 0);
	qh->qh_endpt1 = cpu_to_hc32(endpt);
	endpt = (1UL << 30) | (dev->portnr << 23) | (dev->parent->devnum << 16) | (0 << 8) | (0 << 0);
	qh->qh_endpt2 = cpu_to_hc32(endpt);
	qh->qh_overlay.qt_next = cpu_to_hc32(QT_NEXT_TERMINATE);
	qh->qh_overlay.qt_altnext = cpu_to_hc32(QT_NEXT_TERMINATE);

	td = NULL;
	tdp = &qh->qh_overlay.qt_next;

	if(req != NULL)
	{
		td = ehci_alloc(gehci, sizeof(struct qTD), 32, &td_offset);
		if(td == NULL)
		{
			DEBUG(("unable to allocate SETUP td"));
			goto fail;
		}
		td->qt_next = cpu_to_hc32(QT_NEXT_TERMINATE);
		td->qt_altnext = cpu_to_hc32(QT_NEXT_TERMINATE);
		token = (0UL << 31) | (sizeof(*req) << 16) | (0 << 15) |
			(0 << 12) | (3 << 10) | (2 << 8) | (0x80 << 0);
		td->qt_token = cpu_to_hc32(token);

		if(ehci_td_buffer(gehci, td, req, sizeof(*req)) != 0)
		{
			DEBUG(("unable construct SETUP td"));
			goto fail;
		}
		*tdp = cpu_to_hc32((unsigned long)td - td_offset);
		tdp = &td->qt_next;
		toggle = 1;
	}

	if(length > 0 || req == NULL)
	{
		td = ehci_alloc(gehci, sizeof(struct qTD), 32, &td_offset);
		if(td == NULL)
		{
			DEBUG(("unable to allocate DATA td"));
			goto fail;
		}
		td->qt_next = cpu_to_hc32(QT_NEXT_TERMINATE);
		td->qt_altnext = cpu_to_hc32(QT_NEXT_TERMINATE);
		token = (toggle << 31) | (length << 16) | ((req == NULL ? 1U : 0) << 15) |
			(0 << 12) | (3 << 10) | ((usb_pipein(pipe) ? 1 : 0) << 8) | (0x80 << 0);
		td->qt_token = cpu_to_hc32(token);
		if(ehci_td_buffer(gehci, td, buffer, length) != 0)
		{
			DEBUG(("unable construct DATA td"));
			goto fail;
		}
		*tdp = cpu_to_hc32((unsigned long)td - td_offset);
		tdp = &td->qt_next;
	}

	if(req != NULL)
	{
		td = ehci_alloc(gehci, sizeof(struct qTD), 32, &td_offset);
		if(td == NULL)
		{
			DEBUG(("unable to allocate ACK td"));
			goto fail;
		}
		td->qt_next = cpu_to_hc32(QT_NEXT_TERMINATE);
		td->qt_altnext = cpu_to_hc32(QT_NEXT_TERMINATE);
		token = (toggle << 31) | (0UL << 16) | (1U << 15) | (0 << 12) |
			(3 << 10) | ((usb_pipein(pipe) ? 0 : 1) << 8) | (0x80 << 0);
		td->qt_token = cpu_to_hc32(token);
		*tdp = cpu_to_hc32((unsigned long)td - td_offset);
		tdp = &td->qt_next;
	}

	gehci->qh_list->qh_link = cpu_to_hc32(((unsigned long)gehci->qh_busaddr) | QH_LINK_TYPE_QH);

	/* Flush data cache before handing the QH/TDs to EHCI. */
	flush_dcache_range(gehci->qh_list, sizeof(struct QH));
	flush_dcache_range(gehci->qh, sizeof(struct QH));
	flush_dcache_range(gehci->td[0], sizeof(struct qTD));
	flush_dcache_range(gehci->td[1], sizeof(struct qTD));
	flush_dcache_range(gehci->td[2], sizeof(struct qTD));
	usbsts = ehci_readl(&gehci->hcor->or_usbsts);
	ehci_writel(&gehci->hcor->or_usbsts, (usbsts & 0x3f));

	/* Enable async. schedule. */
	cmd = ehci_readl(&gehci->hcor->or_usbcmd);
	cmd |= CMD_ASE;
	ehci_writel(&gehci->hcor->or_usbcmd, cmd);
	ret = handshake((unsigned long *)&gehci->hcor->or_usbsts, STS_ASS, STS_ASS, 100L * 1000L);
	if(ret < 0)
	{
		ALERT(("EHCI fail timeout STS_ASS set (usbsts=%lx)", ehci_readl(&gehci->hcor->or_usbsts)));
		goto fail;
	}

	/* Wait for TDs to be processed. */
	ts = 0;
	vtd = td;
	do
	{
		/* Invalidate dcache */
		invalidate_dcache_range((void *)vtd, sizeof(struct qTD));
		token = hc32_to_cpu(vtd->qt_token);
		if(!(token & 0x80))
			break;
#ifdef TOSONLY
		ehci_mdelay_1_ikbd();
#else
		mdelay(1);
#endif
		ts++;
	}
	while(ts < timeout);

	/* Invalidate the buffer so the CPU sees data written by the EHCI (IN transfers) */
	if (buffer && length)
		invalidate_dcache_range(buffer, length);


	/* Check that the TD processing happened */
	if (token & 0x80) {
		DEBUG(("EHCI timed out on TD - token=%02lx", 0xff & token));
	}

	/* Disable async schedule. */
	cmd = ehci_readl(&gehci->hcor->or_usbcmd);
	cmd &= ~CMD_ASE;
	ehci_writel(&gehci->hcor->or_usbcmd, cmd);
	ret = handshake((unsigned long *)&gehci->hcor->or_usbsts, STS_ASS, 0, 100L * 1000L);
	if(ret < 0)
	{
		ALERT(("EHCI fail timeout STS_ASS reset (usbsts=%lx)", ehci_readl(&gehci->hcor->or_usbsts)));
		goto fail;
	}

	gehci->qh_list->qh_link = cpu_to_hc32(((unsigned long)gehci->qh_list_busaddr) | QH_LINK_TYPE_QH);
	if(!(token & 0x80))
	{
		DEBUG(("TOKEN=%lx", token));
		switch(token & 0xfc)
		{
			case 0:
				toggle = token >> 31;
				usb_settoggle(dev, usb_pipeendpoint(pipe), usb_pipeout(pipe), toggle);
				dev->status = 0;
				break;
			case 0x40:
				dev->status = USB_ST_STALLED;
				break;
			case 0xa0:
			case 0x20:
				dev->status = USB_ST_BUF_ERR;
				break;
			case 0x50:
			case 0x10:
				dev->status = USB_ST_BABBLE_DET;
				break;
			default:
				dev->status = USB_ST_CRC_ERR;
				if ((token & 0x40) == 0x40)
					dev->status |= USB_ST_STALLED;
				break;
		}
		dev->act_len = length - ((token >> 16) & 0x7fff);
		if (buffer != orig_buffer && bounce_is_in && dev->act_len > 0)
		{
			long copy_len = (dev->act_len < length) ? dev->act_len : length;
			memcpy(orig_buffer, buffer, copy_len);
		}
	}
	else
	{
		dev->act_len = 0;
		DEBUG(("dev=%ld, usbsts=0x%lx, p[1]=0x%lx, p[2]=0x%lx",
		 dev->devnum, ehci_readl(&gehci->hcor->or_usbsts), ehci_readl(&gehci->hcor->or_portsc[0]), ehci_readl(&gehci->hcor->or_portsc[1])));
	}
	if (bounce_buf != NULL)
		bounce_free(bounce_buf);

	unlock_usb(&gehci->job_in_progress);

#ifdef TOSONLY
	if (oldmode) SuperToUser(oldmode);
#endif
	return (dev->status != USB_ST_NOT_PROC) ? 0 : -1;
fail:
	if(ehci_readl(&gehci->hcor->or_usbsts) & STS_HSE) /* Host System Error */
	{
		ALERT(("EHCI Host System Error"));
		ehci_bus_error(gehci);
	}
#ifdef TOSONLY
	if (oldmode) SuperToUser(oldmode);
#endif
	if (bounce_buf != NULL)
		bounce_free(bounce_buf);
	unlock_usb(&gehci->job_in_progress);
	return -1;
}

static long ehci_submit_root(struct usb_device *dev, unsigned long pipe, void *buffer, long length, struct devrequest *req)
{
	unsigned char tmpbuf[4];
	unsigned short typeReq;
	void *srcptr = NULL;
	long len, srclen;
	unsigned long reg;
	unsigned long *status_reg;

	struct ehci *gehci = (struct ehci *)dev->controller->ucd_priv;

	if(le2cpu16(req->index) > CONFIG_SYS_USB_EHCI_MAX_ROOT_PORTS)
	{
		ALERT(("The request port(%d) is not configured", le2cpu16(req->index) - 1));
		DEBUG(("The request port(%d) is not configured", le2cpu16(req->index) - 1));
		return -1;
	}

#ifdef TOSONLY
	/* Reads/writes through gehci->hcor->or_portsc[] (PCI MMIO) below
	 * need supervisor mode on TOSONLY. Restore at every exit.
	 */
	unsigned long oldmode = (Super(1L) ? 0L: Super(0L));
#endif

	status_reg = (unsigned long *)&gehci->hcor->or_portsc[le2cpu16(req->index) - 1];
	srclen = 0;
	DEBUG(("ehci_submit_root req=%u (0x%x), type=%u (0x%x), value=%u, index=%u",
	 req->request, req->request, req->requesttype, req->requesttype, le2cpu16(req->value), le2cpu16(req->index)));
	typeReq = req->request | req->requesttype << 8;
	switch(typeReq)
	{
		case DeviceRequest | USB_REQ_GET_DESCRIPTOR:
			switch(le2cpu16(req->value) >> 8)
			{
				case USB_DT_DEVICE:
					DEBUG(("USB_DT_DEVICE request"));
					srcptr = &gehci->descriptor->device;
					srclen = 0x12;
					break;
				case USB_DT_CONFIG:
					DEBUG(("USB_DT_CONFIG config"));
					srcptr = &gehci->descriptor->config;
					srclen = 0x19;
					break;
				case USB_DT_STRING:
					DEBUG(("USB_DT_STRING config"));
					switch(le2cpu16(req->value) & 0xff)
					{
						case 0:	/* Language */
							srcptr = "\4\3\1\0";
							srclen = 4;
							break;
						case 1:	/* Vendor */
							srcptr = "\16\3N\0E\0C\0";
							srclen = 8;
							break;
						case 2:	/* Product */
							srcptr = "\52\3E\0H\0C\0I\0 \0H\0o\0s\0t\0 \0C\0o\0n\0t\0r\0o\0l\0l\0e\0r\0";
							srclen = 42;
							break;
						default:
							DEBUG(("unknown value DT_STRING %x",
							le2cpu16(req->value)));
							goto unknown;
					}
					break;
				default:
					DEBUG(("unknown value %x", le2cpu16(req->value)));
					goto unknown;
			}
			break;
		case USB_REQ_GET_DESCRIPTOR | ((USB_DIR_IN | USB_RT_HUB) << 8):
			switch(le2cpu16(req->value) >> 8)
			{
				case USB_DT_HUB:
					DEBUG(("USB_DT_HUB config"));
					srcptr = &gehci->descriptor->hub;
					srclen = 0x8;
					break;
				default:
					DEBUG(("unknown value %x", le2cpu16(req->value)));
					goto unknown;
			}
			break;
		case USB_REQ_SET_ADDRESS | (USB_RECIP_DEVICE << 8):
			DEBUG(("USB_REQ_SET_ADDRESS"));
			gehci->rootdev = le2cpu16(req->value);
			break;
		case DeviceOutRequest | USB_REQ_SET_CONFIGURATION:
			DEBUG(("USB_REQ_SET_CONFIGURATION"));
			/* Nothing to do */
			break;
		case USB_REQ_GET_STATUS | ((USB_DIR_IN | USB_RT_HUB) << 8):
			tmpbuf[0] = 1;	/* USB_STATUS_SELFPOWERED */
			tmpbuf[1] = 0;
			srcptr = tmpbuf;
			srclen = 2;
			break;
		case USB_REQ_GET_STATUS | ((USB_RT_PORT | USB_DIR_IN) << 8):
			memset(tmpbuf, 0, 4);
			reg = ehci_readl(status_reg);
			/* If we had flagged the port as on the companion, the
			 * hardware has since handed it back to us (PO=0), and
			 * either there is no device attached (CS=0) or a
			 * port-change has been marked (CSC=1), the previous
			 * hand-off scenario is no longer valid, unset
			 * the companion flag so this poll reports the real
			 * port state.
			 */
			if ((gehci->companion & (1 << (le2cpu16(req->index) - 1)))
			    && !(reg & EHCI_PS_PO)
			    && (!(reg & EHCI_PS_CS) || (reg & EHCI_PS_CSC)))
				gehci->companion &= ~(1 << (le2cpu16(req->index) - 1));
			/* Port is on the companion, either physically (PO=1) or
			 * logically pending hand-off (PO=0 but companion flagged).
			 * Either way, report nothing: the hub stack must not try
			 * to enumerate or reset it.
			 */
			if((reg & EHCI_PS_PO)
			   || (gehci->companion & (1 << (le2cpu16(req->index) - 1))))
			{
				srcptr = tmpbuf;
				srclen = 4;
				break;
			}
			if(reg & EHCI_PS_CS)
				tmpbuf[0] |= USB_PORT_STAT_CONNECTION;
			if(reg & EHCI_PS_PE)
				tmpbuf[0] |= USB_PORT_STAT_ENABLE;
			if(reg & EHCI_PS_SUSP)
				tmpbuf[0] |= USB_PORT_STAT_SUSPEND;
			if(reg & EHCI_PS_OCA)
				tmpbuf[0] |= USB_PORT_STAT_OVERCURRENT;
			if (reg & EHCI_PS_PR)
				tmpbuf[0] |= USB_PORT_STAT_RESET;
			if(reg & EHCI_PS_PP)
				tmpbuf[1] |= USB_PORT_STAT_POWER >> 8;
			if(ehci_is_TDI())
			{
				switch((reg >> 26) & 3)
				{
					case 0: break;
					case 1: tmpbuf[1] |= USB_PORT_STAT_LOW_SPEED >> 8; break;
					case 2:
					default: tmpbuf[1] |= USB_PORT_STAT_HIGH_SPEED >> 8; break;
				}
			}
			else
				tmpbuf[1] |= USB_PORT_STAT_HIGH_SPEED >> 8;
			if(reg & EHCI_PS_CSC)
				tmpbuf[2] |= USB_PORT_STAT_C_CONNECTION;
			if(reg & EHCI_PS_PEC)
				tmpbuf[2] |= USB_PORT_STAT_C_ENABLE;
			if(reg & EHCI_PS_OCC)
				tmpbuf[2] |= USB_PORT_STAT_C_OVERCURRENT;
			if(gehci->portreset & (1 << le2cpu16(req->index)))
				tmpbuf[2] |= USB_PORT_STAT_C_RESET;
			srcptr = tmpbuf;
			srclen = 4;
			break;
		case USB_REQ_SET_FEATURE | ((USB_DIR_OUT | USB_RT_PORT) << 8):
			reg = ehci_readl(status_reg);
			reg &= ~EHCI_PS_CLEAR;
			switch(le2cpu16(req->value))
			{
				case USB_PORT_FEAT_ENABLE:
					reg |= EHCI_PS_PE;
					ehci_writel(status_reg, reg);
					break;
				case USB_PORT_FEAT_POWER:
					if(HCS_PPC(ehci_readl(&gehci->hccr->cr_hcsparams)))
					{
						reg |= EHCI_PS_PP;
						ehci_writel(status_reg, reg);
					}
					break;
				case USB_PORT_FEAT_RESET:
					if((reg & (EHCI_PS_PE | EHCI_PS_CS)) == EHCI_PS_CS && !ehci_is_TDI() && EHCI_PS_IS_LOWSPEED(reg))
					{
						/* The port logically belongs to the companion from
						 * now on. If OHCI driver is already loaded we set
						 * PO=1. If not, we leave PO=0 and defer the hand-off
						 * until the companion registers.
						 */
						gehci->companion |= (1 << (le2cpu16(req->index) - 1));
						if (ehci_has_companion())
						{
							DEBUG(("port %d low speed --> companion", le2cpu16(req->index)));
							reg |= EHCI_PS_PO;
							ehci_writel(status_reg, reg);
						}
						else
						{
							DEBUG(("port %d low speed, no companion -- postponed",
							       le2cpu16(req->index)));
						}
						break;
					}
					else
					{
						int ret;

						reg |= EHCI_PS_PR;
						reg &= ~EHCI_PS_PE;
						ehci_writel(status_reg, reg);
						/*
						 * caller must wait, then call GetPortStatus
						 * usb 2.0 specification say 50 ms resets on root
						 */
						ehci_powerup_fixup(status_reg, &reg);
						ehci_writel(status_reg, reg & ~EHCI_PS_PR);
						/*
						* A host controller must terminate the reset
						* and stabilize the state of the port within
						* 2 milliseconds
						*/
						ret = handshake(status_reg, EHCI_PS_PR, 0,
								2 * 1000L);
						if (!ret) {
							/*
							 * If the port is connected but did not enable
							 * after reset, it is a full-speed device:
							 * release it to the companion controller.
							 */
							reg = ehci_readl(status_reg);
							if ((reg & (EHCI_PS_PE | EHCI_PS_CS)) == EHCI_PS_CS
							    && !ehci_is_TDI()) {
								/* See the LS branch above. Mark the port as belonging
								 * to the companion, and hand it off now or delay
								 * the hand-off until the OHCI driver is loaded.
								 */
								gehci->companion |= (1 << (le2cpu16(req->index) - 1));
								if (ehci_has_companion()) {
									DEBUG(("port %d full speed --> companion", le2cpu16(req->index)));
									reg = (reg & ~EHCI_PS_CLEAR) | EHCI_PS_PO;
									ehci_writel(status_reg, reg);
								} else {
									DEBUG(("port %d full speed, no companion -- postponed",
									       le2cpu16(req->index)));
								}
							} else {
								gehci->portreset |=
									1 << le2cpu16(req->index);
							}
						}
						else
							ALERT(("port(%d) reset error",
								le2cpu16(req->index) - 1));
					}
					break;
				default:
					DEBUG(("unknown feature %x", le2cpu16(req->value)));
					goto unknown;
			}
			/* unblock posted writes */
			(void)ehci_readl(&gehci->hcor->or_usbcmd);
			break;
		case USB_REQ_CLEAR_FEATURE | ((USB_DIR_OUT | USB_RT_PORT) << 8):
			reg = ehci_readl(status_reg);
			switch(le2cpu16(req->value))
			{
				case USB_PORT_FEAT_ENABLE:
					reg &= ~EHCI_PS_PE;
					break;
				case USB_PORT_FEAT_C_ENABLE:
					reg = (reg & ~EHCI_PS_CLEAR) | EHCI_PS_PE;
					break;
				case USB_PORT_FEAT_POWER:
					if(HCS_PPC(ehci_readl(&gehci->hccr->cr_hcsparams)))
						reg = reg & ~(EHCI_PS_CLEAR | EHCI_PS_PP);
				case USB_PORT_FEAT_C_CONNECTION:
					reg = (reg & ~EHCI_PS_CLEAR) | EHCI_PS_CSC;
					break;
				case USB_PORT_FEAT_OVER_CURRENT:
					reg = (reg & ~EHCI_PS_CLEAR) | EHCI_PS_OCC;
					break;
				case USB_PORT_FEAT_C_RESET:
					gehci->portreset &= ~(1 << le2cpu16(req->index));
					break;
				default:
					DEBUG(("unknown feature %x", le2cpu16(req->value)));
					goto unknown;
			}
			ehci_writel(status_reg, reg);
			/* unblock posted write */
			(void)ehci_readl(&gehci->hcor->or_usbcmd);
			break;
		default:
			DEBUG(("Unknown request"));
			goto unknown;
	}
#ifdef TOSONLY
	ehci_mdelay_1_ikbd();
#else
	mdelay(1);
#endif
	len = MIN3(srclen, le2cpu16(req->length), length);
	if(srcptr != NULL && len > 0)
		memcpy(buffer, srcptr, len);
	else
		DEBUG(("Len is 0"));
	dev->act_len = len;
	dev->status = 0;
#ifdef TOSONLY
	if (oldmode) SuperToUser(oldmode);
#endif
	return 0;
unknown:
	DEBUG(("requesttype=%x, request=%x, value=%x, index=%x, length=%x",
	 req->requesttype, req->request, le2cpu16(req->value), le2cpu16(req->index), le2cpu16(req->length)));
	dev->act_len = 0;
	dev->status = USB_ST_STALLED;
#ifdef TOSONLY
	if (oldmode) SuperToUser(oldmode);
#endif
	return -1;
}

static void hc_free_buffers(struct ehci *ehci)
{
	long i;
	if(ehci->descriptor != NULL)
	{
		kfree(ehci->descriptor);
		ehci->descriptor = NULL;
	}
	for(i = 0; i < 3; i++)
	{
		if(ehci->td_unaligned[i] != NULL)
		{
			kfree(ehci->td_unaligned[i]);
			ehci->td_unaligned[i] = NULL;
		}
	}
	if(ehci->qh_unaligned != NULL)
	{
		kfree(ehci->qh_unaligned);
		ehci->qh_unaligned = NULL;
	}
	if(ehci->qh_list_unaligned != NULL)
	{
		kfree(ehci->qh_list_unaligned);
		ehci->qh_list_unaligned = NULL;
	}
}

/*
 * Polling functions for the root hub (disabled by default, enable via -DEHCI_POLL in EHCIDEFS)
 */

#if defined(EHCI_POLL) && !defined(TOSONLY)
static void ehci_hub_poll_thread(void *);
static void ehci_hub_poll(PROC *proc, long dummy);

static void ehci_hub_poll(PROC *proc, long dummy)
{
	wake(WAIT_Q, (long)&ehci_hub_poll_thread);
}

static void ehci_hub_poll_thread(void *ptr)
{
	struct ehci *gehci = (struct ehci *)ptr;
	struct ucdif *ehci_uif = gehci->controller;

	for (;;)
	{
		usb_rh_wakeup(ehci_uif);
		addtimeout(1000L, ehci_hub_poll);
		sleep(WAIT_Q, (long)&ehci_hub_poll_thread);
	}

	kthread_exit(0);
}
#endif /* EHCI_POLL && !TOSONLY */

/*
 * IOCTL functions
 */

long usb_lowlevel_init(void *ucd_priv)
{
	long i, r;
	unsigned long reg;
	unsigned long cmd;

	struct ehci *gehci = (struct ehci*)ucd_priv;

#ifdef TOSONLY
	/* Enter supervisor mode for the whole init:
	 *  - ehci_bus_init() below issues PCI-BIOS calls,
	 *  - the EHCI MMIO window at gehci->hccr/hcor is supervisor-only,
	 *  - unlock_usb()'s cpushl burst (ColdFire) is supervisor-only.
	 */
	unsigned long oldmode = (Super(1L) ? 0L: Super(0L));
#endif

#ifdef __mcoldfire__
	/* Initialise job_in_progress such that both cache AND RAM hold 0.
	 * On ColdFire V4e, TAS bypasses the dcache: ehci_alloc_ucdif's
	 * memset only updated the cache, leaving kmalloc's garbage in RAM
	 * at the lock byte. The first lock_usb would read that garbage
	 * via TAS.
	 */
	unlock_usb(&gehci->job_in_progress);
#endif

	gehci->qh_list_unaligned = (struct QH *)kmalloc(sizeof(struct QH) + 32);
	if(gehci->qh_list_unaligned == NULL)
	{
		DEBUG(("QHs malloc failed"));
		goto super_fail;
	}
	gehci->qh_list = (struct QH *)(((unsigned long)gehci->qh_list_unaligned + 31) & ~31);
	memset(gehci->qh_list, 0, sizeof(struct QH));

	gehci->qh_unaligned = (struct QH *)kmalloc(sizeof(struct QH) + 32);
	if(gehci->qh_unaligned == NULL)
	{
		DEBUG(("QHs malloc failed"));
		goto super_fail;
	}
	gehci->qh = (struct QH *)(((unsigned long)gehci->qh_unaligned + 31) & ~31);
	memset(gehci->qh, 0, sizeof(struct QH));

	for(i = 0; i < 3; i++)
	{
		gehci->td_unaligned[i] = (struct qTD *)kmalloc(sizeof(struct qTD) + 32);
		if(gehci->td_unaligned[i] == NULL)
		{
			DEBUG(("TDs malloc failed"));
			goto super_fail;
		}
		gehci->td[i] = (struct qTD *)(((unsigned long)gehci->td_unaligned[i] + 31) & ~31);
		memset(gehci->td[i], 0, sizeof(struct qTD));
	}

	gehci->descriptor = (struct descriptor *)kmalloc(sizeof(struct descriptor));
	if(gehci->descriptor == NULL)
	{
		DEBUG(("decriptor malloc failed"));
		goto super_fail;
	}
	memcpy(gehci->descriptor, &rom_descriptor, sizeof(struct descriptor));

	if(ehci_bus_init(gehci))
	{
		goto super_fail;
	};

	gehci->hcor = (struct ehci_hcor *)((unsigned long)gehci->hccr + HC_LENGTH(ehci_readl(&gehci->hccr->cr_capbase)));

	/* Get bus addresses */
	r = ehci_bus_getaddr(gehci, (unsigned long)gehci->qh_list, (unsigned long *)&gehci->qh_list_busaddr);
	if(r < 0)
	{
		DEBUG(("Getting qh_list bus address failed"));
		goto super_fail;
	}

	r = ehci_bus_getaddr(gehci, (unsigned long)gehci->qh, (unsigned long *)&gehci->qh_busaddr);
	if(r < 0)
	{
		DEBUG(("Getting qh bus address failed"));
		goto super_fail;
	}

	for(i = 0; i < 3; i++)
	{
		r = ehci_bus_getaddr(gehci, (unsigned long)gehci->td[i], (unsigned long *)&gehci->td_busaddr[i]);
		if(r < 0)
		{
			DEBUG(("Getting td bus address failed"));
			goto super_fail;
		}
		gehci->td_offset[i] = (unsigned long)gehci->td[i] - (unsigned long)gehci->td_busaddr[i];
	}

	/* EHCI spec section 4.1 */
	if(ehci_reset(gehci) != 0)
	{
		goto super_fail;
	}
	/* Set head of reclaim list */
	gehci->qh_list->qh_link = cpu_to_hc32(((unsigned long)gehci->qh_list_busaddr) | QH_LINK_TYPE_QH);
	gehci->qh_list->qh_endpt1 = cpu_to_hc32((1UL << 15) | (USB_SPEED_HIGH << 12));
	gehci->qh_list->qh_curtd = cpu_to_hc32(QT_NEXT_TERMINATE);
	gehci->qh_list->qh_overlay.qt_next = cpu_to_hc32(QT_NEXT_TERMINATE);
	gehci->qh_list->qh_overlay.qt_altnext = cpu_to_hc32(QT_NEXT_TERMINATE);
	gehci->qh_list->qh_overlay.qt_token = cpu_to_hc32(0x40);

	flush_dcache_range(gehci->qh_list, sizeof(struct QH));

	/* Set async. queue head pointer. */
	ehci_writel(&gehci->hcor->or_asynclistaddr, (unsigned long)gehci->qh_list_busaddr);
	reg = ehci_readl(&gehci->hccr->cr_hcsparams);
	gehci->descriptor->hub.bNbrPorts = HCS_N_PORTS(reg);
	DEBUG(("Register %lx NbrPorts %d", reg, gehci->descriptor->hub.bNbrPorts));

	/* Port Indicators */
	if(HCS_INDICATOR(reg))
		gehci->descriptor->hub.wHubCharacteristics |= 0x80;
	/* Port Power Control */

	if(HCS_PPC(reg))
		gehci->descriptor->hub.wHubCharacteristics |= 0x01;
	/* Start the host controller. */
	cmd = ehci_readl(&gehci->hcor->or_usbcmd);

	/*
	 * Philips, Intel, and maybe others need CMD_RUN before the
	 * root hub will detect new devices (why?); NEC doesn't
	 */
	cmd &= ~(CMD_LRESET|CMD_IAAD|CMD_PSE|CMD_ASE|CMD_RESET);
	cmd |= CMD_RUN;
	ehci_writel(&gehci->hcor->or_usbcmd, cmd);

	/* take control over the ports */
	ehci_writel(&gehci->hcor->or_configflag, FLAG_CF);

	/* unblock posted write */
	cmd = ehci_readl(&gehci->hcor->or_usbcmd);
	mdelay(5);
	reg = HC_VERSION(ehci_readl(&gehci->hccr->cr_capbase));

#if defined(EHCI_POLL) && !defined(TOSONLY)
	r = kthread_create(NULL, ehci_hub_poll_thread, gehci, NULL, "ehci");
	if (r)
	{
		/* XXX todo -> exit gracefully */
		DEBUG(("can't create NetUSBee kernel thread"));
	}
#endif /* EHCI_POLL && !TOSONLY */

	/* turn on interrupts */
#ifdef EHCI_POLL
	ehci_writel(&gehci->hcor->or_usbintr, 0); /* polling mode: no hw interrupts */
#else
	ehci_writel(&gehci->hcor->or_usbintr, INTR_PCDE);
#endif

	gehci->rootdev = 0;
	gehci->ehci_inited = 1;

#ifdef TOSONLY
	if (oldmode) SuperToUser(oldmode);
#endif
	return 0;
super_fail:
#ifdef TOSONLY
	if (oldmode) SuperToUser(oldmode);
#endif
	hc_free_buffers(gehci);
	return -1;
}

long usb_lowlevel_stop(void *ucd_priv)
{
	unsigned long cmd;

	struct ehci *gehci = (struct ehci*)ucd_priv;

	if(!gehci->ehci_inited)
		return(0);
	/* turn off interrupts */
	ehci_writel(&gehci->hcor->or_usbintr, 0);

	/* stop the controller */
	cmd = ehci_readl(&gehci->hcor->or_usbcmd);
	cmd &= ~CMD_RUN;
	ehci_writel(&gehci->hcor->or_usbcmd, cmd);

	/* turn off all ports => todo */
	/* use the companions */
	ehci_writel(&gehci->hcor->or_configflag, 0);

	/* unblock posted write */
	cmd = ehci_readl(&gehci->hcor->or_usbcmd);
	ehci_reset(gehci);
	hc_free_buffers(gehci);
	gehci->ehci_inited = 0;

	ehci_bus_stop(gehci);

	return(0);
}

long submit_bulk_msg(struct usb_device *dev, unsigned long pipe, void *buffer, long length, long flags, unsigned long timeout)
{
	long ret, done, max;
	long dir_out = usb_pipeout(pipe);

	struct ehci *gehci = (struct ehci *)dev->controller->ucd_priv;

	if(usb_pipetype(pipe) != PIPE_BULK)
	{
		DEBUG(("non-bulk pipe (type=%lu)", usb_pipetype(pipe)));
		return -1;
	}

	/* We must to take care about not sending the host controller more data
	 * than it can digest, in perfect conditions of aligment max is 5 * 4k.
	 * (See EHCI specification 3.5.3)
	 */
	done= 0;
	while(done < length)
	{
		max = max_transfer_len(gehci, (unsigned char *) buffer + done);
		if (max < 0)
		{
			DEBUG(("error getting max transfer length (bulk message)"));
			return -1;
		}
		ret = ehci_submit_async(dev, pipe, (unsigned char *) buffer + done,
					max > length - done ? length - done : max,
					NULL, timeout);
		if (ret < 0)
		{
			DEBUG(("error on bulk message"));
			return ret;
		}
		else if (!dev->act_len)
			/* No data was transfered,
			 * return and let upper
			 * layers check why
			 */
			return 0;

		done += dev->act_len;

		if (!dir_out && dev->act_len < max)	/* short packet */
			break;
	}
	dev->act_len = done;

	return 0;

}

long submit_control_msg(struct usb_device *dev, unsigned long pipe, void *buffer, long length, struct devrequest *setup)
{
	struct ehci *gehci = (struct ehci *)dev->controller->ucd_priv;

	if(usb_pipetype(pipe) != PIPE_CONTROL)
	{
		DEBUG(("non-control pipe (type=%lu)", usb_pipetype(pipe)));
		return -1;
	}
	if(usb_pipedevice(pipe) == gehci->rootdev)
	{
		if(gehci->rootdev == 0)
			dev->speed = USB_SPEED_HIGH;
		return ehci_submit_root(dev, pipe, buffer, length, setup);
	}
	return ehci_submit_async(dev, pipe, buffer, length, setup, 5 * USB_CNTL_TIMEOUT);
}

long submit_int_msg(struct usb_device *dev, unsigned long pipe, void *buffer, long length, long interval)
{
	DEBUG(("submit_int_msg dev=%p, pipe=%lu, buffer=%p, length=%ld, interval=%ld", dev, pipe, buffer, length, interval));
	return -1;
}

/*
 * Inteface functions
 */

static long _cdecl
ehci_open(struct ucdif *u)
{
	return E_OK;
}

static long _cdecl
ehci_close(struct ucdif *u)
{
	return E_OK;
}

static long _cdecl
ehci_ioctl(struct ucdif *u, short cmd, long arg)
{
	long ret = E_OK;

	switch (cmd)
	{
		case FS_INFO:
		{
			*(long *)arg = (((long)VER_MAJOR << 16) | VER_MINOR);
			break;
		}
		case LOWLEVEL_INIT :
		{
			ret = usb_lowlevel_init (u->ucd_priv);
			break;
		}
		case LOWLEVEL_STOP :
		{
			ret = usb_lowlevel_stop (u->ucd_priv);
			break;
		}
		case SUBMIT_CONTROL_MSG :
		{
			struct control_msg *ctrl_msg = (struct control_msg *)arg;

			ret = submit_control_msg (ctrl_msg->dev, ctrl_msg->pipe,
						  ctrl_msg->data, ctrl_msg->size,
						  ctrl_msg->setup);
			break;
		}
		case SUBMIT_BULK_MSG :
		{
			struct bulk_msg *bulk_msg = (struct bulk_msg *)arg;

			ret = submit_bulk_msg (bulk_msg->dev, bulk_msg->pipe,
					       bulk_msg->data, bulk_msg->len,
					       bulk_msg->flags, bulk_msg->timeout);

			break;
		}
		case SUBMIT_INT_MSG :
		{
			struct int_msg *int_msg = (struct int_msg *)arg;

			ret = submit_int_msg(int_msg->dev, int_msg->pipe,
					     int_msg->buffer, int_msg->transfer_len,
					     int_msg->interval);

			break;
		}
#ifdef TOSONLY
		case GET_MAX_XFER_SIZE :
		{
			*(unsigned long *)arg = EHCI_TOS_BOUNCE_SIZE - EHCI_BOUNCE_BUF_ALIGN;
			break;
		}
#endif
		case COMPANION_ATTACHED :
		{
			ehci_release_pending_to_companion((struct ehci *)u->ucd_priv);
			break;
		}
		default:
		{
			return ENOSYS;
		}
	}
	return ret;
}

/*
 * Init functions
 */

char fail_kentry[] = "wrong kentry version";
char fail_probe[] = "probe failed";

long
ehci_alloc_ucdif(struct ucdif **u)
{
	struct ucdif *ehci_uif;

	if(!(*u = (struct ucdif *)kmalloc(sizeof(struct ucdif))))
		return -1;
	ehci_uif = *u;

	ehci_uif->next = 0;
	ehci_uif->api_version = USB_API_VERSION;
	ehci_uif->class = USB_CONTRLL;
	ehci_uif->lname = lname;
	ehci_uif->unit = 0;
	ehci_uif->flags = 0;
	ehci_uif->open = ehci_open;
	ehci_uif->close = ehci_close;
	ehci_uif->resrvd1 = 0;
	ehci_uif->ioctl = ehci_ioctl;
	ehci_uif->resrvd2 = 0;
	strcpy(ehci_uif->name, "ehci-pci");
	{
		/* gehci is allocate-once for the controller's lifetime (never
		 * kfree'd), so we over-allocate and align up without keeping
		 * the raw pointer.
		 */
		long ehci_padded = (sizeof(struct ehci) + M68K_CACHE_LINE_SIZE - 1)
		                   & ~((long)M68K_CACHE_LINE_SIZE - 1);
		void *raw = (void *)kmalloc(ehci_padded + M68K_CACHE_LINE_SIZE);
		if (raw == NULL)
			return -1;
		ehci_uif->ucd_priv = (void *)(((unsigned long)raw
		                               + M68K_CACHE_LINE_SIZE - 1)
		                              & ~((unsigned long)M68K_CACHE_LINE_SIZE - 1));
		memset(ehci_uif->ucd_priv, 0, sizeof(struct ehci));
	}

	return 0;
}

/* Entry function */

#ifdef TOSONLY
int init(int argc, char **argv, char **env);

int
init(int argc, char **argv, char **env)
#else

long _cdecl init_ucd (struct kentry *k, struct usb_module_api *uapi, char **reason)
#endif
{
	long ret;
#ifndef TOSONLY
	kentry	= k;
	api = uapi;

	if (check_kentry_version())
	{
		*reason = fail_kentry;
		return -1;
	}
#else
	/* Get USB cookie */
	if (!getcookie(_USB, (long *)&api))
	{
		(void)Cconws("EHCI: failed to get _USB cookie\r\n");
		return -1;
	}

	/* for precise mdelay/udelay relative to CPU power */
	set_tos_delay();
#endif
	ret = ehci_bus_probe();
	if (ret < 0)
	{
#ifndef TOSONLY
		*reason = fail_probe;
#endif
		return -1;
	}

	c_conws (MSG_BOOT);
	c_conws (MSG_GREET);

#ifdef TOSONLY
	c_conws("EHCI USB driver installed.\r\n");
	Ptermres(_PgmSize,0);
#endif

	return 0;
}
