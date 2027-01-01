#include "TermView.h"

#include "TermMessages.h"

#include <Beep.h>
#include <Bitmap.h>
#include <Clipboard.h>
#include <Entry.h>
#include <MenuItem.h>
#include <MessageRunner.h>
#include <OS.h>
#include <Path.h>
#include <PopUpMenu.h>
#include <ScrollBar.h>
#include <Window.h>

#include <algorithm>
#include <stdint.h>
#include <vector>

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <pwd.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <poll.h>
#include <unistd.h>
#include <sys/eventfd.h>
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


// A program may copy a screen of text through OSC 52. Larger than this is
// refused so one sequence cannot fill memory.
static const int kOscLimit = 1 << 20;
// Select all still copies every word. The picture is only the first lines,
// so a long scrollback does not become a huge bitmap.
static const int kMaxClipLines = 200;
static const int64 kMaxClipPixels = 8 * 1024 * 1024;


static BString
ShellQuote(const char* path)
{
	if (path == NULL || path[0] == '\0')
		return BString();
	bool safe = true;
	for (const unsigned char* scan = (const unsigned char*)path; *scan != 0; scan++) {
		unsigned char c = *scan;
		if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z')
			|| (c >= '0' && c <= '9') || c == '/' || c == '.'
			|| c == '_' || c == '-' || c == '+' || c == '@')
			continue;
		safe = false;
		break;
	}
	if (safe)
		return BString(path);
	BString out("'");
	for (const char* scan = path; *scan != 0; scan++) {
		if (*scan == '\n' || *scan == '\r')
			out.Append("_", 1);
		else if (*scan == '\'')
			out.Append("'\\''", 4);
		else
			out.Append(scan, 1);
	}
	out.Append("'", 1);
	return out;
}


static uint32_t
Crc32(const uint8_t* data, size_t length)
{
	uint32_t crc = 0xFFFFFFFF;
	for (size_t i = 0; i < length; i++) {
		crc ^= data[i];
		for (int bit = 0; bit < 8; bit++) {
			uint32_t mask = -(crc & 1u);
			crc = (crc >> 1) ^ (0xEDB88320u & mask);
		}
	}
	return ~crc;
}


static uint32_t
Adler32(const uint8_t* data, size_t length)
{
	uint32_t a = 1;
	uint32_t b = 0;
	for (size_t i = 0; i < length; i++) {
		a = (a + data[i]) % 65521;
		b = (b + a) % 65521;
	}
	return (b << 16) | a;
}


static void
AppendU32(std::vector<uint8_t>* out, uint32_t value)
{
	out->push_back((uint8_t)(value >> 24));
	out->push_back((uint8_t)(value >> 16));
	out->push_back((uint8_t)(value >> 8));
	out->push_back((uint8_t)value);
}


static void
AppendChunk(std::vector<uint8_t>* out, const char* type, const uint8_t* data,
	size_t length)
{
	AppendU32(out, (uint32_t)length);
	size_t start = out->size();
	out->push_back((uint8_t)type[0]);
	out->push_back((uint8_t)type[1]);
	out->push_back((uint8_t)type[2]);
	out->push_back((uint8_t)type[3]);
	if (length > 0)
		out->insert(out->end(), data, data + length);
	AppendU32(out, Crc32(out->data() + start, 4 + length));
}


// Stored-block zlib, so a pasted picture does not need libpng. The file is
// larger than a compressed PNG and every reader still opens it.
static void
AppendStoredZlib(std::vector<uint8_t>* out, const uint8_t* data, size_t length)
{
	out->push_back(0x78);
	out->push_back(0x01);
	size_t offset = 0;
	do {
		size_t chunk = length - offset;
		if (chunk > 65535)
			chunk = 65535;
		bool last = offset + chunk == length;
		out->push_back(last ? 0x01 : 0x00);
		out->push_back((uint8_t)(chunk & 0xFF));
		out->push_back((uint8_t)((chunk >> 8) & 0xFF));
		uint16_t complement = (uint16_t)~(uint16_t)chunk;
		out->push_back((uint8_t)(complement & 0xFF));
		out->push_back((uint8_t)((complement >> 8) & 0xFF));
		if (chunk > 0)
			out->insert(out->end(), data + offset, data + offset + chunk);
		offset += chunk;
	} while (offset < length);
	uint32_t sum = Adler32(data, length);
	out->push_back((uint8_t)(sum >> 24));
	out->push_back((uint8_t)(sum >> 16));
	out->push_back((uint8_t)(sum >> 8));
	out->push_back((uint8_t)sum);
}


static bool
EncodePng(const BBitmap* bitmap, std::vector<uint8_t>* png)
{
	if (bitmap == NULL || bitmap->Bits() == NULL)
		return false;
	color_space space = bitmap->ColorSpace();
	if (space != B_RGB32 && space != B_RGBA32)
		return false;
	int width = (int)bitmap->Bounds().IntegerWidth() + 1;
	int height = (int)bitmap->Bounds().IntegerHeight() + 1;
	if (width < 1 || height < 1)
		return false;
	int32 rowBytes = bitmap->BytesPerRow();
	if (rowBytes < width * 4)
		return false;
	const uint8_t* bits = (const uint8_t*)bitmap->Bits();
	std::vector<uint8_t> raw((size_t)height * (size_t)(1 + width * 3));
	for (int row = 0; row < height; row++) {
		uint8_t* dest = raw.data() + (size_t)row * (size_t)(1 + width * 3);
		dest[0] = 0;
		const uint8_t* src = bits + (size_t)row * (size_t)rowBytes;
		for (int col = 0; col < width; col++) {
			dest[1 + col * 3] = src[col * 4 + 2];
			dest[2 + col * 3] = src[col * 4 + 1];
			dest[3 + col * 3] = src[col * 4 + 0];
		}
	}
	uint8_t header[13];
	header[0] = (uint8_t)((width >> 24) & 0xFF);
	header[1] = (uint8_t)((width >> 16) & 0xFF);
	header[2] = (uint8_t)((width >> 8) & 0xFF);
	header[3] = (uint8_t)(width & 0xFF);
	header[4] = (uint8_t)((height >> 24) & 0xFF);
	header[5] = (uint8_t)((height >> 16) & 0xFF);
	header[6] = (uint8_t)((height >> 8) & 0xFF);
	header[7] = (uint8_t)(height & 0xFF);
	header[8] = 8;
	header[9] = 2;
	header[10] = 0;
	header[11] = 0;
	header[12] = 0;
	png->clear();
	static const uint8_t kSignature[8] = {
		137, 80, 78, 71, 13, 10, 26, 10
	};
	png->insert(png->end(), kSignature, kSignature + 8);
	AppendChunk(png, "IHDR", header, sizeof(header));
	std::vector<uint8_t> zlib;
	AppendStoredZlib(&zlib, raw.data(), raw.size());
	AppendChunk(png, "IDAT", zlib.data(), zlib.size());
	AppendChunk(png, "IEND", NULL, 0);
	return true;
}


