/*
 * bochsdrm: a minimal KMS driver for QEMU's standard VGA ("bochs dispi",
 * PCI 1234:1111), speaking the Linux DRM ioctl ABI so libdrm, Mesa's
 * kms_swrast, smithay (cosmic-comp) and wlroots can drive the display.
 *
 * It is a pseudo device next to vgatext, which keeps owning the PCI node and
 * the text console: when a client lights the CRTC the console is put in
 * KD_GRAPHICS through /dev/fb (as an X server does) and dispi is switched on;
 * when the scanout's owner goes away, dispi is switched off and the console
 * gets KD_TEXT back.
 *
 * What it offers, one of each, Linux-style ids:
 *	CRTC 31, connector 32 (Virtual-1), encoder 33, primary plane 34
 *	dumb buffers (kernel memory, mmap via MAP_DUMB), GEM flink/open
 *	PRIME: an exported buffer is a new fd on a clone of this driver bound
 *	to the buffer; mmap() at offset 0 maps it, lseek(SEEK_END) gives its
 *	size, DMA_BUF_IOCTL_SYNC is accepted (CPU-coherent)
 *	legacy modesetting: SETCRTC, PAGE_FLIP (+ events, 60 Hz), DIRTYFB
 * Buffers are copied into VRAM on SETCRTC/PAGE_FLIP/DIRTYFB (as Linux's
 * simpledrm does); no atomic, no cursor plane (compositors draw it).
 *
 * Minors: card0 = 0, prime = 255; each open becomes a clone minor
 * (id << 8 | node) so per-open state works and the node stays visible in
 * minor & 0xff (DRM node type: minor >> 6 within that byte).
 *
 * SPDX-License-Identifier: CDDL-1.0
 * Copyright 2026 OpenSun
 */

#include <sys/types.h>
#include <sys/param.h>
#include <sys/errno.h>
#include <sys/conf.h>
#include <sys/modctl.h>
#include <sys/stat.h>
#include <sys/open.h>
#include <sys/file.h>
#include <sys/fcntl.h>
#include <sys/cred.h>
#include <sys/kmem.h>
#include <sys/poll.h>
#include <sys/list.h>
#include <sys/id_space.h>
#include <sys/ksynch.h>
#include <sys/mman.h>
#include <sys/vnode.h>
#include <sys/kd.h>
#include <sys/time.h>
#include <sys/sysmacros.h>
#include <sys/ddi.h>
#include <sys/sunddi.h>
#include <sys/sunndi.h>
#include <sys/sunldi.h>
#include <sys/ddidevmap.h>
#include <sys/ddi_periodic.h>
#include <sys/devops.h>

extern caddr_t psm_map_phys_new(paddr_t, size_t, int);
extern void psm_unmap_phys(caddr_t, size_t);
extern struct vnode *makespecvp(dev_t, vtype_t);

/* ---- Linux DRM ABI (LP64) ---- */

#define	L_IOC_NR(c)	((c) & 0xff)
#define	L_IOC_TYPE(c)	(((c) >> 8) & 0xff)
#define	L_IOC_SIZE(c)	(((c) >> 16) & 0x3fff)

typedef struct {
	int32_t version_major, version_minor, version_patchlevel;
	uint64_t name_len, name, date_len, date, desc_len, desc;
} l_drm_version_t;

typedef struct { uint64_t unique_len, unique; } l_drm_unique_t;
typedef struct { uint32_t magic; } l_drm_auth_t;
typedef struct { int32_t di_major, di_minor, dd_major, dd_minor; } l_drm_set_version_t;
typedef struct { uint32_t handle, pad; } l_gem_close_t;
typedef struct { uint32_t handle, name; } l_gem_flink_t;
typedef struct { uint32_t name, handle; uint64_t size; } l_gem_open_t;
typedef struct { uint64_t capability, value; } l_get_cap_t;
typedef struct { uint64_t capability, value; } l_set_client_cap_t;
typedef struct { uint32_t handle, flags; int32_t fd; } l_prime_handle_t;
typedef struct {
	uint32_t type, sequence;
	int64_t tval_sec, tval_usec;	/* reply; request: signal */
} l_wait_vblank_t;

typedef struct {
	uint32_t clock;
	uint16_t hdisplay, hsync_start, hsync_end, htotal, hskew;
	uint16_t vdisplay, vsync_start, vsync_end, vtotal, vscan;
	uint32_t vrefresh, flags, type;
	char name[32];
} l_modeinfo_t;

typedef struct {
	uint64_t fb_id_ptr, crtc_id_ptr, connector_id_ptr, encoder_id_ptr;
	uint32_t count_fbs, count_crtcs, count_connectors, count_encoders;
	uint32_t min_width, max_width, min_height, max_height;
} l_card_res_t;

typedef struct {
	uint64_t set_connectors_ptr;
	uint32_t count_connectors, crtc_id, fb_id, x, y, gamma_size, mode_valid;
	l_modeinfo_t mode;
} l_crtc_t;

typedef struct {
	uint32_t encoder_id, encoder_type, crtc_id, possible_crtcs, possible_clones;
} l_get_encoder_t;

typedef struct {
	uint64_t encoders_ptr, modes_ptr, props_ptr, prop_values_ptr;
	uint32_t count_modes, count_props, count_encoders;
	uint32_t encoder_id, connector_id, connector_type, connector_type_id;
	uint32_t connection, mm_width, mm_height, subpixel, pad;
} l_get_connector_t;

typedef struct { uint64_t value; char name[32]; } l_prop_enum_t;
typedef struct {
	uint64_t values_ptr, enum_blob_ptr;
	uint32_t prop_id, flags;
	char name[32];
	uint32_t count_values, count_enum_blobs;
} l_get_property_t;
typedef struct { uint64_t value; uint32_t prop_id, connector_id; } l_connector_set_property_t;
typedef struct { uint64_t props_ptr, prop_values_ptr; uint32_t count_props, obj_id, obj_type, pad; } l_obj_get_properties_t;
typedef struct { uint64_t value; uint32_t prop_id, obj_id, obj_type, pad; } l_obj_set_property_t;
typedef struct { uint32_t crtc_id, gamma_size; uint64_t red, green, blue; } l_crtc_lut_t;

typedef struct { uint32_t fb_id, width, height, pitch, bpp, depth, handle; } l_fb_cmd_t;
typedef struct {
	uint32_t fb_id, width, height, pixel_format, flags;
	uint32_t handles[4], pitches[4], offsets[4];
	uint32_t pad;
	uint64_t modifier[4];
} l_fb_cmd2_t;
typedef struct { uint32_t crtc_id, fb_id, flags, reserved; uint64_t user_data; } l_page_flip_t;
typedef struct { uint32_t fb_id, flags, color, num_clips; uint64_t clips_ptr; } l_fb_dirty_t;
typedef struct { uint32_t height, width, bpp, flags, handle, pitch; uint64_t size; } l_create_dumb_t;
typedef struct { uint32_t handle, pad; uint64_t offset; } l_map_dumb_t;
typedef struct { uint32_t handle; } l_destroy_dumb_t;
typedef struct { uint64_t plane_id_ptr; uint32_t count_planes, pad; } l_get_plane_res_t;
typedef struct {
	uint32_t plane_id, crtc_id, fb_id, possible_crtcs, gamma_size, count_format_types;
	uint64_t format_type_ptr;
} l_get_plane_t;

typedef struct { uint32_t type, length; } l_drm_event_t;
typedef struct {
	l_drm_event_t base;
	uint64_t user_data;
	uint32_t tv_sec, tv_usec, sequence, crtc_id;
} l_event_vblank_t;

/* ioctl numbers ('d') */
#define	NR_VERSION		0x00
#define	NR_GET_UNIQUE		0x01
#define	NR_GET_MAGIC		0x02
#define	NR_SET_VERSION		0x07
#define	NR_GEM_CLOSE		0x09
#define	NR_GEM_FLINK		0x0a
#define	NR_GEM_OPEN		0x0b
#define	NR_GET_CAP		0x0c
#define	NR_SET_CLIENT_CAP	0x0d
#define	NR_AUTH_MAGIC		0x11
#define	NR_SET_MASTER		0x1e
#define	NR_DROP_MASTER		0x1f
#define	NR_PRIME_HANDLE_TO_FD	0x2d
#define	NR_PRIME_FD_TO_HANDLE	0x2e
#define	NR_WAIT_VBLANK		0x3a
#define	NR_MODE_GETRESOURCES	0xa0
#define	NR_MODE_GETCRTC		0xa1
#define	NR_MODE_SETCRTC		0xa2
#define	NR_MODE_CURSOR		0xa3
#define	NR_MODE_GETGAMMA	0xa4
#define	NR_MODE_SETGAMMA	0xa5
#define	NR_MODE_GETENCODER	0xa6
#define	NR_MODE_GETCONNECTOR	0xa7
#define	NR_MODE_GETPROPERTY	0xaa
#define	NR_MODE_SETPROPERTY	0xab
#define	NR_MODE_GETPROPBLOB	0xac
#define	NR_MODE_GETFB		0xad
#define	NR_MODE_ADDFB		0xae
#define	NR_MODE_RMFB		0xaf
#define	NR_MODE_PAGE_FLIP	0xb0
#define	NR_MODE_DIRTYFB		0xb1
#define	NR_MODE_CREATE_DUMB	0xb2
#define	NR_MODE_MAP_DUMB	0xb3
#define	NR_MODE_DESTROY_DUMB	0xb4
#define	NR_MODE_GETPLANERES	0xb5
#define	NR_MODE_GETPLANE	0xb6
#define	NR_MODE_SETPLANE	0xb7
#define	NR_MODE_ADDFB2		0xb8
#define	NR_MODE_OBJ_GETPROPS	0xb9
#define	NR_MODE_OBJ_SETPROP	0xba
#define	NR_MODE_CURSOR2		0xbb
#define	NR_MODE_ATOMIC		0xbc
#define	NR_MODE_GETFB2		0xce

