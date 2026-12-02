# VU floating-point accuracy findings

2026-11-11. Read-only upstream comparison; no arithmetic change applied.

The independent sources below agree on RSQRT with a zero denominator:

- Nonzero numerator: signed maximum finite result, division flag.
- Zero numerator: signed zero result, division and invalid flags.
- Result sign uses both raw operand signs, including negative zero.

TC3's queued interpreter, compiled VU1 helper and native VU0 helper currently
return maximum finite for zero/zero and set only invalid. The denominator's
negative-zero sign is also lost. Interpreter comparison cannot catch a bug
shared by all three paths. This is not evidence that this case occurs in the
demo or causes the visible speckles.

Before changing it, add a small independent bit-pattern/flag table covering
positive/negative zero numerator and denominator, nonzero signed numerator,
negative radicand, and ordinary positive inputs. Check all three paths and
their delayed Q/status publication. Measure occurrence separately from timing.

Primary sources:

- [Downhill PS2 float helpers](https://github.com/skuza-oss/downhill-revived/blob/main/port/runtime/ps2float.h)
- [PCSX2 VU operations, _vuRSQRT](https://github.com/PCSX2/pcsx2/blob/master/pcsx2/VUops.cpp)

ICO documents another relevant accuracy hypothesis: GS vertex quantization at
higher resolutions can produce crawling cracks. It does not establish TC3's
cause. Compare native-resolution and 720p captures before adopting any repair.

- [ICO crack-fill implementation](https://github.com/nathanialf/ico-pc/blob/main/port/render/rd_crack_fill.c)
