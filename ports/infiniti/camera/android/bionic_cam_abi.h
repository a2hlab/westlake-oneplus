/*
 * Self-contained AArch64 Bionic + Android HAL3 (camera3 / gralloc / metadata)
 * ABI declarations for OnePlus 13 (dodge / SM8750).
 *
 * Allows compiling Android chroot camera binaries using only the OpenHarmony
 * native Clang SDK + stock phone shared libraries (no Android NDK required).
 * All HAL3 struct offsets and metadata tag IDs are verified against SM8750's
 * camera.qcom.so, libgralloccore.so, and libcamera_metadata.so.
 */
#ifndef DODGE_BIONIC_CAM_ABI_H
#define DODGE_BIONIC_CAM_ABI_H

#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* -------------------------------------------------------------------------
 * Linux AArch64 / Bionic base types & constants
 * ------------------------------------------------------------------------- */
typedef int64_t  ssize_t;
typedef int64_t  off_t;
typedef int64_t  time_t;
typedef int32_t  pid_t;
typedef uint32_t uid_t;
typedef uint32_t gid_t;
typedef uint32_t socklen_t;
typedef uint32_t mode_t;
typedef uint64_t pthread_t;

typedef struct { int64_t opaque[8]; } bionic_mutex_t;
typedef struct { int64_t opaque[8]; } bionic_cond_t;

struct timespec {
    time_t  tv_sec;
    int64_t tv_nsec;
};

struct timeval {
    time_t  tv_sec;
    int64_t tv_usec;
};

struct pollfd {
    int   fd;
    short events;
    short revents;
};

struct sockaddr_un {
    uint16_t sun_family;
    char     sun_path[108];
};

struct iovec {
    void  *iov_base;
    size_t iov_len;
};

struct msghdr {
    void         *msg_name;
    socklen_t     msg_namelen;
    struct iovec *msg_iov;
    size_t        msg_iovlen;
    void         *msg_control;
    size_t        msg_controllen;
    int           msg_flags;
};

struct cmsghdr {
    size_t cmsg_len;
    int    cmsg_level;
    int    cmsg_type;
};

struct ucred {
    pid_t pid;
    uid_t uid;
    gid_t gid;
};

struct dma_buf_sync {
    uint64_t flags;
};

#define AF_UNIX             1
#define SOCK_SEQPACKET      5
#define SOCK_CLOEXEC        0x80000
#define SOL_SOCKET          1
#define SCM_RIGHTS          1
#define SO_PEERCRED         17
#define SO_SNDTIMEO         21
#define SHUT_RDWR           2
#define MSG_NOSIGNAL        0x4000

#define POLLIN              0x0001
#define O_RDWR              2
#define SEEK_END            2
#define PROT_READ           1
#define MAP_SHARED          1
#define MAP_FAILED          ((void *)-1)

#define CLOCK_REALTIME      0
#define CLOCK_MONOTONIC     1
#define CLOCK_BOOTTIME      7

#define RTLD_LOCAL          0
#define RTLD_NOW            2

#define SIGKILL             9
#define SIGPIPE             13
#define SIG_IGN             ((void (*)(int))1)
#define PR_SET_PDEATHSIG    1
#define WNOHANG             1

#define EINTR               4
#define EIO                 5
#define ENOMEM              12
#define EBUSY               16
#define ENODEV              19
#define EINVAL              22
#define ENOSYS              38
#define EPROTO              71
#define ENOTSUP             95

#define DMA_BUF_IOCTL_SYNC  0x40086200u
#define DMA_BUF_SYNC_READ   (1u << 0)
#define DMA_BUF_SYNC_START  (0u << 2)
#define DMA_BUF_SYNC_END    (1u << 2)

#define BIONIC_CMSG_ALIGN(len) (((len) + sizeof(size_t) - 1) & ~(sizeof(size_t) - 1))
#define BIONIC_CMSG_SPACE(len) (BIONIC_CMSG_ALIGN(len) + BIONIC_CMSG_ALIGN(sizeof(struct cmsghdr)))
#define BIONIC_CMSG_LEN(len)   (BIONIC_CMSG_ALIGN(sizeof(struct cmsghdr)) + (len))

