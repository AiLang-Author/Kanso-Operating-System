/* Assistant settings. Provider, model picker, the model-list update,
 * and saved sessions. The host still calls {upstream}/chat/completions.
 * This window does not open the model port and does not print the key.
 */
#include "AssistantSession.h"

#include <Application.h>
#include <Button.h>
#include <ListView.h>
#include <Menu.h>
#include <MenuField.h>
#include <MenuItem.h>
#include <OS.h>
#include <PopUpMenu.h>
#include <ScrollView.h>
#include <StringItem.h>
#include <StringView.h>
#include <TextControl.h>
#include <Window.h>

#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

static const uint32 kPick = 'pick';
static const uint32 kSave = 'save';
static const uint32 kModel = 'modl';
static const uint32 kUpdate = 'updm';
static const uint32 kUpdated = 'updd';

static const char* kSystem =
	"You are Assistant, a desk character on Kanso. Answer in one or two short sentences.";
static const char* kUpdateScript =
	"/usr/share/kanso/assistant/scripts/fetch_providers.py";

static volatile int g_updating = 0;

/* The host calls {upstream}/chat/completions with a Bearer key.
 * Anthropic, Gemini, MiniMax, and Ollama are absent: their paths are
 * not that call. Their rows in picker.txt stay out of this menu.
 */
struct Choice {
	const char* label;
	const char* hint;
	const char* upstream;
	const char* model;
};

static const Choice kChoices[] = {
	{"Local model", NULL, "http://127.0.0.1:8080/v1", "smollm2:135m"},
	{"AI21", "ai21", "https://api.ai21.com/studio/v1", "jamba-large"},
	{"Alibaba", "alibaba", "https://dashscope-intl.aliyuncs.com/compatible-mode/v1", "qwen3.8-max"},
	{"Baseten", "baseten", "https://inference.baseten.co/v1", "moonshotai/Kimi-K3.1-Pro"},
	{"Chutes", "chutes", "https://llm.chutes.ai/v1", "tencent/Hy4"},
	{"DeepSeek", "deepseek", "https://api.deepseek.com/v1", "deepseek-v4-pro"},
	{"Fireworks", "fireworks", "https://api.fireworks.ai/inference/v1", "accounts/fireworks/models/muse-spark-open"},
	{"Groq", "groq", "https://api.groq.com/openai/v1", "qwen/qwen3.8-27b"},
	{"Hugging Face", "huggingface", "https://router.huggingface.co/v1", "zai-org/GLM-5.3"},
	{"Inception", "inception", "https://api.inceptionlabs.ai/v1", "mercury-3"},
	{"Meta", "meta", "https://api.meta.ai/v1", "muse-wonder-1.0"},
	{"Moonshot", "moonshot", "https://api.moonshot.ai/v1", "kimi-k3.1-pro"},
	{"Novita", "novita", "https://api.novita.ai/openai", "moonshotai/kimi-k3.1-pro"},
	{"Nvidia", "nvidia", "https://integrate.api.nvidia.com/v1", "nvidia/nemotron-3.5-super-vl-120b-a12b"},
	{"OpenAI", "openai", "https://api.openai.com/v1", "gpt-6.1-terra"},
	{"OpenRouter", "openrouter", "https://openrouter.ai/api/v1", "anthropic/claude-sonnet-5.5"},
	{"SiliconFlow", "siliconflow", "https://api.siliconflow.com/v1", "zai-org/GLM-5.3"},
	{"StepFun", "stepfun", "https://api.stepfun.com/v1", "step-5-preview"},
	{"xAI", "xai", "https://api.x.ai/v1", "grok-4.7"},
	{"Xiaomi", "xiaomi", "https://api.xiaomimimo.com/v1", "mimo-v2.6-pro"},
	{"Zhipu", "zhipu", "https://open.bigmodel.cn/api/paas/v4", "glm-5.3"},
};

static const int kChoiceCount = (int)(sizeof kChoices / sizeof kChoices[0]);
static const int kModelCap = 48;

