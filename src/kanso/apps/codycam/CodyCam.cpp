/*
 * Copyright 1998-1999 Be, Inc. All Rights Reserved.
 * Copyright 2003-2019 Haiku, Inc. All rights reserved.
 * Distributed under the terms of the MIT License.
 *
 * Rewritten for Kanso: BVideoCapture preview + FTP/local capture.
 */


#include "CodyCam.h"
#include "RecordClip.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <Alert.h>
#include <BitmapStream.h>
#include <Button.h>
#include <Catalog.h>
#include <FindDirectory.h>
#include <LayoutBuilder.h>
#include <Menu.h>
#include <MenuBar.h>
#include <MenuItem.h>
#include <NodeInfo.h>
#include <ObjectList.h>
#include <Path.h>
#include <PopUpMenu.h>
#include <TabView.h>
#include <TextControl.h>
#include <TranslationUtils.h>
#include <TranslatorFormats.h>

#include "FileUploadClient.h"
#include "FtpClient.h"
#include "SftpClient.h"

#undef B_TRANSLATION_CONTEXT
#define B_TRANSLATION_CONTEXT "CodyCam"

struct RecordJob {
	char	path[512];
	int		seconds;
};

static status_t record_job(void* data);

#define VIDEO_SIZE_X 320
#define VIDEO_SIZE_Y 240

#define WINDOW_SIZE_X (VIDEO_SIZE_X + 80)
#define WINDOW_SIZE_Y (VIDEO_SIZE_Y + 230)


namespace {

const char*
CaptureRateAt(int32 i)
{
	return (i >= 0 && i < kCaptureRatesCount) ? kCaptureRates[i].name : NULL;
}


const char*
UploadClientAt(int32 i)
{
	return (i >= 0 && i < kUploadClientsCount) ? kUploadClients[i] : NULL;
}


}  // anonymous namespace


//	#pragma mark -


CodyCam::CodyCam()
	:
	BApplication("application/x-vnd.Kanso-CodyCam"),
	fWindow(NULL),
	fCapture(NULL),
	fCaptureBitmap(NULL),
	fLastCapture(0)
{
	memset(&fFtpInfo, 0, sizeof(fFtpInfo));
	fFtpInfo.rate = (bigtime_t)B_INFINITE_TIMEOUT;
	fFtpInfo.passiveFtp = true;
	strcpy(fFtpInfo.fileNameText, "filename");

	int32 index = 0;
	kCaptureRates[index++].name = B_TRANSLATE("Every 15 seconds");
	kCaptureRates[index++].name = B_TRANSLATE("Every 30 seconds");
	kCaptureRates[index++].name = B_TRANSLATE("Every minute");
	kCaptureRates[index++].name = B_TRANSLATE("Every 5 minutes");
	kCaptureRates[index++].name = B_TRANSLATE("Every 10 minutes");
	kCaptureRates[index++].name = B_TRANSLATE("Every 15 minutes");
	kCaptureRates[index++].name = B_TRANSLATE("Every 30 minutes");
	kCaptureRates[index++].name = B_TRANSLATE("Every hour");
	kCaptureRates[index++].name = B_TRANSLATE("Every 2 hours");
	kCaptureRates[index++].name = B_TRANSLATE("Every 4 hours");
	kCaptureRates[index++].name = B_TRANSLATE("Every 8 hours");
	kCaptureRates[index++].name = B_TRANSLATE("Every 24 hours");
	kCaptureRates[index++].name = B_TRANSLATE("Never");

	index = 0;
	kUploadClients[index++] = B_TRANSLATE("FTP");
	kUploadClients[index++] = B_TRANSLATE("SFTP");
	kUploadClients[index++] = B_TRANSLATE("Local");

	BPath homeDir;
	if (find_directory(B_USER_DIRECTORY, &homeDir) != B_OK)
		homeDir.SetTo("/boot/home");

	chdir(homeDir.Path());
}


CodyCam::~CodyCam()
{
	_StopCapture();
	delete fCaptureBitmap;
}


void
CodyCam::ReadyToRun()
{
	fWindow = new VideoWindow(
		(const char*) B_TRANSLATE_SYSTEM_NAME("CodyCam"), B_TITLED_WINDOW,
		B_NOT_ZOOMABLE | B_NOT_V_RESIZABLE
		| B_AUTO_UPDATE_SIZE_LIMITS);

	if (_StartCapture() != B_OK)
		fWindow->ToggleMenuOnOff();

	fWindow->ApplyControls();
}


