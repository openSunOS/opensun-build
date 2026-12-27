/*
 * evdev: Linux evdev and uinput compatible input devices for illumos.
 *
 *   /dev/uinput          Each open is a device under construction: describe it
 *                        with the Linux uinput ioctls (UI_SET_*BIT, UI_DEV_SETUP,
 *                        UI_ABS_SETUP), UI_DEV_CREATE, then write(2) struct
 *                        input_event records to inject events. Closing the fd
 *                        (or UI_DEV_DESTROY) removes the device.
 *   /dev/input/eventN    read(2) struct input_event, the Linux EVIOC* ioctls,
 *                        poll(2), EVIOCGRAB, EVIOCREVOKE, EVIOCSCLOCKID.
 *
 * Userspace bridges (opensun-inputd) feed real keyboards and mice in, so
 * libinput, libevdev, wlroots, smithay and games use the event nodes the way
 * they do on Linux. The ioctl numbers and structures are Linux's.
 *
 * Every open of an event node is a clone minor with its own event queue.
 *
 * Copyright 2026 The OpenSun contributors. MIT license (see LICENSE).
 */

#include <sys/types.h>
#include <sys/param.h>
#include <sys/errno.h>
#include <sys/uio.h>
#include <sys/cred.h>
#include <sys/conf.h>
#include <sys/stat.h>
#include <sys/kmem.h>
#include <sys/ksynch.h>
#include <sys/list.h>
#include <sys/poll.h>
#include <sys/file.h>
#include <sys/time.h>
#include <sys/id_space.h>
#include <sys/modctl.h>
#include <sys/ddi.h>
#include <sys/sunddi.h>
#include <sys/model.h>
#include <sys/policy.h>
#include <sys/sysmacros.h>
#include <sys/stddef.h>

/* ---- Linux ABI (include/uapi/linux/input.h, uinput.h) ---- */

#define	EV_SYN		0x00
#define	EV_KEY		0x01
#define	EV_REL		0x02
#define	EV_ABS		0x03
#define	EV_MSC		0x04
#define	EV_SW		0x05
#define	EV_LED		0x11
#define	EV_SND		0x12
#define	EV_REP		0x14
#define	EV_FF		0x15
#define	EV_MAX		0x1f
#define	SYN_REPORT	0
#define	SYN_DROPPED	3
#define	KEY_MAX		0x2ff
#define	REL_MAX		0x0f
#define	ABS_MAX		0x3f
#define	MSC_MAX		0x07
#define	SW_MAX		0x10
#define	LED_MAX		0x0f
#define	SND_MAX		0x07
#define	FF_MAX		0x7f
#define	PROP_MAX	0x1f
#define	EV_VERSION	0x010001
#define	UINPUT_VERSION	5
#define	UINPUT_MAX_NAME	80

#define	NBYTES(max)	(((max) + 8) / 8)

typedef struct l_input_id {
	uint16_t bustype, vendor, product, version;
} l_input_id_t;

typedef struct l_absinfo {
	int32_t value, minimum, maximum, fuzz, flat, resolution;
} l_absinfo_t;

typedef struct l_uinput_setup {
	l_input_id_t id;
	char name[UINPUT_MAX_NAME];
	uint32_t ff_effects_max;
} l_uinput_setup_t;

typedef struct l_uinput_abs_setup {
	uint16_t code;
	l_absinfo_t absinfo;
} l_uinput_abs_setup_t;

typedef struct l_event64 {		/* LP64: struct timeval is 16 bytes */
	int64_t sec, usec;
	uint16_t type, code;
	int32_t value;
} l_event64_t;

typedef struct l_event32 {		/* ILP32 */
	int32_t sec, usec;
	uint16_t type, code;
	int32_t value;
} l_event32_t;

/* Linux _IOC layout: dir(2) size(14) type(8) nr(8). */
#define	L_IOC_DIR(c)	(((uint32_t)(c) >> 30) & 3)
#define	L_IOC_SIZE(c)	(((uint32_t)(c) >> 16) & 0x3fff)
#define	L_IOC_TYPE(c)	(((uint32_t)(c) >> 8) & 0xff)
#define	L_IOC_NR(c)	((uint32_t)(c) & 0xff)
#define	L_IOC_WRITE	1
#define	L_IOC_READ	2

/* Clock ids: libraries built on illumos pass illumos values; accept Linux's too. */
#define	IL_CLOCK_REALTIME	3
#define	IL_CLOCK_MONOTONIC	4
#define	LX_CLOCK_REALTIME	0
#define	LX_CLOCK_MONOTONIC	1

/* ---- driver state ---- */

#define	EVDEV_MAXDEV	32
#define	EVDEV_QLEN	1024		/* events per reader */
#define	MINOR_UINPUT	0
#define	MINOR_EVENT0	1		/* 1..EVDEV_MAXDEV: /dev/input/eventN */
#define	MINOR_INFO	100		/* /dev/input/evdev-info: capabilities only */
/*
 * Each open is a clone minor that keeps the minor it was opened through, so
 * fstat(2) still tells which node an fd belongs to (libinput checks this
 * against udev): CLONE_BIT | node minor << 16 | clone id.
 */
#define	CLONE_BIT	0x40000000u
#define	CLONE_MINOR(node, id)	(CLONE_BIT | ((minor_t)(node) << 16) | (minor_t)(id))
#define	CLONE_ID(m)	((m) & 0xffff)
#define	MAXCLONES	65536

typedef struct ev {
	hrtime_t	mono;
	timestruc_t	real;
	uint16_t	type, code;
	int32_t		value;
} ev_t;

