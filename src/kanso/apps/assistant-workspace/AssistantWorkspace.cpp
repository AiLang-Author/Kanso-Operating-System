/* Full Assistant workspace. Kits window on the same per-user socket
 * as the mascot's door and the terminal. It does not open the model port.
 */
#include "AssistantSession.h"

#include <Application.h>
#include <Button.h>
#include <ControlLook.h>
#include <MenuField.h>
#include <MenuItem.h>
#include <Messenger.h>
#include <OS.h>
#include <PopUpMenu.h>
#include <ScrollBar.h>
#include <ScrollView.h>
#include <String.h>
#include <StringView.h>
#include <TextControl.h>
#include <TextView.h>
#include <Window.h>

#include <arpa/inet.h>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <sys/socket.h>
#include <sys/time.h>
#include <sys/un.h>
#include <unistd.h>

static const char* kSignature = "application/x-vnd.Kanso-AssistantWorkspace";
static const uint32 kSend = 'send';
static const uint32 kReply = 'rply';
static const uint32 kOpenSettings = 'setg';
static const uint32 kRestoreSession = 'rstr';

struct AskJob {
	BMessenger who;
	char* body;
};

static bool exchange(const char* body, BString* reply, BString* thought);

static status_t
ask_entry(void* data)
{
	AskJob* job = (AskJob*)data;
	BString reply;
	BString thought;
	BMessage done(kReply);
	bool ok = exchange(job->body, &reply, &thought);
	done.AddBool("ok", ok);
	done.AddString("reply", reply.String());
	done.AddString("thought", thought.String());
	job->who.SendMessage(&done);
	free(job->body);
	delete job;
	return 0;
}

void OpenAssistantSettings();

static bool
session_sock(char* path, size_t n)
{
	const char* home = getenv("HOME");
	if (home == NULL || home[0] != '/')
		return false;
	return snprintf(path, n, "%s/.config/kanso/assistant/session/host.sock", home) < (int)n;
}

static bool
read_small(const char* name, char* buf, size_t n)
{
	const char* home = getenv("HOME");
	char path[512];
	FILE* f;
	buf[0] = '\0';
	if (home == NULL)
		return false;
	snprintf(path, sizeof path, "%s/.config/kanso/assistant/session/%s", home, name);
	f = fopen(path, "r");
	if (f == NULL)
		return false;
	if (fgets(buf, n, f) == NULL)
		buf[0] = '\0';
	fclose(f);
	return true;
}

static void
unescape(const char* q, BString* out)
{
	out->SetTo("");
	while (*q != '\0' && *q != '"') {
		if (*q == '\\' && q[1] != '\0') {
			if (q[1] == 'n')
				*out << '\n';
			else if (q[1] == 't')
				*out << '\t';
			else if (q[1] == 'r') {
			} else if (q[1] == 'u') {
				int i;
				q += 2;
				for (i = 0; i < 4 && *q != '\0'; i++)
					q++;
				continue;
			} else {
				*out << q[1];
			}
			q += 2;
		} else {
			*out << *q++;
		}
	}
}

static bool
json_field(const char* buf, const char* key, BString* out)
{
	char pat[64];
	const char* p;
	size_t n;
	snprintf(pat, sizeof pat, "\"%s\"", key);
	n = strlen(pat);
	p = buf;
	while ((p = strstr(p, pat)) != NULL) {
		const char* v;
		if (strcmp(key, "content") == 0 && p >= buf + 10
			&& memcmp(p - 10, "reasoning_", 10) == 0) {
			p += n;
			continue;
		}
		v = p + n;
		while (*v == ' ' || *v == '\t' || *v == '\n' || *v == '\r')
			v++;
		if (*v != ':') {
			p += n;
			continue;
		}
		v++;
		while (*v == ' ' || *v == '\t' || *v == '\n' || *v == '\r')
			v++;
		if (*v != '"') {
			p += n;
			continue;
		}
		unescape(v + 1, out);
		return true;
	}
	return false;
}

