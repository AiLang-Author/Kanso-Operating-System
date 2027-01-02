/*
 * Desktop compositor: composites per-window buffers onto the screen.
 * Based on the RenkuOS compositor by Ian Dumych (MIT).
 * Stripped for Kanso OS: no shadows, glass, edge blending, wobbly
 * windows or compositor thread.  The DRM page-flip provides vsync.
 */
#ifndef COMPOSITOR_H
#define COMPOSITOR_H


#include <GraphicsDefs.h>
#include <Locker.h>
#include <Region.h>

#include <vector>

class Desktop;
class RenderingBuffer;
class Window;


class Compositor {
public:
								Compositor(Desktop* desktop);
								~Compositor();

			void				Composite(const BRegion& damage);
			void				SceneChanged();

			// Between these two, damage is only remembered. Filling the
			// background would erase pixels that are still to be copied.
			void				Hold();
			void				Release();

private:
	struct SceneEntry {
		Window*		window;
		BRect		frame;
	};

			void				_Fill(RenderingBuffer* target,
									const BRegion& region,
									const rgb_color& color);
private:
			Desktop*			fDesktop;
			BLocker				fLock;

			bool				fHeld;
			BRegion				fHeldDamage;

			std::vector<SceneEntry> fScene;

			void*				fSceneBits;
			uint32				fSceneWidth;
			uint32				fSceneHeight;
};


#endif