typedef struct evdev_dev {
	kmutex_t	d_lock;
	uint_t		d_refs;		/* owner + readers */
	int		d_index;	/* -1 until created */
	boolean_t	d_active;
	char		d_name[UINPUT_MAX_NAME];
	l_input_id_t	d_id;
	uint8_t		d_evbit[NBYTES(EV_MAX)];
	uint8_t		d_keybit[NBYTES(KEY_MAX)];
	uint8_t		d_relbit[NBYTES(REL_MAX)];
	uint8_t		d_absbit[NBYTES(ABS_MAX)];
	uint8_t		d_mscbit[NBYTES(MSC_MAX)];
	uint8_t		d_swbit[NBYTES(SW_MAX)];
	uint8_t		d_ledbit[NBYTES(LED_MAX)];
	uint8_t		d_sndbit[NBYTES(SND_MAX)];
	uint8_t		d_ffbit[NBYTES(FF_MAX)];
	uint8_t		d_propbit[NBYTES(PROP_MAX)];
	l_absinfo_t	d_abs[ABS_MAX + 1];
	uint8_t		d_key[NBYTES(KEY_MAX)];
	uint8_t		d_led[NBYTES(LED_MAX)];
	uint8_t		d_sw[NBYTES(SW_MAX)];
	uint8_t		d_snd[NBYTES(SND_MAX)];
	int32_t		d_rep[2];
	boolean_t	d_dirty;	/* events since the last SYN_REPORT */
	uint_t		d_nreaders;	/* open, not revoked */
	boolean_t	d_changed;	/* readers or LEDs changed: owner POLLPRI */
	struct evdev_open *d_owner;	/* the uinput open that created it */
	list_t		d_readers;
	struct evdev_open *d_grab;
} evdev_dev_t;

/*
 * OpenSun: EVDEV_INFO on /dev/input/evdev-info (world-readable, no events)
 * describes device N, so unprivileged enumeration (libudev for libinput) can
 * classify devices whose event nodes only root (seatd) may open, as sysfs
 * allows on Linux.
 */
typedef struct evdev_info {
	int32_t		index;		/* in: N of /dev/input/eventN */
	int32_t		active;		/* out: 1 if the device exists */
	char		name[UINPUT_MAX_NAME];
	l_input_id_t	id;
	uint8_t		evbit[NBYTES(EV_MAX)];
	uint8_t		keybit[NBYTES(KEY_MAX)];
	uint8_t		relbit[NBYTES(REL_MAX)];
	uint8_t		absbit[NBYTES(ABS_MAX)];
	uint8_t		mscbit[NBYTES(MSC_MAX)];
	uint8_t		swbit[NBYTES(SW_MAX)];
	uint8_t		ledbit[NBYTES(LED_MAX)];
	uint8_t		propbit[NBYTES(PROP_MAX)];
} evdev_info_t;
#define	EVDEV_INFO_NR	0xf0

typedef enum { O_UINPUT, O_READER } okind_t;

typedef struct evdev_open {
	okind_t		o_kind;
	minor_t		o_minor;
	evdev_dev_t	*o_dev;		/* uinput: staged/created device */
	/* readers, protected by o_dev->d_lock */
	list_node_t	o_node;
	kcondvar_t	o_cv;
	struct pollhead	o_ph;
	ev_t		*o_q;
	uint_t		o_head, o_count;
	int		o_clock;
	boolean_t	o_revoked;
} evdev_open_t;

static dev_info_t	*evdev_dip;
static kmutex_t		evdev_lock;		/* evdev_devs[] */
static evdev_dev_t	*evdev_devs[EVDEV_MAXDEV];
static id_space_t	*evdev_ids;
static void		*evdev_opens;		/* soft state by clone id */

/* ---- helpers ---- */

static boolean_t
bit_test(const uint8_t *b, uint_t n, uint_t max)
{
	return (n <= max && (b[n / 8] & (1 << (n % 8))) != 0);
}

static void
bit_put(uint8_t *b, uint_t n, boolean_t on)
{
	if (on)
		b[n / 8] |= (1 << (n % 8));
	else
		b[n / 8] &= ~(1 << (n % 8));
}

static evdev_dev_t *
dev_alloc(void)
{
	evdev_dev_t *d = kmem_zalloc(sizeof (*d), KM_SLEEP);

	mutex_init(&d->d_lock, NULL, MUTEX_DRIVER, NULL);
	list_create(&d->d_readers, sizeof (evdev_open_t),
	    offsetof(evdev_open_t, o_node));
	d->d_refs = 1;
	d->d_index = -1;
	d->d_rep[0] = 250;	/* delay ms, period ms: Linux defaults */
	d->d_rep[1] = 33;
	bit_put(d->d_evbit, EV_SYN, B_TRUE);
	return (d);
}

static void
dev_rele(evdev_dev_t *d)
{
	mutex_enter(&d->d_lock);
	if (--d->d_refs > 0) {
		mutex_exit(&d->d_lock);
		return;
	}
	mutex_exit(&d->d_lock);
	list_destroy(&d->d_readers);
	mutex_destroy(&d->d_lock);
	kmem_free(d, sizeof (*d));
}

