#ifndef TERM_CANVAS_H
#define TERM_CANVAS_H

#include <Font.h>
#include <GraphicsDefs.h>
#include <Rect.h>
#include <String.h>

#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

#include <vterm.h>

class BBitmap;
class BView;


// One character cell, with every colour, selection and cursor question
// already answered. Cells compare byte by byte, so create them zeroed.
struct TermGlyph {
			enum {
				kStrike				= 0x01,
				kConceal			= 0x02,
				kCursorUnderline	= 0x04,
				kCursorBar			= 0x08
			};

			uint32				chars[VTERM_MAX_CHARS_PER_CELL];
			rgb_color			fg;
			rgb_color			bg;
			uint16				face;
			uint8				underline;
			uint8				flags;
			// 0 for the right half of a wide character.
			uint32				width;
};


// A snapshot of the screen: all that drawing needs, and nothing that the
// shell can still change.
struct TermFrame {
								TermFrame();

			TermGlyph*			Row(int row)
									{ return &cells[(size_t)row * cols]; }
			const TermGlyph*	Row(int row) const
									{ return &cells[(size_t)row * cols]; }
			void				SetGrid(int rows, int cols);
			bool				SameLayout(const TermFrame& other) const;

			int					rows;
			int					cols;
			int					width;
			int					height;
			float				cellWidth;
			float				cellHeight;
			float				ascent;
			float				fontSize;
			rgb_color			fg;
			rgb_color			bg;
			std::vector<TermGlyph> cells;
};


// Draws rows of a frame. Keeps the width of every symbol it has met, because
// asking app_server for one is a round trip. Not for use by two threads.
class TermPainter {
public:
								TermPainter();

			void				Begin(BView* view, const TermFrame& frame);
			void				DrawRow(BView* view, const TermFrame& frame,
									int row);

private:
			struct Run {
				int					col;
				int					cols;
				const TermGlyph*	style;
				BString				text;
				bool				blank;
				float				width;
			};

			const BFont&		_FontFor(uint16 face);
			float				_WidthOf(const BString& text, uint16 face);
			void				_DrawRun(BView* view, const TermFrame& frame,
									int row, const Run& run);

private:
			float				fFontSize;
			uint16				fFace;
			std::unordered_map<std::string, float> fWidths;
			std::unordered_map<uint16, BFont> fFonts;
};


// The finished picture of the screen. One thread updates it, the window
// thread shows it, and neither waits for the other to draw.
class TermCanvas {
public:
								TermCanvas();
								~TermCanvas();

			// Draw what differs from the last frame, and return where that is.
			// Takes the frame's contents.
			bool				Update(TermFrame& frame, BRect* changed);
			// Put the last finished picture into the view. Returns the area it
			// has, which is not valid when there is none yet.
			BRect				Show(BView* view, BRect updateRect);

			// For tests. The draw thread may replace it at any time.
			BBitmap*			Front() const { return fFront; }
			int					RowsDrawn() const { return fRowsDrawn; }

private:
	static	int					_FindShift(const TermFrame& from,
									const std::vector<uint64>& fromHash,
									const TermFrame& to,
									const std::vector<uint64>& toHash);

private:
			TermPainter			fPainter;
			TermFrame			fLast;
			std::vector<uint64>	fLastHash;
			// Held to swap the pictures and while the window copies the front.
			std::mutex			fFlip;
			BBitmap*			fFront;
			BBitmap*			fBack;
			BView*				fFrontView;
			BView*				fBackView;
			// What the back picture missed: the change of the last frame.
			BRect				fBehind;
			int					fRowsDrawn;
};

#endif
