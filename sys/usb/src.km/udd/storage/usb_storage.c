/*
 * Copyright (c) 2026 The FreeMiNT development team
 *
 * Modified for the FreeMiNT USB subsystem by David Galvez. 2010-2019
 * Modified for Atari by Didier Mequignon 2009
 *
 * Most of this source has been derived from the Linux USB
 * project:
 *   (c) 1999-2002 Matthew Dharm (mdharm-usb@one-eyed-alien.net)
 *   (c) 2000 David L. Brown, Jr. (usb-storage@davidb.org)
 *   (c) 1999 Michael Gee (michael@linuxspecific.com)
 *   (c) 2000 Yggdrasil Computing, Inc.
 *
 *
 * Adapted for U-Boot:
 *   (C) Copyright 2001 Denis Peter, MPL AG Switzerland
 *
 * For BBB support (C) Copyright 2003
 * Gary Jennejohn, DENX Software Engineering <garyj@denx.de>
 *
 * BBB support based on /sys/dev/usb/umass.c from
 * FreeBSD.
 *
 * This file is free software; you can redistribute it and/or
 * modify it under the terms of the GNU General Public License as
 * published by the Free Software Foundation; either version 2 of
 * the License, or (at your option) any later version.
 *
 * This file is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.	 See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program; if not, write to the Free Software
 * Foundation, Inc., 59 Temple Place, Suite 330, Boston,
 * MA 02111-1307 USA
 *
 */

/* Note:
 * Currently only the CBI transport protocoll has been implemented, and it
 * is only tested with a TEAC USB Floppy. Other Massstorages with CBI or CB
 * transport protocoll may work as well.
 */

#if 0
# define DEV_DEBUG	1
#endif

#ifndef TOSONLY
#include "mint/mint.h"
#include "libkern/libkern.h"
#include "mint/mdelay.h"
#else
#include "gem.h"
#endif
#include "../../global.h"

#include "part.h"
#include "scsi.h"
#include "xhdi.h"                   /* for PUN_XXX */

#include "mint/scsidrv.h"
#include "mint/endian.h"

#include "../../usb.h"
#include "../../usb_api.h"
#include "usb_storage.h"
#include "usb_scsidrv.h"
#include "transport.h"

#define MSG_VERSION "1.0"
char *drv_version = MSG_VERSION;

#define MSG_BUILDDATE	__DATE__

#define MSG_BOOT	\
	"\033p USB mass storage class driver " MSG_VERSION " \033q\r\n"

#define MSG_GREET	\
	"Ported, mixed and shaken by David Galvez.\r\n" \
	"Atari partition support by Roger Burrows.\r\n" \
	"SCSIDRV support by Alan Hourihane.\r\n" \
	"Compiled " MSG_BUILDDATE ".\r\n\r\n"

/*
 * Debug section
 */
//#define USB_STOR_DEBUG
//#define BBB_COMDAT_TRACE
//#define BBB_XPORT_TRACE

/****************************************************************************/
/* BEGIN kernel interface */

#ifndef TOSONLY
struct kentry	*kentry;
#else
extern unsigned long _PgmSize;
#endif
struct usb_module_api	*api;

/* END kernel interface */
/****************************************************************************/

/*
 * USB device interface
 */

static long	storage_ioctl		(struct uddif *, short, long);
static long	storage_probe		(struct usb_device *, unsigned int ifnum);
static long	storage_disconnect	(struct usb_device *);

static char lname[] = "USB mass storage class driver\0";

static struct uddif storage_uif =
{
	0,			/* *next */
	USB_API_VERSION,	/* API */
	USB_DEVICE,		/* class */
	lname,			/* lname */
	"storage",		/* name */
	0,			/* unit */
	0,			/* flags */
	storage_probe,		/* probe */
	storage_disconnect, 	/* disconnect */
	0,			/* resrvd1 */
	storage_ioctl,		/* ioctl */
	0,			/* resrvd2 */
};


/*
 * External prototypes
 */
extern long install_usb_stor	(long global_lun_id, unsigned long part_type,
					 unsigned long part_offset, unsigned long part_size,
					 char *vendor, char *revision, char *product);
extern long uninstall_usb_stor	(long global_lun_id, long logdrv);
extern long install_xhdi_driver(void);                         //xhdi.c
extern void install_vectors(void);                             //vectors.S
extern long XHDOSLimits(ushort which, ulong limit);
extern void init_polling(void);
#ifdef TOSONLY
extern short InqMagX(void);
extern long InqEmuTOS (void);
#endif

/*
 * External variables
 */
extern long dl_maxdrives;
extern short devices_to_poll_count;
#ifdef TOSONLY
extern short MagiC;
extern long EmuTOS;
extern SCSIDRV scsidrv;               /* from usb_scsidrv.c */
#endif

#define US_BBB_GET_MAX_LUN	0xfe

/* There is a copy of this struct for every logical device (LUN) */
block_dev_desc_t usb_block_desc[MAX_TOTAL_LUN_NUM];

struct bios_partitions
{
	unsigned long biosnum[32];		/* BIOS device number belonging this USB logical device (LUN) */
	short partnum;				/* Total number of partitions this device has */
};

static struct bios_partitions bios_part[MAX_TOTAL_LUN_NUM]; /* BIOS partitions per LUN */

/* There is a copy of this struct for every physical device */
struct mass_storage_dev mass_storage_dev[USB_MAX_STOR_DEV];

#ifdef TOSONLY
/* Semaphore to avoid polling LUN status while transfer is in process */
int transfer_running;

/* Global variables for tosdelay.c. Should be defined here to avoid
 * "multiple definition" errors from the linker with -fno-common.
 */
unsigned long loopcount_1_msec;
unsigned long delay_1usec;
#endif

#define DEFAULT_SECTOR_SIZE 2048

static unsigned char readbuf[DEFAULT_SECTOR_SIZE];

/* A copy of the BPBs in globally accessible memory. */
BPB *usb_global_bpb = NULL;

#define ATARI_PART_TBL_OFFSET   0x1c6
#define XGM                     0x0058474dL     /* '\0XGM' */
#define GEM                     0x0047454dL     /* '\0GEM' */
#define BGM                     0x0042474dL     /* '\0BGM' */
#define RAW                     0x00524157L     /* '\0RAW' */
#define F32                     0x00463332L     /* '\0F32' */


typedef struct {
	unsigned long id;           /* really 1-byte flag followed by GEM, BGM, or XGM */
	unsigned long start;        /* starting sector */
	unsigned long size;         /* size in sectors */
} atari_partition_t;


#define DOS_PART_TBL_OFFSET	0x1be
#define DOS_PART_MAGIC_OFFSET	0x1fe
#define DOS_PBR_FSTYPE_OFFSET	0x36
#define DOS_PBR_MEDIA_TYPE_OFFSET	0x15
#define DOS_MBR	0
#define DOS_PBR	1
#define DOS_FS_TYPE_OFFSET 0x36

typedef struct dos_partition
{
	unsigned char boot_ind;		/* 0x80 - active			*/
	unsigned char head;		/* starting head			*/
	unsigned char sector;		/* starting sector			*/
	unsigned char cyl;		/* starting cylinder			*/
	unsigned char sys_ind;		/* What partition type			*/
	unsigned char end_head;		/* end head				*/
	unsigned char end_sector;	/* end sector				*/
	unsigned char end_cyl;		/* end cylinder				*/
	unsigned long start4;		/* starting sector counting from 0	*/
	unsigned long size4;		/* nr of sectors in partition		*/
} dos_partition_t;

