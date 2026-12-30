/*
 * Copyright 2026 Kanso OS Contributors
 * Distributed under the terms of the MIT License.
 */
#include "Widgets.h"

#include <Font.h>
#include <algorithm>
#include <cmath>

namespace {

rgb_color DimColor(rgb_color c, float factor)
{
	rgb_color out;
	out.red = static_cast<uint8>(std::clamp(c.red * factor, 0.0f, 255.0f));
	out.green = static_cast<uint8>(std::clamp(c.green * factor, 0.0f, 255.0f));
	out.blue = static_cast<uint8>(std::clamp(c.blue * factor, 0.0f, 255.0f));
	out.alpha = c.alpha;
	return out;
}

} // namespace

// ====== LedMeterView ======

LedMeterView::LedMeterView(const char* name, bool vertical, int32 segments)
	:
	BView(name, B_WILL_DRAW | B_FRAME_EVENTS | B_FULL_UPDATE_ON_RESIZE),
	fVertical(vertical),
	fSegments(segments)
{
	SetViewColor(B_TRANSPARENT_COLOR);
}

void LedMeterView::SetPalette(const ThemePalette* palette, rgb_color activeColor)
{
	fPalette = palette;
	fActiveColor = activeColor;
	Invalidate();
}

void LedMeterView::SetValue(float percent, const char* bottomText, const char* topText)
{
	fPercent = std::clamp(percent, 0.0f, 100.0f);
	if (bottomText != nullptr)
		fBottomText = bottomText;
	if (topText != nullptr)
		fTopText = topText;
	Invalidate();
}

BSize LedMeterView::MinSize()
{
	return fVertical ? BSize(30, 90) : BSize(80, 18);
}

BSize LedMeterView::PreferredSize()
{
	return fVertical ? BSize(38, 160) : BSize(220, 20);
}

BSize LedMeterView::MaxSize()
{
	return BSize(B_SIZE_UNLIMITED, fVertical ? B_SIZE_UNLIMITED : 26);
}

void LedMeterView::Draw(BRect /*updateRect*/)
{
	if (!fPalette)
		return;

	BRect b = Bounds();
	SetHighColor(fPalette->cardBg);
	FillRect(b);

	BFont smallFont(be_plain_font);
	smallFont.SetSize(10.0f);
	SetFont(&smallFont);
	font_height fh;
	smallFont.GetHeight(&fh);
	float textH = std::ceil(fh.ascent + fh.descent + 2.0f);

	BRect meterRect = b;
	if (fVertical) {
		if (fTopText.Length() > 0) {
			SetHighColor(fPalette->textSecondary);
			float w = StringWidth(fTopText.String());
			DrawString(fTopText.String(), BPoint((b.Width() - w) * 0.5f, fh.ascent + 1.0f));
			meterRect.top += textH;
		}
		if (fBottomText.Length() > 0) {
			SetHighColor(fPalette->textPrimary);
			float w = StringWidth(fBottomText.String());
			DrawString(fBottomText.String(), BPoint((b.Width() - w) * 0.5f, b.bottom - fh.descent - 1.0f));
			meterRect.bottom -= textH;
		}
		meterRect.InsetBy(4.0f, 2.0f);
	} else {
		meterRect.InsetBy(2.0f, 3.0f);
	}

	if (meterRect.Width() <= 4 || meterRect.Height() <= 4)
		return;

	int32 lit = static_cast<int32>(std::round((fPercent / 100.0f) * fSegments));
	const float gap = 2.0f;

	if (fVertical) {
		float segH = (meterRect.Height() - gap * (fSegments - 1)) / fSegments;
		if (segH < 2.0f) segH = 2.0f;
		for (int32 i = 0; i < fSegments; ++i) {
			float y2 = meterRect.bottom - i * (segH + gap);
			float y1 = y2 - segH;
			BRect seg(meterRect.left, y1, meterRect.right, y2);
			if (i < lit) {
				if (fPalette->glow) {
					SetHighColor(DimColor(fActiveColor, 0.35f));
					BRect glow = seg;
					glow.InsetBy(-1.0f, -1.0f);
					FillRoundRect(glow, 2.0f, 2.0f);
				}
				SetHighColor(fActiveColor);
			} else {
				SetHighColor(fPalette->ledOff);
			}
			FillRoundRect(seg, 1.5f, 1.5f);
		}
	} else {
		float segW = (meterRect.Width() - gap * (fSegments - 1)) / fSegments;
		if (segW < 2.0f) segW = 2.0f;
		for (int32 i = 0; i < fSegments; ++i) {
			float x1 = meterRect.left + i * (segW + gap);
			float x2 = x1 + segW;
			BRect seg(x1, meterRect.top, x2, meterRect.bottom);
			if (i < lit) {
				if (fPalette->glow) {
					SetHighColor(DimColor(fActiveColor, 0.35f));
					BRect glow = seg;
					glow.InsetBy(-1.0f, -1.0f);
					FillRoundRect(glow, 2.0f, 2.0f);
				}
				SetHighColor(fActiveColor);
			} else {
				SetHighColor(fPalette->ledOff);
			}
			FillRoundRect(seg, 1.5f, 1.5f);
		}
	}
}