static bool
write_private(const char* path, const char* text)
{
	char tmp[640];
	int fd;
	size_t n;
	size_t off;
	if (snprintf(tmp, sizeof tmp, "%s.tmp", path) >= (int)sizeof tmp)
		return false;
	fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW, 0600);
	if (fd < 0)
		return false;
	if (fchmod(fd, 0600) != 0) {
		close(fd);
		unlink(tmp);
		return false;
	}
	n = strlen(text);
	off = 0;
	while (off < n) {
		ssize_t w = write(fd, text + off, n - off);
		if (w < 0) {
			close(fd);
			unlink(tmp);
			return false;
		}
		off += (size_t)w;
	}
	if (n == 0 || text[n - 1] != '\n') {
		if (write(fd, "\n", 1) != 1) {
			close(fd);
			unlink(tmp);
			return false;
		}
	}
	if (close(fd) != 0) {
		unlink(tmp);
		return false;
	}
	if (rename(tmp, path) != 0) {
		unlink(tmp);
		return false;
	}
	return chmod(path, 0600) == 0;
}

static bool
read_trimmed(const char* path, char* buf, size_t n)
{
	FILE* f = fopen(path, "r");
	size_t len;
	buf[0] = '\0';
	if (f == NULL)
		return false;
	if (fgets(buf, (int)n, f) == NULL)
		buf[0] = '\0';
	fclose(f);
	len = strlen(buf);
	while (len > 0 && (buf[len - 1] == '\n' || buf[len - 1] == '\r' || buf[len - 1] == ' '))
		buf[--len] = '\0';
	return buf[0] != '\0';
}

static bool
upstream_ok(const char* s)
{
	if (strncmp(s, "http://", 7) != 0 && strncmp(s, "https://", 8) != 0)
		return false;
	if (strstr(s, "/api/chat") != NULL)
		return false;
	return true;
}

static bool
model_ok(const char* s)
{
	const char* p;
	if (s == NULL || s[0] == '\0' || strlen(s) > 150)
		return false;
	for (p = s; *p != '\0'; p++) {
		if (*p <= 32 || *p == 127)
			return false;
	}
	return true;
}

static bool
open_picker(FILE** out)
{
	char dir[512];
	char home_picker[640];
	char session_picker[640];
	const char* paths[3];
	int i;
	paths[2] = "/usr/share/kanso/assistant/providers/picker.txt";
	paths[0] = paths[2];
	paths[1] = paths[2];
	if (assistant_dir(dir, sizeof dir)) {
		if (snprintf(home_picker, sizeof home_picker, "%s/providers/picker.txt", dir)
			< (int)sizeof home_picker)
			paths[0] = home_picker;
		if (snprintf(session_picker, sizeof session_picker, "%s/session/picker.txt", dir)
			< (int)sizeof session_picker)
			paths[1] = session_picker;
	}
	for (i = 0; i < 3; i++) {
		FILE* file = fopen(paths[i], "r");
		if (file != NULL) {
			*out = file;
			return true;
		}
	}
	return false;
}

static int
read_picker(const char* hint, char ids[][160], int cap)
{
	FILE* file;
	int count = 0;
	char line[256];
	size_t hint_len;
	if (hint == NULL || cap < 1)
		return 0;
	hint_len = strlen(hint);
	if (!open_picker(&file))
		return 0;
	while (count < cap && fgets(line, (int)sizeof line, file) != NULL) {
		char* p = line;
		size_t len;
		const char* model;
		int i;
		while (*p == ' ' || *p == '\t')
			p++;
		len = strlen(p);
		while (len > 0 && (p[len - 1] == '\n' || p[len - 1] == '\r' || p[len - 1] == ' '))
			p[--len] = '\0';
		if (p[0] == '#' || p[0] == '\0')
			continue;
		if (strncmp(p, hint, hint_len) != 0 || p[hint_len] != ':')
			continue;
		model = p + hint_len + 1;
		if (!model_ok(model))
			continue;
		for (i = 0; i < count; i++) {
			if (strcmp(ids[i], model) == 0)
				break;
		}
		if (i < count)
			continue;
		snprintf(ids[count], 160, "%s", model);
		count++;
	}
	fclose(file);
	return count;
}

struct UpdateJob {
	char script[640];
	char log[640];
};

static int
run_script(const char* script, const char* log_path)
{
	pid_t pid;
	int status = 0;
	pid = fork();
	if (pid < 0)
		return 127;
	if (pid == 0) {
		int log_fd = open(log_path, O_WRONLY | O_CREAT | O_TRUNC, 0600);
		int in_fd = open("/dev/null", O_RDONLY);
		if (log_fd >= 0) {
			fchmod(log_fd, 0600);
			dup2(log_fd, 1);
			dup2(log_fd, 2);
			if (log_fd > 2)
				close(log_fd);
		}
		if (in_fd >= 0) {
			dup2(in_fd, 0);
			if (in_fd > 2)
				close(in_fd);
		}
		execl("/usr/bin/python3", "python3", script, (char*)NULL);
		_exit(127);
	}
	if (waitpid(pid, &status, 0) < 0)
		return 127;
	if (WIFEXITED(status))
		return WEXITSTATUS(status);
	return 127;
}

