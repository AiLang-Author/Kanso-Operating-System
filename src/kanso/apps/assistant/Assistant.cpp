#include <AppDefs.h>
#include <AppFileInfo.h>
#include <Application.h>
#include <Archivable.h>
#include <Bitmap.h>
#include <Button.h>
#include <Catalog.h>
#include <Deskbar.h>
#include <Dragger.h>
#include <Entry.h>
#include <File.h>
#include <MessageRunner.h>
#include <Messenger.h>
#include <Mime.h>
#include <Path.h>
#include <Roster.h>
#include <Screen.h>
#include <Font.h>
#include <String.h>
#include <ScrollView.h>
#include <TextControl.h>
#include <TextView.h>
#include <Window.h>

#include <arpa/inet.h>
#include <ctype.h>
#include <errno.h>
#include <math.h>
#include <netdb.h>
#include <netinet/in.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>

#undef B_TRANSLATION_CONTEXT
#define B_TRANSLATION_CONTEXT "Assistant"

static const char *kSignature = "application/x-vnd.Kanso-Assistant";
static const uint32 kAsk = 'ask ';
static const uint32 kReply = 'rply';
static const uint32 kSettings = 'setg';

enum {
	POSE_IDLE = 0,
	POSE_LISTENING,
	POSE_THINKING,
	POSE_SPEAKING,
	POSE_POINTING,
	POSE_SUCCESS,
	POSE_SLEEPING,
	POSE_ERROR,
	POSE_COUNT
};

static const char *kPoseName[POSE_COUNT] = {
	"idle", "listening", "thinking", "speaking",
	"pointing", "success", "sleeping", "error"
};

static const char *kPoseDir = "/usr/share/kanso/assistant/poses";
static const char *kFaceDir = "/dev/shm/assistant_face";
static const char *kFaceBin = "/usr/bin/assistant-face";
static const char *kFaceShare = "/usr/share/kanso/assistant/motion";
static const char *kClientConf = "/boot/home/config/settings/Assistant/client.conf";
static const char *kClientDefault = "/usr/share/kanso/assistant/client.conf";

static char gApi[256] = "http://127.0.0.1:8765/v1";
static bool gDemo = false;


static void
trim(char *s)
{
	char *e;
	while (*s == ' ' || *s == '\t')
		memmove(s, s + 1, strlen(s));
	e = s + strlen(s);
	while (e > s && (e[-1] == '\n' || e[-1] == '\r' || e[-1] == ' ' || e[-1] == '\t'))
		*--e = '\0';
}


static void
load_client_conf(const char *path)
{
	FILE *f = fopen(path, "r");
	char line[512];
	if (f == NULL)
		return;
	while (fgets(line, sizeof line, f) != NULL) {
		char *val;
		trim(line);
		if (line[0] == '\0' || line[0] == '#')
			continue;
		val = line;
		while (*val && *val != ' ' && *val != '\t')
			val++;
		if (*val == '\0')
			continue;
		*val++ = '\0';
		trim(val);
		if (strcmp(line, "api") == 0 && val[0] != '\0')
			snprintf(gApi, sizeof gApi, "%s", val);
	}
	fclose(f);
}


static void
write_pose(const char *name)
{
	char path[160];
	int fd;
	mkdir(kFaceDir, 0755);
	snprintf(path, sizeof path, "%s/pose.txt", kFaceDir);
	fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
	if (fd < 0)
		return;
	if (name != NULL)
		(void)write(fd, name, strlen(name));
	(void)write(fd, "\n", 1);
	close(fd);
}


static int
face_alive(void)
{
	char path[160];
	char buf[32];
	int fd, n, pid;
	snprintf(path, sizeof path, "%s/pid", kFaceDir);
	fd = open(path, O_RDONLY);
	if (fd < 0)
		return 0;
	n = (int)read(fd, buf, sizeof buf - 1);
	close(fd);
	if (n < 1)
		return 0;
	buf[n] = '\0';
	pid = atoi(buf);
	if (pid < 2)
		return 0;
	return kill(pid, 0) == 0;
}


static void
ensure_face(void)
{
	char path[160];
	char pidbuf[32];
	int fd, logfd;
	pid_t pid;
	if (access(kFaceBin, X_OK) != 0)
		return;
	if (access(kFaceShare, R_OK) != 0)
		return;
	if (face_alive())
		return;
	mkdir(kFaceDir, 0755);
	pid = fork();
	if (pid < 0)
		return;
	if (pid == 0) {
		setsid();
		if (chdir(kFaceShare) != 0)
			_exit(1);
		logfd = open("/tmp/assistant-face.log", O_WRONLY | O_CREAT | O_APPEND, 0644);
		if (logfd >= 0) {
			dup2(logfd, 1);
			dup2(logfd, 2);
			if (logfd > 2)
				close(logfd);
		}
		execl(kFaceBin, "assistant-face", (char *)NULL);
		_exit(127);
	}
	snprintf(path, sizeof path, "%s/pid", kFaceDir);
	fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
	if (fd < 0)
		return;
	snprintf(pidbuf, sizeof pidbuf, "%d\n", (int)pid);
	(void)write(fd, pidbuf, strlen(pidbuf));
	close(fd);
}


static int
read_gen(int *slot)
{
	char path[160];
	FILE *f;
	int count = 0;
	int s = 0;
	snprintf(path, sizeof path, "%s/gen.txt", kFaceDir);
	f = fopen(path, "r");
	if (f == NULL)
		return -1;
	if (fscanf(f, "%d %d", &count, &s) != 2 || (s != 0 && s != 1)) {
		fclose(f);
		return -1;
	}
	fclose(f);
	*slot = s;
	return count;
}


static BBitmap *
load_face_frame(int slot)
{
	char path[160];
	uint8 meta[12];
	int fd, w, h, pitch, y, rowbytes;
	BBitmap *bmp;
	uint8 *bits;
	snprintf(path, sizeof path, "%s/meta.bin", kFaceDir);
	fd = open(path, O_RDONLY);
	if (fd < 0)
		return NULL;
	if (read(fd, meta, 12) != 12) {
		close(fd);
		return NULL;
	}
	close(fd);
	w = meta[0] | (meta[1] << 8) | (meta[2] << 16) | (meta[3] << 24);
	h = meta[4] | (meta[5] << 8) | (meta[6] << 16) | (meta[7] << 24);
	pitch = meta[8] | (meta[9] << 8) | (meta[10] << 16) | (meta[11] << 24);
	if (w < 1 || h < 1 || w > 4096 || h > 4096 || pitch < w * 4)
		return NULL;
	snprintf(path, sizeof path, "%s/frame%d.raw", kFaceDir, slot);
	fd = open(path, O_RDONLY);
	if (fd < 0)
		return NULL;
	bmp = new BBitmap(BRect(0, 0, w - 1, h - 1), B_RGBA32);
	if (bmp == NULL || bmp->InitCheck() != B_OK) {
		delete bmp;
		close(fd);
		return NULL;
	}
	bits = (uint8 *)bmp->Bits();
	rowbytes = w * 4;
	for (y = 0; y < h; y++) {
		uint8 *row = bits + y * bmp->BytesPerRow();
		if (read(fd, row, rowbytes) != rowbytes) {
			delete bmp;
			close(fd);
			return NULL;
		}
		/* The face fills the frame with RGB(40, 58, 72) and alpha 0.
		 * That slate is the backdrop. The ground shadow is #111b25 and
		 * must stay. Punch only the slate. */
		for (int x = 0; x < w; x++) {
			uint8 *px = row + x * 4;
			if (px[0] == 72 && px[1] == 58 && px[2] == 40)
				px[3] = 0;
			else if (px[3] != 255)
				px[3] = 255;
		}
		if (pitch > rowbytes && lseek(fd, pitch - rowbytes, SEEK_CUR) < 0) {
			delete bmp;
			close(fd);
			return NULL;
		}
	}
	close(fd);
	return bmp;
}


/* The visor lights and the mouth stroke share one cyan. The mouth is the
 * small mark. The lights are the big blobs. */
static void
find_mouth(const BBitmap *bmp, int *mx, int *my)
{
	int w = (int)bmp->Bounds().Width() + 1;
	int h = (int)bmp->Bounds().Height() + 1;
	int bpr = bmp->BytesPerRow();
	const uint8 *bits = (const uint8 *)bmp->Bits();
	enum { kMax = 2500 };
	static int xs[kMax];
	static int ys[kMax];
	static uint8 seen[kMax];
	int n = 0;
	int y, x, i;

	for (y = 0; y < h; y++) {
		const uint8 *row = bits + y * bpr;
		for (x = 0; x < w; x++) {
			const uint8 *p = row + x * 4;
			if (p[2] == 99 && p[1] == 227 && p[0] == 213 && n < kMax) {
				xs[n] = x;
				ys[n] = y;
				n++;
			}
		}
	}
	*mx = w * 168 / 320;
	*my = h * 211 / 360;
	if (n < 8)
		return;
	memset(seen, 0, n);
	{
		int best = 0;
		int stack[kMax];
		for (i = 0; i < n; i++) {
			int sp, count, minx, maxx, miny, maxy, bw, bh;
			if (seen[i])
				continue;
			sp = 0;
			stack[sp++] = i;
			seen[i] = 1;
			count = 0;
			minx = maxx = xs[i];
			miny = maxy = ys[i];
			while (sp > 0) {
				int cur = stack[--sp];
				int j;
				count++;
				if (xs[cur] < minx)
					minx = xs[cur];
				if (xs[cur] > maxx)
					maxx = xs[cur];
				if (ys[cur] < miny)
					miny = ys[cur];
				if (ys[cur] > maxy)
					maxy = ys[cur];
				for (j = 0; j < n; j++) {
					int dx, dy;
					if (seen[j])
						continue;
					dx = xs[j] - xs[cur];
					dy = ys[j] - ys[cur];
					if (dx < 0)
						dx = -dx;
					if (dy < 0)
						dy = -dy;
					if (dx <= 1 && dy <= 1) {
						seen[j] = 1;
						stack[sp++] = j;
					}
				}
			}
			bw = maxx - minx + 1;
			bh = maxy - miny + 1;
			if (count >= 12 && count < 140 && bh <= bw + 30) {
				if (best == 0 || count < best) {
					best = count;
					*mx = (minx + maxx) / 2;
					*my = (miny + maxy) / 2;
				}
			}
		}
	}
}


