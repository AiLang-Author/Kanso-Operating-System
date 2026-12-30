#define GL_GLEXT_PROTOTYPES 1
#include <GLView.h>

#include <Bitmap.h>
#include <Errors.h>
#include <Window.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <pthread.h>
#include <errno.h>
#include <vector>

#define EGL_EGLEXT_PROTOTYPES 1
#include <EGL/egl.h>
#include <EGL/eglext.h>

namespace {

const uint32 kUnsupportedOptions =
	BGL_INDEX | BGL_ACCUM | BGL_OVERLAY | BGL_UNDERLAY | BGL_SHARE_CONTEXT;
const uint32 kKnownOptions = kUnsupportedOptions | BGL_DOUBLE | BGL_INDIRECT
	| BGL_ALPHA | BGL_DEPTH | BGL_STENCIL;

int
PixelCount(float span)
{
	int n = (int)span + 1;
	if (n < 1)
		return 1;
	return n;
}

void
ReportOnce(bool* flag, const char* text)
{
	if (*flag)
		return;
	*flag = true;
	fprintf(stderr, "%s\n", text);
}

}


struct BGLView::State {
	EGLDisplay	display;
	EGLContext	context;
	EGLSurface	surface;
	EGLConfig	eglConfig;
	GLuint		fbo;
	GLuint		color;
	GLuint		depth;
	BBitmap*	bitmap;
	int		width;
	int		height;
	uint32		options;
	status_t	status;
	int		locks;
	pthread_t	owner;
	pthread_mutex_t	mutex;
	bool		directReported;
	bool		vsyncReported;
	bool		presentPosted;
	bool		usePbuffer;
	volatile int	pendingWidth;
	volatile int	pendingHeight;

	State()
		:
		display(EGL_NO_DISPLAY),
		context(EGL_NO_CONTEXT),
		surface(EGL_NO_SURFACE),
		eglConfig(NULL),
		fbo(0),
		color(0),
		depth(0),
		bitmap(NULL),
		width(0),
		height(0),
		options(0),
		status(B_NO_INIT),
		locks(0),
		owner(0),
		directReported(false),
		vsyncReported(false),
		presentPosted(false),
		usePbuffer(false),
		pendingWidth(0),
		pendingHeight(0)
	{
		pthread_mutexattr_t attr;
		pthread_mutexattr_init(&attr);
		pthread_mutexattr_settype(&attr, PTHREAD_MUTEX_RECURSIVE);
		if (pthread_mutex_init(&mutex, &attr) != 0)
			status = B_FROM_POSIX_ERROR(errno);
		pthread_mutexattr_destroy(&attr);
	}
};