static int32
update_entry(void* data)
{
	UpdateJob* job = (UpdateJob*)data;
	int code = run_script(job->script, job->log);
	BMessage done(kUpdated);
	free(job);
	g_updating = 0;
	done.AddInt32("code", code);
	assistant_post("Assistant settings", &done);
	return 0;
}

static bool
id_from_label(const char* label, char* id, size_t n)
{
	const char* end;
	size_t len;
	if (label == NULL || label[0] != '[')
		return false;
	end = strchr(label, ']');
	if (end == NULL || end == label + 1)
		return false;
	len = (size_t)(end - (label + 1));
	if (len + 1 > n)
		return false;
	memcpy(id, label + 1, len);
	id[len] = '\0';
	return session_id_ok(id);
}

class SettingsWindow : public BWindow {
public:
	SettingsWindow()
		:
		BWindow(BRect(80, 36, 760, 540), "Assistant settings",
			B_TITLED_WINDOW, B_AUTO_UPDATE_SIZE_LIMITS | B_CLOSE_ON_ESCAPE),
		fIndex(0)
	{
		BRect bounds = Bounds();
		float right = bounds.Width() - 8;
		BView* root = new BView(bounds, "root", B_FOLLOW_ALL, B_WILL_DRAW);
		root->SetViewColor(ui_color(B_PANEL_BACKGROUND_COLOR));
		AddChild(root);

		BPopUpMenu* providers = new BPopUpMenu("provider");
		for (int i = 0; i < kChoiceCount; i++) {
			BMessage* message = new BMessage(kPick);
			message->AddInt32("index", i);
			providers->AddItem(new BMenuItem(kChoices[i].label, message));
		}
		fMenu = new BMenuField(BRect(8, 8, right, 32),
			"provider", "Answer with:", providers, B_FOLLOW_LEFT_RIGHT);
		fMenu->SetDivider(92);
		root->AddChild(fMenu);

		fModels = new BMenuField(BRect(8, 36, right, 60),
			"models", "Model:", new BPopUpMenu("model"), B_FOLLOW_LEFT_RIGHT);
		fModels->SetDivider(92);
		root->AddChild(fModels);

		fModel = new BTextControl(BRect(8, 64, right, 88),
			"model", "Model id:", "", NULL, B_FOLLOW_LEFT_RIGHT);
		fUpstream = new BTextControl(BRect(8, 92, right, 116),
			"upstream", "Upstream:", "", NULL, B_FOLLOW_LEFT_RIGHT);
		fKey = new BTextControl(BRect(8, 120, right, 144),
			"key", "Key:", "", NULL, B_FOLLOW_LEFT_RIGHT);
		fModel->SetDivider(92);
		fUpstream->SetDivider(92);
		fKey->SetDivider(92);
		root->AddChild(fModel);
		root->AddChild(fUpstream);
		root->AddChild(fKey);

		fUpdate = new BButton(BRect(8, 152, 148, 176),
			"update", "Update models", new BMessage(kUpdate));
		fSave = new BButton(BRect(bounds.Width() - 88, 152, right, 176),
			"save", "Save", new BMessage(kSave), B_FOLLOW_RIGHT);
		root->AddChild(fUpdate);
		root->AddChild(fSave);
		if (g_updating)
			fUpdate->SetEnabled(false);

		fStatus = new BStringView(BRect(8, 184, right, 204),
			"status", "A blank key leaves the saved key in place.",
			B_FOLLOW_LEFT_RIGHT);
		root->AddChild(fStatus);

		fSessionLabel = new BStringView(BRect(8, 210, right, 228),
			"sessions-label", "Sessions", B_FOLLOW_LEFT_RIGHT);
		root->AddChild(fSessionLabel);

		BRect listFrame(8, 232, right - B_V_SCROLL_BAR_WIDTH, 400);
		fSessions = new BListView(listFrame, "sessions", B_SINGLE_SELECTION_LIST,
			B_FOLLOW_LEFT_RIGHT | B_FOLLOW_TOP);
		fSessions->SetInvocationMessage(new BMessage(kSessionOpen));
		BScrollView* sessionScroll = new BScrollView("session-scroll", fSessions,
			B_FOLLOW_LEFT_RIGHT | B_FOLLOW_TOP, 0, false, true, B_PLAIN_BORDER);
		root->AddChild(sessionScroll);

		fNew = new BButton(BRect(8, 408, 80, 432),
			"new", "New", new BMessage(kSessionNew));
		fOpen = new BButton(BRect(88, 408, 160, 432),
			"open", "Open", new BMessage(kSessionOpen));
		root->AddChild(fNew);
		root->AddChild(fOpen);

		fSessionStatus = new BStringView(BRect(8, 440, right, 468),
			"session-status", "New starts a session. Open loads one into the workspace.",
			B_FOLLOW_LEFT_RIGHT);
		root->AddChild(fSessionStatus);

		fMenu->Menu()->SetTargetForItems(this);
		fSessions->SetTarget(this);
		fKey->TextView()->HideTyping(true);
		SetSizeLimits(560, 2000, 500, 2000);
		Load();
	}

