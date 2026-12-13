#ifndef TERM_VIEW_H
#define TERM_VIEW_H

#include <String.h>
#include <View.h>
#include <deque>
#include <vector>
#include <pthread.h>
#include <atomic>

#include <vterm.h>

class BMessageRunner;
class BScrollBar;


// Kanso window chrome around libvterm. VTE is a GTK widget and needs an
// X11 parent, which app_server does not provide.
class TermView : public BView {
public:
								TermView();
	virtual						~TermView();

	virtual	void				AttachedToWindow();
	virtual	void				Draw(BRect updateRect);
	virtual	void				FrameResized(float newWidth, float newHeight);
	virtual	void				KeyDown(const char* bytes, int32 numBytes);
	virtual	void				MouseDown(BPoint where);
	virtual	void				MouseMoved(BPoint where, uint32 transit,
									const BMessage* message);
	virtual	void				MouseUp(BPoint where);
	virtual	void				MessageReceived(BMessage* message);
	virtual	void				WindowActivated(bool active);

			void				SetScrollBar(BScrollBar* bar);
			void				PushBytes(const void* data, size_t length);
			void				ShellExited();

			void				Copy();
			void				Paste();
			void				SelectAll();
			void				Clear();
			bool				Find(const char* query, bool forward);
			void				Zoom(int direction);

			const char*			Title() const { return fTitle.String(); }

private:
			struct SavedLine {
				std::vector<VTermScreenCell> cells;
			};

			// What a cell looks like on screen. Cells next to each other with
			// the same style draw as one run.
			struct CellStyle {
				rgb_color			fg;
				rgb_color			bg;
				uint16				face;
				int					underline;
				bool				strike;
				bool				conceal;
			};

			CellStyle			_StyleOf(const VTermScreenCell* cell, int abs,
									int col, bool cursorHere) const;
	static	bool				_SameStyle(const CellStyle& a, const CellStyle& b);
			void				_DrawRow(int row, int col0, int col1,
									VTermPos cursor);
			void				_DrawRun(int row, int col, int cols,
									const CellStyle& style, const char* text,
									bool blank);
			void				_DrawCursorMark(int row, int col);
			void				_DrawMargins(BRect updateRect);
			void				_InvalidateCursor();

			void				_Spawn();
			void				_Stop();
			void				_MeasureFont();
			void				_ApplySize();
			void				_WritePty(const char* bytes, size_t length);
			void				_SyncScroll();
			void				_ScrollBy(int lines);
			void				_ScrollToAbs(int abs);
			bool				_CellAt(BPoint where, int* abs, int* col) const;
			bool				_GetCell(int abs, int col, VTermScreenCell* cell) const;
			int					_LineCols(int abs) const;
			void				_LineText(int abs, BString* text,
									std::vector<int>* colAtByte) const;
			void				_SelectRange(int abs1, int col1, int abs2, int col2);
			void				_SelectWord(int abs, int col);
			void				_SelectLine(int abs);
			bool				_Selected(int abs, int col) const;
			void				_CopySelection();
			VTermModifier		_Modifier(int32 mods) const;
			void				_PostTitle();
			void				_Damage(VTermRect rect);
			void				_MoveCursor(VTermPos pos, VTermPos oldPos);
			void				_PushLine(int cols, const VTermScreenCell* cells);
			int					_PopLine(int cols, VTermScreenCell* cells);
			void				_ClearScrollback();
			int					_SetTermProp(VTermProp prop, VTermValue* val);
			void				_Bell();

	static	void				_Output(const char* bytes, size_t length, void* user);
	static	void*				_Reader(void* user);
	static	int					_DamageThunk(VTermRect rect, void* user);
	static	int					_MoveCursorThunk(VTermPos pos, VTermPos oldPos,
									int visible, void* user);
	static	int					_SetTermPropThunk(VTermProp prop, VTermValue* val,
									void* user);
	static	int					_BellThunk(void* user);
	static	int					_PushLineThunk(int cols, const VTermScreenCell* cells,
									void* user);
	static	int					_PopLineThunk(int cols, VTermScreenCell* cells,
									void* user);
	static	int					_ClearThunk(void* user);

private:
			VTerm*				fTerm;
			VTermScreen*		fScreen;
			std::deque<SavedLine> fScrollback;
			int					fScroll;
			int					fRows;
			int					fCols;
			float				fCellWidth;
			float				fCellHeight;
			float				fAscent;
			float				fFontSize;
			rgb_color			fFg;
			rgb_color			fBg;
			bool				fAltScreen;
			int					fMouseMode;
			int					fCursorShape;
			bool				fCursorVisible;
			bool				fCursorBlink;
			bool				fCursorOn;
			bool				fActive;
			uint16				fDrawFace;
			bool				fUpdatingScroll;
			BScrollBar*			fScrollBar;
			BMessageRunner*		fBlink;

			int					fFd;
			pid_t				fPid;
			pthread_t			fReader;
			bool				fReaderRunning;
			std::atomic<bool>	fStop;
			BString				fError;
			BString				fTitle;

			bool				fSelecting;
			bool				fSelActive;
			int					fSelAbs1;
			int					fSelCol1;
			int					fSelAbs2;
			int					fSelCol2;

			static const int	kScrollbackLimit = 10000;
			static constexpr float	kMinFont = 8.0f;
			static constexpr float	kMaxFont = 28.0f;
			static constexpr float	kDefaultFont = 12.0f;
};

#endif