namespace {

// The GL thread fills the bitmap. The window thread is the one allowed
// to draw it. Posting this asks that thread to copy the bitmap.
const uint32 kGLPresent = 'GLpr';

bool
HeldByThisThread(BGLView::State* state)
{
	return state->locks > 0 && pthread_equal(state->owner, pthread_self());
}

void
DestroyGl(BGLView::State* state)
{
	if (state->context == EGL_NO_CONTEXT)
		return;
	eglMakeCurrent(state->display, EGL_NO_SURFACE, EGL_NO_SURFACE,
		state->context);
	if (state->fbo != 0) {
		glDeleteFramebuffers(1, &state->fbo);
		state->fbo = 0;
	}
	if (state->color != 0) {
		glDeleteRenderbuffers(1, &state->color);
		state->color = 0;
	}
	if (state->depth != 0) {
		glDeleteRenderbuffers(1, &state->depth);
		state->depth = 0;
	}
	eglMakeCurrent(state->display, EGL_NO_SURFACE, EGL_NO_SURFACE,
		EGL_NO_CONTEXT);
	if (state->surface != EGL_NO_SURFACE) {
		eglDestroySurface(state->display, state->surface);
		state->surface = EGL_NO_SURFACE;
	}
	eglDestroyContext(state->display, state->context);
	state->context = EGL_NO_CONTEXT;
}

status_t
AllocateBitmap(BGLView::State* state, int width, int height)
{
	delete state->bitmap;
	state->bitmap = NULL;
	state->bitmap = new(std::nothrow) BBitmap(
		BRect(0, 0, width - 1, height - 1), 0, B_RGBA32);
	if (state->bitmap == NULL || state->bitmap->InitCheck() != B_OK) {
		delete state->bitmap;
		state->bitmap = new(std::nothrow) BBitmap(
			BRect(0, 0, width - 1, height - 1), B_BITMAP_NO_SERVER_LINK,
			B_RGBA32);
	}
	if (state->bitmap == NULL || state->bitmap->InitCheck() != B_OK
			|| state->bitmap->Bits() == NULL) {
		fprintf(stderr, "BGLView: BBitmap %dx%d failed\n", width, height);
		return B_NO_MEMORY;
	}
	return B_OK;
}

status_t
AllocateSurface(BGLView::State* state, int width, int height)
{
	if (state->context == EGL_NO_CONTEXT)
		return state->status;

	if (state->usePbuffer) {
		// Pbuffer path: recreate the pbuffer with the new size.
		// The default framebuffer (FBO 0) is backed by the pbuffer.
		eglMakeCurrent(state->display, EGL_NO_SURFACE, EGL_NO_SURFACE,
			EGL_NO_CONTEXT);
		if (state->surface != EGL_NO_SURFACE) {
			eglDestroySurface(state->display, state->surface);
			state->surface = EGL_NO_SURFACE;
		}
		const EGLint pbAttrs[] = {
			EGL_WIDTH, width, EGL_HEIGHT, height, EGL_NONE
		};
		state->surface = eglCreatePbufferSurface(state->display,
			state->eglConfig, pbAttrs);
		if (state->surface == EGL_NO_SURFACE) {
			fprintf(stderr, "BGLView: pbuffer %dx%d failed (%#x)\n",
				width, height, eglGetError());
			return B_NO_MEMORY;
		}
		if (!eglMakeCurrent(state->display, state->surface, state->surface,
				state->context)) {
			fprintf(stderr, "BGLView: eglMakeCurrent pbuffer failed\n");
			return B_ERROR;
		}
		status_t err = AllocateBitmap(state, width, height);
		if (err != B_OK)
			return err;
		glViewport(0, 0, width, height);
		state->width = width;
		state->height = height;
		return B_OK;
	}

	// Surfaceless FBO path (fallback)
	eglMakeCurrent(state->display, EGL_NO_SURFACE, EGL_NO_SURFACE,
		state->context);
	if (state->fbo != 0) {
		glDeleteFramebuffers(1, &state->fbo);
		glDeleteRenderbuffers(1, &state->color);
		if (state->depth != 0)
			glDeleteRenderbuffers(1, &state->depth);
		state->fbo = 0;
		state->color = 0;
		state->depth = 0;
	}
	status_t err = AllocateBitmap(state, width, height);
	if (err != B_OK)
		return err;

	glGenFramebuffers(1, &state->fbo);
	glBindFramebuffer(GL_FRAMEBUFFER, state->fbo);
	glGenRenderbuffers(1, &state->color);
	glBindRenderbuffer(GL_RENDERBUFFER, state->color);
	glRenderbufferStorage(GL_RENDERBUFFER, GL_RGBA8, width, height);
	glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0,
		GL_RENDERBUFFER, state->color);

	const bool wantDepth = (state->options & BGL_DEPTH) != 0;
	const bool wantStencil = (state->options & BGL_STENCIL) != 0;
	if (wantDepth || wantStencil) {
		glGenRenderbuffers(1, &state->depth);
		glBindRenderbuffer(GL_RENDERBUFFER, state->depth);
		GLenum format = GL_DEPTH_COMPONENT24;
		GLenum attachment = GL_DEPTH_ATTACHMENT;
		if (wantDepth && wantStencil) {
			format = GL_DEPTH24_STENCIL8;
			attachment = GL_DEPTH_STENCIL_ATTACHMENT;
		} else if (wantStencil) {
			format = GL_STENCIL_INDEX8;
			attachment = GL_STENCIL_ATTACHMENT;
		}
		glRenderbufferStorage(GL_RENDERBUFFER, format, width, height);
		glFramebufferRenderbuffer(GL_FRAMEBUFFER, attachment,
			GL_RENDERBUFFER, state->depth);
	}

