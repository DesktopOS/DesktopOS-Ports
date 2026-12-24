#include <errno.h>
#include <iconv.h>
#include <string.h>
#include <strings.h>
#include <wchar.h>

// The only descriptor: a conversion keeps no state, since a character split between two calls is
// left in the input.
struct IconvDescriptor {
  char unused;
};
static struct IconvDescriptor utf8;

static int isUtf8(const char *name) {
  return !strcasecmp(name, "UTF-8") || !strcasecmp(name, "UTF8") || !*name;
}

iconv_t iconv_open(const char *to, const char *from) {
  if (!isUtf8(to) || !isUtf8(from)) {
    errno = EINVAL;
    return (iconv_t)-1;
  }
  return &utf8;
}

size_t iconv(iconv_t descriptor, char **input, size_t *inputLeft, char **output,
             size_t *outputLeft) {
  (void)descriptor;
  if (!input || !*input) {
    return 0;
  }

  while (*inputLeft) {
    mbstate_t state;
    memset(&state, 0, sizeof(state));
    wchar_t character;
    size_t length = mbrtowc(&character, *input, *inputLeft, &state);
    if (length == (size_t)-1) {
      errno = EILSEQ;
      return (size_t)-1;
    }
    if (length == (size_t)-2) {
      errno = EINVAL;
      return (size_t)-1;
    }
    // The null character, which mbrtowc measures as nothing.
    length = length ? length : 1;
    if (length > *outputLeft) {
      errno = E2BIG;
      return (size_t)-1;
    }
    memcpy(*output, *input, length);
    *input += length;
    *inputLeft -= length;
    *output += length;
    *outputLeft -= length;
  }
  return 0;
}

int iconv_close(iconv_t descriptor) {
  (void)descriptor;
  return 0;
}
