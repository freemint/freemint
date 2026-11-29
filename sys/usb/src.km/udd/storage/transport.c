/*
 * Copyright (c) 2026 The FreeMiNT development team
 *
 * USB mass storage transport protocols: Bulk-Only (BBB) and Control/Bulk
 * (CB/CBI). Extracted from usb_storage.c.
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

#include "part.h"
#include "scsi.h"

#include "mint/scsidrv.h"
#include "mint/endian.h"

#include "../../usb.h"
#include "../../usb_api.h"
#include "usb_storage.h"
#include "transport.h"

extern struct usb_module_api *api;

/*
 * Debug section (mirrors usb_storage.c)
 */
//#define USB_STOR_DEBUG
//#define BBB_COMDAT_TRACE
//#define BBB_XPORT_TRACE

#ifdef TOSONLY
extern int transfer_running;
#endif

/*
 * CBI style
 */

#define US_CBI_ADSC		0

/*
 * BULK only
 */
#define US_BBB_RESET		0xff

/* Command Block Wrapper */
typedef struct
{
	__u32		dCBWSignature;
#	define CBWSIGNATURE	0x43425355
	__u32		dCBWTag;
	__u32		dCBWDataTransferLength;
	__u8		bCBWFlags;
#	define CBWFLAGS_OUT	0x00
#	define CBWFLAGS_IN	0x80
	__u8		bCBWLUN;
	__u8		bCDBLength;
#	define CBWCDBLENGTH	16
	__u8		CBWCDB[CBWCDBLENGTH];
} umass_bbb_cbw_t;
#define UMASS_BBB_CBW_SIZE	31
static __u32 CBWTag;

/* Command Status Wrapper */
typedef struct
{
	__u32		dCSWSignature;
#	define CSWSIGNATURE	0x53425355
	__u32		dCSWTag;
	__u32		dCSWDataResidue;
	__u8		bCSWStatus;
#	define CSWSTATUS_GOOD	0x0
#	define CSWSTATUS_FAILED 0x1
#	define CSWSTATUS_PHASE	0x2
} umass_bbb_csw_t;
#define UMASS_BBB_CSW_SIZE	13

/* Internal helpers */
static long us_one_transfer(struct us_data *us, long pipe, char *buf, long length);
static long usb_stor_BBB_comdat(ccb *srb, struct us_data *us);
static long usb_stor_CB_comdat(ccb *srb, struct us_data *us);
static long usb_stor_CBI_get_status(ccb *srb, struct us_data *us);
static long usb_stor_BBB_clear_endpt_stall(struct us_data *us, __u8 endpt, bool out);

#ifdef USB_STOR_DEBUG

static void
usb_show_srb(ccb *pccb)
{
	long i;
	DEBUG(("SRB: len %d datalen 0x%lx ", pccb->cmdlen, pccb->datalen));
	for (i = 0; i < 12; i++)
		DEBUG(("%02x ", pccb->cmd[i]));
	DEBUG((""));
}

static void
display_int_status(unsigned long tmp)
{
	DEBUG(("Status: %s %s %s %s %s %s %s",
		(tmp & USB_ST_ACTIVE) ? "Active" : "",
		(tmp & USB_ST_STALLED) ? "Stalled" : "",
		(tmp & USB_ST_BUF_ERR) ? "Buffer Error" : "",
		(tmp & USB_ST_BABBLE_DET) ? "Babble Det" : "",
		(tmp & USB_ST_NAK_REC) ? "NAKed" : "",
		(tmp & USB_ST_CRC_ERR) ? "CRC Error" : "",
		(tmp & USB_ST_BIT_ERR) ? "Bitstuff Error" : ""));
}

#endif

/***********************************************************************
 * Data transfer routines
 ***********************************************************************/

