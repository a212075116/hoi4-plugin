#pragma once
#include <stddef.h>
#define ARRAY64_EFFECT_COUNT 10
#define ARRAY64_TRIGGER_COUNT 1

int Array64_RegisterEffects(void);
int Array64_RegisterTriggers(void);
int Array64_DecodeBlockTarget(void* self, void* ctx, unsigned int offset, void** outContainer,
                              char* outName, size_t outNameCap, int* outIndex, int* outHasIndex, int* outIsCount);
int Array64_ApiReadLen(void* container, const char* name, int* outLen);
int Array64_ApiReadElem(void* container, const char* name, int index, long long* outRaw);
int Array64_ApiRunOp(void* container, const char* name, int operation, int index, int indexed, long long rhs, int nativeMode);
