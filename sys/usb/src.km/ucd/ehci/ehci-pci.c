/*
 * Copyright (c) 2026 The FreeMiNT development team
 *
 * Adapted for FreeMiNT by David Galvez 2014
 * Ported for Atari by Didier Mequignon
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

#include "mint/pcibios.h"
#include "mint/pci_ids.h"

#include "../../global.h"

#ifndef TOSONLY
#include "mint/mint.h"
#include "mint/time.h"
#include "arch/timer.h"
#include "mint/mdelay.h"
#endif

#include "mint/endian.h"

#include "../../usb.h"
#include "../../usb_api.h"

#include "ehci.h"

/*
 * External definitions
 */

extern struct usb_module_api   *api;

extern void ehci_int_handle_asm(void);
extern void flush_dcache_range(const void *, long);

#ifdef TOSONLY
extern long pcibios_installed;

extern int pcibios_init(void);

static void is_firebee (void);
#endif

/*
 * Function prototypes
 */
long ehci_pci_init	(void *);
void ehci_pci_stop	(struct ehci *);
long ehci_pci_probe	(void);
long ehci_pci_reset	(struct ehci *);
void ehci_pci_error	(struct ehci *);
unsigned long ehci_pci_getaddr	(struct ehci *, unsigned long, unsigned long *);

struct ehci_pci {
	long handle;				/* PCI BIOS */
	const struct pci_device_id *ent;
};

struct pci_device_id ehci_usb_pci_table[] = {
	{ PCI_VENDOR_ID_NEC, PCI_DEVICE_ID_NEC_USB_2,
	  PCI_ANY_ID, PCI_ANY_ID, PCI_CLASS_SERIAL_USB_EHCI, 0, 0 }, /* NEC PCI EHCI module ids */
	{ PCI_VENDOR_ID_PHILIPS, PCI_DEVICE_ID_PHILIPS_ISP1561_2,
	  PCI_ANY_ID, PCI_ANY_ID, PCI_CLASS_SERIAL_USB_EHCI, 0, 0 }, /* Philips 1561 PCI EHCI module ids */
	/* Please add supported PCI EHCI controller ids here */
	{ 0, 0, 0, 0, 0, 0, 0 }
};

struct ehci_bus ehci_bus = {
	.init = ehci_pci_init,
	.stop = ehci_pci_stop,
	.probe = ehci_pci_probe,
	.reset = ehci_pci_reset,
	.error = ehci_pci_error,
	.getaddr = ehci_pci_getaddr,
};

#ifdef TOSONLY
machine_type machine;

static void is_firebee (void)
{
	long mch = 0, cf = 0;

	/* Get _MCH cookie */
	if (!getcookie(COOKIE__MCH, &mch))
	{
		(void)Cconws("USB: Failed to get _MCH cookie\r\n");
	}

	/* If _MCH is Falcon and _CF_ present we assume the machine is a FireBee */
	if ((mch == FALCON) && getcookie(COOKIE__CF_, &cf))
		machine = machine_firebee;
}
#endif

void
ehci_pci_error(struct ehci *gehci)
{
	unsigned short status = Fast_read_config_word(((struct ehci_pci *)gehci->bus)->handle, PCISR);
#if !defined(DEV_DEBUG) && defined(TOSONLY)
	UNUSED(status);
#endif
	ALERT(("EHCI Host System Error, controller usb-%s disabled\r\n(SR:0x%04x%s%s%s%s%s%s)", gehci->slot_name, status & 0xFFFF,
	 status & 0x8000 ? ", Parity error" : "", status & 0x4000 ? ", Signaled system error" : "", status & 0x2000 ? ", Received master abort" : "",
	 status & 0x1000 ? ", Received target abort" : "", status & 0x800 ? ", Signaled target abort" : "", status & 0x100 ? ", Data parity error" : ""));
}

long
ehci_pci_reset(struct ehci *gehci)
{
	if (machine == machine_firebee)
	{
		if((((struct ehci_pci *)gehci->bus)->ent->vendor == PCI_VENDOR_ID_NEC)
		 && (((struct ehci_pci *)gehci->bus)->ent->device == PCI_DEVICE_ID_NEC_USB_2))
		{
			DEBUG(("ehci_reset set 48MHz clock"));
			Write_config_longword(((struct ehci_pci *)gehci->bus)->handle, 0xE4, 0x20); // oscillator
		}
	}
	return 0;
}

