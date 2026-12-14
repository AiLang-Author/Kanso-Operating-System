#include "TermView.h"

#include "TermMessages.h"

#include <Beep.h>
#include <Clipboard.h>
#include <MessageRunner.h>
#include <ScrollBar.h>
#include <Window.h>

#include <algorithm>

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <pwd.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <poll.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <termios.h>


static int
Clamp(int value, int low, int high)
{
	if (value < low)
		return low;
	if (value > high)
		return high;
	return value;
}


static void
AppendCodepoint(BString* out, uint32_t cp)
{
	char buf[4];
	if (cp == 0 || cp > 0x10FFFF) {
		out->Append(" ", 1);
		return;
	}
	if (cp < 0x80) {
		buf[0] = (char)cp;
		out->Append(buf, 1);
	} else if (cp < 0x800) {
		buf[0] = (char)(0xC0 | (cp >> 6));
		buf[1] = (char)(0x80 | (cp & 0x3F));
		out->Append(buf, 2);
	} else if (cp < 0x10000) {
		buf[0] = (char)(0xE0 | (cp >> 12));
		buf[1] = (char)(0x80 | ((cp >> 6) & 0x3F));
		buf[2] = (char)(0x80 | (cp & 0x3F));
		out->Append(buf, 3);
	} else {
		buf[0] = (char)(0xF0 | (cp >> 18));
		buf[1] = (char)(0x80 | ((cp >> 12) & 0x3F));
		buf[2] = (char)(0x80 | ((cp >> 6) & 0x3F));
		buf[3] = (char)(0x80 | (cp & 0x3F));
		out->Append(buf, 4);
	}
}


static int
DecodeUtf8(const char* bytes, int32 length, uint32_t* codepoint)
{
	if (length <= 0)
		return 0;
	const unsigned char* in = (const unsigned char*)bytes;
	if (in[0] < 0x80) {
		*codepoint = in[0];
		return 1;
	}
	if ((in[0] & 0xE0) == 0xC0 && length >= 2) {
		*codepoint = ((in[0] & 0x1F) << 6) | (in[1] & 0x3F);
		return 2;
	}
	if ((in[0] & 0xF0) == 0xE0 && length >= 3) {
		*codepoint = ((in[0] & 0x0F) << 12) | ((in[1] & 0x3F) << 6) | (in[2] & 0x3F);
		return 3;
	}
	if ((in[0] & 0xF8) == 0xF0 && length >= 4) {
		*codepoint = ((in[0] & 0x07) << 18) | ((in[1] & 0x3F) << 12)
			| ((in[2] & 0x3F) << 6) | (in[3] & 0x3F);
		return 4;
	}
	*codepoint = in[0];
	return 1;
}


static bool
IsWord(uint32_t cp)
{
	return (cp >= '0' && cp <= '9')
		|| (cp >= 'A' && cp <= 'Z')
		|| (cp >= 'a' && cp <= 'z')
		|| cp == '_' || cp == '-' || cp == '.' || cp == '/';
}


static rgb_color
MakeRgb(uint8 red, uint8 green, uint8 blue)
{
	rgb_color color;
	color.red = red;
	color.green = green;
	color.blue = blue;
	color.alpha = 255;
	return color;
}


TermView::TermView()
	:
	BView("term", B_WILL_DRAW | B_FRAME_EVENTS | B_NAVIGABLE | B_PULSE_NEEDED),
	fTerm(NULL),
	fScreen(NULL),
	fScroll(0),
	fRows(24),
	fCols(80),
	fCellWidth(8),
	fCellHeight(16),
	fAscent(12),
	fFontSize(kDefaultFont),
	fFg(MakeRgb(0, 0, 0)),
	fBg(MakeRgb(255, 255, 255)),
	fAltScreen(false),
	fMouseMode(VTERM_PROP_MOUSE_NONE),
	fCursorShape(VTERM_PROP_CURSORSHAPE_BLOCK),
	fCursorVisible(true),
	fCursorBlink(false),
	fCursorOn(true),
	fActive(true),
	fDrawFace(B_REGULAR_FACE),
	fUpdatingScroll(false),
	fScrollBar(NULL),
	fBlink(NULL),
	fFd(-1),
	fPid(-1),
	fReaderRunning(false),
	fStop(false),
	fSelecting(false),
	fSelActive(false),
	fSelAbs1(0),
	fSelCol1(0),
	fSelAbs2(0),
	fSelCol2(0)
{
	VTERM_CHECK_VERSION;
	// Draw() paints every pixel itself. A view colour would make app_server
	// clear each update to it first, and dark cells would flash.
	SetViewColor(B_TRANSPARENT_COLOR);
	SetLowColor(fBg);
	BFont font(be_fixed_font);
	font.SetSize(fFontSize);
	SetFont(&font);
	_MeasureFont();

	fTerm = vterm_new(fRows, fCols);
	vterm_set_utf8(fTerm, 1);
	vterm_output_set_callback(fTerm, &_Output, this);
	fScreen = vterm_obtain_screen(fTerm);
	static const VTermScreenCallbacks kScreenCallbacks = {
		&TermView::_DamageThunk,
		NULL,
		&TermView::_MoveCursorThunk,
		&TermView::_SetTermPropThunk,
		&TermView::_BellThunk,
		NULL,
		&TermView::_PushLineThunk,
		&TermView::_PopLineThunk,
		&TermView::_ClearThunk
	};
	vterm_screen_set_callbacks(fScreen, &kScreenCallbacks, this);
	vterm_screen_set_damage_merge(fScreen, VTERM_DAMAGE_ROW);
	vterm_screen_enable_altscreen(fScreen, 1);
	vterm_screen_enable_reflow(fScreen, true);
	vterm_screen_reset(fScreen, 1);

	VTermColor fg;
	VTermColor bg;
	vterm_color_rgb(&fg, fFg.red, fFg.green, fFg.blue);
	vterm_color_rgb(&bg, fBg.red, fBg.green, fBg.blue);
	vterm_screen_set_default_colors(fScreen, &fg, &bg);
}


TermView::~TermView()
{
	delete fBlink;
	fBlink = NULL;
	_Stop();
	if (fTerm != NULL)
		vterm_free(fTerm);
}


