/* The driver library's log lines: hilog through the HDF macros, in the camera drivers' own
 * log domain, tagged dodge_camera. */
#ifndef TETRIS_CAMERA_LOG_H
#define TETRIS_CAMERA_LOG_H

#include "camera.h"     /* sets the camera drivers' log domain, and a tag that is replaced here */

#undef HDF_LOG_TAG
#define HDF_LOG_TAG dodge_camera

#define TETRIS_LOGD(fmt, ...) HDF_LOGD(fmt, ##__VA_ARGS__)
#define TETRIS_LOGI(fmt, ...) HDF_LOGI(fmt, ##__VA_ARGS__)
#define TETRIS_LOGW(fmt, ...) HDF_LOGW(fmt, ##__VA_ARGS__)
#define TETRIS_LOGE(fmt, ...) HDF_LOGE(fmt, ##__VA_ARGS__)

#endif