/* The bitmap for EVIOCGBIT/UI_SET_*BIT event type ev, and its max code. */
static uint8_t *
dev_bits(evdev_dev_t *d, uint_t ev, uint_t *maxp)
{
	switch (ev) {
	case 0:		*maxp = EV_MAX;   return (d->d_evbit);
	case EV_KEY:	*maxp = KEY_MAX;  return (d->d_keybit);
	case EV_REL:	*maxp = REL_MAX;  return (d->d_relbit);
	case EV_ABS:	*maxp = ABS_MAX;  return (d->d_absbit);
	case EV_MSC:	*maxp = MSC_MAX;  return (d->d_mscbit);
	case EV_SW:	*maxp = SW_MAX;   return (d->d_swbit);
	case EV_LED:	*maxp = LED_MAX;  return (d->d_ledbit);
	case EV_SND:	*maxp = SND_MAX;  return (d->d_sndbit);
	case EV_FF:	*maxp = FF_MAX;   return (d->d_ffbit);
	default:	return (NULL);
	}
}

/*
 * OpenSun extension: tell the uinput owner that the number of active readers
 * or the LED state changed (POLLPRI on the uinput fd), so a bridge can take a
 * device only while someone reads it, and give the console its keyboard back
 * on VT switch, when seatd revokes the compositor's fds. d_lock held.
 */
static void
dev_changed(evdev_dev_t *d)
{
	d->d_changed = B_TRUE;
	if (d->d_owner != NULL)
		pollwakeup(&d->d_owner->o_ph, POLLPRI | POLLRDBAND);
}

/* A reader stops counting (closed, revoked or device gone). d_lock held. */
static void
reader_gone(evdev_dev_t *d, evdev_open_t *o)
{
	if (!o->o_revoked) {
		o->o_revoked = B_TRUE;
		d->d_nreaders--;
		dev_changed(d);
	}
}

/* Queue one event for a reader; on overflow drop the queue and say so. */
static void
reader_push(evdev_open_t *o, const ev_t *e)
{
	if (o->o_count == EVDEV_QLEN) {
		ev_t *drop = &o->o_q[0];

		*drop = *e;
		drop->type = EV_SYN;
		drop->code = SYN_DROPPED;
		drop->value = 0;
		o->o_head = 0;
		o->o_count = 1;
	}
	o->o_q[(o->o_head + o->o_count) % EVDEV_QLEN] = *e;
	o->o_count++;
}

/* Deliver an event (d_lock held): update state, queue, wake on SYN_REPORT. */
static void
dev_event(evdev_dev_t *d, ev_t *e)
{
	evdev_open_t *o;
	uint_t max;
	uint8_t *bits;

	if (e->type != EV_SYN) {
		bits = dev_bits(d, e->type, &max);
		if (bits == NULL || !bit_test(bits, e->code, max))
			return;		/* not advertised: Linux drops it */
	} else if (e->code == SYN_REPORT) {
		if (!d->d_dirty)
			return;		/* empty packet: Linux drops it */
		d->d_dirty = B_FALSE;
	}
	switch (e->type) {
	case EV_KEY:
		if (e->value == 2)
			break;		/* autorepeat: no state change */
		if (bit_test(d->d_key, e->code, KEY_MAX) == (e->value != 0))
			return;		/* no change: Linux drops it */
		bit_put(d->d_key, e->code, e->value != 0);
		break;
	case EV_LED:
		bit_put(d->d_led, e->code, e->value != 0);
		break;
	case EV_SW:
		bit_put(d->d_sw, e->code, e->value != 0);
		break;
	case EV_SND:
		bit_put(d->d_snd, e->code, e->value != 0);
		break;
	case EV_ABS:
		d->d_abs[e->code].value = e->value;
		break;
	}
	if (e->type != EV_SYN)
		d->d_dirty = B_TRUE;
	for (o = list_head(&d->d_readers); o != NULL;
	    o = list_next(&d->d_readers, o)) {
		if (o->o_revoked || (d->d_grab != NULL && d->d_grab != o))
			continue;
		reader_push(o, e);
		if (e->type == EV_SYN) {
			cv_broadcast(&o->o_cv);
			pollwakeup(&o->o_ph, POLLIN | POLLRDNORM);
		}
	}
}

/* Mark readers dead and wake them (d_lock held). */
static void
dev_hangup(evdev_dev_t *d)
{
	evdev_open_t *o;

	d->d_active = B_FALSE;
	d->d_grab = NULL;
	for (o = list_head(&d->d_readers); o != NULL;
	    o = list_next(&d->d_readers, o)) {
		reader_gone(d, o);
		cv_broadcast(&o->o_cv);
		pollwakeup(&o->o_ph, POLLHUP | POLLERR);
	}
}

static void
uinput_destroy(evdev_open_t *o)
{
	evdev_dev_t *d = o->o_dev;

	mutex_enter(&evdev_lock);
	if (d->d_index >= 0 && evdev_devs[d->d_index] == d)
		evdev_devs[d->d_index] = NULL;
	mutex_exit(&evdev_lock);
	mutex_enter(&d->d_lock);
	d->d_index = -1;
	dev_hangup(d);
	mutex_exit(&d->d_lock);
}

static int
copy_string(const char *s, intptr_t arg, uint_t len, int mode, int *rvalp)
{
	size_t n = strlen(s) + 1;

	if (n > len)
		n = len;
	if (n > 0 && ddi_copyout(s, (void *)arg, n, mode) != 0)
		return (EFAULT);
	*rvalp = (int)n;
	return (0);
}

static int
copy_bits(const uint8_t *b, size_t size, intptr_t arg, uint_t len, int mode,
    int *rvalp)
{
	if (len > size)
		len = size;
	if (len > 0 && ddi_copyout(b, (void *)arg, len, mode) != 0)
		return (EFAULT);
	*rvalp = (int)len;
	return (0);
}