	void MessageReceived(BMessage* message)
	{
		int32 index;
		const char* model;
		if (message->what == kPick && message->FindInt32("index", &index) == B_OK)
			ApplyChoice(index);
		else if (message->what == kModel && message->FindString("id", &model) == B_OK)
			fModel->SetText(model);
		else if (message->what == kSave)
			Save();
		else if (message->what == kUpdate)
			StartUpdate();
		else if (message->what == kUpdated)
			UpdateFinished(message);
		else if (message->what == kSessionNew)
			PostWorkspace(kSessionNew, NULL);
		else if (message->what == kSessionOpen)
			OpenSelected();
		else if (message->what == kSessionsChanged)
			RefreshSessions();
		else
			BWindow::MessageReceived(message);
	}

	void WindowActivated(bool active)
	{
		if (active)
			RefreshSessions();
		BWindow::WindowActivated(active);
	}

private:
	void ApplyChoice(int index)
	{
		if (index < 0 || index >= kChoiceCount)
			return;
		fIndex = index;
		fUpstream->SetText(kChoices[index].upstream);
		fKey->SetEnabled(kChoices[index].hint != NULL);
		if (kChoices[index].hint == NULL)
			fKey->SetText("");
		FillModels(kChoices[index].hint, kChoices[index].model);
	}

	void FillModels(const char* hint, const char* prefer)
	{
		BMenu* menu = fModels->Menu();
		char ids[kModelCap][160];
		int count = 0;
		int mark = 0;
		int i;
		while (menu->CountItems() > 0)
			delete menu->RemoveItem((int32)0);
		if (hint != NULL)
			count = read_picker(hint, ids, kModelCap);
		if (count == 0 && kChoices[fIndex].model[0] != '\0') {
			snprintf(ids[0], sizeof ids[0], "%s", kChoices[fIndex].model);
			count = 1;
		}
		if (prefer != NULL && model_ok(prefer)) {
			int found = -1;
			for (i = 0; i < count; i++) {
				if (strcmp(ids[i], prefer) == 0)
					found = i;
			}
			if (found >= 0) {
				mark = found;
			} else if (count < kModelCap) {
				for (i = count; i > 0; i--)
					memcpy(ids[i], ids[i - 1], sizeof ids[0]);
				snprintf(ids[0], sizeof ids[0], "%s", prefer);
				count++;
				mark = 0;
			}
		}
		for (i = 0; i < count; i++) {
			BMessage* itemMessage = new BMessage(kModel);
			BMenuItem* item;
			itemMessage->AddString("id", ids[i]);
			item = new BMenuItem(ids[i], itemMessage);
			menu->AddItem(item);
			if (i == mark)
				item->SetMarked(true);
		}
		menu->SetTargetForItems(this);
		if (count > 0 && menu->ItemAt(mark) != NULL)
			fModel->SetText(menu->ItemAt(mark)->Label());
	}