/* Bionic libc / libdl functions */
extern void __libc_init(void *raw_args, void (*onexit)(void),
                        int (*slingshot)(int, char **, char **),
                        const void *structors) __attribute__((noreturn));
extern int *__errno(void);
#define bionic_errno (*__errno())

#define SA_SIGINFO          4
#define SIGALRM             14
#define SIGUSR1             10

struct dl_info {
    const char *dli_fname;
    void       *dli_fbase;
    const char *dli_sname;
    void       *dli_saddr;
};

struct bionic_sigaction {
    int sa_flags;
    uint32_t pad;
    union {
        void (*sa_handler)(int);
        void (*sa_sigaction)(int, void *, void *);
    } u;
    uint64_t sa_mask;
    void (*sa_restorer)(void);
};

struct aarch64_sigcontext {
    uint64_t fault_address;
    uint64_t regs[31];
    uint64_t sp;
    uint64_t pc;
    uint64_t pstate;
};

struct aarch64_ucontext {
    unsigned long uc_flags;
    void *uc_link;
    struct { void *ss_sp; int ss_flags; size_t ss_size; } uc_stack;
    uint8_t uc_sigmask[128];
    uint64_t uc_align_pad;
    struct aarch64_sigcontext uc_mcontext;
};

extern int dladdr(const void *addr, struct dl_info *info);
extern int sigaction(int signum, const struct bionic_sigaction *act, struct bionic_sigaction *oldact);
extern unsigned int alarm(unsigned int seconds);

extern void *dlopen(const char *filename, int flag);
extern void *dlsym(void *handle, const char *symbol);
extern char *dlerror(void);

extern int open(const char *path, int flags, ...);
extern int close(int fd);
extern int dup2(int oldfd, int newfd);
extern ssize_t write(int fd, const void *buf, size_t count);
extern off_t lseek(int fd, off_t offset, int whence);
extern int ioctl(int fd, unsigned long req, ...);
extern void *mmap(void *addr, size_t len, int prot, int flags, int fd, off_t off);
extern int munmap(void *addr, size_t len);
extern int poll(struct pollfd *fds, unsigned long nfds, int timeout);
extern int clock_gettime(int clk_id, struct timespec *tp);
extern time_t time(time_t *tloc);
extern unsigned int sleep(unsigned int seconds);
extern int usleep(uint32_t usec);
extern void _exit(int status) __attribute__((noreturn));
extern pid_t fork(void);
extern pid_t getpid(void);
extern pid_t getppid(void);
extern pid_t waitpid(pid_t pid, int *status, int options);
extern int execl(const char *path, const char *arg, ...);
extern int prctl(int option, ...);
extern void (*signal(int sig, void (*handler)(int)))(int);

extern int socket(int domain, int type, int protocol);
extern int bind(int fd, const void *addr, socklen_t len);
extern int listen(int fd, int backlog);
extern int accept4(int fd, void *addr, socklen_t *len, int flags);
extern ssize_t sendmsg(int fd, const struct msghdr *msg, int flags);
extern ssize_t recv(int fd, void *buf, size_t len, int flags);
extern int shutdown(int fd, int how);
extern int getsockopt(int fd, int level, int optname, void *optval, socklen_t *optlen);
extern int setsockopt(int fd, int level, int optname, const void *optval, socklen_t optlen);

extern int pthread_create(pthread_t *t, const void *attr, void *(*fn)(void *), void *arg);
extern int pthread_mutex_init(bionic_mutex_t *m, const void *attr);
extern int pthread_mutex_lock(bionic_mutex_t *m);
extern int pthread_mutex_unlock(bionic_mutex_t *m);
extern int pthread_cond_init(bionic_cond_t *c, const void *attr);
extern int pthread_cond_wait(bionic_cond_t *c, bionic_mutex_t *m);
extern int pthread_cond_timedwait(bionic_cond_t *c, bionic_mutex_t *m, const struct timespec *abstime);
extern int pthread_cond_broadcast(bionic_cond_t *c);

extern void *memcpy(void *dst, const void *src, size_t n);
extern void *memset(void *dst, int c, size_t n);
extern int strcmp(const char *a, const char *b);
extern size_t strlen(const char *s);
extern int atoi(const char *s);
extern char *strerror(int errnum);
extern int snprintf(char *buf, size_t size, const char *fmt, ...);
extern int vsnprintf(char *buf, size_t size, const char *fmt, va_list ap);
extern int sscanf(const char *str, const char *fmt, ...);

