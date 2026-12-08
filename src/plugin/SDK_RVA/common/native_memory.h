#pragma once
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif
int NativeMemory_IsReadable(const void* address, size_t bytes);
long long NativeMemory_GetCallCount(void);
void NativeMemory_ResetCallCount(void);
#ifdef __cplusplus
}
#endif
