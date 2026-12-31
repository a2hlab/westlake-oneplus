/*
 * No-op stub for third-party face tracker (libvega_face.so).
 * Returns error on tracker creation so libfeature.face.so cleanly disables
 * third-party face detection without loading proprietary model assets.
 */
#include <stdint.h>

int vega_face_set_license(void) { return -1; }
int vega_face_create_tracker(void) { return -1; }
int vega_face_track_set_detect_interval(void) { return -1; }
int vega_face_track_set_face_cnt_limit(void) { return -1; }
int vega_face_destroy_tracker(void) { return 0; }
int vega_face_destroy_attribute_handle(void) { return 0; }
const char *vega_face_get_version(void) { return "stub"; }
int vega_face_set_debug(void) { return 0; }
int vega_face_track(void) { return -1; }
int vega_face_ret_get_faces_cnt(void) { return 0; }
int vega_face_ret_get_face_at(void) { return -1; }
int vega_face_ret_get_face_rect(void) { return -1; }
int vega_face_ret_get_face_euler_angle(void) { return -1; }
int vega_face_ret_get_face_points_buf_size(void) { return 0; }
int vega_face_ret_get_face_points(void) { return -1; }
int vega_face_ret_get_face_occlusions(void) { return -1; }
int vega_face_release_result(void) { return 0; }
