// Drives app_server with extreme move, resize, scroll, and copy cases and
// prints the pixels that were left behind. Run it inside the guest session.
// A borderless window flashes on screen and the process exits on its own.
#include <Application.h>
#include <Bitmap.h>
#include <OS.h>
#include <Screen.h>
#include <View.h>
#include <Window.h>

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>


static const int32 kRun = 'prun';
static const int32 kWatchdogUs = 90000000;

static const rgb_color kParent = {220, 40, 40, 255};
static const rgb_color kChild = {40, 40, 220, 255};
static const rgb_color kBar = {40, 200, 40, 255};
static const rgb_color kList = {180, 180, 230, 255};
static const rgb_color kGradMark = {20, 0, 90, 255};

static FILE* gLog = NULL;
static int gPass = 0;
static int gFail = 0;


static void
log_line(const char* line)
{
	fprintf(stdout, "%s\n", line);
	fflush(stdout);
	if (gLog != NULL) {
		fprintf(gLog, "%s\n", line);
		fflush(gLog);
	}
}


static void
logf(const char* fmt, ...)
{
	char buf[512];
	va_list args;
	va_start(args, fmt);
	vsnprintf(buf, sizeof(buf), fmt, args);
	va_end(args);
	log_line(buf);
}


static bool
same_rgb(rgb_color a, rgb_color b)
{
	return a.red == b.red && a.green == b.green && a.blue == b.blue;
}


static void
fmt_color(char* buf, size_t len, rgb_color c)
{
	snprintf(buf, len, "%02x%02x%02x%02x", c.red, c.green, c.blue, c.alpha);
}


static rgb_color
barcode_color(int32 x)
{
	rgb_color c;
	c.red = (uint8)((x * 13) & 255);
	c.green = (uint8)((x * 29) & 255);
	c.blue = 7;
	c.alpha = 255;
	return c;
}


static bool
is_barcode(rgb_color c, int32 width)
{
	if (c.blue != 7)
		return false;
	for (int32 x = 0; x < width; x++) {
		rgb_color expect = barcode_color(x);
		if (expect.red == c.red && expect.green == c.green)
			return true;
	}
	return false;
}


static const char*
kind_of(rgb_color c, int32 barcodeWidth)
{
	if (same_rgb(c, kParent))
		return "parent";
	if (same_rgb(c, kChild))
		return "child";
	if (same_rgb(c, kBar))
		return "bar";
	if (same_rgb(c, kList))
		return "list";
	if (is_barcode(c, barcodeWidth))
		return "barcode-copy";
	return "other";
}


static int32
watchdog(void*)
{
	snooze(kWatchdogUs);
	fprintf(stderr, "paint-fault-probe: timeout\n");
	fflush(stderr);
	_exit(3);
	return 0;
}


class Solid : public BView {
public:
	Solid(BRect frame, const char* name, uint32 resizingMode, uint32 flags,
		rgb_color color, bool transparent)
		:
		BView(frame, name, resizingMode, flags | B_WILL_DRAW),
		fColor(color),
		fTransparent(transparent)
	{
		if (transparent)
			SetViewColor(B_TRANSPARENT_COLOR);
		else
			SetViewColor(color);
	}

	void Draw(BRect) override
	{
		SetHighColor(fColor);
		FillRect(Bounds());
	}

	rgb_color fColor;
	bool fTransparent;
};


class Barcode : public BView {
public:
	Barcode(BRect frame)
		:
		BView(frame, "barcode", B_FOLLOW_LEFT_RIGHT | B_FOLLOW_BOTTOM,
			B_WILL_DRAW)
	{
		SetViewColor(barcode_color(0));
	}

	void Draw(BRect dirty) override
	{
		int32 left = (int32)dirty.left;
		int32 right = (int32)dirty.right;
		int32 bottom = (int32)Bounds().bottom;
		int32 top = (int32)dirty.top;
		for (int32 x = left; x <= right; x++) {
			SetHighColor(barcode_color(x));
			FillRect(BRect(x, top, x, bottom));
		}
	}
};


class Gradient : public BView {
public:
	Gradient(BRect frame)
		:
		BView(frame, "gradient", B_FOLLOW_NONE, B_WILL_DRAW),
		fPattern(NULL)
	{
		SetViewColor(kGradMark);
		BRect bounds = Bounds();
		fPattern = new BBitmap(BRect(0, 0, bounds.IntegerWidth(),
			bounds.IntegerHeight()), B_RGBA32);
		if (fPattern->InitCheck() != B_OK)
			return;
		uint8* bits = (uint8*)fPattern->Bits();
		int32 stride = fPattern->BytesPerRow();
		int32 width = bounds.IntegerWidth() + 1;
		int32 height = bounds.IntegerHeight() + 1;
		for (int32 y = 0; y < height; y++) {
			uint8* row = bits + (size_t)y * stride;
			for (int32 x = 0; x < width; x++) {
				row[x * 4 + 0] = 90;
				row[x * 4 + 1] = (uint8)(y & 255);
				row[x * 4 + 2] = (uint8)(x & 255);
				row[x * 4 + 3] = 255;
			}
		}
	}