#define	DRM_CAP_DUMB_BUFFER		0x1
#define	DRM_CAP_VBLANK_HIGH_CRTC	0x2
#define	DRM_CAP_DUMB_PREFERRED_DEPTH	0x3
#define	DRM_CAP_DUMB_PREFER_SHADOW	0x4
#define	DRM_CAP_PRIME			0x5
#define	DRM_CAP_TIMESTAMP_MONOTONIC	0x6
#define	DRM_CAP_ASYNC_PAGE_FLIP		0x7
#define	DRM_CAP_CURSOR_WIDTH		0x8
#define	DRM_CAP_CURSOR_HEIGHT		0x9
#define	DRM_CAP_ADDFB2_MODIFIERS	0x10
#define	DRM_CAP_PAGE_FLIP_TARGET	0x11
#define	DRM_CAP_CRTC_IN_VBLANK_EVENT	0x12
#define	DRM_CAP_SYNCOBJ			0x13
#define	DRM_CAP_SYNCOBJ_TIMELINE	0x14
#define	DRM_CAP_ATOMIC_ASYNC_PAGE_FLIP	0x15

#define	DRM_CLIENT_CAP_STEREO_3D	1
#define	DRM_CLIENT_CAP_UNIVERSAL_PLANES	2
#define	DRM_CLIENT_CAP_ATOMIC		3

#define	DRM_MODE_OBJECT_CRTC		0xccccccccU
#define	DRM_MODE_OBJECT_CONNECTOR	0xc0c0c0c0U
#define	DRM_MODE_OBJECT_ENCODER		0xe0e0e0e0U
#define	DRM_MODE_OBJECT_PLANE		0xeeeeeeeeU
#define	DRM_MODE_OBJECT_ANY		0

#define	DRM_MODE_PROP_RANGE	(1 << 1)
#define	DRM_MODE_PROP_IMMUTABLE	(1 << 2)
#define	DRM_MODE_PROP_ENUM	(1 << 3)

#define	DRM_MODE_TYPE_PREFERRED	(1 << 3)
#define	DRM_MODE_TYPE_DRIVER	(1 << 6)
#define	DRM_MODE_FLAG_NHSYNC	(1 << 1)
#define	DRM_MODE_FLAG_PVSYNC	(1 << 2)

#define	DRM_MODE_PAGE_FLIP_EVENT	0x01
#define	DRM_MODE_FB_MODIFIERS		(1 << 1)
#define	DRM_EVENT_FLIP_COMPLETE		0x02

#define	DRM_VBLANK_EVENT	0x04000000
#define	DRM_VBLANK_RELATIVE	0x1

#define	FOURCC(a, b, c, d) ((uint32_t)(a) | ((uint32_t)(b) << 8) | \
	((uint32_t)(c) << 16) | ((uint32_t)(d) << 24))
#define	DRM_FORMAT_XRGB8888	FOURCC('X', 'R', '2', '4')
#define	DRM_FORMAT_ARGB8888	FOURCC('A', 'R', '2', '4')

#define	ID_CRTC		31
#define	ID_CONNECTOR	32
#define	ID_ENCODER	33
#define	ID_PLANE	34
#define	PROP_DPMS	1
#define	PROP_TYPE	2

/* DMA_BUF_IOCTL_SYNC = Linux _IOW('b', 0, uint64_t) */
#define	L_DMA_BUF_IOCTL_SYNC	0x40086200

/* ---- bochs dispi (QEMU std VGA MMIO BAR: VGA ports at 0x400, dispi 0x500) ---- */
#define	DISPI_ID		0x0
#define	DISPI_XRES		0x1
#define	DISPI_YRES		0x2
#define	DISPI_BPP		0x3
#define	DISPI_ENABLE		0x4
#define	DISPI_BANK		0x5
#define	DISPI_VIRT_WIDTH	0x6
#define	DISPI_VIRT_HEIGHT	0x7
#define	DISPI_X_OFFSET		0x8
#define	DISPI_Y_OFFSET		0x9
#define	DISPI_VIDEO_MEMORY_64K	0xa
#define	DISPI_ENABLED		0x01
#define	DISPI_LFB_ENABLED	0x40

/* ---- driver state ---- */

#define	NODE_CARD	0
#define	NODE_PRIME	255
#define	BD_PRIME_PATH	"/devices/pseudo/bochsdrm@0:prime"
#define	CLONE_MINOR(id, node)	(((minor_t)(id) << 8) | (node))
#define	CLONE_ID(m)	((m) >> 8)
#define	MAXCLONES	1024		/* minor < 0x40000: fits a 32-bit dev_t */
#define	MAX_BO_BYTES	(512ULL << 20)	/* all dumb buffers together */
#define	NEVENTS		16
#define	VBLANK_NS	16666667LL

typedef struct bo {
	list_node_t	bo_link;
	uint32_t	bo_name;	/* global: flink name and mmap key */
	size_t		bo_size;
	caddr_t		bo_kva;
	ddi_umem_cookie_t bo_cookie;
	uint_t		bo_refs;	/* handles, fbs, prime fds, mappings */
} bo_t;

typedef struct handle {
	list_node_t	h_link;
	uint32_t	h_id;
	bo_t		*h_bo;
} handle_t;

struct client;

typedef struct fb {
	list_node_t	fb_link;
	uint32_t	fb_id;
	struct client	*fb_owner;
	bo_t		*fb_bo;
	uint32_t	fb_width, fb_height, fb_pitch, fb_offset, fb_format;
} fb_t;

typedef struct client {
	minor_t		c_minor;
	int		c_node;
	list_t		c_handles;
	uint32_t	c_next_handle;
	bo_t		*c_prime_bo;	/* NODE_PRIME: the exported buffer */
	boolean_t	c_universal;
	volatile uint_t	c_nevents;
	l_event_vblank_t c_events[NEVENTS];
	uint_t		c_ev_head;
	uint64_t	c_serial;	/* unique for the life of the driver */
	uint64_t	c_auth_master;	/* serial of the master that authenticated us */
	kcondvar_t	c_cv;
	struct pollhead	c_ph;
} client_t;

typedef struct { uint16_t w, h; } mode_size_t;
static const mode_size_t modes_all[] = {
	{ 1280, 800 },		/* preferred */
	{ 1920, 1080 }, { 1600, 900 }, { 1440, 900 }, { 1366, 768 },
	{ 1280, 1024 }, { 1280, 720 }, { 1024, 768 }, { 800, 600 },
};
#define	NMODES_ALL	(sizeof (modes_all) / sizeof (modes_all[0]))

static dev_info_t	*bd_dip;
static kmutex_t		bd_lock;	/* everything below */
static kmutex_t		bd_export_lock;	/* serializes PRIME exports */
static id_space_t	*bd_clone_ids;
static void		*bd_clients;	/* soft state by clone id */
static list_t		bd_bos, bd_fbs;
static uint32_t		bd_next_bo = 1, bd_next_fb = 100;
static uint64_t		bd_bo_bytes;
static bo_t		*bd_export_bo;	/* handed to the exporting thread's open */
static kthread_t	*bd_export_thread;
static client_t		*bd_master;
static uint64_t		bd_next_serial = 1;

static caddr_t		bd_mmio, bd_vram;
static paddr_t		bd_mmio_pa, bd_vram_pa;
static size_t		bd_mmio_len, bd_vram_len;
static char		bd_unique[32];
static mode_size_t	bd_modes[NMODES_ALL];
static uint_t		bd_nmodes;

static uint16_t		bd_saved[10];	/* dispi regs 1..9 before we lit the CRTC */
static boolean_t	bd_active;	/* dispi on, console in KD_GRAPHICS */
static uint_t		bd_mode;	/* index into bd_modes */
static fb_t		*bd_scanout;
static uint32_t		bd_dpms;
static ldi_handle_t	bd_fb_lh;
static ldi_ident_t	bd_li;
static ddi_periodic_t	bd_periodic;
static uint32_t		bd_seq;
static struct {
	client_t	*client;
	uint64_t	user_data;
	boolean_t	pending;
} bd_flip;

static int bd_devmap_map(devmap_cookie_t, dev_t, uint_t, offset_t, size_t, void **);
static int bd_devmap_dup(devmap_cookie_t, void *, devmap_cookie_t, void **);
static void bd_devmap_unmap(devmap_cookie_t, void *, offset_t, size_t,
    devmap_cookie_t, void **, devmap_cookie_t, void **);
static struct devmap_callback_ctl bd_devmap_cb = {
	DEVMAP_OPS_REV, bd_devmap_map, NULL, bd_devmap_dup, bd_devmap_unmap
};

/* ---- hardware ---- */

static void
dispi_write(uint_t idx, uint16_t v)
{
	*(volatile uint16_t *)(bd_mmio + 0x500 + idx * 2) = v;
}

static uint16_t
dispi_read(uint_t idx)
{
	return (*(volatile uint16_t *)(bd_mmio + 0x500 + idx * 2));
}

static uint8_t
vga_read(uint_t port)
{
	return (*(volatile uint8_t *)(bd_mmio + 0x400 + port - 0x3c0));
}

static void
vga_write(uint_t port, uint8_t v)
{
	*(volatile uint8_t *)(bd_mmio + 0x400 + port - 0x3c0) = v;
}

static void
dispi_setmode(uint_t w, uint_t h)
{
	dispi_write(DISPI_ENABLE, 0);
	dispi_write(DISPI_BPP, 32);
	dispi_write(DISPI_XRES, w);
	dispi_write(DISPI_YRES, h);
	dispi_write(DISPI_BANK, 0);
	dispi_write(DISPI_VIRT_WIDTH, w);
	dispi_write(DISPI_VIRT_HEIGHT, h);
	dispi_write(DISPI_X_OFFSET, 0);
	dispi_write(DISPI_Y_OFFSET, 0);
	dispi_write(DISPI_ENABLE, DISPI_ENABLED | DISPI_LFB_ENABLED);
	/* unblank: attribute controller palette access off (video on) */
	(void) vga_read(0x3da);
	vga_write(0x3c0, 0x20);
}