// ====== GraphView ======

GraphView::GraphView(const char* name, float minPreferredHeight)
	:
	BView(name, B_WILL_DRAW | B_FRAME_EVENTS | B_FULL_UPDATE_ON_RESIZE),
	fMinHeight(minPreferredHeight)
{
	SetViewColor(B_TRANSPARENT_COLOR);
}

void GraphView::SetPalette(const ThemePalette* palette)
{
	fPalette = palette;
	Invalidate();
}

void GraphView::SetTraces(const std::vector<GraphTrace>& traces)
{
	fTraces = traces;
	Invalidate();
}

void GraphView::SetLabels(const char* topLeft, const char* bottomLeft,
	const char* topRight, const char* bottomRight)
{
	fTopLeft = topLeft ? topLeft : "";
	fBottomLeft = bottomLeft ? bottomLeft : "";
	fTopRight = topRight ? topRight : "";
	fBottomRight = bottomRight ? bottomRight : "";
	Invalidate();
}

void GraphView::SetCompact(bool compact)
{
	fCompact = compact;
}

BSize GraphView::MinSize()
{
	return BSize(fCompact ? 70.0f : 140.0f, fMinHeight);
}

BSize GraphView::PreferredSize()
{
	return BSize(fCompact ? 110.0f : 320.0f, fMinHeight);
}

