#include "JobRenderer.h"

#include <Bitmap.h>
#include <File.h>
#include <Font.h>
#include <Picture.h>
#include <PrintJob.h>
#include <String.h>
#include <View.h>

#include <PdfPages.h>
#include <pr_server.h>

#include <math.h>
#include <unistd.h>

#include <functional>
#include <memory>
#include <vector>

namespace {

const float kDotsPerInch = 300.0f;
const float kPointsPerInch = 72.0f;
const float kScale = kDotsPerInch / kPointsPerInch;
// A strip of a Letter page takes about 5 MB. The whole page would take 33.
const int32 kStripRows = 512;
const int32 kMaxPages = 9999;
const int32 kMaxPictures = 10000;

struct PageHeader {
	int32	pictures;
	off_t	nextPage;
	int32	reserved[10];
} _PACKED;

struct Drawing {
	std::unique_ptr<BPicture>	picture;
	BPoint						where;
	BRect						area;	// the part of the view, in its units
};


bool
PaperOk(BRect paper)
{
	return paper.IsValid() && paper.Width() >= 36 && paper.Height() >= 36
		&& paper.Width() <= 3600 && paper.Height() <= 3600;
}


bool
ReadExactly(BFile& file, void* buffer, size_t size)
{
	return file.Read(buffer, size) == (ssize_t)size;
}


// Draws one page strip by strip. draw gets a view whose units are points
// and the point where the top left corner of the paper is.
status_t
RenderPage(PdfPages& pdf, BRect paper,
	const std::function<void(BView*, BPoint)>& draw)
{
	int32 width = (int32)ceilf(paper.Width() * kScale);
	int32 height = (int32)ceilf(paper.Height() * kScale);
	BRect stripBounds(0, 0, width - 1, kStripRows - 1);
	BBitmap bitmap(stripBounds, B_RGB32, true);
	status_t status = bitmap.InitCheck();
	if (status != B_OK)
		return status;
	BView* view = new BView(stripBounds, "page", B_FOLLOW_NONE,
		B_WILL_DRAW | B_SUBPIXEL_PRECISE);
	bitmap.AddChild(view);

	if (!pdf.BeginPage(paper.Width(), paper.Height(), width, height))
		return B_NO_MEMORY;
	std::vector<uint8_t> row(width * 3);
	for (int32 top = 0; top < height; top += kStripRows) {
		if (!bitmap.Lock())
			return B_ERROR;
		view->PushState();
		view->SetHighColor(255, 255, 255);
		view->FillRect(stripBounds);
		view->SetHighColor(0, 0, 0);
		view->SetScale(kScale);
		draw(view, BPoint(0, -top / kScale));
		view->PopState();
		view->Sync();
		bitmap.Unlock();

		int32 rows = min_c(kStripRows, height - top);
		for (int32 y = 0; y < rows; y++) {
			const uint8* in = (const uint8*)bitmap.Bits()
				+ y * bitmap.BytesPerRow();
			for (int32 x = 0; x < width; x++) {
				row[x * 3] = in[x * 4 + 2];
				row[x * 3 + 1] = in[x * 4 + 1];
				row[x * 3 + 2] = in[x * 4];
			}
			if (!pdf.AddRow(row.data()))
				return B_DEVICE_FULL;
		}
	}
	return pdf.EndPage() ? B_OK : B_DEVICE_FULL;
}


status_t
ReadPage(BFile& file, off_t fileSize, off_t* offset,
	std::vector<Drawing>* drawings)
{
	PageHeader header;
	if (file.Seek(*offset, SEEK_SET) != *offset
		|| !ReadExactly(file, &header, sizeof(header)))
		return B_BAD_DATA;
	if (header.pictures < 0 || header.pictures > kMaxPictures)
		return B_BAD_DATA;
	for (int32 i = 0; i < header.pictures; i++) {
		Drawing drawing;
		if (!ReadExactly(file, &drawing.where, sizeof(BPoint))
			|| !ReadExactly(file, &drawing.area, sizeof(BRect)))
			return B_BAD_DATA;
		drawing.picture.reset(new BPicture());
		status_t status = drawing.picture->Unflatten(&file);
		if (status != B_OK)
			return status;
		drawings->push_back(std::move(drawing));
	}
	// The last page has no next page. Any other must lie further on.
	if (header.nextPage != 0
		&& (header.nextPage <= *offset || header.nextPage >= fileSize))
		return B_BAD_DATA;
	*offset = header.nextPage;
	return B_OK;
}

}  // namespace