/* ---- entry points ---- */

static int
evdev_open(dev_t *devp, int flag, int otyp, cred_t *cr)
{
	minor_t m = getminor(*devp);
	evdev_open_t *o;
	evdev_dev_t *d = NULL;
	id_t id;

	if (otyp != OTYP_CHR)
		return (EINVAL);
	if (m == MINOR_INFO)
		return (0);		/* stateless: no clone */
	if (m == MINOR_UINPUT) {
		if (secpolicy_sys_devices(cr) != 0)
			return (EPERM);
	} else if (m >= MINOR_EVENT0 && m < MINOR_EVENT0 + EVDEV_MAXDEV) {
		mutex_enter(&evdev_lock);
		d = evdev_devs[m - MINOR_EVENT0];
		if (d == NULL) {
			mutex_exit(&evdev_lock);
			return (ENODEV);
		}
		mutex_enter(&d->d_lock);
		d->d_refs++;
		mutex_exit(&d->d_lock);
		mutex_exit(&evdev_lock);
	} else {
		return (ENXIO);
	}

	if ((id = id_alloc_nosleep(evdev_ids)) == -1 ||
	    ddi_soft_state_zalloc(evdev_opens, id) != DDI_SUCCESS) {
		if (id != -1)
			id_free(evdev_ids, id);
		if (d != NULL)
			dev_rele(d);
		return (ENOMEM);
	}
	o = ddi_get_soft_state(evdev_opens, id);
	o->o_minor = CLONE_MINOR(m, id);
	if (m == MINOR_UINPUT) {
		o->o_kind = O_UINPUT;
		o->o_dev = dev_alloc();
		o->o_dev->d_owner = o;
	} else {
		o->o_kind = O_READER;
		o->o_dev = d;
		o->o_q = kmem_zalloc(sizeof (ev_t) * EVDEV_QLEN, KM_SLEEP);
		o->o_clock = IL_CLOCK_REALTIME;
		cv_init(&o->o_cv, NULL, CV_DRIVER, NULL);
		mutex_enter(&d->d_lock);
		o->o_revoked = !d->d_active;
		list_insert_tail(&d->d_readers, o);
		if (!o->o_revoked) {
			d->d_nreaders++;
			dev_changed(d);
		}
		mutex_exit(&d->d_lock);
	}
	*devp = makedevice(getmajor(*devp), o->o_minor);
	return (0);
}

static evdev_open_t *
evdev_lookup(dev_t dev)
{
	minor_t m = getminor(dev);

	if ((m & CLONE_BIT) == 0)
		return (NULL);
	return (ddi_get_soft_state(evdev_opens, CLONE_ID(m)));
}

static int
evdev_close(dev_t dev, int flag, int otyp, cred_t *cr)
{
	evdev_open_t *o = evdev_lookup(dev);
	evdev_dev_t *d;
	id_t id;

	if (getminor(dev) == MINOR_INFO)
		return (0);
	if (o == NULL)
		return (ENXIO);
	d = o->o_dev;
	id = CLONE_ID(o->o_minor);
	if (o->o_kind == O_UINPUT) {
		uinput_destroy(o);
		mutex_enter(&d->d_lock);
		d->d_owner = NULL;
		mutex_exit(&d->d_lock);
		pollhead_clean(&o->o_ph);
	} else {
		mutex_enter(&d->d_lock);
		if (d->d_grab == o)
			d->d_grab = NULL;
		reader_gone(d, o);
		list_remove(&d->d_readers, o);
		mutex_exit(&d->d_lock);
		pollhead_clean(&o->o_ph);
		cv_destroy(&o->o_cv);
		kmem_free(o->o_q, sizeof (ev_t) * EVDEV_QLEN);
	}
	ddi_soft_state_free(evdev_opens, id);
	id_free(evdev_ids, id);
	dev_rele(d);
	return (0);
}

static int
evdev_read(dev_t dev, struct uio *uio, cred_t *cr)
{
	evdev_open_t *o = evdev_lookup(dev);
	evdev_dev_t *d;
	boolean_t ilp32 = (get_udatamodel() == DATAMODEL_ILP32);
	size_t esz = ilp32 ? sizeof (l_event32_t) : sizeof (l_event64_t);
	int err = 0, n = 0;

	if (o == NULL || o->o_kind != O_READER)
		return (EINVAL);
	if (uio->uio_resid < esz)
		return (EINVAL);
	d = o->o_dev;
	mutex_enter(&d->d_lock);
	while (o->o_count == 0) {
		if (o->o_revoked) {
			mutex_exit(&d->d_lock);
			return (ENODEV);
		}
		if (uio->uio_fmode & (FNDELAY | FNONBLOCK)) {
			mutex_exit(&d->d_lock);
			return (EAGAIN);
		}
		if (cv_wait_sig(&o->o_cv, &d->d_lock) == 0) {
			mutex_exit(&d->d_lock);
			return (EINTR);
		}
	}
	while (o->o_count > 0 && uio->uio_resid >= esz && err == 0) {
		ev_t e = o->o_q[o->o_head];
		int64_t sec, usec;
		l_event64_t e64;
		l_event32_t e32;

		o->o_head = (o->o_head + 1) % EVDEV_QLEN;
		o->o_count--;
		if (o->o_clock == IL_CLOCK_MONOTONIC ||
		    o->o_clock == LX_CLOCK_MONOTONIC) {
			sec = e.mono / NANOSEC;
			usec = (e.mono % NANOSEC) / (NANOSEC / MICROSEC);
		} else {
			sec = e.real.tv_sec;
			usec = e.real.tv_nsec / (NANOSEC / MICROSEC);
		}
		/* uiomove may fault: copy out without the lock held. */
		mutex_exit(&d->d_lock);
		if (ilp32) {
			e32.sec = (int32_t)sec;
			e32.usec = (int32_t)usec;
			e32.type = e.type;
			e32.code = e.code;
			e32.value = e.value;
			err = uiomove(&e32, sizeof (e32), UIO_READ, uio);
		} else {
			e64.sec = sec;
			e64.usec = usec;
			e64.type = e.type;
			e64.code = e.code;
			e64.value = e.value;
			err = uiomove(&e64, sizeof (e64), UIO_READ, uio);
		}
		mutex_enter(&d->d_lock);
		n++;
	}
	mutex_exit(&d->d_lock);
	return (err);
}

