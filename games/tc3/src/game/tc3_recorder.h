// Flight recorder (tc3_recorder.cpp): the last seconds of per-frame timing, written to logs\incidents\ when a frame
// or a field comes late, so a slowdown is caught the first time it is seen. Any thread may call these.
#pragma once
#include <cstddef>
#include <cstdint>

// screen: the game's screen mode (gp-0x7A08: 0 one view, else two views drawn on alternate frames). views: bit 0 / 1 =
// view 0 / 1 was drawn in the frame just built. ticks: how far the game's frame counter at gp-0x756C moved.
void tc3RecFrame(double periodMs, uint32_t state, uint32_t screen, uint32_t views, uint32_t ticks); // game thread, once a frame
// shown: the frame buffer page the field shows. fresh: the game drew into that buffer since the field before.
void tc3RecField(double gapMs, double workMs, double lagMs, double callMs, uint32_t shown, bool fresh); // renderer thread, per field
void tc3RecChain(double workMs, uint32_t bytes, const uint64_t counts[3], uint32_t number); // VIF1 worker, per chain
// The VIF1 worker asks after every chain: the number of an incident that has just fired and wants the recent chains
// written (once per incident), else 0. tc3RecPath: logs\incidents\<run>_<incident>_<tail>.
int tc3RecChainsWanted();
void tc3RecPath(char *out, size_t size, int incident, const char *tail);
void tc3RecMark(int number);                                                          // F8
void tc3RecTestStall(int site);                                                       // TC3_REC_TEST_STALL (0 frame, 1 chain)
