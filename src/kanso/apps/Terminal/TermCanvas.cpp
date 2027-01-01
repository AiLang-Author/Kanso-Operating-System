#include "TermCanvas.h"

#include <Bitmap.h>
#include <Region.h>
#include <View.h>

#include <algorithm>
#include <math.h>
#include <string.h>
#include <utility>


// A program can print any number of different symbols.
static const size_t kWidthLimit = 8192;


static void
AppendUtf8(BString* out, uint32 cp)
{
	char buf[4];
	int length;
	if (cp == 0 || cp > 0x10FFFF) {
		buf[0] = ' ';
		length = 1;
	} else if (cp < 0x80) {
		buf[0] = (char)cp;
		length = 1;
	} else if (cp < 0x800) {
		buf[0] = (char)(0xC0 | (cp >> 6));
		buf[1] = (char)(0x80 | (cp & 0x3F));
		length = 2;
	} else if (cp < 0x10000) {
		buf[0] = (char)(0xE0 | (cp >> 12));
		buf[1] = (char)(0x80 | ((cp >> 6) & 0x3F));
		buf[2] = (char)(0x80 | (cp & 0x3F));
		length = 3;
	} else {
		buf[0] = (char)(0xF0 | (cp >> 18));
		buf[1] = (char)(0x80 | ((cp >> 12) & 0x3F));
		buf[2] = (char)(0x80 | ((cp >> 6) & 0x3F));
		buf[3] = (char)(0x80 | (cp & 0x3F));
		length = 4;
	}
	out->Append(buf, length);
}


static bool
SameStyle(const TermGlyph& a, const TermGlyph& b)
{
	return a.fg == b.fg && a.bg == b.bg && a.face == b.face
		&& a.underline == b.underline && a.flags == b.flags;
}


//	#pragma mark - TermFrame


TermFrame::TermFrame()
	:
	rows(0),
	cols(0),
	width(0),
	height(0),
	cellWidth(1),
	cellHeight(1),
	ascent(1),
	fontSize(12)
{
	memset(&fg, 0, sizeof(fg));
	memset(&bg, 0, sizeof(bg));
}


void
TermFrame::SetGrid(int newRows, int newCols)
{
	rows = newRows;
	cols = newCols;
	TermGlyph empty;
	memset(&empty, 0, sizeof(empty));
	empty.fg = fg;
	empty.bg = bg;
	empty.face = B_REGULAR_FACE;
	empty.width = 1;
	cells.assign((size_t)rows * cols, empty);
}


bool
TermFrame::SameLayout(const TermFrame& other) const
{
	return rows == other.rows && cols == other.cols && width == other.width
		&& height == other.height && cellWidth == other.cellWidth
		&& cellHeight == other.cellHeight && fontSize == other.fontSize
		&& bg == other.bg;
}


//	#pragma mark - TermPainter


TermPainter::TermPainter()
	:
	fFontSize(0),
	fFace(B_REGULAR_FACE)
{
}


void
TermPainter::Begin(BView* view, const TermFrame& frame)
{
	if (fFontSize != frame.fontSize) {
		fFontSize = frame.fontSize;
		fWidths.clear();
		fFonts.clear();
	}
	fFace = B_REGULAR_FACE;
	view->SetFont(&_FontFor(fFace));
}


// Choosing a face waits for app_server, twice. Setting a font that is already
// complete does not.
const BFont&
TermPainter::_FontFor(uint16 face)
{
	auto found = fFonts.find(face);
	if (found != fFonts.end())
		return found->second;
	BFont font(be_fixed_font);
	font.SetSize(fFontSize);
	font.SetFace(face);
	return fFonts.emplace(face, font).first->second;
}