static void
split_think(BString* reply, BString* thought)
{
	const char* s = reply->String();
	const char* a = strstr(s, "<think>");
	const char* b;
	BString inner;
	BString rest;
	if (thought == NULL || a == NULL)
		return;
	b = strstr(a + 7, "</think>");
	if (b == NULL)
		return;
	inner.SetTo(a + 7, (int32)(b - (a + 7)));
	rest.SetTo(s, (int32)(a - s));
	rest.Append(b + 8);
	if (thought->Length() == 0)
		thought->SetTo(inner);
	reply->SetTo(rest);
}

static bool
exchange(const char* body, BString* reply, BString* thought)
{
	char path[512];
	int fd;
	struct sockaddr_un addr;
	unsigned char hdr[4];
	size_t len;
	size_t off;
	struct timeval tv;
	unsigned char rh[4];
	size_t rn;
	char* buf;
	BString text;

	if (thought != NULL)
		thought->SetTo("");
	if (!session_sock(path, sizeof path)) {
		reply->SetTo("HOME is missing.\n");
		return false;
	}
	fd = socket(AF_UNIX, SOCK_STREAM, 0);
	if (fd < 0) {
		reply->SetTo("The service is not running.\n");
		return false;
	}
	memset(&addr, 0, sizeof addr);
	addr.sun_family = AF_UNIX;
	if (strlen(path) >= sizeof addr.sun_path) {
		close(fd);
		reply->SetTo("The service is not running.\n");
		return false;
	}
	memcpy(addr.sun_path, path, strlen(path) + 1);
	if (connect(fd, (struct sockaddr*)&addr, sizeof addr) != 0) {
		close(fd);
		reply->SetTo("The service is not running.\n");
		return false;
	}
	tv.tv_sec = 120;
	tv.tv_usec = 0;
	setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
	len = strlen(body);
	hdr[0] = (len >> 24) & 255;
	hdr[1] = (len >> 16) & 255;
	hdr[2] = (len >> 8) & 255;
	hdr[3] = len & 255;
	off = 0;
	while (off < 4) {
		ssize_t w = write(fd, hdr + off, 4 - off);
		if (w <= 0) {
			close(fd);
			reply->SetTo("The service did not take the message.\n");
			return false;
		}
		off += (size_t)w;
	}
	off = 0;
	while (off < len) {
		ssize_t w = write(fd, body + off, len - off);
		if (w <= 0) {
			close(fd);
			reply->SetTo("The service did not take the message.\n");
			return false;
		}
		off += (size_t)w;
	}
	off = 0;
	while (off < 4) {
		ssize_t r = read(fd, rh + off, 4 - off);
		if (r <= 0) {
			close(fd);
			reply->SetTo("The service did not answer.\n");
			return false;
		}
		off += (size_t)r;
	}
	rn = ((size_t)rh[0] << 24) | ((size_t)rh[1] << 16) | ((size_t)rh[2] << 8) | rh[3];
	if (rn == 0 || rn > 1024 * 1024) {
		close(fd);
		reply->SetTo("The service did not answer.\n");
		return false;
	}
	buf = (char*)malloc(rn + 1);
	if (buf == NULL) {
		close(fd);
		return false;
	}
	off = 0;
	while (off < rn) {
		ssize_t r = read(fd, buf + off, rn - off);
		if (r <= 0) {
			free(buf);
			close(fd);
			reply->SetTo("The service did not answer.\n");
			return false;
		}
		off += (size_t)r;
	}
	buf[rn] = '\0';
	close(fd);
	if (json_field(buf, "content", &text)) {
		reply->SetTo(text);
		if (thought != NULL) {
			if (!json_field(buf, "reasoning_content", thought))
				json_field(buf, "reasoning", thought);
			split_think(reply, thought);
		}
		reply->Append("\n");
		free(buf);
		return true;
	}
	if (strstr(buf, "assistant_upstream") != NULL)
		reply->SetTo("No upstream is configured.\n");
	else
		reply->SetTo("The service did not return a reply.\n");
	free(buf);
	return false;
}