typedef struct disk_partition
{
	unsigned long type;
	unsigned long	start; /* # of first block in partition	*/
	unsigned long	size;  /* number of blocks in partition	*/
	unsigned long	blksz; /* block size in bytes			*/
} disk_partition_t;

/* Functions prototypes */
long 		usb_stor_get_info	(struct usb_device *, struct us_data *, block_dev_desc_t *);
long 		usb_stor_probe		(struct usb_device *, unsigned int, struct us_data *);
static long	error_no		(unsigned char asc);
long 		usb_stor_read		(long, unsigned long, unsigned long, void *);
long 		usb_stor_write		(long, unsigned long, unsigned long, void *);
void		usb_stor_eject		(long);
void		usb_stor_reset		(long);
block_dev_desc_t *	usb_stor_get_block_desc	(long);
struct mass_storage_dev	*usb_stor_get_dev_desc	(long);
void 		usb_storage_init	(void);
void		part_init		(long global_lun_id, block_dev_desc_t *block_desc);

/* --- Interface functions -------------------------------------------------- */

static long _cdecl
storage_ioctl (struct uddif *u, short cmd, long arg)
{
	return E_OK;
}
/* ------------------------------------------------------------------------- */

static unsigned long usb_get_max_lun(struct us_data *us)
{
	int len;
	ALLOC_CACHE_ALIGN_BUFFER(unsigned char, result, 1);
	len = usb_control_msg(us->pusb_dev,
			      usb_rcvctrlpipe(us->pusb_dev, 0),
			      US_BBB_GET_MAX_LUN,
			      USB_TYPE_CLASS | USB_RECIP_INTERFACE | USB_DIR_IN,
			      0, us->ifnum,
			      result, sizeof(char),
		      USB_CNTL_TIMEOUT * 5);
	DEBUG(("Get Max LUN -> len = %i, result = %li", len, (long) *result));
	return (len > 0) ? *result : 0;
}

block_dev_desc_t*
usb_stor_get_block_desc(long idx)
{
	return(idx < MAX_TOTAL_LUN_NUM) ? &usb_block_desc[idx] : NULL;
}

struct mass_storage_dev*
usb_stor_get_dev_desc(long idx)
{
	return(idx < USB_MAX_STOR_DEV) ? &mass_storage_dev[idx] : NULL;
}

void
init_part(block_dev_desc_t *block_desc)
{
	unsigned char *buffer = readbuf;

	if((block_desc->block_read(block_desc->global_lun_id, 0, 1, (unsigned long *)buffer) != 1)
	 || (buffer[DOS_PART_MAGIC_OFFSET + 0] != 0x55) || (buffer[DOS_PART_MAGIC_OFFSET + 1] != 0xaa))
	{
		return;
	}
	block_desc->part_type = PART_TYPE_DOS;
	DEBUG(("DOS partition table found"));
#ifdef USB_STOR_DEBUG
	{
		char buf[128];
		char build_str[64];
		long j;

		sprintf(buf, sizeof(buf), "\0");

		for(j = 0; j < 512; j++)
		{
			if((j & 15) == 0)
			{
				sprintf(build_str, sizeof(build_str), "%04x ", j);
				strcat(buf, build_str);
			}
			sprintf(build_str, sizeof(build_str), "%02x ", buffer[j]);
			strcat(buf, build_str);
			if((j & 15) == 15)
			{
				long k;
				for(k = j-15; k <= j; k++)
				{
					if(buffer[k] < ' ' || buffer[k] >= 127)
						strcat(buf, ".");
					else
					{
						sprintf(build_str, sizeof(build_str), "%c", buffer[k]);
						strcat(buf, build_str);
					}
				}
				DEBUG((buf));
				sprintf(buf, sizeof(buf), "\0");
			}
		}
	}
#endif
}

void
part_init(long global_lun_id, block_dev_desc_t *block_desc)
{
	long r;

	long part_num = 1;
	unsigned long part_type, part_offset, part_size;

	/* Now find partitions in this storage device */
	while (!fat_register_device(block_desc, part_num, &part_type,
				    &part_offset, &part_size))
	{
		/* install partition */
		r = install_usb_stor(global_lun_id, part_type, part_offset,
				     part_size, block_desc->vendor,
				     block_desc->revision, block_desc->product);
		if (r == -1) {
			DEBUG(("unable to install storage device\r\n"));
		}
		else
		{
			bios_part[global_lun_id].biosnum[part_num - 1] = r;
			bios_part[global_lun_id].partnum = part_num;
		}
		part_num++;
	}
	scsidrv_set_mediach(global_lun_id);
}

/*
 *	test for valid DOS or GEMDOS partition
 *	returns 1 if valid
 */
static int is_atari_partition(unsigned long type)
{
	type &= 0x00ffffffL;

#ifdef DEBUGGING_ROUTINES
	c_conws("Found partition ");
	hex_long(type);
	c_conws("\r\n");
#endif

	if ((type == GEM) || (type == XGM) || (type == BGM) || (type == RAW))
		return 1;
#ifdef TOSONLY
	if (MagiC >= 0x610 && type == F32)
		return 1;
#else
	if (type == F32)
		return 1;
#endif
	return 0;
}

static inline long
is_active_atari(long part_type)
{
	return (part_type & 0x01000000L);
}

static inline long
is_extended_atari(long part_type)
{
	return ((part_type&0x00ffffffL) == XGM);
}

/*
 * update info structure with data from partition entry
 */
static void
update_atari_info(long offset,atari_partition_t *pt, disk_partition_t *info)
{
	info->type = pt->id & 0x00ffffffL;
	info->blksz = 512;
	info->start = offset + be2cpu32(pt->start);
	info->size = be2cpu32(pt->size);
#ifdef DEV_DEBUG
	const char *extended = is_extended_atari(pt->id)?" Extd" : "";
#endif
	DEBUG(("Atari partition at offset 0x%lx, size 0x%lx, type 0x%lx%s",
			info->start, info->size, pt->id, extended));
}

/*
 *	extract partition info from chain of subpartitions within an XGM partition
 *
 *	on entry:	xgm_start = starting sector number of XGM partition
 *				part_num = number of first subpartition in XGM partition
 *				which_part = desired partition number
 *	returns:	-1	error (read failed)
 *				0	partition found, info has been filled in
 *				N	partition not found, next partition to process is N
 */
static long
get_partinfo_atari_extended(block_dev_desc_t *block_desc, long xgm_start, long part_num, long which_part, disk_partition_t *info)
{
	unsigned char *buffer = readbuf;
	atari_partition_t part[4], *pt;
	long i, offset = 0L;

	while(1)
	{
		if (block_desc->block_read(block_desc->global_lun_id, xgm_start+offset, 1, (unsigned long *)buffer) != 1)
		{
			DEBUG(("Can't read subpartition table on %d:%ld", block_desc->global_lun_id, xgm_start+offset));
			return -1;
		}

		memcpy(part,buffer+ATARI_PART_TBL_OFFSET,4*sizeof(atari_partition_t));

		for (i = 0, pt = part; i < 4; i++, pt++) {
			if (!is_active_atari(pt->id))
				continue;
			if (!is_atari_partition(pt->id))
				continue;

			/*
			 * links always follow the partition description, so if we get a link,
			 * we know we're finished with this subpartition.
			 */
			if (is_extended_atari(pt->id))
			{
				offset = be2cpu32(pt->start);
				break;
			}
			if (part_num == which_part)
			{
				update_atari_info(xgm_start+offset,pt,info);
				return 0;
			}
			part_num++;
		}
		if (i >= 4)				/* no more subdivisions */
			break;
	}

	return part_num;
}