static void
dispi_save(void)
{
	uint_t i;

	for (i = DISPI_XRES; i <= DISPI_Y_OFFSET; i++)
		bd_saved[i] = dispi_read(i);
}

static void
dispi_off(void)
{
	uint8_t mode;
	uint_t i;

	if (bd_saved[DISPI_ENABLE] & DISPI_ENABLED) {
		/*
		 * A framebuffer console (the loader set a VBE mode): put that
		 * mode back; KD_TEXT then redraws the console into it.
		 */
		dispi_write(DISPI_ENABLE, 0);
		for (i = DISPI_XRES; i <= DISPI_Y_OFFSET; i++)
			if (i != DISPI_ENABLE)
				dispi_write(i, bd_saved[i]);
		dispi_write(DISPI_ENABLE, bd_saved[DISPI_ENABLE]);
		return;
	}
	dispi_write(DISPI_ENABLE, 0);
	/*
	 * QEMU switched the VGA registers to graphics when dispi came on.
	 * Flag the attribute controller as graphics so vgatext's KD_TEXT
	 * reprograms the whole text mode (and the font, which VRAM lost).
	 */
	(void) vga_read(0x3da);
	vga_write(0x3c0, 0x10);
	mode = vga_read(0x3c1);
	vga_write(0x3c0, mode | 0x01);
	(void) vga_read(0x3da);
	vga_write(0x3c0, 0x20);
}

/* Copy a framebuffer into VRAM (shadow -> scanout). */
static void
scanout_copy(fb_t *fb)
{
	const mode_size_t *m = &bd_modes[bd_mode];
	uint_t y, w = MIN(m->w, fb->fb_width), h = MIN(m->h, fb->fb_height);
	caddr_t src = fb->fb_bo->bo_kva + fb->fb_offset;

	for (y = 0; y < h; y++)
		bcopy(src + (size_t)y * fb->fb_pitch,
		    bd_vram + (size_t)y * m->w * 4, w * 4);
}

static void
vblank_tick(void *arg)
{
	client_t *c;
	hrtime_t now;
	l_event_vblank_t *ev;

	mutex_enter(&bd_lock);
	bd_seq++;
	if (bd_flip.pending) {
		c = bd_flip.client;
		bd_flip.pending = B_FALSE;
		if (c != NULL && c->c_nevents < NEVENTS) {
			now = gethrtime();
			ev = &c->c_events[(c->c_ev_head + c->c_nevents) % NEVENTS];
			ev->base.type = DRM_EVENT_FLIP_COMPLETE;
			ev->base.length = sizeof (*ev);
			ev->user_data = bd_flip.user_data;
			ev->tv_sec = (uint32_t)(now / NANOSEC);
			ev->tv_usec = (uint32_t)((now % NANOSEC) / 1000);
			ev->sequence = bd_seq;
			ev->crtc_id = ID_CRTC;
			c->c_nevents++;
			cv_broadcast(&c->c_cv);
			/* chpoll takes no lock, so this is safe under bd_lock */
			pollwakeup(&c->c_ph, POLLIN | POLLRDNORM);
		}
	}
	mutex_exit(&bd_lock);
}

/* Light the CRTC: console to KD_GRAPHICS, dispi on. bd_lock held. */
static int
crtc_on(uint_t mode)
{
	int rval, err;

	if (!bd_active) {
		err = ldi_open_by_name("/dev/fb", FREAD | FWRITE, kcred,
		    &bd_fb_lh, bd_li);
		if (err == 0) {
			err = ldi_ioctl(bd_fb_lh, KDSETMODE, KD_GRAPHICS,
			    FKIOCTL, kcred, &rval);
			if (err != 0)
				cmn_err(CE_NOTE, "bochsdrm: KD_GRAPHICS: %d", err);
		} else {
			cmn_err(CE_NOTE, "bochsdrm: open /dev/fb: %d", err);
			bd_fb_lh = NULL;
		}
		dispi_save();
		bd_active = B_TRUE;
		bd_mode = mode;
		dispi_setmode(bd_modes[mode].w, bd_modes[mode].h);
	} else if (mode != bd_mode) {
		bd_mode = mode;
		dispi_setmode(bd_modes[mode].w, bd_modes[mode].h);
	}
	return (0);
}

/* Turn the CRTC off and give the console back. bd_lock held. */
static void
crtc_off(void)
{
	int rval;

	bd_scanout = NULL;
	bd_flip.pending = B_FALSE;
	bd_flip.client = NULL;
	if (!bd_active)
		return;
	bd_active = B_FALSE;
	dispi_off();
	if (bd_fb_lh != NULL) {
		int e = ldi_ioctl(bd_fb_lh, KDSETMODE, KD_TEXT, FKIOCTL,
		    kcred, &rval);
		if (e != 0)
			cmn_err(CE_NOTE, "bochsdrm: KD_TEXT: %d", e);
		(void) ldi_close(bd_fb_lh, FREAD | FWRITE, kcred);
		bd_fb_lh = NULL;
	}
}

/* ---- objects ---- */

static void
bo_rele(bo_t *bo)
{
	ASSERT(MUTEX_HELD(&bd_lock));
	if (--bo->bo_refs > 0)
		return;
	list_remove(&bd_bos, bo);
	bd_bo_bytes -= bo->bo_size;
	ddi_umem_free(bo->bo_cookie);
	kmem_free(bo, sizeof (*bo));
}

static bo_t *
bo_by_name(uint32_t name)
{
	bo_t *bo;

	for (bo = list_head(&bd_bos); bo != NULL; bo = list_next(&bd_bos, bo))
		if (bo->bo_name == name)
			return (bo);
	return (NULL);
}

static handle_t *
handle_find(client_t *c, uint32_t id)
{
	handle_t *h;

	for (h = list_head(&c->c_handles); h != NULL;
	    h = list_next(&c->c_handles, h))
		if (h->h_id == id)
			return (h);
	return (NULL);
}

/* A handle for bo in c: the existing one (GEM handles are per buffer). */
static uint32_t
handle_get(client_t *c, bo_t *bo)
{
	handle_t *h;

	for (h = list_head(&c->c_handles); h != NULL;
	    h = list_next(&c->c_handles, h))
		if (h->h_bo == bo)
			return (h->h_id);
	h = kmem_zalloc(sizeof (*h), KM_SLEEP);
	do {
		h->h_id = c->c_next_handle++;
		if (h->h_id == 0)
			h->h_id = c->c_next_handle++;
	} while (handle_find(c, h->h_id) != NULL);
	h->h_bo = bo;
	bo->bo_refs++;
	list_insert_tail(&c->c_handles, h);
	return (h->h_id);
}

static void
handle_free(client_t *c, handle_t *h)
{
	list_remove(&c->c_handles, h);
	bo_rele(h->h_bo);
	kmem_free(h, sizeof (*h));
}

static fb_t *
fb_find(uint32_t id)
{
	fb_t *fb;

	for (fb = list_head(&bd_fbs); fb != NULL; fb = list_next(&bd_fbs, fb))
		if (fb->fb_id == id)
			return (fb);
	return (NULL);
}

static void
fb_free(fb_t *fb)
{
	if (bd_scanout == fb)
		crtc_off();
	list_remove(&bd_fbs, fb);
	bo_rele(fb->fb_bo);
	kmem_free(fb, sizeof (*fb));
}

static void
fill_mode(l_modeinfo_t *mi, uint_t i)
{
	uint_t w = bd_modes[i].w, h = bd_modes[i].h;

	bzero(mi, sizeof (*mi));
	mi->hdisplay = w;
	mi->hsync_start = w + 48;
	mi->hsync_end = w + 80;
	mi->htotal = w + 160;
	mi->vdisplay = h;
	mi->vsync_start = h + 3;
	mi->vsync_end = h + 9;
	mi->vtotal = h + 30;
	mi->vrefresh = 60;
	mi->clock = (uint32_t)((uint64_t)mi->htotal * mi->vtotal * 60 / 1000);
	mi->flags = DRM_MODE_FLAG_NHSYNC | DRM_MODE_FLAG_PVSYNC;
	mi->type = DRM_MODE_TYPE_DRIVER | (i == 0 ? DRM_MODE_TYPE_PREFERRED : 0);
	(void) snprintf(mi->name, sizeof (mi->name), "%ux%u", w, h);
}

static int
copyout_u32s(const uint32_t *v, uint_t n, uint64_t uptr, int mode)
{
	if (n == 0)
		return (0);
	return (ddi_copyout(v, (void *)(uintptr_t)uptr, n * sizeof (uint32_t),
	    mode) ? EFAULT : 0);
}

static int
copyout_str(const char *s, uint64_t *lenp, uint64_t uptr, int mode)
{
	size_t n = strlen(s);

	if (*lenp > 0 && ddi_copyout(s, (void *)(uintptr_t)uptr,
	    MIN(n, *lenp), mode) != 0)
		return (EFAULT);
	*lenp = n;
	return (0);
}

/* ---- PRIME ---- */