void
TermView::AttachedToWindow()
{
	BView::AttachedToWindow();
	MakeFocus(true);
	_ApplySize();
	_Spawn();
	if (fFd >= 0) {
		fStop.store(false);
		if (pthread_create(&fReader, NULL, &_Reader, this) == 0)
			fReaderRunning = true;
	}
	fBlink = new BMessageRunner(BMessenger(this), new BMessage(kMsgBlink), 500000);
	_SyncScroll();
}


void
TermView::SetScrollBar(BScrollBar* bar)
{
	fScrollBar = bar;
	if (fScrollBar != NULL)
		fScrollBar->SetTarget(this);
}


void
TermView::_MeasureFont()
{
	font_height height;
	GetFontHeight(&height);
	fAscent = ceilf(height.ascent);
	fCellHeight = fAscent + ceilf(height.descent) + ceilf(height.leading);
	if (fCellHeight < 1)
		fCellHeight = 1;
	fCellWidth = StringWidth("M");
	if (fCellWidth < 1)
		fCellWidth = 1;
}


void
TermView::_ApplySize()
{
	_MeasureFont();
	int rows = (int)(Bounds().Height() / fCellHeight);
	int cols = (int)(Bounds().Width() / fCellWidth);
	if (rows < 2)
		rows = 2;
	if (cols < 2)
		cols = 2;
	if (rows == fRows && cols == fCols)
		return;
	fRows = rows;
	fCols = cols;
	if (fTerm != NULL)
		vterm_set_size(fTerm, fRows, fCols);
	if (fFd >= 0) {
		struct winsize size;
		memset(&size, 0, sizeof(size));
		size.ws_row = fRows;
		size.ws_col = fCols;
		size.ws_xpixel = (unsigned short)(fCols * fCellWidth);
		size.ws_ypixel = (unsigned short)(fRows * fCellHeight);
		ioctl(fFd, TIOCSWINSZ, &size);
	}
	_SyncScroll();
}


void
TermView::FrameResized(float, float)
{
	_ApplySize();
	Invalidate();
}


// HOME for the shell and the command-line programs it runs (bash, git,
// Claude Code, Grok): /users/<name>, the home Tracker shows, through
// FileTree's kernel view. Their own programs and state stay in
// /data/users/<name> (ext4, exec allowed), linked from the home by
// kanso-home-setup. When the view does not answer, /data/users/<name>.
// Either one must be a folder the account owns.
static bool
OwnedFolder(const BString& path)
{
	struct stat st;
	return stat(path.String(), &st) == 0 && S_ISDIR(st.st_mode)
		&& st.st_uid == getuid();
}


static bool
PosixHome(BString* path)
{
	struct passwd* pw = getpwuid(getuid());
	if (pw == NULL || pw->pw_name == NULL || pw->pw_name[0] == '\0')
		return false;
	BString view("/users/");
	view << pw->pw_name;
	if (OwnedFolder(view)) {
		*path = view;
		return true;
	}
	BString disk("/data/users/");
	disk << pw->pw_name;
	if (OwnedFolder(disk)) {
		*path = disk;
		return true;
	}
	return false;
}


void
TermView::_Spawn()
{
	BString shell;
	const char* envShell = getenv("SHELL");
	if (envShell != NULL && envShell[0] != '\0')
		shell = envShell;
	else {
		struct passwd* pw = getpwuid(getuid());
		if (pw != NULL && pw->pw_shell != NULL && pw->pw_shell[0] != '\0')
			shell = pw->pw_shell;
		else
			shell = "/bin/bash";
	}

	char directory[4096];
	if (getcwd(directory, sizeof(directory)) == NULL)
		directory[0] = '\0';
	BString home;
	bool haveHome = PosixHome(&home);

	int master = posix_openpt(O_RDWR | O_NOCTTY | O_CLOEXEC);
	if (master < 0) {
		fError = "No pseudo terminal is available.";
		return;
	}
	if (grantpt(master) != 0 || unlockpt(master) != 0) {
		close(master);
		fError = "Could not unlock the pseudo terminal.";
		return;
	}
	char name[64];
	if (ptsname_r(master, name, sizeof(name)) != 0) {
		close(master);
		fError = "Could not name the pseudo terminal.";
		return;
	}

	struct winsize size;
	memset(&size, 0, sizeof(size));
	size.ws_row = fRows;
	size.ws_col = fCols;
	ioctl(master, TIOCSWINSZ, &size);

	pid_t pid = fork();
	if (pid < 0) {
		close(master);
		fError = "Could not start the shell.";
		return;
	}
	if (pid == 0) {
		close(master);
		if (setsid() < 0)
			_exit(127);
		int slave = open(name, O_RDWR | O_NOCTTY);
		if (slave < 0)
			_exit(127);
		ioctl(slave, TIOCSCTTY, 0);
		dup2(slave, 0);
		dup2(slave, 1);
		dup2(slave, 2);
		if (slave > 2)
			close(slave);
		if (haveHome) {
			setenv("HOME", home.String(), 1);
			// Opened from a folder: start there. Opened from the Deskbar
			// (cwd /): start in the home folder.
			if (directory[0] == '\0' || strcmp(directory, "/") == 0)
				strlcpy(directory, home.String(), sizeof(directory));
		}
		if (directory[0] != '\0')
			chdir(directory);
		setenv("TERM", "xterm-256color", 1);
		setenv("COLORTERM", "truecolor", 1);
		char* argv[3];
		argv[0] = (char*)shell.String();
		argv[1] = (char*)"-l";
		argv[2] = NULL;
		execvp(argv[0], argv);
		const char* message = "cannot execute the shell\r\n";
		write(1, message, strlen(message));
		_exit(127);
	}

	int flags = fcntl(master, F_GETFL, 0);
	if (flags >= 0)
		fcntl(master, F_SETFL, flags | O_NONBLOCK);
	fFd = master;
	fPid = pid;
}


void
TermView::_Stop()
{
	fStop.store(true);
	if (fFd >= 0) {
		close(fFd);
		fFd = -1;
	}
	if (fReaderRunning) {
		pthread_join(fReader, NULL);
		fReaderRunning = false;
	}
	if (fPid > 0) {
		kill(-fPid, SIGHUP);
		int status = 0;
		usleep(30000);
		if (waitpid(fPid, &status, WNOHANG) == 0) {
			kill(-fPid, SIGKILL);
			waitpid(fPid, &status, 0);
		}
		fPid = -1;
	}
}


