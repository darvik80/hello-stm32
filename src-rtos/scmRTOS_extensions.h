//******************************************************************************
//*
//*     NICKNAME:  scmRTOS
//*     PURPOSE:   Optional kernel extensions hook.
//*
//*     os_kernel.h unconditionally includes this header. The upstream sample
//*     uses it to pull in the profiler extension (ext/profiler). This demo does
//*     not build the profiler, so the header is intentionally an empty stub:
//*     nothing in the vendored kernel references profiler symbols when this
//*     file provides none.
//*
//******************************************************************************

#ifndef  scmRTOS_EXTENSIONS_H
#define  scmRTOS_EXTENSIONS_H

// (no extensions)

#endif // scmRTOS_EXTENSIONS_H