class WorkspaceWindow;

class TickerView : public BView {
public:
	TickerView(BRect frame)
		:
		BView(frame, "header", B_FOLLOW_LEFT_RIGHT | B_FOLLOW_TOP,
			B_WILL_DRAW | B_PULSE_NEEDED)
	{
	}

	void Pulse();
};

/* The terminal's tab page is framed by DrawGroupFrame: three inset lines
 * around the text, not a BScrollView border. A scroll-view border shifts
 * the scrollbar up by one pixel, and that arrow was drawing into the gap
 * under Settings. This well paints the same frame and keeps the scroller
 * inside it.
 */
class TextWell : public BView {
public:
	TextWell(BRect frame, const char* name, uint32 follow)
		:
		BView(frame, name, follow, B_WILL_DRAW)
	{
		SetViewColor(ui_color(B_PANEL_BACKGROUND_COLOR));
	}

	void Draw(BRect updateRect)
	{
		BRect rect = Bounds();
		rgb_color base = ui_color(B_PANEL_BACKGROUND_COLOR);
		be_control_look->DrawGroupFrame(this, rect, updateRect, base);
	}
};

class WorkspaceWindow : public BWindow {
public:
	WorkspaceWindow()
		:
		BWindow(BRect(80, 60, 820, 560), "Assistant workspace",
			B_TITLED_WINDOW, B_QUIT_ON_WINDOW_CLOSE | B_AUTO_UPDATE_SIZE_LIMITS)
	{
		BRect bounds = Bounds();
		float width = bounds.Width();
		float height = bounds.Height();
		const float headerH = 28.0f;
		const float inputH = 34.0f;
		const float thoughtH = 108.0f;
		const float labelH = 18.0f;
		const float inputTop = height - inputH;
		const float labelTop = inputTop - thoughtH - labelH;
		BView* root = new BView(bounds, "root", B_FOLLOW_ALL, B_WILL_DRAW);
		root->SetViewColor(ui_color(B_PANEL_BACKGROUND_COLOR));
		AddChild(root);

		/* Group frame is three pixels. The scroller sits inside it with
		 * no border of its own, so the up-arrow stays in the well.
		 */
		const float edge = 3.0f;
		const float side = 6.0f;
		float wellW = width - side * 2;
		float wellH = labelTop - headerH - 4;
		float innerW = wellW - edge * 2;
		float innerH = wellH - edge * 2;
		float textW = innerW - B_V_SCROLL_BAR_WIDTH - 1;
		float textH = innerH;
		if (textW < 40)
			textW = 40;
		if (textH < 40)
			textH = 40;
		BRect textFrame(0, 0, textW, textH);
		BRect textRect(4, 4, textW - 4, textH - 4);
		fTranscript = new BTextView(textFrame, "transcript", textRect, B_FOLLOW_ALL);
		fTranscript->MakeEditable(false);
		fTranscript->SetStylable(false);
		fTranscript->SetViewColor(ui_color(B_DOCUMENT_BACKGROUND_COLOR));
		BScrollView* scroll = new BScrollView("scroll", fTranscript, B_FOLLOW_ALL, 0,
			false, true, B_NO_BORDER);
		scroll->SetViewColor(ui_color(B_DOCUMENT_BACKGROUND_COLOR));
		TextWell* transcriptWell = new TextWell(BRect(0, 0, 10, 10),
			"transcript-well", B_FOLLOW_ALL);
		transcriptWell->MoveTo(side, headerH);
		transcriptWell->ResizeTo(wellW, wellH);
		PlaceScroll(transcriptWell, scroll);
		root->AddChild(transcriptWell);

		BView* header = new TickerView(BRect(0, 0, width, headerH - 1));
		header->SetViewColor(ui_color(B_PANEL_BACKGROUND_COLOR));
		root->AddChild(header);

		fPose = new BStringView(BRect(8, 4, 120, headerH - 6),
			"pose", "idle", B_FOLLOW_LEFT | B_FOLLOW_TOP);
		header->AddChild(fPose);
		fSessionMenu = new BMenuField(
			BRect(128, 1, width - 100, headerH - 3),
			"session", "Session:", new BPopUpMenu("Sessions"),
			B_FOLLOW_LEFT_RIGHT | B_FOLLOW_TOP);
		fSessionMenu->SetDivider(58);
		header->AddChild(fSessionMenu);
		fSettings = new BButton(
			BRect(width - 92, 1, width - 8, headerH - 3),
			"settings", "Settings", new BMessage(kOpenSettings),
			B_FOLLOW_RIGHT | B_FOLLOW_TOP);
		header->AddChild(fSettings);

		BStringView* thoughtLabel = new BStringView(
			BRect(8, labelTop, width - 8, labelTop + labelH - 2),
			"thought-label", "Thinking",
			B_FOLLOW_LEFT_RIGHT | B_FOLLOW_BOTTOM);
		root->AddChild(thoughtLabel);
		float thoughtWellH = thoughtH - 4;
		float thoughtInnerH = thoughtWellH - edge * 2;
		float thoughtTextH = thoughtInnerH;
		if (thoughtTextH < 24)
			thoughtTextH = 24;
		BRect thoughtFrame(0, 0, textW, thoughtTextH);
		BRect thoughtRect(4, 4, textW - 4, thoughtTextH - 4);
		fThought = new BTextView(thoughtFrame, "thought", thoughtRect,
			B_FOLLOW_ALL);
		fThought->MakeEditable(false);
		fThought->SetStylable(false);
		fThought->SetText("Chain of thought shows here.");
		fThought->SetViewColor(ui_color(B_DOCUMENT_BACKGROUND_COLOR));
		BScrollView* thoughtScroll = new BScrollView("thought-scroll", fThought,
			B_FOLLOW_ALL, 0, false, true, B_NO_BORDER);
		thoughtScroll->SetViewColor(ui_color(B_DOCUMENT_BACKGROUND_COLOR));
		TextWell* thoughtWell = new TextWell(BRect(0, 0, 10, 10),
			"thought-well", B_FOLLOW_LEFT_RIGHT | B_FOLLOW_BOTTOM);
		thoughtWell->MoveTo(side, labelTop + labelH);
		thoughtWell->ResizeTo(wellW, thoughtWellH);
		PlaceScroll(thoughtWell, thoughtScroll);
		root->AddChild(thoughtWell);

		float bottom = inputTop;
		fInput = new BTextControl(
			BRect(8, bottom, bounds.Width() - 92, bottom + 24),
			"input", NULL, "", new BMessage(kSend),
			B_FOLLOW_LEFT_RIGHT | B_FOLLOW_BOTTOM);
		fSend = new BButton(
			BRect(bounds.Width() - 80, bottom, bounds.Width() - 8, bottom + 24),
			"send", "Send", new BMessage(kSend),
			B_FOLLOW_RIGHT | B_FOLLOW_BOTTOM);
		root->AddChild(fInput);
		root->AddChild(fSend);
		fInput->MakeFocus(true);
		fTurns = 0;
		fBusy = false;
		fSent = 0;
		fSpin = -1;
		fSpinFrame = 0;
		FillSessionMenu();
		SetPulseRate(250000);
		PostMessage(kRestoreSession);
	}

