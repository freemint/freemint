/*
 * Copyright (c) 2026 The FreeMiNT development team
 *
 * SCSI command wrappers for the USB mass storage driver.
 *
 * This file is free software; you can redistribute it and/or
 * modify it under the terms of the GNU General Public License as
 * published by the Free Software Foundation; either version 2 of
 * the License, or (at your option) any later version.
 *
 * This file is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the
 * GNU General Public License for more details.
 */

#ifndef TOSONLY
#include "mint/mint.h"
#include "libkern/libkern.h"
#include "mint/mdelay.h"
#else
#include "gem.h"
#endif
#include "../../global.h"

#include "scsi.h"

#include "mint/scsidrv.h"

#include "../../usb.h"
#include "usb_scsidrv.h"

static long usb_start_stop_unit(short *handle, unsigned char lun, unsigned char start);

long
usb_inquiry(short *handle, unsigned char lun, void *buf)
{
	DEBUG(("usb_inquiry()"));

	SCSICMD parms;
	char cmd[12];
	char sense[18];
	long ret;

	memset(cmd, 0, sizeof(cmd));
	cmd[0] = SCSI_INQUIRY;
	cmd[1] = lun << 5;
	cmd[4] = 36;

	parms.handle      = handle;
	parms.cmd         = cmd;
	parms.cmdlen      = 12;
	parms.buf         = buf;
	parms.transferlen = 36;
	parms.sense       = sense;
	parms.timeout     = USB_CNTL_TIMEOUT * 4;  /* scsidrv_In multiplies by 5: 2000ms actual */
	parms.flags       = 0;

	memset(sense, 0, sizeof(sense));
	ret = SCSIDRV_In(&parms);

	if (ret == NOSCSIERROR)
		return 0;

	/* On first access after device reset, some devices (usually USB floppy
	 * drives) report UNIT ATTENTION (sense key 0x06):
	 *
	 * - CB transport would normally issue REQUEST SENSE automatically after
	 * every command, but we suppress it for INQUIRY, the data transfer
	 * already succeeded, and surfacing transient UNIT ATTENTION here would
	 * turn a successful INQUIRY into a spurious failure.
	 *
	 * - BBB protocol, SCSIDRV populates the sense buffer and returns
	 * S_CHECK_COND, the loop below retries to clear the condition.
	 *
	 * Transport errors are retried internally by SCSIDRV
	 */
	{
		int retries = 5;
		while (ret == S_CHECK_COND && (sense[2] & 0x0f) == SENSE_UNIT_ATTENTION && retries--) {
			DEBUG(("usb_inquiry: UNIT ATTENTION, retrying (%d left)", retries));
			memset(sense, 0, sizeof(sense));
			ret = SCSIDRV_In(&parms);
			if (ret == NOSCSIERROR)
				return 0;
		}
	}

	DEBUG(("usb_inquiry error: ret=%ld sense=[%02x %02x %02x]", ret,
		(unsigned char)sense[2], (unsigned char)sense[12], (unsigned char)sense[13]));
	return -1;
}

long
usb_request_sense(short *handle, unsigned char lun, char *sense_buf)
{
	DEBUG(("usb_request_sense()"));

	SCSICMD parms;
	unsigned char cmd[12];
	char sense[18];

	memset(cmd, 0, sizeof(cmd));
	cmd[0] = SCSI_REQ_SENSE;
	cmd[1] = lun << 5;
	cmd[4] = 18;

	parms.handle      = handle;
	parms.cmd         = (char *)cmd;
	parms.cmdlen      = 12;
	parms.buf         = sense_buf;
	parms.transferlen = 18;
	parms.sense       = sense;
	parms.timeout     = USB_CNTL_TIMEOUT;
	parms.flags       = 0;

	return SCSIDRV_In(&parms) == NOSCSIERROR ? 0 : -1;
}

static long
usb_start_stop_unit(short *handle, unsigned char lun, unsigned char start)
{
	DEBUG(("usb_start_stop_unit()"));

	SCSICMD parms;
	unsigned char cmd[12];
	char sense[18];

	memset(cmd, 0, sizeof(cmd));
	cmd[0] = SCSI_START_STP;
	cmd[1] = lun << 5;
	cmd[4] = start;

	parms.handle      = handle;
	parms.cmd         = (char *)cmd;
	parms.cmdlen      = 12;
	parms.buf         = NULL;
	parms.transferlen = 0;
	parms.sense       = sense;
	parms.timeout     = USB_CNTL_TIMEOUT;   /* scsidrv_Out multiplies by 10 */
	parms.flags       = 0;
	return SCSIDRV_Out(&parms) == NOSCSIERROR ? 0 : -1;
}