static BBitmap *
load_ppm(const char *path)
{
	FILE *f = fopen(path, "rb");
	char magic[3];
	int w = 0, h = 0, maxv = 0;
	BBitmap *bmp;
	uint8 *bits;
	int x, y;
	if (f == NULL)
		return NULL;
	if (fread(magic, 1, 3, f) != 3 || magic[0] != 'P' || magic[1] != '6') {
		fclose(f);
		return NULL;
	}
	if (fscanf(f, "%d %d %d", &w, &h, &maxv) != 3 || w < 1 || h < 1 || maxv != 255) {
		fclose(f);
		return NULL;
	}
	fgetc(f);
	bmp = new BBitmap(BRect(0, 0, w - 1, h - 1), B_RGBA32);
	if (bmp == NULL || bmp->InitCheck() != B_OK) {
		delete bmp;
		fclose(f);
		return NULL;
	}
	bits = (uint8 *)bmp->Bits();
	for (y = 0; y < h; y++) {
		uint8 *row = bits + y * bmp->BytesPerRow();
		for (x = 0; x < w; x++) {
			int r = fgetc(f);
			int g = fgetc(f);
			int b = fgetc(f);
			uint8 *px = row + x * 4;
			if (r < 0 || g < 0 || b < 0) {
				delete bmp;
				fclose(f);
				return NULL;
			}
			px[0] = (uint8)b;
			px[1] = (uint8)g;
			px[2] = (uint8)r;
			px[3] = (r | g | b) == 0 ? 0 : 255;
		}
	}
	fclose(f);
	return bmp;
}


static void
json_escape(BString *out, const char *s)
{
	for (; *s; s++) {
		if (*s == '"' || *s == '\\') {
			out->Append(*s == '"' ? "\\\"" : "\\\\", 2);
		} else if (*s == '\n') {
			out->Append("\\n", 2);
		} else {
			char ch[2] = {*s, 0};
			out->Append(ch);
		}
	}
}


static int
http_post(const char *url, const char *json, BString *reply, int *status)
{
	char host[128];
	char path[256];
	int port = 80;
	const char *p;
	int fd = -1;
	struct sockaddr_in addr;
	struct hostent *he;
	BString req;
	char buf[2048];
	BString raw;
	const char *body;
	const char *mark;
	*status = 0;
	if (strncmp(url, "http://", 7) != 0)
		return -1;
	p = url + 7;
	{
		size_t i = 0;
		while (*p && *p != ':' && *p != '/' && i + 1 < sizeof host) {
			host[i++] = *p++;
		}
		host[i] = '\0';
	}
	if (*p == ':') {
		port = atoi(++p);
		while (*p && *p != '/')
			p++;
	}
	if (*p == '\0')
		snprintf(path, sizeof path, "/");
	else
		snprintf(path, sizeof path, "%s", p);
	if (path[0] != '\0' && path[strlen(path) - 1] == '/')
		path[strlen(path) - 1] = '\0';
	req.SetToFormat(
		"POST %s/chat/completions HTTP/1.1\r\n"
		"Host: %s:%d\r\n"
		"Content-Type: application/json\r\n"
		"Accept: application/json\r\n"
		"Content-Length: %d\r\n"
		"Connection: close\r\n"
		"\r\n%s",
		path, host, port, (int)strlen(json), json);

	fd = socket(AF_INET, SOCK_STREAM, 0);
	if (fd < 0)
		return -1;
	memset(&addr, 0, sizeof addr);
	addr.sin_family = AF_INET;
	addr.sin_port = htons((uint16_t)port);
	if (inet_pton(AF_INET, host, &addr.sin_addr) != 1) {
		he = gethostbyname(host);
		if (he == NULL) {
			close(fd);
			return -1;
		}
		memcpy(&addr.sin_addr, he->h_addr, (size_t)he->h_length);
	}
	if (connect(fd, (struct sockaddr *)&addr, sizeof addr) != 0) {
		close(fd);
		return -1;
	}
	{
		const char *data = req.String();
		size_t off = 0;
		size_t n = strlen(data);
		while (off < n) {
			ssize_t w = write(fd, data + off, n - off);
			if (w < 0) {
				if (errno == EINTR)
					continue;
				close(fd);
				return -1;
			}
			off += (size_t)w;
		}
	}
	for (;;) {
		ssize_t r = read(fd, buf, sizeof buf);
		if (r < 0) {
			if (errno == EINTR)
				continue;
			break;
		}
		if (r == 0)
			break;
		raw.Append(buf, (int32)r);
		if (raw.Length() > 1024 * 1024)
			break;
	}
	close(fd);
	mark = strstr(raw.String(), "\r\n\r\n");
	if (mark == NULL)
		return -1;
	*status = atoi(raw.String() + 9);
	body = mark + 4;
	{
		const char *key = strstr(body, "\"content\"");
		if (key != NULL) {
			const char *q = strchr(key + 9, '"');
			BString text;
			if (q != NULL) {
				q++;
				while (*q && *q != '"') {
					if (*q == '\\' && q[1] != '\0') {
						q++;
						if (*q == 'n')
							text.Append("\n", 1);
						else {
							char ch[2] = {*q, 0};
							text.Append(ch);
						}
					} else {
						char ch[2] = {*q, 0};
						text.Append(ch);
					}
					q++;
				}
				reply->SetTo(text);
				return 0;
			}
		}
	}
	reply->SetTo(body);
	if (reply->Length() > 400)
		reply->Truncate(400);
	return 0;
}


class AssistantWindow;

struct AskJob {
	BMessenger who;
	char text[800];
};


static int32
ask_thread(void *data)
{
	AskJob *job = (AskJob *)data;
	BString payload(
		"{\"desk\":true,\"messages\":["
		"{\"role\":\"system\",\"content\":\"You are Assistant, a desk character on Kanso. Answer in one or two short sentences, with a little cheek. If you cannot answer from this conversation, call WebSearch and answer from the results. Do not say you lack live data. If you still cannot tell, ask one short follow-up question.\"},"
		"{\"role\":\"user\",\"content\":\"");
	BString reply;
	BMessage msg(kReply);
	int status = 0;
	json_escape(&payload, job->text);
	payload.Append("\"}]}");
	if (http_post(gApi, payload.String(), &reply, &status) != 0) {
		msg.AddBool("ok", false);
		msg.AddString("text", "The model socket is not answering.");
	} else if (status < 200 || status >= 300) {
		msg.AddBool("ok", false);
		if (reply.Length() == 0)
			reply.SetTo("The model returned an error.");
		msg.AddString("text", reply);
	} else {
		msg.AddBool("ok", true);
		msg.AddString("text", reply);
	}
	job->who.SendMessage(&msg);
	delete job;
	return 0;
}


/* OpenURL only means the registrar started a thread. Launch Iceweasel
 * from this team, and ask the registrar only if that launch fails. */
struct OpenJob {
	char url[480];
};

static int32
open_thread(void *data)
{
	OpenJob *job = (OpenJob *)data;
	const char *args[1];
	status_t err;
	FILE *log;
	args[0] = job->url;
	err = be_roster->Launch("application/x-vnd.Kanso-Iceweasel", 1, args);
	if (err != B_OK && err != B_ALREADY_RUNNING)
		err = be_roster->OpenURL(job->url);
	log = fopen("/tmp/assistant-link.log", "a");
	if (log != NULL) {
		fprintf(log, "launch %d %s\n", (int)err, job->url);
		fclose(log);
	}
	delete job;
	return 0;
}

static int32
settings_thread(void *)
{
	const char *args[1];
	status_t err;
	FILE *log;
	entry_ref ref;
	if (be_roster == NULL)
		return 0;
	args[0] = "--settings";
	err = be_roster->Launch("application/x-vnd.Kanso-AssistantWorkspace",
		1, args);
	if (err != B_OK && err != B_ALREADY_RUNNING
		&& get_ref_for_path("/usr/bin/assistant-workspace", &ref) == B_OK)
		err = be_roster->Launch(&ref, 1, args);
	log = fopen("/tmp/assistant-settings.log", "a");
	if (log != NULL) {
		fprintf(log, "launch %d\n", (int)err);
		fclose(log);
	}
	return 0;
}