	if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) {
		fprintf(stderr, "BGLView: framebuffer incomplete (%dx%d)\n",
			width, height);
		return B_UNSUPPORTED;
	}

	glViewport(0, 0, width, height);
	glDrawBuffer(GL_COLOR_ATTACHMENT0);
	glReadBuffer(GL_COLOR_ATTACHMENT0);
	state->width = width;
	state->height = height;
	return B_OK;
}

void
ReadInto(BGLView::State* state, int x, int y, int copyW, int copyH,
	BBitmap* dest, int destX, int destY)
{
	std::vector<uint8> tmp((size_t)copyW * copyH * 4);
	glPixelStorei(GL_PACK_ALIGNMENT, 1);
	// Bitmap row 0 is the top. GL row 0 is the bottom.
	const int glY = state->height - (y + copyH);
	glReadPixels(x, glY, copyW, copyH, GL_BGRA, GL_UNSIGNED_BYTE, tmp.data());
	uint8* bits = (uint8*)dest->Bits();
	const int stride = dest->BytesPerRow();
	for (int row = 0; row < copyH; row++) {
		memcpy(bits + (size_t)(destY + copyH - 1 - row) * stride
				+ destX * 4,
			tmp.data() + (size_t)row * copyW * 4, (size_t)copyW * 4);
	}
}

status_t
CopyOut(BGLView::State* state, BPoint source, BBitmap* dest)
{
	if (dest == NULL || !dest->IsValid() || dest->Bits() == NULL)
		return B_BAD_VALUE;
	if (dest->ColorSpace() != B_RGBA32)
		return B_BAD_VALUE;
	if (state->status != B_OK)
		return state->status;

	int x = (int)source.x;
	int y = (int)source.y;
	int copyW = dest->Bounds().IntegerWidth() + 1;
	int copyH = dest->Bounds().IntegerHeight() + 1;
	int destX = 0;
	int destY = 0;
	if (x < 0) {
		destX = -x;
		copyW -= destX;
		x = 0;
	}
	if (y < 0) {
		destY = -y;
		copyH -= destY;
		y = 0;
	}
	if (x + copyW > state->width)
		copyW = state->width - x;
	if (y + copyH > state->height)
		copyH = state->height - y;
	if (copyW <= 0 || copyH <= 0)
		return B_BAD_VALUE;
	if (destX + copyW > dest->Bounds().IntegerWidth() + 1
			|| destY + copyH > dest->Bounds().IntegerHeight() + 1)
		return B_BAD_VALUE;

	ReadInto(state, x, y, copyW, copyH, dest, destX, destY);
	return B_OK;
}

status_t
CopyIn(BGLView::State* state, BBitmap* source, BPoint dest)
{
	if (source == NULL || !source->IsValid() || source->Bits() == NULL)
		return B_BAD_VALUE;
	if (source->ColorSpace() != B_RGBA32)
		return B_BAD_VALUE;
	if (state->status != B_OK)
		return state->status;

	int x = (int)dest.x;
	int y = (int)dest.y;
	int copyW = source->Bounds().IntegerWidth() + 1;
	int copyH = source->Bounds().IntegerHeight() + 1;
	int srcX = 0;
	int srcY = 0;
	if (x < 0) {
		srcX = -x;
		copyW -= srcX;
		x = 0;
	}
	if (y < 0) {
		srcY = -y;
		copyH -= srcY;
		y = 0;
	}
	if (x + copyW > state->width)
		copyW = state->width - x;
	if (y + copyH > state->height)
		copyH = state->height - y;
	if (copyW <= 0 || copyH <= 0)
		return B_BAD_VALUE;

	const int stride = source->BytesPerRow();
	const uint8* bits = (const uint8*)source->Bits();
	std::vector<uint8> tmp((size_t)copyW * copyH * 4);
	for (int row = 0; row < copyH; row++) {
		memcpy(tmp.data() + (size_t)(copyH - 1 - row) * copyW * 4,
			bits + (size_t)(srcY + row) * stride + srcX * 4,
			(size_t)copyW * 4);
	}

	glBindFramebuffer(GL_FRAMEBUFFER, state->fbo);
	glPushAttrib(GL_DEPTH_BUFFER_BIT | GL_COLOR_BUFFER_BIT | GL_PIXEL_MODE_BIT);
	glDisable(GL_DEPTH_TEST);
	glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
	glPixelZoom(1.f, 1.f);
	glWindowPos2i(x, state->height - (y + copyH));
	glDrawPixels(copyW, copyH, GL_BGRA, GL_UNSIGNED_BYTE, tmp.data());
	glPopAttrib();
	return B_OK;
}