	void MessageReceived(BMessage* message)
	{
		const char* id;
		if (message->what == kSend) {
			Send();
			return;
		}
		if (message->what == kReply) {
			Finish(message);
			return;
		}
		if (fBusy && (message->what == kSessionNew || message->what == kSessionOpen
			|| message->what == kRestoreSession))
			return;
		if (message->what == kOpenSettings) {
			OpenAssistantSettings();
			return;
		}
		if (message->what == kRestoreSession) {
			RestoreSession();
			return;
		}
		if (message->what == kSessionNew) {
			StartSession();
			return;
		}
		if (message->what == kSessionOpen && message->FindString("id", &id) == B_OK) {
			OpenSession(id);
			return;
		}
		BWindow::MessageReceived(message);
	}

	void Pulse()
	{
		char pose[64];
		char tool[64];
		BString label;
		read_small("pose.txt", pose, sizeof pose);
		read_small("tool.txt", tool, sizeof tool);
		trim_line(pose);
		trim_line(tool);
		if (pose[0] == '\0')
			label.SetTo("idle");
		else
			label.SetTo(pose);
		if (tool[0] != '\0') {
			label.Append("  ");
			label.Append(tool);
		}
		fPose->SetText(label.String());
		if (fBusy) {
			ShowWait(pose, tool);
			SpinMark();
		}
	}

private:
	void Append(const char* text)
	{
		int32 end = fTranscript->TextLength();
		fTranscript->Select(end, end);
		fTranscript->Insert(text);
		FitTranscript();
		fTranscript->ScrollToOffset(fTranscript->TextLength());
	}