static long
us_one_transfer(struct us_data *us, long pipe, char *buf, long length)
{
	long max_size;
	long this_xfer;
	long result;
	long partial;
	long maxtry;
	long stat;
	/* determine the maximum packet size for these transfers */
	max_size = usb_maxpacket(us->pusb_dev, pipe) * 16;
	/* while we have data left to transfer */
	while(length)
	{
		/* calculate how long this will be -- maximum or a remainder */
		this_xfer = length > max_size ? max_size : length;
		length -= this_xfer;
		/* setup the retry counter */
		maxtry = 10;
		/* set up the transfer loop */
		do
		{
			/* transfer the data */
			DEBUG(("Bulk xfer 0x%lx(%ld) try #%ld", (unsigned long)buf, this_xfer, 11 - maxtry));
			result = usb_bulk_msg(us->pusb_dev, pipe, buf, this_xfer, &partial, USB_CNTL_TIMEOUT * 5, 0);
			DEBUG(("bulk_msg returned %ld xferred %ld/%ld", result, partial, this_xfer));
			if(us->pusb_dev->status != 0)
			{
				/* if we stall, we need to clear it before we go on */
#ifdef USB_STOR_DEBUG
				display_int_status(us->pusb_dev->status);
#endif
				if(us->pusb_dev->status & USB_ST_STALLED)
				{
					DEBUG(("stalled ->clearing endpoint halt for pipe 0x%lx", pipe));
					stat = us->pusb_dev->status;
					usb_clear_halt(us->pusb_dev, pipe);
					us->pusb_dev->status = stat;
					if(this_xfer == partial)
					{
						DEBUG(("bulk transferred with error %lx, but data ok", us->pusb_dev->status));
						return 0;
					}
					else
						return result;
				}
				if(us->pusb_dev->status & USB_ST_NAK_REC)
				{
					DEBUG(("Device NAKed bulk_msg"));
					return result;
				}
				DEBUG(("bulk transferred with error"));
				if(this_xfer == partial)
				{
					DEBUG((" %lx, but data ok", us->pusb_dev->status));
					return 0;
				}
				/* if our try counter reaches 0, bail out */
				DEBUG((" %lx, data %ld", us->pusb_dev->status, partial));
				if(!maxtry--)
					return result;
			}
			/* update to show what data was transferred */
			this_xfer -= partial;
			buf += partial;
			/* continue until this transfer is done */
		}
		while (this_xfer);
	}
	/* if we get here, we're done and successful */
	return 0;
}

long
usb_stor_BBB_reset(struct us_data *us)
{
	long result;
	long pipe;
	/*
	 * Reset recovery (5.3.4 in Universal Serial Bus Mass Storage Class)
	 *
	 * For Reset Recovery the host shall issue in the following order:
	 * a) a Bulk-Only Mass Storage Reset
	 * b) a Clear Feature HALT to the Bulk-In endpoint
	 * c) a Clear Feature HALT to the Bulk-Out endpoint
	 *
	 * This is done in 3 steps.
	 *
	 * If the reset doesn't succeed, the device should be port reset.
	 *
	 * This comment stolen from FreeBSD's /sys/dev/usb/umass.c.
	 */
	DEBUG(("BBB_reset"));
	result = usb_control_msg(us->pusb_dev, usb_sndctrlpipe(us->pusb_dev, 0),
	 US_BBB_RESET, USB_TYPE_CLASS | USB_RECIP_INTERFACE, 0, us->ifnum, 0, 0, USB_CNTL_TIMEOUT * 5);
	if((result < 0) && (us->pusb_dev->status & USB_ST_STALLED))
	{
		DEBUG(("RESET:stall"));
		return -1;
	}
	/* long wait for reset */
	mdelay(150);
	DEBUG(("BBB_reset result %ld: status %lx reset", result, us->pusb_dev->status));
	pipe = usb_rcvbulkpipe(us->pusb_dev, (long)us->ep_in);
	result = usb_clear_halt(us->pusb_dev, pipe);
	/* long wait for reset */
	mdelay(150);
	DEBUG(("BBB_reset result %ld: status %lx clearing IN endpoint", result, us->pusb_dev->status));
	/* long wait for reset */
	pipe = usb_sndbulkpipe(us->pusb_dev, (long)us->ep_out);
	result = usb_clear_halt(us->pusb_dev, pipe);

	mdelay(150);
	DEBUG(("BBB_reset result %ld: status %lx clearing OUT endpoint", result, us->pusb_dev->status));
	DEBUG(("BBB_reset done"));
	return 0;
}

/* FIXME: this reset function doesn't really reset the port, and it
 * should. Actually it should probably do what it's doing here, and
 * reset the port physically
 */