void
RequestPresent(BGLView* view, BGLView::State* state)
{
	BWindow* window = view->Window();
	if (window == NULL || state->bitmap == NULL)
		return;
	// DrawBitmap checks the looper lock. The draw thread does not hold
	// it, and taking it while the GL lock is held deadlocks the window
	// thread, which locks the looper first and then LockGL.
	if (window->IsLocked()) {
		view->DrawBitmap(state->bitmap, view->Bounds());
		return;
	}
	if (state->presentPosted)
		return;
	state->presentPosted = true;
	window->PostMessage(kGLPresent, view);
}

void
Present(BGLView* view, BGLView::State* state)
{
	if (state->status != B_OK || state->bitmap == NULL)
		return;
	if (state->usePbuffer)
		glBindFramebuffer(GL_READ_FRAMEBUFFER, 0);
	else
		glBindFramebuffer(GL_FRAMEBUFFER, state->fbo);
	ReadInto(state, 0, 0, state->width, state->height, state->bitmap, 0, 0);
	RequestPresent(view, state);
}

status_t
CreateContext(BGLView::State* state, uint32 options, int width, int height)
{
	if (state->status == B_FROM_POSIX_ERROR(errno) && state->locks == 0
			&& state->display == EGL_NO_DISPLAY) {
		// mutex init failed; status already set
	}
	state->options = options;
	if ((options & ~kKnownOptions) != 0) {
		fprintf(stderr, "BGLView: unknown option bits %#x, B_BAD_VALUE\n",
			options & ~kKnownOptions);
		state->status = B_BAD_VALUE;
		return state->status;
	}
	if ((options & kUnsupportedOptions) != 0) {
		fprintf(stderr,
			"BGLView: unsupported option bits %#x (index/accum/overlay/"
			"underlay/share), B_UNSUPPORTED\n",
			options & kUnsupportedOptions);
		state->status = B_UNSUPPORTED;
		return state->status;
	}

	// Try the default EGL display first (works with hardware drivers).
	// Fall back to surfaceless Mesa if that fails.
	state->display = eglGetDisplay(EGL_DEFAULT_DISPLAY);
	if (state->display == EGL_NO_DISPLAY)
		state->display = eglGetPlatformDisplay(EGL_PLATFORM_SURFACELESS_MESA,
			EGL_DEFAULT_DISPLAY, NULL);
	if (state->display == EGL_NO_DISPLAY) {
		fprintf(stderr, "BGLView: no EGL display available\n");
		state->status = B_ERROR;
		return state->status;
	}
	EGLint major = 0;
	EGLint minor = 0;
	if (!eglInitialize(state->display, &major, &minor)) {
		fprintf(stderr, "BGLView: eglInitialize failed (%#x)\n",
			eglGetError());
		state->status = B_ERROR;
		return state->status;
	}
	if (!eglBindAPI(EGL_OPENGL_API)) {
		fprintf(stderr, "BGLView: eglBindAPI(OpenGL) failed\n");
		state->status = B_UNSUPPORTED;
		return state->status;
	}

	// Try a pbuffer config first — gives a real default framebuffer
	// (FBO 0) that apps can draw to, and GL_DOUBLEBUFFER reports 1.
	const EGLint pbAttrs[] = {
		EGL_SURFACE_TYPE, EGL_PBUFFER_BIT,
		EGL_RENDERABLE_TYPE, EGL_OPENGL_BIT,
		EGL_RED_SIZE, 8,
		EGL_GREEN_SIZE, 8,
		EGL_BLUE_SIZE, 8,
		EGL_ALPHA_SIZE, (options & BGL_ALPHA) ? 8 : 0,
		EGL_DEPTH_SIZE, (options & BGL_DEPTH) ? 24 : 0,
		EGL_STENCIL_SIZE, (options & BGL_STENCIL) ? 8 : 0,
		EGL_NONE
	};
	EGLConfig config;
	EGLint count = 0;
	bool gotPbuffer = false;
	if (eglChooseConfig(state->display, pbAttrs, &config, 1, &count)
			&& count >= 1) {
		const EGLint surfAttrs[] = {
			EGL_WIDTH, width, EGL_HEIGHT, height, EGL_NONE
		};
		state->surface = eglCreatePbufferSurface(state->display, config,
			surfAttrs);
		if (state->surface != EGL_NO_SURFACE) {
			gotPbuffer = true;
			state->usePbuffer = true;
			fprintf(stderr, "BGLView: using pbuffer %dx%d\n", width, height);
		}
	}

	if (!gotPbuffer) {
		// Fall back to surfaceless + our own FBO
		const EGLint slAttrs[] = {
			EGL_SURFACE_TYPE, EGL_DONT_CARE,
			EGL_RENDERABLE_TYPE, EGL_OPENGL_BIT,
			EGL_RED_SIZE, 8,
			EGL_GREEN_SIZE, 8,
			EGL_BLUE_SIZE, 8,
			EGL_ALPHA_SIZE, (options & BGL_ALPHA) ? 8 : 0,
			EGL_DEPTH_SIZE, (options & BGL_DEPTH) ? 24 : 0,
			EGL_STENCIL_SIZE, (options & BGL_STENCIL) ? 8 : 0,
			EGL_NONE
		};
		count = 0;
		if (!eglChooseConfig(state->display, slAttrs, &config, 1, &count)
				|| count < 1) {
			fprintf(stderr, "BGLView: eglChooseConfig failed for %#x\n",
				options);
			state->status = B_UNSUPPORTED;
			return state->status;
		}
		state->usePbuffer = false;
		fprintf(stderr, "BGLView: using surfaceless + FBO\n");
	}

	state->eglConfig = config;

	EGLint gotAlpha = 0;
	EGLint gotDepth = 0;
	EGLint gotStencil = 0;
	eglGetConfigAttrib(state->display, config, EGL_ALPHA_SIZE, &gotAlpha);
	eglGetConfigAttrib(state->display, config, EGL_DEPTH_SIZE, &gotDepth);
	eglGetConfigAttrib(state->display, config, EGL_STENCIL_SIZE, &gotStencil);
	if (((options & BGL_ALPHA) && gotAlpha < 8)
			|| ((options & BGL_DEPTH) && gotDepth < 16)
			|| ((options & BGL_STENCIL) && gotStencil < 8)) {
		fprintf(stderr,
			"BGLView: config missing requested buffers (alpha %d depth %d "
			"stencil %d), B_UNSUPPORTED\n",
			gotAlpha, gotDepth, gotStencil);
		state->status = B_UNSUPPORTED;
		return state->status;
	}

	state->context = eglCreateContext(state->display, config, EGL_NO_CONTEXT,
		NULL);
	if (state->context == EGL_NO_CONTEXT) {
		fprintf(stderr, "BGLView: eglCreateContext failed (%#x)\n",
			eglGetError());
		state->status = B_ERROR;
		return state->status;
	}

	EGLSurface drawSurf = state->usePbuffer ? state->surface : EGL_NO_SURFACE;
	if (!eglMakeCurrent(state->display, drawSurf, drawSurf,
			state->context)) {
		fprintf(stderr, "BGLView: eglMakeCurrent failed (%#x)\n",
			eglGetError());
		state->status = B_ERROR;
		return state->status;
	}

	const GLubyte* renderer = glGetString(GL_RENDERER);
	fprintf(stderr, "BGLView: GL_RENDERER %s\n",
		renderer != NULL ? (const char*)renderer : "none");

	if (state->usePbuffer) {
		state->width = width;
		state->height = height;
		state->status = AllocateBitmap(state, width, height);
		glViewport(0, 0, width, height);
	} else {
		state->status = AllocateSurface(state, width, height);
	}
	eglMakeCurrent(state->display, EGL_NO_SURFACE, EGL_NO_SURFACE,
		EGL_NO_CONTEXT);
	return state->status;
}

}


