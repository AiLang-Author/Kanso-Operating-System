// Microphone names on \0kanso/system/service/media_capture.
// LIST replies with one DEV line per capture PCM. This does not open
// the PCM. OPEN is refused until the capture ring exists.
#ifndef KANSO_PRESENTER_CAPTURE_LIST_H
#define KANSO_PRESENTER_CAPTURE_LIST_H

namespace kanso {
namespace media {

void capture_list_start();

}  // namespace media
}  // namespace kanso

#endif