/*
 * 	extract partition info for specified Atari-style partition
 *
 *  note that subpartitions of an extended partition are processed as they
 *  are encountered, rather than after all primary partitions as in MSDOS
 */
static long
get_partinfo_atari(block_dev_desc_t *block_desc, long part_num, long which_part, disk_partition_t *info)
{
	unsigned char *buffer = readbuf;
	atari_partition_t part[4], *pt;
	long i, rc;

	if (block_desc->block_read(block_desc->global_lun_id, 0, 1, (unsigned long *)buffer) != 1)
	{
		DEBUG(("Can't read partition table on %d:0", block_desc->global_lun_id));
		return -1;
	}

	pt = (atari_partition_t *)(buffer + ATARI_PART_TBL_OFFSET);
	if (is_active_atari(pt->id) && is_extended_atari(pt->id))
	{
		DEBUG(("Error: extended partition in slot0 of partition table on %d:0", block_desc->global_lun_id));
		return -1;
	}

	/* Process all partitions */
	memcpy(part,buffer+ATARI_PART_TBL_OFFSET,4*sizeof(atari_partition_t));

	for (i = 0, pt = part; i < 4; i++, pt++)
	{
		if (!is_active_atari(pt->id))
			continue;

		if (!is_atari_partition(pt->id))
			continue;

		if (is_extended_atari(pt->id))
		{
			rc = get_partinfo_atari_extended(block_desc, be2cpu32(pt->start), part_num, which_part, info);
			if (rc <= 0)
				return rc;
			part_num = rc;
			continue;
		}

		if (part_num == which_part)
		{
			update_atari_info(0L,pt,info);
			return 0;
		}
		part_num++;
	}

	return -1;
}

static inline long
is_extended_dos(long part_type)
{
	return(part_type == 0x5 || part_type == 0xf || part_type == 0x85);
}

/*
 * 	extract partition info for specified DOS-style partition
 */
static long
get_partinfo_dos(block_dev_desc_t *block_desc, long ext_part_sector, long relative, long part_num, long which_part, disk_partition_t *info)
{
	unsigned char *buffer = readbuf;
	dos_partition_t part[4], *pt;
	long i;

	if(block_desc->block_read(block_desc->global_lun_id, ext_part_sector, 1, (unsigned long *)buffer) != 1)
	{
		DEBUG(("Can't read partition table on %d:%ld", block_desc->global_lun_id, ext_part_sector));
		return -1;
	}

	if(buffer[DOS_PART_MAGIC_OFFSET] != 0x55 || buffer[DOS_PART_MAGIC_OFFSET + 1] != 0xaa)
	{
		DEBUG(("bad MBR sector signature 0x%02x%02x", buffer[DOS_PART_MAGIC_OFFSET], buffer[DOS_PART_MAGIC_OFFSET + 1]));
		return -1;
	}

	/* Process all primary/logical partitions */
	memcpy(part,buffer+DOS_PART_TBL_OFFSET,4*sizeof(dos_partition_t));

	/* Even with the 0x55aa signature (see above), this can still be NOT an MBR but a FAT boot sector.
	   Do it like Linux: Check the boot indicator and reject it if not 0x00 or 0x80 for all partitions. */
	for(i = 0, pt = part; i < 4; i++, pt++)
	{
		if ((pt->boot_ind != 0x00) && (pt->boot_ind != 0x80))
		{
			DEBUG(("bad MBR boot indicator 0x%02x for part %ld", pt->boot_ind, (long) i));
			return -1;
		}
	}

	for(i = 0, pt = part; i < 4; i++, pt++)
	{
		/* fdisk does not show the extended partitions that are not in the MBR */
		if((pt->sys_ind != 0) && (part_num == which_part) && !is_extended_dos(pt->sys_ind))
		{
			info->type = (unsigned long)pt->sys_ind;
			info->blksz = 512;
			info->start = ext_part_sector + le2cpu32(pt->start4);
			info->size = le2cpu32(pt->size4);
			DEBUG(("DOS partition at offset 0x%lx, size 0x%lx, type 0x%x %s",
					info->start, info->size, pt->sys_ind,
					(is_extended_dos(pt->sys_ind) ? " Extd" : "")));
			return 0;
		}
		/* Reverse engr the fdisk part# assignment rule! */
		if((ext_part_sector == 0 || pt->sys_ind != 0) && !is_extended_dos(pt->sys_ind))
			part_num++;
	}

	/* Process the extended partitions */
	for(i = 0, pt = part; i < 4; i++, pt++)
	{
		if(is_extended_dos(pt->sys_ind))
		{
			long lba_start = le2cpu32(pt->start4) + relative;
			return get_partinfo_dos(block_desc, lba_start, ext_part_sector == 0 ? lba_start : relative, part_num, which_part, info);
		}
	}
	return -1;
}

/*
 * 	extract partition info for specified partition
 *
 *  Note: the first partition is numbered as 1, not zero
 */
static long
get_partition_info_extended(block_dev_desc_t *block_desc, long ext_part_sector, long relative, long part_num, long which_part, disk_partition_t *info)
{
	unsigned char *buffer = readbuf;

	if(block_desc->block_read(block_desc->global_lun_id, 0, 1, (unsigned long *)buffer) != 1)
	{
		DEBUG(("Can't read boot sector from device %d", block_desc->global_lun_id));
		return -1;
	}

	/*
	* We lookup atari partitions first as they're identified with
	* specific code such as GEM, BGM etc.
	*/
	DEBUG(("Try looking up Atari MBR sector"));
	if (get_partinfo_atari(block_desc,part_num,which_part,info) == 0) {
		return 0;
	}

	if(buffer[DOS_PART_MAGIC_OFFSET] == 0x55 && buffer[DOS_PART_MAGIC_OFFSET+1] == 0xaa)
	{
		DEBUG(("found DOS MBR sector"));
		return get_partinfo_dos(block_desc,ext_part_sector,relative,part_num,which_part,info);
	}

	return -1;
}

/* Heuristic to determine if we have a FAT12/FAT16 boot sector.
 * Ideas from NT's fastfat.sys, though we're more lenient, because of Atari
 * floppys. Taken from the Lightning VME driver by Ingo Uhlemann/Christian Zietz.
 */
static long
is_fat_filesystem(const unsigned char* bootsector)
{
	unsigned char temp;

	/* bytes per sector must not be null */
	if (0 == (bootsector[0xb] | bootsector[0xc]))
		return 0;

	/* reserved sectors must not be null */
	if (0 == (bootsector[0xe] | bootsector[0xf]))
		return 0;

	/* sectors per cluster must be a power of 2 */
	temp = bootsector[0xd];
	if ((temp != 1) && (temp != 2) && (temp != 4) && (temp != 8) &&
		(temp != 16) && (temp != 32) && (temp != 64) && (temp != 128))
		return 0;

	/* number of FATs must be 1 or 2 */
	temp = bootsector[0x10];
	if ((temp != 1) && (temp != 2))
		return 0;

	/* accept this as a FAT FS */
	return 1;
}

