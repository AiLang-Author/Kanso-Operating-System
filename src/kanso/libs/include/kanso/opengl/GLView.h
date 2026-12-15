/*
 * Copyright 2008-2013, Haiku, Inc. All Rights Reserved.
 * Distributed under the terms of the MIT License.
 *
 * Public BGLView API from Mesa 22.0 include/KansoGL/GLView.h
 * (cgit.freedesktop.org/mesa/mesa, tag 22.0). Option values match that
 * header and Mesa 24.0.0 src/gallium/frontends/hgl/hgl_context.h.
 *
 * BGLScreen is not declared. Kanso has no BWindowScreen, and neither
 * GLTeapot nor Kanso3D constructs one.
 *
 * No GLRenderer add-on. The context is Mesa EGL on the surfaceless
 * platform, drawn into an FBO. SwapBuffers reads the pixels into a
 * BBitmap and app_server scans that bitmap out through KMS.
 * llvmpipe, softpipe, and swrast are used when Mesa binds them.
 */
#ifndef BGLVIEW_H
#define BGLVIEW_H

#include <GL/gl.h>

#define BGL_RGB				0
#define BGL_INDEX			1
#define BGL_SINGLE			0
#define BGL_DOUBLE			2
#define BGL_DIRECT			0
#define BGL_INDIRECT		4
#define BGL_ACCUM			8
#define BGL_ALPHA			16
#define BGL_DEPTH			32
#define BGL_OVERLAY			64
#define BGL_UNDERLAY		128
#define BGL_STENCIL			512
#define BGL_SHARE_CONTEXT	1024

#ifdef __cplusplus

#include <Bitmap.h>
#include <DirectWindow.h>
#include <View.h>

class _EXPORT BGLView : public BView {
public:
							BGLView(BRect rect, const char* name,
								ulong resizingMode, ulong mode,
								ulong options);
	virtual					~BGLView();

			void			LockGL();
			void			UnlockGL();
			void			SwapBuffers();
			void			SwapBuffers(bool vSync);

			BView*			EmbeddedView();
			void*			GetGLProcAddress(const char* procName);

			status_t		CopyPixelsOut(BPoint source, BBitmap* dest);
			status_t		CopyPixelsIn(BBitmap* source, BPoint dest);

	virtual	void			ErrorCallback(unsigned long errorCode);

	virtual void			Draw(BRect updateRect);
	virtual void			AttachedToWindow();
	virtual void			AllAttached();
	virtual void			DetachedFromWindow();
	virtual void			AllDetached();

	virtual void			FrameResized(float newWidth, float newHeight);
	virtual status_t		Perform(perform_code d, void* arg);

	virtual status_t		Archive(BMessage* data, bool deep = true) const;

	virtual void			MessageReceived(BMessage* message);
	virtual void			SetResizingMode(uint32 mode);

	virtual void			Show();
	virtual void			Hide();

	virtual BHandler*		ResolveSpecifier(BMessage* msg, int32 index,
								BMessage* specifier, int32 form,
								const char* property);
	virtual status_t		GetSupportedSuites(BMessage* data);

			void			DirectConnected(direct_buffer_info* info);
			void			EnableDirectMode(bool enabled);

			void*			getGC() { return fGc; }

	virtual void			GetPreferredSize(float* width, float* height);

			// Incomplete in this header. GLView.cpp defines it so the
			// surfaceless helpers in that file can name the type.
			struct State;

private:
	virtual void			_ReservedGLView1();
	virtual void			_ReservedGLView2();
	virtual void			_ReservedGLView3();
	virtual void			_ReservedGLView4();
	virtual void			_ReservedGLView5();
	virtual void			_ReservedGLView6();
	virtual void			_ReservedGLView7();
	virtual void			_ReservedGLView8();

							BGLView(const BGLView&);
							BGLView& operator=(const BGLView&);

							BGLView(BRect rect, char* name,
								ulong resizingMode, ulong mode,
								ulong options);

			State*			fState;
			void*			fGc;
};

#endif

#endif
