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
#include <unistd.h>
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
	fDrawFace(B_REGULAR_FACE),
	fBuffer(NULL),
	fBufferView(NULL),
	fSync(false),
	fSyncStart(0),
	fUpdatingScroll(false),
	fScrollBar(NULL),
	fBlink(NULL),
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
	// The bitmap owns its view.
	delete fBuffer;
}


void
TermView::AttachedToWindow()
{
	BView::AttachedToWindow();
	// BTabView removes this page while another tab is selected, then adds it
	// again on the way back. The shell belongs to the view. The window thread
	// reads it. A second attach must not open another pty.
	MakeFocus(true);
	_ApplySize();
	if (fFd < 0)
		_Spawn();
	if (fBlink == NULL)
		fBlink = new BMessageRunner(BMessenger(this), new BMessage(kMsgBlink), 500000);
	_SyncScroll();
	_Touch();
}


void
TermView::DetachedFromWindow()
{
	delete fBlink;
	fBlink = NULL;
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
	if (fUpdatingScroll || fAltScreen)
		return;
	int count = (int)fScrollback.size();
	int scroll = Clamp(count - (int)value, 0, count);
	if (scroll == fScroll)
		return;
	fScroll = scroll;
	_Touch();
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
	_Touch();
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
	if (fFd >= 0 || fPid > 0)
		return;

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
}