void*
TermView::_Reader(void* user)
{
	TermView* view = static_cast<TermView*>(user);
	int fd = view->fFd;
	BMessenger target(view->Window());
	while (!view->fStop.load()) {
		struct pollfd pollFd;
		pollFd.fd = fd;
		pollFd.events = POLLIN;
		pollFd.revents = 0;
		int result = poll(&pollFd, 1, 200);
		if (view->fStop.load())
			break;
		if (result < 0) {
			if (errno == EINTR)
				continue;
			break;
		}
		if (result == 0)
			continue;
		char buffer[4096];
		ssize_t got = read(fd, buffer, sizeof(buffer));
		if (got > 0) {
			BMessage message(kMsgPtyData);
			message.AddPointer("view", view);
			message.AddData("data", B_RAW_TYPE, buffer, (ssize_t)got);
			// A short timeout so closing the view can join this thread.
			// An infinite send would wait on the window that is joining us.
			target.SendMessage(&message, (BHandler*)NULL, 20000);
		} else if (got == 0 || (errno != EAGAIN && errno != EINTR)) {
			BMessage message(kMsgPtyExit);
			message.AddPointer("view", view);
			target.SendMessage(&message, (BHandler*)NULL, 20000);
			break;
		}
	}
	return NULL;
}


void
TermView::_WritePty(const char* bytes, size_t length)
{
	if (fFd < 0 || bytes == NULL || length == 0)
		return;
	size_t wrote = 0;
	while (wrote < length) {
		ssize_t n = write(fFd, bytes + wrote, length - wrote);
		if (n < 0) {
			if (errno == EINTR)
				continue;
			if (errno == EAGAIN)
				break;
			return;
		}
		wrote += (size_t)n;
	}
}


void
TermView::_Output(const char* bytes, size_t length, void* user)
{
	static_cast<TermView*>(user)->_WritePty(bytes, length);
}


void
TermView::PushBytes(const void* data, size_t length)
{
	if (fTerm == NULL || data == NULL || length == 0)
		return;
	vterm_input_write(fTerm, (const char*)data, length);
	vterm_screen_flush_damage(fScreen);
}


void
TermView::ShellExited()
{
	fError = "The shell exited.";
	Invalidate();
}


void
TermView::_SyncScroll()
{
	if (fScrollBar == NULL)
		return;
	int count = (int)fScrollback.size();
	if (fAltScreen)
		count = 0;
	fUpdatingScroll = true;
	fScrollBar->SetRange(0, count);
	float total = (float)(count + fRows);
	fScrollBar->SetProportion(total <= 0 ? 1.0f : (float)fRows / total);
	fScrollBar->SetSteps(1, fRows > 1 ? fRows - 1 : 1);
	fScrollBar->SetValue(count - fScroll);
	fUpdatingScroll = false;
}


void
TermView::_ScrollBy(int lines)
{
	int count = (int)fScrollback.size();
	fScroll = Clamp(fScroll + lines, 0, count);
	_SyncScroll();
	Invalidate();
}


void
TermView::_ScrollToAbs(int abs)
{
	int count = (int)fScrollback.size();
	int start = count - fScroll;
	if (abs < start)
		fScroll = count - abs;
	else if (abs >= start + fRows)
		fScroll = count - (abs - fRows + 1);
	fScroll = Clamp(fScroll, 0, count);
	_SyncScroll();
	Invalidate();
}


bool
TermView::_GetCell(int abs, int col, VTermScreenCell* cell) const
{
	int count = (int)fScrollback.size();
	if (abs < 0 || col < 0)
		return false;
	if (abs < count) {
		const SavedLine& line = fScrollback[(size_t)abs];
		if (col >= (int)line.cells.size())
			return false;
		*cell = line.cells[(size_t)col];
		return true;
	}
	int row = abs - count;
	if (row >= fRows || col >= fCols)
		return false;
	VTermPos pos;
	pos.row = row;
	pos.col = col;
	return vterm_screen_get_cell(fScreen, pos, cell) != 0;
}


int
TermView::_LineCols(int abs) const
{
	int count = (int)fScrollback.size();
	if (abs < 0)
		return 0;
	if (abs < count)
		return (int)fScrollback[(size_t)abs].cells.size();
	if (abs < count + fRows)
		return fCols;
	return 0;
}


void
TermView::_LineText(int abs, BString* text, std::vector<int>* colAtByte) const
{
	text->SetTo("");
	colAtByte->clear();
	int cols = _LineCols(abs);
	for (int col = 0; col < cols; col++) {
		VTermScreenCell cell;
		if (!_GetCell(abs, col, &cell) || cell.width == 0)
			continue;
		int start = text->Length();
		bool any = false;
		for (int i = 0; i < VTERM_MAX_CHARS_PER_CELL; i++) {
			if (cell.chars[i] == 0)
				break;
			AppendCodepoint(text, cell.chars[i]);
			any = true;
		}
		if (!any)
			text->Append(" ", 1);
		for (int byte = start; byte < text->Length(); byte++)
			colAtByte->push_back(col);
	}
}


bool
TermView::_CellAt(BPoint where, int* abs, int* col) const
{
	if (fCellWidth < 1 || fCellHeight < 1)
		return false;
	int row = (int)(where.y / fCellHeight);
	int column = (int)(where.x / fCellWidth);
	if (row < 0 || column < 0 || row >= fRows || column >= fCols)
		return false;
	*abs = (int)fScrollback.size() - fScroll + row;
	*col = column;
	return true;
}


bool
TermView::_Selected(int abs, int col) const
{
	if (!fSelActive)
		return false;
	int abs1 = fSelAbs1;
	int col1 = fSelCol1;
	int abs2 = fSelAbs2;
	int col2 = fSelCol2;
	if (abs1 > abs2 || (abs1 == abs2 && col1 > col2)) {
		int swap = abs1;
		abs1 = abs2;
		abs2 = swap;
		swap = col1;
		col1 = col2;
		col2 = swap;
	}
	if (abs < abs1 || abs > abs2)
		return false;
	if (abs == abs1 && col < col1)
		return false;
	if (abs == abs2 && col > col2)
		return false;
	return true;
}