long
fat_register_device(block_dev_desc_t *block_desc, long part_no, unsigned long *part_type, unsigned long *part_offset, unsigned long *part_size)
{
	unsigned char *buffer = readbuf;
	disk_partition_t info = { 0L, 0L, 0L, 0L };

	if(!block_desc->block_read) {
		return -1;
	}

	/* First we assume, there is a MBR */
	if(!get_partition_info_extended(block_desc, 0, 0, 1, part_no, &info))
	{
		*part_type = info.type;
		*part_offset = info.start;
		*part_size = info.size;
		return 0;
	}

	/* no MBR, check for PBR */
	if(block_desc->block_read(block_desc->global_lun_id, 0, 1, (unsigned long *)buffer) != 1)
	{
		DEBUG(("Can't read boot sector from device %d", block_desc->global_lun_id));
		return -1;
	}

	if((part_no == 1) && is_fat_filesystem(buffer))
	{
		/* ok, we assume we are on a PBR only */
		*part_type = 0;
		*part_offset = 0;
		*part_size = 0;
		return 0;
	}

	DEBUG(("Partition %ld not valid on device %d", part_no, block_desc->global_lun_id));
	return -1;
}


void
dev_print(block_dev_desc_t *block_desc)
{
#ifdef CONFIG_LBA48
	uint64_t lba512; /* number of blocks if 512bytes block size */
#else
	lbaint_t lba512;
#endif
	if(block_desc->type == DEV_TYPE_UNKNOWN)
	{
		DEBUG(("not available"));
		return;
	}
	if((block_desc->lba * block_desc->blksz) > 0L)
	{
		unsigned long mb, mb_quot, mb_rem, gb, gb_quot, gb_rem;
		lbaint_t lba = block_desc->lba;
		lba512 = (lba * (block_desc->blksz / 512));
		mb = (10 * lba512) / 2048;	/* 2048 = (1024 * 1024) / 512 MB */
		/* round to 1 digit */
		mb_quot	= mb / 10;
		mb_rem	= mb - (10 * mb_quot);
		UNUSED(mb_rem);
		gb = mb / 1024;
		gb_quot	= gb / 10;
		gb_rem	= gb - (10 * gb_quot);
		UNUSED(gb_rem);
#ifdef CONFIG_LBA48
		if(block_desc->lba48)
			DEBUG(("Supports 48-bit addressing"));
#endif
		DEBUG(("Capacity: %ld.%ld MB = %ld.%ld GB (%ld x %ld)", mb_quot, mb_rem, gb_quot, gb_rem, (unsigned long)lba, block_desc->blksz));
	}
	else
	{
		DEBUG(("Capacity: not available\r\n"));
	}
}



static long
usb_stor_irq(struct usb_device *dev)
{
	struct us_data *us;
	us = (struct us_data *)dev->privptr;
	if(us->ip_wanted)
		us->ip_wanted = 0;
	return 0;
}

#ifdef CONFIG_USB_BIN_FIXUP
/*
 * Some USB storage devices queried for SCSI identification data respond with
 * binary strings, which if output to the console freeze the terminal. The
 * workaround is to modify the vendor and product strings read from such
 * device with proper values (as reported by 'usb info').
 *
 * Vendor and product length limits are taken from the definition of
 * block_dev_desc_t in include/part.h.
 */
static void
usb_bin_fixup(struct usb_device_descriptor descriptor, unsigned char vendor[], unsigned char product[])
{
	const unsigned char max_vendor_len = 40;
	const unsigned char max_product_len = 20;
	if(descriptor.idVendor == 0x0424 && descriptor.idProduct == 0x223a)
	{
		strncpy((char *)vendor, "SMSC", max_vendor_len);
		strncpy((char *)product, "Flash Media Cntrller", max_product_len);
	}
}
#endif /* CONFIG_USB_BIN_FIXUP */

static long
error_no(unsigned char asc)
{
	switch (asc) {
		case 0x00 : return 0;
		case 0x02 : return ESPIPE;
		case 0x03 : return EWRITE;
		case 0x04 : return EBUSY;
		case 0x0C : return EWRITE;
		case 0x10 : return ECRC;
		case 0x11 : return EREAD;
		case 0x20 : return EUKCMD;
		case 0x27 : return EROFS;
		case 0x28 : return ECHMEDIA;
		case 0x3A : return ENOMEDIUM;
		default : return EIO;
	}
}

#define USB_MAX_READ_BLK 65535 /* SCSI command read/write(10) max. block transfer */

/* returns block count or negative error code */
long
usb_stor_read(long global_lun_id, unsigned long blknr, unsigned long blkcnt, void *buffer)
{
	unsigned long start, blks, transferlen;
	unsigned short smallblks;
	unsigned char *buf_addr = buffer;
	unsigned char lun;
	long retry;
	long error_code = 0;
	DLONG id;
	short *handle;
	ulong maxlen;
	char sense[18];


	if(blkcnt == 0)
		return 0;

	global_lun_id &= 0xff;
	/* Setup  device */
	DEBUG(("usb_read: dev %ld ", global_lun_id));
	usb_disable_asynch(1); /* asynch transfer not allowed */

	id.hi = 0;
	id.lo = usb_block_desc[global_lun_id].storage_dev_id;
	handle = (short *)SCSIDRV_Open(SCSIDRV_USB_BUS, &id, &maxlen);
	if ((long)handle < 0)
	{
		DEBUG(("usb_stor_read: SCSIDRV_Open failed %ld", (long)handle));
		usb_disable_asynch(0);
		return -1;
	}

	lun = usb_block_desc[global_lun_id].local_lun_id;
	start = blknr;
	blks = blkcnt;

	DEBUG(("usb_read: dev %ld startblk %lx, blccnt %lx buffer %lx", global_lun_id, start, blks, (long)buf_addr));

	do
	{
		/* Max transfer length calculation */
		unsigned long max_blk = USB_MAX_READ_BLK; /* Max SCSI limit (blocks) */
		unsigned long limit_bytes =
			mass_storage_dev[usb_block_desc[global_lun_id].storage_dev_id].max_xfer_bytes; /* Max USB HCD limit (bytes) */
		unsigned long blksz = usb_block_desc[global_lun_id].blksz; /* LUN block size */
		retry = 2;
		if (limit_bytes && blksz)
		{
			unsigned long limit_blk = limit_bytes / blksz; /* USB HCD limit in blocks */
			if (limit_blk && limit_blk < max_blk)
				max_blk = limit_blk;
		}
		else if (USB_STOR_DEFAULT_MAX_XFER_BLK < max_blk) /* If the HCD didn't expose a limit, use the default */
		{
			max_blk = USB_STOR_DEFAULT_MAX_XFER_BLK;
		}
		smallblks = (blks > max_blk) ? (unsigned short)max_blk : (unsigned short)blks;
retry_it:
		transferlen = usb_block_desc[global_lun_id].blksz * smallblks;
		memset(sense, 0, sizeof(sense));
		if(usb_read_10(handle, lun, start, smallblks, buf_addr, transferlen, sense))
		{
			DEBUG(("Read ERROR"));

			error_code = error_no((unsigned char)sense[12]);

			if (retry-- && ! error_code)
				goto retry_it;

			memset(buf_addr, 0xaa, transferlen);
			blkcnt -= blks;
			/* No sense data but the call failed: surface a
			 * read error so the caller doesn't mistake the
			 * returned blkcnt for a success count.
			 */
			if (!error_code)
				error_code = EREAD;
			break;
		}
		start += smallblks;
		blks -= smallblks;
		buf_addr += transferlen;
	}
	while(blks != 0);
	DEBUG(("usb_read: end startblk %lx, blccnt %x buffer %lx", start, smallblks, (long)buf_addr));
	SCSIDRV_Close(handle);
	usb_disable_asynch(0); /* asynch transfer allowed */
	return (error_code)?error_code:blkcnt;
}