float
TermPainter::_WidthOf(const BString& text, uint16 face)
{
	std::string key(text.String(), (size_t)text.Length());
	key += (char)(face & 0xff);
	auto found = fWidths.find(key);
	if (found != fWidths.end())
		return found->second;
	if (fWidths.size() >= kWidthLimit)
		fWidths.clear();
	float width = _FontFor(face).StringWidth(text.String());
	fWidths[key] = width;
	return width;
}


// Cells with the same style join into one run: one fill and one DrawString.
// A symbol joins only when it is exactly as wide as its cell. Others, from a
// fallback font, draw on their own at their own column, so they cannot shift
// the rest of the row.
void
TermPainter::DrawRow(BView* view, const TermFrame& frame, int row)
{
	// Nothing reaches into the next row, so a row that is drawn alone looks
	// the same as one drawn with the whole screen.
	float top = row * frame.cellHeight;
	BRegion clip(BRect(0, top, ceilf(frame.cols * frame.cellWidth) - 1,
		top + frame.cellHeight - 1));
	view->ConstrainClippingRegion(&clip);

	const TermGlyph* cells = frame.Row(row);
	Run run;
	run.cols = 0;
	for (int col = 0; col < frame.cols;) {
		const TermGlyph& cell = cells[col];
		if (cell.width == 0) {
			// The right half of a wide character: its left half drew it.
			col++;
			continue;
		}
		uint32 cp = cell.chars[0];
		bool plain = cell.width == 1 && cell.chars[1] == 0
			&& (cp == 0 || (cp >= 0x20 && cp < 0x7f));
		BString symbol;
		float width = 0;
		bool joins = plain;
		if (!plain) {
			for (int i = 0; i < VTERM_MAX_CHARS_PER_CELL && cell.chars[i] != 0;
					i++)
				AppendUtf8(&symbol, cell.chars[i]);
			width = _WidthOf(symbol, cell.face);
			joins = cell.width == 1 && cell.chars[1] == 0
				&& fabsf(width - frame.cellWidth) < 0.001f;
		}

		if (run.cols > 0 && (!joins || !SameStyle(cell, *run.style))) {
			_DrawRun(view, frame, row, run);
			run.cols = 0;
		}
		if (run.cols == 0) {
			run.col = col;
			run.style = &cell;
			run.text = "";
			run.blank = true;
			run.width = 0;
		}
		if (plain) {
			char ch = cp == 0 ? ' ' : (char)cp;
			run.text.Append(ch, 1);
			if (ch != ' ')
				run.blank = false;
		} else {
			run.text.Append(symbol);
			run.blank = false;
		}
		run.cols += cell.width;
		if (!joins) {
			run.width = width;
			_DrawRun(view, frame, row, run);
			run.cols = 0;
		}
		col += cell.width;
	}
	if (run.cols > 0)
		_DrawRun(view, frame, row, run);

	// The underline and bar cursors. The block cursor is a cell with its
	// colours swapped.
	for (int col = 0; col < frame.cols; col++) {
		uint8 flags = cells[col].flags;
		if ((flags & (TermGlyph::kCursorUnderline | TermGlyph::kCursorBar)) == 0)
			continue;
		float x = col * frame.cellWidth;
		view->SetHighColor(frame.fg);
		if ((flags & TermGlyph::kCursorUnderline) != 0) {
			float base = top + frame.cellHeight - 2;
			view->StrokeLine(BPoint(x, base),
				BPoint(x + frame.cellWidth - 1, base));
		} else
			view->FillRect(BRect(x, top, x + 1, top + frame.cellHeight - 1));
	}
	view->ConstrainClippingRegion(NULL);
}