long
ehci_pci_init(void *ucd_priv)
{
	unsigned long usb_base_addr = 0xFFFFFFFF;

	PCI_RSC_DESC *pci_rsc_desc;

	struct ehci *gehci = (struct ehci*)ucd_priv;
	if(!((struct ehci_pci *)gehci->bus)->handle) /* for restart USB cmd */
		return(-1);

	pci_rsc_desc = (PCI_RSC_DESC *)Get_resource(((struct ehci_pci *)gehci->bus)->handle); /* USB OHCI */
	if((long)pci_rsc_desc >= 0)
	{
		unsigned short flags;
		do
		{
			DEBUG(("PCI USB descriptors: flags 0x%04x start 0x%08lx \r\n offset 0x%08lx dmaoffset 0x%08lx length 0x%08lx",
			 pci_rsc_desc->flags, pci_rsc_desc->start, pci_rsc_desc->offset, pci_rsc_desc->dmaoffset, pci_rsc_desc->length));
			if(!(pci_rsc_desc->flags & FLG_IO))
			{
				if(usb_base_addr == 0xFFFFFFFF)
				{
					usb_base_addr = pci_rsc_desc->start;
					gehci->hccr = (struct ehci_hccr *)(pci_rsc_desc->offset + pci_rsc_desc->start);
					gehci->dma_offset = pci_rsc_desc->dmaoffset;
					if((pci_rsc_desc->flags & FLG_ENDMASK) == ORD_MOTOROLA)
						gehci->big_endian = 0; /* hardware makes swapping intel -> motorola */
					else
						gehci->big_endian = 1; /* driver must swap intel -> motorola */
				}
			}
			flags = pci_rsc_desc->flags;
			pci_rsc_desc = (PCI_RSC_DESC *)((unsigned long)pci_rsc_desc->next + (unsigned long)pci_rsc_desc);
		}
		while(!(flags & FLG_LAST));
	}
	else
	{
		return(-1); /* get_resource error */
	}
	if(usb_base_addr == 0xFFFFFFFF)
	{
		return(-1);
	}
	if(((struct ehci_pci *)gehci->bus)->handle && ((((struct ehci_pci *)gehci->bus)->ent) != NULL))
	{
		switch(((struct ehci_pci *)gehci->bus)->ent->vendor)
		{
			case PCI_VENDOR_ID_NEC: gehci->slot_name = "uPD720101"; break;
			case PCI_VENDOR_ID_PHILIPS: gehci->slot_name = "isp1561"; break;
			default: gehci->slot_name = "generic"; break;
		}
	}
#if !defined(EHCI_POLL) && !defined(TOSONLY)
	/* hook interrupt handler */
	Hook_interrupt(((struct ehci_pci *)gehci->bus)->handle, (void *)ehci_int_handle_asm, (unsigned long *)gehci);
#endif
	return 0;
}

void ehci_pci_stop(struct ehci *gehci)
{
#if !defined(EHCI_POLL) && !defined(TOSONLY)
	Unhook_interrupt(((struct ehci_pci *)gehci->bus)->handle);
#endif
}

long
ehci_pci_probe(void)
{
	short index;
	long err;

	long handle;
	struct pci_device_id *board;
	struct ucdif *ehci_uif = NULL;

#ifdef TOSONLY
	if (pcibios_init())
		return -1;

	/* Check if we are in a FireBee */
	is_firebee();
#endif

	if(pcibios_installed == 0)
	{
		ALERT(("PCI-BIOS not found. You need a PCI-BIOS to use this driver"));
		return -1;
	}

	/* PCI devices detection */
	index = 0;

	do
	{
		handle = Find_pci_device(0x0000FFFFL, index++);
		if(handle >= 0)
		{
			unsigned long id = 0;
			err = Read_config_longword(handle, PCIIDR, &id);
			/* test USB devices */
			if((err >= 0))
			{
				unsigned long class;
				if(Read_config_longword(handle, PCIREV, &class) >= 0
				   && ((class >> 16) == PCI_CLASS_SERIAL_USB))
				{
					if((class >> 8) == PCI_CLASS_SERIAL_USB_EHCI)
					{
						board = ehci_usb_pci_table; /* compare table */
						while(board->vendor)
						{
							if((board->vendor == (id & 0xFFFF))
							    && (board->device == (id >> 16)))
							{
								struct usb_device *root_hub_dev = NULL;
								err = ehci_alloc_ucdif(&ehci_uif);
								if (err < 0)
									break;

								struct ehci *gehci = (struct ehci *)ehci_uif->ucd_priv;
								gehci->bus = (struct ehci_pci *)kmalloc (sizeof(struct ehci_pci));
								((struct ehci_pci *)gehci->bus)->handle = handle;
								((struct ehci_pci *)gehci->bus)->ent = board;

								/* assign an interface */
								gehci->controller = ehci_uif;
								err = ucd_register(ehci_uif, &root_hub_dev);
								if (err)
								{
									DEBUG (("%s: ucd register failed!", __FILE__));
									gehci->controller = NULL;
									break;
								}
								DEBUG (("%s: ucd register ok", __FILE__));
							}
							board++;
						}
					}
				}
			}
		}
	}
	while(handle >= 0);

	return 0;
}

