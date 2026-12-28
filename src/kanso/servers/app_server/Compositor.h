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

			std::vector<SceneEntry> fScene;

			void*				fSceneBits;
			uint32				fSceneWidth;
			uint32				fSceneHeight;
};


#endif