void
TermPainter::_DrawRun(BView* view, const TermFrame& frame, int row,
	const Run& run)
{
	const TermGlyph& style = *run.style;
	float x = run.col * frame.cellWidth;
	float y = row * frame.cellHeight;
	float right = x + run.cols * frame.cellWidth - 1;
	view->SetLowColor(style.bg);
	view->FillRect(BRect(x, y, right, y + frame.cellHeight - 1), B_SOLID_LOW);
	view->SetHighColor(style.fg);
	if (!run.blank && (style.flags & TermGlyph::kConceal) == 0) {
		if (style.face != fFace) {
			view->SetFont(&_FontFor(style.face));
			fFace = style.face;
		}
		// A symbol from a fallback font can be wider than its cells, and the
		// next cell would paint over the rest. Draw it smaller so it fits.
		float baseline = y + frame.ascent;
		float room = run.cols * frame.cellWidth;
		if (run.width > room + 0.5f) {
			float size = std::max(1.0f,
				floorf(fFontSize * room / run.width * 4) / 4);
			// Keep the smaller symbol in the middle of the line.
			baseline -= floorf(frame.ascent * (1 - size / fFontSize) / 2);
			BFont font;
			font.SetSize(size);
			view->SetFont(&font, B_FONT_SIZE);
			view->DrawString(run.text.String(), BPoint(x, baseline));
			font.SetSize(fFontSize);
			view->SetFont(&font, B_FONT_SIZE);
		} else
			view->DrawString(run.text.String(), BPoint(x, baseline));
	}
	if (style.underline != 0) {
		float base = y + frame.cellHeight - 2;
		view->StrokeLine(BPoint(x, base), BPoint(right, base));
		if (style.underline == VTERM_UNDERLINE_DOUBLE)
			view->StrokeLine(BPoint(x, base - 2), BPoint(right, base - 2));
	}
	if ((style.flags & TermGlyph::kStrike) != 0) {
		float mid = y + frame.cellHeight / 2;
		view->StrokeLine(BPoint(x, mid), BPoint(right, mid));
	}
}


//	#pragma mark - TermCanvas


// 0 for a row with nothing on it, which must not count as a match.
static uint64
RowHash(const TermFrame& frame, int row)
{
	const TermGlyph* cells = frame.Row(row);
	uint64 hash = 14695981039346656037ULL;
	bool empty = true;
	for (int col = 0; col < frame.cols; col++) {
		const TermGlyph& cell = cells[col];
		if ((cell.chars[0] != 0 && cell.chars[0] != ' ') || cell.bg != frame.bg)
			empty = false;
		uint32 words[sizeof(TermGlyph) / sizeof(uint32)];
		memcpy(words, &cell, sizeof(words));
		for (uint32 word : words)
			hash = (hash ^ word) * 1099511628211ULL;
	}
	return empty ? 0 : (hash | 1);
}


TermCanvas::TermCanvas()
	:
	fFront(NULL),
	fBack(NULL),
	fFrontView(NULL),
	fBackView(NULL),
	fRowsDrawn(0)
{
}


TermCanvas::~TermCanvas()
{
	// The bitmaps own their views.
	delete fFront;
	delete fBack;
}


// How many rows the text moved up. Programs that fill the screen scroll it
// themselves, so this looks at the rows and not at what the shell did.
int
TermCanvas::_FindShift(const TermFrame& from, const std::vector<uint64>& fromHash,
	const TermFrame& to, const std::vector<uint64>& toHash)
{
	int best = 0;
	int bestCount = 0;
	for (int row = 0; row < to.rows; row++) {
		if (toHash[row] != 0 && toHash[row] == fromHash[row])
			bestCount++;
	}
	// Moving the picture is worth it from a few rows on.
	bestCount += 2;
	for (int shift = 1 - to.rows; shift < to.rows; shift++) {
		if (shift == 0)
			continue;
		int first = std::max(0, -shift);
		int last = std::min(to.rows, from.rows - shift);
		if (last - first <= bestCount)
			continue;
		int count = 0;
		for (int row = first; row < last; row++) {
			if (toHash[row] != 0 && toHash[row] == fromHash[row + shift])
				count++;
		}
		if (count > bestCount) {
			best = shift;
			bestCount = count;
		}
	}
	return best;
}


