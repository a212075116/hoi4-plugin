#pragma once
#include <stdarg.h>
#include <stddef.h>


#ifdef __cplusplus
extern "C" {
#endif
void Log_BuildReportPath(char* out, size_t capacity, const char* fileName);
void Log_AppendV(const char* path, const char* format, va_list arguments);

#ifdef __cplusplus
}
#endif
