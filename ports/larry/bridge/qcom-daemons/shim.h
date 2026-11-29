/* musl's <sys/socket.h> and the kernel's <linux/socket.h> both define sockaddr_storage;
 * keep the libc one and take only the kernel's sa_family type. */
#ifndef N30_QCOM_SHIM_H
#define N30_QCOM_SHIM_H
#define _LINUX_SOCKET_H
#define _UAPI_LINUX_SOCKET_H
typedef unsigned short __kernel_sa_family_t;
#include <sys/socket.h>
#endif
