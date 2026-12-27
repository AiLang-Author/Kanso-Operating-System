#ifndef KANSO_PDF_PAGES_H
#define KANSO_PDF_PAGES_H

// Writes rendered pages as a PDF, one picture per page. Every printer queue
// takes PDF, so the print server needs no other format.

#include <stdint.h>
#include <stdio.h>
#include <zlib.h>

#include <vector>

class PdfPages {
public:
								PdfPages();
								~PdfPages();

	// Takes over fd and closes it.
			bool				Open(int fd);
	// The paper size is in points, the picture in pixels, 3 bytes each.
			bool				BeginPage(float paperWidth, float paperHeight,
									int width, int height);
	// The next row, from the top of the page down.
			bool				AddRow(const uint8_t* rgb);
			bool				EndPage();
	// False if any write failed: the file must not be printed then.
			bool				Close();

private:
			long				StartObject(int number);
			void				Deflate(int flush);

			FILE*				fFile;
			z_stream			fStream;
			bool				fInPage;
			bool				fFailed;
			int					fWidth;
			int					fRowsLeft;
			long				fDataStart;
			float				fPaperWidth;
			float				fPaperHeight;
			std::vector<long>	fOffsets;
			std::vector<int>	fPages;
			uint8_t				fBuffer[65536];
};

#endif