	~Gradient()
	{
		delete fPattern;
	}

	void Draw(BRect) override
	{
		if (fPattern != NULL)
			DrawBitmap(fPattern, BPoint(0, 0));
	}

private:
	BBitmap* fPattern;
};


class Grab {
public:
	Grab()
		:
		fBitmap(NULL),
		fBits(NULL),
		fBytesPerRow(0),
		fWidth(0),
		fHeight(0)
	{
	}

	~Grab()
	{
		delete fBitmap;
	}

	status_t Capture(BWindow* window)
	{
		delete fBitmap;
		fBitmap = NULL;
		fBits = NULL;

		BRect local = window->Bounds();
		BRect screen = window->ConvertToScreen(local);
		fOrigin = screen.LeftTop();
		fWidth = screen.IntegerWidth() + 1;
		fHeight = screen.IntegerHeight() + 1;
		fBitmap = new BBitmap(BRect(0, 0, fWidth - 1, fHeight - 1), B_RGBA32);
		status_t status = fBitmap->InitCheck();
		if (status != B_OK)
			return status;

		BScreen display(window);
		status = display.ReadBitmap(fBitmap, false, &screen);
		if (status != B_OK)
			return status;

		fBits = (uint8*)fBitmap->Bits();
		fBytesPerRow = fBitmap->BytesPerRow();
		if (fBits == NULL)
			return B_ERROR;
		return B_OK;
	}

	rgb_color At(int32 x, int32 y) const
	{
		rgb_color color = {0, 0, 0, 0};
		if (fBits == NULL || x < 0 || y < 0 || x >= fWidth || y >= fHeight)
			return color;
		const uint8* pixel = fBits + (size_t)y * fBytesPerRow + (size_t)x * 4;
		color.blue = pixel[0];
		color.green = pixel[1];
		color.red = pixel[2];
		color.alpha = pixel[3];
		return color;
	}

	void Raw(int32 x, int32 y, char* buf, size_t len) const
	{
		if (fBits == NULL || x < 0 || y < 0 || x >= fWidth || y >= fHeight) {
			snprintf(buf, len, "out-of-range");
			return;
		}
		const uint8* pixel = fBits + (size_t)y * fBytesPerRow + (size_t)x * 4;
		snprintf(buf, len, "%02x %02x %02x %02x", pixel[0], pixel[1], pixel[2],
			pixel[3]);
	}

	int32 Width() const
	{
		return fWidth;
	}

	int32 Height() const
	{
		return fHeight;
	}

	BPoint Origin() const
	{
		return fOrigin;
	}

private:
	BBitmap* fBitmap;
	uint8* fBits;
	int32 fBytesPerRow;
	int32 fWidth;
	int32 fHeight;
	BPoint fOrigin;
};


class ProbeWindow : public BWindow {
public:
	ProbeWindow()
		:
		BWindow(BRect(48, 96, 48 + 519, 96 + 359), "paint-fault",
			B_NO_BORDER_WINDOW_LOOK, B_FLOATING_ALL_WINDOW_FEEL,
			B_NOT_MOVABLE | B_NOT_CLOSABLE | B_NOT_ZOOMABLE | B_NOT_MINIMIZABLE
				| B_ASYNCHRONOUS_CONTROLS),
		fRoot(NULL),
		fBarcode(NULL),
		fBarcodeWidth(0)
	{
		fRoot = new Solid(Bounds(), "root", B_FOLLOW_ALL, 0, kParent, false);
		AddChild(fRoot);
		BRect barFrame = Bounds();
		barFrame.top = barFrame.bottom - 23;
		fBarcode = new Barcode(barFrame);
		fRoot->AddChild(fBarcode);
		fBarcodeWidth = fBarcode->Bounds().IntegerWidth() + 1;
	}

	void Show() override
	{
		BWindow::Show();
		PostMessage(kRun);
	}

	void MessageReceived(BMessage* message) override
	{
		if (message->what == kRun) {
			RunProbe();
			be_app->PostMessage(B_QUIT_REQUESTED);
			return;
		}
		BWindow::MessageReceived(message);
	}

private:
	void Settle()
	{
		UpdateIfNeeded();
		Sync();
	}

	void Fail(const char* name)
	{
		gFail++;
		logf("FAIL %s", name);
	}

	void Pass(const char* name)
	{
		gPass++;
		logf("PASS %s", name);
	}

	bool Refresh(const char* name)
	{
		Settle();
		status_t status = fGrab.Capture(this);
		if (status != B_OK) {
			logf("FAIL %s readback status=%d", name, (int)status);
			gFail++;
			return false;
		}
		return true;
	}