long
usb_test_unit_ready(short *handle, unsigned char lun, int retries)
{
	DEBUG(("usb_test_unit_ready()"));

	SCSICMD parms;
	unsigned char cmd[12];
	char sense[18];
	long r;

	memset(cmd, 0, sizeof(cmd));
	cmd[0] = SCSI_TST_U_RDY;
	cmd[1] = lun << 5;

	parms.handle      = handle;
	parms.cmd         = (char *)cmd;
	parms.cmdlen      = 12;
	parms.buf         = NULL;
	parms.transferlen = 0;
	parms.sense       = sense;
	parms.timeout     = USB_CNTL_TIMEOUT;   /* scsidrv_In multiplies by 5 */
	parms.flags       = 0;

	do {
		r = SCSIDRV_In(&parms);
		if (r == NOSCSIERROR)
			return 0;
		/* Transport error: no sense data possible, retrying won't help. */
		if (r != S_CHECK_COND && r != STATUSERROR)
			return -1;
		/* S_CHECK_COND: sense already populated by SCSIDRV.
		 * STATUSERROR: CB/UFI TUR stall; fetch sense ourselves.
		 */
		if (r == STATUSERROR) {
			memset(sense, 0, sizeof(sense));
			usb_request_sense(handle, lun, sense);
		}
		DEBUG(("TUR r=%ld tries=%d sk=%02x asc=%02x ascq=%02x",
			r, retries,
			(unsigned char)sense[2],
			(unsigned char)sense[12],
			(unsigned char)sense[13]));
		/* Not Ready - medium not present */
		if ((sense[2] == 0x02) && (sense[12] == 0x3a))
			return -1;
		/* Not Ready - need initialise command (start unit) */
		if ((sense[2] == 0x02) && (sense[12] == 0x04) && (sense[13] == 0x02))
			usb_start_stop_unit(handle, lun, 1);
		if (retries > 0)
			mdelay(100);
	} while (retries-- > 0);
	return -1;
}

long
poll_floppy_ready(short *handle, unsigned char lun)
{
	static short request_sense = 0;
	SCSICMD parms;
	unsigned char cmd[12];

	if (!request_sense) {
		memset(cmd, 0, sizeof(cmd));
		cmd[0] = SCSI_TST_U_RDY;
		cmd[1] = lun << 5;
		parms.handle      = handle;
		parms.cmd         = (char *)cmd;
		parms.cmdlen      = 12;
		parms.buf         = NULL;
		parms.transferlen = 0;
		parms.sense       = NULL;
		parms.timeout     = USB_CNTL_TIMEOUT;
		parms.flags       = 0;
		SCSIDRV_In(&parms);
		request_sense = 1;
		return 1;
	} else {
		char sense_buf[18];
		request_sense = 0;
		usb_request_sense(handle, lun, sense_buf);
		if (sense_buf[12] == 0x00 || sense_buf[12] == 0x28)
			return 0;
		return -1;
	}
}

long
usb_mode_sense_10(short *handle, unsigned char lun, unsigned char pagecode, unsigned char subpagecode, unsigned short len, void *buf)
{
	SCSICMD parms;
	unsigned char cmd[12];
	char sense[18];
	int retries = 3;
	int r;

	DEBUG(("usb_mode_sense_10()"));
	memset(cmd, 0, sizeof(cmd));
	cmd[0] = SCSI_MODE_SEN10;
	cmd[1] = lun << 5;
	cmd[2] = pagecode;
	cmd[3] = subpagecode;
	cmd[7] = ((unsigned char)(len >> 8)) & 0xff;
	cmd[8] = ((unsigned char)(len)) & 0xff;

	parms.handle      = handle;
	parms.cmd         = (char *)cmd;
	parms.cmdlen      = 12;
	parms.buf         = buf;
	parms.transferlen = len;
	parms.sense       = sense;
	parms.timeout     = USB_CNTL_TIMEOUT;
	parms.flags       = 0;

	do {
		memset(sense, 0, sizeof(sense));
		r = SCSIDRV_In(&parms);
		if (r == NOSCSIERROR)
			return 0;
		/* Do not retry on CHECK_CONDITION: SCSIDRV_In issues REQUEST SENSE on every
		* SENSE response, so retrying multiplies USB round-trips for what is often a
		* permanent device answer (e.g. unsupported page code). Transport errors are
		* still retried via the do/while loop.
		*/
		if (r == S_CHECK_COND)
			return -1;
	} while (retries--);
	return -1;
}