status_t
RenderSpoolFile(const char* path, int fd, RenderedJob* job)
{
	PdfPages pdf;
	if (!pdf.Open(fd))
		return B_IO_ERROR;

	BFile file(path, B_READ_ONLY);
	status_t status = file.InitCheck();
	if (status != B_OK)
		return status;
	off_t size = 0;
	print_file_header header;
	if (file.GetSize(&size) != B_OK
		|| !ReadExactly(file, &header, sizeof(header))
		|| header.page_count < 1 || header.page_count > kMaxPages)
		return B_BAD_DATA;
	status = job->settings.Unflatten(&file);
	if (status != B_OK)
		return status;

	BRect paper;
	BRect printable;
	if (job->settings.FindRect(PSRV_FIELD_PAPER_RECT, &paper) != B_OK
		|| !PaperOk(paper))
		paper.Set(0, 0, 612, 792);
	// Applications place their drawing inside the printable area.
	if (job->settings.FindRect(PSRV_FIELD_PRINTABLE_RECT, &printable) != B_OK
		|| !printable.IsValid())
		printable = paper;
	BPoint inset = printable.LeftTop() - paper.LeftTop();
	job->paper = paper.OffsetToCopy(B_ORIGIN);
	job->pages = 0;

	off_t offset = file.Position();
	for (int32 page = 0; page < header.page_count; page++) {
		if (page > 0 && offset == 0)
			return B_BAD_DATA;
		std::vector<Drawing> drawings;
		status = ReadPage(file, size, &offset, &drawings);
		if (status != B_OK)
			return status;
		status = RenderPage(pdf, job->paper,
			[&](BView* view, BPoint corner) {
				for (const Drawing& drawing : drawings) {
					// A view may drop the clipping it was recorded with (a
					// text view does), and then draws lines that belong to
					// the next page.
					BPoint position = corner + inset + drawing.where;
					view->PushState();
					view->ClipToRect(drawing.area.OffsetToCopy(position));
					view->DrawPicture(drawing.picture.get(), position);
					view->PopState();
				}
			});
		if (status != B_OK)
			return status;
		job->pages++;
	}
	return pdf.Close() ? B_OK : B_DEVICE_FULL;
}


status_t
RenderTestPage(const char* printer, BRect paper, int fd)
{
	PdfPages pdf;
	if (!pdf.Open(fd))
		return B_IO_ERROR;
	if (!PaperOk(paper))
		paper.Set(0, 0, 612, 792);
	paper.OffsetTo(B_ORIGIN);
	BString name(printer);
	status_t status = RenderPage(pdf, paper, [&](BView* view, BPoint corner) {
		view->SetOrigin(corner.x * kScale, corner.y * kScale);
		view->SetDrawingMode(B_OP_OVER);
		view->SetPenSize(1);
		view->StrokeRect(paper.InsetByCopy(24, 24));
		BFont font(be_bold_font);
		font.SetSize(32);
		view->SetFont(&font);
		view->DrawString("It works!", BPoint(60, 100));
		font = *be_plain_font;
		font.SetSize(14);
		view->SetFont(&font);
		view->DrawString("Kanso printed this page on:", BPoint(60, 134));
		view->DrawString(name.String(), BPoint(60, 154));
		view->DrawString("The thin line should show on all four sides.",
			BPoint(60, 190));
		const rgb_color colors[] = {{0, 174, 239, 255}, {236, 0, 140, 255},
			{255, 242, 0, 255}, {0, 0, 0, 255}, {220, 30, 30, 255},
			{30, 160, 60, 255}, {40, 70, 200, 255}};
		float x = 60;
		for (const rgb_color& color : colors) {
			view->SetHighColor(color);
			view->FillRect(BRect(x, 220, x + 55, 275));
			x += 65;
		}
		for (int32 i = 0; i < 16; i++) {
			uint8 gray = i * 17;
			view->SetHighColor(gray, gray, gray);
			view->FillRect(BRect(60 + i * 28, 300, 88 + i * 28, 340));
		}
		view->SetHighColor(0, 0, 0);
		font.SetSize(8);
		view->SetFont(&font);
		view->DrawString("Small text should be sharp and easy to read.",
			BPoint(60, 366));
	});
	if (status != B_OK)
		return status;
	return pdf.Close() ? B_OK : B_DEVICE_FULL;
}