long
usb_stor_write(long global_lun_id, unsigned long blknr, unsigned long blkcnt, void *buffer)
{
	unsigned long start, blks, transferlen;
	unsigned short smallblks;
	unsigned char *buf_addr = buffer;
	unsigned char lun;
	long retry;
	long error_code = 0;
	DLONG id;
	short *handle;
	ulong maxlen;
	char sense[18];

	if(blkcnt == 0)
		return 0;
	global_lun_id &= 0xff;
	/* Setup  device */
	DEBUG(("usb_write: dev %ld ", global_lun_id));
	usb_disable_asynch(1); /* asynch transfer not allowed */

	id.hi = 0;
	id.lo = usb_block_desc[global_lun_id].storage_dev_id;
	handle = (short *)SCSIDRV_Open(SCSIDRV_USB_BUS, &id, &maxlen);
	if ((long)handle < 0)
	{
		DEBUG(("usb_stor_write: SCSIDRV_Open failed %ld", (long)handle));
		usb_disable_asynch(0);
		return -1;
	}

	lun = usb_block_desc[global_lun_id].local_lun_id;
	start = blknr;
	blks = blkcnt;

	DEBUG(("usb_write: dev %ld startblk %lx, blccnt %lx buffer %lx", global_lun_id, start, blks, (long)buf_addr));

	do
	{
		/* Max transfer length calculation */
		unsigned long max_blk = USB_MAX_READ_BLK; /* Max SCSI limit (blocks) */
		unsigned long limit_bytes =
			mass_storage_dev[usb_block_desc[global_lun_id].storage_dev_id].max_xfer_bytes; /* Max USB HCD limit (bytes) */
		unsigned long blksz = usb_block_desc[global_lun_id].blksz; /* LUN block size */
		retry = 2;
		if (limit_bytes && blksz)
		{
			unsigned long limit_blk = limit_bytes / blksz; /* USB HCD limit in blocks */
			if (limit_blk && limit_blk < max_blk)
				max_blk = limit_blk;
		}
		else if (USB_STOR_DEFAULT_MAX_XFER_BLK < max_blk) /* If the HCD didn't expose a limit, use the default */
		{
			max_blk = USB_STOR_DEFAULT_MAX_XFER_BLK;
		}
		smallblks = (blks > max_blk) ? (unsigned short)max_blk : (unsigned short)blks;
retry_it:
		transferlen = usb_block_desc[global_lun_id].blksz * smallblks;
		memset(sense, 0, sizeof(sense));

		if(usb_write_10(handle, lun, start, smallblks, buf_addr, transferlen, sense))
		{
			DEBUG(("Write ERROR"));

			error_code = error_no((unsigned char)sense[12]);

			if (retry-- && ! error_code)
				goto retry_it;

			memset(buf_addr, 0xaa, transferlen);
			blkcnt -= blks;
			/* No sense data but the call failed: surface a
			 * write error so the caller doesn't mistake the
			 * returned blkcnt for a success count.
			 */
			if (!error_code)
				error_code = EWRITE;
			break;
		}
		start += smallblks;
		blks -= smallblks;
		buf_addr += transferlen;
	}
	while(blks != 0);
	DEBUG(("usb_write: end startblk %lx, blccnt %x buffer %lx", start, smallblks, (long)buf_addr));
	SCSIDRV_Close(handle);
	usb_disable_asynch(0); /* asynch transfer allowed */

	return (error_code)?error_code:blkcnt;
}

/* Probe to see if a new device is actually a Storage device */
long
usb_stor_probe(struct usb_device *dev, unsigned int ifnum, struct us_data *ss)
{
	struct usb_interface *iface;
	struct usb_endpoint_descriptor *ep_desc;
	long i;
	unsigned long flags = 0;
	long protocol = 0;
	long subclass = 0;

	/* let's examine the device now */
	iface = &dev->config.if_desc[ifnum];

	DEBUG(("iVendor 0x%x iProduct 0x%x", dev->descriptor.idVendor, dev->descriptor.idProduct));

	/* Patch devices....
	*/

	/* Floppy drives seem to cause problems with CBI transport. Use CB instead. */
	if ((iface->desc.bInterfaceProtocol == US_PR_CBI) && (iface->desc.bInterfaceSubClass == US_SC_UFI))
	{
		protocol = US_PR_CB;
		subclass = US_SC_UFI;
	}

	if (dev->descriptor.bDeviceClass != 0 ||
			iface->desc.bInterfaceClass != USB_CLASS_MASS_STORAGE ||
			iface->desc.bInterfaceSubClass < US_SC_MIN ||
			iface->desc.bInterfaceSubClass > US_SC_MAX) {
		/* if it's not a mass storage, we go no further */
		return 0;
	}
	memset(ss, 0, sizeof(struct us_data));
	/* At this point, we know we've got a live one */
	DEBUG(("USB Mass Storage device detected"));
	DEBUG(("Protocol: %x SubClass: %x", iface->desc.bInterfaceProtocol,
					    iface->desc.bInterfaceSubClass ));
	/* Initialize the us_data structure with some useful info */
	ss->flags = flags;
	ss->ifnum = ifnum;
	ss->pusb_dev = dev;
	ss->attention_done = 0;
	/* If the device has subclass and protocol, then use that.  Otherwise,
	 * take data from the specific interface.
	 */
	if(subclass) {
		ss->subclass = subclass;
		ss->protocol = protocol;
	} else {
		ss->subclass = iface->desc.bInterfaceSubClass;
		ss->protocol = iface->desc.bInterfaceProtocol;
	}
	/* set the handler pointers based on the protocol */
	DEBUG(("Transport: "));
	switch(ss->protocol)
	{
		case US_PR_CB:
			DEBUG(("Control/Bulk"));
			ss->transport = usb_stor_CB_transport;
			ss->transport_reset = usb_stor_CB_reset;
			break;
		case US_PR_CBI:
			DEBUG(("Control/Bulk/Interrupt"));
			ss->transport = usb_stor_CB_transport;
			ss->transport_reset = usb_stor_CB_reset;
			break;
		case US_PR_BULK:
			DEBUG(("Bulk/Bulk/Bulk"));
			ss->transport = usb_stor_BBB_transport;
			ss->transport_reset = usb_stor_BBB_reset;
			break;
		default:
			ALERT(("USB Storage Transport unknown / not yet implemented"));
			return 0;
			break;
	}
	/*
	 * We are expecting a minimum of 2 endpoints - in and out (bulk).
	 * An optional interrupt is OK (necessary for CBI protocol).
	 * We will ignore any others.
	 */
	DEBUG(("Number of endpoints: %d", iface->desc.bNumEndpoints));
	for (i = 0; i < iface->desc.bNumEndpoints; i++) {
		ep_desc = &iface->ep_desc[i];
		/* is it an BULK endpoint? */
		if ((ep_desc->bmAttributes &
			USB_ENDPOINT_XFERTYPE_MASK) == USB_ENDPOINT_XFER_BULK) {
			if (ep_desc->bEndpointAddress & USB_DIR_IN)
				ss->ep_in = ep_desc->bEndpointAddress &
						USB_ENDPOINT_NUMBER_MASK;
			else
				ss->ep_out =
					ep_desc->bEndpointAddress &
					USB_ENDPOINT_NUMBER_MASK;
		}
		/* is it an interrupt endpoint? */
		if ((ep_desc->bmAttributes &
			USB_ENDPOINT_XFERTYPE_MASK) == USB_ENDPOINT_XFER_INT) {
			ss->ep_int = ep_desc->bEndpointAddress &
						USB_ENDPOINT_NUMBER_MASK;
			ss->irqinterval = ep_desc->bInterval;
		}
	}
	DEBUG(("Endpoints In %d Out %d Int %d", ss->ep_in, ss->ep_out, ss->ep_int));
	/* Do some basic sanity checks, and bail if we find a problem */
	if (usb_set_interface(dev, iface->desc.bInterfaceNumber, 0) ||
		!ss->ep_in || !ss->ep_out ||
		(ss->protocol == US_PR_CBI && ss->ep_int == 0)) {
		DEBUG(("Problems with device"));
		return 0;
	}
	/* set class specific stuff */
	/* We only handle certain protocols.  Currently, these are
	 * the only ones.
	 * The SFF8070 accepts the requests used in u-boot
	 */
	if(ss->subclass != US_SC_UFI &&
		ss->subclass != US_SC_SCSI &&
		ss->subclass != US_SC_8020 &&
		ss->subclass != US_SC_8070)
	{
		DEBUG(("Sorry, protocol %d not yet supported.", ss->subclass));
		ALERT(("Sorry, protocol %d not yet supported.", ss->subclass));
		return 0;
	}
	if(ss->ep_int)
	{
		/* we had found an interrupt endpoint, prepare irq pipe
		 * set up the IRQ pipe and handler
		 */
		ss->irqinterval = (ss->irqinterval > 0) ? ss->irqinterval : 255;
		ss->irqpipe = usb_rcvintpipe(ss->pusb_dev, (long)ss->ep_int);
		ss->irqmaxp = usb_maxpacket(dev, ss->irqpipe);
		dev->irq_handle = usb_stor_irq;
	}
	dev->privptr = (void *)ss;
	return 1;
}