void
TermView::_SelectRange(int abs1, int col1, int abs2, int col2)
{
	fSelActive = true;
	fSelAbs1 = abs1;
	fSelCol1 = col1;
	fSelAbs2 = abs2;
	fSelCol2 = col2;
	Invalidate();
}


void
TermView::_SelectWord(int abs, int col)
{
	VTermScreenCell cell;
	if (!_GetCell(abs, col, &cell) || !IsWord(cell.chars[0])) {
		_SelectRange(abs, col, abs, col);
		return;
	}
	int start = col;
	int end = col;
	while (start > 0) {
		VTermScreenCell left;
		if (!_GetCell(abs, start - 1, &left) || !IsWord(left.chars[0]))
			break;
		start--;
	}
	int cols = _LineCols(abs);
	while (end + 1 < cols) {
		VTermScreenCell right;
		if (!_GetCell(abs, end + 1, &right) || !IsWord(right.chars[0]))
			break;
		end++;
	}
	_SelectRange(abs, start, abs, end);
}


void
TermView::_SelectLine(int abs)
{
	int cols = _LineCols(abs);
	if (cols < 1)
		cols = 1;
	_SelectRange(abs, 0, abs, cols - 1);
}


static rgb_color
CellRgb(VTermScreen* screen, VTermColor color, rgb_color fallback)
{
	vterm_screen_convert_color_to_rgb(screen, &color);
	if (VTERM_COLOR_IS_RGB(&color))
		return MakeRgb(color.rgb.red, color.rgb.green, color.rgb.blue);
	return fallback;
}


void
TermView::Draw(BRect updateRect)
{
	if (fTerm == NULL) {
		SetLowColor(fBg);
		FillRect(updateRect, B_SOLID_LOW);
		return;
	}
	_DrawMargins(updateRect);

	int row0 = Clamp((int)(updateRect.top / fCellHeight), 0, fRows - 1);
	int row1 = Clamp((int)(updateRect.bottom / fCellHeight), 0, fRows - 1);
	int col0 = Clamp((int)(updateRect.left / fCellWidth), 0, fCols - 1);
	int col1 = Clamp((int)(updateRect.right / fCellWidth), 0, fCols - 1);

	VTermPos cursor;
	cursor.row = 0;
	cursor.col = 0;
	vterm_state_get_cursorpos(vterm_obtain_state(fTerm), &cursor);

	// The font is set once here; runs change only its face.
	BFont font(be_fixed_font);
	font.SetSize(fFontSize);
	font.SetFace(B_REGULAR_FACE);
	SetFont(&font);
	fDrawFace = B_REGULAR_FACE;

	for (int row = row0; row <= row1; row++)
		_DrawRow(row, col0, col1, cursor);

	if (fError.Length() > 0) {
		SetHighColor(fFg);
		SetLowColor(fBg);
		DrawString(fError.String(), BPoint(4, fAscent + 4));
	}
}


TermView::CellStyle
TermView::_StyleOf(const VTermScreenCell* cell, int abs, int col,
	bool cursorHere) const
{
	CellStyle style;
	style.fg = cell != NULL ? CellRgb(fScreen, cell->fg, fFg) : fFg;
	style.bg = cell != NULL ? CellRgb(fScreen, cell->bg, fBg) : fBg;
	style.face = B_REGULAR_FACE;
	style.underline = 0;
	style.strike = false;
	style.conceal = false;
	if (cell != NULL) {
		if (cell->attrs.bold)
			style.face |= B_BOLD_FACE;
		if (cell->attrs.italic)
			style.face |= B_ITALIC_FACE;
		style.underline = cell->attrs.underline;
		style.strike = cell->attrs.strike;
		style.conceal = cell->attrs.conceal;
	}
	bool swap = cell != NULL && cell->attrs.reverse;
	if (_Selected(abs, col))
		swap = !swap;
	if (cursorHere && fCursorShape == VTERM_PROP_CURSORSHAPE_BLOCK)
		swap = !swap;
	if (swap) {
		rgb_color fg = style.fg;
		style.fg = style.bg;
		style.bg = fg;
	}
	return style;
}


bool
TermView::_SameStyle(const CellStyle& a, const CellStyle& b)
{
	return a.fg == b.fg && a.bg == b.bg && a.face == b.face
		&& a.underline == b.underline && a.strike == b.strike
		&& a.conceal == b.conceal;
}


// One screen row of the update. Printable ASCII cells with the same style
// join into one run: one fill and one DrawString. Other characters draw
// one cell at a time at their own column, so a glyph from a fallback font
// with another width cannot shift the rest of the row.
void
TermView::_DrawRow(int row, int col0, int col1, VTermPos cursor)
{
	int abs = (int)fScrollback.size() - fScroll + row;
	bool cursorRow = fScroll == 0 && fCursorVisible && fCursorOn && fActive
		&& row == cursor.row;

	BString run;
	CellStyle runStyle;
	int runStart = -1;
	bool runBlank = true;

	int col = col0;
	while (col <= col1 + 1) {
		VTermScreenCell cell;
		bool have = col <= col1 && _GetCell(abs, col, &cell);
		bool end = col > col1;
		if (have && (cell.width == 0 || cell.chars[0] == (uint32_t)-1)) {
			// The right half of a wide character: its left half drew it.
			col++;
			continue;
		}
		int width = have && cell.width > 1 ? cell.width : 1;
		uint32_t cp = have ? cell.chars[0] : 0;
		bool simple = !end && width == 1
			&& (cp == 0 || (cp >= 0x20 && cp < 0x7f))
			&& (!have || cell.chars[1] == 0);
		CellStyle style;
		if (!end) {
			style = _StyleOf(have ? &cell : NULL, abs, col,
				cursorRow && col == cursor.col);
		}

		if (runStart >= 0 && (!simple || !_SameStyle(style, runStyle))) {
			_DrawRun(row, runStart, run.Length(), runStyle, run.String(), runBlank);
			runStart = -1;
		}
		if (end)
			break;
		if (!simple) {
			BString text;
			for (int i = 0; i < VTERM_MAX_CHARS_PER_CELL && cell.chars[i] != 0; i++)
				AppendCodepoint(&text, cell.chars[i]);
			_DrawRun(row, col, width, style, text.String(), text.Length() == 0);
			col += width;
			continue;
		}
		if (runStart < 0) {
			runStart = col;
			runStyle = style;
			run = "";
			runBlank = true;
		}
		char ch = cp == 0 ? ' ' : (char)cp;
		run += ch;
		if (ch != ' ')
			runBlank = false;
		col++;
	}

	if (cursorRow && cursor.col >= col0 && cursor.col <= col1)
		_DrawCursorMark(row, cursor.col);
}