/* -------------------------------------------------------------------------
 * Android native_handle & graphics ABI
 * ------------------------------------------------------------------------- */
typedef struct native_handle {
    int version;
    int numFds;
    int numInts;
    int data[];
} native_handle_t;

typedef const native_handle_t *buffer_handle_t;

struct android_ycbcr {
    void  *y;
    void  *cb;
    void  *cr;
    size_t ystride;
    size_t cstride;
    size_t chroma_step;
    uint32_t reserved[8];
};

#define HAL_PIXEL_FORMAT_BLOB                  0x21
#define HAL_PIXEL_FORMAT_IMPLEMENTATION_DEFINED 0x22
#define HAL_PIXEL_FORMAT_YCbCr_420_888         0x23
#define HAL_DATASPACE_V0_JFIF                  0x08c20000
#define GRALLOC_USAGE_SW_READ_OFTEN            0x00000003u

/* -------------------------------------------------------------------------
 * Android hardware/hardware.h + camera_common.h + camera3.h ABI (LP64)
 * ------------------------------------------------------------------------- */
#define HARDWARE_MODULE_TAG        0x48574d54u /* 'HWMT' */
#define HAL_MODULE_INFO_SYM_AS_STR "HMI"

struct hw_module_t;
struct hw_device_t;

typedef struct hw_module_methods_t {
    int (*open)(const struct hw_module_t *module, const char *id,
                struct hw_device_t **device);
} hw_module_methods_t;

typedef struct hw_module_t {
    uint32_t tag;
    uint16_t module_api_version;
    uint16_t hal_api_version;
    const char *id;
    const char *name;
    const char *author;
    struct hw_module_methods_t *methods;
    void *dso;
    uint64_t reserved[32 - 7];
} hw_module_t;

typedef struct hw_device_t {
    uint32_t tag;
    uint32_t version;
    struct hw_module_t *module;
    uint64_t reserved[12];
    int (*close)(struct hw_device_t *device);
} hw_device_t;

typedef struct camera_metadata camera_metadata_t;

typedef struct camera_metadata_rational {
    int32_t numerator;
    int32_t denominator;
} camera_metadata_rational_t;

typedef struct camera_metadata_entry {
    size_t   index;
    uint32_t tag;
    uint8_t  type;
    size_t   count;
    union {
        uint8_t  *u8;
        int32_t  *i32;
        float    *f;
        int64_t  *i64;
        double   *d;
        camera_metadata_rational_t *r;
    } data;
} camera_metadata_entry_t;

typedef struct camera_metadata_ro_entry {
    size_t   index;
    uint32_t tag;
    uint8_t  type;
    size_t   count;
    union {
        const uint8_t  *u8;
        const int32_t  *i32;
        const float    *f;
        const int64_t  *i64;
        const double   *d;
        const camera_metadata_rational_t *r;
    } data;
} camera_metadata_ro_entry_t;

typedef struct vendor_tag_ops {
    int (*get_tag_count)(const struct vendor_tag_ops *v);
    void (*get_all_tags)(const struct vendor_tag_ops *v, uint32_t *tag_array);
    const char *(*get_section_name)(const struct vendor_tag_ops *v, uint32_t tag);
    const char *(*get_tag_name)(const struct vendor_tag_ops *v, uint32_t tag);
    int (*get_tag_type)(const struct vendor_tag_ops *v, uint32_t tag);
    void *reserved[8];
} vendor_tag_ops_t;

enum {
    CAMERA_FACING_BACK     = 0,
    CAMERA_FACING_FRONT    = 1,
    CAMERA_FACING_EXTERNAL = 2,
};

struct camera_info {
    int facing;
    int orientation;
    uint32_t device_version;
    const camera_metadata_t *static_camera_characteristics;
    int resource_cost;
    char **conflicting_devices;
    size_t conflicting_devices_length;
};

typedef struct camera_module_callbacks {
    void (*camera_device_status_change)(const struct camera_module_callbacks *,
                                        int camera_id, int new_status);
    void (*torch_mode_status_change)(const struct camera_module_callbacks *,
                                     const char *camera_id, int new_status);
} camera_module_callbacks_t;