long
usb_stor_get_info(struct usb_device *dev, struct us_data *ss, block_dev_desc_t *block_desc)
{
	unsigned char perq, modi;
	ALLOC_CACHE_ALIGN_BUFFER(unsigned long, cap, 2);
	ALLOC_CACHE_ALIGN_BUFFER(unsigned char, usb_stor_buf, 36);
	unsigned long *capacity, *blksz;
	DLONG id;
	unsigned long maxlen;
	short *handle;
	long storage_dev_id;
	long ret = -1;

	DEBUG(("usb_stor_get_info()"));

#if 0
	/* for some reasons a couple of devices would not survive this reset */
	if(
	 /* Sony USM256E */
	 (dev->descriptor.idVendor == 0x054c && dev->descriptor.idProduct == 0x019e)
	 /* USB007 Mini-USB2 Flash Drive */
	 || (dev->descriptor.idVendor == 0x066f && dev->descriptor.idProduct == 0x2010)
	 /* SanDisk Corporation Cruzer Micro 20044318410546613953 */
	 || (dev->descriptor.idVendor == 0x0781 && dev->descriptor.idProduct == 0x5151)
	 /* SanDisk Corporation U3 Cruzer Micro 1/4GB Flash Drive 000016244373FFB4 */
	 || (dev->descriptor.idVendor == 0x0781 && dev->descriptor.idProduct == 0x5406)
	)
	{
		DEBUG(("usb_stor_get_info: skipping RESET.."));
	}
	else {
		ss->transport_reset(ss);
	}
#endif

	/* Find the mass_storage_dev index for this us_data */
	for (storage_dev_id = 0; storage_dev_id < USB_MAX_STOR_DEV; storage_dev_id++) {
		if (&mass_storage_dev[storage_dev_id].usb_stor == ss)
			break;
	}
	if (storage_dev_id >= USB_MAX_STOR_DEV)
		return -1;

	id.hi = 0;
	id.lo = (ulong)storage_dev_id;

	handle = (short *)SCSIDRV_Open(SCSIDRV_USB_BUS, &id, &maxlen);

	if ((long)handle < 0)
		return -1;

	block_desc->priv = dev;
	block_desc->target = dev->devnum;

	if (usb_inquiry(handle, block_desc->local_lun_id, usb_stor_buf))
		goto cleanup;
	perq = usb_stor_buf[0];
	modi = usb_stor_buf[1];

	/* skip unknown devices */
	if((perq & 0x1f) == 0x1f) {
		goto cleanup;
	}

	/* drive is removable */
	if((modi&0x80) == 0x80)
		block_desc->removable = 1;
	memcpy(&block_desc->vendor[0], &usb_stor_buf[8], 8);
	memcpy(&block_desc->product[0], &usb_stor_buf[16], 16);
	memcpy(&block_desc->revision[0], &usb_stor_buf[32], 4);
	block_desc->vendor[8] = 0;
	block_desc->product[16] = 0;
	block_desc->revision[4] = 0;
	DEBUG(("Vendor: %s Rev: %s Prod: %s", block_desc->vendor, block_desc->revision, block_desc->product));
#ifdef CONFIG_USB_BIN_FIXUP
	usb_bin_fixup(dev->descriptor, (uchar *)block_desc->vendor, (uchar *)block_desc->product);
#endif /* CONFIG_USB_BIN_FIXUP */
	DEBUG(("ISO Vers %x, Response Data %x", usb_stor_buf[2], usb_stor_buf[3]));
	if (usb_test_unit_ready(handle, block_desc->local_lun_id, 10))
	{
		DEBUG(("Device NOT ready"));
		if(block_desc->removable == 1)
		{
			block_desc->type = perq;
		}
		ret = 0;
		goto cleanup;
	}

	memset(&cap[0], 0, 8);
	if (usb_read_capacity(handle, block_desc->local_lun_id, &cap[0]) != 0)
	{
		DEBUG(("READ_CAP ERROR"));
		cap[0] = 2880;
		cap[1] = 0x200;
	}
	DEBUG(("Read Capacity returns: 0x%lx, 0x%lx", cap[0], cap[1]));
# if 0
	if(cap[0] > (0x200000 * 10)) /* greater than 10 GByte */
		cap[0] >>= 16;
# endif
	cap[0] = cpu2be32(cap[0]);
	cap[1] = cpu2be32(cap[1]);
	/* this assumes bigendian! */
	cap[0] += 1;
	capacity = &cap[0];
	blksz = &cap[1];
	DEBUG(("Capacity = 0x%lx, blocksz = 0x%lx", *capacity, *blksz));
	block_desc->lba = *capacity;
	block_desc->blksz = *blksz;
	block_desc->type = perq;
	block_desc->ready = 1;
	block_desc->sw_ejected = 0;

	/* write-protection */
	/* request 8 bytes, the size of the mode parameter header
	 * write protection support is enabled just by getting the header
	 * bit 7 of byte 3 set to 1 indicate write protected
	 *
	 * like Linux we use MODE SENSE (6) if the subclass is Transparent SCSI
	 * as some USB sticks are known to fail otherwise
	 * in contrast, USB floppy drives (UFI subclass) want MODE SENSE (10)
	 */
	if ((block_desc->type == DEV_TYPE_HARDDISK) && (ss->subclass == US_SC_SCSI))
		usb_mode_sense_6(handle, block_desc->local_lun_id, 0x3F, 0x00, 8, usb_stor_buf);
	else
		usb_mode_sense_10(handle, block_desc->local_lun_id, 0x3F, 0x00, 8, usb_stor_buf);

#if 0 /* Why? */
	init_part(block_desc);
	DEBUG(("partype: %d", block_desc->part_type));
#endif
	ret = 1;
cleanup:
	SCSIDRV_Close(handle);
	return ret;
}