void
TermView::_DrawRun(int row, int col, int cols, const CellStyle& style,
	const char* text, bool blank)
{
	float x = col * fCellWidth;
	float y = row * fCellHeight;
	float right = x + cols * fCellWidth - 1;
	SetLowColor(style.bg);
	FillRect(BRect(x, y, right, y + fCellHeight - 1), B_SOLID_LOW);
	SetHighColor(style.fg);
	if (!blank && !style.conceal) {
		if (style.face != fDrawFace) {
			BFont font;
			font.SetFace(style.face);
			SetFont(&font, B_FONT_FACE);
			fDrawFace = style.face;
		}
		SetLowColor(style.bg);
		DrawString(text, BPoint(x, y + fAscent));
	}
	if (style.underline != 0) {
		float base = y + fCellHeight - 2;
		StrokeLine(BPoint(x, base), BPoint(right, base));
		if (style.underline == VTERM_UNDERLINE_DOUBLE)
			StrokeLine(BPoint(x, base - 2), BPoint(right, base - 2));
	}
	if (style.strike) {
		float mid = y + fCellHeight / 2;
		StrokeLine(BPoint(x, mid), BPoint(right, mid));
	}
}


// The underline and bar cursor shapes. The block cursor is drawn by
// swapping the cell's colours in _StyleOf().
void
TermView::_DrawCursorMark(int row, int col)
{
	float x = col * fCellWidth;
	float y = row * fCellHeight;
	SetHighColor(fFg);
	if (fCursorShape == VTERM_PROP_CURSORSHAPE_UNDERLINE) {
		float base = y + fCellHeight - 2;
		StrokeLine(BPoint(x, base), BPoint(x + fCellWidth - 1, base));
	} else if (fCursorShape == VTERM_PROP_CURSORSHAPE_BAR_LEFT)
		FillRect(BRect(x, y, x + 1, y + fCellHeight - 1));
}


// The strips right of the last column and below the last row, which no
// cell covers.
void
TermView::_DrawMargins(BRect updateRect)
{
	SetLowColor(fBg);
	float gridRight = fCols * fCellWidth;
	float gridBottom = fRows * fCellHeight;
	if (updateRect.right >= gridRight) {
		FillRect(BRect(std::max(updateRect.left, gridRight), updateRect.top,
			updateRect.right, updateRect.bottom), B_SOLID_LOW);
	}
	if (updateRect.bottom >= gridBottom) {
		FillRect(BRect(updateRect.left, std::max(updateRect.top, gridBottom),
			std::min(updateRect.right, gridRight - 1), updateRect.bottom),
			B_SOLID_LOW);
	}
}


void
TermView::_InvalidateCursor()
{
	if (fTerm == NULL)
		return;
	VTermPos cursor;
	vterm_state_get_cursorpos(vterm_obtain_state(fTerm), &cursor);
	Invalidate(BRect(cursor.col * fCellWidth, cursor.row * fCellHeight,
		(cursor.col + 2) * fCellWidth, (cursor.row + 1) * fCellHeight));
}


void
TermView::_Damage(VTermRect rect)
{
	if (fScroll != 0)
		return;
	float left = rect.start_col * fCellWidth;
	float top = rect.start_row * fCellHeight;
	float right = rect.end_col * fCellWidth;
	float bottom = rect.end_row * fCellHeight;
	Invalidate(BRect(left, top, right, bottom));
}


void
TermView::_MoveCursor(VTermPos pos, VTermPos oldPos)
{
	if (fScroll != 0)
		return;
	Invalidate(BRect(oldPos.col * fCellWidth, oldPos.row * fCellHeight,
		(oldPos.col + 1) * fCellWidth, (oldPos.row + 1) * fCellHeight));
	Invalidate(BRect(pos.col * fCellWidth, pos.row * fCellHeight,
		(pos.col + 1) * fCellWidth, (pos.row + 1) * fCellHeight));
}


void
TermView::_PushLine(int cols, const VTermScreenCell* cells)
{
	SavedLine line;
	line.cells.assign(cells, cells + cols);
	if (fScroll > 0)
		fScroll++;
	fScrollback.push_back(line);
	while ((int)fScrollback.size() > kScrollbackLimit) {
		fScrollback.pop_front();
		if (fSelActive) {
			fSelAbs1--;
			fSelAbs2--;
			if (fSelAbs1 < 0 || fSelAbs2 < 0)
				fSelActive = false;
		}
	}
	_SyncScroll();
	if (fScroll == 0)
		Invalidate();
}


int
TermView::_PopLine(int cols, VTermScreenCell* cells)
{
	if (fScrollback.empty())
		return 0;
	const SavedLine& line = fScrollback.back();
	int have = (int)line.cells.size();
	int copy = have < cols ? have : cols;
	if (copy > 0)
		memcpy(cells, line.cells.data(), (size_t)copy * sizeof(VTermScreenCell));
	if (copy > 0) {
		for (int i = copy; i < cols; i++)
			cells[i] = cells[copy - 1];
	}
	fScrollback.pop_back();
	if (fScroll > 0)
		fScroll--;
	fSelActive = false;
	_SyncScroll();
	return 1;
}


void
TermView::_ClearScrollback()
{
	fScrollback.clear();
	fScroll = 0;
	fSelActive = false;
	_SyncScroll();
	Invalidate();
}


int
TermView::_SetTermProp(VTermProp prop, VTermValue* val)
{
	switch (prop) {
		case VTERM_PROP_TITLE:
			if (val->string.str != NULL && val->string.initial)
				fTitle.SetTo(val->string.str, (int32)val->string.len);
			else if (val->string.str != NULL)
				fTitle.Append(val->string.str, (int32)val->string.len);
			if (val->string.final)
				_PostTitle();
			return 1;
		case VTERM_PROP_CURSORVISIBLE:
			fCursorVisible = val->boolean;
			Invalidate();
			return 1;
		case VTERM_PROP_CURSORBLINK:
			fCursorBlink = val->boolean;
			fCursorOn = true;
			return 1;
		case VTERM_PROP_CURSORSHAPE:
			fCursorShape = val->number;
			Invalidate();
			return 1;
		case VTERM_PROP_MOUSE:
			fMouseMode = val->number;
			return 1;
		case VTERM_PROP_ALTSCREEN:
			fAltScreen = val->boolean;
			fScroll = 0;
			fSelActive = false;
			_SyncScroll();
			Invalidate();
			return 1;
		default:
			return 1;
	}
}