	void Load()
	{
		char dir[512];
		char path[640];
		char upstream[512];
		char model[160];
		int match = 0;
		const char* prefer;
		upstream[0] = '\0';
		model[0] = '\0';
		if (assistant_dir(dir, sizeof dir)) {
			snprintf(path, sizeof path, "%s/upstream.txt", dir);
			read_trimmed(path, upstream, sizeof upstream);
			snprintf(path, sizeof path, "%s/model.txt", dir);
			read_trimmed(path, model, sizeof model);
		}
		for (int i = 0; i < kChoiceCount; i++) {
			if (upstream[0] != '\0' && strcmp(upstream, kChoices[i].upstream) == 0) {
				match = i;
				break;
			}
		}
		if (fMenu->Menu()->ItemAt(match) != NULL)
			fMenu->Menu()->ItemAt(match)->SetMarked(true);
		fIndex = match;
		if (upstream[0] != '\0')
			fUpstream->SetText(upstream);
		else
			fUpstream->SetText(kChoices[match].upstream);
		fKey->SetEnabled(kChoices[match].hint != NULL);
		if (kChoices[match].hint == NULL)
			fKey->SetText("");
		prefer = model[0] != '\0' ? model : kChoices[match].model;
		FillModels(kChoices[match].hint, prefer);
		RefreshSessions();
	}

	void Save()
	{
		char dir[512];
		char path[640];
		char conf[2048];
		char model_copy[160];
		const char* upstream = fUpstream->Text();
		const char* model = fModel->Text();
		const char* key = fKey->Text();
		const char* hint = kChoices[fIndex].hint;
		bool wrote_key = false;

		if (!upstream_ok(upstream) || strlen(upstream) > 500) {
			fStatus->SetText("The upstream must be an http address.");
			return;
		}
		if (!model_ok(model)) {
			fStatus->SetText("The model must be one line.");
			return;
		}
		if (strchr(key, '\n') != NULL || strlen(key) > 200) {
			fStatus->SetText("The key must be one line.");
			return;
		}
		snprintf(model_copy, sizeof model_copy, "%s", model);
		model = model_copy;
		if (!assistant_dir(dir, sizeof dir)) {
			fStatus->SetText("The settings directory could not be created.");
			return;
		}
		snprintf(path, sizeof path, "%s/upstream.txt", dir);
		if (!write_private(path, upstream)) {
			fStatus->SetText("The upstream could not be saved.");
			return;
		}
		snprintf(path, sizeof path, "%s/model.txt", dir);
		if (!write_private(path, model)) {
			fStatus->SetText("The model could not be saved.");
			return;
		}
		if (hint != NULL && key[0] != '\0') {
			snprintf(path, sizeof path, "%s/%s_key", dir, hint);
			if (!write_private(path, key)) {
				fStatus->SetText("The key could not be saved.");
				return;
			}
			wrote_key = true;
			fKey->SetText("");
		}
		if (hint != NULL) {
			char key_path[640];
			snprintf(key_path, sizeof key_path, "%s/%s_key", dir, hint);
			snprintf(conf, sizeof conf,
				"upstream %s\nmodel %s\nsystem %s\napi_key_file %s\n",
				upstream, model, kSystem, key_path);
		} else {
			snprintf(conf, sizeof conf,
				"upstream %s\nmodel %s\nsystem %s\n",
				upstream, model, kSystem);
		}
		snprintf(path, sizeof path, "%s/server.conf", dir);
		if (!write_private(path, conf)) {
			fStatus->SetText("The settings file could not be saved.");
			return;
		}
		FillModels(hint, model);
		if (hint == NULL)
			fStatus->SetText("Saved the local model. No key is sent.");
		else if (wrote_key)
			fStatus->SetText("Saved. The key is mode 600.");
		else {
			struct stat st;
			char key_path[640];
			snprintf(key_path, sizeof key_path, "%s/%s_key", dir, hint);
			if (stat(key_path, &st) == 0 && (st.st_mode & 0777) == 0600)
				fStatus->SetText("Saved. The existing key was left in place.");
			else
				fStatus->SetText("Saved. No key file yet.");
		}
	}

	void StartUpdate()
	{
		char dir[512];
		char script[640];
		UpdateJob* job;
		thread_id thread;
		if (g_updating) {
			fStatus->SetText("An update is already running.");
			return;
		}
		if (!assistant_dir(dir, sizeof dir)) {
			fStatus->SetText("The settings directory could not be created.");
			return;
		}
		if (strchr(dir, '\'') != NULL || strchr(dir, ' ') != NULL) {
			fStatus->SetText("The settings path cannot be used for the update.");
			return;
		}
		snprintf(script, sizeof script, "%s/scripts/fetch_providers.py", dir);
		if (access(script, R_OK) != 0)
			snprintf(script, sizeof script, "%s", kUpdateScript);
		if (access(script, R_OK) != 0) {
			fStatus->SetText("The model update script is not installed.");
			return;
		}
		job = (UpdateJob*)malloc(sizeof *job);
		if (job == NULL) {
			fStatus->SetText("The model update could not start.");
			return;
		}
		snprintf(job->script, sizeof job->script, "%s", script);
		snprintf(job->log, sizeof job->log, "%s/update.log", dir);
		g_updating = 1;
		fUpdate->SetEnabled(false);
		fStatus->SetText("Updating the model list...");
		thread = spawn_thread(update_entry, "model update", B_LOW_PRIORITY, job);
		if (thread < 0 || resume_thread(thread) != B_OK) {
			if (thread >= 0)
				kill_thread(thread);
			free(job);
			g_updating = 0;
			fUpdate->SetEnabled(true);
			fStatus->SetText("The model update could not start.");
		}
	}

