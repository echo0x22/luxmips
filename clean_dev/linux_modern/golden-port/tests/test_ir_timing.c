#include "../kernel/hc16xx-ir-timing.h"
#include <assert.h>
#include <stdio.h>
int main(void)
{
    unsigned char threshold;
    unsigned actual;
    assert(hc_ir_encode_timeout(0, &threshold, &actual) < 0);
    assert(hc_ir_encode_timeout(1023, &threshold, &actual) < 0);
    assert(hc_ir_encode_timeout(262145, &threshold, &actual) < 0);
    assert(!hc_ir_encode_timeout(1024, &threshold, &actual) && threshold == 0 && actual == 1024);
    assert(!hc_ir_encode_timeout(262144, &threshold, &actual) && threshold == 255 && actual == 262144);
    assert(!hc_ir_encode_timeout(125000, &threshold, &actual) && actual == 125952);
    for (unsigned value = 1024; value <= 262144; value++) {
        assert(!hc_ir_encode_timeout(value, &threshold, &actual));
        assert(actual >= value && actual - value < 1024);
        assert(actual == ((unsigned)threshold + 1) * 1024);
    }
    for (unsigned sample = 0; sample < 256; sample++) {
        assert(hc_ir_symbol_duration((unsigned char)sample) >= 8);
        assert(hc_ir_symbol_duration((unsigned char)sample) <= 1024);
        assert(hc_ir_symbol_pulse((unsigned char)sample) == (sample < 128));
        assert(hc_ir_symbol_duration((unsigned char)sample) == hc_ir_symbol_duration((unsigned char)(sample ^ 128)));
    }
    puts("IR timing: register limits, monotonic round-up and all FIFO symbol encodings passed");
    return 0;
}