	void Describe(const char* name, int32 x, int32 y, rgb_color expect)
	{
		rgb_color got = fGrab.At(x, y);
		char expectText[16];
		char gotText[16];
		char raw[32];
		fmt_color(expectText, sizeof(expectText), expect);
		fmt_color(gotText, sizeof(gotText), got);
		fGrab.Raw(x, y, raw, sizeof(raw));
		logf("  %s pixel (%ld,%ld) screen (%g,%g) expected=%s got=%s kind=%s raw=%s",
			name, (long)x, (long)y,
			fGrab.Origin().x + x, fGrab.Origin().y + y,
			expectText, gotText, kind_of(got, fBarcodeWidth), raw);
	}

	// True when every pixel in rect is `expect`. On a miss, fMissX/fMissY
	// point at the first one.
	bool RegionIs(BRect rect, rgb_color expect)
	{
		int32 left = (int32)rect.left;
		int32 top = (int32)rect.top;
		int32 right = (int32)rect.right;
		int32 bottom = (int32)rect.bottom;
		for (int32 y = top; y <= bottom; y++) {
			for (int32 x = left; x <= right; x++) {
				if (!same_rgb(fGrab.At(x, y), expect)) {
					fMissX = x;
					fMissY = y;
					return false;
				}
			}
		}
		return true;
	}

	// The client frame updates before the server paints. Keep reading until
	// the newly covered pixels show the new color, so a ghost check is not
	// looking at the previous frame.
	bool WaitUntil(const char* name, BRect rect, rgb_color expect)
	{
		for (int32 attempt = 0; attempt < 8; attempt++) {
			if (!Refresh(name))
				return false;
			if (RegionIs(rect, expect)) {
				if (attempt > 0)
					logf("  %s paint landed on retry %ld", name, (long)attempt);
				return true;
			}
			snooze(3000);
		}
		Describe(name, fMissX, fMissY, expect);
		log_line("  new pixels were not painted");
		return false;
	}

	int32 CountColorOutside(BRect limit, BRect hole, rgb_color color,
		int32* firstX, int32* firstY, int32* minX, int32* maxX)
	{
		int32 count = 0;
		*firstX = -1;
		*firstY = -1;
		*minX = 0;
		*maxX = -1;
		int32 left = (int32)limit.left;
		int32 top = (int32)limit.top;
		int32 right = (int32)limit.right;
		int32 bottom = (int32)limit.bottom;
		for (int32 y = top; y <= bottom; y++) {
			for (int32 x = left; x <= right; x++) {
				if (hole.Contains(BPoint(x, y)))
					continue;
				if (!same_rgb(fGrab.At(x, y), color))
					continue;
				if (count == 0) {
					*firstX = x;
					*firstY = y;
					*minX = x;
				}
				*maxX = x;
				if (x < *minX)
					*minX = x;
				count++;
			}
		}
		return count;
	}

	int32 CountBarcode(BRect limit, int32* firstX, int32* firstY)
	{
		int32 count = 0;
		*firstX = -1;
		*firstY = -1;
		int32 left = (int32)limit.left;
		int32 top = (int32)limit.top;
		int32 right = (int32)limit.right;
		int32 bottom = (int32)limit.bottom;
		for (int32 y = top; y <= bottom; y++) {
			for (int32 x = left; x <= right; x++) {
				if (!is_barcode(fGrab.At(x, y), fBarcodeWidth))
					continue;
				if (count == 0) {
					*firstX = x;
					*firstY = y;
				}
				count++;
			}
		}
		return count;
	}

	void Remove(BView* view)
	{
		if (view != NULL && view->RemoveSelf())
			delete view;
	}

	bool ControlReadback()
	{
		if (!Refresh("control"))
			return false;

		BPoint origin = fGrab.Origin();
		logf("window screen origin (%g,%g) size %ldx%ld",
			origin.x, origin.y, (long)fGrab.Width(), (long)fGrab.Height());

		for (int32 attempt = 0; attempt < 40 && !same_rgb(fGrab.At(2, 2), kParent);
				attempt++) {
			snooze(5000);
			if (!Refresh("control"))
				return false;
		}

		rgb_color got = fGrab.At(2, 2);
		if (!same_rgb(got, kParent)) {
			Describe("control-parent", 2, 2, kParent);
			log_line("readback does not see the probe window; later cases would lie");
			gFail++;
			return false;
		}

		int32 barY = (int32)fBarcode->Frame().top + 2;
		int32 barX = 4;
		rgb_color bar = fGrab.At(barX, barY);
		if (!is_barcode(bar, fBarcodeWidth)) {
			Describe("control-barcode", barX, barY, barcode_color(barX));
			gFail++;
			return false;
		}

		log_line("PASS control readback");
		gPass++;
		return true;
	}

