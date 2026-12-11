/* <byteswap.h> for building Linux's host tools on macOS, which lacks it. */
#ifndef DESKTOPOS_LINUX_HOST_BYTESWAP_H
#define DESKTOPOS_LINUX_HOST_BYTESWAP_H
#define bswap_16(x) __builtin_bswap16(x)
#define bswap_32(x) __builtin_bswap32(x)
#define bswap_64(x) __builtin_bswap64(x)
#endif
