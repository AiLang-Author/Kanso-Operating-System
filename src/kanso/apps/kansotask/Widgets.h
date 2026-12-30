/*
 * Copyright 2026 Kanso OS Contributors
 * Distributed under the terms of the MIT License.
 */
#ifndef KANSO_TASK_WIDGETS_H
#define KANSO_TASK_WIDGETS_H

#include "Theme.h"

#include <String.h>
#include <View.h>

#include <deque>
#include <vector>

class LedMeterView : public BView {
public:
	LedMeterView(const char* name, bool vertical, int32 segments = 20);

	void SetPalette(const ThemePalette* palette, rgb_color activeColor);
	void SetValue(float percent, const char* bottomText = nullptr, const char* topText = nullptr);

	void Draw(BRect updateRect) override;
	BSize MinSize() override;
	BSize PreferredSize() override;
	BSize MaxSize() override;

private:
	bool fVertical;
	int32 fSegments;
	float fPercent = 0.0f;
	BString fTopText;
	BString fBottomText;
	const ThemePalette* fPalette = nullptr;
	rgb_color fActiveColor = {88, 236, 108, 255};
};

struct GraphTrace {
	std::deque<float> values;
	rgb_color color;
	bool fillUnder = false;
};

class GraphView : public BView {
public:
	explicit GraphView(const char* name, float minPreferredHeight = 90.0f);

	void SetPalette(const ThemePalette* palette);
	void SetTraces(const std::vector<GraphTrace>& traces);
	void SetLabels(const char* topLeft, const char* bottomLeft,
		const char* topRight = nullptr, const char* bottomRight = nullptr);
	void SetCompact(bool compact);

	void Draw(BRect updateRect) override;
	BSize MinSize() override;
	BSize PreferredSize() override;

private:
	float fMinHeight;
	bool fCompact = false;
	const ThemePalette* fPalette = nullptr;
	std::vector<GraphTrace> fTraces;
	BString fTopLeft;
	BString fBottomLeft;
	BString fTopRight;
	BString fBottomRight;
};

class CardFrameView : public BView {
public:
	CardFrameView(const char* name, const char* title);

	void SetPalette(const ThemePalette* palette);
	void SetTitle(const char* title);
	void SetRightValue(const char* value, rgb_color accent);

	void Draw(BRect updateRect) override;

protected:
	void SetHeaderPadding();

private:
	const ThemePalette* fPalette = nullptr;
	BString fTitle;
	BString fRightValue;
	rgb_color fAccent = {88, 236, 108, 255};
};

#endif // KANSO_TASK_WIDGETS_H