	// Slide a solid block one pixel at a time. The column it leaves must
	// become the parent color. `transparent` is the scrollbar case: the
	// view color is not filled by the server, Draw() paints the pixels.
	// A drag sends many moves before the client paints. Read once, at the end.
	void BurstSlide()
	{
		const char* name = "burst-slide";
		Solid* block = new Solid(BRect(20, 20, 39, 160), name, B_FOLLOW_NONE,
			0, kChild, true);
		fRoot->AddChild(block);
		if (!WaitUntil(name, block->Frame(), kChild)) {
			Fail(name);
			Remove(block);
			return;
		}

		float start = block->Frame().left;
		for (int32 step = 0; step < 48; step++)
			block->MoveBy(1, 0);

		BRect lead(block->Frame().right, block->Frame().top,
			block->Frame().right, block->Frame().bottom);
		if (!WaitUntil(name, lead, kChild)) {
			Fail(name);
			Remove(block);
			return;
		}
		BRect trail(start, block->Frame().top, block->Frame().left - 1,
			block->Frame().bottom);
		if (!RegionIs(trail, kParent)) {
			Describe(name, fMissX, fMissY, kParent);
			logf("  trail x=%g..%g still holds the block", start,
				block->Frame().left - 1);
			Fail(name);
			Remove(block);
			return;
		}
		Pass(name);
		Remove(block);
	}

	void BurstFollow()
	{
		const char* name = "burst-follow";
		Solid* pane = new Solid(BRect(8, 8, 187, 187), name, B_FOLLOW_NONE,
			0, kParent, false);
		fRoot->AddChild(pane);
		BRect paneBounds = pane->Bounds();
		Solid* bar = new Solid(
			BRect(paneBounds.right - 11, 0, paneBounds.right, paneBounds.bottom),
			"bar", B_FOLLOW_RIGHT | B_FOLLOW_TOP_BOTTOM, 0, kBar, true);
		pane->AddChild(bar);
		BRect barInRoot = bar->Frame();
		barInRoot.OffsetBy(pane->Frame().left, pane->Frame().top);
		if (!WaitUntil(name, barInRoot, kBar)) {
			Fail(name);
			Remove(pane);
			return;
		}

		float start = barInRoot.left;
		for (int32 step = 0; step < 36; step++)
			pane->ResizeTo(pane->Frame().Width() + 4, pane->Frame().Height());

		barInRoot = bar->Frame();
		barInRoot.OffsetBy(pane->Frame().left, pane->Frame().top);
		BRect lead(barInRoot.right, barInRoot.top, barInRoot.right,
			barInRoot.bottom);
		if (!WaitUntil(name, lead, kBar)) {
			Fail(name);
			Remove(pane);
			return;
		}
		int32 ghosts = CountColorOutside(pane->Frame(), barInRoot, kBar,
			&fHitX, &fHitY, &fMinX, &fMaxX);
		BRect trail(start, barInRoot.top, barInRoot.left - 1, barInRoot.bottom);
		bool trailOk = RegionIs(trail, kParent) || RegionIs(trail, kList);
		if (ghosts != 0 || !trailOk || !RegionIs(barInRoot, kBar)) {
			logf("  ghosts=%ld x=%ld..%ld first (%ld,%ld) trail from %g",
				(long)ghosts, (long)fMinX, (long)fMaxX, (long)fHitX,
				(long)fHitY, start);
			if (!RegionIs(barInRoot, kBar))
				Describe(name, fMissX, fMissY, kBar);
			Fail(name);
			Remove(pane);
			return;
		}
		Pass(name);
		Remove(pane);
	}

	void Slide(const char* name, bool transparent, uint32 extraFlags)
	{
		Solid* block = new Solid(BRect(20, 20, 69, 99), name, B_FOLLOW_NONE,
			extraFlags, kChild, transparent);
		fRoot->AddChild(block);
		BRect first = block->Frame();
		if (!WaitUntil(name, first, kChild)) {
			Fail(name);
			Remove(block);
			return;
		}

		const int32 steps = 40;
		for (int32 step = 1; step <= steps; step++) {
			float oldLeft = block->Frame().left;
			block->MoveBy(1, 0);
			BRect lead(block->Frame().right, block->Frame().top,
				block->Frame().right, block->Frame().bottom);
			if (!WaitUntil(name, lead, kChild)) {
				logf("  step %ld/%ld new edge x=%g", (long)step, (long)steps,
					block->Frame().right);
				Fail(name);
				Remove(block);
				return;
			}
			BRect vacated(oldLeft, block->Frame().top, oldLeft,
				block->Frame().bottom);
			if (!RegionIs(vacated, kParent)) {
				Describe(name, fMissX, fMissY, kParent);
				logf("  step %ld/%ld ghost vacated x=%g", (long)step,
					(long)steps, oldLeft);
				Fail(name);
				Remove(block);
				return;
			}
		}
		Pass(name);
		Remove(block);
	}

