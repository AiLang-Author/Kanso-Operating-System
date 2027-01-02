/*
 * The monitors as they stand next to each other. Drag one to move it, click
 * one to select it.
 */
#ifndef LAYOUT_VIEW_H
#define LAYOUT_VIEW_H


#include <String.h>
#include <View.h>

#include "MonitorArrange.h"
#include "MonitorLayout.h"


class LayoutView : public BView {
public:
								// Without a selection a click only starts a drag.
								LayoutView(const char* name,
									bool showsSelection = true);

	virtual	void				Draw(BRect updateRect);
	virtual	void				MouseDown(BPoint where);
	virtual	void				MouseMoved(BPoint where, uint32 transit,
									const BMessage* dragMessage);
	virtual	void				MouseUp(BPoint where);
	virtual	BSize				MinSize();
	virtual	BSize				MaxSize();
	virtual	BSize				PreferredSize();

	// Asks app_server. A drag in progress ends.
			void				Update();
			int32				CountMonitors() const { return fCount; }
			bool				IsDragging() const { return fDragged >= 0; }

			// Of the selected monitor: 1 is as large as on the others.
			float				SelectedZoom() const
									{ return fZooms[fSelected]; }
			void				SetSelectedZoom(float zoom);
			int32				Selected() const { return fSelected; }

			bool				IsChanged() const;
			void				Revert();

protected:
	virtual	void				Apply(const std::vector<MonitorInfo>& monitors);

private:
			float				_Scale(BPoint& offset) const;
			BRect				_FrameFor(int32 index) const;
			void				_Apply();

	static	const int32			kMaxCount = 8;

			int32				fCount;
			BString				fIds[kMaxCount];
			BString				fLabels[kMaxCount];
			MonitorRect			fRects[kMaxCount];
			MonitorRect			fOriginal[kMaxCount];
			int32				fPixels[kMaxCount][2];
			float				fZooms[kMaxCount];
			float				fOriginalZooms[kMaxCount];
			bool				fShowsSelection;
			int32				fSelected;
			bool				fHasOriginal;
			BString				fOriginalIds;

			int32				fDragged;
			BPoint				fDragStart;
			MonitorRect			fBeforeDrag[kMaxCount];
};


#endif	// LAYOUT_VIEW_H
