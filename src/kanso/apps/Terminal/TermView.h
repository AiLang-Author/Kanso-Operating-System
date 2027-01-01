#ifndef TERM_VIEW_H
#define TERM_VIEW_H

#include <Messenger.h>
#include <String.h>
#include <View.h>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <vector>

#include <vterm.h>

#include "TermCanvas.h"

class BBitmap;
class BMessageRunner;
class BScrollBar;


// Serves threads in the order they came. With a plain mutex the thread that
// reads a busy shell would take it again and again, and Ctrl+C would wait.
class TermLock {
public:
			void				lock();
			void				unlock();

private:
			std::mutex			fMutex;
			std::condition_variable fTurn;
			uint64				fNext = 0;
			uint64				fServing = 0;
};


// What the shell did that only the window thread can answer.
struct TermNews {
			BRect				changed;
			bool				scrolled = false;
			bool				bell = false;
			bool				exited = false;
			bool				titled = false;
			bool				copied = false;
			bool				asked = false;
			BString				title;
			BString				copy;
			VTermSelectionMask	askedMask = VTERM_SELECTION_CLIPBOARD;
};


// Kanso window chrome around libvterm. VTE is a GTK widget and needs an
// X11 parent, which app_server does not provide.
//
// Three threads, and none waits for the slow work of another:
// - The shell thread reads the pty and runs libvterm. It never draws.
// - The draw thread takes a snapshot and draws it into TermCanvas.
// - The window thread takes keys and the mouse, and shows the finished picture.
// fLock guards the terminal and everything below it in this class. Hold it to
// read or change state only: never during a call to app_server, the clipboard
// or the window.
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
			void				PushBytes(const void* data, size_t length);
			// After kMsgNews. Does what the view can do itself; the window
			// looks at the title and at whether the shell has ended.
			void				TakeNews(TermNews* news);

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

			void				_FillGlyph(TermGlyph* glyph, int abs, int col,
									bool markSelection) const;
			void				_Capture(TermFrame* frame) const;
			void				_Changed();
			void				_Tell();
			void				_SetSync(bool on);

	static	int32				_ShellEntry(void* user);
	static	int32				_DrawEntry(void* user);
			void				_ShellLoop();
			void				_DrawLoop();
			void				_WakeShell();

			bool				_Spawn(BString* error);
			void				_Stop();
			void				_MeasureFont();
			void				_ApplySize();
			void				_WritePty(const char* bytes, size_t length);
			void				_ScrollChanged();
			void				_UpdateScrollBar();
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
			void				_Drop(BMessage* message);
			int					_SelectionSet(VTermSelectionMask mask,
									VTermStringFragment frag);
			int					_SelectionQuery(VTermSelectionMask mask);
			VTermModifier		_Modifier(int32 mods) const;
			void				_PushLine(int cols, const VTermScreenCell* cells);
			int					_PopLine(int cols, VTermScreenCell* cells);
			void				_ClearScrollback();
			int					_SetTermProp(VTermProp prop, VTermValue* val);

	static	void				_Output(const char* bytes, size_t length, void* user);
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
			// The size of the view, for the other threads.
			float				fViewWidth;
			float				fViewHeight;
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
			TermCanvas			fCanvas;
			// The terminal has changed since the last snapshot.
			bool				fDirty;
			bool				fAttached;
			// The window has shown the last picture.
			bool				fShown;
			// A program is between the start and the end of a frame. fHeld is
			// the screen from before it.
			bool				fSync;
			bigtime_t			fSyncStart;
			TermFrame			fHeld;
			bool				fHolding;
			bool				fUpdatingScroll;
			BScrollBar*			fScrollBar;
			BMessageRunner*		fBlink;

			mutable TermLock	fLock;
			std::condition_variable_any fWork;
			thread_id			fShellThread;
			thread_id			fDrawThread;
			bool				fQuit;
			int					fWakeFd;
			BMessenger			fWindow;
			TermNews			fNews;
			bool				fHasNews;
			bool				fToldWindow;

			int					fFd;
			pid_t				fPid;
			// Keys and answers that the pty has not taken yet.
			std::string			fToShell;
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