void
TermView::_Stop()
{
	if (fFd >= 0) {
		close(fFd);
		fFd = -1;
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


bool
TermView::Drain()
{
	// A program that stops in the middle of a frame must not freeze the view.
	if (fSync && system_time() - fSyncStart > kSyncLimit)
		_SetSync(false);
	if (fFd < 0)
		return false;
	char buffer[8192];
	for (;;) {
		ssize_t got = read(fFd, buffer, sizeof(buffer));
		if (got > 0) {
			PushBytes(buffer, (size_t)got);
			continue;
		}
		// Linux reports a hung-up pty master as EIO, not end of file.
		if (got == 0 || errno == EIO) {
			close(fFd);
			fFd = -1;
			ShellExited();
			return true;
		}
		if (errno == EINTR)
			continue;
		return false;
	}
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
	if (fPid > 0) {
		int status = 0;
		waitpid(fPid, &status, 0);
		fPid = -1;
	}
	fError = "The shell exited.";
	_Touch();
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
	_Touch();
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
	_Touch();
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
	_Touch();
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
TermView::_Touch()
{
	_Touch(Bounds());
}


// The screen changed here. While a program is in the middle of a frame the
// change only waits; _SetSync(false) shows all of it at once.
void
TermView::_Touch(BRect rect)
{
	fStale = fStale.IsValid() ? (fStale | rect) : rect;
	if (!fSync)
		Invalidate(rect);
}


void
TermView::_SetSync(bool on)
{
	if (on == fSync)
		return;
	vterm_screen_flush_damage(fScreen);
	if (on) {
		// Keep the last complete screen in the bitmap. Draw() shows that
		// until the frame ends.
		_Render();
		fSync = true;
		fSyncStart = system_time();
		return;
	}
	fSync = false;
	if (fStale.IsValid())
		Invalidate(fStale);
}


bool
TermView::_BufferFits() const
{
	return fBuffer != NULL && fBuffer->Bounds().Width() == ceilf(Bounds().Width())
		&& fBuffer->Bounds().Height() == ceilf(Bounds().Height());
}


// Bring the bitmap up to date with the screen.
bool
TermView::_Render()
{
	if (Window() == NULL)
		return false;
	if (!_BufferFits()) {
		delete fBuffer;
		fBufferView = NULL;
		BRect bounds(0, 0, ceilf(Bounds().Width()), ceilf(Bounds().Height()));
		fBuffer = new BBitmap(bounds, B_BITMAP_ACCEPTS_VIEWS, B_RGB32);
		if (fBuffer->InitCheck() != B_OK) {
			delete fBuffer;
			fBuffer = NULL;
			return false;
		}
		fBufferView = new BView(bounds, "screen", B_FOLLOW_NONE, B_WILL_DRAW);
		fBuffer->AddChild(fBufferView);
		fStale = bounds;
	}
	if (!fStale.IsValid())
		return true;
	if (!fBuffer->Lock())
		return false;
	_Paint(fBufferView, fStale & fBuffer->Bounds());
	fBufferView->Sync();
	fBuffer->Unlock();
	fStale = BRect();
	return true;
}


// Painting straight into the window shows the cleared background before the
// text. The window only ever gets finished pixels from the bitmap.
void
TermView::Draw(BRect updateRect)
{
	if ((fSync && _BufferFits()) || _Render()) {
		BRect rect(floorf(updateRect.left), floorf(updateRect.top),
			ceilf(updateRect.right), ceilf(updateRect.bottom));
		rect = rect & fBuffer->Bounds();
		if (rect.IsValid())
			DrawBitmap(fBuffer, rect, rect);
		return;
	}
	_Paint(this, updateRect);
}


void
TermView::_Paint(BView* view, BRect updateRect)
{
	view->SetLowColor(fBg);
	view->FillRect(updateRect, B_SOLID_LOW);
	if (fTerm == NULL)
		return;
	_DrawMargins(view, updateRect);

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
	view->SetFont(&font);
	fDrawFace = B_REGULAR_FACE;

	for (int row = row0; row <= row1; row++)
		_DrawRow(view, row, col0, col1, cursor);

	if (fError.Length() > 0) {
		view->SetHighColor(fFg);
		view->SetLowColor(fBg);
		view->DrawString(fError.String(), BPoint(4, fAscent + 4));
	}
}


TermView::CellStyle
TermView::_StyleOf(const VTermScreenCell* cell, int abs, int col,
	bool cursorHere, bool markSelection) const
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
	if (markSelection && _Selected(abs, col))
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
TermView::_DrawRow(BView* view, int row, int col0, int col1, VTermPos cursor)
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
				cursorRow && col == cursor.col, true);
		}

		if (runStart >= 0 && (!simple || !_SameStyle(style, runStyle))) {
			_DrawRun(view, row, runStart, run.Length(), runStyle, run.String(),
				runBlank, &fDrawFace);
			runStart = -1;
		}
		if (end)
			break;
		if (!simple) {
			BString text;
			for (int i = 0; i < VTERM_MAX_CHARS_PER_CELL && cell.chars[i] != 0; i++)
				AppendCodepoint(&text, cell.chars[i]);
			_DrawRun(view, row, col, width, style, text.String(),
				text.Length() == 0, &fDrawFace);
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
		_DrawCursorMark(view, row, cursor.col);
}


void
TermView::_DrawRun(BView* view, int row, int col, int cols, const CellStyle& style,
	const char* text, bool blank, uint16* face) const
{
	float x = col * fCellWidth;
	float y = row * fCellHeight;
	float right = x + cols * fCellWidth - 1;
	view->SetLowColor(style.bg);
	view->FillRect(BRect(x, y, right, y + fCellHeight - 1), B_SOLID_LOW);
	view->SetHighColor(style.fg);
	if (!blank && !style.conceal) {
		if (style.face != *face) {
			BFont font;
			font.SetFace(style.face);
			view->SetFont(&font, B_FONT_FACE);
			*face = style.face;
		}
		view->SetLowColor(style.bg);
		// A symbol from a fallback font can be wider than its cells, and the
		// next cell would paint over the rest. Draw it smaller so it fits.
		// ASCII is always in the terminal's own font and needs no measuring.
		float size = fFontSize;
		float baseline = y + fAscent;
		if ((uint8)text[0] >= 0x80) {
			float room = cols * fCellWidth;
			float wide = view->StringWidth(text);
			if (wide > room + 0.5f) {
				size = std::max(1.0f, floorf(fFontSize * room / wide * 4) / 4);
				// Keep the smaller symbol in the middle of the line.
				baseline -= floorf(fAscent * (1 - size / fFontSize) / 2);
			}
		}
		if (size != fFontSize) {
			BFont font;
			font.SetSize(size);
			view->SetFont(&font, B_FONT_SIZE);
			view->DrawString(text, BPoint(x, baseline));
			font.SetSize(fFontSize);
			view->SetFont(&font, B_FONT_SIZE);
		} else
			view->DrawString(text, BPoint(x, baseline));
	}
	if (style.underline != 0) {
		float base = y + fCellHeight - 2;
		view->StrokeLine(BPoint(x, base), BPoint(right, base));
		if (style.underline == VTERM_UNDERLINE_DOUBLE)
			view->StrokeLine(BPoint(x, base - 2), BPoint(right, base - 2));
	}
	if (style.strike) {
		float mid = y + fCellHeight / 2;
		view->StrokeLine(BPoint(x, mid), BPoint(right, mid));
	}
}


// The underline and bar cursor shapes. The block cursor is drawn by
// swapping the cell's colours in _StyleOf().
void
TermView::_DrawCursorMark(BView* view, int row, int col)
{
	float x = col * fCellWidth;
	float y = row * fCellHeight;
	view->SetHighColor(fFg);
	if (fCursorShape == VTERM_PROP_CURSORSHAPE_UNDERLINE) {
		float base = y + fCellHeight - 2;
		view->StrokeLine(BPoint(x, base), BPoint(x + fCellWidth - 1, base));
	} else if (fCursorShape == VTERM_PROP_CURSORSHAPE_BAR_LEFT)
		view->FillRect(BRect(x, y, x + 1, y + fCellHeight - 1));
}


// The strips right of the last column and below the last row, which no
// cell covers.
void
TermView::_DrawMargins(BView* view, BRect updateRect)
{
	view->SetLowColor(fBg);
	float gridRight = fCols * fCellWidth;
	float gridBottom = fRows * fCellHeight;
	if (updateRect.right >= gridRight) {
		view->FillRect(BRect(std::max(updateRect.left, gridRight), updateRect.top,
			updateRect.right, updateRect.bottom), B_SOLID_LOW);
	}
	if (updateRect.bottom >= gridBottom) {
		view->FillRect(BRect(updateRect.left, std::max(updateRect.top, gridBottom),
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
	_Touch(BRect(cursor.col * fCellWidth, cursor.row * fCellHeight,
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
	_Touch(BRect(left, top, right, bottom));
}


void
TermView::_MoveCursor(VTermPos pos, VTermPos oldPos)
{
	if (fScroll != 0)
		return;
	_Touch(BRect(oldPos.col * fCellWidth, oldPos.row * fCellHeight,
		(oldPos.col + 1) * fCellWidth, (oldPos.row + 1) * fCellHeight));
	_Touch(BRect(pos.col * fCellWidth, pos.row * fCellHeight,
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
		_Touch();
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
	_Touch();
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
			_Touch();
			return 1;
		case VTERM_PROP_CURSORBLINK:
			fCursorBlink = val->boolean;
			fCursorOn = true;
			return 1;
		case VTERM_PROP_CURSORSHAPE:
			fCursorShape = val->number;
			_Touch();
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
			_SyncScroll();
			_Touch();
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
	bool mouse = fMouseMode != VTERM_PROP_MOUSE_NONE;
	// Right-click is the menu, including while a program tracks the mouse.
	// Shift+right-click is the one gesture that still goes to the program.
	if (right && !(mouse && shift)) {
		_ShowContextMenu(where);
		return;
	}
	// Shift+drag and Shift+middle stay here. Every other click is the program's.
	if (mouse && (!shift || right)) {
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
				_Touch();
			}
		}
		vterm_mouse_move(fTerm, abs - ((int)fScrollback.size() - fScroll), col,
			_Modifier(mods));
		vterm_mouse_button(fTerm, button, true, _Modifier(mods));
		fAppButton = button;
		SetMouseEventMask(B_POINTER_EVENTS, B_LOCK_WINDOW_FOCUS);
		return;
	}

	int abs = 0;
	int col = 0;
	if (!_CellAt(where, &abs, &col))
		return;
	if ((buttons & B_TERTIARY_MOUSE_BUTTON) != 0) {
		Paste();
		return;
	}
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
		_Touch();
	}
	SetMouseEventMask(B_POINTER_EVENTS, B_LOCK_WINDOW_FOCUS);
}


void
TermView::MouseMoved(BPoint where, uint32, const BMessage*)
{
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
		_Touch();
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
	if (copy && fSelActive)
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
		case kMsgBlink:
			if (fCursorBlink && fActive) {
				fCursorOn = !fCursorOn;
				_InvalidateCursor();
			}
			break;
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
	fActive = active;
	if (active) {
		// The Keymap panel may have been used in the meantime.
		LoadKeyMap();
	}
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
	if (!fSelActive || be_clipboard == NULL)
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
	if (fSelActive)
		_CopySelection();
	else if (_CanCopy())
		_CommitText(fAppText);
}


// A program that tracks the mouse draws its own selection. Terminal only
// learns of it when the program sends the text through OSC 52.
bool
TermView::_CanCopy() const
{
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
	if (!fSelActive || fCellWidth < 1.0f || fCellHeight < 1.0f)
		return NULL;
	int abs1 = 0;
	int col1 = 0;
	int abs2 = 0;
	int col2 = 0;
	_SelectionBounds(&abs1, &col1, &abs2, &col2);
	int lines = abs2 - abs1 + 1;
	if (lines > kMaxClipLines)
		lines = kMaxClipLines;
	if (lines < 1)
		return NULL;
	int cells = 1;
	for (int i = 0; i < lines; i++) {
		int abs = abs1 + i;
		int from = abs == abs1 ? col1 : 0;
		int to = abs == abs2 ? col2 : _LineCols(abs) - 1;
		int span = to - from + 1;
		if (span > cells)
			cells = span;
	}
	int pixelW = (int)(cells * fCellWidth + 0.999f);
	int pixelH = (int)(lines * fCellHeight + 0.999f);
	if (pixelW < 1 || pixelH < 1)
		return NULL;
	if ((int64)pixelW * (int64)pixelH > kMaxClipPixels)
		return NULL;

	BRect bounds(0, 0, pixelW - 1, pixelH - 1);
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
	view->SetLowColor(fBg);
	view->FillRect(bounds, B_SOLID_LOW);
	BFont font(be_fixed_font);
	font.SetSize(fFontSize);
	view->SetFont(&font);
	_PaintSelection(view, abs1, col1, abs2, col2, lines);
	view->Sync();
	view->RemoveSelf();
	delete view;
	bitmap->Unlock();
	return bitmap;
}


void
TermView::_PaintSelection(BView* view, int abs1, int col1, int abs2, int col2,
	int lines) const
{
	uint16 face = B_REGULAR_FACE;
	for (int i = 0; i < lines; i++) {
		int abs = abs1 + i;
		int from = abs == abs1 ? col1 : 0;
		int to = abs == abs2 ? col2 : _LineCols(abs) - 1;
		if (to < from)
			continue;

		BString run;
		CellStyle runStyle;
		int runStart = -1;
		bool runBlank = true;
		int col = from;
		while (col <= to + 1) {
			VTermScreenCell cell;
			bool have = col <= to && _GetCell(abs, col, &cell);
			bool end = col > to;
			if (have && (cell.width == 0 || cell.chars[0] == (uint32_t)-1)) {
				col++;
				continue;
			}
			int width = have && cell.width > 1 ? cell.width : 1;
			uint32_t cp = have ? cell.chars[0] : 0;
			bool simple = !end && width == 1
				&& (cp == 0 || (cp >= 0x20 && cp < 0x7f))
				&& (!have || cell.chars[1] == 0);
			CellStyle style;
			if (!end)
				style = _StyleOf(have ? &cell : NULL, abs, col, false, false);
			if (runStart >= 0 && (!simple || !_SameStyle(style, runStyle))) {
				_DrawRun(view, i, runStart - from, run.Length(), runStyle,
					run.String(), runBlank, &face);
				runStart = -1;
			}
			if (end)
				break;
			if (!simple) {
				BString text;
				for (int n = 0; n < VTERM_MAX_CHARS_PER_CELL && cell.chars[n] != 0; n++)
					AppendCodepoint(&text, cell.chars[n]);
				_DrawRun(view, i, col - from, width, style, text.String(),
					text.Length() == 0, &face);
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
	}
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
		_CommitText(fOscClip);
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
	return static_cast<TermView*>(user)->_SelectionQuery(mask);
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
	_Touch();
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
	_Touch();
}