long
usb_stor_CB_reset(struct us_data *us)
{
	unsigned char cmd[12];
	long result;
	DEBUG(("CB_reset"));
	memset(cmd, 0xff, sizeof(cmd));
	cmd[0] = SCSI_SEND_DIAG;
	cmd[1] = 4;
	result = usb_control_msg(us->pusb_dev, usb_sndctrlpipe(us->pusb_dev, 0),
	 US_CBI_ADSC, USB_TYPE_CLASS | USB_RECIP_INTERFACE, 0, us->ifnum, cmd, sizeof(cmd), USB_CNTL_TIMEOUT * 5);
	UNUSED(result);
	/* long wait for reset */
	mdelay(1500);
	DEBUG(("CB_reset result %ld: status %lx clearing endpoint halt", result, us->pusb_dev->status));
	usb_clear_halt(us->pusb_dev, usb_rcvbulkpipe(us->pusb_dev, (long)us->ep_in));
	usb_clear_halt(us->pusb_dev, usb_rcvbulkpipe(us->pusb_dev, (long)us->ep_out));
	DEBUG(("CB_reset done"));
	return 0;
}

/*
 * Set up the command for a BBB device. Note that the actual SCSI
 * command is copied into cbw.CBWCDB.
 */
static long
usb_stor_BBB_comdat(ccb *srb, struct us_data *us)
{
	long result;
	long actlen;
	unsigned long pipe;
	umass_bbb_cbw_t cbw;
	DEBUG(("usb_stor_BBB_comdat: srb->direction: %d", srb->direction));
#ifdef BBB_COMDAT_TRACE

	char buf[srb->cmdlen * 64];
	char build_str[64];

	sprintf(buf, sizeof(buf), "\0");

	DEBUG(("dir %d lun %d cmdlen %d cmd %lx datalen %ld pdata %lx", srb->direction, srb->lun, srb->cmdlen, srb->cmd, srb->datalen, srb->pdata));
	if(srb->cmdlen)
	{
		for(result = 0; result < srb->cmdlen; result++)
		{
			sprintf(build_str, sizeof(build_str), "cmd[%ld] 0x%x ", result, srb->cmd[result]);
			strcat(buf, build_str);
		}
		DEBUG((buf));
	}
#endif

	/* sanity checks */
	if(!(srb->cmdlen <= CBWCDBLENGTH))
	{
		DEBUG(("usb_stor_BBB_comdat: cmdlen too large"));
		return -1;
	}

	/* always OUT to the ep */
	pipe = usb_sndbulkpipe(us->pusb_dev, (long)us->ep_out);
	memset(&cbw, 0, sizeof(cbw));
	cbw.dCBWSignature = cpu2le32(CBWSIGNATURE);
	cbw.dCBWTag = cpu2le32(CBWTag++);
	cbw.dCBWDataTransferLength = cpu2le32(srb->datalen);
	cbw.bCBWFlags = (srb->direction == USB_CMD_DIRECTION_IN? CBWFLAGS_IN : CBWFLAGS_OUT);
	cbw.bCBWLUN = srb->lun;
	cbw.bCDBLength = srb->cmdlen;
	/* copy the command data into the CBW command data buffer */
	/* DST SRC LEN!!! */
	memcpy(cbw.CBWCDB, srb->cmd, srb->cmdlen);

	result = usb_bulk_msg(us->pusb_dev, pipe, &cbw, UMASS_BBB_CBW_SIZE, &actlen, srb->timeout, 0);
	if(result < 0)
	{
		DEBUG(("usb_stor_BBB_comdat:usb_bulk_msg error"));
	}
	return result;
}

/* FIXME: we also need a CBI_command which sets up the completion
 * interrupt, and waits for it
 */
