#ifndef TERM_VIEW_H
#define TERM_VIEW_H

#include <String.h>
#include <View.h>
#include <deque>
#include <vector>

#include <vterm.h>

class BBitmap;
class BMessageRunner;
class BScrollBar;


// Kanso window chrome around libvterm. VTE is a GTK widget and needs an
// X11 parent, which app_server does not provide.
class TermView : public BView {
public:
								TermView();
	virtual						~TermView();

	virtual	void				AttachedToWindow();
	virtual	void				DetachedFromWindow();
	virtual	void				Draw(BRect updateRect);
	virtual	void				FrameResized(float newWidth, float newHeight);
	virtual	void				KeyDown(const char* bytes, int32 numBytes);
	virtual	void				MouseDown(BPoint where);
	virtual	void				MouseMoved(BPoint where, uint32 transit,
									const BMessage* message);
	virtual	void				MouseUp(BPoint where);
	virtual	void				MessageReceived(BMessage* message);
	virtual	void				WindowActivated(bool active);

			// A key that belongs to the program in the terminal and not to
			// the window's shortcuts. Rewrites the message for KeyDown().
			bool				TakesKey(BMessage* message);

			void				SetScrollBar(BScrollBar* bar);
			// The user moved the scroll bar. The value is a line, not a pixel.
			void				ScrollBarMoved(float value);
			// Read whatever the shell has written. Called on the window thread.
			bool				Drain();
			void				PushBytes(const void* data, size_t length);
			void				ShellExited();

			void				Copy();
			void				Paste();
			void				PasteImage();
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
									int col, bool cursorHere,
									bool markSelection) const;
	static	bool				_SameStyle(const CellStyle& a, const CellStyle& b);
			void				_DrawRow(BView* view, int row, int col0, int col1,
									VTermPos cursor);
			void				_DrawRun(BView* view, int row, int col, int cols,
									const CellStyle& style, const char* text,
									bool blank, uint16* face) const;
			void				_DrawCursorMark(BView* view, int row, int col);
			void				_DrawMargins(BView* view, BRect updateRect);
			void				_Paint(BView* view, BRect updateRect);
			bool				_Render();
			bool				_BufferFits() const;
			void				_Touch();
			void				_Touch(BRect rect);
			void				_SetSync(bool on);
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
			void				_SelectionBounds(int* abs1, int* col1, int* abs2,
									int* col2) const;
			void				_ShowContextMenu(BPoint where);
			void				_ClipboardKinds(bool* hasText, bool* hasImage) const;
			bool				_ClipboardText(BString* text) const;
			void				_CommitText(const BString& text);
			bool				_CanCopy() const;
			void				_ForgetAppSelection();
			void				_PasteText(const BString& text);
			bool				_PasteClipboardImage();
			BBitmap*			_SelectionBitmap() const;
			void				_PaintSelection(BView* view, int abs1, int col1,
									int abs2, int col2, int lines) const;
			void				_Drop(BMessage* message);
			int					_SelectionSet(VTermSelectionMask mask,
									VTermStringFragment frag);
			int					_SelectionQuery(VTermSelectionMask mask);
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
	static	int					_SelectionSetThunk(VTermSelectionMask mask,
									VTermStringFragment frag, void* user);
	static	int					_SelectionQueryThunk(VTermSelectionMask mask,
									void* user);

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
			// The finished picture of the screen, and the part of it that is
			// older than the screen itself.
			BBitmap*			fBuffer;
			BView*				fBufferView;
			BRect				fStale;
			// A program is between the start and the end of a frame.
			bool				fSync;
			bigtime_t			fSyncStart;
			bool				fUpdatingScroll;
			BScrollBar*			fScrollBar;
			BMessageRunner*		fBlink;

			int					fFd;
			pid_t				fPid;
			BString				fError;
			BString				fTitle;

			bool				fSelecting;
			bool				fSelActive;
			int					fSelAbs1;
			int					fSelCol1;
			int					fSelAbs2;
			int					fSelCol2;
			// Set for a local select gesture. Mouse-up copies only then,
			// so a right-click menu does not replace the clipboard.
			bool				fCopyOnUp;
			// Mouse button the program was told is down. 0 when the
			// gesture belongs to this view.
			int					fAppButton;
			bool				fAppSelecting;
			BString				fAppText;
			BString				fOscClip;
			bool				fOscOverflow;
			// libvterm decodes OSC 52 into this. It is a scratch buffer,
			// not the clipboard itself.
			char				fSelectionBuf[4096];

			static const int	kScrollbackLimit = 10000;
			static const bigtime_t	kSyncLimit = 150000;
			static constexpr float	kMinFont = 8.0f;
			static constexpr float	kMaxFont = 28.0f;
			static constexpr float	kDefaultFont = 12.0f;
};

#endif
