struct us_data;
typedef long (*trans_cmnd)(ccb *cb, struct us_data *data);
typedef long (*trans_reset)(struct us_data *data);

/* Galvez: 
 *     For this struct we should take care and cast to long the unsigned 
 *     char elements before calling some of the MACROs defined in usb.h
 *     If we don't do that, when compiling with mshort, some values are 
 *     transformed wrongly during the operations done in those MACROs
 */
struct us_data
{
	struct usb_device *pusb_dev;		/* this usb_device */
	unsigned long	flags;			/* from filter initially */
	unsigned char	ifnum;			/* interface number */
	unsigned char	ep_in;			/* in endpoint */
	unsigned char	ep_out;			/* out ....... */
	unsigned char	ep_int;			/* interrupt . */
	unsigned char	subclass;		/* as in overview */
	unsigned char	protocol;		/* .............. */
	unsigned char	attention_done;		/* force attn on first cmd */
	unsigned short	ip_data;		/* interrupt data */
	long		action;			/* what to do */
	long		ip_wanted;		/* needed */
	long		*irq_handle;		/* for USB int requests */
	unsigned long	irqpipe;		/* pipe for release_irq */
	unsigned char	irqmaxp;		/* max packed for irq Pipe */
	unsigned char	irqinterval;		/* Intervall for IRQ Pipe */
	ccb		*srb;			/* current srb */
	trans_reset	transport_reset;	/* reset routine */
	trans_cmnd	transport;		/* transport routine */
};

#define MAX_LUN_NUM_PER_DEV	8	/* Max number of LUNs per device */
#define MAX_TOTAL_LUN_NUM	8	/* Total number of LUNs between all USB mass storage devices.
					 * Although XHDI allows up to 255 LUNs per device, the use of the PUN_INFO
					 * structure internally limits us to a global maximum of 8 LUNs */
#define USB_MAX_STOR_DEV 	8	/* Total number of USB mass storage devices */

struct mass_storage_dev {
	unsigned char	target;					/* USB device ID */
	struct us_data usb_stor;
	block_dev_desc_t *usb_block_desc[MAX_LUN_NUM_PER_DEV];	/* LUNs structs */
	char num_luns;						/* Number of LUNs exposed by this device */
	unsigned long	max_xfer_bytes;				/* HCD's max transfer size limit in bytes */
};

#define USB_STOR_DEFAULT_MAX_XFER_BLK	240	/* Same as u-boot/Linux (120 KB @ 512 B) */

/* Polling flags (defined in vectors.S, configured by SETTER.PRG) */
extern int enable_flop_mediach;
extern int enable_single_lun_mediach;