static void
open_settings(void)
{
	thread_id thread = spawn_thread(settings_thread, "assistant-settings",
		B_NORMAL_PRIORITY, NULL);
	if (thread >= 0)
		resume_thread(thread);
}

static void
open_in_browser(const char *url)
{
	OpenJob *job;
	thread_id thread;
	if (url == NULL || url[0] == '\0' || be_roster == NULL)
		return;
	job = new OpenJob;
	snprintf(job->url, sizeof job->url, "%s", url);
	thread = spawn_thread(open_thread, "open-link", B_NORMAL_PRIORITY, job);
	if (thread < 0) {
		delete job;
		return;
	}
	resume_thread(thread);
}


/* Byte offset of a raw http(s) address. Trailing punctuation stays out
 * of the address that gets opened. */
static bool
url_at(const char *text, int32 offset, int32 *startOut, int32 *endOut)
{
	const char *p;
	if (text == NULL || offset < 0)
		return false;
	p = text;
	while (*p != '\0') {
		const char *http = strstr(p, "http://");
		const char *https = strstr(p, "https://");
		const char *at = http;
		const char *tok;
		const char *urlEnd;
		int32 start;
		int32 end;
		if (https != NULL && (at == NULL || https < at))
			at = https;
		if (at == NULL)
			return false;
		tok = at;
		while (*tok != '\0' && !isspace((unsigned char)*tok))
			tok++;
		urlEnd = tok;
		while (urlEnd > at && strchr(".,;:)]}\"", urlEnd[-1]) != NULL)
			urlEnd--;
		start = (int32)(at - text);
		end = (int32)(urlEnd - text);
		if (offset >= start && offset < end) {
			if (startOut != NULL)
				*startOut = start;
			if (endOut != NULL)
				*endOut = end;
			return end > start + 8;
		}
		if (tok == p)
			return false;
		p = tok;
	}
	return false;
}


/* Sits on the blue underline. The parent draws the words. This view
 * only takes the click, so a miss cannot turn into a drag. */
class LinkPad : public BView {
public:
	LinkPad(BRect frame, int index)
		: BView(frame, "link", B_FOLLOW_NONE,
			B_WILL_DRAW | B_TRANSPARENT_BACKGROUND)
	{
		char name[8];
		snprintf(name, sizeof name, "link%d", index);
		SetName(name);
		SetViewColor(B_TRANSPARENT_COLOR);
		Hide();
	}

	LinkPad(BMessage *data)
		: BView(data)
	{
		SetViewColor(B_TRANSPARENT_COLOR);
	}

	static BArchivable *Instantiate(BMessage *data);

	void SetTargetUrl(const char *url)
	{
		fUrl.SetTo(url != NULL ? url : "");
	}

	void AttachedToWindow() override
	{
		BView::AttachedToWindow();
		SetViewColor(B_TRANSPARENT_COLOR);
		SetFlags(Flags() | B_WILL_DRAW | B_TRANSPARENT_BACKGROUND);
	}

	void Draw(BRect) override
	{
	}

	void MouseDown(BPoint) override
	{
		BMessage *msg = Window() != NULL ? Window()->CurrentMessage() : NULL;
		int32 buttons = msg != NULL ? msg->GetInt32("buttons", 0) : 0;
		if (buttons != 0 && (buttons & B_PRIMARY_MOUSE_BUTTON) == 0)
			return;
		if (fUrl.Length() > 0)
			open_in_browser(fUrl.String());
	}

private:
	BString fUrl;
};


/* The reply lives here so a drag selects it and Alt-C copies it.
 * A click that does not drag still opens a raw URL. */
class BubbleText : public BTextView {
public:
	BubbleText(BRect frame, const char *name, BRect textRect, uint32 resize)
		: BTextView(frame, name, textRect, resize),
		  fPress(0, 0),
		  fLinkClick(false)
	{
		SetViewColor(255, 255, 255);
		SetStylable(true);
		MakeEditable(false);
		MakeSelectable(true);
		SetWordWrap(true);
	}

	void MouseDown(BPoint where) override
	{
		BMessage *msg = Window() != NULL ? Window()->CurrentMessage() : NULL;
		int32 buttons = msg != NULL ? msg->GetInt32("buttons", 0) : 0;
		fPress = where;
		fLinkClick = (buttons & B_PRIMARY_MOUSE_BUTTON) != 0
			&& (buttons & B_SECONDARY_MOUSE_BUTTON) == 0;
		BTextView::MouseDown(where);
	}

	void MouseUp(BPoint where) override
	{
		int32 start = 0;
		int32 end = 0;
		int32 at;
		int32 urlStart = 0;
		int32 urlEnd = 0;
		char url[480];
		BTextView::MouseUp(where);
		if (!fLinkClick)
			return;
		fLinkClick = false;
		if (where.x - fPress.x > 3 || fPress.x - where.x > 3
			|| where.y - fPress.y > 3 || fPress.y - where.y > 3)
			return;
		GetSelection(&start, &end);
		if (start != end)
			return;
		at = OffsetAt(where);
		if (!url_at(Text(), at, &urlStart, &urlEnd))
			return;
		if (urlEnd <= urlStart || urlEnd - urlStart >= (int32)sizeof url)
			return;
		memcpy(url, Text() + urlStart, (size_t)(urlEnd - urlStart));
		url[urlEnd - urlStart] = '\0';
		open_in_browser(url);
	}

private:
	BPoint fPress;
	bool fLinkClick;
};


/* Silver gear, transparent around the teeth and through the hole,
 * so it can sit on the desk without a button plate. */
static BBitmap *
make_gear(int n)
{
	BBitmap *bmp;
	uint8 *bits;
	int bpr;
	int y;
	float cx;
	float outer;
	float root;
	float hole;
	const int teeth = 8;
	const float period = 6.2831853f / (float)teeth;
	if (n < 8)
		return NULL;
	bmp = new BBitmap(BRect(0, 0, n - 1, n - 1), B_RGBA32);
	if (bmp == NULL || bmp->InitCheck() != B_OK) {
		delete bmp;
		return NULL;
	}
	bits = (uint8 *)bmp->Bits();
	bpr = bmp->BytesPerRow();
	memset(bits, 0, (size_t)bpr * (size_t)n);
	cx = (n - 1) * 0.5f;
	outer = n * 0.46f;
	root = n * 0.32f;
	hole = n * 0.13f;
	for (y = 0; y < n; y++) {
		int x;
		for (x = 0; x < n; x++) {
			float dx = x - cx;
			float dy = y - cx;
			float r = sqrtf(dx * dx + dy * dy);
			float ang = atan2f(dy, dx);
			float m = fmodf(ang + 3.14159265f, period);
			float edge;
			uint8 *px = bits + y * bpr + x * 4;
			if (m < 0)
				m += period;
			edge = (m < period * 0.42f) ? outer : root;
			if (r > edge || r <= hole)
				continue;
			if (r > edge - 1.3f || r < hole + 1.4f) {
				px[0] = 48;
				px[1] = 56;
				px[2] = 68;
			} else {
				px[0] = 214;
				px[1] = 220;
				px[2] = 228;
			}
			px[3] = 255;
		}
	}
	return bmp;
}


/* Click is handled here. A BButton would deliver to Tracker's window,
 * and the replicant would never see it. */
class GearButton : public BView {
public:
	GearButton(BRect frame)
		:
		BView(frame, "settings", B_FOLLOW_NONE, B_WILL_DRAW),
		fDown(false),
		fGear(NULL)
	{
		SetViewColor(B_TRANSPARENT_COLOR);
		fGear = make_gear((int)frame.Width() + 1);
	}

	~GearButton()
	{
		delete fGear;
	}

	void Draw(BRect) override
	{
		if (fGear == NULL)
			return;
		SetDrawingMode(B_OP_ALPHA);
		SetBlendingMode(B_PIXEL_ALPHA, B_ALPHA_OVERLAY);
		DrawBitmap(fGear, fDown ? BPoint(1, 1) : BPoint(0, 0));
	}

	void MouseDown(BPoint) override
	{
		SetMouseEventMask(B_POINTER_EVENTS, B_LOCK_WINDOW_FOCUS);
		fDown = true;
		Invalidate();
	}

	void MouseUp(BPoint where) override
	{
		bool hit = fDown && Bounds().Contains(where);
		fDown = false;
		Invalidate();
		if (hit)
			open_settings();
	}

private:
	bool fDown;
	BBitmap *fGear;
};


/* The deskbar hides draggers until "show replicants" is on. This one
 * stays visible so he can be picked up and dropped on a shelf. */
class StayDragger : public BDragger {
public:
	StayDragger(BRect frame, BView *target)
		: BDragger(frame, target, B_FOLLOW_NONE, B_WILL_DRAW)
	{
	}

	StayDragger(BMessage *data)
		: BDragger(data)
	{
	}

	static BArchivable *Instantiate(BMessage *data);

	void AttachedToWindow() override
	{
		BDragger::AttachedToWindow();
		if (IsHidden())
			Show();
	}

	void MessageReceived(BMessage *msg) override
	{
		if (msg->what == _SHOW_DRAG_HANDLES_) {
			if (IsHidden())
				Show();
			return;
		}
		BDragger::MessageReceived(msg);
	}
};