void
TermView::_PostTitle()
{
	if (Window() == NULL)
		return;
	BMessage message(kMsgTitle);
	message.AddPointer("view", this);
	message.AddString("title", fTitle.String());
	Window()->PostMessage(&message);
}


void
TermView::_Bell()
{
	beep();
}


int
TermView::_DamageThunk(VTermRect rect, void* user)
{
	static_cast<TermView*>(user)->_Damage(rect);
	return 1;
}


int
TermView::_MoveCursorThunk(VTermPos pos, VTermPos oldPos, int, void* user)
{
	static_cast<TermView*>(user)->_MoveCursor(pos, oldPos);
	return 1;
}


int
TermView::_SetTermPropThunk(VTermProp prop, VTermValue* val, void* user)
{
	return static_cast<TermView*>(user)->_SetTermProp(prop, val);
}


int
TermView::_BellThunk(void* user)
{
	static_cast<TermView*>(user)->_Bell();
	return 1;
}


int
TermView::_PushLineThunk(int cols, const VTermScreenCell* cells, void* user)
{
	static_cast<TermView*>(user)->_PushLine(cols, cells);
	return 1;
}


int
TermView::_PopLineThunk(int cols, VTermScreenCell* cells, void* user)
{
	return static_cast<TermView*>(user)->_PopLine(cols, cells);
}


int
TermView::_ClearThunk(void* user)
{
	static_cast<TermView*>(user)->_ClearScrollback();
	return 1;
}


VTermModifier
TermView::_Modifier(int32 mods) const
{
	int mask = VTERM_MOD_NONE;
	if ((mods & B_SHIFT_KEY) != 0)
		mask |= VTERM_MOD_SHIFT;
	if ((mods & (B_COMMAND_KEY | B_OPTION_KEY)) != 0)
		mask |= VTERM_MOD_ALT;
	if ((mods & B_CONTROL_KEY) != 0)
		mask |= VTERM_MOD_CTRL;
	return (VTermModifier)mask;
}


void
TermView::KeyDown(const char* bytes, int32 numBytes)
{
	if (fTerm == NULL || numBytes <= 0)
		return;
	int32 mods = 0;
	int32 rawKey = 0;
	BMessage* current = Window() != NULL ? Window()->CurrentMessage() : NULL;
	if (current != NULL) {
		current->FindInt32("modifiers", &mods);
		current->FindInt32("key", &rawKey);
	}

	if ((mods & B_CONTROL_KEY) != 0 && numBytes == 1) {
		unsigned char ch = (unsigned char)bytes[0];
		char letter = 0;
		if (ch >= 1 && ch <= 26)
			letter = (char)('A' + ch - 1);
		else if (ch >= 'a' && ch <= 'z')
			letter = (char)(ch - 32);
		else if (ch >= 'A' && ch <= 'Z')
			letter = (char)ch;
		if ((mods & B_SHIFT_KEY) != 0) {
			uint32 what = 0;
			if (letter == 'C')
				what = kMsgCopy;
			else if (letter == 'V')
				what = kMsgPaste;
			else if (letter == 'T')
				what = kMsgNewTab;
			else if (letter == 'W')
				what = kMsgCloseTab;
			else if (letter == 'N')
				what = kMsgNewWindow;
			else if (letter == 'F')
				what = kMsgFind;
			else if (letter == 'A')
				what = kMsgSelectAll;
			if (what != 0 && Window() != NULL) {
				Window()->PostMessage(what);
				return;
			}
		}
		if (ch == '+' || ch == '=') {
			Zoom(1);
			return;
		}
		if (ch == '-' || ch == '_') {
			Zoom(-1);
			return;
		}
		if (ch == '0') {
			Zoom(0);
			return;
		}
	}

	if (numBytes >= 1 && (unsigned char)bytes[0] == B_FUNCTION_KEY) {
		if (rawKey >= B_F1_KEY && rawKey <= B_F12_KEY) {
			int number = rawKey - B_F1_KEY + 1;
			vterm_keyboard_key(fTerm, (VTermKey)VTERM_KEY_FUNCTION(number),
				_Modifier(mods));
			return;
		}
	}

	if ((mods & B_CONTROL_KEY) != 0 && numBytes == 1
		&& (unsigned char)bytes[0] < 0x20) {
		_WritePty(bytes, 1);
		return;
	}

	VTermModifier mod = _Modifier(mods);
	if (numBytes == 1) {
		switch ((unsigned char)bytes[0]) {
			case B_UP_ARROW:
				vterm_keyboard_key(fTerm, VTERM_KEY_UP, mod);
				return;
			case B_DOWN_ARROW:
				vterm_keyboard_key(fTerm, VTERM_KEY_DOWN, mod);
				return;
			case B_LEFT_ARROW:
				vterm_keyboard_key(fTerm, VTERM_KEY_LEFT, mod);
				return;
			case B_RIGHT_ARROW:
				vterm_keyboard_key(fTerm, VTERM_KEY_RIGHT, mod);
				return;
			case B_HOME:
				vterm_keyboard_key(fTerm, VTERM_KEY_HOME, mod);
				return;
			case B_END:
				vterm_keyboard_key(fTerm, VTERM_KEY_END, mod);
				return;
			case B_PAGE_UP:
				vterm_keyboard_key(fTerm, VTERM_KEY_PAGEUP, mod);
				return;
			case B_PAGE_DOWN:
				vterm_keyboard_key(fTerm, VTERM_KEY_PAGEDOWN, mod);
				return;
			case B_INSERT:
				vterm_keyboard_key(fTerm, VTERM_KEY_INS, mod);
				return;
			case B_DELETE:
				vterm_keyboard_key(fTerm, VTERM_KEY_DEL, mod);
				return;
			case B_BACKSPACE:
				vterm_keyboard_key(fTerm, VTERM_KEY_BACKSPACE, mod);
				return;
			case B_RETURN:
				vterm_keyboard_key(fTerm, VTERM_KEY_ENTER, mod);
				return;
			case B_TAB:
				vterm_keyboard_key(fTerm, VTERM_KEY_TAB, mod);
				return;
			case B_ESCAPE:
				vterm_keyboard_key(fTerm, VTERM_KEY_ESCAPE, mod);
				return;
			default:
				break;
		}
	}

	int32 offset = 0;
	while (offset < numBytes) {
		uint32_t cp = 0;
		int used = DecodeUtf8(bytes + offset, numBytes - offset, &cp);
		if (used <= 0)
			break;
		vterm_keyboard_unichar(fTerm, cp, mod);
		offset += used;
	}
}


