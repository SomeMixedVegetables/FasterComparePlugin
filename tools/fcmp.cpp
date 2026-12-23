// fcmp - command-line front end for the diff engine.
//   fcmp diff <A> <B> [--algo fast|cp] [--verify] [--hunks N] [--threads N]
//   fcmp fuzz [iterations] [seed]
#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <psapi.h>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <random>
#include <string>
#include "../src/engine/fastdiff.h"
#ifdef WITH_COMPAREPLUS
#include <functional>
#include <span>
#include <stdexcept>
#include "diff.h" // ComparePlus' own algorithm, for side-by-side timing
struct CpLine : public hash_type<uint64_t> { CpLine(uint64_t h = 0) : hash_type<uint64_t>(h) {} };
#endif
#pragma comment(lib, "psapi.lib")
using namespace fastdiff;

struct Mapped {
	const char* p = ""; size_t size = 0;
	explicit Mapped(const char* path) {
		HANDLE f = CreateFileA(path, GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
		LARGE_INTEGER s;
		if (f == INVALID_HANDLE_VALUE || !GetFileSizeEx(f, &s)) { fprintf(stderr, "cannot open %s\n", path); exit(2); }
		size = (size_t)s.QuadPart;
		if (size) {
			HANDLE h = CreateFileMappingA(f, nullptr, PAGE_READONLY, 0, 0, nullptr);
			p = h ? (const char*)MapViewOfFile(h, FILE_MAP_READ, 0, 0, 0) : nullptr;
			if (!p) { fprintf(stderr, "cannot map %s\n", path); exit(2); }
		}
	}
};

static double now() { return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now().time_since_epoch()).count(); }

// Hunks must be ordered and everything between them must match. eq(i, j) compares the real content.
template <class Eq> static bool valid(const std::vector<Hunk>& hs, int64_t n, int64_t m, Eq eq) {
	int64_t i = 0, j = 0;
	auto same = [&](int64_t ai, int64_t bj) {
		if (ai < i || bj < j || ai - i != bj - j) return false;
		for (; i < ai; ++i, ++j) if (!eq(i, j)) return false;
		return true;
	};
	for (const Hunk& h : hs) {
		if (!same(h.a0, h.b0) || h.a1 < h.a0 || h.b1 < h.b0) return false;
		i = h.a1; j = h.b1;
	}
	return same(n, m);
}

static int64_t cost(const std::vector<Hunk>& hs) { int64_t c = 0; for (auto& h : hs) c += h.a1 - h.a0 + h.b1 - h.b0; return c; }

static int fuzz(int iters, unsigned seed) {
	std::mt19937 rng(seed);
	int64_t got = 0, best = 0;
	for (int t = 0; t < iters; ++t) {
		const int n = rng() % 400, alphabet = 1 + rng() % (t % 2 ? 6 : 2000), rate = rng() % 60;
		std::vector<uint64_t> a(n), b;
		for (auto& x : a) x = hashBytes((const char*)&(x = rng() % alphabet), 8);
		for (int q = 0; q < n; ++q) {
			if ((int)(rng() % 100) >= rate) { b.push_back(a[q]); continue; }
			const unsigned k = rng() % 3; // 0 = delete, 1 = modify, 2 = insert
			uint64_t v = rng() % alphabet;
			if (k) b.push_back(hashBytes((const char*)&v, 8));
			if (k == 2) b.push_back(a[q]);
		}
		if (t % 10 == 0) b.insert(b.begin() + rng() % (b.size() + 1), 300, 12345); // a block larger than the search budget
		if (t % 10 == 5 && b.size() > 50) std::rotate(b.begin(), b.begin() + rng() % b.size(), b.end());
		const int m = (int)b.size();
		auto hs = Differ(a.data(), n, b.data(), m, 1 + t % 4).run();
		const int64_t before = cost(hs);
		if (t & 1) joinUp(hs, a.data(), b.data());
		slideDown(hs, a.data(), n, b.data(), m);
		if (cost(hs) != before) { printf("FAIL: sliding changed the diff at iteration %d (seed %u)\n", t, seed); return 1; }
		if (!valid(hs, n, m, [&](int64_t i, int64_t j) { return a[i] == b[j]; })) {
			printf("FAIL: invalid diff at iteration %d (seed %u)\n", t, seed); return 1;
		}
		std::vector<int> row(m + 1, 0);
		for (int i = 0; i < n; ++i) for (int j = 0, diag = 0; j < m; ++j) {
			const int up = row[j + 1];
			row[j + 1] = a[i] == b[j] ? diag + 1 : std::max(up, row[j]);
			diag = up;
		}
		got += cost(hs); best += n + m - 2 * row[m];
	}
	printf("fuzz OK: %d cases, all valid; edits %lld vs %lld minimal (+%.2f%%)\n", iters, (long long)got, (long long)best,
		best ? 100.0 * (got - best) / best : 0.0);
	return 0;
}