	void FitTranscript()
	{
		float right = fTranscript->Bounds().Width() - 4;
		int32 lines = fTranscript->CountLines();
		float height = fTranscript->Bounds().Height();
		float textHeight;
		if (right < 44)
			right = 44;
		if (lines > 0) {
			textHeight = fTranscript->TextHeight(0, lines - 1) + 8;
			if (textHeight > height)
				height = textHeight;
		}
		fTranscript->SetTextRect(BRect(4, 4, right, height));
	}

	void FrameResized(float width, float height)
	{
		BWindow::FrameResized(width, height);
		FitTranscript();
		FitThought();
	}

	static void trim_line(char* s)
	{
		size_t n;
		if (s == NULL)
			return;
		n = strlen(s);
		while (n > 0 && (s[n - 1] == '\n' || s[n - 1] == '\r' || s[n - 1] == ' '))
			s[--n] = '\0';
	}

	void FitThought()
	{
		float right = fThought->Bounds().Width() - 4;
		int32 lines = fThought->CountLines();
		float height = fThought->Bounds().Height();
		float textHeight;
		if (right < 44)
			right = 44;
		if (lines > 0) {
			textHeight = fThought->TextHeight(0, lines - 1) + 6;
			if (textHeight > height)
				height = textHeight;
		}
		fThought->SetTextRect(BRect(4, 4, right, height));
	}

	void ShowWait(const char* pose, const char* tool)
	{
		char line[240];
		bigtime_t sec = (system_time() - fSent) / 1000000;
		if (sec < 0)
			sec = 0;
		if (pose == NULL || pose[0] == '\0')
			pose = "thinking";
		if (tool != NULL && tool[0] != '\0') {
			snprintf(line, sizeof line, "working\n%.48s · %llds\n%.48s",
				pose, (long long)sec, tool);
		} else {
			snprintf(line, sizeof line, "working\n%.48s · %llds",
				pose, (long long)sec);
		}
		if (fWait == line)
			return;
		fWait.SetTo(line);
		fThought->SetText(line);
		FitThought();
		fThought->ScrollToOffset(0);
	}