static int
evdev_write(dev_t dev, struct uio *uio, cred_t *cr)
{
	evdev_open_t *o = evdev_lookup(dev);
	evdev_dev_t *d;
	boolean_t ilp32 = (get_udatamodel() == DATAMODEL_ILP32);
	size_t esz = ilp32 ? sizeof (l_event32_t) : sizeof (l_event64_t);
	ev_t e;
	int err;

	if (o == NULL)
		return (ENXIO);
	if (uio->uio_resid < esz || uio->uio_resid % esz != 0)
		return (EINVAL);
	d = o->o_dev;
	if (o->o_kind == O_UINPUT && !d->d_active)
		return (EINVAL);	/* write before UI_DEV_CREATE */
	while (uio->uio_resid >= esz) {
		l_event64_t e64;
		l_event32_t e32;

		if (ilp32) {
			if ((err = uiomove(&e32, sizeof (e32), UIO_WRITE,
			    uio)) != 0)
				return (err);
			e.type = e32.type;
			e.code = e32.code;
			e.value = e32.value;
		} else {
			if ((err = uiomove(&e64, sizeof (e64), UIO_WRITE,
			    uio)) != 0)
				return (err);
			e.type = e64.type;
			e.code = e64.code;
			e.value = e64.value;
		}
		e.mono = gethrtime();
		gethrestime(&e.real);
		mutex_enter(&d->d_lock);
		if (o->o_kind == O_UINPUT) {
			dev_event(d, &e);
		} else if (e.type == EV_LED && e.code <= LED_MAX) {
			/* readers may set LEDs; the bridge applies them later */
			bit_put(d->d_led, e.code, e.value != 0);
			dev_changed(d);
		}
		mutex_exit(&d->d_lock);
	}
	return (0);
}

static int
evdev_chpoll(dev_t dev, short events, int anyyet, short *reventsp,
    struct pollhead **phpp)
{
	evdev_open_t *o = evdev_lookup(dev);
	short rev = 0;

	if (o == NULL)
		return (ENXIO);
	if (o->o_kind == O_UINPUT) {
		rev = events & (POLLOUT | POLLWRNORM);
		if (*(volatile boolean_t *)&o->o_dev->d_changed)
			rev |= events & (POLLPRI | POLLRDBAND);
		*reventsp = rev;
		if ((rev == 0 && !anyyet) || (events & POLLET))
			*phpp = &o->o_ph;
		return (0);
	}
	/*
	 * No d_lock here: pollwakeup() is called with d_lock held, and must
	 * not be called with a lock chpoll takes. Word-sized reads are
	 * atomic; the poll framework re-checks after registering.
	 */
	if (*(volatile uint_t *)&o->o_count > 0)
		rev |= events & (POLLIN | POLLRDNORM);
	if (*(volatile boolean_t *)&o->o_revoked)
		rev |= POLLHUP | POLLERR;
	*reventsp = rev;
	if ((rev == 0 && !anyyet) || (events & POLLET))
		*phpp = &o->o_ph;
	return (0);
}