void
TermView::MouseDown(BPoint where)
{
	MakeFocus(true);
	int32 buttons = B_PRIMARY_MOUSE_BUTTON;
	int32 clicks = 1;
	int32 mods = 0;
	BMessage* current = Window() != NULL ? Window()->CurrentMessage() : NULL;
	if (current != NULL) {
		current->FindInt32("buttons", &buttons);
		current->FindInt32("clicks", &clicks);
		current->FindInt32("modifiers", &mods);
	}
	int abs = 0;
	int col = 0;
	if (!_CellAt(where, &abs, &col))
		return;

	if (fMouseMode != VTERM_PROP_MOUSE_NONE) {
		int button = 1;
		if ((buttons & B_SECONDARY_MOUSE_BUTTON) != 0)
			button = 3;
		else if ((buttons & B_TERTIARY_MOUSE_BUTTON) != 0)
			button = 2;
		vterm_mouse_move(fTerm, abs - ((int)fScrollback.size() - fScroll), col,
			_Modifier(mods));
		vterm_mouse_button(fTerm, button, true, _Modifier(mods));
		SetMouseEventMask(B_POINTER_EVENTS, B_LOCK_WINDOW_FOCUS);
		return;
	}

	if ((buttons & B_TERTIARY_MOUSE_BUTTON) != 0) {
		Paste();
		return;
	}
	if (clicks >= 3)
		_SelectLine(abs);
	else if (clicks == 2)
		_SelectWord(abs, col);
	else {
		fSelecting = true;
		fSelActive = false;
		fSelAbs1 = fSelAbs2 = abs;
		fSelCol1 = fSelCol2 = col;
		Invalidate();
	}
	SetMouseEventMask(B_POINTER_EVENTS, B_LOCK_WINDOW_FOCUS);
}


void
TermView::MouseMoved(BPoint where, uint32, const BMessage*)
{
	int abs = 0;
	int col = 0;
	if (!_CellAt(where, &abs, &col))
		return;
	int32 buttons = 0;
	int32 mods = 0;
	if (Window() != NULL && Window()->CurrentMessage() != NULL) {
		Window()->CurrentMessage()->FindInt32("buttons", &buttons);
		Window()->CurrentMessage()->FindInt32("modifiers", &mods);
	}
	if (fMouseMode != VTERM_PROP_MOUSE_NONE) {
		int row = abs - ((int)fScrollback.size() - fScroll);
		vterm_mouse_move(fTerm, row, col, _Modifier(mods));
		return;
	}
	if (!fSelecting)
		return;
	fSelAbs2 = abs;
	fSelCol2 = col;
	fSelActive = fSelAbs1 != fSelAbs2 || fSelCol1 != fSelCol2;
	Invalidate();
}


void
TermView::MouseUp(BPoint where)
{
	int32 mods = 0;
	if (Window() != NULL && Window()->CurrentMessage() != NULL)
		Window()->CurrentMessage()->FindInt32("modifiers", &mods);
	if (fMouseMode != VTERM_PROP_MOUSE_NONE) {
		int abs = 0;
		int col = 0;
		if (_CellAt(where, &abs, &col)) {
			int row = abs - ((int)fScrollback.size() - fScroll);
			vterm_mouse_move(fTerm, row, col, _Modifier(mods));
			vterm_mouse_button(fTerm, 1, false, _Modifier(mods));
		}
		return;
	}
	fSelecting = false;
	if (fSelActive)
		_CopySelection();
}


void
TermView::MessageReceived(BMessage* message)
{
	switch (message->what) {
		case B_MOUSE_WHEEL_CHANGED:
		{
			float delta = 0;
			if (message->FindFloat("be:wheel_delta_y", &delta) != B_OK || delta == 0)
				break;
			if (fMouseMode != VTERM_PROP_MOUSE_NONE) {
				int button = delta > 0 ? 5 : 4;
				int32 mods = 0;
				message->FindInt32("modifiers", &mods);
				vterm_mouse_button(fTerm, button, true, _Modifier(mods));
				vterm_mouse_button(fTerm, button, false, _Modifier(mods));
			} else if (!fAltScreen) {
				int step = delta > 0 ? -3 : 3;
				_ScrollBy(step * (int)(delta > 0 ? delta : -delta));
			}
			break;
		}
		case B_VALUE_CHANGED:
			if (!fUpdatingScroll && fScrollBar != NULL && !fAltScreen) {
				int count = (int)fScrollback.size();
				fScroll = Clamp(count - (int)fScrollBar->Value(), 0, count);
				Invalidate();
			}
			break;
		case kMsgBlink:
			if (fCursorBlink && fActive) {
				fCursorOn = !fCursorOn;
				_InvalidateCursor();
			}
			break;
		default:
			BView::MessageReceived(message);
			break;
	}
}


void
TermView::WindowActivated(bool active)
{
	fActive = active;
	fCursorOn = true;
	if (fTerm != NULL) {
		if (active)
			vterm_state_focus_in(vterm_obtain_state(fTerm));
		else
			vterm_state_focus_out(vterm_obtain_state(fTerm));
	}
	_InvalidateCursor();
}


