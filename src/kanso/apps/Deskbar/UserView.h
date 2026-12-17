/*
 * Copyright 2026 Sean Collins, 2 Paws Machine and Engineering.
 * All rights reserved. SCSL.
 *
 * The signed-in account's name at the left end of the Deskbar tray.
 * A click opens Switch user, Sign out, and Users.
 */
#pragma once

#include <View.h>


class TUserView : public BView {
public:
							TUserView(float height);

	virtual	void			AttachedToWindow();
	virtual	void			Draw(BRect updateRect);
	virtual	void			MouseDown(BPoint where);
	virtual	void			GetPreferredSize(float* width, float* height);

			const char*		Name() const { return fName; }

private:
			void			ReadName();

			char			fName[64];
			float			fHeight;
};
