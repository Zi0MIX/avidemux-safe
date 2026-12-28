/* The private decoder and encoder share only the reconstruction of each
 * replaced rectangle. The original, clean decoder planes remain untouched. */
#ifndef WM_REFERENCE_H
#define WM_REFERENCE_H
#include <stdint.h>

typedef struct WMReference {
    int width, height;
    uint8_t nv12[];
} WMReference;

#endif