static int
prime_export(client_t *c, bo_t *bo, uint32_t flags, int32_t *fdp, cred_t *cr)
{
	file_t *fp;
	vnode_t *vp;
	int fd, err;

	if ((err = falloc(NULL, FREAD | FWRITE, &fp, &fd)) != 0)
		return (err);
	vp = makespecvp(makedevice(ddi_driver_major(bd_dip), NODE_PRIME), VCHR);
	/*
	 * The clone inherits this path; specfind() (mmap: segdev_create)
	 * ignores vnodes without one.
	 */
	vn_setpath_str(vp, BD_PRIME_PATH, sizeof (BD_PRIME_PATH) - 1);
	mutex_enter(&bd_export_lock);
	mutex_enter(&bd_lock);
	bo->bo_refs++;		/* the new prime clone's reference */
	bd_export_bo = bo;
	bd_export_thread = curthread;
	mutex_exit(&bd_lock);
	err = VOP_OPEN(&vp, FREAD | FWRITE, cr, NULL);
	mutex_enter(&bd_lock);
	bd_export_thread = NULL;
	if (bd_export_bo != NULL) {	/* open failed before taking it */
		bd_export_bo = NULL;
		bo_rele(bo);
		if (err == 0)
			err = EIO;
	}
	mutex_exit(&bd_lock);
	mutex_exit(&bd_export_lock);
	if (err != 0) {
		VN_RELE(vp);
		setf(fd, NULL);
		unfalloc(fp);
		return (err);
	}
	fp->f_vnode = vp;
	mutex_exit(&fp->f_tlock);
	setf(fd, fp);
	if (flags & O_CLOEXEC)
		f_setfd_or(fd, FD_CLOEXEC);
	*fdp = fd;
	return (0);
}

static int
prime_import(client_t *c, int fd, uint32_t *handlep)
{
	file_t *fp;
	vnode_t *vp;
	client_t *pc;
	int err = 0;

	if ((fp = getf(fd)) == NULL)
		return (EBADF);
	vp = fp->f_vnode;
	if (vp == NULL || vp->v_type != VCHR ||
	    getmajor(vp->v_rdev) != ddi_driver_major(bd_dip)) {
		releasef(fd);
		return (EINVAL);
	}
	mutex_enter(&bd_lock);
	pc = ddi_get_soft_state(bd_clients, CLONE_ID(getminor(vp->v_rdev)));
	if (pc == NULL || pc->c_prime_bo == NULL)
		err = EINVAL;
	else
		*handlep = handle_get(c, pc->c_prime_bo);
	mutex_exit(&bd_lock);
	releasef(fd);
	return (err);
}

/* ---- entry points ---- */

static int
bd_open(dev_t *devp, int flag, int otyp, cred_t *cr)
{
	minor_t m = getminor(*devp);
	client_t *c;
	id_t id;

	if (otyp != OTYP_CHR)
		return (EINVAL);
	if (m != NODE_CARD && m != NODE_PRIME)
		return (ENXIO);
	if ((id = id_alloc_nosleep(bd_clone_ids)) == -1)
		return (EAGAIN);
	if (ddi_soft_state_zalloc(bd_clients, id) != DDI_SUCCESS) {
		id_free(bd_clone_ids, id);
		return (ENOMEM);
	}
	c = ddi_get_soft_state(bd_clients, id);
	c->c_minor = CLONE_MINOR(id, m);
	c->c_node = m;
	c->c_next_handle = 1;
	list_create(&c->c_handles, sizeof (handle_t),
	    offsetof(handle_t, h_link));
	cv_init(&c->c_cv, NULL, CV_DRIVER, NULL);
	mutex_enter(&bd_lock);
	if (m == NODE_PRIME) {
		if (bd_export_thread == curthread) {	/* else a user open */
			c->c_prime_bo = bd_export_bo;
			bd_export_bo = NULL;
		}
	}
	c->c_serial = bd_next_serial++;
	if (m == NODE_CARD && bd_master == NULL) {
		bd_master = c;		/* Linux: the first open is master */
	}
	mutex_exit(&bd_lock);
	*devp = makedevice(getmajor(*devp), c->c_minor);
	return (0);
}

static int
bd_close(dev_t dev, int flag, int otyp, cred_t *cr)
{
	id_t id = CLONE_ID(getminor(dev));
	client_t *c = ddi_get_soft_state(bd_clients, id);
	handle_t *h;
	fb_t *fb, *next;

	if (c == NULL)
		return (ENXIO);
	mutex_enter(&bd_lock);
	for (fb = list_head(&bd_fbs); fb != NULL; fb = next) {
		next = list_next(&bd_fbs, fb);
		if (fb->fb_owner == c)
			fb_free(fb);
	}
	if (bd_flip.client == c) {
		bd_flip.client = NULL;
		bd_flip.pending = B_FALSE;
	}
	if (bd_master == c)
		bd_master = NULL;
	while ((h = list_head(&c->c_handles)) != NULL)
		handle_free(c, h);
	if (c->c_prime_bo != NULL)
		bo_rele(c->c_prime_bo);
	mutex_exit(&bd_lock);
	pollhead_clean(&c->c_ph);
	cv_destroy(&c->c_cv);
	list_destroy(&c->c_handles);
	ddi_soft_state_free(bd_clients, id);
	id_free(bd_clone_ids, id);
	return (0);
}

static int
bd_read(dev_t dev, struct uio *uio, cred_t *cr)
{
	client_t *c = ddi_get_soft_state(bd_clients, CLONE_ID(getminor(dev)));
	l_event_vblank_t ev;
	int err = 0, got = 0;

	if (c == NULL)
		return (ENXIO);
	if (c->c_node != NODE_CARD)
		return (ENXIO);
	mutex_enter(&bd_lock);
	while (c->c_nevents == 0) {
		if (uio->uio_fmode & (FNONBLOCK | FNDELAY)) {
			mutex_exit(&bd_lock);
			return (EAGAIN);
		}
		if (cv_wait_sig(&c->c_cv, &bd_lock) == 0) {
			mutex_exit(&bd_lock);
			return (EINTR);
		}
	}
	while (c->c_nevents > 0 && uio->uio_resid >= sizeof (ev)) {
		ev = c->c_events[c->c_ev_head];
		c->c_ev_head = (c->c_ev_head + 1) % NEVENTS;
		c->c_nevents--;
		mutex_exit(&bd_lock);
		err = uiomove(&ev, sizeof (ev), UIO_READ, uio);
		mutex_enter(&bd_lock);
		if (err != 0)
			break;
		got++;
	}
	mutex_exit(&bd_lock);
	if (got == 0 && err == 0)
		err = EINVAL;		/* buffer smaller than one event */
	return (err);
}

static int
bd_chpoll(dev_t dev, short events, int anyyet, short *reventsp,
    struct pollhead **phpp)
{
	client_t *c = ddi_get_soft_state(bd_clients, CLONE_ID(getminor(dev)));
	short rev = 0;

	if (c == NULL)
		return (ENXIO);
	/* No lock: vblank_tick calls pollwakeup with bd_lock held. */
	if (c->c_node == NODE_PRIME)
		rev = events & (POLLIN | POLLRDNORM | POLLOUT);	/* no fences */
	else if (c->c_nevents > 0)
		rev = events & (POLLIN | POLLRDNORM);
	*reventsp = rev;
	if ((rev == 0 && !anyyet) || (events & POLLET))
		*phpp = &c->c_ph;
	return (0);
}

static int
bd_prop_op(dev_t dev, dev_info_t *dip, ddi_prop_op_t op, int flags,
    char *name, caddr_t valuep, int *lengthp)
{
	client_t *c;
	uint64_t size = 0;

	if (dev != DDI_DEV_T_ANY && dev != DDI_DEV_T_NONE &&
	    (getminor(dev) & 0xff) == NODE_PRIME) {
		mutex_enter(&bd_lock);
		c = ddi_get_soft_state(bd_clients, CLONE_ID(getminor(dev)));
		if (c != NULL && c->c_prime_bo != NULL)
			size = c->c_prime_bo->bo_size;
		mutex_exit(&bd_lock);
		/* lseek(SEEK_END) on a dma-buf gives its size (Mesa kms_swrast) */
		return (ddi_prop_op_size(dev, dip, op, flags, name, valuep,
		    lengthp, size));
	}
	return (ddi_prop_op(dev, dip, op, flags, name, valuep, lengthp));
}

/* Find the buffer an mmap of (dev, off) means; takes no reference. */
static bo_t *
map_lookup(dev_t dev, offset_t off, offset_t *rel)
{
	client_t *c = ddi_get_soft_state(bd_clients, CLONE_ID(getminor(dev)));
	handle_t *h;
	bo_t *bo;

	if (c == NULL)
		return (NULL);
	if (c->c_node == NODE_PRIME) {
		*rel = off;
		return (c->c_prime_bo);
	}
	/* MAP_DUMB offsets: name << 32; only buffers this client holds */
	bo = bo_by_name((uint32_t)(off >> 32));
	if (bo == NULL)
		return (NULL);
	for (h = list_head(&c->c_handles); h != NULL;
	    h = list_next(&c->c_handles, h))
		if (h->h_bo == bo)
			break;
	if (h == NULL)
		return (NULL);
	*rel = off & 0xffffffffLL;
	return (bo);
}

static int
bd_devmap(dev_t dev, devmap_cookie_t dhp, offset_t off, size_t len,
    size_t *maplen, uint_t model)
{
	bo_t *bo;
	offset_t rel;
	size_t length = ptob(btopr(len));
	int err;

	mutex_enter(&bd_lock);
	bo = map_lookup(dev, off, &rel);
	if (bo == NULL || rel < 0 || rel + length > bo->bo_size) {
		mutex_exit(&bd_lock);
		return (ENXIO);
	}
	err = devmap_umem_setup(dhp, bd_dip, &bd_devmap_cb, bo->bo_cookie,
	    rel, length, PROT_ALL, DEVMAP_DEFAULTS, NULL);
	mutex_exit(&bd_lock);
	if (err == 0)
		*maplen = length;
	return (err);
}

static int
bd_devmap_map(devmap_cookie_t dhp, dev_t dev, uint_t flags, offset_t off,
    size_t len, void **pvtp)
{
	bo_t *bo;
	offset_t rel;

	mutex_enter(&bd_lock);
	bo = map_lookup(dev, off, &rel);
	if (bo != NULL)
		bo->bo_refs++;
	mutex_exit(&bd_lock);
	*pvtp = bo;
	return (bo != NULL ? 0 : ENXIO);
}

