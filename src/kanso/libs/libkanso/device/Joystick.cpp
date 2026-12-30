#include <Joystick.h>

#include <errno.h>
#include <fcntl.h>
#include <new>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include <linux/input.h>

#include <sys/ioctl.h>

#include "DeviceBroker.h"
#include "JoystickProbe.h"


static const int32 kMaxDevices = 32;
static const int32 kMaxAxes = 16;
static const int32 kMaxHats = 4;
static const int32 kMaxNodes = 256;


struct BJoystick::State {
	int32			axisCount;
	uint16			axisCode[kMaxAxes];
	input_absinfo	axis[kMaxAxes];
	int32			hatCount;
	int				hatX[kMaxHats];
	int				hatY[kMaxHats];
	char			name[128];
	input_id		id;
};


static bool
ReadText(int node, const char* file, char* text, size_t size)
{
	char path[96];
	snprintf(path, sizeof(path), "/sys/class/input/event%d/device/%s", node,
		file);
	int fd = open(path, O_RDONLY | O_CLOEXEC);
	if (fd < 0)
		return false;
	ssize_t got = read(fd, text, size - 1);
	close(fd);
	if (got <= 0)
		return false;
	text[got] = '\0';
	text[strcspn(text, "\n")] = '\0';
	return true;
}


// The event numbers of the controllers, lowest first. Looking only at sysfs
// keeps this from opening the keyboard and the mouse.
static int32
Collect(int* nodes, int32 max)
{
	int32 count = 0;
	for (int node = 0; node < kMaxNodes && count < max; node++) {
		char axes[256];
		char keys[512];
		if (ReadText(node, "capabilities/abs", axes, sizeof(axes))
			&& ReadText(node, "capabilities/key", keys, sizeof(keys))
			&& kanso::IsController(keys, axes))
			nodes[count++] = node;
	}
	return count;
}


static bool
Bit(const uint8_t* bits, int bit)
{
	return (bits[bit / 8] & (uint8_t)(1u << (bit % 8))) != 0;
}


BJoystick::BJoystick()
	:
	timestamp(0),
	horizontal(2048),
	vertical(2048),
	button1(false),
	button2(false),
	fFd(-1),
	fState(NULL),
	fButtons(0),
	fButtonCount(0)
{
	// Programs built against the first version embed this size.
	static_assert(sizeof(BJoystick) == 120, "BJoystick changed size");
	memset(fButtonCode, 0, sizeof(fButtonCode));
	memset(_reserved, 0, sizeof(_reserved));
}


BJoystick::~BJoystick()
{
	Close();
}


status_t
BJoystick::Open(const char* portName)
{
	Close();
	if (portName == NULL)
		return B_ERROR;

	int nodes[kMaxDevices];
	int32 count = Collect(nodes, kMaxDevices);
	int32 number = 0;
	if (sscanf(portName, "joystick%" B_SCNd32, &number) != 1 || number < 1
		|| number > count)
		return B_ERROR;
	int node = nodes[number - 1];

	fState = new(std::nothrow) State();
	if (fState == NULL)
		return B_NO_MEMORY;

	char path[32];
	snprintf(path, sizeof(path), "/dev/input/event%d", node);
	fFd = kanso::OpenDevice(path, O_RDONLY | O_NONBLOCK);
	if (fFd < 0) {
		Close();
		return B_ERROR;
	}
	if (!ReadText(node, "name", fState->name, sizeof(fState->name)))
		snprintf(fState->name, sizeof(fState->name), "%s", portName);

	if (ioctl(fFd, EVIOCGID, &fState->id) != 0) {
		Close();
		return B_ERROR;
	}

	uint8_t keys[KEY_MAX / 8 + 1] = {};
	ioctl(fFd, EVIOCGBIT(EV_KEY, sizeof(keys)), keys);
	for (int code = BTN_JOYSTICK; code < BTN_DIGI && fButtonCount < 32; code++) {
		if (Bit(keys, code))
			fButtonCode[fButtonCount++] = (uint16)code;
	}

	uint8_t axes[ABS_MAX / 8 + 1] = {};
	ioctl(fFd, EVIOCGBIT(EV_ABS, sizeof(axes)), axes);
	for (int code = ABS_X; code < ABS_MISC && fState->axisCount < kMaxAxes;
			code++) {
		if (Bit(axes, code) && (code < ABS_HAT0X || code > ABS_HAT3Y))
			fState->axisCode[fState->axisCount++] = (uint16)code;
	}
	while (fState->hatCount < kMaxHats
		&& Bit(axes, ABS_HAT0X + fState->hatCount * 2))
		fState->hatCount++;

	_Refresh();
	return B_OK;
}


void
BJoystick::Close()
{
	if (fFd >= 0)
		close(fFd);
	fFd = -1;
	delete fState;
	fState = NULL;
	fButtons = 0;
	fButtonCount = 0;
	horizontal = 2048;
	vertical = 2048;
	button1 = false;
	button2 = false;
}