static long
usb_stor_CB_comdat(ccb *srb, struct us_data *us)
{
	long result = 0;
	long retry;
	unsigned long pipe;
	retry = 3;
	if(srb->direction == USB_CMD_DIRECTION_IN)
		pipe = usb_rcvbulkpipe(us->pusb_dev, (long)us->ep_in);
	else
		pipe = usb_sndbulkpipe(us->pusb_dev, (long)us->ep_out);
	while(retry--)
	{
		DEBUG(("CBI gets a command: Try %ld", 5 - retry));
#ifdef USB_STOR_DEBUG
		usb_show_srb(srb);
#endif
		/* let's send the command via the control pipe */
		result = usb_control_msg(us->pusb_dev, usb_sndctrlpipe(us->pusb_dev , 0),
		 US_CBI_ADSC, USB_TYPE_CLASS | USB_RECIP_INTERFACE, 0, us->ifnum, srb->cmd, srb->cmdlen, srb->timeout);
		DEBUG(("CB_transport: control msg returned %ld, status %lx", result, us->pusb_dev->status));
		/* check the return code for the command */
		if(result < 0)
			return result;
		/* Do not clear control endpoint */
#if 0
		{
			if(us->pusb_dev->status & USB_ST_STALLED)
			{
				status = us->pusb_dev->status;
				DEBUG((" stall during command found, clear pipe"));
				usb_clear_halt(us->pusb_dev, usb_sndctrlpipe(us->pusb_dev, 0));
				us->pusb_dev->status = status;
			}
			DEBUG((" error during command %02x Stat = %lx", srb->cmd[0], us->pusb_dev->status));
			return result;
		}
#endif
		/* transfer the data payload for this command, if one exists*/
		DEBUG(("CB_transport: control msg returned %ld, direction is %s to go 0x%lx", result, srb->direction == USB_CMD_DIRECTION_IN ? "IN" : "OUT", srb->datalen));
		if(srb->datalen)
		{
			result = us_one_transfer(us, pipe, (char *)srb->pdata, srb->datalen);
			DEBUG(("CBI attempted to transfer data, result is %ld status %lx, len %ld", result, us->pusb_dev->status, us->pusb_dev->act_len));
			if(!(us->pusb_dev->status & USB_ST_NAK_REC))
				break;
		} /* if(srb->datalen) */
		else
			break;
	}
	/* return result */
	return result;
}

static long
usb_stor_CBI_get_status(ccb *srb, struct us_data *us)
{
	long result;
	us->ip_wanted = 1;
	result = usb_submit_int_msg(us->pusb_dev, us->irqpipe, (void *) &us->ip_data, us->irqmaxp, us->irqinterval);
	if (result < 0) {
		return USB_STOR_TRANSPORT_ERROR;
	}
	if(us->ip_wanted)
	{
		DEBUG(("Did not get interrupt on CBI"));
		us->ip_wanted = 0;
		return USB_STOR_TRANSPORT_ERROR;
	}
	DEBUG(("Got interrupt data 0x%x, transfered %ld status 0x%lx", us->ip_data, us->pusb_dev->irq_act_len, us->pusb_dev->irq_status));
	/* UFI gives us ASC and ASCQ, like a request sense */
	if(us->subclass == US_SC_UFI)
	{
		if(srb->cmd[0] == SCSI_REQ_SENSE || srb->cmd[0] == SCSI_INQUIRY)
			return USB_STOR_TRANSPORT_GOOD; /* Good */
		else if(us->ip_data)
			return USB_STOR_TRANSPORT_SENSE;
		else
			return USB_STOR_TRANSPORT_GOOD;
	}
	/* otherwise, we interpret the data normally */
	switch(us->ip_data)
	{
		case 0x0001: return USB_STOR_TRANSPORT_GOOD;
		case 0x0002: return USB_STOR_TRANSPORT_SENSE;
		default: return USB_STOR_TRANSPORT_ERROR;
	}
	return USB_STOR_TRANSPORT_ERROR;
}

/* clear a stall on an endpoint - special for BBB devices */
static long
usb_stor_BBB_clear_endpt_stall(struct us_data *us, __u8 endpt, bool out)
{
	long result;
	/* ENDPOINT_HALT = 0, so set value to 0 */
	result = usb_control_msg(us->pusb_dev, usb_sndctrlpipe(us->pusb_dev, 0),
				USB_REQ_CLEAR_FEATURE, USB_RECIP_ENDPOINT, 0, out ? endpt:(endpt | USB_DIR_IN), 0, 0, USB_CNTL_TIMEOUT * 5);

	/*
	 * USB standard: "For endpoints using data toggle, regardless of whether an endpoint has the
	 * Halt feature set, a ClearFeature(ENDPOINT_HALT) request always results in the data toggle
	 * being reinitialized to DATA0
	 */
	usb_settoggle(us->pusb_dev, endpt, out?1:0, 0);
	return result;
}

