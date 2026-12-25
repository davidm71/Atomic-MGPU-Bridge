// nr_compat.hpp - NC1: NR runtime compatibility for RTX 20/30/40 neural cards
// (see nr_compat.cpp). NRCompat=0 in mgpu.ini disables it.
#pragma once
#include <windows.h>

namespace mgpu::nrcompat
{
// Apply to the bridge's NR DLL. Call after the DLL is loaded and before
// NGX Init / CreateFeature. Once per DLL.
void apply(HMODULE nr_dll, const char *site);
// One log line: how often the query was seen and adjusted.
void report();
}