	void UpdateFinished(BMessage* message)
	{
		int32 code = 1;
		char model_copy[160];
		message->FindInt32("code", &code);
		g_updating = 0;
		fUpdate->SetEnabled(true);
		snprintf(model_copy, sizeof model_copy, "%s", fModel->Text());
		FillModels(kChoices[fIndex].hint, model_copy);
		if (code == 0)
			fStatus->SetText("Model list updated.");
		else
			fStatus->SetText("The model update failed. See update.log in settings.");
	}

	void RefreshSessions()
	{
		SessionInfo rows[40];
		int count;
		int select = -1;
		char current[96];
		int i;
		if (fSessions == NULL)
			return;
		while (fSessions->CountItems() > 0)
			delete fSessions->RemoveItem((int32)0);
		current[0] = '\0';
		session_read_current(current, sizeof current);
		count = session_list(rows, 40);
		if (count == 0) {
			BStringItem* empty = new BStringItem("(none)");
			empty->SetEnabled(false);
			fSessions->AddItem(empty);
		}
		for (i = 0; i < count; i++) {
			char label[320];
			const char* title = rows[i].title[0] != '\0' ? rows[i].title : "New session";
			const char* model = rows[i].model[0] != '\0' ? rows[i].model : "no model";
			snprintf(label, sizeof label, "[%.80s] %.60s (%d turns, %.80s)",
				rows[i].id, title, rows[i].turns, model);
			fSessions->AddItem(new BStringItem(label));
			if (current[0] != '\0' && strcmp(current, rows[i].id) == 0)
				select = i;
		}
		if (select >= 0)
			fSessions->Select(select);
		if (current[0] != '\0') {
			char status[180];
			snprintf(status, sizeof status, "This session: %s", current);
			fSessionStatus->SetText(status);
		} else {
			fSessionStatus->SetText("No session yet. New starts one.");
		}
	}

	bool QuitRequested() override
	{
		if (be_app != NULL && be_app->CountWindows() <= 1)
			be_app->PostMessage(B_QUIT_REQUESTED);
		return true;
	}

	void OpenSelected()
	{
		int32 index = fSessions->CurrentSelection();
		BStringItem* item;
		char id[96];
		if (index < 0) {
			fSessionStatus->SetText("Select a session to open.");
			return;
		}
		item = (BStringItem*)fSessions->ItemAt(index);
		if (item == NULL || !id_from_label(item->Text(), id, sizeof id)) {
			fSessionStatus->SetText("Select a session to open.");
			return;
		}
		PostWorkspace(kSessionOpen, id);
	}

	void PostWorkspace(uint32 what, const char* id)
	{
		BMessage message(what);
		if (id != NULL)
			message.AddString("id", id);
		assistant_post("Assistant workspace", &message);
	}

	int fIndex;
	BMenuField* fMenu;
	BMenuField* fModels;
	BTextControl* fUpstream;
	BTextControl* fModel;
	BTextControl* fKey;
	BStringView* fStatus;
	BStringView* fSessionLabel;
	BListView* fSessions;
	BStringView* fSessionStatus;
	BButton* fUpdate;
	BButton* fSave;
	BButton* fNew;
	BButton* fOpen;
};

void
OpenAssistantSettings()
{
	if (be_app->Lock()) {
		for (int32 i = 0; i < be_app->CountWindows(); i++) {
			BWindow* window = be_app->WindowAt(i);
			if (window != NULL && strcmp(window->Title(), "Assistant settings") == 0) {
				window->Activate(true);
				be_app->Unlock();
				return;
			}
		}
		be_app->Unlock();
	}
	SettingsWindow* window = new SettingsWindow();
	window->Show();
}