static bool
WriteTempFile(const uint8_t* bytes, size_t length, const char* extension,
	BString* path)
{
	char name[] = "/tmp/kanso-term-XXXXXX";
	int fd = mkstemp(name);
	if (fd < 0)
		return false;
	close(fd);
	unlink(name);
	BString final(name);
	final.Append(extension);
	fd = open(final.String(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
	if (fd < 0)
		return false;
	size_t offset = 0;
	while (offset < length) {
		ssize_t wrote = write(fd, bytes + offset, length - offset);
		if (wrote < 0) {
			if (errno == EINTR)
				continue;
			close(fd);
			unlink(final.String());
			return false;
		}
		offset += (size_t)wrote;
	}
	if (close(fd) != 0) {
		unlink(final.String());
		return false;
	}
	*path = final;
	return true;
}


static bool
ClipHasImage(const BMessage* clip)
{
	if (clip == NULL)
		return false;
	const char* names[] = {
		"image/bitmap",
		"image/x-be-bitmap",
		"image/x-vnd.Be-bitmap",
		NULL
	};
	for (int i = 0; names[i] != NULL; i++) {
		if (clip->HasMessage(names[i]))
			return true;
		const void* data = NULL;
		ssize_t size = 0;
		if (clip->FindData(names[i], B_MESSAGE_TYPE, &data, &size) == B_OK
			&& size > 0)
			return true;
	}
	const void* png = NULL;
	ssize_t pngSize = 0;
	if (clip->FindData("image/png", B_MIME_TYPE, &png, &pngSize) == B_OK
		&& pngSize > 0)
		return true;
	return false;
}


static BBitmap*
BitmapFromMessage(BMessage* archived)
{
	if (archived == NULL)
		return NULL;
	BBitmap* bitmap = new BBitmap(archived);
	if (bitmap->InitCheck() == B_OK && bitmap->Bits() != NULL)
		return bitmap;
	delete bitmap;
	return NULL;
}


static BBitmap*
BitmapFromClip(const BMessage* clip)
{
	if (clip == NULL)
		return NULL;
	const char* names[] = {
		"image/bitmap",
		"image/x-be-bitmap",
		"image/x-vnd.Be-bitmap",
		NULL
	};
	for (int i = 0; names[i] != NULL; i++) {
		BMessage archived;
		if (clip->FindMessage(names[i], &archived) == B_OK) {
			BBitmap* bitmap = BitmapFromMessage(&archived);
			if (bitmap != NULL)
				return bitmap;
		}
		const void* data = NULL;
		ssize_t size = 0;
		if (clip->FindData(names[i], B_MESSAGE_TYPE, &data, &size) != B_OK
			|| data == NULL || size <= 0)
			continue;
		BMessage flat;
		if (flat.Unflatten(data, (size_t)size) != B_OK)
			continue;
		BBitmap* bitmap = BitmapFromMessage(&flat);
		if (bitmap != NULL)
			return bitmap;
	}
	return NULL;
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


void
TermLock::lock()
{
	std::unique_lock<std::mutex> guard(fMutex);
	uint64 turn = fNext++;
	fTurn.wait(guard, [&] { return fServing == turn; });
}


void
TermLock::unlock()
{
	{
		std::lock_guard<std::mutex> guard(fMutex);
		fServing++;
	}
	fTurn.notify_all();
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
	fViewWidth(0),
	fViewHeight(0),
	fFontSize(kDefaultFont),
	// Fixed. Appearance's light and dark document colours stay out of this view.
	fFg(MakeRgb(244, 244, 242)),
	fBg(MakeRgb(11, 16, 25)),
	fAltScreen(false),
	fMouseMode(VTERM_PROP_MOUSE_NONE),
	fCursorShape(VTERM_PROP_CURSORSHAPE_BLOCK),
	fCursorVisible(true),
	fCursorBlink(false),
	fCursorOn(true),
	fActive(true),
	fDirty(true),
	fAttached(false),
	fShown(true),
	fSync(false),
	fSyncStart(0),
	fHolding(false),
	fUpdatingScroll(false),
	fScrollBar(NULL),
	fBlink(NULL),
	fShellThread(-1),
	fDrawThread(-1),
	fQuit(false),
	fWakeFd(eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK)),
	fHasNews(false),
	fToldWindow(false),
	fFd(-1),
	fPid(-1),
	fSelecting(false),
	fSelActive(false),
	fSelAbs1(0),
	fSelCol1(0),
	fSelAbs2(0),
	fSelCol2(0),
	fCopyOnUp(false),
	fAppButton(0),
	fAppSelecting(false),
	fOscOverflow(false)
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
		// The draw thread compares whole screens, so damage is not needed.
		NULL,
		NULL,
		NULL,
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

	VTermColor fg;
	VTermColor bg;
	vterm_color_rgb(&fg, fFg.red, fFg.green, fFg.blue);
	vterm_color_rgb(&bg, fBg.red, fBg.green, fBg.blue);
	vterm_screen_set_default_colors(fScreen, &fg, &bg);
	// After the colours. The reset copies them into the pen, and a program
	// that restores a saved cursor gets that pen back.
	vterm_screen_reset(fScreen, 1);

	static const VTermSelectionCallbacks kSelectionCallbacks = {
		&TermView::_SelectionSetThunk,
		&TermView::_SelectionQueryThunk
	};
	vterm_state_set_selection_callbacks(vterm_obtain_state(fTerm),
		&kSelectionCallbacks, this, fSelectionBuf, sizeof(fSelectionBuf));
}


TermView::~TermView()
{
	delete fBlink;
	fBlink = NULL;
	_Stop();
	if (fTerm != NULL)
		vterm_free(fTerm);
	if (fWakeFd >= 0)
		close(fWakeFd);
}


void
TermView::AttachedToWindow()
{
	BView::AttachedToWindow();
	// BTabView removes this page while another tab is selected, then adds it
	// again on the way back. The shell and the two threads belong to the view
	// and go on meanwhile. A second attach must not open another pty.
	MakeFocus(true);
	_ApplySize();
	bool start;
	{
		std::lock_guard<TermLock> guard(fLock);
		fWindow = BMessenger(Window());
		fAttached = true;
		fShown = true;
		start = fDrawThread < 0;
	}
	if (start) {
		BString error;
		if (!_Spawn(&error) && error.Length() > 0)
			PushBytes(error.String(), error.Length());
		fShellThread = spawn_thread(&_ShellEntry, "terminal shell",
			B_NORMAL_PRIORITY, this);
		fDrawThread = spawn_thread(&_DrawEntry, "terminal draw",
			B_DISPLAY_PRIORITY, this);
		if (fShellThread >= 0)
			resume_thread(fShellThread);
		if (fDrawThread >= 0)
			resume_thread(fDrawThread);
	}
	if (fBlink == NULL)
		fBlink = new BMessageRunner(BMessenger(this), new BMessage(kMsgBlink), 500000);
	_UpdateScrollBar();
	std::lock_guard<TermLock> guard(fLock);
	_Changed();
}


void
TermView::DetachedFromWindow()
{
	delete fBlink;
	fBlink = NULL;
	{
		std::lock_guard<TermLock> guard(fLock);
		fAttached = false;
	}
	BView::DetachedFromWindow();
}


void
TermView::SetScrollBar(BScrollBar* bar)
{
	// The bar counts lines. It must not target this view: BScrollBar scrolls
	// its target by the value in pixels, so every saved line would push the
	// whole screen up by one pixel.
	fScrollBar = bar;
}


void
TermView::ScrollBarMoved(float value)
{
	if (fUpdatingScroll)
		return;
	std::lock_guard<TermLock> guard(fLock);
	if (fAltScreen)
		return;
	int count = (int)fScrollback.size();
	int scroll = Clamp(count - (int)value, 0, count);
	if (scroll == fScroll)
		return;
	fScroll = scroll;
	_Changed();
}


// Asks app_server, so not under fLock. Only the window thread changes these.
void
TermView::_MeasureFont()
{
	font_height height;
	GetFontHeight(&height);
	float ascent = ceilf(height.ascent);
	float cellHeight = ascent + ceilf(height.descent) + ceilf(height.leading);
	float cellWidth = StringWidth("M");
	std::lock_guard<TermLock> guard(fLock);
	fAscent = ascent;
	fCellHeight = cellHeight < 1 ? 1 : cellHeight;
	fCellWidth = cellWidth < 1 ? 1 : cellWidth;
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
	std::lock_guard<TermLock> guard(fLock);
	fViewWidth = Bounds().Width();
	fViewHeight = Bounds().Height();
	_Changed();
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
	_ScrollChanged();
}


void
TermView::FrameResized(float, float)
{
	_ApplySize();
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


bool
TermView::_Spawn(BString* error)
{
	if (fFd >= 0 || fPid > 0)
		return true;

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
		*error = "No pseudo terminal is available.";
		return false;
	}
	if (grantpt(master) != 0 || unlockpt(master) != 0) {
		close(master);
		*error = "Could not unlock the pseudo terminal.";
		return false;
	}
	char name[64];
	if (ptsname_r(master, name, sizeof(name)) != 0) {
		close(master);
		*error = "Could not name the pseudo terminal.";
		return false;
	}

	struct winsize size;
	memset(&size, 0, sizeof(size));
	size.ws_row = fRows;
	size.ws_col = fCols;
	ioctl(master, TIOCSWINSZ, &size);

	pid_t pid = fork();
	if (pid < 0) {
		close(master);
		*error = "Could not start the shell.";
		return false;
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
		// The child inherits every open descriptor, including the other
		// tab's pty master and the app_server socket. posix_openpt's
		// O_CLOEXEC is not reliable, so close them before the shell runs.
		close_range(3, ~0U, 0);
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
	return true;
}


// Ends a shell without keeping the window waiting for it.
static int32
ReapShell(void* data)
{
	pid_t pid = (pid_t)(addr_t)data;
	for (int i = 0; i < 30; i++) {
		if (waitpid(pid, NULL, WNOHANG) != 0)
			return 0;
		usleep(10000);
	}
	kill(-pid, SIGKILL);
	waitpid(pid, NULL, 0);
	return 0;
}


void
TermView::_Stop()
{
	{
		std::lock_guard<TermLock> guard(fLock);
		fQuit = true;
		fWork.notify_all();
	}
	_WakeShell();
	status_t result;
	if (fShellThread >= 0)
		wait_for_thread(fShellThread, &result);
	if (fDrawThread >= 0)
		wait_for_thread(fDrawThread, &result);
	fShellThread = -1;
	fDrawThread = -1;
	if (fFd >= 0) {
		close(fFd);
		fFd = -1;
	}
	if (fPid > 0) {
		kill(-fPid, SIGHUP);
		thread_id reaper = spawn_thread(&ReapShell, "terminal reaper",
			B_LOW_PRIORITY, (void*)(addr_t)fPid);
		if (reaper >= 0)
			resume_thread(reaper);
		fPid = -1;
	}
}


int32
TermView::_ShellEntry(void* user)
{
	static_cast<TermView*>(user)->_ShellLoop();
	return 0;
}


int32
TermView::_DrawEntry(void* user)
{
	static_cast<TermView*>(user)->_DrawLoop();
	return 0;
}


void
TermView::_WakeShell()
{
	uint64_t one = 1;
	if (fWakeFd >= 0)
		(void)!write(fWakeFd, &one, sizeof(one));
}


// Everything between the pty and libvterm. Waits for the shell, for keys to
// send, and for nothing else.
void
TermView::_ShellLoop()
{
	// Small, because a key has to wait for the piece that is being read.
	static const size_t kChunk = 8192;
	std::vector<char> buffer(kChunk);
	for (;;) {
		int fd;
		bool sending;
		bool retry;
		{
			std::lock_guard<TermLock> guard(fLock);
			if (fQuit)
				return;
			// The window's queue was full.
			if (fHasNews && !fToldWindow)
				_Tell();
			retry = fHasNews && !fToldWindow;
			fd = fFd;
			sending = !fToShell.empty();
		}

		struct pollfd fds[2];
		fds[0].fd = fWakeFd;
		fds[0].events = POLLIN;
		fds[0].revents = 0;
		fds[1].fd = fd;
		fds[1].events = (short)(POLLIN | (sending ? POLLOUT : 0));
		fds[1].revents = 0;
		if (poll(fds, 2, retry ? 20 : -1) < 0 && errno != EINTR)
			snooze(10000);
		if ((fds[0].revents & POLLIN) != 0) {
			uint64_t count;
			(void)!read(fWakeFd, &count, sizeof(count));
		}
		if (fd < 0)
			continue;

		if ((fds[1].revents & POLLOUT) != 0) {
			std::lock_guard<TermLock> guard(fLock);
			ssize_t wrote = write(fd, fToShell.data(), fToShell.size());
			if (wrote > 0)
				fToShell.erase(0, (size_t)wrote);
		}
		if ((fds[1].revents & (POLLIN | POLLHUP | POLLERR)) == 0)
			continue;

		size_t have = 0;
		bool ended = false;
		while (have < kChunk) {
			ssize_t got = read(fd, buffer.data() + have, kChunk - have);
			if (got > 0) {
				have += (size_t)got;
				continue;
			}
			if (got < 0 && errno == EINTR)
				continue;
			// Linux reports a hung-up pty master as EIO, not end of file.
			ended = got == 0 || (errno != EAGAIN && errno != EWOULDBLOCK);
			break;
		}
		PushBytes(buffer.data(), have);
		if (ended) {
			std::lock_guard<TermLock> guard(fLock);
			close(fFd);
			fFd = -1;
			fToShell.clear();
			fNews.exited = true;
			_Tell();
		}
	}
}


// Everything between libvterm and the picture. fLock is held for the snapshot
// and not while drawing.
void
TermView::_DrawLoop()
{
	static const bigtime_t kFrameTime = 16000;
	// A program writes a screen in pieces. This is time for the rest of it.
	static const bigtime_t kSettle = 1500;
	// A covered or minimized window does not draw. Its picture still has to be
	// fairly new when it comes back.
	static const int kHiddenWait = 250;

	TermFrame frame;
	bigtime_t last = 0;
	while (true) {
		{
			std::unique_lock<TermLock> guard(fLock);
			fWork.wait(guard, [&] {
				return fQuit || (fAttached && (fDirty || fHolding));
			});
			if (!fQuit && !fShown) {
				fWork.wait_for(guard, std::chrono::milliseconds(kHiddenWait),
					[&] { return fQuit || fShown; });
			}
			if (fQuit)
				return;
		}
		bigtime_t wait = std::max(kSettle, last + kFrameTime - system_time());
		snooze(wait);

		{
			std::unique_lock<TermLock> guard(fLock);
			if (fSync && !fHolding) {
				// In the middle of a frame. A program that stops there must
				// not freeze the view.
				bigtime_t left = fSyncStart + kSyncLimit - system_time();
				if (left > 0) {
					fWork.wait_for(guard, std::chrono::microseconds(left),
						[&] { return fQuit || !fSync || fHolding; });
				}
				if (fSync && !fHolding
					&& system_time() >= fSyncStart + kSyncLimit)
					fSync = false;
			}
			if (fQuit)
				return;
			if (fSync && !fHolding)
				continue;
			if (fSync) {
				std::swap(frame, fHeld);
			} else {
				_Capture(&frame);
				fDirty = false;
			}
			fHolding = false;
		}

		last = system_time();
		BRect changed;
		if (!fCanvas.Update(frame, &changed)) {
			// No memory for the picture, or no room for one. Try again later.
			snooze(100000);
			std::lock_guard<TermLock> guard(fLock);
			fDirty = true;
			continue;
		}
		if (changed.IsValid()) {
			std::lock_guard<TermLock> guard(fLock);
			fNews.changed = fNews.changed.IsValid()
				? (fNews.changed | changed) : changed;
			fShown = false;
			_Tell();
		}
	}
}


// The terminal is not what was drawn last. fLock is held.
void
TermView::_Changed()
{
	fDirty = true;
	fWork.notify_all();
}


// There is something in fNews. One message is enough until the window has
// looked. Never waits: the window may be waiting for fLock. fLock is held.
void
TermView::_Tell()
{
	fHasNews = true;
	if (fToldWindow)
		return;
	BMessage message(kMsgNews);
	message.AddPointer("view", this);
	fToldWindow = fWindow.SendMessage(&message, (BHandler*)NULL, 0) == B_OK;
	if (!fToldWindow && find_thread(NULL) != fShellThread)
		_WakeShell();
}


void
TermView::TakeNews(TermNews* news)
{
	{
		std::lock_guard<TermLock> guard(fLock);
		*news = fNews;
		fNews = TermNews();
		fHasNews = false;
		fToldWindow = false;
	}
	if (news->changed.IsValid())
		Invalidate(news->changed);
	if (news->scrolled)
		_UpdateScrollBar();
	if (news->copied)
		_CommitText(news->copy);
	if (news->asked)
		_SelectionQuery(news->askedMask);
	if (news->bell)
		beep();
}


// For the shell. The shell thread sends it, so a program that does not read
// its input cannot block the window. fLock is held.
void
TermView::_WritePty(const char* bytes, size_t length)
{
	if (fFd < 0 || bytes == NULL || length == 0)
		return;
	// With something left to send, the shell thread is awake already.
	bool wake = fToShell.empty();
	fToShell.append(bytes, length);
	if (wake)
		_WakeShell();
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
	std::lock_guard<TermLock> guard(fLock);
	vterm_input_write(fTerm, (const char*)data, length);
	vterm_screen_flush_damage(fScreen);
	_Changed();
}


// fLock is held.
void
TermView::_ScrollChanged()
{
	fNews.scrolled = true;
	_Tell();
}


// On the window thread, without fLock: the bar calls ScrollBarMoved().
void
TermView::_UpdateScrollBar()
{
	if (fScrollBar == NULL)
		return;
	int count;
	int scroll;
	int rows;
	{
		std::lock_guard<TermLock> guard(fLock);
		count = fAltScreen ? 0 : (int)fScrollback.size();
		scroll = fScroll;
		rows = fRows;
	}
	fUpdatingScroll = true;
	fScrollBar->SetRange(0, count);
	float total = (float)(count + rows);
	fScrollBar->SetProportion(total <= 0 ? 1.0f : (float)rows / total);
	fScrollBar->SetSteps(1, rows > 1 ? rows - 1 : 1);
	fScrollBar->SetValue(count - scroll);
	fUpdatingScroll = false;
}


void
TermView::_ScrollBy(int lines)
{
	int count = (int)fScrollback.size();
	fScroll = Clamp(fScroll + lines, 0, count);
	_ScrollChanged();
	_Changed();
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
	_ScrollChanged();
	_Changed();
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
	_Changed();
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


// fLock is held.
void
TermView::_SetSync(bool on)
{
	if (on == fSync)
		return;
	if (on) {
		// Keep the last complete screen. The draw thread shows that one until
		// the frame ends. One that it has not fetched yet is new enough: a
		// program can send thousands of frames for each one that is drawn.
		if (!fHolding) {
			_Capture(&fHeld);
			fHolding = true;
		}
		fSyncStart = system_time();
	}
	fSync = on;
	_Changed();
}


// Painting straight into the window shows the cleared background before the
// text. The window only ever gets finished pixels from the canvas.
void
TermView::Draw(BRect updateRect)
{
	BRect covered = fCanvas.Show(this, updateRect);
	// The window grew and the draw thread has not caught up yet.
	SetLowColor(fBg);
	if (!covered.IsValid())
		FillRect(updateRect, B_SOLID_LOW);
	else {
		if (updateRect.right > covered.right) {
			FillRect(BRect(std::max(updateRect.left, covered.right + 1),
				updateRect.top, updateRect.right, updateRect.bottom),
				B_SOLID_LOW);
		}
		if (updateRect.bottom > covered.bottom) {
			FillRect(BRect(updateRect.left,
				std::max(updateRect.top, covered.bottom + 1),
				updateRect.right, updateRect.bottom), B_SOLID_LOW);
		}
	}
	std::lock_guard<TermLock> guard(fLock);
	fShown = true;
	fWork.notify_all();
}


// The glyph is zeroed or the empty one of TermFrame::SetGrid(). fLock is held.
void
TermView::_FillGlyph(TermGlyph* glyph, int abs, int col, bool markSelection) const
{
	VTermScreenCell cell;
	bool swap = false;
	if (_GetCell(abs, col, &cell)) {
		if (cell.width == 0 || cell.chars[0] == (uint32_t)-1) {
			glyph->width = 0;
			return;
		}
		glyph->width = cell.width > 1 ? 2 : 1;
		for (int i = 0; i < VTERM_MAX_CHARS_PER_CELL && cell.chars[i] != 0; i++)
			glyph->chars[i] = cell.chars[i];
		glyph->fg = CellRgb(fScreen, cell.fg, fFg);
		glyph->bg = CellRgb(fScreen, cell.bg, fBg);
		if (cell.attrs.bold || cell.attrs.italic) {
			glyph->face = (cell.attrs.bold ? B_BOLD_FACE : 0)
				| (cell.attrs.italic ? B_ITALIC_FACE : 0);
		}
		glyph->underline = cell.attrs.underline;
		if (cell.attrs.strike)
			glyph->flags |= TermGlyph::kStrike;
		if (cell.attrs.conceal)
			glyph->flags |= TermGlyph::kConceal;
		swap = cell.attrs.reverse;
	}
	if (markSelection && _Selected(abs, col))
		swap = !swap;
	if (swap)
		std::swap(glyph->fg, glyph->bg);
}


// fLock is held.
void
TermView::_Capture(TermFrame* frame) const
{
	frame->width = (int)ceilf(fViewWidth) + 1;
	frame->height = (int)ceilf(fViewHeight) + 1;
	frame->cellWidth = fCellWidth;
	frame->cellHeight = fCellHeight;
	frame->ascent = fAscent;
	frame->fontSize = fFontSize;
	frame->fg = fFg;
	frame->bg = fBg;
	frame->SetGrid(fRows, fCols);
	int top = (int)fScrollback.size() - fScroll;
	for (int row = 0; row < fRows; row++) {
		TermGlyph* line = frame->Row(row);
		for (int col = 0; col < fCols; col++)
			_FillGlyph(&line[col], top + row, col, true);
	}

	if (fScroll != 0 || !fCursorVisible || !fCursorOn || !fActive)
		return;
	VTermPos cursor;
	vterm_state_get_cursorpos(vterm_obtain_state(fTerm), &cursor);
	if (cursor.row < 0 || cursor.row >= fRows || cursor.col < 0
		|| cursor.col >= fCols)
		return;
	TermGlyph& glyph = frame->Row(cursor.row)[cursor.col];
	if (fCursorShape == VTERM_PROP_CURSORSHAPE_BLOCK)
		std::swap(glyph.fg, glyph.bg);
	else if (fCursorShape == VTERM_PROP_CURSORSHAPE_UNDERLINE)
		glyph.flags |= TermGlyph::kCursorUnderline;
	else
		glyph.flags |= TermGlyph::kCursorBar;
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
	_ScrollChanged();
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
	_ScrollChanged();
	return 1;
}


void
TermView::_ClearScrollback()
{
	fScrollback.clear();
	fScroll = 0;
	fSelActive = false;
	_ScrollChanged();
	_Changed();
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
			if (val->string.final) {
				fNews.titled = true;
				fNews.title = fTitle;
				_Tell();
			}
			return 1;
		case VTERM_PROP_CURSORVISIBLE:
			fCursorVisible = val->boolean;
			_Changed();
			return 1;
		case VTERM_PROP_CURSORBLINK:
			fCursorBlink = val->boolean;
			fCursorOn = true;
			return 1;
		case VTERM_PROP_CURSORSHAPE:
			fCursorShape = val->number;
			_Changed();
			return 1;
		case VTERM_PROP_MOUSE:
			fMouseMode = val->number;
			if (fMouseMode == VTERM_PROP_MOUSE_NONE)
				_ForgetAppSelection();
			return 1;
		case VTERM_PROP_SYNCOUTPUT:
			_SetSync(val->boolean);
			return 1;
		case VTERM_PROP_ALTSCREEN:
			fAltScreen = val->boolean;
			_ForgetAppSelection();
			fScroll = 0;
			fSelActive = false;
			_ScrollChanged();
			_Changed();
			return 1;
		default:
			return 1;
	}
}


int
TermView::_SetTermPropThunk(VTermProp prop, VTermValue* val, void* user)
{
	return static_cast<TermView*>(user)->_SetTermProp(prop, val);
}


int
TermView::_BellThunk(void* user)
{
	TermView* view = static_cast<TermView*>(user);
	view->fNews.bell = true;
	view->_Tell();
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


// The keys as they are printed, whatever the keymap makes of them.
enum {
	kCtrlDown	= 0x01,
	kAltDown	= 0x02
};


static key_map* sKeyMap;
static char* sKeyChars;


static void
LoadKeyMap()
{
	free(sKeyMap);
	free(sKeyChars);
	sKeyMap = NULL;
	sKeyChars = NULL;
	get_key_map(&sKeyMap, &sKeyChars);
}


static int
PhysicalKeys(int32 mods)
{
	if (sKeyMap == NULL)
		LoadKeyMap();
	if (sKeyMap == NULL) {
		return ((mods & B_COMMAND_KEY) != 0 ? kCtrlDown : 0)
			| ((mods & (B_CONTROL_KEY | B_OPTION_KEY)) != 0 ? kAltDown : 0);
	}

	const struct {
		int32	bit;
		uint32	key;
	} kKeys[] = {
		{B_LEFT_COMMAND_KEY, sKeyMap->left_command_key},
		{B_RIGHT_COMMAND_KEY, sKeyMap->right_command_key},
		{B_LEFT_CONTROL_KEY, sKeyMap->left_control_key},
		{B_RIGHT_CONTROL_KEY, sKeyMap->right_control_key},
		{B_LEFT_OPTION_KEY, sKeyMap->left_option_key},
		{B_RIGHT_OPTION_KEY, sKeyMap->right_option_key}
	};
	int down = 0;
	for (const auto& key : kKeys) {
		if ((mods & key.bit) == 0)
			continue;
		if (key.key == 0x5c || key.key == 0x60)
			down |= kCtrlDown;
		else if (key.key != 0x5f || (key.bit & B_RIGHT_OPTION_KEY) == 0) {
			// Alt, or a Windows key. A right Alt that is Option is AltGr:
			// it picks a character and is no modifier of its own.
			down |= kAltDown;
		}
	}
	return down;
}


/*!	Whether the key types a character. Arrows, Home and such have bytes below
	0x20 as well, and Ctrl+Left must not turn into Ctrl+\.
*/
static bool
IsTextKey(int32 key)
{
	if (sKeyMap == NULL || sKeyChars == NULL || key < 0 || key >= 128)
		return true;
	int32 offset = sKeyMap->normal_map[key];
	return sKeyChars[offset] != 0
		&& (unsigned char)sKeyChars[offset + 1] >= 0x20
		&& (unsigned char)sKeyChars[offset + 1] != B_DELETE;
}


bool
TermView::TakesKey(BMessage* message)
{
	int32 mods = message->GetInt32("modifiers", 0);
	int32 key = message->GetInt32("key", 0);
	if ((mods & (B_COMMAND_KEY | B_CONTROL_KEY)) == 0 || key <= 0 || key >= 128)
		return false;

	int down = PhysicalKeys(mods);
	// Ctrl+Alt is for the window: minimize, zoom and so on.
	if ((down & (kCtrlDown | kAltDown)) == (kCtrlDown | kAltDown))
		return false;
	if ((down & kCtrlDown) != 0) {
		// Ctrl+Escape opens the menu. Where Ctrl is Control and not the
		// shortcut key, Ctrl+Tab and Ctrl+` switch between programs.
		if (key == 0x01 || ((mods & B_CONTROL_KEY) != 0
				&& (key == 0x26 || key == 0x11)))
			return false;
	} else if ((down & kAltDown) != 0) {
		// Where Alt is the shortcut key, its keys stay the window's. Else
		// only Alt+Tab, Alt+` and Alt+F4 are.
		if ((mods & B_COMMAND_KEY) != 0 || key == 0x26 || key == 0x11
			|| key == B_F4_KEY)
			return false;
	} else
		return false;

	if (sKeyMap == NULL || sKeyChars == NULL)
		return false;

	// Ctrl makes control characters, Alt leaves the plain one and is sent
	// along as Meta. The event has it the other way round.
	bool shift = (mods & B_SHIFT_KEY) != 0;
	bool caps = (mods & B_CAPS_LOCK) != 0;
	int32 offset;
	if ((down & kCtrlDown) != 0 && !shift)
		offset = sKeyMap->control_map[key];
	else if (shift)
		offset = caps ? sKeyMap->caps_shift_map[key] : sKeyMap->shift_map[key];
	else
		offset = caps ? sKeyMap->caps_map[key] : sKeyMap->normal_map[key];
	int length = (unsigned char)sKeyChars[offset];
	if ((down & kCtrlDown) != 0 && !shift
		&& (length == 0 || !IsTextKey(key)
			|| sKeyChars[sKeyMap->normal_map[key] + 1] == '-')) {
		// Keys without a control character, and Ctrl+-, which is zoom.
		offset = sKeyMap->normal_map[key];
		length = (unsigned char)sKeyChars[offset];
	}
	if (length == 0 || length > 4)
		return false;

	char bytes[5];
	memcpy(bytes, sKeyChars + offset + 1, length);
	bytes[length] = '\0';
	message->RemoveName("bytes");
	message->AddString("bytes", bytes);
	return true;
}


VTermModifier
TermView::_Modifier(int32 mods) const
{
	int down = PhysicalKeys(mods);
	int mask = VTERM_MOD_NONE;
	if ((mods & B_SHIFT_KEY) != 0)
		mask |= VTERM_MOD_SHIFT;
	if ((down & kAltDown) != 0)
		mask |= VTERM_MOD_ALT;
	if ((down & kCtrlDown) != 0)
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
	bool ctrl = (PhysicalKeys(mods) & kCtrlDown) != 0;

	if (ctrl && numBytes == 1) {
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

	std::lock_guard<TermLock> guard(fLock);
	if (numBytes >= 1 && (unsigned char)bytes[0] == B_FUNCTION_KEY) {
		if (rawKey >= B_F1_KEY && rawKey <= B_F12_KEY) {
			int number = rawKey - B_F1_KEY + 1;
			vterm_keyboard_key(fTerm, (VTermKey)VTERM_KEY_FUNCTION(number),
				_Modifier(mods));
			return;
		}
	}

	if (ctrl && numBytes == 1 && (unsigned char)bytes[0] < 0x20
		&& IsTextKey(rawKey)) {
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
	bool shift = (mods & B_SHIFT_KEY) != 0;
	bool right = (buttons & B_SECONDARY_MOUSE_BUTTON) != 0;
	bool mouse;
	{
		std::lock_guard<TermLock> guard(fLock);
		mouse = fMouseMode != VTERM_PROP_MOUSE_NONE;
	}
	// Right-click is the menu, including while a program tracks the mouse.
	// Shift+right-click is the one gesture that still goes to the program.
	if (right && !(mouse && shift)) {
		_ShowContextMenu(where);
		return;
	}
	// Shift+drag and Shift+middle stay here. Every other click is the program's.
	if (mouse && (!shift || right)) {
		std::lock_guard<TermLock> guard(fLock);
		int abs = 0;
		int col = 0;
		if (!_CellAt(where, &abs, &col))
			return;
		int button = 1;
		if (right)
			button = 3;
		else if ((buttons & B_TERTIARY_MOUSE_BUTTON) != 0)
			button = 2;
		if (button == 1) {
			// The program starts its own selection, so an older one is over.
			_ForgetAppSelection();
			fAppSelecting = true;
			if (fSelActive) {
				fSelActive = false;
				_Changed();
			}
		}
		vterm_mouse_move(fTerm, abs - ((int)fScrollback.size() - fScroll), col,
			_Modifier(mods));
		vterm_mouse_button(fTerm, button, true, _Modifier(mods));
		fAppButton = button;
		SetMouseEventMask(B_POINTER_EVENTS, B_LOCK_WINDOW_FOCUS);
		return;
	}

	if ((buttons & B_TERTIARY_MOUSE_BUTTON) != 0) {
		Paste();
		return;
	}
	std::lock_guard<TermLock> guard(fLock);
	int abs = 0;
	int col = 0;
	if (!_CellAt(where, &abs, &col))
		return;
	_ForgetAppSelection();
	fCopyOnUp = true;
	if (clicks >= 3)
		_SelectLine(abs);
	else if (clicks == 2)
		_SelectWord(abs, col);
	else {
		fSelecting = true;
		fSelActive = false;
		fSelAbs1 = fSelAbs2 = abs;
		fSelCol1 = fSelCol2 = col;
		_Changed();
	}
	SetMouseEventMask(B_POINTER_EVENTS, B_LOCK_WINDOW_FOCUS);
}


void
TermView::MouseMoved(BPoint where, uint32, const BMessage*)
{
	std::lock_guard<TermLock> guard(fLock);
	int abs = 0;
	int col = 0;
	if (fSelecting) {
		if (!_CellAt(where, &abs, &col))
			return;
		if (abs == fSelAbs2 && col == fSelCol2)
			return;
		fSelAbs2 = abs;
		fSelCol2 = col;
		fSelActive = fSelAbs1 != fSelAbs2 || fSelCol1 != fSelCol2;
		_Changed();
		return;
	}
	// A word or line click owns the gesture until mouse-up. Do not also
	// report that move to the program.
	if (fCopyOnUp)
		return;
	if (!_CellAt(where, &abs, &col))
		return;
	int32 mods = 0;
	if (Window() != NULL && Window()->CurrentMessage() != NULL)
		Window()->CurrentMessage()->FindInt32("modifiers", &mods);
	if (fMouseMode != VTERM_PROP_MOUSE_NONE && fTerm != NULL) {
		int row = abs - ((int)fScrollback.size() - fScroll);
		vterm_mouse_move(fTerm, row, col, _Modifier(mods));
	}
}


void
TermView::MouseUp(BPoint where)
{
	int32 mods = 0;
	if (Window() != NULL && Window()->CurrentMessage() != NULL)
		Window()->CurrentMessage()->FindInt32("modifiers", &mods);
	std::unique_lock<TermLock> guard(fLock);
	if (fAppButton != 0) {
		int button = fAppButton;
		fAppButton = 0;
		if (fTerm == NULL || fCellWidth < 1.0f || fCellHeight < 1.0f)
			return;
		int abs = 0;
		int col = 0;
		if (!_CellAt(where, &abs, &col)) {
			int row = Clamp((int)(where.y / fCellHeight), 0, fRows - 1);
			col = Clamp((int)(where.x / fCellWidth), 0, fCols - 1);
			abs = (int)fScrollback.size() - fScroll + row;
		}
		int row = abs - ((int)fScrollback.size() - fScroll);
		vterm_mouse_move(fTerm, row, col, _Modifier(mods));
		vterm_mouse_button(fTerm, button, false, _Modifier(mods));
		return;
	}
	bool copy = fCopyOnUp;
	fSelecting = false;
	fCopyOnUp = false;
	copy = copy && fSelActive;
	guard.unlock();
	if (copy)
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
			std::lock_guard<TermLock> guard(fLock);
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
		case kMsgBlink:
		{
			std::lock_guard<TermLock> guard(fLock);
			if (fCursorBlink && fActive) {
				fCursorOn = !fCursorOn;
				_Changed();
			}
			break;
		}
		case B_SIMPLE_DATA:
		case B_REFS_RECEIVED:
		case B_MIME_DATA:
			_Drop(message);
			break;
		default:
			BView::MessageReceived(message);
			break;
	}
}


void
TermView::WindowActivated(bool active)
{
	if (active) {
		// The Keymap panel may have been used in the meantime.
		LoadKeyMap();
	}
	std::lock_guard<TermLock> guard(fLock);
	fActive = active;
	fCursorOn = true;
	if (fTerm != NULL) {
		if (active)
			vterm_state_focus_in(vterm_obtain_state(fTerm));
		else
			vterm_state_focus_out(vterm_obtain_state(fTerm));
	}
	_Changed();
}


void
TermView::_SelectionBounds(int* abs1, int* col1, int* abs2, int* col2) const
{
	*abs1 = fSelAbs1;
	*col1 = fSelCol1;
	*abs2 = fSelAbs2;
	*col2 = fSelCol2;
	if (*abs1 > *abs2 || (*abs1 == *abs2 && *col1 > *col2)) {
		int swap = *abs1;
		*abs1 = *abs2;
		*abs2 = swap;
		swap = *col1;
		*col1 = *col2;
		*col2 = swap;
	}
}


void
TermView::_CopySelection()
{
	if (be_clipboard == NULL)
		return;
	std::unique_lock<TermLock> guard(fLock);
	if (!fSelActive)
		return;
	int abs1 = 0;
	int col1 = 0;
	int abs2 = 0;
	int col2 = 0;
	_SelectionBounds(&abs1, &col1, &abs2, &col2);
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
	guard.unlock();
	// Draw before taking the clipboard lock. The offscreen view talks to
	// the app server, and the clipboard lock must stay short.
	BBitmap* bitmap = _SelectionBitmap();
	if (!be_clipboard->Lock()) {
		delete bitmap;
		return;
	}
	be_clipboard->Clear();
	BMessage* clip = be_clipboard->Data();
	if (clip != NULL) {
		clip->AddData("text/plain", B_MIME_TYPE, text.String(), text.Length());
		if (bitmap != NULL) {
			BMessage archive;
			if (bitmap->Archive(&archive) == B_OK) {
				clip->AddMessage("image/bitmap", &archive);
				clip->AddMessage("image/x-be-bitmap", &archive);
				clip->AddMessage("image/x-vnd.Be-bitmap", &archive);
			}
		}
	}
	be_clipboard->Commit();
	be_clipboard->Unlock();
	delete bitmap;
}


void
TermView::Copy()
{
	BString text;
	{
		std::lock_guard<TermLock> guard(fLock);
		if (!fSelActive)
			text = fAppText;
	}
	if (text.Length() > 0)
		_CommitText(text);
	else
		_CopySelection();
}


// A program that tracks the mouse draws its own selection. Terminal only
// learns of it when the program sends the text through OSC 52.
bool
TermView::_CanCopy() const
{
	std::lock_guard<TermLock> guard(fLock);
	return fSelActive || fAppText.Length() > 0;
}


void
TermView::_ForgetAppSelection()
{
	fAppSelecting = false;
	fAppText.SetTo("");
}


void
TermView::_PasteText(const BString& text)
{
	if (fTerm == NULL || text.Length() <= 0)
		return;
	std::lock_guard<TermLock> guard(fLock);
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
TermView::Paste()
{
	BString text;
	if (_ClipboardText(&text)) {
		_PasteText(text);
		return;
	}
	_PasteClipboardImage();
}


void
TermView::PasteImage()
{
	_PasteClipboardImage();
}


void
TermView::_ShowContextMenu(BPoint where)
{
	if (Window() == NULL)
		return;
	bool hasText = false;
	bool hasImage = false;
	_ClipboardKinds(&hasText, &hasImage);

	BPopUpMenu menu("Terminal", false, false);
	BMenuItem* copy = new BMenuItem("Copy", new BMessage(kMsgCopy));
	copy->SetEnabled(_CanCopy());
	menu.AddItem(copy);
	if (hasText) {
		menu.AddItem(new BMenuItem("Paste", new BMessage(kMsgPaste)));
		if (hasImage) {
			menu.AddItem(new BMenuItem("Paste image",
				new BMessage(kMsgPasteImage)));
		}
	} else if (hasImage) {
		menu.AddItem(new BMenuItem("Paste image", new BMessage(kMsgPaste)));
	} else {
		BMenuItem* paste = new BMenuItem("Paste", new BMessage(kMsgPaste));
		paste->SetEnabled(false);
		menu.AddItem(paste);
	}
	menu.AddItem(new BMenuItem("Select all", new BMessage(kMsgSelectAll)));
	menu.SetTargetForItems(Window());
	menu.Go(ConvertToScreen(where), true, false, false);
}


void
TermView::_ClipboardKinds(bool* hasText, bool* hasImage) const
{
	*hasText = false;
	*hasImage = false;
	if (be_clipboard == NULL || !be_clipboard->Lock())
		return;
	BMessage* clip = be_clipboard->Data();
	if (clip != NULL) {
		const void* data = NULL;
		ssize_t size = 0;
		*hasText = clip->FindData("text/plain", B_MIME_TYPE, &data, &size) == B_OK
			&& data != NULL && size > 0;
		*hasImage = ClipHasImage(clip);
	}
	be_clipboard->Unlock();
}


bool
TermView::_ClipboardText(BString* text) const
{
	text->SetTo("");
	if (be_clipboard == NULL || !be_clipboard->Lock())
		return false;
	BMessage* clip = be_clipboard->Data();
	const void* data = NULL;
	ssize_t size = 0;
	bool ok = clip != NULL
		&& clip->FindData("text/plain", B_MIME_TYPE, &data, &size) == B_OK
		&& data != NULL && size > 0;
	if (ok)
		text->SetTo((const char*)data, (int32)size);
	be_clipboard->Unlock();
	return ok;
}


void
TermView::_CommitText(const BString& text)
{
	if (be_clipboard == NULL || !be_clipboard->Lock())
		return;
	be_clipboard->Clear();
	BMessage* clip = be_clipboard->Data();
	if (clip != NULL && text.Length() > 0) {
		clip->AddData("text/plain", B_MIME_TYPE, text.String(), text.Length());
	}
	be_clipboard->Commit();
	be_clipboard->Unlock();
}


bool
TermView::_PasteClipboardImage()
{
	if (be_clipboard == NULL || !be_clipboard->Lock())
		return false;
	BMessage* clip = be_clipboard->Data();
	BMessage copy;
	bool have = clip != NULL;
	if (have)
		copy = *clip;
	be_clipboard->Unlock();
	if (!have)
		return false;

	const void* png = NULL;
	ssize_t pngSize = 0;
	BString path;
	bool wrote = false;
	if (copy.FindData("image/png", B_MIME_TYPE, &png, &pngSize) == B_OK
		&& png != NULL && pngSize > 0) {
		wrote = WriteTempFile((const uint8_t*)png, (size_t)pngSize, ".png", &path);
	} else {
		BBitmap* bitmap = BitmapFromClip(&copy);
		if (bitmap != NULL) {
			std::vector<uint8_t> encoded;
			if (EncodePng(bitmap, &encoded)) {
				wrote = WriteTempFile(encoded.data(), encoded.size(), ".png",
					&path);
			}
			delete bitmap;
		}
	}
	if (!wrote)
		return false;
	_PasteText(path);
	return true;
}


BBitmap*
TermView::_SelectionBitmap() const
{
	TermFrame frame;
	{
		std::lock_guard<TermLock> guard(fLock);
		if (!fSelActive || fCellWidth < 1.0f || fCellHeight < 1.0f)
			return NULL;
		int abs1 = 0;
		int col1 = 0;
		int abs2 = 0;
		int col2 = 0;
		_SelectionBounds(&abs1, &col1, &abs2, &col2);
		int lines = std::min(abs2 - abs1 + 1, kMaxClipLines);
		if (lines < 1)
			return NULL;
		int cols = 1;
		for (int i = 0; i < lines; i++) {
			int abs = abs1 + i;
			int from = abs == abs1 ? col1 : 0;
			int to = abs == abs2 ? col2 : _LineCols(abs) - 1;
			cols = std::max(cols, to - from + 1);
		}
		frame.width = (int)(cols * fCellWidth + 0.999f);
		frame.height = (int)(lines * fCellHeight + 0.999f);
		if (frame.width < 1 || frame.height < 1
			|| (int64)frame.width * (int64)frame.height > kMaxClipPixels)
			return NULL;
		frame.cellWidth = fCellWidth;
		frame.cellHeight = fCellHeight;
		frame.ascent = fAscent;
		frame.fontSize = fFontSize;
		frame.fg = fFg;
		frame.bg = fBg;
		frame.SetGrid(lines, cols);
		for (int i = 0; i < lines; i++) {
			int abs = abs1 + i;
			int from = abs == abs1 ? col1 : 0;
			int to = abs == abs2 ? col2 : _LineCols(abs) - 1;
			for (int col = from; col <= to; col++)
				_FillGlyph(&frame.Row(i)[col - from], abs, col, false);
		}
	}

	BRect bounds(0, 0, frame.width - 1, frame.height - 1);
	BBitmap* bitmap = new BBitmap(bounds, B_BITMAP_ACCEPTS_VIEWS, B_RGB32);
	if (bitmap->InitCheck() != B_OK) {
		delete bitmap;
		return NULL;
	}
	BView* view = new BView(bounds, "clip", B_FOLLOW_NONE, B_WILL_DRAW);
	bitmap->AddChild(view);
	if (!bitmap->Lock()) {
		delete bitmap;
		return NULL;
	}
	view->SetLowColor(frame.bg);
	view->FillRect(bounds, B_SOLID_LOW);
	TermPainter painter;
	painter.Begin(view, frame);
	for (int row = 0; row < frame.rows; row++)
		painter.DrawRow(view, frame, row);
	view->Sync();
	view->RemoveSelf();
	delete view;
	bitmap->Unlock();
	return bitmap;
}


void
TermView::_Drop(BMessage* message)
{
	if (message == NULL)
		return;
	BString text;
	entry_ref ref;
	bool any = false;
	for (int32 i = 0; message->FindRef("refs", i, &ref) == B_OK; i++) {
		BPath path;
		if (path.SetTo(&ref) != B_OK || path.Path() == NULL)
			continue;
		BString quoted = ShellQuote(path.Path());
		if (quoted.Length() == 0)
			continue;
		if (any)
			text.Append(" ", 1);
		text.Append(quoted);
		any = true;
	}
	if (any) {
		_PasteText(text);
		return;
	}
	const void* data = NULL;
	ssize_t size = 0;
	if (message->FindData("text/plain", B_MIME_TYPE, &data, &size) != B_OK)
		message->FindData("text/plain", B_MIME_DATA, &data, &size);
	if (data != NULL && size > 0)
		_PasteText(BString((const char*)data, (int32)size));
}


int
TermView::_SelectionSet(VTermSelectionMask, VTermStringFragment frag)
{
	if (frag.initial) {
		fOscClip.SetTo("");
		fOscOverflow = false;
	}
	if (!fOscOverflow && frag.str != NULL && frag.len > 0) {
		if (fOscClip.Length() > kOscLimit
			|| (int32)frag.len > kOscLimit - fOscClip.Length()) {
			fOscOverflow = true;
			fOscClip.SetTo("");
		} else
			fOscClip.Append(frag.str, (int32)frag.len);
	}
	if (frag.final && !fOscOverflow) {
		fNews.copied = true;
		fNews.copy = fOscClip;
		_Tell();
		// Only text sent after a click in the program is its selection.
		if (fAppSelecting)
			fAppText = fOscClip;
	}
	if (frag.final)
		fOscClip.SetTo("");
	return 1;
}


int
TermView::_SelectionQuery(VTermSelectionMask mask)
{
	if (fTerm == NULL)
		return 1;
	BString text;
	_ClipboardText(&text);
	if (text.Length() > kOscLimit)
		text.Truncate(kOscLimit);
	std::lock_guard<TermLock> guard(fLock);
	VTermSelectionMask reply = VTERM_SELECTION_CLIPBOARD;
	for (int bit = 0; bit < 4; bit++) {
		if ((mask & (1 << bit)) != 0) {
			reply = (VTermSelectionMask)(1 << bit);
			break;
		}
	}
	VTermStringFragment frag;
	frag.str = text.String();
	frag.len = (size_t)text.Length();
	frag.initial = true;
	frag.final = true;
	vterm_state_send_selection(vterm_obtain_state(fTerm), reply, frag);
	return 1;
}


int
TermView::_SelectionSetThunk(VTermSelectionMask mask, VTermStringFragment frag,
	void* user)
{
	return static_cast<TermView*>(user)->_SelectionSet(mask, frag);
}


int
TermView::_SelectionQueryThunk(VTermSelectionMask mask, void* user)
{
	TermView* view = static_cast<TermView*>(user);
	view->fNews.asked = true;
	view->fNews.askedMask = mask;
	view->_Tell();
	return 1;
}


void
TermView::SelectAll()
{
	{
		std::lock_guard<TermLock> guard(fLock);
		int last = (int)fScrollback.size() + fRows - 1;
		if (last < 0)
			return;
		int cols = _LineCols(last);
		_SelectRange(0, 0, last, cols > 0 ? cols - 1 : 0);
	}
	_CopySelection();
}


void
TermView::Clear()
{
	std::lock_guard<TermLock> guard(fLock);
	_ClearScrollback();
	if (fScreen != NULL)
		vterm_screen_reset(fScreen, 1);
	_Changed();
}


bool
TermView::Find(const char* query, bool forward)
{
	if (query == NULL || query[0] == '\0' || fTerm == NULL)
		return false;
	std::unique_lock<TermLock> guard(fLock);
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
	int steps = 0;
	while (steps < total * 2) {
		steps++;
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
	guard.unlock();
	beep();
	return false;
}


void
TermView::Zoom(int direction)
{
	float size = direction == 0 ? kDefaultFont
		: fFontSize + (direction > 0 ? 1.0f : -1.0f);
	size = std::min(std::max(size, kMinFont + 0.0f), kMaxFont + 0.0f);
	BFont font(be_fixed_font);
	font.SetSize(size);
	SetFont(&font);
	{
		std::lock_guard<TermLock> guard(fLock);
		fFontSize = size;
	}
	_ApplySize();
}