typedef struct camera_module {
    hw_module_t common;
    int (*get_number_of_cameras)(void);
    int (*get_camera_info)(int camera_id, struct camera_info *info);
    /* Qualcomm SM8750 CamX HAL3 (verified against camera.oemlayer.so + camera.qcom.so HMI):
     * +0x108..+0x110: two vendor slots before set_callbacks (+0x118)
     * +0x138..+0x140: Android 13+ torch strength slots before init (+0x148) */
    void *qti_reserved[2];
    int (*set_callbacks)(const camera_module_callbacks_t *callbacks);
    void (*get_vendor_tag_ops)(vendor_tag_ops_t *ops);
    int (*open_legacy)(const struct hw_module_t *module, const char *id,
                       uint32_t halVersion, struct hw_device_t **device);
    int (*set_torch_mode)(const char *camera_id, int enabled);
    int (*turn_on_torch_with_strength_level)(const char *camera_id, int32_t level);
    int (*get_torch_strength_level)(const char *camera_id, int32_t *level);
    int (*init)(void);
    int (*get_physical_camera_info)(int physical_camera_id,
                                    camera_metadata_t **static_metadata);
    int (*is_stream_combination_supported)(int camera_id, const void *streams);
    void (*notify_device_state_change)(uint64_t deviceState);
    void *reserved[6];
} camera_module_t;

enum {
    CAMERA3_STREAM_OUTPUT        = 0,
    CAMERA3_STREAM_ROTATION_0    = 0,
    CAMERA3_BUFFER_STATUS_OK     = 0,
    CAMERA3_BUFFER_STATUS_ERROR  = 1,
    CAMERA3_TEMPLATE_PREVIEW     = 1,
    CAMERA3_TEMPLATE_STILL_CAPTURE = 2,
    CAMERA3_MSG_ERROR            = 1,
    CAMERA3_MSG_SHUTTER          = 2,
    CAMERA3_MSG_ERROR_DEVICE     = 1,
    CAMERA3_JPEG_BLOB_ID         = 0x00FF,
};

typedef struct camera3_stream {
    int stream_type;
    uint32_t width;
    uint32_t height;
    int format;
    uint32_t usage;
    uint32_t max_buffers;
    void *priv;
    int32_t data_space;
    int rotation;
    const char *physical_camera_id;
    int crop_rotate_scale_degrees;
    /* HAL3.7 / Android 15 extra stream metadata fields (dynamic_range_profile,
     * stream_use_case, color_space, etc.) zero-initialized safely. */
    uint64_t hal37_reserved[16];
} camera3_stream_t;

typedef struct camera3_stream_configuration {
    uint32_t num_streams;
    camera3_stream_t **streams;
    uint32_t operation_mode;
    const camera_metadata_t *session_parameters;
} camera3_stream_configuration_t;

/* SM8750 HAL3.7 camera3_stream_buffer_t is 40 bytes (extra 8-byte slot at +32,
 * verified against camx.device-impl.so processOneCaptureRequest stride #40). */
typedef struct camera3_stream_buffer {
    camera3_stream_t *stream;
    buffer_handle_t *buffer;
    int status;
    int acquire_fence;
    int release_fence;
    uint32_t pad_;
    uint64_t hal37_ext;
} camera3_stream_buffer_t;

typedef struct camera3_capture_request {
    uint32_t frame_number;
    const camera_metadata_t *settings;
    camera3_stream_buffer_t *input_buffer;
    uint32_t num_output_buffers;
    const camera3_stream_buffer_t *output_buffers;
    uint32_t num_physcam_settings;
    const char **physcam_id;
    const camera_metadata_t **physcam_settings;
    int32_t input_width;
    int32_t input_height;
    /* SM8750 CamX reads optional vendor extension pointer at +72 (NULL if unused). */
    uint64_t hal37_reserved[8];
} camera3_capture_request_t;

typedef struct camera3_capture_result {
    uint32_t frame_number;
    const camera_metadata_t *result;
    uint32_t num_output_buffers;
    const camera3_stream_buffer_t *output_buffers;
    const camera3_stream_buffer_t *input_buffer;
    uint32_t partial_result;
    uint32_t num_physcam_metadata;
    const char **physcam_ids;
    const camera_metadata_t **physcam_metadata;
} camera3_capture_result_t;