long
usb_stor_BBB_transport(ccb *srb, struct us_data *us)
{
	long result, retry;
	long actlen, data_actlen;
	unsigned long pipe, pipein, pipeout;
#ifdef BBB_XPORT_TRACE
	unsigned char *ptr;
	long idx;
#endif
	umass_bbb_csw_t csw;
	long data_was_stalled = 0;

#ifdef TOSONLY
	transfer_running = 1;
#endif

	/* COMMAND phase */
	DEBUG(("COMMAND phase"));
	result = usb_stor_BBB_comdat(srb, us);
	if(result < 0)
	{
		/* BOT §6.6.1 / §6.6.2: a STALLed Bulk-Out during command transport
		 * means the device will hold that state until Reset Recovery, so
		 * we must invoke it. Any other CBW failure is a USB-level transport
		 * issue (timeout, CRC, no response) the spec does not require us
		 * to recover from; leaving the device alone lets it self-heal and
		 * avoids provoking firmware bugs in readers that misbehave when
		 * hammered with CLEAR_FEATURE(HALT).
		 */
		if (us->pusb_dev->status & USB_ST_STALLED)
		{
			DEBUG(("CBW STALLed cmd=%02x lun=%d -> BBB_reset",
				srb->cmd[0], srb->lun));
			usb_stor_BBB_reset(us);
		}
		else
		{
			DEBUG(("CBW fail cmd=%02x lun=%d status=%lx (no reset)",
				srb->cmd[0], srb->lun, us->pusb_dev->status));
		}
#ifdef TOSONLY
		transfer_running = 0;
#endif
		return USB_STOR_TRANSPORT_ERROR;
	}
	pipein = usb_rcvbulkpipe(us->pusb_dev, (long)us->ep_in);
	pipeout = usb_sndbulkpipe(us->pusb_dev, (long)us->ep_out);
	/* DATA phase + error handling */
	data_actlen = 0;
	/* no data, go immediately to the STATUS phase */
	if(srb->datalen == 0)
		goto st;
	DEBUG(("DATA phase"));
	if(srb->direction == USB_CMD_DIRECTION_IN)
		pipe = pipein;
	else
		pipe = pipeout;

	result = usb_bulk_msg(us->pusb_dev, pipe, srb->pdata, srb->datalen, &data_actlen, srb->timeout, 0);

	/* special handling of STALL in DATA phase */
	if((result < 0) && (us->pusb_dev->status & USB_ST_STALLED))
	{
		DEBUG(("DATA:stall"));
		data_was_stalled = 1;
		/* clear the STALL on the endpoint */
		result = usb_stor_BBB_clear_endpt_stall(us, srb->direction == USB_CMD_DIRECTION_IN ? us->ep_in : us->ep_out, srb->direction == USB_CMD_DIRECTION_OUT);
		if(result >= 0)
			/* continue on to STATUS phase */
			goto st;
	}
	if(result < 0)
	{
		/* A data-phase STALL that single-endpoint CLEAR_FEATURE(HALT) did
		 * not clear usually means the device is in the §6.6.2 "internal
		 * device error" state and needs Reset Recovery to unstick. A pure
		 * USB-level failure (no STALL on the endpoint) is not spec-mandated
		 * to trigger Reset Recovery, and skipping it avoids the
		 * CLEAR_FEATURE storm that keeps some readers wedged.
		 */
		if (data_was_stalled)
		{
			DEBUG(("DATA stall-clear failed cmd=%02x lun=%d dir=%s -> BBB_reset",
				srb->cmd[0], srb->lun,
				srb->direction == USB_CMD_DIRECTION_IN ? "IN" : "OUT"));
			usb_stor_BBB_reset(us);
		}
		else
		{
			DEBUG(("DATA fail cmd=%02x lun=%d status=%lx dir=%s (no reset)",
				srb->cmd[0], srb->lun, us->pusb_dev->status,
				srb->direction == USB_CMD_DIRECTION_IN ? "IN" : "OUT"));
		}
#ifdef TOSONLY
		transfer_running = 0;
#endif
		if (us->pusb_dev->status == USB_ST_CRC_ERR)
			return USB_STOR_TRANSPORT_TIMEOUT;
		else
			return USB_STOR_TRANSPORT_DATA_FAILED;
	}
#ifdef BBB_XPORT_TRACE
	char build_str[32];
	char buf[data_actlen * 16];

	sprintf(buf, sizeof(buf),"\0");
	for(idx = 0; idx < data_actlen; idx++)
	{
		sprintf(build_str, sizeof(build_str), "pdata[%ld] 0x%x ", idx, srb->pdata[idx]);
		strcat(buf, build_str);
	}
	DEBUG((buf));
#endif
	/* STATUS phase + error handling */
st:
	retry = 0;
	DEBUG(("STATUS phase"));
again:
	result = usb_bulk_msg(us->pusb_dev, pipein, &csw, UMASS_BBB_CSW_SIZE, &actlen, srb->timeout, 0);
	/* special handling of STALL in STATUS phase */

	if((result < 0) && (retry < 1) && (us->pusb_dev->status & USB_ST_STALLED))
	{
		DEBUG(("STATUS:stall"));
		/* clear the STALL on the endpoint */
		result = usb_stor_BBB_clear_endpt_stall(us, us->ep_in, FALSE);
		if(result >= 0 && (retry++ < 1))
			/* do a retry */
			goto again;
	}

	if(result < 0)
	{
		/* A persistently STALLed Bulk-In (after the one-shot CLEAR_FEATURE
		 * retry above) usually means §6.6.2 "internal device error" and
		 * needs full Reset Recovery. Anything else here is a USB-level
		 * timeout on reading the CSW: the device never produced a status
		 * packet. BOT §6.5 ("host shall perform a Reset Recovery") applies
		 * when the host *receives* an invalid CSW, not when it receives
		 * nothing, so skipping Reset Recovery is both spec-correct and
		 * necessary for readers that dislike our CLEAR_FEATURE sequence.
		 */
		if (us->pusb_dev->status & USB_ST_STALLED)
		{
			DEBUG(("CSW STALLed cmd=%02x lun=%d -> BBB_reset",
				srb->cmd[0], srb->lun));
			usb_stor_BBB_reset(us);
		}
		else
		{
			DEBUG(("CSW fail cmd=%02x lun=%d status=%lx (no reset)",
				srb->cmd[0], srb->lun, us->pusb_dev->status));
		}
		result = USB_STOR_TRANSPORT_ERROR;
		goto out;
	}
#ifdef BBB_XPORT_TRACE
	unsigned char buf2[UMASS_BBB_CSW_SIZE * 16];

	sprintf(buf2, sizeof(buf2),"\0");
	ptr = (unsigned char *)&csw;
	for(idx = 0; idx < UMASS_BBB_CSW_SIZE; idx++)
	{
		sprintf(build_str, sizeof(build_str), "ptr[%ld] 0x%x ", idx, ptr[idx]);
		strcat(buf2, build_str);
	}
	DEBUG((buf2));
#endif
	/* misuse pipe to get the residue */
	pipe = le2cpu32(csw.dCSWDataResidue);
	if(pipe == 0 && srb->datalen != 0 && srb->datalen - data_actlen != 0)
		pipe = srb->datalen - data_actlen;
	if(CSWSIGNATURE != le2cpu32(csw.dCSWSignature))
	{
		/* BOT §6.5: invalid CSW received -> host shall perform Reset Recovery */
		DEBUG(("!CSWSIGNATURE cmd=%02x lun=%d got=%08lx -> BBB_reset",
			srb->cmd[0], srb->lun, le2cpu32(csw.dCSWSignature)));
		usb_stor_BBB_reset(us);
		result = USB_STOR_TRANSPORT_ERROR;
		goto out;
	}
	else if((CBWTag - 1) != le2cpu32(csw.dCSWTag))
	{
		/* BOT §6.5: invalid CSW received -> host shall perform Reset Recovery */
		DEBUG(("!Tag cmd=%02x lun=%d expected=%08lx got=%08lx -> BBB_reset",
			srb->cmd[0], srb->lun, CBWTag - 1, le2cpu32(csw.dCSWTag)));
		usb_stor_BBB_reset(us);
		result = USB_STOR_TRANSPORT_ERROR;
		goto out;
	}
	else if(csw.bCSWStatus > CSWSTATUS_PHASE)
	{
		/* BOT §6.5: CSW bCSWStatus out of range -> host shall perform Reset Recovery */
		DEBUG((">PHASE cmd=%02x lun=%d status=%02x -> BBB_reset",
			srb->cmd[0], srb->lun, csw.bCSWStatus));
		usb_stor_BBB_reset(us);
		result = USB_STOR_TRANSPORT_ERROR;
		goto out;
	}
	else if(csw.bCSWStatus == CSWSTATUS_PHASE)
	{
		/* BOT §6.6.3 / §6.7: Phase Error -> host shall perform Reset Recovery */
		DEBUG(("=PHASE cmd=%02x lun=%d -> BBB_reset",
			srb->cmd[0], srb->lun));
		usb_stor_BBB_reset(us);
		result = USB_STOR_TRANSPORT_PHASE_ERROR;
		goto out;
	}
	else if(data_actlen > srb->datalen)
	{
		DEBUG(("transferred %ldB instead of %ldB", data_actlen, srb->datalen));
		result = USB_STOR_TRANSPORT_ERROR;
		goto out;
	}
	else if(csw.bCSWStatus == CSWSTATUS_FAILED)
	{
		DEBUG(("FAILED"));
		result = USB_STOR_TRANSPORT_SENSE;
		goto out;
	}
out:
#ifdef TOSONLY
	transfer_running = 0;
#endif
	return result;
}