status_t
BJoystick::Update()
{
	if (fFd < 0)
		return B_ERROR;

	for (;;) {
		struct input_event event;
		ssize_t got = read(fFd, &event, sizeof(event));
		if (got < 0 && errno == EINTR)
			continue;
		if (got < 0 && errno == EAGAIN)
			break;
		if (got != (ssize_t)sizeof(event))
			return B_ERROR;

		timestamp = (bigtime_t)event.time.tv_sec * 1000000
			+ event.time.tv_usec;
		if (event.type == EV_SYN && event.code == SYN_DROPPED) {
			// The queue ran over; ask for the state instead.
			_Refresh();
		} else if (event.type == EV_KEY) {
			for (int32 i = 0; i < fButtonCount; i++) {
				if (fButtonCode[i] != event.code)
					continue;
				if (event.value != 0)
					fButtons |= 1u << i;
				else
					fButtons &= ~(1u << i);
			}
		} else if (event.type == EV_ABS && event.code >= ABS_HAT0X
			&& event.code <= ABS_HAT3Y) {
			int hat = (event.code - ABS_HAT0X) / 2;
			if ((event.code - ABS_HAT0X) % 2 == 0)
				fState->hatX[hat] = event.value;
			else
				fState->hatY[hat] = event.value;
		} else if (event.type == EV_ABS) {
			for (int32 i = 0; i < fState->axisCount; i++) {
				if (fState->axisCode[i] == event.code)
					fState->axis[i].value = event.value;
			}
		}
	}
	_Publish();
	return B_OK;
}


// Reads what is held right now.
void
BJoystick::_Refresh()
{
	uint8_t keys[KEY_MAX / 8 + 1] = {};
	ioctl(fFd, EVIOCGKEY(sizeof(keys)), keys);
	fButtons = 0;
	for (int32 i = 0; i < fButtonCount; i++) {
		if (Bit(keys, fButtonCode[i]))
			fButtons |= 1u << i;
	}
	for (int32 i = 0; i < fState->axisCount; i++)
		ioctl(fFd, EVIOCGABS(fState->axisCode[i]), &fState->axis[i]);
	for (int32 i = 0; i < fState->hatCount; i++) {
		input_absinfo info = {};
		if (ioctl(fFd, EVIOCGABS(ABS_HAT0X + i * 2), &info) == 0)
			fState->hatX[i] = info.value;
		if (ioctl(fFd, EVIOCGABS(ABS_HAT0Y + i * 2), &info) == 0)
			fState->hatY[i] = info.value;
	}
	_Publish();
}


void
BJoystick::_Publish()
{
	// X and Y are always the first two: a controller has both.
	const input_absinfo* axis = fState->axis;
	horizontal = (int16)kanso::ScaleAxis(axis[0].value, axis[0].minimum,
		axis[0].maximum, 4096);
	vertical = (int16)kanso::ScaleAxis(axis[1].value, axis[1].minimum,
		axis[1].maximum, 4096);
	button1 = (fButtons & 1) != 0;
	button2 = (fButtons & 2) != 0;
}


int32
BJoystick::CountDevices()
{
	int nodes[kMaxDevices];
	return Collect(nodes, kMaxDevices);
}


status_t
BJoystick::GetDeviceName(int32 index, char* name, size_t bufSize)
{
	if (name == NULL || bufSize == 0)
		return B_BAD_VALUE;
	if (index < 0 || index >= CountDevices())
		return B_BAD_INDEX;
	snprintf(name, bufSize, "joystick%" B_PRId32, index + 1);
	return B_OK;
}


status_t
BJoystick::RescanDevices()
{
	// Every call above looks at the devices that are there now.
	return B_OK;
}


int32
BJoystick::CountSticks()
{
	return fState != NULL ? 1 : 0;
}


int32
BJoystick::CountAxes()
{
	return fState != NULL ? fState->axisCount : 0;
}


status_t
BJoystick::GetAxisValues(int16* outValues, int32 forStick)
{
	if (fState == NULL)
		return B_NO_INIT;
	if (outValues == NULL || forStick != 0)
		return B_BAD_VALUE;
	for (int32 i = 0; i < fState->axisCount; i++) {
		const input_absinfo& axis = fState->axis[i];
		outValues[i] = (int16)(kanso::ScaleAxis(axis.value, axis.minimum,
			axis.maximum, 65535) - 32768);
	}
	return B_OK;
}


int32
BJoystick::CountHats()
{
	return fState != NULL ? fState->hatCount : 0;
}


status_t
BJoystick::GetHatValues(uint8* outHats, int32 forStick)
{
	if (fState == NULL)
		return B_NO_INIT;
	if (outHats == NULL || forStick != 0)
		return B_BAD_VALUE;
	for (int32 i = 0; i < fState->hatCount; i++)
		outHats[i] = kanso::HatDirection(fState->hatX[i], fState->hatY[i]);
	return B_OK;
}


int32
BJoystick::CountButtons()
{
	return fButtonCount;
}


uint32
BJoystick::ButtonValues(int32 /* forStick */)
{
	return fButtons;
}


status_t
BJoystick::GetControllerName(char* name, size_t bufSize)
{
	if (fState == NULL)
		return B_NO_INIT;
	if (name == NULL || bufSize == 0)
		return B_BAD_VALUE;
	snprintf(name, bufSize, "%s", fState->name);
	return B_OK;
}


status_t
BJoystick::GetControllerID(uint16* outBus, uint16* outVendor,
	uint16* outProduct, uint16* outVersion)
{
	if (fState == NULL)
		return B_NO_INIT;
	if (outBus == NULL || outVendor == NULL || outProduct == NULL
		|| outVersion == NULL)
		return B_BAD_VALUE;
	*outBus = fState->id.bustype;
	*outVendor = fState->id.vendor;
	*outProduct = fState->id.product;
	*outVersion = fState->id.version;
	return B_OK;
}


int32
BJoystick::ButtonCode(int32 index)
{
	return index >= 0 && index < fButtonCount ? fButtonCode[index] : -1;
}


int32
BJoystick::AxisCode(int32 index)
{
	return fState != NULL && index >= 0 && index < fState->axisCount
		? fState->axisCode[index] : -1;
}