void
TermView::_CopySelection()
{
	if (!fSelActive)
		return;
	int abs1 = fSelAbs1;
	int col1 = fSelCol1;
	int abs2 = fSelAbs2;
	int col2 = fSelCol2;
	if (abs1 > abs2 || (abs1 == abs2 && col1 > col2)) {
		int swap = abs1;
		abs1 = abs2;
		abs2 = swap;
		swap = col1;
		col1 = col2;
		col2 = swap;
	}
	BString text;
	for (int abs = abs1; abs <= abs2; abs++) {
		BString line;
		std::vector<int> cols;
		_LineText(abs, &line, &cols);
		int from = 0;
		int to = line.Length();
		if (abs == abs1) {
			for (int i = 0; i < (int)cols.size(); i++) {
				if (cols[(size_t)i] >= col1) {
					from = i;
					break;
				}
				from = line.Length();
			}
		}
		if (abs == abs2) {
			to = from;
			for (int i = from; i < (int)cols.size(); i++) {
				if (cols[(size_t)i] > col2)
					break;
				to = i + 1;
			}
		}
		BString slice;
		slice.SetTo(line.String() + from, to - from);
		while (slice.Length() > 0 && slice[slice.Length() - 1] == ' ')
			slice.Truncate(slice.Length() - 1);
		text.Append(slice);
		if (abs != abs2)
			text.Append("\n", 1);
	}
	if (!be_clipboard->Lock())
		return;
	be_clipboard->Clear();
	BMessage* clip = be_clipboard->Data();
	if (clip != NULL)
		clip->AddData("text/plain", B_MIME_TYPE, text.String(), text.Length());
	be_clipboard->Commit();
	be_clipboard->Unlock();
}


void
TermView::Copy()
{
	_CopySelection();
}


void
TermView::Paste()
{
	if (fTerm == NULL || !be_clipboard->Lock())
		return;
	BMessage* clip = be_clipboard->Data();
	const void* data = NULL;
	ssize_t size = 0;
	if (clip == NULL
		|| clip->FindData("text/plain", B_MIME_TYPE, &data, &size) != B_OK) {
		be_clipboard->Unlock();
		return;
	}
	BString text((const char*)data, (int32)size);
	be_clipboard->Unlock();

	vterm_keyboard_start_paste(fTerm);
	int32 offset = 0;
	while (offset < text.Length()) {
		uint32_t cp = 0;
		int used = DecodeUtf8(text.String() + offset, text.Length() - offset, &cp);
		if (used <= 0)
			break;
		if (cp == '\n' || cp == '\r')
			vterm_keyboard_key(fTerm, VTERM_KEY_ENTER, VTERM_MOD_NONE);
		else
			vterm_keyboard_unichar(fTerm, cp, VTERM_MOD_NONE);
		offset += used;
	}
	vterm_keyboard_end_paste(fTerm);
}


void
TermView::SelectAll()
{
	int count = (int)fScrollback.size();
	int last = count + fRows - 1;
	if (last < 0)
		return;
	int cols = _LineCols(last);
	_SelectRange(0, 0, last, cols > 0 ? cols - 1 : 0);
	_CopySelection();
}


void
TermView::Clear()
{
	_ClearScrollback();
	if (fScreen != NULL)
		vterm_screen_reset(fScreen, 1);
	Invalidate();
}


bool
TermView::Find(const char* query, bool forward)
{
	if (query == NULL || query[0] == '\0' || fTerm == NULL)
		return false;
	int count = (int)fScrollback.size();
	int total = count + fRows;
	if (total <= 0)
		return false;

	int originAbs = count;
	int originCol = 0;
	if (fSelActive) {
		int abs1 = fSelAbs1;
		int col1 = fSelCol1;
		int abs2 = fSelAbs2;
		int col2 = fSelCol2;
		if (abs1 > abs2 || (abs1 == abs2 && col1 > col2)) {
			int swap = abs1;
			abs1 = abs2;
			abs2 = swap;
			swap = col1;
			col1 = col2;
			col2 = swap;
		}
		if (forward) {
			originAbs = abs2;
			originCol = col2 + 1;
		} else {
			originAbs = abs1;
			originCol = col1;
		}
	} else {
		VTermPos cursor;
		vterm_state_get_cursorpos(vterm_obtain_state(fTerm), &cursor);
		originAbs = count + cursor.row;
		originCol = cursor.col;
	}

	int start = forward ? originAbs : originAbs;
	int step = forward ? 1 : -1;
	bool wrapped = false;
	int abs = start;
	int guard = 0;
	while (guard < total * 2) {
		guard++;
		if (abs < 0 || abs >= total) {
			if (wrapped)
				break;
			wrapped = true;
			abs = forward ? 0 : total - 1;
		}
		BString line;
		std::vector<int> cols;
		_LineText(abs, &line, &cols);
		int from = 0;
		if (abs == originAbs && !wrapped) {
			if (forward) {
				for (int i = 0; i < (int)cols.size(); i++) {
					if (cols[(size_t)i] >= originCol) {
						from = i;
						break;
					}
					from = line.Length();
				}
			}
		}
		int32 at = B_ERROR;
		if (forward)
			at = line.IFindFirst(query, from);
		else {
			int32 before = line.Length();
			if (abs == originAbs && !wrapped) {
				before = 0;
				for (int i = 0; i < (int)cols.size(); i++) {
					if (cols[(size_t)i] >= originCol)
						break;
					before = i + 1;
				}
			}
			at = line.IFindLast(query, before);
		}
		if (at >= 0 && at < (int32)cols.size()) {
			ssize_t endByte = (ssize_t)at + (ssize_t)strlen(query) - 1;
			if (endByte >= (ssize_t)cols.size())
				endByte = (ssize_t)cols.size() - 1;
			_SelectRange(abs, cols[(size_t)at], abs, cols[(size_t)endByte]);
			_ScrollToAbs(abs);
			return true;
		}
		abs += step;
		if (!wrapped && ((forward && abs >= total) || (!forward && abs < 0))) {
			wrapped = true;
			abs = forward ? 0 : total - 1;
		} else if (wrapped && abs == start)
			break;
	}
	beep();
	return false;
}


void
TermView::Zoom(int direction)
{
	if (direction == 0)
		fFontSize = kDefaultFont;
	else
		fFontSize = fFontSize + (direction > 0 ? 1.0f : -1.0f);
	if (fFontSize < kMinFont)
		fFontSize = kMinFont;
	if (fFontSize > kMaxFont)
		fFontSize = kMaxFont;
	BFont font(be_fixed_font);
	font.SetSize(fFontSize);
	SetFont(&font);
	_ApplySize();
	Invalidate();
}