static int
uinput_ioctl(evdev_open_t *o, int cmd, intptr_t arg, int mode, int *rvalp)
{
	evdev_dev_t *d = o->o_dev;
	uint_t nr = L_IOC_NR(cmd), max;
	uint8_t *bits;
	int i, err = 0;

	if (L_IOC_TYPE(cmd) != 'U')
		return (ENOTTY);
	if (nr == 1 || nr == 2 || nr == 44)
		;	/* create, destroy, sysname: allowed any time */
	else if (d->d_active && nr != 45 && nr != 200 && nr != 201)
		return (EINVAL);	/* no changes after UI_DEV_CREATE */

	switch (nr) {
	case 1: {			/* UI_DEV_CREATE */
		if (d->d_active)
			return (EINVAL);
		if (d->d_name[0] == '\0')
			return (EINVAL);
		mutex_enter(&evdev_lock);
		for (i = 0; i < EVDEV_MAXDEV && evdev_devs[i] != NULL; i++)
			;
		if (i == EVDEV_MAXDEV) {
			mutex_exit(&evdev_lock);
			return (ENOSPC);
		}
		mutex_enter(&d->d_lock);
		d->d_index = i;
		d->d_active = B_TRUE;
		mutex_exit(&d->d_lock);
		evdev_devs[i] = d;
		mutex_exit(&evdev_lock);
		return (0);
	}
	case 2:				/* UI_DEV_DESTROY */
		if (!d->d_active)
			return (EINVAL);
		uinput_destroy(o);
		return (0);
	case 3: {			/* UI_DEV_SETUP */
		l_uinput_setup_t s;

		if (ddi_copyin((void *)arg, &s, sizeof (s), mode) != 0)
			return (EFAULT);
		s.name[UINPUT_MAX_NAME - 1] = '\0';
		d->d_id = s.id;
		(void) strlcpy(d->d_name, s.name, sizeof (d->d_name));
		return (0);
	}
	case 4: {			/* UI_ABS_SETUP */
		l_uinput_abs_setup_t s;

		if (ddi_copyin((void *)arg, &s, sizeof (s), mode) != 0)
			return (EFAULT);
		if (s.code > ABS_MAX)
			return (EINVAL);
		d->d_abs[s.code] = s.absinfo;
		return (0);
	}
	case 44: {			/* UI_GET_SYSNAME(len) */
		char name[16];

		if (!d->d_active)
			return (ENOENT);
		(void) snprintf(name, sizeof (name), "input%d", d->d_index);
		return (copy_string(name, arg, L_IOC_SIZE(cmd), mode, rvalp));
	}
	case 45: {			/* UI_GET_VERSION */
		uint_t v = UINPUT_VERSION;

		return (ddi_copyout(&v, (void *)arg, sizeof (v), mode) ?
		    EFAULT : 0);
	}
	case 100: case 101: case 102: case 103: case 104: case 105:
	case 106: case 107: case 109: {	/* UI_SET_*BIT (value, not pointer) */
		static const uint_t ev[] = { 0, EV_KEY, EV_REL, EV_ABS,
		    EV_MSC, EV_LED, EV_SND, EV_FF, 0, EV_SW };

		bits = dev_bits(d, ev[nr - 100], &max);
		if (arg < 0 || arg > max)
			return (EINVAL);
		bit_put(bits, (uint_t)arg, B_TRUE);
		if (nr != 100)
			bit_put(d->d_evbit, ev[nr - 100], B_TRUE);
		return (0);
	}
	case 200: {			/* OpenSun: active readers; clears POLLPRI */
		uint_t v;

		mutex_enter(&d->d_lock);
		v = d->d_nreaders;
		d->d_changed = B_FALSE;
		mutex_exit(&d->d_lock);
		return (ddi_copyout(&v, (void *)arg, sizeof (v), mode) ?
		    EFAULT : 0);
	}
	case 201: {			/* OpenSun: LED bits (EV_LED codes) */
		uint_t v = 0;

		mutex_enter(&d->d_lock);
		bcopy(d->d_led, &v, sizeof (d->d_led));
		mutex_exit(&d->d_lock);
		return (ddi_copyout(&v, (void *)arg, sizeof (v), mode) ?
		    EFAULT : 0);
	}
	case 108:			/* UI_SET_PHYS: accepted, not stored */
		return (0);
	case 110:			/* UI_SET_PROPBIT */
		if (arg < 0 || arg > PROP_MAX)
			return (EINVAL);
		bit_put(d->d_propbit, (uint_t)arg, B_TRUE);
		return (0);
	default:
		err = ENOTTY;
	}
	return (err);
}