bool
CodyCam::QuitRequested()
{
	_StopCapture();
	return true;
}


void
CodyCam::MessageReceived(BMessage* message)
{
	switch (message->what) {
		case msg_start:
			if (fCapture == NULL || !fCapture->IsRunning())
				_StartCapture();
			break;

		case msg_stop:
			_StopCapture();
			break;

		case msg_record:
		{
			RecordJob* job = new RecordJob;
			snprintf(job->path, sizeof(job->path),
				"/users/admin/Desktop/camera.mov");
			job->seconds = 30;
			thread_id thread = spawn_thread(record_job, "CodyCam record",
				B_LOW_PRIORITY, job);
			if (thread < B_OK) {
				delete job;
				break;
			}
			resume_thread(thread);
			break;
		}

		case msg_ftp_update:
			break;

		default:
			BApplication::MessageReceived(message);
			break;
	}
}


status_t
CodyCam::_StartCapture()
{
	_StopCapture();

	fCapture = new BVideoCapture("CodyCam");

	BObjectList<video_capture_info, true> sources;
	status_t err = fCapture->ListSources(sources);
	if (err != B_OK || sources.CountItems() == 0) {
		delete fCapture;
		fCapture = NULL;
		BString text(B_TRANSLATE("Cannot find a video source.\n"
			"You need a webcam to use %appname%."));
		text.ReplaceFirst("%appname%", B_TRANSLATE_SYSTEM_NAME("CodyCam"));
		fWindow->ErrorAlert(text, B_NAME_NOT_FOUND);
		return B_NAME_NOT_FOUND;
	}

	video_capture_info* first = sources.ItemAt(0);
	err = fCapture->Open(first->id, VIDEO_SIZE_X, VIDEO_SIZE_Y, 30);
	if (err != B_OK) {
		delete fCapture;
		fCapture = NULL;
		fWindow->ErrorAlert(B_TRANSLATE("Cannot open camera."), err);
		return err;
	}

	const video_capture_format& fmt = fCapture->Format();
	delete fCaptureBitmap;
	fCaptureBitmap = new BBitmap(
		BRect(0, 0, fmt.width - 1, fmt.height - 1), B_RGB32, false, false);

	fCapture->SetFrameHook(_FrameReceived, this);
	fCapture->Start();

	return B_OK;
}


void
CodyCam::_StopCapture()
{
	if (fCapture != NULL) {
		fCapture->Stop();
		fCapture->Close();
		delete fCapture;
		fCapture = NULL;
	}
}


void
CodyCam::_FrameReceived(void* cookie, BBitmap* frame, bigtime_t timestamp)
{
	CodyCam* app = static_cast<CodyCam*>(cookie);
	VideoWindow* window = app->fWindow;
	if (window == NULL)
		return;

	BView* view = window->VideoView();
	if (window->Lock()) {
		view->DrawBitmap(frame, view->Bounds());
		window->Unlock();
	}

	if (app->fFtpInfo.rate != (bigtime_t)B_INFINITE_TIMEOUT) {
		bigtime_t now = system_time();
		if (app->fLastCapture == 0
			|| now - app->fLastCapture >= app->fFtpInfo.rate) {
			memcpy(app->fCaptureBitmap->Bits(), frame->Bits(),
				frame->BitsLength());
			app->_FtpCapture();
			app->fLastCapture = now;
		}
	}
}


status_t
CodyCam::_FtpCapture()
{
	if (fFtpInfo.uploadClient == 2) {
		char fullPath[B_PATH_NAME_LENGTH];
		snprintf(fullPath, B_PATH_NAME_LENGTH, "%s/%s",
			fFtpInfo.directoryText, fFtpInfo.fileNameText);
		return _LocalSave(fullPath, fCaptureBitmap);
	}

	status_t status = _LocalSave(fFtpInfo.fileNameText, fCaptureBitmap);
	if (status == B_OK)
		return _FtpSave(fFtpInfo.fileNameText);
	return status;
}