class AssistantView : public BView {
public:
	AssistantView(BRect frame, bool tray)
		: BView(frame, "Assistant", B_FOLLOW_NONE,
			B_WILL_DRAW | (tray ? B_PULSE_NEEDED : 0)),
		  fTray(tray)
	{
		_InitCommon();
		if (!tray)
			_BuildChildren();
	}

	AssistantView(BMessage *archive)
		: BView(archive),
		  fFromArchive(true)
	{
		bool tray = false;
		if (archive->FindBool("tray", &tray) == B_OK)
			fTray = tray;
		float scale = 1.0f;
		if (archive->FindFloat("scale", &scale) == B_OK)
			_SetScale(scale);
		if (archive->FindFloat("card_w", &fCardW) != B_OK)
			fCardW = 0;
		if (archive->FindFloat("card_h", &fCardH) != B_OK)
			fCardH = 0;
		_InitCommon();
		/* The card has to exist before Tracker adds this view.
		 * AddChild of the scroll view from AttachedToWindow runs
		 * inside PoseView::AddChild and segfaults the desktop thread. */
		if (!fTray) {
			_EnsurePads();
			_EnsureReader();
			_EnsureSettings();
			_PlaceCard();
			_PlaceReader();
		}
	}

	static BArchivable *Instantiate(BMessage *archive);

	status_t Archive(BMessage *data, bool deep) const override
	{
		/* Pads and the reader are rebuilt on attach. Archiving them
		 * makes a zombie when the add-on symbol is missed. */
		AssistantView *self = const_cast<AssistantView *>(this);
		LinkPad *held[4];
		int n = 0;
		int i;
		status_t status;
		bool heldScroll = false;
		for (i = 0; i < 4; i++) {
			if (fPad[i] != NULL && fPad[i]->Parent() == this) {
				self->RemoveChild(fPad[i]);
				held[n++] = fPad[i];
			}
		}
		if (fScroll != NULL && fScroll->Parent() == this) {
			self->RemoveChild(fScroll);
			heldScroll = true;
		}
		/* The settings button is rebuilt with the card. Archiving it
		 * would add a second one the next time the shelf loads. */
		bool heldSettings = false;
		if (fSettings != NULL && fSettings->Parent() == this) {
			self->RemoveChild(fSettings);
			heldSettings = true;
		}
		status = BView::Archive(data, deep);
		for (i = 0; i < n; i++)
			self->AddChild(held[i]);
		if (heldScroll)
			self->AddChild(fScroll);
		if (heldSettings)
			self->AddChild(fSettings);
		if (status == B_OK)
			status = data->AddString("add_on", kSignature);
		if (status == B_OK)
			status = data->AddBool("tray", fTray);
		if (status == B_OK)
			status = data->AddFloat("scale", fScale);
		if (status == B_OK)
			status = data->AddFloat("card_w", fCardW);
		if (status == B_OK)
			status = data->AddFloat("card_h", fCardH);
		return status;
	}

	status_t AllUnarchived(const BMessage *from) override
	{
		status_t err = BView::AllUnarchived(from);
		fInput = dynamic_cast<BTextControl *>(FindView("ask"));
		fDragger = FindView("_dragger_");
		return err;
	}

	~AssistantView()
	{
		int i;
		delete fRunner;
		fRunner = NULL;
		for (i = 0; i < POSE_COUNT; i++)
			delete fFrame[i];
		delete fLive;
	}

	void SetHosted(bool hosted)
	{
		fHosted = hosted;
	}

	void FocusInput()
	{
		if (fInput != NULL)
			fInput->MakeFocus(true);
	}

	void SetPose(int pose)
	{
		if (pose < 0 || pose >= POSE_COUNT)
			pose = POSE_IDLE;
		fPose = pose;
		fIdleTicks = 0;
		write_pose(kPoseName[pose]);
		_Touch();
	}

	void SetBubble(const char *text)
	{
		if (text == NULL || text[0] == '\0')
			text = "...";
		fBubbleText.SetTo(text);
	}

	/* Sizes the view so the bubble fits the current reply. */
	void LayoutBubble(float *outW, float *outH)
	{
		_PlaceCard();
		*outW = fCard.right + 10;
		*outH = fCard.bottom + 8;
		if (*outW < _FigW())
			*outW = _FigW();
		if (*outH < _FigH())
			*outH = _FigH();
	}

	void Draw(BRect) override
	{
		BBitmap *bmp = fLive != NULL ? fLive : fFrame[fPose];
		BRect dest(0, 0, _FigW(), _FigH());
		if (fTray) {
			if (bmp == NULL) {
				SetHighColor(40, 58, 72);
				FillRect(Bounds());
				return;
			}
			SetDrawingMode(B_OP_COPY);
			DrawBitmap(bmp, Bounds());
			return;
		}
		if (bmp == NULL) {
			SetHighColor(230, 236, 232);
			DrawString(kPoseName[fPose], BPoint(8, _FigH() / 2));
		} else {
			if (fLive == NULL && fPose == POSE_SPEAKING)
				dest.OffsetBy(0, (fTick & 2) ? -2 : 2);
			else if (fLive == NULL && fPose == POSE_IDLE)
				dest.OffsetBy(0, (fTick & 16) ? 1 : 0);
			/* Parent already painted the desk. Alpha 0 slate leaves it. */
			SetDrawingMode(B_OP_ALPHA);
			SetBlendingMode(B_PIXEL_ALPHA, B_ALPHA_OVERLAY);
			DrawBitmap(bmp, dest);
		}
		_DrawCard();
	}

	void Pulse() override
	{
		_Tick();
	}

	void MessageReceived(BMessage *msg) override
	{
		switch (msg->what) {
		case 'tick':
			_Tick();
			break;
		case kAsk:
			ask();
			break;
		case kSettings:
			open_settings();
			break;
		case 'lay ':
			_Layout();
			break;
		case kReply:
			_Reply(msg);
			break;
		case B_MOUSE_WHEEL_CHANGED:
			_Wheel(msg);
			break;
		default:
			BView::MessageReceived(msg);
			break;
		}
	}

	void MouseDown(BPoint where) override
	{
		int32 buttons;
		BPoint anchor, origin, now;
		if (fTray) {
			open_chat(Window());
			return;
		}
		if (fCard.Contains(where)) {
			bool doW = false;
			bool doH = false;
			if (_HitResize(where, &doW, &doH))
				_DragResize(where, doW, doH);
			return;
		}
		if (_OpenHit(where))
			return;
		if (Window() == NULL)
			return;
		buttons = Window()->CurrentMessage()->GetInt32("buttons", 0);
		if ((buttons & B_PRIMARY_MOUSE_BUTTON) == 0)
			return;
		anchor = ConvertToScreen(where);
		origin = fHosted ? Window()->Frame().LeftTop() : Frame().LeftTop();
		while ((buttons & B_PRIMARY_MOUSE_BUTTON) != 0) {
			BPoint local;
			uint32 held = 0;
			GetMouse(&local, &held, false);
			buttons = (int32)held;
			now = ConvertToScreen(local);
			if (fHosted)
				Window()->MoveTo(origin.x + (now.x - anchor.x),
					origin.y + (now.y - anchor.y));
			else
				MoveTo(origin.x + (now.x - anchor.x),
					origin.y + (now.y - anchor.y));
		}
	}

	void AttachedToWindow() override
	{
		BView::AttachedToWindow();
		/* A transparent child is not cut out of the parent, so the
		 * desktop paints the wallpaper under the slate pixels. */
		SetViewColor(B_TRANSPARENT_COLOR);
		if (!fTray)
			SetFlags(Flags() | B_TRANSPARENT_BACKGROUND | B_WILL_DRAW);
		load_client_conf(kClientDefault);
		load_client_conf(kClientConf);
		if (fHosted && Parent() != NULL) {
			Parent()->SetViewColor(B_TRANSPARENT_COLOR);
			Parent()->SetFlags(Parent()->Flags() | B_TRANSPARENT_BACKGROUND);
		}
		if (fInput == NULL)
			fInput = dynamic_cast<BTextControl *>(FindView("ask"));
		if (fDragger == NULL)
			fDragger = FindView("_dragger_");
		if (fInput != NULL) {
			fInput->SetTarget(this);
			fInput->SetDivider(0);
		}
		_EnsurePads();
		_EnsureReader();
		if (!fTray && fRunner == NULL) {
			BMessage tick('tick');
			fRunner = new BMessageRunner(BMessenger(this), &tick, 33333);
		}
		ensure_face();
		if (!fTray && !fFromArchive)
			SetPose(POSE_IDLE);
		/* A hosted window can resize now. On the shelf, PoseView is
		 * still inside AddChild, so the resize waits for 'lay '. */
		if (fHosted)
			_Layout();
		else if (!fTray && Window() != NULL) {
			_ShowText();
			Window()->PostMessage('lay ', this);
		}
	}

	void AllAttached() override
	{
		BView::AllAttached();
		if (fDragger != NULL && fDragger->IsHidden())
			fDragger->Show();
	}

	void DetachedFromWindow() override
	{
		delete fRunner;
		fRunner = NULL;
		BView::DetachedFromWindow();
	}

	void Hold(int pose, int ticks)
	{
		SetPose(pose);
		fPoseUntil = fTick + ticks;
	}

private:
	static constexpr float kCharR = 199;
	static constexpr float kCharB = 224;
	static constexpr int kMaxLines = 32;

