/*
 * NextBSD video console, private interface between iokit_platform.c (the
 * platform expert's console role) and video_console.c (initialize_screen
 * and the boot spinner). Public entry points are in <sys/pexpert.h>.
 */

#ifndef _DEV_IOKIT_VIDEO_CONSOLE_H_
#define	_DEV_IOKIT_VIDEO_CONSOLE_H_

#include <sys/sysctl.h>
#include <sys/terminal.h>

struct fb_info;

/*
 * The framebuffer an op is about. Called by PE_initialize_console_fb()
 * before initialize_screen(): kPEBaseAddressChange and kPEEnableScreen
 * with a non-NULL fb make it the console's mapping (under the spinner's
 * lock); kPERefreshBootGraphics paints into it (NULL: the console's own).
 */
void	vc_console_fb(struct fb_info *fb, int op);

/* PE_panic_console(): no locks, no sleeping. */
void	vc_panic(void);

/* hw.iokit.console.state */
int	vc_sysctl_state(SYSCTL_HANDLER_ARGS);

/*
 * gc_ops: the console's text operations (E93, nextbsd/nextbsd#1076).
 *
 * xnu's video console changes the text on the screen only through gc_ops
 * (osfmk/console/video_console.c: paint_char, clear_screen, scroll_up/down,
 * show/hide_cursor, update_color), and keeps the text itself in gc_buffer
 * so it can redraw the screen whenever it gets it back. NextBSD has the same
 * seam: the console terminal (teken, through the terminal class) changes
 * text only through the gc_*() calls below, and the registered renderer
 * keeps the text (vt(4)'s vtbuf, NextBSD's gc_buffer) and draws it.
 * The console terminal takes the renderer's gc_ops (vt(4)'s vt_gc_ops) when
 * it is probed, before it prints anything; until then the calls do nothing.
 *
 * There is one console and one text screen, so the calls take no screen
 * argument. The text-changing ops are called between gc_lock() and
 * gc_unlock(), which take the renderer's text lock; gc_update() draws what
 * changed, at once when asked (early boot, kdb and panic) or soon from the
 * renderer's own thread otherwise. No op sleeps, and none may be called
 * with vc_progress_lock held.
 */
struct gc_ops {
	void	(*gc_paint_char)(void *, const term_pos_t *, term_char_t);
	void	(*gc_clear_rect)(void *, const term_rect_t *, term_char_t);
	void	(*gc_copy_rect)(void *, const term_rect_t *, const term_pos_t *);
	void	(*gc_update_cursor)(void *, const term_pos_t *);
	void	(*gc_show_cursor)(void *, bool);
	void	(*gc_lock)(void *);
	void	(*gc_unlock)(void *);
	void	(*gc_update)(void *, bool now);
};

/*
 * The console terminal (E93, nextbsd/nextbsd#1076). The video console owns
 * the console's terminal: the struct terminal behind /dev/console, its
 * teken emulator and its console device (video_console.c, vc_consterm).
 * Text changes go to the renderer's gc_ops. Everything that is not drawing
 * (the keyboard, kdb grab, the tty's ioctls and mmap, the bell, terminal
 * parameters and the console probe) goes to the renderer's terminal class
 * callbacks, with the terminal's softc set to the renderer's softc. A
 * renderer declares itself with VC_RENDERER() so the console finds it at
 * cninit, before any SYSINIT has run, as vt(4) finds its backends.
 */
struct vc_renderer {
	const struct gc_ops		*vr_gc;
	const struct terminal_class	*vr_term;
	void				*vr_softc;
};
#define	VC_RENDERER(name)	DATA_SET(vc_renderer_set, name)
SET_DECLARE(vc_renderer_set, const struct vc_renderer);

void	gc_set_ops(const struct gc_ops *ops, void *softc);
void	gc_paint_char(const term_pos_t *p, term_char_t c);
void	gc_clear_rect(const term_rect_t *r, term_char_t c);
void	gc_copy_rect(const term_rect_t *r, const term_pos_t *p);
void	gc_update_cursor(const term_pos_t *p);
void	gc_show_cursor(bool show);
void	gc_lock(void);
void	gc_unlock(void);
void	gc_update(bool now);

#endif /* !_DEV_IOKIT_VIDEO_CONSOLE_H_ */
