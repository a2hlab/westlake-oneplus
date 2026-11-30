/*
 * Stand-ins for SenseTime's face libraries (libcvface_api.so and libcvface_fd_api.so),
 * put at their paths for the camera programs only.  With these in place nothing of
 * SenseTime's is loaded, licensed or run.
 *
 * The phone's camera library loads libcvface_api.so for face attributes (age, gender) and
 * face tracking in OnePlus's own camera application, and the centre-stage component pulls
 * in libcvface_fd_api.so.  Neither is needed for a preview or a picture; ordinary face
 * detection for other applications goes through Qualcomm's detector, which stays.  The
 * real library also only accepts its licence inside the phone's own camera service, and
 * once the licence has been refused a later call deadlocks inside it, which made closing a
 * camera hang.
 *
 * Every function here fails at once with the libraries' own "failed" result and hands
 * back no object.  The names are the ones the camera library looks up and the ones the
 * centre-stage library imports.
 */
#include <stddef.h>

#define CV_E_FAIL (-4)

#define FAILS(name)                                                                     \
    int name(void)                                                                      \
    {                                                                                   \
        return CV_E_FAIL;                                                               \
    }

/* "Create" calls take the address of a handle first: leave no handle behind. */
#define CREATES(name)                                                                   \
    int name(void **handle)                                                             \
    {                                                                                   \
        if (handle) {                                                                   \
            *handle = NULL;                                                             \
        }                                                                               \
        return CV_E_FAIL;                                                               \
    }

/* Calls without a result. */
#define NOTHING(name)                                                                   \
    void name(void)                                                                     \
    {                                                                                   \
    }

const char *cv_face_get_version(void)
{
    return "none";
}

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
