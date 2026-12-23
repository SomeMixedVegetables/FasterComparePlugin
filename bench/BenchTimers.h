// Benchmark-only stage timers, added to a scratch build of ComparePlus.
// Active when CMPBENCH_OUT names a file; each stage is flushed as it completes.
#pragma once
#include <windows.h>
#include <psapi.h>
#pragma comment(lib, "psapi.lib")
#include <cstdio>

namespace bench {
inline FILE* out = nullptr;
inline LARGE_INTEGER last {}, freq {};

inline double peakMB() {
	PROCESS_MEMORY_COUNTERS pmc {};
	GetProcessMemoryInfo(::GetCurrentProcess(), &pmc, sizeof(pmc));
	return pmc.PeakPagefileUsage / 1048576.0;
}
inline void value(const char* name, double v) {
	if (out) { fprintf(out, "%s=%.3f\n", name, v); fflush(out); }
}
inline void start() {
	wchar_t path[MAX_PATH];
	if (!::GetEnvironmentVariableW(L"CMPBENCH_OUT", path, MAX_PATH) || _wfopen_s(&out, path, L"w")) { out = nullptr; return; }
	FILETIME c, e, k, u, now;
	::GetProcessTimes(::GetCurrentProcess(), &c, &e, &k, &u);
	::GetSystemTimeAsFileTime(&now);
	auto q = [](FILETIME f) { return (double)(((unsigned long long)f.dwHighDateTime << 32) | f.dwLowDateTime); };
	value("npp_startup_and_load_ms", (q(now) - q(c)) / 10000.0);
	value("peak_before_MB", peakMB());
	::QueryPerformanceFrequency(&freq);
	::QueryPerformanceCounter(&last);
}
inline void mark(const char* name) {
	if (!out) return;
	LARGE_INTEGER t; ::QueryPerformanceCounter(&t);
	value(name, (t.QuadPart - last.QuadPart) * 1000.0 / freq.QuadPart);
	::QueryPerformanceCounter(&last);
}
inline void finish(int result) {
	if (!out) return;
	value("peak_after_MB", peakMB());
	value("result", result); // 3 = files differ
	fclose(out);
	::TerminateProcess(::GetCurrentProcess(), 0); // disposable portable instance
}
}