	bool fTray = false;
	int fPose = POSE_IDLE;
	int fTick = 0;
	int fIdleTicks = 0;
	int fPoseUntil = 0;
	BBitmap *fLive = NULL;
	int fGen = -1;
	int fSlot = -1;
	BBitmap *fFrame[POSE_COUNT] = {};
	BString fBubbleText;
	BString fLine[kMaxLines];
	int fLineCount = 0;
	float fWidest = 0;
	float fLineH = 16;
	float fAscent = 12;
	float fBodyLeft = 0;
	float fBodyTop = 0;
	float fBodyW = 0;
	float fBodyH = 0;
	float fTailX = 0;
	float fTailY = 0;
	struct {
		BRect box;
		char url[480];
	} fHit[8];
	int fHitCount = 0;
	LinkPad *fPad[4] = {};
	int fMouthX = 168;
	int fMouthY = 211;
	int fBmpW = 320;
	int fBmpH = 360;
	BMessageRunner *fRunner = NULL;
	BTextControl *fInput = NULL;
	BView *fSettings = NULL;
	BView *fDragger = NULL;
	bool fHosted = false;
	bool fBusy = false;
	bool fFromArchive = false;
	float fScale = 1.0f;
	float fCardW = 0;
	float fCardH = 0;
	BRect fCard;
	BubbleText *fReader = NULL;
	BScrollView *fScroll = NULL;

	float _FigW() const
	{
		return kCharR * fScale;
	}

	float _FigH() const
	{
		return kCharB * fScale;
	}

	void _SetScale(float scale)
	{
		if (scale < 0.6f)
			scale = 0.6f;
		if (scale > 2.0f)
			scale = 2.0f;
		fScale = scale;
	}

	/* The frames stay 320x360. Only this blit grows or shrinks.
	 * The field and the bubble type stay the same size. */
	void _Wheel(BMessage *msg)
	{
		float dy = 0;
		float next;
		if (fTray)
			return;
		if (msg->FindFloat("be:wheel_delta_y", &dy) != B_OK || dy == 0)
			return;
		next = fScale + (dy > 0 ? -0.1f : 0.1f);
		if (next < 0.6f)
			next = 0.6f;
		if (next > 2.0f)
			next = 2.0f;
		if (next > fScale - 0.01f && next < fScale + 0.01f)
			return;
		fScale = next;
		_Layout();
		_Touch();
	}

	void _Wrap(float maxText)
	{
		const char *p;
		font_height fh;
		int truncated = 0;
		GetFontHeight(&fh);
		fLineH = fh.ascent + fh.descent + fh.leading;
		if (fLineH < 13)
			fLineH = 14;
		fAscent = fh.ascent;
		fLineCount = 0;
		fWidest = 0;
		p = fBubbleText.String();
		BString cur;
		while (p != NULL && *p != '\0') {
			int len = 0;
			BString word, trial;
			float tw;
			if (*p == '\n' || *p == '\r') {
				_PushLine(cur);
				cur.SetTo("");
				p++;
				continue;
			}
			while (p[len] != '\0' && p[len] != ' ' && p[len] != '\n'
				&& p[len] != '\t' && p[len] != '\r')
				len++;
			word.SetTo(p, len);
			p += len;
			while (*p == ' ' || *p == '\t')
				p++;
			trial = cur;
			if (cur.Length() > 0)
				trial.Append(" ");
			trial.Append(word);
			tw = StringWidth(trial.String());
			if (cur.Length() > 0 && tw > maxText) {
				_PushLine(cur);
				cur = word;
			} else
				cur = trial;
			if (fLineCount >= kMaxLines) {
				truncated = 1;
				break;
			}
		}
		if (cur.Length() > 0 && fLineCount < kMaxLines)
			_PushLine(cur);
		else if (cur.Length() > 0)
			truncated = 1;
		if (truncated && fLineCount > 0)
			fLine[fLineCount - 1].Append("...");
		if (fLineCount == 0)
			_PushLine(BString("..."));
	}

	void _PushLine(const BString &line)
	{
		float w;
		if (fLineCount >= kMaxLines)
			return;
		fLine[fLineCount] = line;
		w = StringWidth(line.String());
		if (w > fWidest)
			fWidest = w;
		fLineCount++;
	}

	void _PlaceBubble()
	{
		float bodyW, bodyH, mx, my, anchor;
		_Wrap(220);
		bodyW = fWidest + 26;
		if (bodyW < 92)
			bodyW = 92;
		if (bodyW > 420)
			bodyW = 420;
		bodyH = fLineCount * fLineH + 20;
		if (bodyH < 42)
			bodyH = 42;
		mx = fBmpW > 0 ? fMouthX * _FigW() / (float)fBmpW : _FigW() * 0.5f;
		my = fBmpH > 0 ? fMouthY * _FigH() / (float)fBmpH : _FigH() * 0.6f;
		fTailX = mx + 6;
		fTailY = my;
		fBodyLeft = mx + 24;
		if (fBodyLeft < 8)
			fBodyLeft = 8;
		anchor = 24;
		if (bodyH < 64)
			anchor = bodyH * 0.42f;
		fBodyTop = my - anchor;
		if (fBodyTop < 4)
			fBodyTop = 4;
		fBodyW = bodyW;
		fBodyH = bodyH;
	}

	void _EnsureReader()
	{
		BRect textFrame(0, 0, 248, 120);
		BRect textRect(4, 2, 244, 118);
		if (fTray || fReader != NULL)
			return;
		fReader = new BubbleText(textFrame, "reply", textRect, B_FOLLOW_ALL);
		fScroll = new BScrollView("reply-scroll", fReader, B_FOLLOW_NONE, 0,
			false, true, B_PLAIN_BORDER);
		fScroll->SetViewColor(255, 255, 255);
		AddChild(fScroll);
	}

	/* Default card sits beside the figure. A drag on the corner stores
	 * the size; a new reply does not grow it. */
	void _PlaceCard()
	{
		if (fCardW < 180)
			fCardW = 300;
		if (fCardH < 96)
			fCardH = 188;
		if (fCardW > 640)
			fCardW = 640;
		if (fCardH > 640)
			fCardH = 640;
		fCard.Set(_FigW() + 12, 8, _FigW() + 12 + fCardW, 8 + fCardH);
		fBodyLeft = fCard.left;
		fBodyTop = fCard.top;
		fBodyW = fCard.Width();
		fBodyH = fCard.Height();
	}

	void _PlaceReader()
	{
		BRect inner;
		if (fScroll == NULL)
			return;
		inner.Set(fCard.left + 5, fCard.top + 5, fCard.right - 5,
			fCard.bottom - 18);
		if (inner.Width() < 40)
			inner.right = inner.left + 40;
		if (inner.Height() < 40)
			inner.bottom = inner.top + 40;
		fScroll->MoveTo(inner.LeftTop());
		/* ResizeBy does not move children until the view has a window,
		 * so a resize here leaves the bar at its birth place. */
		if (fScroll->Window() == NULL)
			return;
		if (fScroll->Bounds().Width() > inner.Width() - 0.5f
			&& fScroll->Bounds().Width() < inner.Width() + 0.5f
			&& fScroll->Bounds().Height() > inner.Height() - 0.5f
			&& fScroll->Bounds().Height() < inner.Height() + 0.5f)
			return;
		fScroll->ResizeTo(inner.Width(), inner.Height());
	}

	bool _HitResize(BPoint where, bool *doW, bool *doH) const
	{
		BRect bottom(fCard.left, fCard.bottom - 16, fCard.right, fCard.bottom);
		BRect corner(fCard.right - 18, fCard.bottom - 16, fCard.right,
			fCard.bottom);
		if (!fCard.Contains(where) || doW == NULL || doH == NULL)
			return false;
		if (corner.Contains(where)) {
			*doW = true;
			*doH = true;
			return true;
		}
		if (bottom.Contains(where)) {
			*doW = false;
			*doH = true;
			return true;
		}
		return false;
	}

	void _DragResize(BPoint where, bool doW, bool doH)
	{
		float startW = fCardW;
		float startH = fCardH;
		BPoint anchor = where;
		uint32 buttons = B_PRIMARY_MOUSE_BUTTON;
		while ((buttons & B_PRIMARY_MOUSE_BUTTON) != 0) {
			BPoint local;
			uint32 held = 0;
			float w = startW;
			float h = startH;
			GetMouse(&local, &held, false);
			buttons = held;
			if (doW)
				w = startW + (local.x - anchor.x);
			if (doH)
				h = startH + (local.y - anchor.y);
			if (w < 180)
				w = 180;
			if (w > 640)
				w = 640;
			if (h < 96)
				h = 96;
			if (h > 640)
				h = 640;
			if (w > fCardW - 0.5f && w < fCardW + 0.5f
				&& h > fCardH - 0.5f && h < fCardH + 0.5f)
				continue;
			fCardW = w;
			fCardH = h;
			_Layout();
		}
	}

