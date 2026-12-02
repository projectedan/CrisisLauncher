#pragma once
// [cz-recomp] 2026-11-26: see <cstdint> here. Clang's intrin.h includes <setjmp.h> for declarations the game code never
// uses (x64 Windows layout: sixteen 16-byte slots); declarations only.
typedef struct __attribute__((aligned(16))) _SETJMP_FLOAT128 { unsigned long long Part[2]; } SETJMP_FLOAT128;
typedef SETJMP_FLOAT128 _JBTYPE;
typedef _JBTYPE jmp_buf[16];
#ifdef __cplusplus
extern "C" {
#endif
int _setjmp(jmp_buf env);
int _setjmpex(jmp_buf env);
void longjmp(jmp_buf env, int value);
#ifdef __cplusplus
}
#endif