void
CodyCam::_UpdateFtpStatus(const char* status)
{
	printf("FTP STATUS: %s\n", status);
	BStringView* line = fWindow->StatusLine();
	if (fWindow->Lock()) {
		line->SetText(status);
		fWindow->Unlock();
	}
}


status_t
CodyCam::_LocalSave(const char* filename, BBitmap* bitmap)
{
	_UpdateFtpStatus(B_TRANSLATE("Capturing Image" B_UTF8_ELLIPSIS));

	BFile output;
	if (output.SetTo(filename, B_READ_WRITE | B_CREATE_FILE | B_ERASE_FILE)
		!= B_OK) {
		_UpdateFtpStatus(B_TRANSLATE("Error creating output file"));
		return B_ERROR;
	}

	BBitmapStream input(bitmap);
	status_t err = BTranslatorRoster::Default()->Translate(&input, NULL,
		NULL, &output, fFtpInfo.imageFormat);
	if (err == B_OK) {
		translation_format* formats;
		int32 count;
		err = BTranslatorRoster::Default()->GetOutputFormats(
			fFtpInfo.translator, (const translation_format**)&formats, &count);
		if (err == B_OK) {
			for (int32 i = 0; i < count; i++) {
				if (formats[i].type == fFtpInfo.imageFormat) {
					BNodeInfo ninfo(&output);
					ninfo.SetType(formats[i].MIME);
					break;
				}
			}
		}
	} else {
		_UpdateFtpStatus(B_TRANSLATE("Error writing output file"));
	}

	input.DetachBitmap(&bitmap);
	return err;
}


status_t
CodyCam::_FtpSave(const char* filename)
{
	FileUploadClient* ftp;

	switch (fFtpInfo.uploadClient) {
		case 0:
			ftp = new FtpClient;
			break;
		case 1:
			ftp = new SftpClient;
			break;
		default:
			return B_OK;
	}

	ftp->SetPassive(fFtpInfo.passiveFtp);

	_UpdateFtpStatus(B_TRANSLATE("Logging in" B_UTF8_ELLIPSIS));
	if (ftp->Connect((string)fFtpInfo.serverText, (string)fFtpInfo.loginText,
		(string)fFtpInfo.passwordText)) {
		_UpdateFtpStatus(B_TRANSLATE("Connected" B_UTF8_ELLIPSIS));

		if (ftp->ChangeDir((string)fFtpInfo.directoryText)) {
			_UpdateFtpStatus(B_TRANSLATE("Upload" B_UTF8_ELLIPSIS));

			if (ftp->PutFile((string)filename, (string)"temp")) {
				ftp->Chmod((string)"temp", (string)"644");
				_UpdateFtpStatus(B_TRANSLATE("Renaming" B_UTF8_ELLIPSIS));

				if (ftp->MoveFile((string)"temp", (string)filename)) {
					uint32 time = real_time_clock();
					char s[80];
					strcpy(s, B_TRANSLATE("Last Capture: "));
					strcat(s, ctime((const time_t*)&time));
					s[strlen(s) - 1] = 0;
					_UpdateFtpStatus(s);
					delete ftp;
					return B_OK;
				} else
					_UpdateFtpStatus(B_TRANSLATE("Rename failed"));
			} else
				_UpdateFtpStatus(B_TRANSLATE("File upload failed"));
		} else
			_UpdateFtpStatus(B_TRANSLATE("Couldn't find requested directory on "
				"server"));
	}
	else
		_UpdateFtpStatus(B_TRANSLATE("Server login failed"));

	delete ftp;
	return B_ERROR;
}


//	#pragma mark - Video Window Class