#ifndef TOSONLY
static void _cdecl ehci_int_handle_tophalf(PROC *process, long arg)
{
	struct ehci *gehci = (struct ehci *)arg;
	if (gehci)
	{
		/* Re-enable PCD interrupt: hub is about to process pending changes */
		unsigned long intr_en = ehci_readl(&gehci->hcor->or_usbintr);
		ehci_writel(&gehci->hcor->or_usbintr, intr_en | (unsigned long)STS_PCD);
		usb_rh_wakeup(gehci->controller);
	}
}

long ehci_interrupt_handle(long param, long biosparam)
{
	struct ehci *ehci = (struct ehci *)param;
	unsigned long status;

	/* flush data cache */
	flush_dcache_range(ehci, sizeof(struct ehci));

	status = ehci_readl(&ehci->hcor->or_usbsts);
	status &= ehci_readl(&ehci->hcor->or_usbintr);
	if (!status)
		return biosparam; /* not our interrupt */

	/* Acknowledge all status bits to stop the interrupt line being re-asserted */
	ehci_writel(&ehci->hcor->or_usbsts, status);

	if(status & STS_PCD) /* port change detect */
	{
		unsigned long reg = ehci_readl(&ehci->hccr->cr_hcsparams);
		unsigned long i = HCS_N_PORTS(reg);
		int need_wakeup = 0;
		while(i--)
		{
			unsigned long pstatus = ehci_readl(&ehci->hcor->or_portsc[i]);
			if(pstatus & EHCI_PS_PO)
				continue;
			if(ehci->companion & (1 << i))
			{
				/* When a disconnect occurs on a port controlled
				 * by the companion HC, the disconnect event is
				 * detected by both the companion and the EHCI port
				 * ownership control. Then the port ownership is
				 * immediately returned to the EHCI controller.
				 *
				 * Hardware has done that, PO is clear and the
				 * port is ours again. Unset the companion flag.
				 */
				DEBUG(("EHCI IRQ: port %ld returned by HW, PORTSC=%08lx",
				       (long)i, pstatus));
				ehci->companion &= ~(1 << i);
			}
			if(pstatus & EHCI_PS_CSC)
			{
				need_wakeup = 1;
			}
		}
		if (need_wakeup)
		{
			/*
			 * Mask PCDE: while CSC is set, hardware re-asserts PCD on
			 * every RTE, triggering an IRQ storm.  The tophalf re-enables
			 * PCDE after scheduling the hub to clear CSC.
			 */
			unsigned long intr_en = ehci_readl(&ehci->hcor->or_usbintr);
			ehci_writel(&ehci->hcor->or_usbintr, intr_en & ~(unsigned long)STS_PCD);
			TIMEOUT *t = addroottimeout(0L, ehci_int_handle_tophalf, 0x1);
			if(t)
				t->arg = (long)ehci;
		}
	}

	/* PCI_BIOS specification: if interrupt was for us set D0.0 */
	return 1;
}
#endif /* TOSONLY */

unsigned long ehci_pci_getaddr(struct ehci *gehci, unsigned long addr, unsigned long *pciaddr)
{
	long status;
	PCI_CONV_ADR cr;

	status = Virt_to_bus(((struct ehci_pci *)gehci->bus)->handle, addr, (struct pci_conv_adr *)&cr);
	if (status != PCI_SUCCESSFUL)
			return -1;

	*pciaddr = cr.adr;
	return 0;
}