int main(int c, char** v) {
	const std::string cmd = c > 1 ? v[1] : "";
	if (cmd == "fuzz") return fuzz(c > 2 ? atoi(v[2]) : 5000, c > 3 ? atoi(v[3]) : 1);
	if (cmd != "diff" || c < 4) { fprintf(stderr, "fcmp diff A B [--algo fast|cp] [--verify] [--hunks N] [--threads N]\nfcmp fuzz [iterations] [seed]\n"); return 2; }
	std::string algo = "fast"; bool verify = false; int64_t show = 0; unsigned threads = std::thread::hardware_concurrency();
	for (int i = 4; i < c; ++i) {
		const std::string o = v[i];
		if (o == "--verify") verify = true;
		else if (o == "--algo" && i + 1 < c) algo = v[++i];
		else if (o == "--hunks" && i + 1 < c) show = atoll(v[++i]);
		else if (o == "--threads" && i + 1 < c) threads = std::max(1, atoi(v[++i]));
		else { fprintf(stderr, "unknown option %s\n", v[i]); return 2; }
	}
	const double t0 = now();
	Mapped fa(v[2]), fb(v[3]);
	LineIndex a, b;
	a.build(fa.p, fa.size, threads); b.build(fb.p, fb.size, threads);
	const double t1 = now();
	std::vector<Hunk> hs;
	double t2;
	if (algo == "fast") { hs = Differ(a.hash.get(), a.count, b.hash.get(), b.count, threads).run(); t2 = now(); }
#ifdef WITH_COMPAREPLUS
	else if (algo == "cp") {
		std::vector<CpLine> la(a.hash.get(), a.hash.get() + a.count), lb(b.hash.get(), b.hash.get() + b.count);
		const double s = now();
		auto r = DiffCalc<CpLine>(la, lb, [] {})(DiffAlg::MIXED, false, true, {});
		t2 = t1 + now() - s; // exclude the conversion above
		for (auto& d : r) hs.push_back({ d.a.s, d.a.e, d.b.s, d.b.e });
	}
#endif
	else { fprintf(stderr, "algorithm '%s' is not in this build\n", algo.c_str()); return 2; }
	PROCESS_MEMORY_COUNTERS pmc{}; GetProcessMemoryInfo(GetCurrentProcess(), &pmc, sizeof pmc);
	int64_t del = 0, ins = 0;
	for (auto& h : hs) del += h.a1 - h.a0, ins += h.b1 - h.b0;
	printf("%s: lines %lld/%lld index_ms=%.1f diff_ms=%.1f total_ms=%.1f hunks=%zu del=%lld ins=%lld private_peak_MB=%.0f", algo.c_str(),
		(long long)a.count, (long long)b.count, t1 - t0, t2 - t1, t2 - t0, hs.size(), (long long)del, (long long)ins, pmc.PeakPagefileUsage / 1048576.0);
	int rc = hs.empty() ? 0 : 1;
	if (verify) {
		const bool ok = valid(hs, a.count, b.count, [&](int64_t i, int64_t j) {
			const size_t la = a.start[i + 1] - a.start[i], lb = b.start[j + 1] - b.start[j];
			return la == lb && !memcmp(fa.p + a.start[i], fb.p + b.start[j], la);
		});
		printf(" verify=%s", ok ? "OK" : "FAILED");
		if (!ok) rc = 3;
	}
	puts("");
	for (int64_t q = 0; q < show && q < (int64_t)hs.size(); ++q)
		printf("  A[%lld,%lld) -> B[%lld,%lld)\n", (long long)hs[q].a0, (long long)hs[q].a1, (long long)hs[q].b0, (long long)hs[q].b1);
	return rc;
}
