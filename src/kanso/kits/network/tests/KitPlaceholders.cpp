/* Data symbols the dynamic loader binds when a test library is opened.
   The code that owns them lives in kits the test libraries do not link.
   Nothing here implements those kits. */

#include <SupportDefs.h>

struct screen_id {
	int32 id;
};
extern const struct screen_id B_MAIN_SCREEN_ID;
const struct screen_id B_MAIN_SCREEN_ID = {0};

namespace BPrivate {
class KMessage {
public:
	static const uint32 kMessageHeaderMagic;
};
const uint32 KMessage::kMessageHeaderMagic = 'kMsG';
}

/* Address-only stand-ins. The tests do not construct windows. */
asm(
	".globl _ZTI7BWindow\n"
	".type _ZTI7BWindow, @object\n"
	".size _ZTI7BWindow, 16\n"
	"_ZTI7BWindow:\n"
	".zero 16\n"
	".globl _ZTIN8BPrivate11BMenuWindowE\n"
	".type _ZTIN8BPrivate11BMenuWindowE, @object\n"
	".size _ZTIN8BPrivate11BMenuWindowE, 16\n"
	"_ZTIN8BPrivate11BMenuWindowE:\n"
	".zero 16\n"
);