VideoWindow::VideoWindow(const char* title, window_type type,
		uint32 flags)
	:
	BWindow(BRect(50, 50, 50, 50), title, type, flags),
	fVideoView(NULL)
{
	_SetUpSettings("codycam", "");

	BMenuBar* menuBar = new BMenuBar("menu bar");

	BMenuItem* menuItem;
	fMenu = new BMenu(B_TRANSLATE("File"));

	menuItem = new BMenuItem(B_TRANSLATE("Start video"),
		new BMessage(msg_start), 'A');
	menuItem->SetTarget(be_app);
	fMenu->AddItem(menuItem);

	menuItem = new BMenuItem(B_TRANSLATE("Stop video"),
		new BMessage(msg_stop), 'O');
	menuItem->SetTarget(be_app);
	fMenu->AddItem(menuItem);

	menuItem = new BMenuItem(B_TRANSLATE("Record 30 seconds"),
		new BMessage(msg_record), 'R');
	menuItem->SetTarget(be_app);
	fMenu->AddItem(menuItem);

	fMenu->AddSeparatorItem();

	menuItem = new BMenuItem(B_TRANSLATE("Quit"),
		new BMessage(B_QUIT_REQUESTED), 'Q');
	menuItem->SetTarget(be_app);
	fMenu->AddItem(menuItem);

	menuBar->AddItem(fMenu);

	_BuildCaptureControls();

	BBox* box = new BBox("box");
	BGroupLayout* layout = new BGroupLayout(B_VERTICAL);
	box->SetLayout(layout);
	layout->SetInsets(2, 2, 2, 2);
	box->AddChild(fVideoView);
	box->AddChild(fErrorView);

	BLayoutBuilder::Group<>(this, B_VERTICAL, 0)
		.Add(menuBar)
		.AddGroup(B_VERTICAL)
			.SetInsets(B_USE_WINDOW_SPACING)
			.AddGroup(B_HORIZONTAL)
				.AddGlue()
				.Add(box)
				.AddGlue()
			.End()
			.AddGroup(B_HORIZONTAL, B_USE_DEFAULT_SPACING)
				.Add(fCaptureSetupBox)
				.Add(fFtpSetupBox)
				.End()
			.Add(fStatusLine)
			.End()
		.AddGlue();

	Show();
}


VideoWindow::~VideoWindow()
{
	_QuitSettings();
}


bool
VideoWindow::QuitRequested()
{
	be_app->PostMessage(B_QUIT_REQUESTED);
	return false;
}


void
VideoWindow::MessageReceived(BMessage* message)
{
	ftp_msg_info* info = ((CodyCam*)be_app)->FtpInfo();

	switch (message->what) {
		case msg_filename:
		{
			BControl* control = NULL;
			message->FindPointer("source", (void**)&control);
			if (control != NULL)
				strlcpy(info->fileNameText,
					((BTextControl*)control)->Text(), 64);
			break;
		}

		case msg_rate_changed: {
			int32 seconds;
			message->FindInt32("seconds", &seconds);
			if (seconds == 0)
				info->rate = (bigtime_t)(B_INFINITE_TIMEOUT);
			else
				info->rate = (bigtime_t)(seconds * 1000000LL);
			break;
		}

		case msg_translate:
			message->FindInt32("be:type", (int32*)&(info->imageFormat));
			message->FindInt32("be:translator", &(info->translator));
			break;

		case msg_upl_client:
			message->FindInt32("client", &(info->uploadClient));
			_UploadClientChanged();
			break;

		case msg_server:
		{
			BControl* control = NULL;
			message->FindPointer("source", (void**)&control);
			if (control != NULL)
				strlcpy(info->serverText,
					((BTextControl*)control)->Text(), 64);
			break;
		}

		case msg_login:
		{
			BControl* control = NULL;
			message->FindPointer("source", (void**)&control);
			if (control != NULL)
				strlcpy(info->loginText,
					((BTextControl*)control)->Text(), 64);
			break;
		}

		case msg_password:
		{
			BControl* control = NULL;
			message->FindPointer("source", (void**)&control);
			if (control != NULL)
				strlcpy(info->passwordText,
					((BTextControl*)control)->Text(), 64);
			break;
		}

		case msg_directory:
		{
			BControl* control = NULL;
			message->FindPointer("source", (void**)&control);
			if (control != NULL)
				strlcpy(info->directoryText,
					((BTextControl*)control)->Text(), 64);
			break;
		}

		case msg_passiveftp:
		{
			BControl* control = NULL;
			message->FindPointer("source", (void**)&control);
			if (control != NULL)
				info->passiveFtp = ((BCheckBox*)control)->Value();
			break;
		}

		default:
			BWindow::MessageReceived(message);
			return;
	}
}


BView*
VideoWindow::VideoView()
{
	return fVideoView;
}


BStringView*
VideoWindow::StatusLine()
{
	return fStatusLine;
}


