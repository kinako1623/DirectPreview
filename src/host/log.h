#pragma once
#include <windows.h>
#include <cstdarg>
#include <cwchar>
#include "logger2.h"
namespace host {
inline LOG_HANDLE* logger;
inline void log(const wchar_t* format,...){
    if(!logger)return;
    wchar_t line[1024]=L"DirectPreview: ";
    va_list args;
    va_start(args,format);
    vswprintf(line+15,1024-15,format,args);
    va_end(args);
    logger->info(logger,line);
}
}
