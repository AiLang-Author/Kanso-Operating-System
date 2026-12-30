#include <GLView.h>

#include <Bitmap.h>

#include <gtest/gtest.h>

#define EGL_EGLEXT_PROTOTYPES 1
#include <EGL/egl.h>
#include <EGL/eglext.h>

namespace {

bool
SurfacelessAvailable()
{
	EGLDisplay display = eglGetPlatformDisplay(EGL_PLATFORM_SURFACELESS_MESA,
		EGL_DEFAULT_DISPLAY, NULL);
	if (display == EGL_NO_DISPLAY)
		return false;
	EGLint major = 0;
	EGLint minor = 0;
	return eglInitialize(display, &major, &minor) == EGL_TRUE;
}

void
ExpectColor(const BBitmap& bitmap, int x, int y, uint8 b, uint8 g, uint8 r,
	uint8 a)
{
	const uint8* row = (const uint8*)bitmap.Bits()
		+ y * bitmap.BytesPerRow();
	const uint8* p = row + x * 4;
	EXPECT_EQ(p[0], b);
	EXPECT_EQ(p[1], g);
	EXPECT_EQ(p[2], r);
	EXPECT_EQ(p[3], a);
}

}


// A live BWindow needs app_server. These checks use an unattached BGLView
// and CopyPixelsOut, which reads the EGL framebuffer the view owns.

TEST(GL_View, ClearAndTriangle)
{
	if (!SurfacelessAvailable()) {
		GTEST_SKIP() << "Mesa surfaceless EGL is not available";
	}

	BGLView view(BRect(0, 0, 31, 31), "gl", B_FOLLOW_NONE, 0,
		BGL_RGB | BGL_DOUBLE | BGL_DEPTH | BGL_ALPHA);
	view.LockGL();
	glClearColor(1.f, 0.f, 0.f, 1.f);
	glClear(GL_COLOR_BUFFER_BIT);

	BBitmap red(BRect(0, 0, 31, 31), B_BITMAP_NO_SERVER_LINK, B_RGBA32);
	ASSERT_EQ(red.InitCheck(), B_OK);
	ASSERT_EQ(view.CopyPixelsOut(BPoint(0, 0), &red), B_OK);
	ExpectColor(red, 0, 0, 0, 0, 255, 255);
	ExpectColor(red, 31, 31, 0, 0, 255, 255);

	glClearColor(0.f, 0.f, 0.f, 1.f);
	glClear(GL_COLOR_BUFFER_BIT);
	glMatrixMode(GL_PROJECTION);
	glLoadIdentity();
	glOrtho(0, 32, 0, 32, -1, 1);
	glMatrixMode(GL_MODELVIEW);
	glLoadIdentity();
	glColor3f(0.f, 1.f, 0.f);
	glBegin(GL_TRIANGLES);
	glVertex2f(0.f, 0.f);
	glVertex2f(32.f, 0.f);
	glVertex2f(0.f, 32.f);
	glEnd();

	BBitmap triangle(BRect(0, 0, 31, 31), B_BITMAP_NO_SERVER_LINK, B_RGBA32);
	ASSERT_EQ(view.CopyPixelsOut(BPoint(0, 0), &triangle), B_OK);
	// GL (1, 1) is inside the triangle and is bitmap (1, 30).
	ExpectColor(triangle, 1, 30, 0, 255, 0, 255);
	// GL (31, 31) is outside and is bitmap (31, 0).
	ExpectColor(triangle, 31, 0, 0, 0, 0, 255);
	view.UnlockGL();
}


TEST(GL_View, Resize)
{
	if (!SurfacelessAvailable()) {
		GTEST_SKIP() << "Mesa surfaceless EGL is not available";
	}

	BGLView view(BRect(0, 0, 15, 15), "gl", B_FOLLOW_NONE, 0,
		BGL_RGB | BGL_DOUBLE);
	view.FrameResized(7, 7);
	view.LockGL();
	GLint viewport[4] = {};
	glGetIntegerv(GL_VIEWPORT, viewport);
	EXPECT_EQ(viewport[2], 8);
	EXPECT_EQ(viewport[3], 8);
	glClearColor(0.f, 0.f, 1.f, 1.f);
	glClear(GL_COLOR_BUFFER_BIT);
	BBitmap blue(BRect(0, 0, 7, 7), B_BITMAP_NO_SERVER_LINK, B_RGBA32);
	ASSERT_EQ(view.CopyPixelsOut(BPoint(0, 0), &blue), B_OK);
	ExpectColor(blue, 0, 0, 255, 0, 0, 255);
	ExpectColor(blue, 7, 7, 255, 0, 0, 255);
	view.UnlockGL();
}


TEST(GL_View, TwoContexts)
{
	if (!SurfacelessAvailable()) {
		GTEST_SKIP() << "Mesa surfaceless EGL is not available";
	}

	BGLView left(BRect(0, 0, 7, 7), "left", B_FOLLOW_NONE, 0,
		BGL_RGB | BGL_DOUBLE);
	BGLView right(BRect(0, 0, 7, 7), "right", B_FOLLOW_NONE, 0,
		BGL_RGB | BGL_DOUBLE | BGL_STENCIL);
	left.LockGL();
	glClearColor(1.f, 0.f, 0.f, 1.f);
	glClear(GL_COLOR_BUFFER_BIT);
	left.UnlockGL();

	right.LockGL();
	glClearColor(0.f, 1.f, 0.f, 1.f);
	glClear(GL_COLOR_BUFFER_BIT);
	GLint stencilBits = 0;
	glGetIntegerv(GL_STENCIL_BITS, &stencilBits);
	EXPECT_GE(stencilBits, 8);
	right.UnlockGL();

	BBitmap leftBits(BRect(0, 0, 7, 7), B_BITMAP_NO_SERVER_LINK, B_RGBA32);
	BBitmap rightBits(BRect(0, 0, 7, 7), B_BITMAP_NO_SERVER_LINK, B_RGBA32);
	ASSERT_EQ(left.CopyPixelsOut(BPoint(0, 0), &leftBits), B_OK);
	ASSERT_EQ(right.CopyPixelsOut(BPoint(0, 0), &rightBits), B_OK);
	ExpectColor(leftBits, 3, 3, 0, 0, 255, 255);
	ExpectColor(rightBits, 3, 3, 0, 255, 0, 255);
}


TEST(GL_View, UnsupportedOption)
{
	BGLView view(BRect(0, 0, 3, 3), "bad", B_FOLLOW_NONE, 0,
		BGL_RGB | BGL_INDEX);
	BBitmap bits(BRect(0, 0, 3, 3), B_BITMAP_NO_SERVER_LINK, B_RGBA32);
	EXPECT_EQ(view.CopyPixelsOut(BPoint(0, 0), &bits), B_UNSUPPORTED);

	BGLView unknown(BRect(0, 0, 3, 3), "bits", B_FOLLOW_NONE, 0,
		BGL_RGB | 0x8000);
	EXPECT_EQ(unknown.CopyPixelsOut(BPoint(0, 0), &bits), B_BAD_VALUE);

	BBitmap wrong(BRect(0, 0, 3, 3), B_BITMAP_NO_SERVER_LINK, B_RGB32);
	BGLView ok(BRect(0, 0, 3, 3), "ok", B_FOLLOW_NONE, 0, BGL_RGB | BGL_DOUBLE);
	if (ok.CopyPixelsOut(BPoint(0, 0), &bits) == B_OK)
		EXPECT_EQ(ok.CopyPixelsOut(BPoint(0, 0), &wrong), B_BAD_VALUE);
}