void
VideoWindow::_BuildCaptureControls()
{
	fVideoView = new BView("Video preview", B_WILL_DRAW);
	fVideoView->SetExplicitMinSize(BSize(VIDEO_SIZE_X, VIDEO_SIZE_Y));
	fVideoView->SetExplicitMaxSize(BSize(VIDEO_SIZE_X, VIDEO_SIZE_Y));

	fErrorView = new BTextView("error");
	fErrorView->SetViewColor(ui_color(B_PANEL_BACKGROUND_COLOR));

	BGridLayout* controlsLayout = new BGridLayout(B_USE_DEFAULT_SPACING,
		B_USE_SMALL_SPACING);
	controlsLayout->SetInsets(B_USE_SMALL_SPACING);

	BView* controlView = new BView("Controls", B_SUPPORTS_LAYOUT, NULL);
	controlView->SetLayout(controlsLayout);

	fCaptureSetupBox = new BBox("Capture Controls", B_WILL_DRAW);
	fCaptureSetupBox->SetLabel(B_TRANSLATE("Capture controls"));
	fCaptureSetupBox->AddChild(controlView);

	fFileName = new BTextControl("File Name", B_TRANSLATE("File name:"),
		fFilenameSetting->Value(), new BMessage(msg_filename));
	fFileName->SetTarget(BMessenger(NULL, this));

	fImageFormatMenu = new BPopUpMenu(B_TRANSLATE("Image Format Menu"));
	BTranslationUtils::AddTranslationItems(fImageFormatMenu,
		B_TRANSLATOR_BITMAP);
	fImageFormatMenu->SetTargetForItems(this);

	if (fImageFormatSettings->Value()
		&& fImageFormatMenu->FindItem(fImageFormatSettings->Value()) != NULL) {
		fImageFormatMenu->FindItem(
			fImageFormatSettings->Value())->SetMarked(true);
	} else if (fImageFormatMenu->FindItem("JPEG image") != NULL)
		fImageFormatMenu->FindItem("JPEG image")->SetMarked(true);
	else
		fImageFormatMenu->ItemAt(0)->SetMarked(true);

	fImageFormatSelector = new BMenuField("Format", B_TRANSLATE("Format:"),
		fImageFormatMenu);

	fCaptureRateMenu = new BPopUpMenu(B_TRANSLATE("Capture Rate Menu"));
	for (int32 i = 0; i < kCaptureRatesCount; i++) {
		BMessage* itemMessage = new BMessage(msg_rate_changed);
		itemMessage->AddInt32("seconds", kCaptureRates[i].seconds);
		fCaptureRateMenu->AddItem(new BMenuItem(kCaptureRates[i].name,
			itemMessage));
	}
	fCaptureRateMenu->SetTargetForItems(this);
	fCaptureRateMenu->FindItem(fCaptureRateSetting->Value())->SetMarked(true);
	fCaptureRateSelector = new BMenuField("Rate", B_TRANSLATE("Rate:"),
		fCaptureRateMenu);

	BLayoutBuilder::Grid<>(controlsLayout)
		.AddTextControl(fFileName, 0, 0)
		.AddMenuField(fImageFormatSelector, 0, 1)
		.AddMenuField(fCaptureRateSelector, 0, 2)
		.Add(BSpaceLayoutItem::CreateGlue(), 0, 3, 2, 1);

	BGridLayout* ftpLayout = new BGridLayout(B_USE_DEFAULT_SPACING,
		B_USE_SMALL_SPACING);
	ftpLayout->SetInsets(B_USE_SMALL_SPACING);

	BView* outputView = new BView("Output", B_SUPPORTS_LAYOUT, NULL);
	outputView->SetLayout(ftpLayout);

	fFtpSetupBox = new BBox("FTP Setup", B_WILL_DRAW);
	fFtpSetupBox->SetLabel(B_TRANSLATE("Output"));
	fFtpSetupBox->AddChild(outputView);
	float minWidth = be_plain_font->StringWidth(
		"The server label plus ftp.reasonably.com");
	fFtpSetupBox->SetExplicitMinSize(BSize(minWidth, B_SIZE_UNSET));
	fFtpSetupBox->SetExplicitMaxSize(BSize(B_SIZE_UNLIMITED, B_SIZE_UNSET));

	fUploadClientMenu = new BPopUpMenu(B_TRANSLATE("Send to" B_UTF8_ELLIPSIS));
	for (int i = 0; i < kUploadClientsCount; i++) {
		BMessage* m = new BMessage(msg_upl_client);
		m->AddInt32("client", i);
		fUploadClientMenu->AddItem(new BMenuItem(kUploadClients[i], m));
	}

	fUploadClientMenu->SetTargetForItems(this);
	fUploadClientMenu->FindItem(fUploadClientSetting->Value())->SetMarked(true);

	fUploadClientSelector = new BMenuField("UploadClient", NULL,
		fUploadClientMenu);

	fUploadClientSelector->SetLabel(B_TRANSLATE("Type:"));

	fServerName = new BTextControl("Server", B_TRANSLATE("Server:"),
		fServerSetting->Value(), new BMessage(msg_server));
	fServerName->SetTarget(this);

	fLoginId = new BTextControl("Login", B_TRANSLATE("Login:"),
		fLoginSetting->Value(), new BMessage(msg_login));
	fLoginId->SetTarget(this);

	fPassword = new BTextControl("Password", B_TRANSLATE("Password:"),
		fPasswordSetting->Value(), new BMessage(msg_password));
	fPassword->SetTarget(this);
	fPassword->TextView()->HideTyping(true);
	fPassword->SetText(fPasswordSetting->Value());

	fDirectory = new BTextControl("Directory", B_TRANSLATE("Directory:"),
		fDirectorySetting->Value(), new BMessage(msg_directory));
	fDirectory->SetTarget(this);

	fPassiveFtp = new BCheckBox("Passive FTP", B_TRANSLATE("Passive FTP"),
		new BMessage(msg_passiveftp));
	fPassiveFtp->SetTarget(this);
	fPassiveFtp->SetValue(fPassiveFtpSetting->Value());
	fPassiveFtp->SetExplicitMaxSize(BSize(B_SIZE_UNLIMITED, B_SIZE_UNSET));

	BLayoutBuilder::Grid<>(ftpLayout)
		.AddMenuField(fUploadClientSelector, 0, 0)
		.AddTextControl(fServerName, 0, 1)
		.AddTextControl(fLoginId, 0, 2)
		.AddTextControl(fPassword, 0, 3)
		.AddTextControl(fDirectory, 0, 4)
		.Add(fPassiveFtp, 0, 5, 2, 1);

	fStatusLine = new BStringView("Status Line",
		B_TRANSLATE("Waiting" B_UTF8_ELLIPSIS));
	fStatusLine->SetExplicitMaxSize(BSize(B_SIZE_UNLIMITED, B_SIZE_UNSET));
}