static int
bd_devmap_dup(devmap_cookie_t dhp, void *pvtp, devmap_cookie_t new_dhp,
    void **new_pvtp)
{
	bo_t *bo = pvtp;

	mutex_enter(&bd_lock);
	if (bo != NULL)
		bo->bo_refs++;
	mutex_exit(&bd_lock);
	*new_pvtp = bo;
	return (0);
}

static void
bd_devmap_unmap(devmap_cookie_t dhp, void *pvtp, offset_t off, size_t len,
    devmap_cookie_t new_dhp1, void **new_pvtp1, devmap_cookie_t new_dhp2,
    void **new_pvtp2)
{
	bo_t *bo = pvtp;

	mutex_enter(&bd_lock);
	if (new_dhp1 != NULL) {
		*new_pvtp1 = bo;
		bo->bo_refs++;
	}
	if (new_dhp2 != NULL) {
		*new_pvtp2 = bo;
		bo->bo_refs++;
	}
	if (bo != NULL)
		bo_rele(bo);
	mutex_exit(&bd_lock);
}

static int
mode_index(const l_modeinfo_t *mi)
{
	uint_t i;

	for (i = 0; i < bd_nmodes; i++)
		if (bd_modes[i].w == mi->hdisplay && bd_modes[i].h == mi->vdisplay)
			return (i);
	return (-1);
}

/* Does fb cover mode i? */
static boolean_t
fb_fits(fb_t *fb, uint_t i)
{
	return (fb->fb_width >= bd_modes[i].w && fb->fb_height >= bd_modes[i].h);
}

static int
add_fb(client_t *c, uint32_t handle, uint32_t w, uint32_t h, uint32_t pitch,
    uint32_t offset, uint32_t format, uint32_t *idp)
{
	handle_t *hd = handle_find(c, handle);
	fb_t *fb;

	if (hd == NULL)
		return (ENOENT);
	if (format != DRM_FORMAT_XRGB8888 && format != DRM_FORMAT_ARGB8888)
		return (EINVAL);
	if (w == 0 || h == 0 || w > 8192 || h > 8192 || pitch < w * 4 ||
	    (uint64_t)offset + (uint64_t)pitch * (h - 1) + w * 4 >
	    hd->h_bo->bo_size)
		return (EINVAL);
	fb = kmem_zalloc(sizeof (*fb), KM_SLEEP);
	fb->fb_id = bd_next_fb++;
	fb->fb_owner = c;
	fb->fb_bo = hd->h_bo;
	fb->fb_bo->bo_refs++;
	fb->fb_width = w;
	fb->fb_height = h;
	fb->fb_pitch = pitch;
	fb->fb_offset = offset;
	fb->fb_format = format;
	list_insert_tail(&bd_fbs, fb);
	*idp = fb->fb_id;
	return (0);
}

static boolean_t
is_master(client_t *c)
{
	return (bd_master == c);
}

/*
 * GEM names are global and handed out in order, so GEM_OPEN (and FLINK) are
 * only for the master and for clients it authenticated (drmAuthMagic), as on
 * Linux: otherwise any process with a card fd could open every other
 * session's buffers by counting names. Authentication belongs to the master
 * that granted it, so it lapses while another master holds the card and
 * comes back with it.
 */
static boolean_t
is_authenticated(client_t *c)
{
	return (is_master(c) || (bd_master != NULL &&
	    c->c_auth_master == bd_master->c_serial));
}

/*
 * One ioctl, argument already copied in to arg (size bytes); results are
 * copied back by the caller. bd_lock is held.
 */