BGLView::BGLView(BRect rect, const char* name, ulong resizingMode, ulong mode,
	ulong options)
	:
	BView(rect, name, resizingMode, mode),
	fState(new State),
	fGc(NULL)
{
	if (fState->status != B_OK && fState->status != B_NO_INIT)
		return;
	const int width = Bounds().IntegerWidth() + 1;
	const int height = Bounds().IntegerHeight() + 1;
	CreateContext(fState, options, width > 0 ? width : 1,
		height > 0 ? height : 1);
	fGc = fState->context;
}


BGLView::BGLView(BRect rect, char* name, ulong resizingMode, ulong mode,
	ulong options)
	:
	BGLView(rect, (const char*)name, resizingMode, mode, options)
{
}


BGLView::~BGLView()
{
	if (fState == NULL)
		return;
	DestroyGl(fState);
	delete fState->bitmap;
	pthread_mutex_destroy(&fState->mutex);
	delete fState;
}


void
BGLView::LockGL()
{
	if (fState == NULL)
		return;
	pthread_mutex_lock(&fState->mutex);
	if (fState->locks == 0)
		fState->owner = pthread_self();
	fState->locks++;
	if (fState->locks == 1 && fState->context != EGL_NO_CONTEXT) {
		EGLSurface surf = fState->usePbuffer ? fState->surface
			: EGL_NO_SURFACE;
		eglMakeCurrent(fState->display, surf, surf, fState->context);
		if (!fState->usePbuffer && fState->fbo != 0)
			glBindFramebuffer(GL_FRAMEBUFFER, fState->fbo);
		glViewport(0, 0, fState->width, fState->height);
	}
}