	void Finish(BMessage* message)
	{
		const char* reply = "";
		const char* thought = "";
		BString text;
		message->FindString("reply", &reply);
		message->FindString("thought", &thought);
		text.SetTo(reply != NULL ? reply : "");
		while (text.Length() > 0 && (text.ByteAt(text.Length() - 1) == '\n'
			|| text.ByteAt(text.Length() - 1) == '\r'))
			text.Truncate(text.Length() - 1);
		if (text.Length() == 0)
			text.SetTo("The service did not answer.");
		if (fSpin < 0)
			Append("Assistant: ");
		else
			StopSpinner();
		Append(text.String());
		Append("\n\n");
		fBusy = false;
		fWait.SetTo("");
		if (thought != NULL && thought[0] != '\0')
			fThought->SetText(thought);
		else
			fThought->SetText("This reply had no chain of thought.");
		FitThought();
		fThought->ScrollToOffset(0);
		fInput->SetEnabled(true);
		fSend->SetEnabled(true);
		fSend->SetLabel("Send");
		fInput->MakeFocus(true);
		if (fTurns == 0 && (fTitle.Length() == 0
			|| strcmp(fTitle.String(), "New session") == 0)) {
			const char* you = fTranscript->Text();
			if (you != NULL && strncmp(you, "You: ", 5) == 0)
				TitleFrom(you + 5);
		}
		fTurns++;
		SaveCurrent();
		FillSessionMenu();
	}

	void Send()
	{
		BString text(fInput->Text());
		BString body;
		char* escaped;
		AskJob* job;
		thread_id thread;
		if (fBusy || text.Length() == 0)
			return;
		fInput->SetText("");
		EnsureSession();
		Append("You: ");
		Append(text.String());
		Append("\n");
		escaped = Escape(text.String());
		body.SetTo("{\"method\":\"chat\",\"profile\":\"Desktop\",\"messages\":[{\"role\":\"user\",\"content\":\"");
		body.Append(escaped);
		body.Append("\"}]}");
		free(escaped);
		fBusy = true;
		fSent = system_time();
		fWait.SetTo("");
		fInput->SetEnabled(false);
		fSend->SetEnabled(false);
		fSend->SetLabel("Wait");
		fThought->SetText("working\nthinking · 0s");
		FitThought();
		StartSpinner();
		job = new AskJob;
		job->who = BMessenger(this);
		job->body = strdup(body.String());
		if (job->body == NULL) {
			delete job;
			fBusy = false;
			StopSpinner();
			fInput->SetEnabled(true);
			fSend->SetEnabled(true);
			fSend->SetLabel("Send");
			Append("The request could not start.\n\n");
			fThought->SetText("The request could not start.");
			return;
		}
		thread = spawn_thread(ask_entry, "assistant-ask", B_NORMAL_PRIORITY, job);
		if (thread < 0 || resume_thread(thread) != B_OK) {
			if (thread >= 0)
				kill_thread(thread);
			free(job->body);
			delete job;
			fBusy = false;
			StopSpinner();
			fInput->SetEnabled(true);
			fSend->SetEnabled(true);
			fSend->SetLabel("Send");
			Append("The request could not start.\n\n");
			fThought->SetText("The request could not start.");
			return;
		}
	}

	void FillSessionMenu()
	{
		BMenu* menu;
		SessionInfo rows[40];
		int count;
		int i;
		bool marked = false;
		BMenuItem* fresh;
		if (fSessionMenu == NULL)
			return;
		menu = fSessionMenu->Menu();
		while (menu->CountItems() > 0)
			delete menu->RemoveItem((int32)0);
		fresh = new BMenuItem("New session", new BMessage(kSessionNew));
		menu->AddItem(fresh);
		menu->AddSeparatorItem();
		count = session_list(rows, 40);
		if (count == 0) {
			BMenuItem* none = new BMenuItem("No saved sessions", NULL);
			none->SetEnabled(false);
			menu->AddItem(none);
		}
		for (i = 0; i < count; i++) {
			char label[160];
			const char* title = rows[i].title[0] != '\0' ? rows[i].title : "New session";
			BMessage* message = new BMessage(kSessionOpen);
			BMenuItem* item;
			snprintf(label, sizeof label, "%.48s (%d)", title, rows[i].turns);
			message->AddString("id", rows[i].id);
			item = new BMenuItem(label, message);
			menu->AddItem(item);
			if (fSessionId.Length() > 0 && strcmp(fSessionId.String(), rows[i].id) == 0) {
				item->SetMarked(true);
				marked = true;
			}
		}
		if (!marked)
			fresh->SetMarked(true);
		menu->SetTargetForItems(this);
	}