typedef struct camera3_error_msg {
    uint32_t frame_number;
    camera3_stream_t *error_stream;
    int error_code;
} camera3_error_msg_t;

typedef struct camera3_shutter_msg {
    uint32_t frame_number;
    uint64_t timestamp;
} camera3_shutter_msg_t;

typedef struct camera3_notify_msg {
    int type;
    union {
        camera3_error_msg_t error;
        camera3_shutter_msg_t shutter;
        uint8_t generic[32];
    } message;
} camera3_notify_msg_t;

typedef struct camera3_jpeg_blob {
    uint16_t jpeg_blob_id;
    uint32_t jpeg_size;
} camera3_jpeg_blob_t;

typedef struct camera3_buffer_request {
    camera3_stream_t *stream;
    uint32_t num_buffers_requested;
} camera3_buffer_request_t;

typedef struct camera3_stream_buffer_ret {
    camera3_stream_t *src_stream;
    int status;
    uint32_t num_output_buffers;
    camera3_stream_buffer_t *output_buffers;
} camera3_stream_buffer_ret_t;

typedef struct camera3_callback_ops {
    void (*process_capture_result)(const struct camera3_callback_ops *,
                                   const camera3_capture_result_t *result);
    void (*notify)(const struct camera3_callback_ops *,
                   const camera3_notify_msg_t *msg);
    int (*request_stream_buffers)(const struct camera3_callback_ops *,
                                  uint32_t num_buffer_reqs,
                                  const camera3_buffer_request_t *buffer_reqs,
                                  uint32_t *num_returned_buf_reqs,
                                  camera3_stream_buffer_ret_t *returned_buf_reqs);
    void (*return_stream_buffers)(const struct camera3_callback_ops *,
                                  uint32_t num_buffers,
                                  const camera3_stream_buffer_t *const *buffers);
    void *reserved[4];
} camera3_callback_ops_t;

struct camera3_device;
/* SM8750 HAL3.7 camera3_device_ops_t (verified against camx.device-impl.so):
 * +0 initialize, +8 configure_streams, +16 register_stream_buffers,
 * +24 construct_default_request_settings, +32 qti_ext_32,
 * +40 process_capture_request, +48 get_metadata_vendor_tag_ops, +56 dump,
 * +64 flush, +72 signal_stream_flush, +80 is_reconfiguration_required,
 * +88 repeating_request_end. */
typedef struct camera3_device_ops {
    int (*initialize)(const struct camera3_device *,
                      const camera3_callback_ops_t *callback_ops);
    int (*configure_streams)(const struct camera3_device *,
                             camera3_stream_configuration_t *stream_list);
    int (*register_stream_buffers)(const struct camera3_device *,
                                   const void *buffer_set);
    const camera_metadata_t *(*construct_default_request_settings)(
            const struct camera3_device *, int type);
    void *qti_ext_32;
    int (*process_capture_request)(const struct camera3_device *,
                                   camera3_capture_request_t *request);
    void (*get_metadata_vendor_tag_ops)(const struct camera3_device *,
                                        vendor_tag_ops_t *ops);
    void (*dump)(const struct camera3_device *, int fd);
    int (*flush)(const struct camera3_device *);
    void (*signal_stream_flush)(const struct camera3_device *,
                                uint32_t num_streams,
                                const camera3_stream_t *const *streams);
    int (*is_reconfiguration_required)(const struct camera3_device *,
                                       const camera_metadata_t *old_params,
                                       const camera_metadata_t *new_params);
    void (*repeating_request_end)(const struct camera3_device *,
                                  int32_t frame_number,
                                  const int32_t *stream_ids,
                                  uint32_t num_streams);
    void *reserved[6];
} camera3_device_ops_t;

typedef struct camera3_device {
    hw_device_t common;
    camera3_device_ops_t *ops;
    void *priv;
} camera3_device_t;

/* libcamera_metadata.so API */
extern camera_metadata_t *allocate_camera_metadata(size_t entry_capacity, size_t data_capacity);
extern void free_camera_metadata(camera_metadata_t *metadata);
extern int append_camera_metadata(camera_metadata_t *dst, const camera_metadata_t *src);
extern size_t get_camera_metadata_entry_count(const camera_metadata_t *metadata);
extern size_t get_camera_metadata_data_count(const camera_metadata_t *metadata);
extern int find_camera_metadata_entry(camera_metadata_t *src, uint32_t tag,
                                      camera_metadata_entry_t *entry);
