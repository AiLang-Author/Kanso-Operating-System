#ifndef KANSO_JOB_RENDERER_H
#define KANSO_JOB_RENDERER_H

// Turns the pages an application printed into a PDF. The spool file holds
// recorded drawing (see PrintJob.cpp for the layout). Each page is replayed
// into a bitmap at the printer's resolution. Needs a BApplication.

#include <Message.h>
#include <Rect.h>

class BPicture;
class PdfPages;

struct RenderedJob {
	BMessage	settings;	// what the user chose in the Print window
	BRect		paper;		// in points
	int32		pages;
};

// Writes the PDF to fd and closes it. The file is complete only on B_OK.
status_t RenderSpoolFile(const char* path, int fd, RenderedJob* job);

// One page that shows whether the edges, text and colors come out right.
status_t RenderTestPage(const char* printer, BRect paper, int fd);

#endif