static int
drm_ioctl(client_t *c, uint_t nr, void *arg, int mode, cred_t *cr,
    boolean_t *unlocked)
{
	switch (nr) {
	case NR_VERSION: {
		l_drm_version_t *v = arg;
		int e;

		v->version_major = 1;
		v->version_minor = 0;
		v->version_patchlevel = 0;
		if ((e = copyout_str("bochs-drm", &v->name_len, v->name, mode)) ||
		    (e = copyout_str("20260101", &v->date_len, v->date, mode)) ||
		    (e = copyout_str("OpenSun bochs dispi KMS", &v->desc_len,
		    v->desc, mode)))
			return (e);
		return (0);
	}
	case NR_GET_UNIQUE: {
		l_drm_unique_t *u = arg;
		return (copyout_str(bd_unique, &u->unique_len, u->unique, mode));
	}
	case NR_GET_MAGIC:
		/* The clone id is unique among open clients; 0 is no magic. */
		((l_drm_auth_t *)arg)->magic = (uint32_t)CLONE_ID(c->c_minor) + 1;
		return (0);
	case NR_AUTH_MAGIC: {
		uint32_t magic = ((l_drm_auth_t *)arg)->magic;
		client_t *ac;

		if (!is_master(c))
			return (EACCES);
		if (magic == 0 ||
		    (ac = ddi_get_soft_state(bd_clients, magic - 1)) == NULL ||
		    ac->c_node != NODE_CARD)
			return (EINVAL);
		ac->c_auth_master = c->c_serial;
		return (0);
	}
	case NR_SET_VERSION: {
		l_drm_set_version_t *sv = arg;
		sv->di_major = 1;
		sv->di_minor = 4;
		sv->dd_major = 1;
		sv->dd_minor = 0;
		return (0);
	}
	case NR_SET_MASTER:
		if (bd_master != NULL && bd_master != c)
			return (EBUSY);
		bd_master = c;
		return (0);
	case NR_DROP_MASTER:
		if (bd_master != c)
			return (EINVAL);
		bd_master = NULL;
		return (0);
	case NR_GET_CAP: {
		l_get_cap_t *gc = arg;
		switch (gc->capability) {
		case DRM_CAP_DUMB_BUFFER:		gc->value = 1; break;
		case DRM_CAP_VBLANK_HIGH_CRTC:		gc->value = 1; break;
		case DRM_CAP_DUMB_PREFERRED_DEPTH:	gc->value = 24; break;
		case DRM_CAP_DUMB_PREFER_SHADOW:	gc->value = 1; break;
		case DRM_CAP_PRIME:			gc->value = 3; break;
		case DRM_CAP_TIMESTAMP_MONOTONIC:	gc->value = 1; break;
		case DRM_CAP_CRTC_IN_VBLANK_EVENT:	gc->value = 1; break;
		case DRM_CAP_CURSOR_WIDTH:
		case DRM_CAP_CURSOR_HEIGHT:		gc->value = 64; break;
		case DRM_CAP_ASYNC_PAGE_FLIP:
		case DRM_CAP_ADDFB2_MODIFIERS:
		case DRM_CAP_PAGE_FLIP_TARGET:
		case DRM_CAP_SYNCOBJ:
		case DRM_CAP_SYNCOBJ_TIMELINE:
		case DRM_CAP_ATOMIC_ASYNC_PAGE_FLIP:	gc->value = 0; break;
		default:				return (EINVAL);
		}
		return (0);
	}
	case NR_SET_CLIENT_CAP: {
		l_set_client_cap_t *cc = arg;
		if (cc->capability == DRM_CLIENT_CAP_UNIVERSAL_PLANES &&
		    cc->value <= 1) {
			c->c_universal = cc->value;
			return (0);
		}
		return (EINVAL);	/* no atomic: clients use legacy KMS */
	}

	case NR_GEM_CLOSE: {
		handle_t *h = handle_find(c, ((l_gem_close_t *)arg)->handle);
		if (h == NULL)
			return (EINVAL);
		handle_free(c, h);
		return (0);
	}
	case NR_GEM_FLINK: {
		l_gem_flink_t *f = arg;
		handle_t *h = handle_find(c, f->handle);
		if (!is_authenticated(c))
			return (EACCES);
		if (h == NULL)
			return (ENOENT);
		f->name = h->h_bo->bo_name;
		return (0);
	}
	case NR_GEM_OPEN: {
		l_gem_open_t *o = arg;
		bo_t *bo;

		if (!is_authenticated(c))
			return (EACCES);
		bo = bo_by_name(o->name);
		if (bo == NULL)
			return (ENOENT);
		o->handle = handle_get(c, bo);
		o->size = bo->bo_size;
		return (0);
	}
	case NR_PRIME_HANDLE_TO_FD: {
		l_prime_handle_t *p = arg;
		handle_t *h = handle_find(c, p->handle);
		bo_t *bo;
		int e;

		if (h == NULL)
			return (ENOENT);
		bo = h->h_bo;
		bo->bo_refs++;		/* keep it while unlocked */
		mutex_exit(&bd_lock);
		*unlocked = B_TRUE;
		e = prime_export(c, bo, p->flags, &p->fd, cr);
		mutex_enter(&bd_lock);
		*unlocked = B_FALSE;
		bo_rele(bo);
		return (e);
	}
	case NR_PRIME_FD_TO_HANDLE: {
		l_prime_handle_t *p = arg;
		int e;

		mutex_exit(&bd_lock);
		e = prime_import(c, p->fd, &p->handle);
		mutex_enter(&bd_lock);
		return (e);
	}

	case NR_MODE_CREATE_DUMB: {
		l_create_dumb_t *d = arg;
		uint64_t pitch, size;
		bo_t *bo;

		if (d->width == 0 || d->height == 0 || d->width > 8192 ||
		    d->height > 8192 || (d->bpp != 32 && d->bpp != 24 &&
		    d->bpp != 16 && d->bpp != 8))
			return (EINVAL);
		pitch = P2ROUNDUP((uint64_t)d->width * ((d->bpp + 7) / 8), 64);
		size = ptob(btopr(pitch * d->height));
		if (bd_bo_bytes + size > MAX_BO_BYTES)
			return (ENOMEM);
		bo = kmem_zalloc(sizeof (*bo), KM_SLEEP);
		bo->bo_kva = ddi_umem_alloc(size, DDI_UMEM_SLEEP, &bo->bo_cookie);
		bo->bo_size = size;
		do {
			bo->bo_name = bd_next_bo++;
		} while (bo->bo_name == 0 || bo_by_name(bo->bo_name) != NULL);
		bo->bo_refs = 0;
		list_insert_tail(&bd_bos, bo);
		bd_bo_bytes += size;
		d->handle = handle_get(c, bo);
		d->pitch = (uint32_t)pitch;
		d->size = size;
		return (0);
	}
	case NR_MODE_MAP_DUMB: {
		l_map_dumb_t *m = arg;
		handle_t *h = handle_find(c, m->handle);
		if (h == NULL)
			return (ENOENT);
		m->offset = (uint64_t)h->h_bo->bo_name << 32;
		return (0);
	}
	case NR_MODE_DESTROY_DUMB: {
		handle_t *h = handle_find(c, ((l_destroy_dumb_t *)arg)->handle);
		if (h == NULL)
			return (EINVAL);
		handle_free(c, h);
		return (0);
	}

	case NR_MODE_GETRESOURCES: {
		l_card_res_t *r = arg;
		uint32_t ids[64], n = 0, crtc = ID_CRTC, con = ID_CONNECTOR;
		uint32_t enc = ID_ENCODER;
		fb_t *fb;
		int e;

		for (fb = list_head(&bd_fbs); fb != NULL && n < 64;
		    fb = list_next(&bd_fbs, fb))
			if (fb->fb_owner == c)
				ids[n++] = fb->fb_id;
		if (r->count_fbs >= n && (e = copyout_u32s(ids, n, r->fb_id_ptr, mode)))
			return (e);
		if (r->count_crtcs >= 1 && (e = copyout_u32s(&crtc, 1, r->crtc_id_ptr, mode)))
			return (e);
		if (r->count_connectors >= 1 &&
		    (e = copyout_u32s(&con, 1, r->connector_id_ptr, mode)))
			return (e);
		if (r->count_encoders >= 1 &&
		    (e = copyout_u32s(&enc, 1, r->encoder_id_ptr, mode)))
			return (e);
		r->count_fbs = n;
		r->count_crtcs = r->count_connectors = r->count_encoders = 1;
		r->min_width = 320;
		r->min_height = 200;
		r->max_width = 8192;
		r->max_height = 8192;
		return (0);
	}
	case NR_MODE_GETCRTC: {
		l_crtc_t *cr2 = arg;
		if (cr2->crtc_id != ID_CRTC)
			return (ENOENT);
		cr2->fb_id = bd_scanout != NULL ? bd_scanout->fb_id : 0;
		cr2->x = cr2->y = 0;
		cr2->gamma_size = 0;
		cr2->count_connectors = 0;
		cr2->mode_valid = bd_active;
		if (bd_active)
			fill_mode(&cr2->mode, bd_mode);
		else
			bzero(&cr2->mode, sizeof (cr2->mode));
		return (0);
	}
	case NR_MODE_SETCRTC: {
		l_crtc_t *s = arg;
		uint32_t con;
		fb_t *fb;
		int mi;

		if (!is_master(c))
			return (EACCES);
		if (s->crtc_id != ID_CRTC)
			return (ENOENT);
		if (!s->mode_valid) {
			crtc_off();
			return (0);
		}
		if (s->count_connectors != 1)
			return (EINVAL);
		if (ddi_copyin((void *)(uintptr_t)s->set_connectors_ptr, &con,
		    sizeof (con), mode) != 0)
			return (EFAULT);
		if (con != ID_CONNECTOR)
			return (ENOENT);
		if ((mi = mode_index(&s->mode)) < 0)
			return (EINVAL);
		if (s->fb_id == (uint32_t)-1)
			fb = bd_scanout;
		else
			fb = fb_find(s->fb_id);
		if (fb == NULL || s->x != 0 || s->y != 0 || !fb_fits(fb, mi))
			return (fb == NULL ? ENOENT : EINVAL);
		(void) crtc_on(mi);
		bd_scanout = fb;
		scanout_copy(fb);
		return (0);
	}
	case NR_MODE_PAGE_FLIP: {
		l_page_flip_t *pf = arg;
		fb_t *fb;

		if (!is_master(c))
			return (EACCES);
		if (pf->crtc_id != ID_CRTC)
			return (ENOENT);
		if (!bd_active)
			return (EINVAL);
		if (bd_flip.pending)
			return (EBUSY);
		if ((fb = fb_find(pf->fb_id)) == NULL)
			return (ENOENT);
		if (!fb_fits(fb, bd_mode))
			return (EINVAL);
		bd_scanout = fb;
		scanout_copy(fb);
		if (pf->flags & DRM_MODE_PAGE_FLIP_EVENT) {
			bd_flip.client = c;
			bd_flip.user_data = pf->user_data;
			bd_flip.pending = B_TRUE;
		}
		return (0);
	}
	case NR_MODE_DIRTYFB: {
		fb_t *fb = fb_find(((l_fb_dirty_t *)arg)->fb_id);
		if (fb == NULL)
			return (ENOENT);
		if (fb == bd_scanout && bd_active)
			scanout_copy(fb);
		return (0);
	}
	case NR_MODE_CURSOR:
	case NR_MODE_CURSOR2:
		return (ENXIO);
	case NR_MODE_GETGAMMA:
	case NR_MODE_SETGAMMA:
		return (EINVAL);
	case NR_MODE_GETENCODER: {
		l_get_encoder_t *e = arg;
		if (e->encoder_id != ID_ENCODER)
			return (ENOENT);
		e->encoder_type = 5;		/* DRM_MODE_ENCODER_VIRTUAL */
		e->crtc_id = bd_active ? ID_CRTC : 0;
		e->possible_crtcs = 1;
		e->possible_clones = 0;
		return (0);
	}
	case NR_MODE_GETCONNECTOR: {
		l_get_connector_t *gc = arg;
		l_modeinfo_t mi;
		uint32_t enc = ID_ENCODER, prop = PROP_DPMS;
		uint64_t val = bd_dpms;
		uint_t i;
		int e;

		if (gc->connector_id != ID_CONNECTOR)
			return (ENOENT);
		if (gc->count_modes >= bd_nmodes) {
			for (i = 0; i < bd_nmodes; i++) {
				fill_mode(&mi, i);
				if (ddi_copyout(&mi, (void *)(uintptr_t)(gc->modes_ptr +
				    i * sizeof (mi)), sizeof (mi), mode) != 0)
					return (EFAULT);
			}
		}
		if (gc->count_encoders >= 1 &&
		    (e = copyout_u32s(&enc, 1, gc->encoders_ptr, mode)))
			return (e);
		if (gc->count_props >= 1) {
			if ((e = copyout_u32s(&prop, 1, gc->props_ptr, mode)))
				return (e);
			if (ddi_copyout(&val, (void *)(uintptr_t)gc->prop_values_ptr,
			    sizeof (val), mode) != 0)
				return (EFAULT);
		}
		gc->count_modes = bd_nmodes;
		gc->count_encoders = 1;
		gc->count_props = 1;
		gc->encoder_id = bd_active ? ID_ENCODER : 0;
		gc->connector_type = 15;	/* DRM_MODE_CONNECTOR_VIRTUAL */
		gc->connector_type_id = 1;
		gc->connection = 1;		/* connected */
		gc->mm_width = bd_modes[0].w * 254 / 960;	/* 96 dpi */
		gc->mm_height = bd_modes[0].h * 254 / 960;
		gc->subpixel = 1;		/* unknown */
		return (0);
	}
	case NR_MODE_GETPROPERTY: {
		l_get_property_t *gp = arg;
		static const char *dpms[] = { "On", "Standby", "Suspend", "Off" };
		static const char *ptype[] = { "Overlay", "Primary", "Cursor" };
		const char **names;
		l_prop_enum_t en;
		uint64_t v;
		uint_t i, n;

		if (gp->prop_id == PROP_DPMS) {
			(void) strlcpy(gp->name, "DPMS", sizeof (gp->name));
			gp->flags = DRM_MODE_PROP_ENUM;
			names = dpms;
			n = 4;
		} else if (gp->prop_id == PROP_TYPE) {
			(void) strlcpy(gp->name, "type", sizeof (gp->name));
			gp->flags = DRM_MODE_PROP_ENUM | DRM_MODE_PROP_IMMUTABLE;
			names = ptype;
			n = 3;
		} else {
			return (ENOENT);
		}
		if (gp->count_values >= n && gp->count_enum_blobs >= n) {
			for (i = 0; i < n; i++) {
				v = i;
				bzero(&en, sizeof (en));
				en.value = i;
				(void) strlcpy(en.name, names[i], sizeof (en.name));
				if (ddi_copyout(&v, (void *)(uintptr_t)(gp->values_ptr +
				    i * sizeof (v)), sizeof (v), mode) != 0 ||
				    ddi_copyout(&en, (void *)(uintptr_t)
				    (gp->enum_blob_ptr + i * sizeof (en)), sizeof (en),
				    mode) != 0)
					return (EFAULT);
			}
		}
		gp->count_values = gp->count_enum_blobs = n;
		return (0);
	}
	case NR_MODE_SETPROPERTY: {
		l_connector_set_property_t *sp = arg;
		if (sp->connector_id != ID_CONNECTOR || sp->prop_id != PROP_DPMS)
			return (EINVAL);
		if (sp->value > 3)
			return (EINVAL);
		bd_dpms = (uint32_t)sp->value;
		return (0);
	}
	case NR_MODE_OBJ_GETPROPS: {
		l_obj_get_properties_t *op = arg;
		uint32_t prop;
		uint64_t val;
		int e;

		if (op->obj_id == ID_CONNECTOR && (op->obj_type ==
		    DRM_MODE_OBJECT_CONNECTOR || op->obj_type == DRM_MODE_OBJECT_ANY)) {
			prop = PROP_DPMS;
			val = bd_dpms;
		} else if (op->obj_id == ID_PLANE && (op->obj_type ==
		    DRM_MODE_OBJECT_PLANE || op->obj_type == DRM_MODE_OBJECT_ANY)) {
			prop = PROP_TYPE;
			val = 1;		/* primary */
		} else if ((op->obj_id == ID_CRTC && (op->obj_type ==
		    DRM_MODE_OBJECT_CRTC || op->obj_type == DRM_MODE_OBJECT_ANY)) ||
		    (op->obj_id == ID_ENCODER && (op->obj_type ==
		    DRM_MODE_OBJECT_ENCODER || op->obj_type == DRM_MODE_OBJECT_ANY))) {
			op->count_props = 0;
			return (0);
		} else {
			return (ENOENT);
		}
		if (op->count_props >= 1) {
			if ((e = copyout_u32s(&prop, 1, op->props_ptr, mode)))
				return (e);
			if (ddi_copyout(&val, (void *)(uintptr_t)op->prop_values_ptr,
			    sizeof (val), mode) != 0)
				return (EFAULT);
		}
		op->count_props = 1;
		return (0);
	}
	case NR_MODE_OBJ_SETPROP: {
		l_obj_set_property_t *sp = arg;
		if (sp->obj_id != ID_CONNECTOR || sp->prop_id != PROP_DPMS ||
		    sp->value > 3)
			return (EINVAL);
		bd_dpms = (uint32_t)sp->value;
		return (0);
	}
	case NR_MODE_GETPROPBLOB:
		return (ENOENT);
	case NR_MODE_GETFB: {
		l_fb_cmd_t *f = arg;
		fb_t *fb = fb_find(f->fb_id);
		if (fb == NULL)
			return (ENOENT);
		f->width = fb->fb_width;
		f->height = fb->fb_height;
		f->pitch = fb->fb_pitch;
		f->bpp = 32;
		f->depth = fb->fb_format == DRM_FORMAT_ARGB8888 ? 32 : 24;
		f->handle = fb->fb_owner == c ? handle_get(c, fb->fb_bo) : 0;
		return (0);
	}
	case NR_MODE_GETFB2: {
		l_fb_cmd2_t *f = arg;
		fb_t *fb = fb_find(f->fb_id);
		if (fb == NULL)
			return (ENOENT);
		bzero(&f->handles, sizeof (f->handles) + sizeof (f->pitches) +
		    sizeof (f->offsets));
		bzero(f->modifier, sizeof (f->modifier));
		f->width = fb->fb_width;
		f->height = fb->fb_height;
		f->pixel_format = fb->fb_format;
		f->flags = 0;
		f->pitches[0] = fb->fb_pitch;
		f->offsets[0] = fb->fb_offset;
		f->handles[0] = fb->fb_owner == c ? handle_get(c, fb->fb_bo) : 0;
		return (0);
	}
	case NR_MODE_ADDFB: {
		l_fb_cmd_t *f = arg;
		uint32_t fmt;
		if (f->bpp != 32 || (f->depth != 24 && f->depth != 32))
			return (EINVAL);
		fmt = f->depth == 32 ? DRM_FORMAT_ARGB8888 : DRM_FORMAT_XRGB8888;
		return (add_fb(c, f->handle, f->width, f->height, f->pitch, 0,
		    fmt, &f->fb_id));
	}
	case NR_MODE_ADDFB2: {
		l_fb_cmd2_t *f = arg;
		if ((f->flags & DRM_MODE_FB_MODIFIERS) && f->modifier[0] != 0)
			return (EINVAL);	/* linear only */
		if (f->handles[1] != 0)
			return (EINVAL);
		return (add_fb(c, f->handles[0], f->width, f->height,
		    f->pitches[0], f->offsets[0], f->pixel_format, &f->fb_id));
	}
	case NR_MODE_RMFB: {
		fb_t *fb = fb_find(*(uint32_t *)arg);
		if (fb == NULL || fb->fb_owner != c)
			return (ENOENT);
		fb_free(fb);
		return (0);
	}
	case NR_MODE_GETPLANERES: {
		l_get_plane_res_t *pr = arg;
		uint32_t id = ID_PLANE;
		uint_t n = c->c_universal ? 1 : 0;	/* primary only */
		int e;

		if (n > 0 && pr->count_planes >= n &&
		    (e = copyout_u32s(&id, n, pr->plane_id_ptr, mode)))
			return (e);
		pr->count_planes = n;
		return (0);
	}
	case NR_MODE_GETPLANE: {
		l_get_plane_t *gp = arg;
		uint32_t fmts[2] = { DRM_FORMAT_XRGB8888, DRM_FORMAT_ARGB8888 };
		int e;

		if (gp->plane_id != ID_PLANE)
			return (ENOENT);
		if (gp->count_format_types >= 2 &&
		    (e = copyout_u32s(fmts, 2, gp->format_type_ptr, mode)))
			return (e);
		gp->crtc_id = bd_active ? ID_CRTC : 0;
		gp->fb_id = bd_scanout != NULL ? bd_scanout->fb_id : 0;
		gp->possible_crtcs = 1;
		gp->gamma_size = 0;
		gp->count_format_types = 2;
		return (0);
	}
	case NR_MODE_SETPLANE:
	case NR_MODE_ATOMIC:
		return (EINVAL);
	case NR_WAIT_VBLANK: {
		l_wait_vblank_t *wv = arg;
		hrtime_t now = gethrtime();
		if (wv->type & DRM_VBLANK_EVENT)
			return (EINVAL);
		wv->sequence = bd_seq;
		wv->tval_sec = now / NANOSEC;
		wv->tval_usec = (now % NANOSEC) / 1000;
		return (0);
	}
	default:
		return (EINVAL);
	}
}

