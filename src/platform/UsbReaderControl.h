#pragma once

#include <BoardConfig.h>

// The development control channel requires the native USB CDC log transport.
#if defined(CROSSPOINT_WAIT_FOR_USB_SERIAL) && defined(ARDUINO_USB_CDC_ON_BOOT) && ARDUINO_USB_CDC_ON_BOOT && \
    (FREEINK_DEVICE_X3 || FREEINK_DEVICE_X4PRO || FREEINK_DEVICE_X4CLASSIC || FREEINK_DEVICE_PICCO)
#define CRUSTY_USB_READER_CONTROL 1
#else
#define CRUSTY_USB_READER_CONTROL 0
#endif