void
BGLView::UnlockGL()
{
	if (fState == NULL)
		return;
	if (fState->locks == 1 && (fState->options & BGL_DOUBLE) == 0)
		Present(this, fState);
	if (fState->locks == 1 && fState->context != EGL_NO_CONTEXT) {
		glFlush();
		eglMakeCurrent(fState->display, EGL_NO_SURFACE, EGL_NO_SURFACE,
			EGL_NO_CONTEXT);
	}
	if (fState->locks > 0)
		fState->locks--;
	pthread_mutex_unlock(&fState->mutex);
}


void
BGLView::SwapBuffers(bool vSync)
{
	if (fState == NULL)
		return;
	if (vSync) {
		ReportOnce(&fState->vsyncReported,
			"BGLView::SwapBuffers(true): vSync wait is not supported "
			"(B_NOT_SUPPORTED); the bitmap is presented without waiting");
	}
	const bool nested = HeldByThisThread(fState);
	if (!nested)
		LockGL();
	int pw = fState->pendingWidth;
	int ph = fState->pendingHeight;
	if (pw > 0 && ph > 0 &&
	    (pw != fState->width || ph != fState->height)) {
		fState->pendingWidth = 0;
		fState->pendingHeight = 0;
		const status_t status = AllocateSurface(fState, pw, ph);
		if (status != B_OK)
			fState->status = status;
	}
	Present(this, fState);
	if (!nested)
		UnlockGL();
}


void
BGLView::SwapBuffers()
{
	SwapBuffers(false);
}


BView*
BGLView::EmbeddedView()
{
	// Mesa's header: deprecated, returns NULL.
	return NULL;
}


void*
BGLView::GetGLProcAddress(const char* procName)
{
	if (procName == NULL)
		return NULL;
	return (void*)eglGetProcAddress(procName);
}