typedef struct { uint8_t nr; uint16_t size; } ioc_size_t;
static const ioc_size_t ioc_sizes[] = {
	{ NR_VERSION, sizeof (l_drm_version_t) },
	{ NR_GET_UNIQUE, sizeof (l_drm_unique_t) },
	{ NR_GET_MAGIC, sizeof (l_drm_auth_t) },
	{ NR_AUTH_MAGIC, sizeof (l_drm_auth_t) },
	{ NR_SET_VERSION, sizeof (l_drm_set_version_t) },
	{ NR_SET_MASTER, 0 },
	{ NR_DROP_MASTER, 0 },
	{ NR_GET_CAP, sizeof (l_get_cap_t) },
	{ NR_SET_CLIENT_CAP, sizeof (l_set_client_cap_t) },
	{ NR_GEM_CLOSE, sizeof (l_gem_close_t) },
	{ NR_GEM_FLINK, sizeof (l_gem_flink_t) },
	{ NR_GEM_OPEN, sizeof (l_gem_open_t) },
	{ NR_PRIME_HANDLE_TO_FD, sizeof (l_prime_handle_t) },
	{ NR_PRIME_FD_TO_HANDLE, sizeof (l_prime_handle_t) },
	{ NR_WAIT_VBLANK, sizeof (l_wait_vblank_t) },
	{ NR_MODE_GETRESOURCES, sizeof (l_card_res_t) },
	{ NR_MODE_GETCRTC, sizeof (l_crtc_t) },
	{ NR_MODE_SETCRTC, sizeof (l_crtc_t) },
	{ NR_MODE_CURSOR, 28 },
	{ NR_MODE_CURSOR2, 36 },
	{ NR_MODE_GETGAMMA, sizeof (l_crtc_lut_t) },
	{ NR_MODE_SETGAMMA, sizeof (l_crtc_lut_t) },
	{ NR_MODE_GETENCODER, sizeof (l_get_encoder_t) },
	{ NR_MODE_GETCONNECTOR, sizeof (l_get_connector_t) },
	{ NR_MODE_GETPROPERTY, sizeof (l_get_property_t) },
	{ NR_MODE_SETPROPERTY, sizeof (l_connector_set_property_t) },
	{ NR_MODE_GETPROPBLOB, 16 },
	{ NR_MODE_GETFB, sizeof (l_fb_cmd_t) },
	{ NR_MODE_GETFB2, sizeof (l_fb_cmd2_t) },
	{ NR_MODE_ADDFB, sizeof (l_fb_cmd_t) },
	{ NR_MODE_ADDFB2, sizeof (l_fb_cmd2_t) },
	{ NR_MODE_RMFB, sizeof (uint32_t) },
	{ NR_MODE_PAGE_FLIP, sizeof (l_page_flip_t) },
	{ NR_MODE_DIRTYFB, sizeof (l_fb_dirty_t) },
	{ NR_MODE_CREATE_DUMB, sizeof (l_create_dumb_t) },
	{ NR_MODE_MAP_DUMB, sizeof (l_map_dumb_t) },
	{ NR_MODE_DESTROY_DUMB, sizeof (l_destroy_dumb_t) },
	{ NR_MODE_GETPLANERES, sizeof (l_get_plane_res_t) },
	{ NR_MODE_GETPLANE, sizeof (l_get_plane_t) },
	{ NR_MODE_SETPLANE, 48 },
	{ NR_MODE_OBJ_GETPROPS, sizeof (l_obj_get_properties_t) },
	{ NR_MODE_OBJ_SETPROP, sizeof (l_obj_set_property_t) },
	{ NR_MODE_ATOMIC, 56 },
};