	void _StyleLinks()
	{
		const char *text;
		const char *p;
		BFont body(be_plain_font);
		BFont link(be_plain_font);
		rgb_color ink = {28, 32, 38, 255};
		rgb_color blue = {20, 72, 170, 255};
		int32 n;
		if (fReader == NULL)
			return;
		text = fReader->Text();
		n = fReader->TextLength();
		if (text == NULL || n <= 0)
			return;
		body.SetSize(12);
		link.SetSize(12);
		link.SetFace(B_UNDERSCORE_FACE);
		fReader->SetFontAndColor(0, n, &body, B_FONT_ALL, &ink);
		p = text;
		while (p != NULL && *p != '\0') {
			const char *http = strstr(p, "http://");
			const char *https = strstr(p, "https://");
			const char *at = http;
			const char *tok;
			const char *urlEnd;
			int32 start;
			int32 end;
			if (https != NULL && (at == NULL || https < at))
				at = https;
			if (at == NULL)
				break;
			tok = at;
			while (*tok != '\0' && !isspace((unsigned char)*tok))
				tok++;
			urlEnd = tok;
			while (urlEnd > at && strchr(".,;:)]}\"", urlEnd[-1]) != NULL)
				urlEnd--;
			start = (int32)(at - text);
			end = (int32)(urlEnd - text);
			if (end > start + 8)
				fReader->SetFontAndColor(start, end, &link, B_FONT_FACE, &blue);
			p = tok;
		}
	}

	void _ShowText()
	{
		const char *have;
		if (fReader == NULL)
			return;
		if (fBubbleText.Length() == 0)
			fBubbleText.SetTo("...");
		have = fReader->Text();
		if (have != NULL && fBubbleText == have)
			return;
		fReader->SetText(fBubbleText.String());
		_StyleLinks();
		fReader->ScrollTo(0, 0);
	}

	void _DrawCard()
	{
		float x;
		float y;
		if (!fCard.IsValid() || fCard.Width() < 8)
			return;
		/* No filled plate. The text view and the ask field are the
		 * only white pieces, so the desk shows around them. */
		SetDrawingMode(B_OP_COPY);
		SetHighColor(36, 44, 54);
		SetPenSize(1);
		x = fCard.right - 12;
		y = fCard.bottom - 5;
		StrokeLine(BPoint(x, y), BPoint(x + 8, y));
		StrokeLine(BPoint(x + 3, y - 3), BPoint(x + 8, y - 3));
		StrokeLine(BPoint(x + 6, y - 6), BPoint(x + 8, y - 6));
	}

	void _EnsurePads()
	{
		int i;
		if (fTray)
			return;
		for (i = 0; i < 4; i++) {
			char name[8];
			snprintf(name, sizeof name, "link%d", i);
			fPad[i] = dynamic_cast<LinkPad *>(FindView(name));
			if (fPad[i] == NULL) {
				fPad[i] = new LinkPad(BRect(0, 0, 1, 1), i);
				AddChild(fPad[i]);
			}
		}
	}

	void _PlaceLinks()
	{
		int i;
		if (fTray)
			return;
		/* The reply is a text view now. Pads used to cover the blue
		 * words, so they stay hidden. */
		for (i = 0; i < 4; i++) {
			if (fPad[i] != NULL && !fPad[i]->IsHidden())
				fPad[i]->Hide();
		}
	}

	void _WalkLine(const char *s, float x, float base, bool draw)
	{
		const char *p = s != NULL ? s : "";
		while (*p != '\0') {
			const char *http = strstr(p, "http://");
			const char *https = strstr(p, "https://");
			const char *at = http;
			const char *tok;
			const char *urlEnd;
			BString shown;
			BString url;
			float w;
			if (https != NULL && (at == NULL || https < at))
				at = https;
			if (at == NULL) {
				if (draw) {
					SetHighColor(28, 32, 38);
					DrawString(p, BPoint(x, base));
				}
				return;
			}
			if (at > p) {
				BString pre;
				pre.SetTo(p, (int32)(at - p));
				if (draw) {
					SetHighColor(28, 32, 38);
					DrawString(pre.String(), BPoint(x, base));
				}
				x += StringWidth(pre.String());
			}
			tok = at;
			while (*tok != '\0' && !isspace((unsigned char)*tok))
				tok++;
			shown.SetTo(at, (int32)(tok - at));
			urlEnd = tok;
			while (urlEnd > at && strchr(".,;:)]}", urlEnd[-1]) != NULL)
				urlEnd--;
			url.SetTo(at, (int32)(urlEnd - at));
			w = StringWidth(shown.String());
			{
				/* The card stops at 420px. A raw URL is one word, so it
				 * used to paint past the white bubble. Show the part that
				 * fits, and keep the full address for the click. */
				float room = fBodyLeft + fBodyW - 13.0f - x;
				if (room < 48.0f)
					room = 48.0f;
				if (w > room) {
					while (shown.Length() > 12
						&& StringWidth(shown.String()) + StringWidth("...") > room)
						shown.Truncate(shown.Length() - 1);
					shown.Append("...");
					w = StringWidth(shown.String());
				}
			}
			if (draw) {
				SetHighColor(20, 72, 170);
				SetPenSize(1);
				DrawString(shown.String(), BPoint(x, base));
				StrokeLine(BPoint(x, base + 2), BPoint(x + w, base + 2));
			}
			if (fHitCount < 8 && url.Length() > 8) {
				fHit[fHitCount].box.Set(x - 2, base - fAscent, x + w + 2, base + 4);
				snprintf(fHit[fHitCount].url, sizeof fHit[0].url, "%s", url.String());
				fHitCount++;
			}
			x += w;
			p = tok;
		}
	}

	bool _OpenHit(BPoint where)
	{
		int i;
		for (i = 0; i < fHitCount; i++) {
			if (!fHit[i].box.Contains(where))
				continue;
			open_in_browser(fHit[i].url);
			return true;
		}
		return false;
	}

	void open_chat(BWindow *from);

	void _InitCommon()
	{
		int i;
		SetViewColor(B_TRANSPARENT_COLOR);
		if (!fTray)
			SetFlags(Flags() | B_TRANSPARENT_BACKGROUND | B_WILL_DRAW);
		SetFontSize(12);
		fBubbleText.SetTo("Ask me something.");
		for (i = 0; i < POSE_COUNT; i++) {
			BString path;
			if (fFrame[i] != NULL)
				continue;
			path.SetToFormat("%s/%s.ppm", kPoseDir, kPoseName[i]);
			fFrame[i] = load_ppm(path.String());
		}
	}

	void _EnsureSettings()
	{
		if (fTray || fSettings != NULL)
			return;
		fSettings = new GearButton(BRect(0, 0, 25, 25));
		AddChild(fSettings);
	}

	void _BuildChildren()
	{
		fInput = new BTextControl(BRect(0, 240, 200, 264), "ask", NULL, "",
			new BMessage(kAsk));
		fInput->SetDivider(0);
		fInput->SetResizingMode(B_FOLLOW_NONE);
		AddChild(fInput);
		_EnsureSettings();
		fDragger = new StayDragger(BRect(0, 0, 7, 7), this);
		AddChild(fDragger);
		_EnsurePads();
		_EnsureReader();
	}

	void _Touch()
	{
		/* The card is a child of this view. Redrawing the whole card
		 * on every face frame would repaint the reply. */
		Invalidate(BRect(0, 0, _FigW() + 2, _FigH() + 2));
	}

	void _Tick()
	{
		int slot = 0;
		int gen;
		BBitmap *bmp;
		fTick++;
		fIdleTicks++;
		if (fBusy && (fTick % 8) == 0) {
			static const char kSpin[] = "|/-\\";
			char line[24];
			snprintf(line, sizeof line, "Thinking %c", kSpin[(fTick / 8) & 3]);
			fBubbleText.SetTo(line);
			_ShowText();
			_Touch();
		}
		gen = read_gen(&slot);
		if (gen >= 0 && (gen != fGen || slot != fSlot)) {
			int gen2, slot2 = 0;
			bmp = load_face_frame(slot);
			gen2 = read_gen(&slot2);
			if (bmp != NULL && gen2 >= 0 && (gen2 != gen || slot2 != slot)) {
				delete bmp;
				bmp = load_face_frame(slot2);
				gen = gen2;
				slot = slot2;
			}
			if (bmp != NULL) {
				int mx = fMouthX, my = fMouthY;
				find_mouth(bmp, &mx, &my);
				delete fLive;
				fLive = bmp;
				fGen = gen;
				fSlot = slot;
				fBmpW = (int)bmp->Bounds().Width() + 1;
				fBmpH = (int)bmp->Bounds().Height() + 1;
				fMouthX = mx;
				fMouthY = my;
				_Touch();
			}
		}
		if (gDemo && (fTick % 120) == 0 && fPoseUntil == 0)
			SetPose((fPose + 1) % POSE_COUNT);
		if (fPoseUntil != 0 && fTick >= fPoseUntil) {
			fPoseUntil = 0;
			SetPose(POSE_IDLE);
		} else if (fPose == POSE_IDLE && fIdleTicks > 3000) {
			SetPose(POSE_SLEEPING);
		} else if (fLive == NULL && (fPose == POSE_SPEAKING || fPose == POSE_IDLE))
			_Touch();
	}