status_t
BGLView::CopyPixelsOut(BPoint source, BBitmap* dest)
{
	if (fState == NULL)
		return B_NO_INIT;
	const bool nested = HeldByThisThread(fState);
	if (!nested)
		LockGL();
	const status_t status = CopyOut(fState, source, dest);
	if (!nested)
		UnlockGL();
	return status;
}


status_t
BGLView::CopyPixelsIn(BBitmap* source, BPoint dest)
{
	if (fState == NULL)
		return B_NO_INIT;
	const bool nested = HeldByThisThread(fState);
	if (!nested)
		LockGL();
	const status_t status = CopyIn(fState, source, dest);
	if (!nested)
		UnlockGL();
	return status;
}


void
BGLView::ErrorCallback(unsigned long errorCode)
{
	(void)errorCode;
}


void
BGLView::Draw(BRect updateRect)
{
	if (fState != NULL && fState->bitmap != NULL && Window() != NULL)
		DrawBitmap(fState->bitmap, updateRect);
}


void
BGLView::AttachedToWindow()
{
	BView::AttachedToWindow();
}


void
BGLView::AllAttached()
{
	BView::AllAttached();
}


void
BGLView::DetachedFromWindow()
{
	BView::DetachedFromWindow();
}


void
BGLView::AllDetached()
{
	BView::AllDetached();
}


void
BGLView::FrameResized(float newWidth, float newHeight)
{
	BView::FrameResized(newWidth, newHeight);
	if (fState == NULL || fState->status != B_OK)
		return;
	const int width = PixelCount(newWidth);
	const int height = PixelCount(newHeight);
	if (width == fState->width && height == fState->height)
		return;
	if (HeldByThisThread(fState)) {
		const status_t status = AllocateSurface(fState, width, height);
		if (status != B_OK)
			fState->status = status;
	} else {
		fState->pendingWidth = width;
		fState->pendingHeight = height;
	}
}


status_t
BGLView::Perform(perform_code d, void* arg)
{
	return BView::Perform(d, arg);
}


status_t
BGLView::Archive(BMessage* data, bool deep) const
{
	return BView::Archive(data, deep);
}


void
BGLView::MessageReceived(BMessage* message)
{
	if (message->what == kGLPresent && fState != NULL) {
		fState->presentPosted = false;
		if (fState->bitmap != NULL && Window() != NULL)
			DrawBitmap(fState->bitmap, Bounds());
		return;
	}
	BView::MessageReceived(message);
}


void
BGLView::SetResizingMode(uint32 mode)
{
	BView::SetResizingMode(mode);
}


void
BGLView::Show()
{
	BView::Show();
}


void
BGLView::Hide()
{
	BView::Hide();
}


BHandler*
BGLView::ResolveSpecifier(BMessage* msg, int32 index, BMessage* specifier,
	int32 form, const char* property)
{
	return BView::ResolveSpecifier(msg, index, specifier, form, property);
}


status_t
BGLView::GetSupportedSuites(BMessage* data)
{
	return BView::GetSupportedSuites(data);
}


void
BGLView::DirectConnected(direct_buffer_info* info)
{
	(void)info;
	if (fState == NULL)
		return;
	ReportOnce(&fState->directReported,
		"BGLView::DirectConnected: no direct framebuffer "
		"(B_NOT_SUPPORTED); pixels stay on the BBitmap path");
}


void
BGLView::EnableDirectMode(bool enabled)
{
	if (!enabled || fState == NULL)
		return;
	ReportOnce(&fState->directReported,
		"BGLView::EnableDirectMode(true): no direct framebuffer "
		"(B_NOT_SUPPORTED); pixels stay on the BBitmap path");
}


void
BGLView::GetPreferredSize(float* width, float* height)
{
	BView::GetPreferredSize(width, height);
}


void BGLView::_ReservedGLView1() {}
void BGLView::_ReservedGLView2() {}
void BGLView::_ReservedGLView3() {}
void BGLView::_ReservedGLView4() {}
void BGLView::_ReservedGLView5() {}
void BGLView::_ReservedGLView6() {}
void BGLView::_ReservedGLView7() {}
void BGLView::_ReservedGLView8() {}