	// Parent grows to the right. A transparent bar follows the right edge,
	// the way a scrollbar does. Green pixels left of the bar are ghosts.
	void FollowBar(const char* name, int32 stepWidth, int32 steps,
		uint32 barFlags, uint32 parentFlags)
	{
		Solid* pane = new Solid(BRect(8, 8, 227, 187), name, B_FOLLOW_NONE,
			parentFlags, kParent, false);
		fRoot->AddChild(pane);

		BRect paneBounds = pane->Bounds();
		Solid* list = new Solid(
			BRect(0, 0, paneBounds.right - 16, paneBounds.bottom),
			"list", B_FOLLOW_NONE, 0, kList, true);
		pane->AddChild(list);

		Solid* bar = new Solid(
			BRect(paneBounds.right - 13, 0, paneBounds.right, paneBounds.bottom),
			"bar", B_FOLLOW_RIGHT | B_FOLLOW_TOP_BOTTOM, barFlags, kBar, true);
		pane->AddChild(bar);

		if (!Refresh(name)) {
			Remove(pane);
			return;
		}

		BRect work = pane->Frame();
		work.bottom = work.top + pane->Bounds().bottom;
		// The barcode lives below this pane. A copy of it into the pane is
		// the "irc.elric.net" symptom.
		int32 copies = CountBarcode(work, &fHitX, &fHitY);
		if (copies != 0) {
			logf("  barcode already inside the pane, %ld hits first (%ld,%ld)",
				(long)copies, (long)fHitX, (long)fHitY);
			Fail(name);
			Remove(pane);
			return;
		}

		for (int32 step = 1; step <= steps; step++) {
			float oldLeft = bar->Frame().left;
			float width = pane->Frame().Width() + stepWidth;
			float height = pane->Frame().Height();
			pane->ResizeTo(width, height);

			BRect barInRoot = bar->Frame();
			barInRoot.OffsetBy(pane->Frame().left, pane->Frame().top);
			BRect lead(barInRoot.right, barInRoot.top, barInRoot.right,
				barInRoot.bottom);
			if (!WaitUntil(name, lead, kBar)) {
				logf("  step %ld/%ld bar right edge x=%g was not painted (left %g -> %g)",
					(long)step, (long)steps, barInRoot.right, oldLeft,
					bar->Frame().left);
				Fail(name);
				Remove(pane);
				return;
			}

			int32 ghosts = CountColorOutside(pane->Frame(), barInRoot, kBar,
				&fHitX, &fHitY, &fMinX, &fMaxX);
			int32 barcodeHits = CountBarcode(pane->Frame(), &fBarX, &fBarY);
			bool barOk = RegionIs(barInRoot, kBar);
			if (ghosts != 0 || barcodeHits != 0 || !barOk) {
				if (!barOk)
					Describe(name, fMissX, fMissY, kBar);
				logf("  step %ld/%ld delta=%ld ghosts=%ld x=%ld..%ld first (%ld,%ld)",
					(long)step, (long)steps, (long)stepWidth, (long)ghosts,
					(long)fMinX, (long)fMaxX, (long)fHitX, (long)fHitY);
				logf("  bar frame left was %g now %g", oldLeft, bar->Frame().left);
				if (barcodeHits != 0) {
					Describe(name, fBarX, fBarY, kParent);
					logf("  barcode copies=%ld", (long)barcodeHits);
				}
				Fail(name);
				Remove(pane);
				return;
			}
		}
		Pass(name);
		Remove(pane);
	}

	void GrowTransparent(const char* name, uint32 flags)
	{
		Solid* block = new Solid(BRect(16, 16, 55, 75), name, B_FOLLOW_NONE,
			flags, kChild, true);
		fRoot->AddChild(block);
		const int32 steps = 40;
		for (int32 step = 1; step <= steps; step++) {
			float width = block->Frame().Width() + 1;
			block->ResizeTo(width, block->Frame().Height());
			BRect lead(block->Frame().right, block->Frame().top,
				block->Frame().right, block->Frame().bottom);
			if (!WaitUntil(name, lead, kChild)) {
				logf("  step %ld/%ld new edge was not painted, width=%g",
					(long)step, (long)steps, width);
				Fail(name);
				Remove(block);
				return;
			}
			if (!RegionIs(block->Frame(), kChild)) {
				Describe(name, fMissX, fMissY, kChild);
				logf("  step %ld/%ld hole inside the grown block, width=%g",
					(long)step, (long)steps, width);
				Fail(name);
				Remove(block);
				return;
			}
		}
		// The ring just outside the grown block stays the parent color.
		BRect outside = block->Frame();
		outside.InsetBy(-2, -2);
		BRect frame = block->Frame();
		int32 leaks = CountColorOutside(outside, frame, kChild,
			&fHitX, &fHitY, &fMinX, &fMaxX);
		if (leaks != 0) {
			logf("  child color outside the block, %ld pixels first (%ld,%ld)",
				(long)leaks, (long)fHitX, (long)fHitY);
			Fail(name);
			Remove(block);
			return;
		}
		Pass(name);
		Remove(block);
	}