long
usb_mode_sense_6(short *handle, unsigned char lun, unsigned char pagecode, unsigned char subpagecode, unsigned char len, void *buf)
{
	SCSICMD parms;
	unsigned char cmd[12];
	char sense[18];
	int retries = 3;
	int r;

	DEBUG(("usb_mode_sense_6()"));
	memset(cmd, 0, sizeof(cmd));
	cmd[0] = SCSI_MODE_SEN6;
	cmd[1] = lun << 5;
	cmd[2] = pagecode;
	cmd[3] = subpagecode;
	cmd[4] = len;

	parms.handle      = handle;
	parms.cmd         = (char *)cmd;
	parms.cmdlen      = 12;
	parms.buf         = buf;
	parms.transferlen = len;
	parms.sense       = sense;
	parms.timeout     = USB_CNTL_TIMEOUT;
	parms.flags       = 0;

	do {
		memset(sense, 0, sizeof(sense));
		r = SCSIDRV_In(&parms);
		if (r == NOSCSIERROR)
			return 0;
		/* Do not retry on CHECK_CONDITION: SCSIDRV_In issues REQUEST SENSE on every
		* SENSE response, so retrying multiplies USB round-trips for what is often a
		* permanent device answer (e.g. unsupported page code). Transport errors are
		* still retried via the do/while loop.
		*/
		if (r == S_CHECK_COND)
			return -1;
	} while (retries--);
	return -1;
}

long
usb_read_capacity(short *handle, unsigned char lun, void *buf)
{
	SCSICMD parms;
	unsigned char cmd[12];
	char sense[18];

	DEBUG(("usb_read_capacity()"));
	memset(cmd, 0, sizeof(cmd));
	cmd[0] = SCSI_RD_CAPAC;
	cmd[1] = lun << 5;

	parms.handle      = handle;
	parms.cmd         = (char *)cmd;
	parms.cmdlen      = 12;
	parms.buf         = buf;
	parms.transferlen = 8;
	parms.sense       = sense;
	parms.timeout     = USB_CNTL_TIMEOUT;
	parms.flags       = 0;
	return SCSIDRV_In(&parms) == NOSCSIERROR ? 0 : -1;
}

long
usb_read_10(short *handle, unsigned char lun, unsigned long start,
            unsigned short blocks, void *buf, unsigned long transferlen, char *sense)
{
	SCSICMD parms;
	char cmd[12];

	memset(cmd, 0, sizeof(cmd));
	cmd[0] = SCSI_READ10;
	cmd[1] = lun << 5;
	cmd[2] = (unsigned char)(start >> 24);
	cmd[3] = (unsigned char)(start >> 16);
	cmd[4] = (unsigned char)(start >> 8);
	cmd[5] = (unsigned char) start;
	cmd[7] = (unsigned char)(blocks >> 8);
	cmd[8] = (unsigned char) blocks;

	parms.handle      = handle;
	parms.cmd         = cmd;
	parms.cmdlen      = 12;
	parms.buf         = buf;
	parms.transferlen = transferlen;
	parms.sense       = sense;
	parms.timeout     = USB_CNTL_TIMEOUT;
	parms.flags       = 0;

	DEBUG(("read10: start %lx blocks %x", start, blocks));
	return SCSIDRV_In(&parms);
}

long
usb_write_10(short *handle, unsigned char lun, unsigned long start,
             unsigned short blocks, void *buf, unsigned long transferlen, char *sense)
{
	SCSICMD parms;
	char cmd[12];

	memset(cmd, 0, sizeof(cmd));
	cmd[0] = SCSI_WRITE10;
	cmd[1] = lun << 5;
	cmd[2] = (unsigned char)(start >> 24);
	cmd[3] = (unsigned char)(start >> 16);
	cmd[4] = (unsigned char)(start >> 8);
	cmd[5] = (unsigned char) start;
	cmd[7] = (unsigned char)(blocks >> 8);
	cmd[8] = (unsigned char) blocks;

	parms.handle      = handle;
	parms.cmd         = cmd;
	parms.cmdlen      = 12;
	parms.buf         = buf;
	parms.transferlen = transferlen;
	parms.sense       = sense;
	parms.timeout     = USB_CNTL_TIMEOUT;
	parms.flags       = 0;

	DEBUG(("write10: start %lx blocks %x", start, blocks));
	return SCSIDRV_Out(&parms);
}
