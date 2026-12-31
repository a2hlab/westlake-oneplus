/*
 * An open camera: OpenHarmony's device and stream-operator interfaces on one side, the
 * camera daemon on the other.
 */
#ifndef TETRIS_CAMERA_DEVICE_H
#define TETRIS_CAMERA_DEVICE_H

#include <cstdint>

#include "v1_0/icamera_device_vdi.h"
#include "v1_0/icamera_device_vdi_callback.h"

#include "camd_proto.h"

namespace Tetris {

// Opens camera "id".  The daemon runs one camera at a time: a camera that is still open is
// taken away from whoever has it (its callback hears DEVICE_PREEMPT).  Returns one of the
// driver interface's codes; on NO_ERROR "device" is set.
int32_t OpenDevice(int id, const camd_info &info,
                   const OHOS::sptr<OHOS::VDI::Camera::V1_0::ICameraDeviceVdiCallback> &callback,
                   OHOS::sptr<OHOS::VDI::Camera::V1_0::ICameraDeviceVdi> &device);

// Closes whatever is open (the camera service died).
void CloseAllDevices();

// True while a camera is open.
bool AnyDeviceOpen();

}  // namespace Tetris

#endif