	void SlideOverBarcode(const char* name, bool transparent)
	{
		float top = fBarcode->Frame().top - 36;
		Solid* block = new Solid(BRect(30, top, 90, top + 24), name,
			B_FOLLOW_NONE, 0, kChild, transparent);
		fRoot->AddChild(block);

		for (int32 step = 1; step <= 20; step++) {
			float oldTop = block->Frame().top;
			block->MoveBy(0, 1);
			BRect lead(block->Frame().left, block->Frame().bottom,
				block->Frame().right, block->Frame().bottom);
			if (!WaitUntil(name, lead, kChild)) {
				logf("  step %ld down, new edge y=%g was not painted",
					(long)step, block->Frame().bottom);
				Fail(name);
				Remove(block);
				return;
			}
			BRect vacated(block->Frame().left, oldTop, block->Frame().right,
				oldTop);
			if (!RegionIs(vacated, kParent)) {
				Describe(name, fMissX, fMissY, kParent);
				logf("  step %ld down, ghost vacated y=%g", (long)step, oldTop);
				Fail(name);
				Remove(block);
				return;
			}
		}
		for (int32 step = 1; step <= 20; step++) {
			float oldBottom = block->Frame().bottom;
			block->MoveBy(0, -1);
			BRect lead(block->Frame().left, block->Frame().top,
				block->Frame().right, block->Frame().top);
			if (!WaitUntil(name, lead, kChild)) {
				logf("  step %ld up, new edge y=%g was not painted",
					(long)step, block->Frame().top);
				Fail(name);
				Remove(block);
				return;
			}
			BRect vacated(block->Frame().left, oldBottom, block->Frame().right,
				oldBottom);
			int32 vx = (int32)vacated.left;
			int32 vy = (int32)vacated.top;
			rgb_color got = fGrab.At(vx, vy);
			bool vacatedOk = same_rgb(got, kParent) || is_barcode(got, fBarcodeWidth);
			if (!vacatedOk) {
				Describe(name, vx, vy, kParent);
				logf("  step %ld up, ghost vacated y=%g", (long)step, oldBottom);
				Fail(name);
				Remove(block);
				return;
			}
		}

		int32 x = (int32)fBarcode->Frame().left + 3;
		int32 y = (int32)fBarcode->Frame().top + 2;
		if (!is_barcode(fGrab.At(x, y), fBarcodeWidth)) {
			Describe(name, x, y, barcode_color(x));
			log_line("  barcode was not restored after the block moved off it");
			Fail(name);
			Remove(block);
			return;
		}
		Pass(name);
		Remove(block);
	}

	struct Sample {
		uint8 red;
		uint8 green;
	};

	void Snapshot(int32 originX, int32 originY, int32 width, int32 height,
		Sample* out)
	{
		for (int32 y = 0; y < height; y++) {
			for (int32 x = 0; x < width; x++) {
				rgb_color pixel = fGrab.At(originX + x, originY + y);
				out[y * width + x].red = pixel.red;
				out[y * width + x].green = pixel.green;
			}
		}
	}

	// ScrollBy(dx, dy) copies so the pixel now at (x, y) came from (x+dx, y+dy).
	bool ShiftLanded(const char* name, int32 originX, int32 originY,
		int32 width, int32 height, const Sample* before, int32 dx, int32 dy,
		BRect viewLimit = BRect())
	{
		int32 x0;
		int32 y0;
		int32 x1;
		int32 y1;
		if (viewLimit.IsValid()) {
			x0 = (int32)viewLimit.left;
			y0 = (int32)viewLimit.top;
			x1 = (int32)viewLimit.right;
			y1 = (int32)viewLimit.bottom;
		} else {
			int32 marginX = abs(dx) + 2;
			int32 marginY = abs(dy) + 2;
			if (marginX * 2 >= width || marginY * 2 >= height) {
				logf("  %s no interior left to compare", name);
				return true;
			}
			x0 = marginX;
			y0 = marginY;
			x1 = width - marginX - 1;
			y1 = height - marginY - 1;
		}

		int32 matched = 0;
		int32 samples = 0;
		int32 missX = -1;
		int32 missY = -1;
		for (int32 y = y0; y <= y1; y++) {
			for (int32 x = x0; x <= x1; x++) {
				int32 srcX = x + dx;
				int32 srcY = y + dy;
				if (srcX < 0 || srcY < 0 || srcX >= width || srcY >= height)
					continue;
				samples++;
				rgb_color got = fGrab.At(originX + x, originY + y);
				const Sample& src = before[srcY * width + srcX];
				if (got.red == src.red && got.green == src.green)
					matched++;
				else if (missX < 0) {
					missX = x;
					missY = y;
				}
			}
		}

		bool copied = samples > 0 && matched * 100 >= samples * 98;
		logf("  %s matched %ld/%ld", name, (long)matched, (long)samples);
		if (!copied && missX >= 0) {
			rgb_color got = fGrab.At(originX + missX, originY + missY);
			const Sample& src = before[(missY + dy) * width + (missX + dx)];
			logf("  first miss local (%ld,%ld) got r=%u g=%u source (%ld,%ld) r=%u g=%u",
				(long)missX, (long)missY, got.red, got.green,
				(long)(missX + dx), (long)(missY + dy), src.red, src.green);
		}
		return copied;
	}