void
usb_stor_reset(long i)
{
	memset(&usb_block_desc[i], 0, sizeof(block_dev_desc_t));
	usb_block_desc[i].target = 0xff;
	usb_block_desc[i].local_lun_id = 0xff;
	usb_block_desc[i].if_type = IF_TYPE_USB;
	usb_block_desc[i].global_lun_id = i;
	usb_block_desc[i].storage_dev_id = 0xff;
	usb_block_desc[i].part_type = PART_TYPE_UNKNOWN;
	usb_block_desc[i].type = DEV_TYPE_UNKNOWN;
	usb_block_desc[i].ready = 0;
	usb_block_desc[i].removable = 0;
	usb_block_desc[i].block_read = usb_stor_read;
	usb_block_desc[i].block_write = usb_stor_write;
}

void
usb_stor_eject(long device)
{
#ifndef TOSONLY
	long storage_dev_id = usb_block_desc[device].storage_dev_id;
	long lun = usb_block_desc[device].local_lun_id;
#endif
	char product[20+1];

	if (usb_block_desc[device].sw_ejected)
	{
		DEBUG(("USB mass storage device was already ejected %ld",device));
		return;
	}
	usb_block_desc[device].sw_ejected = 1;

	long idx = bios_part[device].partnum;
	while (idx > 0) {
		uninstall_usb_stor(device, bios_part[device].biosnum[idx - 1]);
		idx--;
	}
	bios_part[device].partnum = 0;
	scsidrv_set_mediach(device);

	strncpy(product, usb_block_desc[device].product, PRODUCT_STRING_LENGTH);
#ifndef TOSONLY
	ALERT(("USB Mass Storage Device (%ld) LUN (%ld) ejected: %s", storage_dev_id, lun, product));
#endif
}


/*******************************************************************************
 *
 *
 */
static long
storage_disconnect(struct usb_device *dev)
{
	long i, f = 0, how_many_luns = 0, is_floppy = 0;

	for (i = 0; i < USB_MAX_STOR_DEV; i++)
	{
		if (dev->devnum == mass_storage_dev[i].target) {
			mass_storage_dev[i].target = 0xff;

			if (mass_storage_dev[i].usb_stor.subclass == US_SC_UFI)
				is_floppy = 1;
		}
	}

	for (i = 0; i < MAX_TOTAL_LUN_NUM; i++)
	{
		if (dev->devnum == usb_block_desc[i].target)
		{
			usb_stor_reset(i);

			long idx;
			for (idx = 1; idx <= bios_part[i].partnum; idx++) {
				uninstall_usb_stor(i, bios_part[i].biosnum[idx - 1]);
			}
			how_many_luns++;
			bios_part[i].partnum = 0;
			f = 1;
		}
	}

	if (!f)
	{
		/* Probably the device has been already disconnected by software (XHEject) */
		DEBUG(("USB mass storage device was already disconnected"));
		return -1;
	}

	if (how_many_luns > 1 || enable_single_lun_mediach || (enable_flop_mediach && is_floppy))
		devices_to_poll_count--;

	ALERT(("USB Storage Device disconnected: (%ld) %s", dev->devnum, dev->prod));

	return 0;
}


/*******************************************************************************
 *
 *
 */
static long
storage_probe(struct usb_device *dev, unsigned int ifnum)
{
	long i, r, lun, global_lun_id;
	bool device_handled = FALSE;

	if(dev == NULL)
		return -1;

	for (i = 0; i < USB_MAX_STOR_DEV; i++)
	{
		if (mass_storage_dev[i].target == 0xff)
		{
			break;
		}
	}

	/* if storage device */
	if(i == USB_MAX_STOR_DEV)
	{
		ALERT(("Max USB Storage Device reached: %d stopping", USB_MAX_STOR_DEV));
		return -1;
	}

	usb_disable_asynch(1); /* asynch transfer not allowed */

	if(!usb_stor_probe(dev, ifnum, &mass_storage_dev[i].usb_stor)) {
		usb_disable_asynch(0); /* asynch transfer allowed */
		return -1; /* It's not a storage device */
	}

	mass_storage_dev[i].target = dev->devnum;

	/* Get the HCD's max trasnfer limit. ENOSYS from older HCDs is expected
	 * and leaves max_xfer_bytes=0, which falls back to the default limit
	 */
	{
		struct ucdif *ucd = dev->controller;
		unsigned long limit_bytes = 0;
		if ((*ucd->ioctl)(ucd, GET_MAX_XFER_SIZE, (long)&limit_bytes) == E_OK)
			mass_storage_dev[i].max_xfer_bytes = limit_bytes;
		else
			mass_storage_dev[i].max_xfer_bytes = 0;
	}

	/* Optical drives need extra time to settle */
	if (mass_storage_dev[i].usb_stor.subclass == US_SC_8020)
		mdelay(2000);

	for (global_lun_id = 0; i < MAX_TOTAL_LUN_NUM; global_lun_id++)
	{
		if (usb_block_desc[global_lun_id].target == 0xff)
		{
			break;
		}
	}

	mass_storage_dev[i].num_luns = usb_get_max_lun(&mass_storage_dev[i].usb_stor);

	for (lun = 0;
		lun <= mass_storage_dev[i].num_luns &&
		lun < MAX_LUN_NUM_PER_DEV &&
		global_lun_id < MAX_TOTAL_LUN_NUM;
		lun++) {
		/* ok, it is a storage device
		 * get info and fill it in
		 */
		usb_block_desc[global_lun_id].local_lun_id = lun;
		r = usb_stor_get_info(dev, &mass_storage_dev[i].usb_stor, &usb_block_desc[global_lun_id]);
		if(r < 0) {
			/* There was an error, invalidate entry */
			usb_stor_reset(global_lun_id);
			continue;
		}

		/* Supported device types: hard disks, CD-ROMs, and floppy drives (UFI subclass) */
		if ((usb_block_desc[global_lun_id].type & 0x1f) != DEV_TYPE_HARDDISK
		   && (usb_block_desc[global_lun_id].type & 0x1f) != DEV_TYPE_CDROM
		   && mass_storage_dev[i].usb_stor.subclass != US_SC_UFI) {
			usb_stor_reset(global_lun_id);
			continue;
		}

		usb_block_desc[global_lun_id].storage_dev_id = i;
		mass_storage_dev[i].usb_block_desc[lun] = &usb_block_desc[global_lun_id];

		/* Only init partitions when LUN is ready.
		 * Skip partition scanning for CD-ROMs.
		 */
		if (r > 0 && (usb_block_desc[global_lun_id].type & 0x1f) != DEV_TYPE_CDROM)
			part_init(global_lun_id, &usb_block_desc[global_lun_id]);

		device_handled = TRUE;

		do {
			global_lun_id++;
		} while (usb_block_desc[global_lun_id].target != 0xff && global_lun_id < MAX_TOTAL_LUN_NUM);
	}

	/* By default, poll multi-LUN devices; polling floppy drives and
	 * single-LUN devices is optional and can be enabled by the user.
	 */
	if ((mass_storage_dev[i].num_luns > 0 || enable_single_lun_mediach ||
		(enable_flop_mediach && mass_storage_dev[i].usb_stor.subclass == US_SC_UFI)) && device_handled)
		init_polling();

	usb_disable_asynch(0); /* asynch transfer allowed */

	if (device_handled)
		return 0;
	else
		return -1;
}

