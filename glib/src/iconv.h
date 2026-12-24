// The part of iconv GLib is built with: conversion between names of UTF-8, which is the system's
// only character encoding. iconv_open refuses any other with EINVAL.
#pragma once
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct IconvDescriptor *iconv_t;

iconv_t iconv_open(const char *to, const char *from);
size_t iconv(iconv_t descriptor, char **input, size_t *inputLeft, char **output,
             size_t *outputLeft);
int iconv_close(iconv_t descriptor);

#ifdef __cplusplus
}
#endif