	void ScrollCases()
	{
		Gradient* gradient = new Gradient(BRect(24, 24, 183, 123));
		fRoot->AddChild(gradient);
		if (!Refresh("scroll-setup")) {
			Remove(gradient);
			return;
		}

		const int32 width = gradient->Bounds().IntegerWidth() + 1;
		const int32 height = gradient->Bounds().IntegerHeight() + 1;
		const int32 originX = (int32)gradient->Frame().left;
		const int32 originY = (int32)gradient->Frame().top;
		rgb_color origin = fGrab.At(originX, originY);
		if (origin.red != 0 || origin.green != 0 || origin.blue != 90) {
			Describe("scroll-setup", originX, originY, kGradMark);
			log_line("  pattern pixel was not red=x green=y");
			Fail("scroll-setup");
			Remove(gradient);
			return;
		}

		Sample* before = new Sample[width * height];
		Snapshot(originX, originY, width, height, before);

		const int32 shifts[][2] = {
			{1, 0}, {-1, 0}, {0, 1}, {0, -1},
			{17, 0}, {-23, 0}, {0, 19}, {0, -29},
			{7, -13}, {-11, 9}, {40, 20}, {-30, -24}
		};
		const int32 count = (int32)(sizeof(shifts) / sizeof(shifts[0]));
		bool ok = true;
		for (int32 i = 0; i < count; i++) {
			int32 dx = shifts[i][0];
			int32 dy = shifts[i][1];
			gradient->ScrollBy(dx, dy);
			char name[64];
			snprintf(name, sizeof(name), "scroll %ld,%ld", (long)dx, (long)dy);
			if (!Refresh(name)) {
				ok = false;
				break;
			}
			if (!ShiftLanded(name, originX, originY, width, height, before,
					dx, dy)) {
				Fail(name);
				ok = false;
				break;
			}
			Snapshot(originX, originY, width, height, before);
		}
		delete[] before;
		if (ok)
			Pass("scroll");
		Remove(gradient);
	}

	void CopyBitsCases()
	{
		Gradient* gradient = new Gradient(BRect(24, 24, 223, 143));
		fRoot->AddChild(gradient);
		if (!Refresh("copybits-setup")) {
			Remove(gradient);
			return;
		}

		BRect bounds = gradient->Bounds();
		const int32 width = bounds.IntegerWidth() + 1;
		const int32 height = bounds.IntegerHeight() + 1;
		const int32 originX = (int32)gradient->Frame().left;
		const int32 originY = (int32)gradient->Frame().top;
		Sample* before = new Sample[width * height];
		Snapshot(originX, originY, width, height, before);

		// Overlapping one-pixel copies, a horizontal jump, then a long jump up.
		const BRect sources[] = {
			BRect(0, 10, bounds.right, bounds.bottom - 10),
			BRect(0, 10, bounds.right, bounds.bottom - 10),
			BRect(1, 0, bounds.right, bounds.bottom),
			BRect(20, 0, bounds.right, bounds.bottom),
			BRect(0, 40, bounds.right, 56)
		};
		const BRect dests[] = {
			BRect(0, 9, bounds.right, bounds.bottom - 11),
			BRect(0, 11, bounds.right, bounds.bottom - 9),
			BRect(0, 0, bounds.right - 1, bounds.bottom),
			BRect(0, 0, bounds.right - 20, bounds.bottom),
			BRect(0, 4, bounds.right, 20)
		};
		const int32 count = 5;
		bool ok = true;
		for (int32 i = 0; i < count; i++) {
			int32 dx = (int32)(dests[i].left - sources[i].left);
			int32 dy = (int32)(dests[i].top - sources[i].top);
			gradient->CopyBits(sources[i], dests[i]);
			char name[64];
			snprintf(name, sizeof(name), "copybits %ld,%ld", (long)dx, (long)dy);
			if (!Refresh(name)) {
				ok = false;
				break;
			}
			// CopyBits moves bits by (dx, dy), so this pixel came from -dx, -dy.
			// Sample the destination only. The rest of the view is not copied.
			BRect interior = dests[i].InsetByCopy(2, 2);
			if (!ShiftLanded(name, originX, originY, width, height, before,
					-dx, -dy, interior)) {
				Fail(name);
				ok = false;
				break;
			}
			Snapshot(originX, originY, width, height, before);
		}
		delete[] before;

		if (ok) {
			gradient->Invalidate();
			int32 top = (int32)gradient->Frame().top;
			int32 left = (int32)gradient->Frame().left;
			rgb_color expect = {3, 2, 90, 255};
			BRect pixel(left + 3, top + 2, left + 3, top + 2);
			if (!WaitUntil("copybits-invalidate", pixel, expect)) {
				log_line("  invalidate did not repaint over the copied bits");
				Fail("copybits-invalidate");
				ok = false;
			}
		}
		if (ok)
			Pass("copybits");
		Remove(gradient);
	}