extern int find_camera_metadata_ro_entry(const camera_metadata_t *src, uint32_t tag,
                                         camera_metadata_ro_entry_t *entry);
extern int add_camera_metadata_entry(camera_metadata_t *dst, uint32_t tag,
                                     const void *data, size_t data_count);
extern int update_camera_metadata_entry(camera_metadata_t *dst, size_t index,
                                        const void *data, size_t data_count,
                                        camera_metadata_entry_t *updated_entry);
extern int set_camera_metadata_vendor_ops(const vendor_tag_ops_t *query_ops);

/* Verified camera metadata tag IDs (extracted from SM8750 libcamera_metadata.so) */
enum {
    ANDROID_COLOR_CORRECTION_GAINS                = 0x00000002u,
    ANDROID_CONTROL_AE_EXPOSURE_COMPENSATION      = 0x00010001u,
    ANDROID_CONTROL_AE_MODE                       = 0x00010003u,
    ANDROID_CONTROL_AE_REGIONS                    = 0x00010004u,
    ANDROID_CONTROL_AE_TARGET_FPS_RANGE           = 0x00010005u,
    ANDROID_CONTROL_AE_PRECAPTURE_TRIGGER         = 0x00010006u,
    ANDROID_CONTROL_AF_MODE                       = 0x00010007u,
    ANDROID_CONTROL_AF_REGIONS                    = 0x00010008u,
    ANDROID_CONTROL_AF_TRIGGER                    = 0x00010009u,
    ANDROID_CONTROL_AE_AVAILABLE_MODES            = 0x00010013u,
    ANDROID_CONTROL_AE_AVAILABLE_TARGET_FPS_RANGES = 0x00010014u,
    ANDROID_CONTROL_AE_COMPENSATION_RANGE         = 0x00010015u,
    ANDROID_CONTROL_AE_COMPENSATION_STEP          = 0x00010016u,
    ANDROID_CONTROL_AF_AVAILABLE_MODES            = 0x00010017u,
    ANDROID_CONTROL_AWB_AVAILABLE_MODES           = 0x0001001bu,
    ANDROID_CONTROL_MAX_REGIONS                   = 0x0001001cu,
    ANDROID_CONTROL_AE_STATE                      = 0x0001001fu,
    ANDROID_CONTROL_AF_STATE                      = 0x00010020u,
    ANDROID_CONTROL_AWB_STATE                     = 0x00010022u,
    ANDROID_FLASH_MODE                            = 0x00040002u,
    ANDROID_FLASH_STATE                           = 0x00040005u,
    ANDROID_FLASH_INFO_AVAILABLE                  = 0x00050000u,
    ANDROID_JPEG_ORIENTATION                      = 0x00070003u,
    ANDROID_JPEG_QUALITY                          = 0x00070004u,
    ANDROID_JPEG_MAX_SIZE                         = 0x00070008u,
    ANDROID_LENS_FOCUS_DISTANCE                   = 0x00080003u,
    ANDROID_LENS_INFO_AVAILABLE_APERTURES         = 0x00090000u,
    ANDROID_LENS_INFO_AVAILABLE_FOCAL_LENGTHS     = 0x00090002u,
    ANDROID_LENS_INFO_MINIMUM_FOCUS_DISTANCE      = 0x00090005u,
    ANDROID_REQUEST_PIPELINE_MAX_DEPTH            = 0x000c000au,
    ANDROID_REQUEST_PARTIAL_RESULT_COUNT          = 0x000c000bu,
    ANDROID_REQUEST_AVAILABLE_CAPABILITIES        = 0x000c000cu,
    ANDROID_SCALER_CROP_REGION                    = 0x000d0000u,
    ANDROID_SCALER_AVAILABLE_MAX_DIGITAL_ZOOM     = 0x000d0004u,
    ANDROID_SCALER_AVAILABLE_STREAM_CONFIGURATIONS = 0x000d000au,
    ANDROID_SENSOR_EXPOSURE_TIME                  = 0x000e0000u,
    ANDROID_SENSOR_SENSITIVITY                    = 0x000e0002u,
    ANDROID_SENSOR_ORIENTATION                    = 0x000e000eu,
    ANDROID_SENSOR_INFO_ACTIVE_ARRAY_SIZE         = 0x000f0000u,
    ANDROID_SENSOR_INFO_SENSITIVITY_RANGE         = 0x000f0001u,
    ANDROID_SENSOR_INFO_EXPOSURE_TIME_RANGE       = 0x000f0003u,
    ANDROID_SENSOR_INFO_PHYSICAL_SIZE             = 0x000f0005u,
    ANDROID_SENSOR_INFO_PIXEL_ARRAY_SIZE          = 0x000f0006u,
    ANDROID_INFO_SUPPORTED_HARDWARE_LEVEL         = 0x00150000u,
};