	void _Layout()
	{
		float viewW;
		float inputTop, inputW, viewHTotal;
		float gearX, gearY, dragX, dragY;
		const float gear = 26;
		if (fTray || fInput == NULL)
			return;
		_EnsureSettings();
		_EnsureReader();
		_PlaceCard();
		viewW = fCard.right + 10;
		if (viewW < _FigW() + 8)
			viewW = _FigW() + 8;
		inputTop = fCard.bottom + 6;
		inputW = fCard.Width();
		if (inputW < 160)
			inputW = 160;
		if (fCard.left + inputW + 10 > viewW)
			viewW = fCard.left + inputW + 10;
		/* Beside the feet, just left of the ask field. No extra row. */
		gearX = fCard.left - 8 - gear;
		gearY = inputTop + (24 - gear) * 0.5f;
		/* The replicant handle sits just past the prompt, not in it. */
		dragX = fCard.left + inputW + 6;
		dragY = inputTop + 8;
		if (dragX + 14 > viewW)
			viewW = dragX + 14;
		viewHTotal = inputTop + 30;
		if (viewHTotal < _FigH())
			viewHTotal = _FigH();
		_PlaceReader();
		if (Frame().Width() > viewW - 1 && Frame().Width() < viewW + 1
			&& Frame().Height() > viewHTotal - 1
			&& Frame().Height() < viewHTotal + 1
			&& fInput->Frame().top > inputTop - 1
			&& fInput->Frame().top < inputTop + 1
			&& fInput->Frame().left > fCard.left - 1
			&& fInput->Frame().left < fCard.left + 1
			&& fSettings != NULL
			&& fSettings->Frame().left > gearX - 1
			&& fSettings->Frame().left < gearX + 1
			&& fSettings->Frame().top > gearY - 1
			&& fSettings->Frame().top < gearY + 1
			&& fDragger != NULL
			&& fDragger->Frame().left > dragX - 1
			&& fDragger->Frame().left < dragX + 1) {
			_ShowText();
			_PlaceLinks();
			return;
		}
		ResizeTo(viewW, viewHTotal);
		fInput->MoveTo(fCard.left, inputTop);
		fInput->ResizeTo(inputW, 24);
		fInput->SetDivider(0);
		if (fSettings != NULL)
			fSettings->MoveTo(gearX, gearY);
		if (fDragger != NULL)
			fDragger->MoveTo(dragX, dragY);
		if (fHosted && Window() != NULL) {
			Window()->SetSizeLimits(200, 2400, 160, 1600);
			Window()->ResizeTo(viewW, viewHTotal);
		}
		_ShowText();
		_PlaceLinks();
		Invalidate();
	}

	void ask()
	{
		AskJob *job;
		thread_id thread;
		if (fBusy || fInput == NULL)
			return;
		if (fInput->Text() == NULL || fInput->Text()[0] == '\0')
			return;
		job = new AskJob;
		job->who = BMessenger(this);
		snprintf(job->text, sizeof job->text, "%s", fInput->Text());
		fInput->SetText("");
		fBusy = true;
		fInput->SetEnabled(false);
		SetPose(POSE_THINKING);
		SetBubble("Thinking.");
		_Layout();
		thread = spawn_thread(ask_thread, "assistant-ask", B_NORMAL_PRIORITY, job);
		if (thread < 0) {
			delete job;
			fBusy = false;
			fInput->SetEnabled(true);
			SetBubble("Could not start the request.");
			Hold(POSE_ERROR, 300);
			_Layout();
			return;
		}
		resume_thread(thread);
	}

	void _Reply(BMessage *msg)
	{
		const char *text = "";
		bool ok = false;
		int words = 0;
		int in = 0;
		const char *p;
		int ticks;
		msg->FindString("text", &text);
		msg->FindBool("ok", &ok);
		SetBubble(text);
		_Layout();
		fBusy = false;
		if (fInput != NULL)
			fInput->SetEnabled(true);
		if (!ok) {
			Hold(POSE_ERROR, 300);
			return;
		}
		for (p = text; p != NULL && *p != '\0'; p++) {
			if (*p == ' ' || *p == '\n' || *p == '\t')
				in = 0;
			else if (!in) {
				words++;
				in = 1;
			}
		}
		if (words < 1)
			words = 1;
		/* 150 wpm aloud: 400 ms a word, the tick is 33 ms, about 12 ticks. */
		ticks = words * 12;
		if (ticks < 24)
			ticks = 24;
		if (ticks > 1800)
			ticks = 1800;
		Hold(POSE_SPEAKING, ticks);
	}
};


BArchivable *
StayDragger::Instantiate(BMessage *data)
{
	if (!validate_instantiation(data, "StayDragger"))
		return NULL;
	return new StayDragger(data);
}


BArchivable *
LinkPad::Instantiate(BMessage *data)
{
	if (!validate_instantiation(data, "LinkPad"))
		return NULL;
	return new LinkPad(data);
}


BArchivable *
AssistantView::Instantiate(BMessage *archive)
{
	if (!validate_instantiation(archive, "AssistantView"))
		return NULL;
	return new AssistantView(archive);
}


static AssistantWindow *gChat = NULL;

class AssistantWindow : public BWindow {
public:
	AssistantWindow(BRect frame)
		: BWindow(frame, B_TRANSLATE_SYSTEM_NAME("Assistant"),
			B_NO_BORDER_WINDOW_LOOK, B_NORMAL_WINDOW_FEEL,
			B_NOT_ZOOMABLE | B_NOT_MINIMIZABLE | B_NOT_RESIZABLE
				| B_WILL_ACCEPT_FIRST_CLICK | B_ASYNCHRONOUS_CONTROLS
				| B_QUIT_ON_WINDOW_CLOSE)
	{
		fFigure = new AssistantView(Bounds(), false);
		fFigure->SetHosted(true);
		AddChild(fFigure);
		ensure_face();
	}

	AssistantView *Figure() const
	{
		return fFigure;
	}

	void Show() override
	{
		BWindow::Show();
		if (Lock()) {
			fFigure->FocusInput();
			Unlock();
		}
	}

	bool QuitRequested() override
	{
		if (gChat == this)
			gChat = NULL;
		return BWindow::QuitRequested();
	}

private:
	AssistantView *fFigure;
};


enum {
	PRESENT_WINDOW = 0,
	PRESENT_SHELVED = 1,
	PRESENT_EXISTING = 2
};


static const bigtime_t kShelfWait = 3000000;


static void
target_shelf(BMessage *msg, int32 window)
{
	msg->AddSpecifier("Shelf");
	msg->AddSpecifier("View", "PoseView");
	msg->AddSpecifier("Window", window);
}


static bool
desktop_shelf(BMessenger tracker, int32 *window, int32 *count)
{
	int32 nwin = 0;
	int32 i;
	BMessage countMsg(B_COUNT_PROPERTIES);
	BMessage reply;
	countMsg.AddSpecifier("Window");
	if (tracker.SendMessage(&countMsg, &reply, kShelfWait, kShelfWait) != B_OK)
		return false;
	if (reply.FindInt32("result", &nwin) != B_OK || nwin < 1)
		return false;
	for (i = 0; i < nwin; i++) {
		BMessage query(B_COUNT_PROPERTIES);
		BMessage ans;
		int32 err = B_OK;
		int32 n = 0;
		query.AddSpecifier("Replicant");
		target_shelf(&query, i);
		if (tracker.SendMessage(&query, &ans, kShelfWait, kShelfWait) != B_OK)
			continue;
		ans.FindInt32("error", &err);
		if (err == B_OK && ans.FindInt32("result", &n) == B_OK) {
			*window = i;
			*count = n;
			return true;
		}
	}
	return false;
}


/* A failed instantiate is a child of PoseView named "<Zombie>".
 * Its filter turns this into a shelf delete. The shelf does not reply. */
static const uint32 kDropZombie = 'JAHA';


/* Tracker finds the add-on by signature, not by the running team.
 * The hint has to be in the MIME database before the shelf message. */
static bool
register_mascot()
{
	app_info info;
	status_t err;
	BMimeType type;
	entry_ref found;
	BPath path;
	char sig[B_MIME_TYPE_LENGTH];

	if (be_app == NULL || be_app->GetAppInfo(&info) != B_OK) {
		fprintf(stderr, "assistant: no app info\n");
		return false;
	}
	BFile file(&info.ref, B_READ_WRITE);
	if (file.InitCheck() == B_OK) {
		BAppFileInfo appInfo(&file);
		if (appInfo.InitCheck() == B_OK
			&& (appInfo.GetSignature(sig) != B_OK || strcmp(sig, kSignature) != 0)) {
			err = appInfo.SetSignature(kSignature);
			fprintf(stderr, "assistant: set signature %d\n", (int)err);
		}
	}
	if (path.SetTo(&info.ref) == B_OK) {
		err = create_app_meta_mime(path.Path(), false, true,
			B_UPDATE_MIME_INFO_FORCE_UPDATE_ALL);
		fprintf(stderr, "assistant: meta mime %d\n", (int)err);
	}
	err = type.SetTo(kSignature);
	if (err != B_OK) {
		fprintf(stderr, "assistant: mime type %d\n", (int)err);
		return false;
	}
	if (!type.IsInstalled()) {
		err = type.Install();
		fprintf(stderr, "assistant: mime install %d\n", (int)err);
		if (err != B_OK)
			return false;
	}
	err = type.SetPreferredApp(kSignature);
	if (err != B_OK)
		fprintf(stderr, "assistant: preferred app %d\n", (int)err);
	err = type.SetAppHint(&info.ref);
	fprintf(stderr, "assistant: app hint %d\n", (int)err);
	if (err != B_OK)
		return false;
	err = be_roster->FindApp(kSignature, &found);
	fprintf(stderr, "assistant: find app %d\n", (int)err);
	return err == B_OK;
}