static int
reader_ioctl(evdev_open_t *o, int cmd, intptr_t arg, int mode, int *rvalp)
{
	evdev_dev_t *d = o->o_dev;
	uint_t nr = L_IOC_NR(cmd), len = L_IOC_SIZE(cmd), max;
	uint8_t *bits;
	int err = 0, v;

	if (L_IOC_TYPE(cmd) != 'E')
		return (ENOTTY);
	if (o->o_revoked)
		return (ENODEV);

	/* EVIOCGBIT(ev, len) */
	if (nr >= 0x20 && nr < 0x40 && L_IOC_DIR(cmd) == L_IOC_READ) {
		uint8_t tmp[NBYTES(KEY_MAX)];

		mutex_enter(&d->d_lock);
		bits = dev_bits(d, nr - 0x20, &max);
		if (bits == NULL) {
			bzero(tmp, sizeof (tmp));
			max = 0;
		} else {
			bcopy(bits, tmp, NBYTES(max));
		}
		mutex_exit(&d->d_lock);
		return (copy_bits(tmp, bits == NULL ? 0 : NBYTES(max), arg,
		    len, mode, rvalp));
	}
	/* EVIOCGABS(abs) / EVIOCSABS(abs) */
	if (nr >= 0x40 && nr < 0x40 + ABS_MAX + 1) {
		l_absinfo_t a;

		if (L_IOC_DIR(cmd) == L_IOC_READ) {
			mutex_enter(&d->d_lock);
			a = d->d_abs[nr - 0x40];
			mutex_exit(&d->d_lock);
			return (ddi_copyout(&a, (void *)arg,
			    MIN(len, sizeof (a)), mode) ? EFAULT : 0);
		}
	}
	if (nr >= 0xc0 && nr < 0xc0 + ABS_MAX + 1 &&
	    L_IOC_DIR(cmd) == L_IOC_WRITE) {
		l_absinfo_t a;

		if (ddi_copyin((void *)arg, &a, sizeof (a), mode) != 0)
			return (EFAULT);
		mutex_enter(&d->d_lock);
		d->d_abs[nr - 0xc0] = a;
		mutex_exit(&d->d_lock);
		return (0);
	}

	switch (nr) {
	case 0x01:			/* EVIOCGVERSION */
		v = EV_VERSION;
		return (ddi_copyout(&v, (void *)arg, sizeof (v), mode) ?
		    EFAULT : 0);
	case 0x02:			/* EVIOCGID */
		return (ddi_copyout(&d->d_id, (void *)arg, sizeof (d->d_id),
		    mode) ? EFAULT : 0);
	case 0x03:			/* EVIOCGREP / EVIOCSREP */
		if (L_IOC_DIR(cmd) == L_IOC_READ)
			return (ddi_copyout(d->d_rep, (void *)arg,
			    sizeof (d->d_rep), mode) ? EFAULT : 0);
		return (ddi_copyin((void *)arg, d->d_rep, sizeof (d->d_rep),
		    mode) ? EFAULT : 0);
	case 0x06:			/* EVIOCGNAME(len) */
		return (copy_string(d->d_name, arg, len, mode, rvalp));
	case 0x07:			/* EVIOCGPHYS(len) */
	case 0x08:			/* EVIOCGUNIQ(len) */
		return (ENOENT);
	case 0x09:			/* EVIOCGPROP(len) */
		return (copy_bits(d->d_propbit, sizeof (d->d_propbit), arg,
		    len, mode, rvalp));
	case 0x18: {			/* EVIOCGKEY(len) */
		uint8_t tmp[sizeof (d->d_key)];

		mutex_enter(&d->d_lock);
		bcopy(d->d_key, tmp, sizeof (tmp));
		mutex_exit(&d->d_lock);
		return (copy_bits(tmp, sizeof (tmp), arg, len, mode, rvalp));
	}
	case 0x19:			/* EVIOCGLED(len) */
		return (copy_bits(d->d_led, sizeof (d->d_led), arg, len, mode,
		    rvalp));
	case 0x1a:			/* EVIOCGSND(len) */
		return (copy_bits(d->d_snd, sizeof (d->d_snd), arg, len, mode,
		    rvalp));
	case 0x1b:			/* EVIOCGSW(len) */
		return (copy_bits(d->d_sw, sizeof (d->d_sw), arg, len, mode,
		    rvalp));
	case 0x04: case 0x05:		/* EVIOCGKEYCODE / EVIOCSKEYCODE */
	case 0x0a:			/* EVIOCGMTSLOTS */
		return (EINVAL);
	case 0x80: case 0x81:		/* EVIOCSFF / EVIOCRMFF */
		return (EINVAL);
	case 0x84:			/* EVIOCGEFFECTS */
		v = 0;
		return (ddi_copyout(&v, (void *)arg, sizeof (v), mode) ?
		    EFAULT : 0);
	case 0x90:			/* EVIOCGRAB (value) */
		mutex_enter(&d->d_lock);
		if (arg != 0) {
			if (d->d_grab != NULL)
				err = EBUSY;
			else
				d->d_grab = o;
		} else {
			if (d->d_grab != o)
				err = EINVAL;
			else
				d->d_grab = NULL;
		}
		mutex_exit(&d->d_lock);
		return (err);
	case 0x91:			/* EVIOCREVOKE (value must be 0) */
		if (arg != 0)
			return (EINVAL);
		mutex_enter(&d->d_lock);
		reader_gone(d, o);
		if (d->d_grab == o)
			d->d_grab = NULL;
		cv_broadcast(&o->o_cv);
		pollwakeup(&o->o_ph, POLLHUP | POLLERR);
		mutex_exit(&d->d_lock);
		return (0);
	case 0x92: case 0x93:		/* EVIOCGMASK / EVIOCSMASK */
		return (0);
	case 0xa0:			/* EVIOCSCLOCKID (pointer) */
		if (ddi_copyin((void *)arg, &v, sizeof (v), mode) != 0)
			return (EFAULT);
		if (v != IL_CLOCK_REALTIME && v != IL_CLOCK_MONOTONIC &&
		    v != LX_CLOCK_REALTIME && v != LX_CLOCK_MONOTONIC)
			return (EINVAL);
		mutex_enter(&d->d_lock);
		o->o_clock = v;
		o->o_head = o->o_count = 0;	/* Linux flushes on change */
		mutex_exit(&d->d_lock);
		return (0);
	}
	return (ENOTTY);
}

static int
info_ioctl(int cmd, intptr_t arg, int mode)
{
	evdev_info_t *in;
	evdev_dev_t *d;
	int32_t index;
	int err = 0;

	if (L_IOC_TYPE(cmd) != 'E' || L_IOC_NR(cmd) != EVDEV_INFO_NR ||
	    L_IOC_SIZE(cmd) != sizeof (evdev_info_t))
		return (ENOTTY);
	if (ddi_copyin((void *)arg, &index, sizeof (index), mode) != 0)
		return (EFAULT);
	if (index < 0 || index >= EVDEV_MAXDEV)
		return (EINVAL);
	in = kmem_zalloc(sizeof (*in), KM_SLEEP);
	in->index = index;
	mutex_enter(&evdev_lock);
	if ((d = evdev_devs[index]) != NULL) {
		mutex_enter(&d->d_lock);
		in->active = 1;
		bcopy(d->d_name, in->name, sizeof (in->name));
		in->id = d->d_id;
		bcopy(d->d_evbit, in->evbit, sizeof (in->evbit));
		bcopy(d->d_keybit, in->keybit, sizeof (in->keybit));
		bcopy(d->d_relbit, in->relbit, sizeof (in->relbit));
		bcopy(d->d_absbit, in->absbit, sizeof (in->absbit));
		bcopy(d->d_mscbit, in->mscbit, sizeof (in->mscbit));
		bcopy(d->d_swbit, in->swbit, sizeof (in->swbit));
		bcopy(d->d_ledbit, in->ledbit, sizeof (in->ledbit));
		bcopy(d->d_propbit, in->propbit, sizeof (in->propbit));
		mutex_exit(&d->d_lock);
	}
	mutex_exit(&evdev_lock);
	if (ddi_copyout(in, (void *)arg, sizeof (*in), mode) != 0)
		err = EFAULT;
	kmem_free(in, sizeof (*in));
	return (err);
}