void
VideoWindow::ApplyControls()
{
	if (!Lock())
		return;

	fFileName->Invoke();
	PostMessage(fImageFormatMenu->FindMarked()->Message());
	PostMessage(fCaptureRateMenu->FindMarked()->Message());
	PostMessage(fUploadClientMenu->FindMarked()->Message());
	fServerName->Invoke();
	fLoginId->Invoke();
	fPassword->Invoke();
	fDirectory->Invoke();
	fPassiveFtp->Invoke();

	Unlock();
}


void
VideoWindow::ErrorAlert(const char* message, status_t err)
{
	Lock();
	fErrorView->SetText(message);
	fErrorView->MakeEditable(false);
	fErrorView->MakeSelectable(false);
	fErrorView->SetWordWrap(true);
	fErrorView->SetAlignment(B_ALIGN_CENTER);
	fErrorView->SetExplicitMinSize(BSize(VIDEO_SIZE_X, VIDEO_SIZE_Y));
	fErrorView->SetExplicitMaxSize(BSize(VIDEO_SIZE_X, VIDEO_SIZE_Y));
	fErrorView->Show();
	fVideoView->Hide();
	Unlock();

	printf("%s\n%s [%" B_PRIx32 "]", message, strerror(err), err);
}


void
VideoWindow::_SetUpSettings(const char* filename, const char* dirname)
{
	fSettings = new Settings(filename, dirname);

	fServerSetting = new StringValueSetting("Server", "ftp.my.server",
		B_TRANSLATE("server address expected"));

	fLoginSetting = new StringValueSetting("Login", "loginID",
		B_TRANSLATE("login ID expected"));

	fPasswordSetting = new StringValueSetting("Password",
		B_TRANSLATE("password"), B_TRANSLATE("password expected"));

	fDirectorySetting = new StringValueSetting("Directory", "web/images",
		B_TRANSLATE("destination directory expected"));

	fPassiveFtpSetting = new BooleanValueSetting("PassiveFtp", 1);

	fFilenameSetting = new StringValueSetting("StillImageFilename",
		"codycam.jpg", B_TRANSLATE("still image filename expected"));

	fImageFormatSettings = new StringValueSetting("ImageFileFormat",
		B_TRANSLATE("JPEG image"), B_TRANSLATE("image file format expected"));

	fCaptureRateSetting = new EnumeratedStringValueSetting("CaptureRate",
		kCaptureRates[3].name, &CaptureRateAt,
		B_TRANSLATE("capture rate expected"),
		"unrecognized capture rate specified");

	fUploadClientSetting = new EnumeratedStringValueSetting("UploadClient",
		B_TRANSLATE("FTP"), &UploadClientAt,
		B_TRANSLATE("upload client name expected"),
		B_TRANSLATE("unrecognized upload client specified"));

	fSettings->Add(fServerSetting);
	fSettings->Add(fLoginSetting);
	fSettings->Add(fPasswordSetting);
	fSettings->Add(fDirectorySetting);
	fSettings->Add(fPassiveFtpSetting);
	fSettings->Add(fFilenameSetting);
	fSettings->Add(fImageFormatSettings);
	fSettings->Add(fCaptureRateSetting);
	fSettings->Add(fUploadClientSetting);

	fSettings->TryReadingSettings();
}