void
usb_storage_init(void)
{
	unsigned char i;

	for (i = 0; i < USB_MAX_STOR_DEV; i++)
	{
		mass_storage_dev[i].target = 0xff;
	}

	for(i = 0; i < MAX_TOTAL_LUN_NUM; i++)
	{
		usb_stor_reset(i);
	}
}

#define AHDI        0x41484449L     /* 'AHDI' */
extern USB_PUN_INFO pun_usb;                                //xhdi.c
#define PUN_PTR	(*((PUN_INFO **) 0x516L))

#ifdef TOSONLY
/*
 * the following routine is stolen from FreeMiNT's pun.c module
 */
#define bufl0	(*(BCB **)0x4b2L)
#define bufl1	(*(BCB **)0x4b6L)

#define BCB	struct _bcb
BCB
{
	BCB		*b_link;	/* next bcb (API)          */
	char	filler[12];	/* not relevant            */
	char	*b_bufr;	/* pointer to buffer (API) */
};

static PUN_INFO pun_ahdi;

/*
 * this routine checks if an AHDI structure exists.  if it does, and it
 * is suitable, its address is returned.  otherwise, this routine installs
 * a new one and returns that address.
 *
 * it assumes that the existing buffer pool uses 512-byte buffers (the
 * logical sector size for floppies), unless an AHDI structure with a
 * version number of 3.00 or greater exists.  in this case, the size of
 * the existing buffers is taken from the existing AHDI structure.
 */
static PUN_INFO *install_pun(void)
{
	PUN_INFO *pun;
	BCB *bcb;
	long bufsiz, bufcnt = 0L;
	long old_bufsiz = 512L;
	char *bufptr;

	bufsiz = XHDOSLimits(XH_DL_SECSIZ,0);

	memset(&pun_ahdi,0x00,sizeof(PUN_INFO));
	memset(&pun_ahdi.pun,0xff,16);

	pun = PUN_PTR;
	if (pun)
		if (pun->cookie == AHDI)
			if (pun->cookie_ptr == &(pun->cookie))
				if (pun->version_num >= 0x300)
					old_bufsiz = pun->max_sect_siz;

	/* see if we can use the existing buffer pool */
	if (bufsiz <= old_bufsiz)
		return pun;

	/*
	 * allocate new buffers for BCB chains
	 */
	for (bcb = bufl0; bcb; bcb = bcb->b_link)
		bufcnt++;
	for (bcb = bufl1; bcb; bcb = bcb->b_link)
		bufcnt++;
	bufptr = (char *)kmalloc(bufcnt*bufsiz);
	if (!bufptr)
		return NULL;
	memset(bufptr, 0, bufcnt*bufsiz);

	/* if an AHDI struct is installed update only the max sector size */
	if (pun)
		pun->max_sect_siz = bufsiz;
	else {
		pun = &pun_ahdi;
		pun->cookie = AHDI;
		pun->cookie_ptr = &pun->cookie;
		pun->version_num = 0x0300;
		pun->max_sect_siz = bufsiz;
		PUN_PTR = pun;
	}

	/*
	 * copy existing buffers to new ones, updating the BCBs
	 */
	for (bcb = bufl0; bcb; bcb = bcb->b_link) {
		memcpy(bufptr,bcb->b_bufr,old_bufsiz);
		bcb->b_bufr = bufptr;
		bufptr += bufsiz;
	}
	for (bcb = bufl1; bcb; bcb = bcb->b_link) {
		memcpy(bufptr,bcb->b_bufr,old_bufsiz);
		bcb->b_bufr = bufptr;
		bufptr += bufsiz;
	}

	return pun;
}
#endif

PUN_INFO *get_pun(void)
{
	PUN_INFO *pun;
#ifdef TOSONLY
	long ret = 0;
#endif

#ifndef TOSONLY
	pun = PUN_PTR;
	if (pun)
		if (pun->cookie == AHDI)
			if (pun->cookie_ptr == &(pun->cookie))
				if (pun->version_num >= 0x300) {
					return pun;
				}
	return NULL;
#else
	/* goto supervisor mode because of drvbits & handlers */
	if (!Super(1L))
		ret = Super(0L);

	/*
	 * install PUN_INFO if necessary (i.e. no hard disk driver loaded)
	 */
	pun = install_pun();

	if (ret)
		SuperToUser(ret);

	return pun;
#endif
}

#ifdef TOSONLY
int init(void);
int
init (void)
#else
long _cdecl init_udd (struct kentry *k, struct usb_module_api *uapi, long arg, long reason)
#endif
{
	PUN_INFO *pun_ptr;
	long ret = 0;

#ifndef TOSONLY
	kentry	= k;
	api	= uapi;

	if (check_kentry_version())
		return -1;
#endif

	c_conws (MSG_BOOT);
	c_conws (MSG_GREET);
	DEBUG (("%s: enter init", __FILE__));

#ifdef TOSONLY
	/* GET _USB COOKIE to REGISTER */
	if (!getcookie(_USB, (long *)&api)) {
		(void)Cconws("STORAGE failed to get _USB cookie\r\n");
		return -1;
	}
	/* for precise mdelay/udelay relative to CPU power */
	set_tos_delay();

	/* Are we running on MagiC */
	MagiC = InqMagX();

	/* Are we running on EmuTOS */
	EmuTOS = InqEmuTOS();
#endif

	pun_ptr = get_pun();
	if (!pun_ptr) {
#ifdef TOSONLY
		c_conws("Failed to initialize, out of memory\r\n");
#else
		c_conws("Failed to initialize, PUN info not available.\r\n");
#endif
		return -1;
	}

	/*
	 * Initialize USB_PUN_INFO
	 */
	if (pun_usb.cookie != AHDI) {
		pun_usb.cookie = AHDI;
		pun_usb.cookie_ptr = &pun_usb.cookie;
		pun_usb.puns = 0;
		pun_usb.version_num = 0x0300;
		pun_usb.max_sect_siz = pun_ptr->max_sect_siz;
		memset(pun_usb.pun,0xff,dl_maxdrives); /* mark all puns invalid */
	}

	/* Allocate memory for copy of BPBs in globally accessible memory. */
	/* Note: usb_get_bpb will check for NULL prior to using this. */
#ifndef TOSONLY
	usb_global_bpb = (BPB*)m_xalloc(MAX_LOGICAL_DRIVE * sizeof(BPB), 0x20|0);
#else
	usb_global_bpb = NULL;
#endif

	usb_storage_init();

#ifdef TOSONLY
	if (!Super(1L))
		ret = Super(0L);
#endif
	install_vectors();
	install_xhdi_driver();
	install_scsidrv();
#ifdef TOSONLY
	if (ret)
		SuperToUser((void *)ret);
#endif

	ret = udd_register(&storage_uif);
	if (ret)
	{
		DEBUG (("%s: udd register failed!", __FILE__));
		return -1;
	}

	DEBUG (("%s: udd register ok", __FILE__));

#ifdef TOSONLY
	c_conws("USB storage driver installed.\r\n");

	Ptermres(_PgmSize,0);
#endif

	return 0;
}
