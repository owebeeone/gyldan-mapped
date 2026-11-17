#include <gyldan/mapped/mapped.h>
int other();

int main() {
    auto bytes = gyldan::mapped::encode_segment_header(gyldan::mapped::SegmentNumber::first(),
                                                       gyldan::mapped::Tier::of(1),
                                                       gyldan::mapped::SegmentSize::smallest());
    return gyldan::mapped::read_segment_header(bytes).seal ? 1 : other();
}