void
VideoWindow::_UploadClientChanged()
{
	ftp_msg_info* info = ((CodyCam*)be_app)->FtpInfo();
	bool enableServerControls = info->uploadClient < 2;
	fServerName->SetEnabled(enableServerControls);
	fLoginId->SetEnabled(enableServerControls);
	fPassword->SetEnabled(enableServerControls);
	fDirectory->SetEnabled(enableServerControls);
	fPassiveFtp->SetEnabled(enableServerControls);
}


void
VideoWindow::_QuitSettings()
{
	fServerSetting->ValueChanged(fServerName->Text());
	fLoginSetting->ValueChanged(fLoginId->Text());
	ftp_msg_info* info = ((CodyCam*)be_app)->FtpInfo();
	fPasswordSetting->ValueChanged(info->passwordText);
	fDirectorySetting->ValueChanged(fDirectory->Text());
	fPassiveFtpSetting->ValueChanged(fPassiveFtp->Value());
	fFilenameSetting->ValueChanged(fFileName->Text());
	fImageFormatSettings->ValueChanged(fImageFormatMenu->FindMarked()->Label());
	fCaptureRateSetting->ValueChanged(fCaptureRateMenu->FindMarked()->Label());
	fUploadClientSetting->ValueChanged(
		fUploadClientMenu->FindMarked()->Label());

	fSettings->SaveSettings();
	delete fSettings;
}


void
VideoWindow::ToggleMenuOnOff()
{
	BMenuItem* item = fMenu->FindItem(msg_start);
	if (item)
		item->SetEnabled(!item->IsEnabled());

	item = fMenu->FindItem(msg_stop);
	if (item)
		item->SetEnabled(!item->IsEnabled());
}


//	#pragma mark -


static status_t
record_job(void* data)
{
	RecordJob* job = static_cast<RecordJob*>(data);
	status_t status = codycam_record(job->path, job->seconds);
	fprintf(stderr, "CodyCam: %s (%" B_PRIx32 ")\n", job->path, status);
	delete job;
	return status;
}

int
main(int argc, char** argv)
{
	if (argc >= 2 && strcmp(argv[1], "--record") == 0) {
		const char* path = argc >= 3 ? argv[2]
			: "/users/admin/Desktop/camera.mov";
		int seconds = argc >= 4 ? atoi(argv[3]) : 30;
		return codycam_record(path, seconds) == B_OK ? 0 : 1;
	}
	if (argc >= 3 && strcmp(argv[1], "--probe") == 0)
		return codycam_probe(argv[2]) == B_OK ? 0 : 1;
	CodyCam app;
	app.Run();
	return 0;
}