enum {
    ANDROID_CONTROL_AE_MODE_ON                    = 1,
    ANDROID_CONTROL_AE_MODE_ON_AUTO_FLASH         = 2,
    ANDROID_CONTROL_AE_MODE_ON_ALWAYS_FLASH       = 3,
    ANDROID_CONTROL_AE_PRECAPTURE_TRIGGER_IDLE    = 0,
    ANDROID_CONTROL_AE_PRECAPTURE_TRIGGER_START   = 1,
    ANDROID_CONTROL_AE_STATE_PRECAPTURE           = 5,
    ANDROID_CONTROL_AF_MODE_AUTO                  = 1,
    ANDROID_CONTROL_AF_MODE_CONTINUOUS_PICTURE    = 4,
    ANDROID_CONTROL_AF_TRIGGER_IDLE               = 0,
    ANDROID_CONTROL_AF_TRIGGER_START              = 1,
    ANDROID_FLASH_MODE_OFF                        = 0,
    ANDROID_FLASH_MODE_TORCH                      = 2,
};

/* gralloc_shim.cpp exports */
int gr_alloc(int width, int height, int format, uint64_t usage, const native_handle_t **handle);
int gr_free(const native_handle_t *handle);
int gr_lock(const native_handle_t *handle, uint64_t usage);
int gr_unlock(const native_handle_t *handle);
int gr_ycbcr(const native_handle_t *handle, struct android_ycbcr *out);

#ifndef __cplusplus
_Static_assert(sizeof(hw_module_t) == 248, "hw_module_t size mismatch");
_Static_assert(offsetof(camera_module_t, get_number_of_cameras) == 0xf8, "HMI offset mismatch");
_Static_assert(offsetof(camera_module_t, set_callbacks) == 0x118, "HMI set_callbacks offset mismatch");
_Static_assert(offsetof(camera_module_t, get_vendor_tag_ops) == 0x120, "HMI vtags offset mismatch");
_Static_assert(offsetof(camera_module_t, set_torch_mode) == 0x130, "HMI torch offset mismatch");
_Static_assert(offsetof(camera_module_t, init) == 0x148, "HMI init offset mismatch");
_Static_assert(sizeof(hw_device_t) == 120, "hw_device_t size mismatch");
_Static_assert(offsetof(camera3_device_t, ops) == 120, "camera3_device_t ops offset mismatch");
_Static_assert(offsetof(camera3_device_ops_t, process_capture_request) == 40, "ops process_capture_request offset");
_Static_assert(offsetof(camera3_device_ops_t, dump) == 56, "ops dump offset");
_Static_assert(offsetof(camera3_device_ops_t, flush) == 64, "ops flush offset");
_Static_assert(sizeof(camera3_stream_buffer_t) == 40, "camera3_stream_buffer_t size");
_Static_assert(sizeof(camera3_buffer_request_t) == 16, "camera3_buffer_request_t size");
_Static_assert(sizeof(camera3_stream_buffer_ret_t) == 24, "camera3_stream_buffer_ret_t size");
_Static_assert(offsetof(camera_metadata_entry_t, tag) == 8, "metadata entry tag offset");
_Static_assert(offsetof(camera_metadata_entry_t, count) == 16, "metadata entry count offset");
_Static_assert(offsetof(camera_metadata_entry_t, data) == 24, "metadata entry data offset");
#endif

#ifdef __cplusplus
}
#endif

#endif /* DODGE_BIONIC_CAM_ABI_H */
