/*
 * Stand-in libcvface_api.so bound in dodge-camd's private mount namespace.
 * Leaves SenseTime's face SDK unloaded and unexecuted; Qualcomm's standard
 * CamX pipeline remains untouched.
 */
#include <stddef.h>

#define CV_E_FAIL (-4)
#define FAILS(name)   int name(void) { return CV_E_FAIL; }
#define CREATES(name) int name(void **h) { if (h) *h = NULL; return CV_E_FAIL; }
#define NOTHING(name) void name(void) {}

const char *cv_face_get_version(void) { return "none"; }
FAILS(cv_face_init_license_config)
FAILS(cv_face_open_log)
FAILS(cv_face_algorithm_info)
CREATES(cv_face_create_detector)
CREATES(cv_face_create_tracker)
CREATES(cv_face_create_attribute_detector)
CREATES(cv_face_create_attribute_handle)
CREATES(cv_face_create_matrix_attribute_detector)
NOTHING(cv_face_destroy_detector)
NOTHING(cv_face_destroy_tracker)
NOTHING(cv_face_destroy_attribute_detector)
NOTHING(cv_face_destroy_attribute_handle)
NOTHING(cv_face_destroy_matrix_attribute_detector)
NOTHING(cv_face_release_detector_result)
NOTHING(cv_face_release_tracker_result)
NOTHING(cv_face_reset_tracker)
FAILS(cv_face_detect)
FAILS(cv_face_detect_get_threshold)
FAILS(cv_face_detect_set_threshold)
FAILS(cv_face_track)
FAILS(cv_face_track_set_alignment_threshold)
FAILS(cv_face_track_set_detect_face_cnt_limit)
FAILS(cv_face_track_set_detect_interval)
FAILS(cv_face_track_set_tracking_config)
FAILS(cv_face_attribute_classify_detect)
FAILS(cv_face_attribute_classify_reset)
FAILS(cv_face_attribute_detector_detect)
FAILS(cv_face_matrix_attribute_detect)