static int
bd_ioctl(dev_t dev, int cmd, intptr_t data, int mode, cred_t *cr, int *rval)
{
	client_t *c = ddi_get_soft_state(bd_clients, CLONE_ID(getminor(dev)));
	uint_t ucmd = (uint_t)cmd, nr = L_IOC_NR(ucmd), sz = L_IOC_SIZE(ucmd);
	uint64_t buf[16];		/* largest argument: 104 bytes */
	boolean_t unlocked = B_FALSE;
	uint_t i;
	int err;

	if (c == NULL)
		return (ENXIO);
	*rval = 0;
	if (c->c_node == NODE_PRIME) {
		if (ucmd == L_DMA_BUF_IOCTL_SYNC)
			return (0);	/* CPU-coherent kernel memory */
		if (L_IOC_TYPE(ucmd) == 'b')
			return (0);	/* DMA_BUF_SET_NAME */
		return (ENOTTY);
	}
	if (L_IOC_TYPE(ucmd) != 'd')
		return (ENOTTY);
	for (i = 0; i < sizeof (ioc_sizes) / sizeof (ioc_sizes[0]); i++)
		if (ioc_sizes[i].nr == nr)
			break;
	if (i == sizeof (ioc_sizes) / sizeof (ioc_sizes[0]))
		return (EINVAL);
	if (sz != ioc_sizes[i].size || sz > sizeof (buf))
		return (EINVAL);
	if ((mode & FMODELS) != FNATIVE &&
	    (nr == NR_VERSION || nr == NR_GET_UNIQUE || nr == NR_WAIT_VBLANK))
		return (ENOTSUP);	/* pointer-sized fields: LP64 only */
	bzero(buf, sizeof (buf));
	if (sz > 0 && ddi_copyin((void *)data, buf, sz, mode) != 0)
		return (EFAULT);
	mutex_enter(&bd_lock);
	err = drm_ioctl(c, nr, buf, mode, cr, &unlocked);
	mutex_exit(&bd_lock);
	if (err == 0 && sz > 0 && ddi_copyout(buf, (void *)data, sz, mode) != 0)
		err = EFAULT;
	return (err);
}

/* ---- attach ---- */

typedef struct { dev_info_t *dip; } find_arg_t;

static int
find_bochs(dev_info_t *dip, void *arg)
{
	find_arg_t *fa = arg;
	int ven, dev;

	ven = ddi_prop_get_int(DDI_DEV_T_ANY, dip, DDI_PROP_DONTPASS,
	    "vendor-id", -1);
	dev = ddi_prop_get_int(DDI_DEV_T_ANY, dip, DDI_PROP_DONTPASS,
	    "device-id", -1);
	if (ven == 0x1234 && dev == 0x1111) {
		fa->dip = dip;
		return (DDI_WALK_TERMINATE);
	}
	return (DDI_WALK_CONTINUE);
}

/* PCI BARs from assigned-addresses: BAR0 VRAM (0x10), BAR2 MMIO (0x18). */
static int
read_bars(dev_info_t *pdip)
{
	int *aa, *reg;
	uint_t n, nreg, i;

	if (ddi_prop_lookup_int_array(DDI_DEV_T_ANY, pdip, DDI_PROP_DONTPASS,
	    "assigned-addresses", &aa, &n) != DDI_PROP_SUCCESS)
		return (ENXIO);
	for (i = 0; i + 5 <= n; i += 5) {
		uint_t barreg = aa[i] & 0xff;
		paddr_t pa = ((paddr_t)(uint32_t)aa[i + 1] << 32) | (uint32_t)aa[i + 2];
		size_t len = ((size_t)(uint32_t)aa[i + 3] << 32) | (uint32_t)aa[i + 4];
		if (barreg == 0x10) {
			bd_vram_pa = pa;
			bd_vram_len = len;
		} else if (barreg == 0x18) {
			bd_mmio_pa = pa;
			bd_mmio_len = len;
		}
	}
	ddi_prop_free(aa);
	if (ddi_prop_lookup_int_array(DDI_DEV_T_ANY, pdip, DDI_PROP_DONTPASS,
	    "reg", &reg, &nreg) == DDI_PROP_SUCCESS) {
		if (nreg >= 1)
			(void) snprintf(bd_unique, sizeof (bd_unique),
			    "pci:0000:%02x:%02x.%d", (reg[0] >> 16) & 0xff,
			    (reg[0] >> 11) & 0x1f, (reg[0] >> 8) & 7);
		ddi_prop_free(reg);
	}
	return (bd_vram_pa != 0 && bd_mmio_pa != 0 && bd_mmio_len >= 0x600 ?
	    0 : ENXIO);
}

static int
bd_attach(dev_info_t *dip, ddi_attach_cmd_t cmd)
{
	find_arg_t fa = { NULL };
	dev_info_t *root = ddi_root_node();
	size_t vram;
	uint_t i;

	if (cmd != DDI_ATTACH)
		return (DDI_FAILURE);
	if (bd_dip != NULL)
		return (DDI_FAILURE);

	ndi_devi_enter(root);
	ddi_walk_devs(ddi_get_child(root), find_bochs, &fa);
	ndi_devi_exit(root);
	if (fa.dip == NULL) {
		cmn_err(CE_NOTE, "bochsdrm: no QEMU std VGA (1234:1111)");
		return (DDI_FAILURE);
	}
	if (read_bars(fa.dip) != 0) {
		cmn_err(CE_WARN, "bochsdrm: VGA BARs not found");
		return (DDI_FAILURE);
	}
	bd_mmio = psm_map_phys_new(bd_mmio_pa, bd_mmio_len, PROT_READ | PROT_WRITE);
	if (bd_mmio == NULL)
		return (DDI_FAILURE);
	i = dispi_read(DISPI_ID);
	if (i < 0xb0c0 || i > 0xb0cf) {
		cmn_err(CE_WARN, "bochsdrm: no dispi (id %x)", i);
		psm_unmap_phys(bd_mmio, bd_mmio_len);
		return (DDI_FAILURE);
	}
	vram = (size_t)dispi_read(DISPI_VIDEO_MEMORY_64K) * 65536;
	if (vram == 0 || vram > bd_vram_len)
		vram = bd_vram_len;
	bd_vram_len = vram;
	bd_vram = psm_map_phys_new(bd_vram_pa, bd_vram_len, PROT_READ | PROT_WRITE);
	if (bd_vram == NULL) {
		psm_unmap_phys(bd_mmio, bd_mmio_len);
		return (DDI_FAILURE);
	}
	bd_nmodes = 0;
	for (i = 0; i < NMODES_ALL; i++)
		if ((size_t)modes_all[i].w * modes_all[i].h * 4 <= bd_vram_len)
			bd_modes[bd_nmodes++] = modes_all[i];

	mutex_init(&bd_lock, NULL, MUTEX_DRIVER, NULL);
	mutex_init(&bd_export_lock, NULL, MUTEX_DRIVER, NULL);
	list_create(&bd_bos, sizeof (bo_t), offsetof(bo_t, bo_link));
	list_create(&bd_fbs, sizeof (fb_t), offsetof(fb_t, fb_link));
	bd_clone_ids = id_space_create("bochsdrm_clones", 1, MAXCLONES);
	(void) ddi_soft_state_init(&bd_clients, sizeof (client_t), 4);
	if (ddi_create_minor_node(dip, "card0", S_IFCHR, NODE_CARD,
	    DDI_PSEUDO, 0) != DDI_SUCCESS ||
	    ddi_create_minor_node(dip, "prime", S_IFCHR, NODE_PRIME,
	    DDI_PSEUDO, 0) != DDI_SUCCESS) {
		ddi_remove_minor_node(dip, NULL);
		return (DDI_FAILURE);
	}
	(void) ldi_ident_from_dip(dip, &bd_li);
	bd_dip = dip;
	/* vblank clock for page-flip events */
	bd_periodic = ddi_periodic_add(vblank_tick, NULL, VBLANK_NS, DDI_IPL_0);
	ddi_report_dev(dip);
	cmn_err(CE_CONT, "?bochsdrm: %s, %lu KiB VRAM, %u modes\n", bd_unique,
	    (ulong_t)(bd_vram_len >> 10), bd_nmodes);
	return (DDI_SUCCESS);
}

static int
bd_detach(dev_info_t *dip, ddi_detach_cmd_t cmd)
{
	if (cmd != DDI_DETACH)
		return (DDI_FAILURE);
	mutex_enter(&bd_lock);
	if (!list_is_empty(&bd_bos) || !list_is_empty(&bd_fbs) || bd_active) {
		mutex_exit(&bd_lock);
		return (DDI_FAILURE);
	}
	mutex_exit(&bd_lock);
	ddi_periodic_delete(bd_periodic);
	ddi_remove_minor_node(dip, NULL);
	ldi_ident_release(bd_li);
	ddi_soft_state_fini(&bd_clients);
	id_space_destroy(bd_clone_ids);
	list_destroy(&bd_bos);
	list_destroy(&bd_fbs);
	mutex_destroy(&bd_export_lock);
	mutex_destroy(&bd_lock);
	psm_unmap_phys(bd_vram, bd_vram_len);
	psm_unmap_phys(bd_mmio, bd_mmio_len);
	bd_dip = NULL;
	return (DDI_SUCCESS);
}

static int
bd_getinfo(dev_info_t *dip, ddi_info_cmd_t cmd, void *arg, void **result)
{
	switch (cmd) {
	case DDI_INFO_DEVT2DEVINFO:
		*result = bd_dip;
		return (bd_dip != NULL ? DDI_SUCCESS : DDI_FAILURE);
	case DDI_INFO_DEVT2INSTANCE:
		*result = (void *)0;
		return (DDI_SUCCESS);
	default:
		return (DDI_FAILURE);
	}
}

static struct cb_ops bd_cb_ops = {
	bd_open, bd_close, nodev, nodev, nodev, bd_read, nodev, bd_ioctl,
	bd_devmap, nodev, ddi_devmap_segmap, bd_chpoll, bd_prop_op, NULL,
	D_NEW | D_MP | D_DEVMAP | D_64BIT, CB_REV, nodev, nodev
};

static struct dev_ops bd_dev_ops = {
	DEVO_REV, 0, bd_getinfo, nulldev, nulldev, bd_attach, bd_detach,
	nodev, &bd_cb_ops, NULL, NULL, ddi_quiesce_not_needed
};

static struct modldrv bd_modldrv = {
	&mod_driverops, "bochs dispi KMS (Linux DRM ABI)", &bd_dev_ops
};

static struct modlinkage bd_modlinkage = {
	MODREV_1, { &bd_modldrv, NULL }
};

int
_init(void)
{
	return (mod_install(&bd_modlinkage));
}

int
_fini(void)
{
	return (mod_remove(&bd_modlinkage));
}

int
_info(struct modinfo *mi)
{
	return (mod_info(&bd_modlinkage, mi));
}