	void EnsureSession()
	{
		char id[96];
		if (fSessionId.Length() > 0)
			return;
		if (!session_new_id(id, sizeof id))
			return;
		fSessionId.SetTo(id);
		fTitle.SetTo("New session");
		fTurns = 0;
		session_write_current(id);
	}

	void TitleFrom(const char* text)
	{
		char title[80];
		size_t n = 0;
		const char* p = text;
		while (*p == ' ')
			p++;
		for (; *p != '\0' && n < 60; p++) {
			char c = (*p == '\n' || *p == '\r' || *p == '\t') ? ' ' : *p;
			if (c == ' ' && (n == 0 || title[n - 1] == ' '))
				continue;
			title[n++] = c;
		}
		while (n > 0 && title[n - 1] == ' ')
			n--;
		title[n] = '\0';
		if (n == 0)
			fTitle.SetTo("New session");
		else
			fTitle.SetTo(title);
	}

	void SaveCurrent()
	{
		char model[160];
		const char* text;
		if (fSessionId.Length() == 0 || !session_id_ok(fSessionId.String()))
			return;
		model[0] = '\0';
		assistant_read_line("model.txt", model, sizeof model);
		text = fTranscript->Text();
		if (text == NULL)
			text = "";
		session_save(fSessionId.String(),
			fTitle.Length() > 0 ? fTitle.String() : "New session",
			model, fTurns, text);
		session_write_current(fSessionId.String());
		NotifySessions();
	}

	void NotifySessions()
	{
		BMessage changed(kSessionsChanged);
		assistant_post("Assistant settings", &changed);
	}

	void RestoreSession()
	{
		char id[96];
		if (!session_read_current(id, sizeof id))
			return;
		OpenSession(id);
	}

	void StartSession()
	{
		char id[96];
		char model[160];
		SaveCurrent();
		if (!session_new_id(id, sizeof id))
			return;
		fSessionId.SetTo(id);
		fTitle.SetTo("New session");
		fTurns = 0;
		fTranscript->SetText("");
		FitTranscript();
		model[0] = '\0';
		assistant_read_line("model.txt", model, sizeof model);
		session_save(id, "New session", model, 0, "");
		session_write_current(id);
		fprintf(stderr, "assistant-workspace: session %s (0 turns)\n", id);
		NotifySessions();
		FillSessionMenu();
	}

	void OpenSession(const char* id)
	{
		char title[96];
		char model[160];
		int turns = 0;
		char* text = NULL;
		if (!session_id_ok(id))
			return;
		if (strcmp(fSessionId.String(), id) != 0)
			SaveCurrent();
		if (!session_load(id, title, sizeof title, model, sizeof model, &turns, &text)) {
			fprintf(stderr, "assistant-workspace: session %s did not load\n", id);
			return;
		}
		fSessionId.SetTo(id);
		fTitle.SetTo(title[0] != '\0' ? title : "New session");
		fTurns = turns;
		fTranscript->SetText(text != NULL ? text : "");
		free(text);
		FitTranscript();
		fTranscript->ScrollToOffset(fTranscript->TextLength());
		session_write_current(id);
		fprintf(stderr, "assistant-workspace: session %s (%d turns)\n", id, turns);
		NotifySessions();
		FillSessionMenu();
	}

	static char* Escape(const char* s)
	{
		size_t n = 0;
		const char* p;
		char* out;
		char* w;
		for (p = s; *p; p++)
			n += (*p == '"' || *p == '\\' || *p == '\n' || *p == '\r') ? 2 : 1;
		out = (char*)malloc(n + 1);
		if (out == NULL)
			return strdup("");
		w = out;
		for (p = s; *p; p++) {
			if (*p == '"' || *p == '\\') {
				*w++ = '\\';
				*w++ = *p;
			} else if (*p == '\n') {
				*w++ = '\\';
				*w++ = 'n';
			} else if (*p == '\r') {
				*w++ = '\\';
				*w++ = 'r';
			} else {
				*w++ = *p;
			}
		}
		*w = '\0';
		return out;
	}