long
usb_stor_CB_transport(ccb *srb, struct us_data *us)
{
	long result, status;
	ccb reqsrb;
	status = USB_STOR_TRANSPORT_GOOD;
#ifdef TOSONLY
	transfer_running = 1;
#endif
	/* issue the command */
	result = usb_stor_CB_comdat(srb, us);
	DEBUG(("command / Data returned %ld, status %lx", result, us->pusb_dev->status));
	/* if this is an CBI Protocol, get IRQ */
	if(us->protocol == US_PR_CBI)
	{
		status = usb_stor_CBI_get_status(srb, us);
		if(status == USB_STOR_TRANSPORT_ERROR)
		{
			DEBUG((" USB CBI Command Error"));
#ifdef TOSONLY
			transfer_running = 0;
#endif
			return status;
		}
		srb->sense_buf[12] = (unsigned char)(us->ip_data >> 8);
		srb->sense_buf[13] = (unsigned char)(us->ip_data & 0xff);
		if(!us->ip_data)
		{
			/* if the status is good, report it */
			if(status == USB_STOR_TRANSPORT_GOOD)
			{
				DEBUG((" USB CBI Command Good"));
#ifdef TOSONLY
				transfer_running = 0;
#endif
				return status;
			}
		}
	}
	/* do we have to issue an auto request? */
	/* HERE we have to check the result */
	if((result < 0) && !(us->pusb_dev->status & USB_ST_STALLED))
	{
		DEBUG(("ERROR %lx", us->pusb_dev->status));
		us->transport_reset(us);
#ifdef TOSONLY
		transfer_running = 0;
#endif
		return USB_STOR_TRANSPORT_ERROR;
	}
	if (srb->cmd[0] == SCSI_REQ_SENSE)
	{
		/* do not issue an autorequest after request sense */
		DEBUG(("No auto request and good"));
#ifdef TOSONLY
		transfer_running = 0;
#endif
		return USB_STOR_TRANSPORT_GOOD;
	}
	if (srb->cmd[0] == SCSI_TST_U_RDY)
	{
		/* do not issue an autorequest after TEST_UNIT_READY.
		 usb_test_unit_ready() will request sense in case of failure. */
#ifdef TOSONLY
		transfer_running = 0;
#endif
		return (result < 0)?USB_STOR_TRANSPORT_ERROR:USB_STOR_TRANSPORT_GOOD;
	}
	if (srb->cmd[0] == SCSI_INQUIRY)
	{
		/* On first access after device reset, some devices (usually USB floppy
		 * drives) report UNIT ATTENTION (sense key 0x06), causing S_CHECK_COND
		 * even though the INQUIRY data transfer completed successfully.
		 * If the transfer succeeded the response is already in the buffer.
		 * Auto-sense is not needed and would expose transient UNIT ATTENTION
		 * or NOT READY conditions that are unrelated to whether the device
		 * identified itself correctly. Linux applies the same logic:
		 * auto-sense on CB is skipped for commands that read data from the device.
		 */
#ifdef TOSONLY
		transfer_running = 0;
#endif
		return (result < 0)?USB_STOR_TRANSPORT_ERROR:USB_STOR_TRANSPORT_GOOD;
	}

	/* issue an request_sense */
	memset(&reqsrb.cmd[0], 0, 12);
	reqsrb.cmd[0] = SCSI_REQ_SENSE;
	reqsrb.cmd[1] = srb->lun << 5;
	reqsrb.cmd[4] = 18;
	reqsrb.datalen = 18;
	reqsrb.pdata = &srb->sense_buf[0];
	reqsrb.cmdlen = 12;
	reqsrb.direction = USB_CMD_DIRECTION_IN;
	reqsrb.timeout = USB_CNTL_TIMEOUT * 5;
	/* issue the command */
	result = usb_stor_CB_comdat(&reqsrb, us);
	DEBUG(("auto request returned %ld", result));
	/* if this is an CBI Protocol, get IRQ */
	if(us->protocol == US_PR_CBI) {
		status = usb_stor_CBI_get_status(&reqsrb, us);
	}
	if((result < 0) && !(us->pusb_dev->status & USB_ST_STALLED))
	{
		DEBUG((" AUTO REQUEST ERROR %lx", us->pusb_dev->status));
#ifdef TOSONLY
		transfer_running = 0;
#endif
		return USB_STOR_TRANSPORT_ERROR;
	}
	DEBUG(("autorequest returned 0x%02x 0x%02x 0x%02x 0x%02x", srb->sense_buf[0], srb->sense_buf[2], srb->sense_buf[12], srb->sense_buf[13]));
	/* Check the auto request result */
	if((srb->sense_buf[2] == 0) && (srb->sense_buf[12] == 0) && (srb->sense_buf[13] == 0))
	{
		/* ok, no sense */
#ifdef TOSONLY
		transfer_running = 0;
#endif
		return USB_STOR_TRANSPORT_GOOD;
	}
	/* Check the auto request result */
	switch(srb->sense_buf[2])
	{
		case 0x01:
			/* Recovered Error */
#ifdef TOSONLY
			transfer_running = 0;
#endif
			return USB_STOR_TRANSPORT_GOOD;
		case 0x02: /* Not Ready */
			DEBUG(("cmd 0x%02x returned 0x%02x 0x%02x 0x%02x 0x%02x (NOT READY)",
					srb->cmd[0], srb->sense_buf[0], srb->sense_buf[2], srb->sense_buf[12], srb->sense_buf[13]));
			/* ASC 0x04: the LUN is not ready because a physical operation
			 * (write, format, etc.) is still in progress. Some drives
			 * transition to NOT READY immediately after the data phase
			 * while completing the operation on the medium. Poll with
			 * repeated REQUEST SENSE until the device becomes ready
			 * rather than failing the command immediately.
			 * Guard on CB protocol: CBI gets status via interrupt pipe
			 * and is not affected by this issue.
			 */
			if (srb->sense_buf[12] == 0x04 && us->protocol != US_PR_CBI)
			{
				int poll;
				for (poll = 0; poll < 100; poll++)
				{
					mdelay(100);
					result = usb_stor_CB_comdat(&reqsrb, us);
					if (result < 0)
						break;
					if (srb->sense_buf[2] == 0 || srb->sense_buf[2] == 0x01)
					{
#ifdef TOSONLY
						transfer_running = 0;
#endif
						return USB_STOR_TRANSPORT_GOOD;
					}
					if (srb->sense_buf[12] != 0x04)
						break;
				}
			}
#ifdef TOSONLY
			transfer_running = 0;
#endif
			return USB_STOR_TRANSPORT_NO_SENSE;

		default:
			DEBUG(("cmd 0x%02x returned 0x%02x 0x%02x 0x%02x 0x%02x",
					srb->cmd[0], srb->sense_buf[0], srb->sense_buf[2],
					srb->sense_buf[12], srb->sense_buf[13]));
#ifdef TOSONLY
			transfer_running = 0;
#endif
			return USB_STOR_TRANSPORT_NO_SENSE;
	}
#ifdef TOSONLY
	transfer_running = 0;
#endif
	return USB_STOR_TRANSPORT_SENSE;
}
