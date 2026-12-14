/*
 * Copyright 2008-2013 Haiku, Inc. All rights reserved.
 * Distributed under the terms of the MIT license.
 *
 * Authors:
 *		Stephan Aßmus <superstippi@gmx.de>
 *		Axel Dörfler, axeld@pinc-software.de.
 *		Karsten Heimrich. <host.haiku@gmx.de>
 */


#include "InitParametersPanel.h"

#include <Button.h>
#include <Catalog.h>
#include <TextControl.h>


#undef B_TRANSLATION_CONTEXT
#define B_TRANSLATION_CONTEXT "InitializeParametersPanel"


InitParametersPanel::InitParametersPanel(BWindow* window,
	const BString& diskSystem, BPartition* partition)
	:
	AbstractParametersPanel(window),
	fNameControl(new BTextControl("Name", B_TRANSLATE("Volume name:"), "", NULL))
{
	Init(B_INITIALIZE_PARAMETER_EDITOR, diskSystem, partition);
	SetTitle(diskSystem.String());
	fOkButton->SetLabel(B_TRANSLATE("Format"));
}


InitParametersPanel::~InitParametersPanel()
{
}


status_t
InitParametersPanel::Go(BString& name, BString& parameters)
{
	BMessage storage;
	status_t status = AbstractParametersPanel::Go(parameters, storage);
	if (status == B_OK)
		name.SetTo(storage.GetString("name", ""));
	return status;
}


bool
InitParametersPanel::NeedsEditor() const
{
	return false;
}


status_t
InitParametersPanel::ParametersReceived(const BString&, BMessage& storage)
{
	if (fNameControl != NULL)
		storage.SetString("name", fNameControl->Text());
	return B_OK;
}


void
InitParametersPanel::AddControls(BLayoutBuilder::Group<>& builder,
	BView* editorView)
{
	if (fNameControl != NULL)
		builder.Add(fNameControl);
	AbstractParametersPanel::AddControls(builder, editorView);
}