static void
drop_zombies(BMessenger tracker, int32 window)
{
	int n;
	for (n = 0; n < 4; n++) {
		BMessage del(kDropZombie);
		BMessage ans;
		int32 err = B_OK;
		status_t send;
		del.AddSpecifier("View", "<Zombie>");
		del.AddSpecifier("View", "PoseView");
		del.AddSpecifier("Window", window);
		send = tracker.SendMessage(&del, &ans, 500000, 500000);
		if (send == B_OK) {
			if (ans.FindInt32("error", &err) != B_OK || err != B_OK)
				return;
		}
		fprintf(stderr, "assistant: removed a zombie\n");
	}
}


static bool
replicant_signature(BMessenger tracker, int32 window, int32 index, BString *sig)
{
	BMessage get(B_GET_PROPERTY);
	BMessage ans;
	const char *value = NULL;
	int32 err = B_OK;
	get.AddSpecifier("Signature");
	get.AddSpecifier("Replicant", index);
	target_shelf(&get, window);
	if (tracker.SendMessage(&get, &ans, kShelfWait, kShelfWait) != B_OK)
		return false;
	ans.FindInt32("error", &err);
	if (err != B_OK || ans.FindString("result", &value) != B_OK || value == NULL)
		return false;
	sig->SetTo(value);
	return true;
}


static bool
replicant_name(BMessenger tracker, int32 window, int32 index, BString *name)
{
	BMessage get(B_GET_PROPERTY);
	BMessage ans;
	const char *value = NULL;
	int32 err = B_OK;
	get.AddSpecifier("Name");
	get.AddSpecifier("Replicant", index);
	target_shelf(&get, window);
	if (tracker.SendMessage(&get, &ans, kShelfWait, kShelfWait) != B_OK)
		return false;
	ans.FindInt32("error", &err);
	if (err != B_OK || ans.FindString("result", &value) != B_OK || value == NULL)
		return false;
	name->SetTo(value);
	return true;
}


static bool
replicant_spot(BMessenger tracker, int32 window, int32 index, BPoint *where)
{
	BMessage get(B_GET_PROPERTY);
	BMessage ans;
	BMessage archive;
	BRect frame;
	int32 err = B_OK;
	get.AddSpecifier("Replicant", index);
	target_shelf(&get, window);
	if (tracker.SendMessage(&get, &ans, kShelfWait, kShelfWait) != B_OK)
		return false;
	ans.FindInt32("error", &err);
	if (err != B_OK || ans.FindMessage("result", &archive) != B_OK)
		return false;
	if (archive.FindRect("_frame", &frame) != B_OK)
		return false;
	*where = frame.LeftTop();
	return true;
}


static bool
delete_replicant(BMessenger tracker, int32 window, int32 index)
{
	BMessage del(B_DELETE_PROPERTY);
	BMessage ans;
	int32 err = B_OK;
	del.AddSpecifier("Replicant", index);
	target_shelf(&del, window);
	if (tracker.SendMessage(&del, &ans, kShelfWait, kShelfWait) != B_OK)
		return false;
	ans.FindInt32("error", &err);
	return err == B_OK;
}


/* Puts the figure on Tracker's desktop shelf. replace drops an older
 * copy of this signature and keeps its spot. */
static bool
install_on_desktop(AssistantView *figure, BPoint where, bool replace)
{
	BMessenger tracker("application/x-vnd.Be-TRAK");
	int32 window = 0;
	int32 count = 0;
	int32 i;
	BMessage archive;
	BMessage create(B_CREATE_PROPERTY);
	BMessage ans;
	int32 err = B_ERROR;
	if (!tracker.IsValid() || figure == NULL)
		return false;
	if (!register_mascot()) {
		fprintf(stderr, "assistant: signature is not installed\n");
		return false;
	}
	if (!desktop_shelf(tracker, &window, &count)) {
		fprintf(stderr, "assistant: no desktop shelf\n");
		return false;
	}
	drop_zombies(tracker, window);
	if (!desktop_shelf(tracker, &window, &count)) {
		fprintf(stderr, "assistant: no desktop shelf\n");
		return false;
	}
	for (i = count - 1; i >= 0; i--) {
		BString sig;
		if (!replicant_signature(tracker, window, i, &sig))
			continue;
		if (sig != kSignature)
			continue;
		if (!replace)
			return true;
		replicant_spot(tracker, window, i, &where);
		delete_replicant(tracker, window, i);
	}
	if (figure->Archive(&archive, true) != B_OK)
		return false;
	create.AddMessage("data", &archive);
	create.AddPoint("location", where);
	create.AddSpecifier("Replicant");
	target_shelf(&create, window);
	if (tracker.SendMessage(&create, &ans, kShelfWait, kShelfWait) != B_OK) {
		fprintf(stderr, "assistant: shelf send failed\n");
		return false;
	}
	ans.FindInt32("error", &err);
	if (err != B_OK) {
		fprintf(stderr, "assistant: shelf error %d\n", (int)err);
		return false;
	}
	/* B_OK is also what a zombie gets. A real view answers its name. */
	if (!desktop_shelf(tracker, &window, &count))
		return false;
	for (i = count - 1; i >= 0; i--) {
		BString sig;
		BString name;
		if (!replicant_signature(tracker, window, i, &sig))
			continue;
		if (sig != kSignature)
			continue;
		if (replicant_name(tracker, window, i, &name) && name == "Assistant")
			return true;
		fprintf(stderr, "assistant: shelf view is not the character\n");
		delete_replicant(tracker, window, i);
		drop_zombies(tracker, window);
		return false;
	}
	fprintf(stderr, "assistant: shelf stored a zombie\n");
	drop_zombies(tracker, window);
	return false;
}


static BPoint
default_spot()
{
	BScreen screen;
	BRect frame = screen.Frame();
	float x = frame.Width() * 0.55f;
	float y = 64;
	if (x < 40)
		x = 40;
	if (y < 40)
		y = 40;
	return BPoint(x, y);
}


static int
present_assistant(bool replace)
{
	BPoint where;
	AssistantWindow *win;
	bool shelved = false;
	if (gChat != NULL) {
		gChat->Activate();
		return PRESENT_EXISTING;
	}
	where = default_spot();
	win = new AssistantWindow(BRect(where.x, where.y, where.x + 420, where.y + 320));
	gChat = win;
	if (win->Lock()) {
		shelved = install_on_desktop(win->Figure(), where, replace);
		win->Unlock();
	}
	if (shelved) {
		fprintf(stderr, "assistant: on the desktop\n");
		win->SetFlags(win->Flags() & ~B_QUIT_ON_WINDOW_CLOSE);
		gChat = NULL;
		win->Quit();
		return PRESENT_SHELVED;
	}
	fprintf(stderr, "assistant: desktop shelf missed, borderless window\n");
	win->Show();
	return PRESENT_WINDOW;
}


void
AssistantView::open_chat(BWindow *)
{
	/* Do not quit the team. The tray runs inside Deskbar. */
	present_assistant(false);
}


/* Deskbar needs the image that contains this app. A member function
 * is not a code address, so the marker is an ordinary function here.
 */
static void
assistant_image_marker()
{
}

class AssistantApp : public BApplication {
public:
	AssistantApp()
		: BApplication(kSignature), fDeskbar(false)
	{
	}

	void ArgvReceived(int32 argc, char **argv) override
	{
		int i;
		for (i = 1; i < argc; i++) {
			if (strcmp(argv[i], "--deskbar") == 0)
				fDeskbar = true;
			else if (strcmp(argv[i], "--poses") == 0)
				gDemo = true;
		}
	}

	void ReadyToRun() override
	{
		if (fDeskbar) {
			image_info info;
			int32 cookie = 0;
			entry_ref ref;
			while (get_next_image_info(B_CURRENT_TEAM, &cookie, &info) == B_OK) {
				if ((char *)assistant_image_marker >= (char *)info.text
					&& (char *)assistant_image_marker < (char *)info.text + info.text_size) {
					if (get_ref_for_path(info.name, &ref) == B_OK) {
						BDeskbar deskbar;
						deskbar.AddItem(&ref);
					}
					break;
				}
			}
			Quit();
			return;
		}
		if (present_assistant(true) == PRESENT_SHELVED)
			PostMessage(B_QUIT_REQUESTED);
	}

private:
	bool fDeskbar;
};


extern "C" _EXPORT BView *
instantiate_deskbar_item(float maxWidth, float maxHeight)
{
	load_client_conf(kClientDefault);
	load_client_conf(kClientConf);
	float w = maxWidth > 16 ? maxWidth : 16;
	float h = maxHeight > 16 ? maxHeight : 16;
	return new AssistantView(BRect(0, 0, w - 1, h - 1), true);
}


int
main(int argc, char **argv)
{
	(void)argc;
	(void)argv;
	load_client_conf(kClientDefault);
	load_client_conf(kClientConf);
	AssistantApp app;
	app.Run();
	return 0;
}
