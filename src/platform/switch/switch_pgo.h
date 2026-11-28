#pragma once
// Profile collection of the PGO training NRO (CMake BO1_SWITCH_PGO=generate, switch_pgo.cpp); no-ops in every other
// build.

#ifdef __cplusplus
extern "C" {
#endif

void Switch_PgoStart(void); // after the boot log's writer: opens sdmc:/switch/bo1zm/pgo/bo1_pgo_<N>.stream
void Switch_PgoDump(void);  // this session's counts so far, from the calling thread
void Switch_PgoStop(void);  // at exit: stops the periodic dumps, then dumps a last time

#ifdef __cplusplus
}
#endif