	void WindowResize()
	{
		float width = Frame().Width();
		float height = Frame().Height();
		Solid* bar = new Solid(BRect(Bounds().right - 13, 8, Bounds().right, 180),
			"window-bar", B_FOLLOW_RIGHT | B_FOLLOW_TOP_BOTTOM, 0, kBar, true);
		fRoot->AddChild(bar);
		bool ok = true;
		for (int32 step = 1; step <= 20; step++) {
			ResizeTo(width + step, height);
			if (Frame().Width() + 0.5 < width + step) {
				logf("  ResizeTo did not grow the window (width %g)", Frame().Width());
				Fail("window-resize");
				ok = false;
				break;
			}
			BRect barFrame = bar->Frame();
			BRect lead(barFrame.right, barFrame.top, barFrame.right, barFrame.bottom);
			if (!WaitUntil("window-resize", lead, kBar)) {
				logf("  step %ld bar right edge was not painted", (long)step);
				Fail("window-resize");
				ok = false;
				break;
			}
			int32 ghosts = CountColorOutside(
				BRect(0, 8, Bounds().right, 180), barFrame, kBar,
				&fHitX, &fHitY, &fMinX, &fMaxX);
			if (ghosts != 0 || !RegionIs(barFrame, kBar)) {
				if (!RegionIs(barFrame, kBar))
					Describe("window-resize", fMissX, fMissY, kBar);
				logf("  step %ld ghosts=%ld x=%ld..%ld first (%ld,%ld)",
					(long)step, (long)ghosts, (long)fMinX, (long)fMaxX,
					(long)fHitX, (long)fHitY);
				Fail("window-resize");
				ok = false;
				break;
			}
		}
		ResizeTo(width, height);
		Settle();
		if (ok)
			Pass("window-resize");
		Remove(bar);
	}

	void RunProbe()
	{
		log_line("paint-fault-probe");
		Settle();
		if (!ControlReadback()) {
			logf("summary pass=%d fail=%d", gPass, gFail);
			return;
		}

		BurstSlide();
		BurstFollow();

		Slide("opaque-slide-1px", false, 0);
		Slide("transparent-slide-1px", true, 0);
		Slide("transparent-flag-slide-1px", true, B_TRANSPARENT_BACKGROUND);

		FollowBar("follow-bar-1px", 1, 80, 0, 0);
		FollowBar("follow-bar-width-step", 14, 8, 0, 0);
		FollowBar("follow-bar-full-update", 1, 40, B_FULL_UPDATE_ON_RESIZE,
			B_FULL_UPDATE_ON_RESIZE);

		GrowTransparent("grow-transparent", 0);
		GrowTransparent("grow-transparent-full-update", B_FULL_UPDATE_ON_RESIZE);

		SlideOverBarcode("slide-over-barcode", false);
		SlideOverBarcode("slide-over-barcode-transparent", true);

		ScrollCases();
		CopyBitsCases();
		WindowResize();

		// One more read of the barcode after everything else has moved.
		if (Refresh("barcode-after")) {
			int32 x = 5;
			int32 y = (int32)fBarcode->Frame().top + 3;
			if (is_barcode(fGrab.At(x, y), fBarcodeWidth))
				Pass("barcode-after");
			else {
				Describe("barcode-after", x, y, barcode_color(x));
				Fail("barcode-after");
			}
		}

		logf("summary pass=%d fail=%d", gPass, gFail);
	}

	Solid* fRoot;
	Barcode* fBarcode;
	int32 fBarcodeWidth;
	Grab fGrab;
	int32 fHitX;
	int32 fHitY;
	int32 fMinX;
	int32 fMaxX;
	int32 fBarX;
	int32 fBarY;
	int32 fMissX;
	int32 fMissY;
};


class ProbeApp : public BApplication {
public:
	ProbeApp()
		:
		BApplication("application/x-vnd.kanso-paint-fault")
	{
	}

	void ReadyToRun() override
	{
		fWindow = new ProbeWindow();
		fWindow->Show();
	}

private:
	ProbeWindow* fWindow;
};


int
main()
{
	setvbuf(stdout, NULL, _IOLBF, 0);
	gLog = fopen("/tmp/paint-fault.log", "w");
	thread_id watch = spawn_thread(watchdog, "paint-fault-watch",
		B_NORMAL_PRIORITY, NULL);
	if (watch >= 0)
		resume_thread(watch);

	ProbeApp app;
	app.Run();

	if (gLog != NULL)
		fclose(gLog);
	return gFail == 0 ? 0 : 1;
}
