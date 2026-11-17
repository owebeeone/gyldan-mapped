#include <gyldan/mapped/mapped.h>

int other() {
    return gyldan::mapped::SegmentFiles<>::sealing_supported ? 0 : 1;
}