	BStringView* fPose;
	BMenuField* fSessionMenu;
	BButton* fSettings;
	BTextView* fTranscript;
	BTextView* fThought;
	BTextControl* fInput;
	BButton* fSend;
	BString fSessionId;
	BString fTitle;
	BString fWait;
	int fTurns;
	bool fBusy;
	bigtime_t fSent;
	int32 fSpin;
	int fSpinFrame;

	static void PlaceScroll(BView* well, BScrollView* scroll)
	{
		const float edge = 3.0f;
		BScrollBar* bar = scroll->ScrollBar(B_VERTICAL);
		if (bar != NULL)
			bar->SetResizingMode(B_FOLLOW_RIGHT | B_FOLLOW_TOP_BOTTOM);
		scroll->MoveTo(edge, edge);
		scroll->ResizeTo(well->Bounds().Width() - edge * 2,
			well->Bounds().Height() - edge * 2);
		well->AddChild(scroll);
	}

	void StartSpinner()
	{
		Append("Assistant: ");
		fSpin = fTranscript->TextLength();
		fSpinFrame = 0;
		Append("|\n");
	}

	void SpinMark()
	{
		static const char kMark[] = {'|', '/', '-', '\\'};
		char bytes[1];
		if (fSpin < 0)
			return;
		fSpinFrame = (fSpinFrame + 1) & 3;
		bytes[0] = kMark[fSpinFrame];
		fTranscript->Delete(fSpin, fSpin + 1);
		fTranscript->Insert(fSpin, bytes, 1);
	}

	void StopSpinner()
	{
		const char* raw;
		int32 len;
		int32 end;
		if (fSpin < 0)
			return;
		raw = fTranscript->Text();
		len = fTranscript->TextLength();
		end = fSpin + 1;
		if (raw != NULL && end < len && raw[end] == '\n')
			end++;
		fTranscript->Delete(fSpin, end);
		fTranscript->Select(fSpin, fSpin);
		fSpin = -1;
	}
};

void
TickerView::Pulse()
{
	WorkspaceWindow* win = dynamic_cast<WorkspaceWindow*>(Window());
	if (win != NULL)
		win->Pulse();
}

static void
show_workspace()
{
	if (be_app->Lock()) {
		for (int32 i = 0; i < be_app->CountWindows(); i++) {
			BWindow* window = be_app->WindowAt(i);
			if (window != NULL && strcmp(window->Title(), "Assistant workspace") == 0) {
				if (window->IsMinimized())
					window->Minimize(false);
				window->Activate(true);
				be_app->Unlock();
				return;
			}
		}
		be_app->Unlock();
	}
	WorkspaceWindow* window = new WorkspaceWindow();
	window->Show();
}

class WorkspaceApp : public BApplication {
public:
	WorkspaceApp(bool settingsOnly)
		:
		BApplication(kSignature)
	{
		if (settingsOnly)
			OpenAssistantSettings();
		else
			show_workspace();
	}

	void ArgvReceived(int32 argc, char** argv) override
	{
		bool settings = false;
		for (int32 i = 1; i < argc; i++) {
			if (argv[i] != NULL && strcmp(argv[i], "--settings") == 0)
				settings = true;
		}
		if (settings)
			OpenAssistantSettings();
		else
			show_workspace();
	}

	void RefsReceived(BMessage* message) override
	{
		show_workspace();
		BApplication::RefsReceived(message);
	}
};

int
main(int argc, char** argv)
{
	bool settings = false;
	for (int i = 1; i < argc; i++) {
		if (strcmp(argv[i], "--settings") == 0)
			settings = true;
	}
	WorkspaceApp app(settings);
	app.Run();
	return 0;
}