bool
TermCanvas::Update(TermFrame& frame, BRect* changed)
{
	*changed = BRect();
	fRowsDrawn = 0;
	if (frame.width < 1 || frame.height < 1 || frame.rows < 1 || frame.cols < 1)
		return false;

	std::vector<uint64> hash((size_t)frame.rows);
	for (int row = 0; row < frame.rows; row++)
		hash[row] = RowHash(frame, row);

	BRect bounds(0, 0, frame.width - 1, frame.height - 1);
	bool full = fFront == NULL || !frame.SameLayout(fLast);
	int shift = full ? 0 : _FindShift(fLast, fLastHash, frame, hash);

	std::vector<int> rows;
	for (int row = 0; row < frame.rows; row++) {
		int old = row + shift;
		if (full || old < 0 || old >= frame.rows
			|| memcmp(frame.Row(row), fLast.Row(old),
				sizeof(TermGlyph) * frame.cols) != 0)
			rows.push_back(row);
	}
	if (rows.empty() && shift == 0)
		return true;

	if (fBack == NULL || fBack->Bounds() != bounds) {
		delete fBack;
		fBackView = NULL;
		fBack = new BBitmap(bounds, B_BITMAP_ACCEPTS_VIEWS, B_RGB32);
		if (fBack->InitCheck() != B_OK) {
			delete fBack;
			fBack = NULL;
			return false;
		}
		fBackView = new BView(bounds, "screen", B_FOLLOW_NONE, B_WILL_DRAW);
		fBack->AddChild(fBackView);
		fBehind = bounds;
	}
	if (!fBack->Lock())
		return false;

	BRect grid(0, 0, ceilf(frame.cols * frame.cellWidth) - 1,
		frame.rows * frame.cellHeight - 1);
	if (full) {
		fBackView->SetLowColor(frame.bg);
		fBackView->FillRect(bounds, B_SOLID_LOW);
		*changed = bounds;
	} else {
		// Nobody draws into the front picture, so it is safe to copy from.
		fBackView->SetDrawingMode(B_OP_COPY);
		BRect behind = fBehind & bounds;
		if (behind.IsValid())
			fBackView->DrawBitmap(fFront, behind, behind);
		if (shift != 0) {
			BRect from(grid);
			BRect to(grid);
			float pixels = abs(shift) * frame.cellHeight;
			if (shift > 0) {
				from.top += pixels;
				to.bottom -= pixels;
			} else {
				from.bottom -= pixels;
				to.top += pixels;
			}
			fBackView->DrawBitmap(fFront, from, to);
			*changed = grid;
		}
	}

	fPainter.Begin(fBackView, frame);
	for (int row : rows) {
		fPainter.DrawRow(fBackView, frame, row);
		BRect area(0, row * frame.cellHeight, grid.right,
			(row + 1) * frame.cellHeight - 1);
		*changed = changed->IsValid() ? (*changed | area) : area;
	}
	fBackView->Sync();
	fBack->Unlock();
	fRowsDrawn = (int)rows.size();

	{
		std::lock_guard<std::mutex> flip(fFlip);
		std::swap(fFront, fBack);
		std::swap(fFrontView, fBackView);
	}
	fBehind = *changed;
	std::swap(fLast, frame);
	fLastHash.swap(hash);
	return true;
}


BRect
TermCanvas::Show(BView* view, BRect updateRect)
{
	std::lock_guard<std::mutex> flip(fFlip);
	if (fFront == NULL)
		return BRect();
	BRect rect(floorf(updateRect.left), floorf(updateRect.top),
		ceilf(updateRect.right), ceilf(updateRect.bottom));
	rect = rect & fFront->Bounds();
	if (rect.IsValid()) {
		view->DrawBitmap(fFront, rect, rect);
		// app_server has read the picture when this returns. After that it may
		// become the back one.
		view->Sync();
	}
	return fFront->Bounds();
}
