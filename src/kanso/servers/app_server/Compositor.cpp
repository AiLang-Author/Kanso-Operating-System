/*
 * Desktop compositor: composites per-window buffers onto the screen.
 * Based on the RenkuOS compositor by Ian Dumych (MIT).
 * Stripped for Kanso OS: no shadows, glass, edge blending, wobbly
 * windows or compositor thread.  The DRM page-flip provides vsync.
 */

#include "Compositor.h"

#include <new>
#include <string.h>

#include <Autolock.h>

#include "Desktop.h"
#include "HWInterface.h"
#include "RenderingBuffer.h"
#include "Window.h"


Compositor::Compositor(Desktop* desktop)
	:
	fDesktop(desktop),
	fLock("compositor"),
	fHeld(false),
	fSceneBits(NULL),
	fSceneWidth(0),
	fSceneHeight(0)
{
}


Compositor::~Compositor()
{
}


void
Compositor::Composite(const BRegion& damage)
{
	if (damage.CountRects() == 0)
		return;

	BAutolock _(fLock);

	if (fHeld) {
		fHeldDamage.Include(&damage);
		return;
	}

	::HWInterface* interface = fDesktop->SurfaceHWInterface();
	if (!interface->LockParallelAccess())
		return;

	RenderingBuffer* target = interface->DrawingBuffer();

	BRegion screenDamage(damage);
	BRegion bounds((BRect)target->Bounds());
	screenDamage.IntersectWith(&bounds);

	if (screenDamage.CountRects() == 0) {
		interface->UnlockParallelAccess();
		return;
	}

	// Windows already drew to the screen back buffer.
	// Fill exposed background, then present in one page flip.
	BRegion uncovered(screenDamage);

	WindowList& windows = fDesktop->CurrentWindows();
	int32 workspace = fDesktop->CurrentWorkspace();
	for (Window* window = windows.LastWindow(); window != NULL;
			window = window->PreviousWindow(workspace)) {
		if (window->IsHidden() || !fDesktop->IsOnSurface(window))
			continue;
		uncovered.Exclude(&window->VisibleRegion());
	}

	_Fill(target, uncovered, fDesktop->CurrentBackgroundColor());

	interface->InvalidateRegion(screenDamage);

	interface->UnlockParallelAccess();
}


void
Compositor::Hold()
{
	BAutolock _(fLock);
	fHeld = true;
}


void
Compositor::Release()
{
	BAutolock _(fLock);
	fHeld = false;
	BRegion damage(fHeldDamage);
	fHeldDamage.MakeEmpty();
	Composite(damage);
}


void
Compositor::SceneChanged()
{
	std::vector<SceneEntry> scene;

	WindowList& windows = fDesktop->CurrentWindows();
	int32 workspace = fDesktop->CurrentWorkspace();
	for (Window* window = windows.LastWindow(); window != NULL;
			window = window->PreviousWindow(workspace)) {
		if (window->IsHidden() || !fDesktop->IsOnSurface(window))
			continue;

		BRegion full;
		window->GetFullRegion(&full);
		SceneEntry entry = { window, full.Frame() };
		scene.push_back(entry);
	}

	BRegion damage;

	RenderingBuffer* target = fDesktop->SurfaceHWInterface()->DrawingBuffer();
	if (target->Bits() != fSceneBits || target->Width() != fSceneWidth
		|| target->Height() != fSceneHeight) {
		fSceneBits = target->Bits();
		fSceneWidth = target->Width();
		fSceneHeight = target->Height();
		damage.Include((BRect)target->Bounds());
	}

	std::vector<int32> previousIndex(scene.size(), -1);
	std::vector<bool> stillThere(fScene.size(), false);

	for (size_t i = 0; i < scene.size(); i++) {
		for (size_t k = 0; k < fScene.size(); k++) {
			if (fScene[k].window == scene[i].window) {
				previousIndex[i] = k;
				stillThere[k] = true;
				break;
			}
		}

		if (previousIndex[i] < 0) {
			damage.Include(scene[i].frame);
		} else if (fScene[previousIndex[i]].frame != scene[i].frame) {
			damage.Include(fScene[previousIndex[i]].frame);
			damage.Include(scene[i].frame);
		}
	}

	for (size_t k = 0; k < fScene.size(); k++) {
		if (!stillThere[k])
			damage.Include(fScene[k].frame);
	}

	for (size_t i = 0; i < scene.size(); i++) {
		if (previousIndex[i] < 0)
			continue;

		for (size_t k = i + 1; k < scene.size(); k++) {
			if (previousIndex[k] >= 0 && previousIndex[i] > previousIndex[k]
				&& scene[i].frame.Intersects(scene[k].frame)) {
				damage.Include(scene[i].frame & scene[k].frame);
			}
		}
	}

	fScene.swap(scene);

	Composite(damage);
}


void
Compositor::_Fill(RenderingBuffer* target, const BRegion& region,
	const rgb_color& color)
{
	uint32 pixel = (uint32)color.blue | ((uint32)color.green << 8)
		| ((uint32)color.red << 16) | (255UL << 24);

	uint8* bits = (uint8*)target->Bits();
	uint32 bytesPerRow = target->BytesPerRow();

	int32 count = region.CountRects();
	for (int32 i = 0; i < count; i++) {
		clipping_rect rect = region.RectAtInt(i);
		for (int32 y = rect.top; y <= rect.bottom; y++) {
			uint32* dst = (uint32*)(bits + y * bytesPerRow) + rect.left;
			for (int32 x = rect.left; x <= rect.right; x++)
				*dst++ = pixel;
		}
	}
}
