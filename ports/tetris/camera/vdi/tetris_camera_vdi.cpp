/*
 * OpenHarmony camera driver library ("VDI") of the CMF Phone 1 (tetris).
 *
 * OpenHarmony's stock camera host service (libcamera_host_service_1.0.z.so, in the
 * camera_host process) loads this library and reaches the cameras through it.  The cameras
 * themselves are run by the phone's own Android camera library, inside the camera daemon
 * (../android/tetris_camd.cpp); this library is the daemon's client.
 */
#include <cerrno>
#include <map>
#include <mutex>
#include <string>
#include <vector>

#include "v1_0/icamera_host_vdi.h"

#include "ability.h"
#include "daemon.h"
#include "device.h"
#include "log.h"

namespace Tetris {

using OHOS::sptr;
namespace Vdi = OHOS::VDI::Camera::V1_0;     // its return codes are named like others in OHOS: always Vdi::
using Vdi::ICameraDeviceVdi;
using Vdi::ICameraDeviceVdiCallback;
using Vdi::ICameraHostVdi;
using Vdi::ICameraHostVdiCallback;

class CameraHost : public ICameraHostVdi {
public:
    int32_t SetCallback(const sptr<ICameraHostVdiCallback> &callbackObj) override
    {
        if (callbackObj == nullptr) {
            return Vdi::INVALID_ARGUMENT;
        }
        {
            std::lock_guard<std::mutex> guard(lock_);
            callback_ = callbackObj;
        }
        // the interface's own part: when the camera service dies, every camera is closed
        return ICameraHostVdi::SetCallback(callbackObj);
    }

    int32_t GetCameraIds(std::vector<std::string> &cameraIds) override
    {
        cameraIds.clear();
        // A daemon that has just started needs four or five seconds before it answers.  The
        // host service allows this call ten, and ends the process when they are over.
        int cameras = Daemon::Get().Cameras(8000);
        if (cameras < 0) {
            TETRIS_LOGE("no camera daemon (%{public}d): no cameras", cameras);
            return Vdi::NO_ERROR;
        }
        for (int i = 0; i < cameras; i++) {
            cameraIds.push_back(std::to_string(i));
        }
        return Vdi::NO_ERROR;
    }

    int32_t GetCameraAbility(const std::string &cameraId, std::vector<uint8_t> &cameraAbility) override
    {
        int id = Number(cameraId);
        camd_info info = {};
        if (id < 0 || !Info(id, info)) {
            return Vdi::INVALID_ARGUMENT;
        }
        return BuildAbility(info, cameraAbility) ? Vdi::NO_ERROR : Vdi::DEVICE_ERROR;
    }

    int32_t OpenCamera(const std::string &cameraId, const sptr<ICameraDeviceVdiCallback> &callbackObj,
                       sptr<ICameraDeviceVdi> &device) override
    {
        int id = Number(cameraId);
        camd_info info = {};
        if (id < 0 || callbackObj == nullptr) {
            return Vdi::INVALID_ARGUMENT;
        }
        if (!Info(id, info)) {
            return Vdi::DEVICE_ERROR;
        }
        return OpenDevice(id, info, callbackObj, device);
    }

    int32_t SetFlashlight(const std::string &cameraId, bool isEnable) override
    {
        int id = Number(cameraId);
        if (id < 0) {
            return Vdi::INVALID_ARGUMENT;
        }
        camd_torch torch = {.camera = id, .on = isEnable ? 1 : 0};
        int rc = Daemon::Get().Call(CAMD_TORCH, &torch, sizeof(torch));
        if (rc != 0) {
            TETRIS_LOGE("light of camera %{public}d %{public}s: %{public}d", id, isEnable ? "on" : "off", rc);
            return rc == -EBUSY ? Vdi::CAMERA_BUSY : rc == -EINVAL || rc == -ENOSYS ? Vdi::METHOD_NOT_SUPPORTED : Vdi::DEVICE_ERROR;
        }
        sptr<ICameraHostVdiCallback> callback;
        {
            std::lock_guard<std::mutex> guard(lock_);
            callback = callback_;
        }
        if (callback != nullptr) {
            callback->OnFlashlightStatus(cameraId, isEnable ? Vdi::FLASHLIGHT_ON : Vdi::FLASHLIGHT_OFF);
        }
        return Vdi::NO_ERROR;
    }

    int32_t CloseAllCameras() override
    {
        CloseAllDevices();
        return Vdi::NO_ERROR;
    }

private:
    static int Number(const std::string &cameraId)
    {
        if (cameraId.empty() || cameraId.size() > 3 || cameraId.find_first_not_of("0123456789") != std::string::npos) {
            return -1;
        }
        return std::stoi(cameraId);
    }

    // What the camera is; asked once, as it does not change.
    bool Info(int id, camd_info &info)
    {
        {
            std::lock_guard<std::mutex> guard(lock_);
            auto it = infos_.find(id);
            if (it != infos_.end()) {
                info = it->second;
                return true;
            }
        }
        camd_camera which = {.camera = id};
        int rc = Daemon::Get().Call(CAMD_INFO, &which, sizeof(which), &info, sizeof(info));
        if (rc != 0) {
            TETRIS_LOGE("camera %{public}d: no description from the daemon: %{public}d", id, rc);
            return false;
        }
        std::lock_guard<std::mutex> guard(lock_);
        infos_[id] = info;
        return true;
    }

    std::mutex lock_;
    sptr<ICameraHostVdiCallback> callback_;
    std::map<int, camd_info> infos_;
};

}  // namespace Tetris

// What the host service's loader looks for: a descriptor, and through it the host object.
namespace {
using OHOS::VDI::Camera::V1_0::VdiWrapperCameraHost;

// One reference of our own, for good: the host service hands the bare pointer to objects
// that count references, and the last of them going away must not delete the host.
OHOS::sptr<Tetris::CameraHost> g_host;

int CreateTetrisCameraVdi(struct HdfVdiBase *vdiBase)
{
    if (vdiBase == nullptr) {
        return HDF_FAILURE;
    }
    if (g_host == nullptr) {
        g_host = new Tetris::CameraHost();
    }
    reinterpret_cast<VdiWrapperCameraHost *>(vdiBase)->module = g_host.GetRefPtr();
    return HDF_SUCCESS;
}

int DestroyTetrisCameraVdi(struct HdfVdiBase *vdiBase)
{
    if (vdiBase != nullptr) {
        reinterpret_cast<VdiWrapperCameraHost *>(vdiBase)->module = nullptr;
    }
    return HDF_SUCCESS;
}

VdiWrapperCameraHost g_tetrisCameraVdi = {
    .base = {
        .moduleVersion = 1,
        .moduleName = "tetris_camera",
        .CreateVdiInstance = CreateTetrisCameraVdi,
        .DestoryVdiInstance = DestroyTetrisCameraVdi,
    },
    .module = nullptr,
};
}  // namespace

extern "C" HDF_VDI_INIT(g_tetrisCameraVdi);
