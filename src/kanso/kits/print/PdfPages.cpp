#include "PdfPages.h"

#include <string.h>
#include <unistd.h>

namespace {

// Objects 1 and 2 are the catalog and the page list. They are written last,
// when the pages are known.
const int kCatalog = 1;
const int kPageList = 2;

}  // namespace


PdfPages::PdfPages()
	:
	fFile(NULL),
	fInPage(false),
	fFailed(false),
	fWidth(0),
	fRowsLeft(0),
	fDataStart(0),
	fPaperWidth(0),
	fPaperHeight(0)
{
	memset(&fStream, 0, sizeof(fStream));
}


PdfPages::~PdfPages()
{
	if (fInPage)
		deflateEnd(&fStream);
	if (fFile != NULL)
		fclose(fFile);
}


bool
PdfPages::Open(int fd)
{
	if (fFile != NULL || fd < 0)
		return false;
	fFile = fdopen(fd, "wb");
	if (fFile == NULL) {
		close(fd);
		return false;
	}
	fOffsets.assign(3, 0);
	// The second line tells programs that the file is binary.
	fputs("%PDF-1.4\n%\xe2\xe3\xcf\xd3\n", fFile);
	return true;
}


long
PdfPages::StartObject(int number)
{
	long offset = ftell(fFile);
	if ((size_t)number >= fOffsets.size())
		fOffsets.resize(number + 1, 0);
	fOffsets[number] = offset;
	fprintf(fFile, "%d 0 obj\n", number);
	return offset;
}


bool
PdfPages::BeginPage(float paperWidth, float paperHeight, int width, int height)
{
	if (fFile == NULL || fInPage || width < 1 || height < 1 || width > 32768
		|| height > 32768 || !(paperWidth >= 1) || !(paperHeight >= 1)
		|| paperWidth > 14400 || paperHeight > 14400)
		return false;
	memset(&fStream, 0, sizeof(fStream));
	// Speed matters more than size: the file only goes to the print queue.
	if (deflateInit(&fStream, 1) != Z_OK)
		return false;
	fInPage = true;
	fWidth = width;
	fRowsLeft = height;
	fPaperWidth = paperWidth;
	fPaperHeight = paperHeight;

	int picture = (int)fOffsets.size();
	StartObject(picture);
	fprintf(fFile, "<< /Type /XObject /Subtype /Image /Width %d /Height %d "
		"/ColorSpace /DeviceRGB /BitsPerComponent 8 /Filter /FlateDecode "
		"/Length %d 0 R >>\nstream\n", width, height, picture + 1);
	fDataStart = ftell(fFile);
	return true;
}


void
PdfPages::Deflate(int flush)
{
	do {
		fStream.next_out = fBuffer;
		fStream.avail_out = sizeof(fBuffer);
		if (deflate(&fStream, flush) == Z_STREAM_ERROR) {
			fFailed = true;
			return;
		}
		size_t size = sizeof(fBuffer) - fStream.avail_out;
		if (size > 0 && fwrite(fBuffer, 1, size, fFile) != size) {
			fFailed = true;
			return;
		}
	} while (fStream.avail_out == 0);
}


bool
PdfPages::AddRow(const uint8_t* rgb)
{
	if (!fInPage || fRowsLeft == 0 || fFailed)
		return false;
	fStream.next_in = const_cast<uint8_t*>(rgb);
	fStream.avail_in = (uInt)fWidth * 3;
	Deflate(Z_NO_FLUSH);
	fRowsLeft--;
	return !fFailed;
}


bool
PdfPages::EndPage()
{
	if (!fInPage)
		return false;
	// A page that stopped early is an error, not a short picture.
	if (fRowsLeft != 0)
		fFailed = true;
	Deflate(Z_FINISH);
	deflateEnd(&fStream);
	fInPage = false;
	long length = ftell(fFile) - fDataStart;
	fputs("\nendstream\nendobj\n", fFile);

	int picture = (int)fOffsets.size() - 1;
	StartObject(picture + 1);
	fprintf(fFile, "%ld\nendobj\n", length);

	// Whole hundredths, printed without the locale's decimal comma.
	int width = (int)(fPaperWidth * 100 + 0.5f);
	int height = (int)(fPaperHeight * 100 + 0.5f);
	char draw[128];
	int drawLength = snprintf(draw, sizeof(draw),
		"%d.%02d 0 0 %d.%02d 0 0 cm /P Do", width / 100, width % 100,
		height / 100, height % 100);
	StartObject(picture + 2);
	fprintf(fFile, "<< /Length %d >>\nstream\n%s\nendstream\nendobj\n",
		drawLength, draw);
	StartObject(picture + 3);
	fprintf(fFile, "<< /Type /Page /Parent %d 0 R /MediaBox [0 0 %d.%02d "
		"%d.%02d] /Resources << /XObject << /P %d 0 R >> >> /Contents %d 0 R "
		">>\nendobj\n", kPageList, width / 100, width % 100, height / 100,
		height % 100, picture, picture + 2);
	fPages.push_back(picture + 3);
	if (ferror(fFile))
		fFailed = true;
	return !fFailed;
}


bool
PdfPages::Close()
{
	if (fFile == NULL)
		return false;
	if (fInPage || fPages.empty())
		fFailed = true;
	StartObject(kCatalog);
	fprintf(fFile, "<< /Type /Catalog /Pages %d 0 R >>\nendobj\n", kPageList);
	StartObject(kPageList);
	fprintf(fFile, "<< /Type /Pages /Count %d /Kids [", (int)fPages.size());
	for (size_t i = 0; i < fPages.size(); i++)
		fprintf(fFile, "%d 0 R ", fPages[i]);
	fputs("] >>\nendobj\n", fFile);
	long table = ftell(fFile);
	fprintf(fFile, "xref\n0 %d\n0000000000 65535 f \n", (int)fOffsets.size());
	for (size_t i = 1; i < fOffsets.size(); i++)
		fprintf(fFile, "%010ld 00000 n \n", fOffsets[i]);
	fprintf(fFile, "trailer\n<< /Size %d /Root %d 0 R >>\nstartxref\n%ld\n"
		"%%%%EOF\n", (int)fOffsets.size(), kCatalog, table);
	if (ferror(fFile))
		fFailed = true;
	if (fclose(fFile) != 0)
		fFailed = true;
	fFile = NULL;
	return !fFailed;
}