static int
evdev_ioctl(dev_t dev, int cmd, intptr_t arg, int mode, cred_t *cr,
    int *rvalp)
{
	evdev_open_t *o = evdev_lookup(dev);

	if (getminor(dev) == MINOR_INFO)
		return (info_ioctl(cmd, arg, mode));
	if (o == NULL)
		return (ENXIO);
	*rvalp = 0;
	if (o->o_kind == O_UINPUT)
		return (uinput_ioctl(o, cmd, arg, mode, rvalp));
	return (reader_ioctl(o, cmd, arg, mode, rvalp));
}

/* ---- autoconfiguration ---- */

static int
evdev_attach(dev_info_t *dip, ddi_attach_cmd_t cmd)
{
	char name[16];
	int i;

	if (cmd != DDI_ATTACH)
		return (DDI_FAILURE);
	if (ddi_get_instance(dip) != 0)
		return (DDI_FAILURE);
	if (ddi_create_minor_node(dip, "uinput", S_IFCHR, MINOR_UINPUT,
	    DDI_PSEUDO, 0) != DDI_SUCCESS)
		goto fail;
	if (ddi_create_minor_node(dip, "evdev-info", S_IFCHR, MINOR_INFO,
	    DDI_PSEUDO, 0) != DDI_SUCCESS)
		goto fail;
	for (i = 0; i < EVDEV_MAXDEV; i++) {
		(void) snprintf(name, sizeof (name), "event%d", i);
		if (ddi_create_minor_node(dip, name, S_IFCHR,
		    MINOR_EVENT0 + i, DDI_PSEUDO, 0) != DDI_SUCCESS)
			goto fail;
	}
	evdev_dip = dip;
	ddi_report_dev(dip);
	return (DDI_SUCCESS);
fail:
	ddi_remove_minor_node(dip, NULL);
	return (DDI_FAILURE);
}

static int
evdev_detach(dev_info_t *dip, ddi_detach_cmd_t cmd)
{
	int i;

	if (cmd != DDI_DETACH)
		return (DDI_FAILURE);
	mutex_enter(&evdev_lock);
	for (i = 0; i < EVDEV_MAXDEV; i++) {
		if (evdev_devs[i] != NULL) {
			mutex_exit(&evdev_lock);
			return (DDI_FAILURE);
		}
	}
	mutex_exit(&evdev_lock);
	ddi_remove_minor_node(dip, NULL);
	evdev_dip = NULL;
	return (DDI_SUCCESS);
}

static int
evdev_getinfo(dev_info_t *dip, ddi_info_cmd_t cmd, void *arg, void **resultp)
{
	switch (cmd) {
	case DDI_INFO_DEVT2DEVINFO:
		*resultp = evdev_dip;
		return (evdev_dip != NULL ? DDI_SUCCESS : DDI_FAILURE);
	case DDI_INFO_DEVT2INSTANCE:
		*resultp = (void *)0;
		return (DDI_SUCCESS);
	default:
		return (DDI_FAILURE);
	}
}

static struct cb_ops evdev_cb_ops = {
	evdev_open,		/* open */
	evdev_close,		/* close */
	nodev,			/* strategy */
	nodev,			/* print */
	nodev,			/* dump */
	evdev_read,		/* read */
	evdev_write,		/* write */
	evdev_ioctl,		/* ioctl */
	nodev,			/* devmap */
	nodev,			/* mmap */
	nodev,			/* segmap */
	evdev_chpoll,		/* chpoll */
	ddi_prop_op,		/* prop_op */
	NULL,			/* streamtab */
	D_NEW | D_MP,		/* flags */
	CB_REV,
	nodev,			/* aread */
	nodev			/* awrite */
};

static struct dev_ops evdev_dev_ops = {
	DEVO_REV, 0, evdev_getinfo, nulldev, nulldev, evdev_attach,
	evdev_detach, nodev, &evdev_cb_ops, NULL, NULL,
	ddi_quiesce_not_needed
};

static struct modldrv evdev_modldrv = {
	&mod_driverops, "Linux evdev/uinput compatible input", &evdev_dev_ops
};

static struct modlinkage evdev_modlinkage = {
	MODREV_1, { &evdev_modldrv, NULL }
};

int
_init(void)
{
	int err;

	if ((err = ddi_soft_state_init(&evdev_opens, sizeof (evdev_open_t),
	    16)) != 0)
		return (err);
	mutex_init(&evdev_lock, NULL, MUTEX_DRIVER, NULL);
	evdev_ids = id_space_create("evdev_clones", 0, MAXCLONES);
	if ((err = mod_install(&evdev_modlinkage)) != 0) {
		id_space_destroy(evdev_ids);
		mutex_destroy(&evdev_lock);
		ddi_soft_state_fini(&evdev_opens);
	}
	return (err);
}

int
_fini(void)
{
	int err;

	if ((err = mod_remove(&evdev_modlinkage)) != 0)
		return (err);
	id_space_destroy(evdev_ids);
	mutex_destroy(&evdev_lock);
	ddi_soft_state_fini(&evdev_opens);
	return (0);
}

int
_info(struct modinfo *mip)
{
	return (mod_info(&evdev_modlinkage, mip));
}