void GraphView::Draw(BRect /*updateRect*/)
{
	if (!fPalette)
		return;

	BRect b = Bounds();
	SetHighColor(fPalette->graphBg);
	FillRoundRect(b, 3.0f, 3.0f);

	// Gridlines
	SetHighColor(fPalette->gridLine);
	int cols = fCompact ? 4 : 10;
	int rows = fCompact ? 2 : 4;
	for (int c = 1; c < cols; ++c) {
		float x = b.left + (b.Width() * c) / cols;
		StrokeLine(BPoint(x, b.top + 1), BPoint(x, b.bottom - 1));
	}
	for (int r = 1; r < rows; ++r) {
		float y = b.top + (b.Height() * r) / rows;
		StrokeLine(BPoint(b.left + 1, y), BPoint(b.right - 1, y));
	}

	BRect plot = b;
	plot.InsetBy(2.0f, 2.0f);

	// Traces
	for (const auto& trace : fTraces) {
		if (trace.values.size() < 2)
			continue;

		const size_t n = trace.values.size();
		const float stepX = plot.Width() / static_cast<float>(std::max<size_t>(n - 1, 1));

		if (trace.fillUnder) {
			SetDrawingMode(B_OP_ALPHA);
			rgb_color fill = trace.color;
			fill.alpha = fPalette->glow ? 48 : 30;
			SetHighColor(fill);
			for (size_t i = 0; i < n; ++i) {
				float v = std::clamp(trace.values[i], 0.0f, 100.0f) / 100.0f;
				float x = plot.left + i * stepX;
				float y = plot.bottom - v * plot.Height();
				StrokeLine(BPoint(x, y), BPoint(x, plot.bottom));
			}
			SetDrawingMode(B_OP_COPY);
		}

		if (fPalette->glow) {
			SetPenSize(3.0f);
			SetDrawingMode(B_OP_ALPHA);
			rgb_color glow = trace.color;
			glow.alpha = 70;
			SetHighColor(glow);
			for (size_t i = 1; i < n; ++i) {
				float v0 = std::clamp(trace.values[i - 1], 0.0f, 100.0f) / 100.0f;
				float v1 = std::clamp(trace.values[i], 0.0f, 100.0f) / 100.0f;
				StrokeLine(
					BPoint(plot.left + (i - 1) * stepX, plot.bottom - v0 * plot.Height()),
					BPoint(plot.left + i * stepX, plot.bottom - v1 * plot.Height()));
			}
			SetDrawingMode(B_OP_COPY);
		}

		SetPenSize(1.5f);
		SetHighColor(trace.color);
		for (size_t i = 1; i < n; ++i) {
			float v0 = std::clamp(trace.values[i - 1], 0.0f, 100.0f) / 100.0f;
			float v1 = std::clamp(trace.values[i], 0.0f, 100.0f) / 100.0f;
			StrokeLine(
				BPoint(plot.left + (i - 1) * stepX, plot.bottom - v0 * plot.Height()),
				BPoint(plot.left + i * stepX, plot.bottom - v1 * plot.Height()));
		}
		SetPenSize(1.0f);
	}

	// Border
	SetHighColor(fPalette->cardBorder);
	StrokeRoundRect(b, 3.0f, 3.0f);

	// Corner labels
	if (!fCompact) {
		BFont font(be_plain_font);
		font.SetSize(10.0f);
		SetFont(&font);
		font_height fh;
		font.GetHeight(&fh);
		SetHighColor(fPalette->textSecondary);
		if (fTopLeft.Length() > 0)
			DrawString(fTopLeft.String(), BPoint(b.left + 5.0f, b.top + fh.ascent + 2.0f));
		if (fBottomLeft.Length() > 0)
			DrawString(fBottomLeft.String(), BPoint(b.left + 5.0f, b.bottom - fh.descent - 2.0f));
		if (fTopRight.Length() > 0) {
			float w = StringWidth(fTopRight.String());
			DrawString(fTopRight.String(), BPoint(b.right - w - 5.0f, b.top + fh.ascent + 2.0f));
		}
		if (fBottomRight.Length() > 0) {
			float w = StringWidth(fBottomRight.String());
			DrawString(fBottomRight.String(), BPoint(b.right - w - 5.0f, b.bottom - fh.descent - 2.0f));
		}
	}
}

// ====== CardFrameView ======

CardFrameView::CardFrameView(const char* name, const char* title)
	:
	BView(name, B_WILL_DRAW | B_FRAME_EVENTS | B_FULL_UPDATE_ON_RESIZE),
	fTitle(title ? title : "")
{
	SetViewColor(B_TRANSPARENT_COLOR);
}

void CardFrameView::SetPalette(const ThemePalette* palette)
{
	fPalette = palette;
	Invalidate();
}

void CardFrameView::SetTitle(const char* title)
{
	fTitle = title ? title : "";
	Invalidate();
}

void CardFrameView::SetRightValue(const char* value, rgb_color accent)
{
	fRightValue = value ? value : "";
	fAccent = accent;
	Invalidate();
}

void CardFrameView::Draw(BRect /*updateRect*/)
{
	if (!fPalette)
		return;

	BRect b = Bounds();
	SetHighColor(fPalette->windowBg);
	FillRect(b);
	SetHighColor(fPalette->cardBg);
	FillRoundRect(b, 5.0f, 5.0f);
	SetHighColor(fPalette->cardBorder);
	StrokeRoundRect(b, 5.0f, 5.0f);

	BFont titleFont(be_bold_font);
	titleFont.SetSize(12.5f);
	SetFont(&titleFont);
	font_height fh;
	titleFont.GetHeight(&fh);

	SetHighColor(fPalette->textPrimary);
	DrawString(fTitle.String(), BPoint(b.left + 10.0f, b.top + fh.ascent + 7.0f));

	if (fRightValue.Length() > 0) {
		float w = StringWidth(fRightValue.String());
		SetHighColor(fAccent);
		DrawString(fRightValue.String(), BPoint(b.right - w - 10.0f, b.top + fh.ascent + 7.0f));
	}
}
