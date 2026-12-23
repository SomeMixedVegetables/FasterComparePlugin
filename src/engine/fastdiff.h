// Line diff engine. Independent of Notepad++ and Scintilla: works on raw byte buffers.
#pragma once
#include <algorithm>
#include <atomic>
#include <climits>
#include <cstdint>
#include <cstring>
#include <exception>
#include <memory>
#include <thread>
#include <vector>
#include <intrin.h>

namespace fastdiff {

// Lines [a0,a1) of A are replaced by lines [b0,b1) of B.
struct Hunk { int64_t a0, a1, b0, b1; };

inline uint64_t mulFold(uint64_t a, uint64_t b) {
	uint64_t hi; const uint64_t lo = _umul128(a, b, &hi); return lo ^ hi;
}

inline uint64_t hashBytes(const char* p, size_t n) {
	constexpr uint64_t k0 = 0x9E3779B97F4A7C15ull, k1 = 0xE7037ED1A0B428DBull;
	uint64_t h = k0 ^ n, w;
	for (; n >= 8; p += 8, n -= 8) { memcpy(&w, p, 8); h = mulFold(h ^ w, k1); }
	if (n) { w = 0; memcpy(&w, p, n); h = mulFold(h ^ w, k0); }
	return mulFold(h ^ k1, k0);
}

// Runs f(index) for 0..count-1 on up to `threads` threads. An exception in any of them reaches the caller.
template <class F> void parallelFor(unsigned threads, size_t count, F f) {
	std::atomic<size_t> next = 0;
	std::exception_ptr error;
	std::atomic_flag failed;
	auto work = [&] {
		try { for (size_t q; (q = next++) < count;) f(q); }
		catch (...) { if (!failed.test_and_set()) error = std::current_exception(); next = count; }
	};
	{
		std::vector<std::jthread> pool;
		for (unsigned t = 1; t < threads && t < count; ++t) pool.emplace_back(work);
		work();
	}
	if (error) std::rethrow_exception(error);
}

// Calls f(begin, end) for each line of [pos, end), line ending included. With splitCR a CR that is not part of
// CRLF also ends a line, as in Scintilla (costs an extra scan).
template <class F> void forEachLine(const char* data, size_t size, size_t pos, size_t end, bool splitCR, F f) {
	while (pos < end) {
		const void* nl = memchr(data + pos, '\n', end - pos);
		const size_t stop = nl ? (const char*)nl - data + 1 : end;
		if (splitCR) {
			const void* cr;
			while (pos < stop && (cr = memchr(data + pos, '\r', stop - pos))) {
				const size_t next = (const char*)cr - data + 1;
				if (next < size && data[next] == '\n') break;
				f(pos, next);
				pos = next;
			}
			if (pos == stop) continue;
		}
		f(pos, stop);
		pos = stop;
	}
}

// Hashes whole lines and keeps all of them.
struct WholeLine {
	static constexpr bool drops = false;
	bool operator()(const char* p, size_t n, uint64_t& h) const { h = hashBytes(p, n); return true; }
};

// Start offset and content hash (EOL included) of every line.
struct LineIndex {
	int64_t count = 0; // lines taking part in the comparison
	int64_t lines = 0; // lines in the file
	bool splitCR = false;
	std::unique_ptr<uint64_t[]> hash;
	std::unique_ptr<uint64_t[]> start; // count + 1 entries, if asked for
	std::vector<int64_t> line;         // line number of each compared line; empty if all lines take part

	int64_t lineOf(int64_t i) const { return line.empty() ? i : line[i]; }

	// hasher(text, length, hash) returns false to leave a line out of the comparison.
	template <class H = WholeLine> void build(const char* data, size_t size, unsigned threads, bool loneCR = false, bool keepStarts = true, const H& hasher = {}) {
		splitCR = loneCR;
		line.clear();
		const size_t n = std::clamp<size_t>(size >> 20, 1, std::max(1u, threads));
		std::vector<size_t> cut(n + 1, size);
		cut[0] = 0;
		for (size_t t = 1; t < n; ++t) {
			const size_t from = std::max(cut[t - 1], size / n * t);
			const void* nl = from < size ? memchr(data + from, '\n', size - from) : nullptr;
			cut[t] = nl ? (const char*)nl - data + 1 : size;
		}
		struct Part { std::vector<uint64_t> h, s; std::vector<int64_t> l; int64_t lines = 0; };
		std::vector<Part> parts(n);
		parallelFor((unsigned)n, n, [&](size_t t) {
			Part p;
			p.h.reserve((cut[t + 1] - cut[t]) / 40 + 16);
			if (keepStarts) p.s.reserve(p.h.capacity());
			const H mine = hasher; // own copy: hashers may keep scratch buffers
			forEachLine(data, size, cut[t], cut[t + 1], splitCR, [&](size_t from, size_t to) {
				uint64_t h;
				if (mine(data + from, to - from, h)) {
					p.h.push_back(h);
					if (keepStarts) p.s.push_back(from);
					if constexpr (H::drops) p.l.push_back(p.lines);
				}
				++p.lines;
			});
			parts[t] = std::move(p);
		});
		std::vector<int64_t> base(n + 1, 0), first(n + 1, 0);
		for (size_t t = 0; t < n; ++t) { base[t + 1] = base[t] + (int64_t)parts[t].h.size(); first[t + 1] = first[t] + parts[t].lines; }
		count = base[n]; lines = first[n];
		hash = std::make_unique_for_overwrite<uint64_t[]>(count + 1);
		start = keepStarts ? std::make_unique_for_overwrite<uint64_t[]>(count + 1) : nullptr;
		if (count != lines) line.resize(count);
		parallelFor((unsigned)n, n, [&](size_t t) {
			std::copy(parts[t].h.begin(), parts[t].h.end(), hash.get() + base[t]);
			if (keepStarts) std::copy(parts[t].s.begin(), parts[t].s.end(), start.get() + base[t]);
			if (!line.empty()) for (size_t q = 0; q < parts[t].l.size(); ++q) line[base[t] + q] = parts[t].l[q] + first[t];
			parts[t] = {};
		});
		if (keepStarts) start[count] = size;
	}

	// Leaves out the lines in the given sorted ranges [first, second).
	void drop(const std::vector<std::pair<int64_t, int64_t>>& ranges) {
		if (ranges.empty()) return;
		if (line.empty()) { line.resize(count); for (int64_t i = 0; i < count; ++i) line[i] = i; }
		int64_t kept = 0;
		auto r = ranges.begin();
		for (int64_t i = 0; i < count; ++i) {
			while (r != ranges.end() && r->second <= line[i]) ++r;
			if (r != ranges.end() && r->first <= line[i]) continue;
			hash[kept] = hash[i]; line[kept++] = line[i];
		}
		count = kept;
		line.resize(count);
	}
};

// Works on boxes (a range of A against a range of B).
// 1. Walk: skip equal lines; at each difference a bounded Myers search looks for where the sides match again.
// 2. If a search exceeds its budget, split the box at anchors: lines, or runs of kRun lines, that occur exactly
//    once on each side. In large boxes only a content-chosen sample is considered, which keeps the table small.
//    The gaps between anchors are boxes of their own, solved the same way (the outermost ones in parallel).
// 3. A box without anchors is searched with a larger budget, or, if big, in windows while the sides still
//    resemble each other. What remains is reported as replaced.
class Differ {
	static constexpr int kTopD = 256, kGapD = 64, kFinalD = 2048, kSync = 24, kRun = 8, kMaxDepth = 12;
	static constexpr int64_t kBad = INT64_MIN / 2;
	struct Anchor { int64_t a, b; };
	const uint64_t *A, *B;
	int64_t na, nb;
	unsigned threads;
	std::vector<Hunk> out;
	std::vector<int64_t> v;
	std::vector<std::vector<int64_t>> trace;

	void add(int64_t a0, int64_t a1, int64_t b0, int64_t b1) {
		if (a0 == a1 && b0 == b1) return;
		if (!out.empty() && out.back().a1 == a0 && out.back().b1 == b0) { out.back().a1 = a1; out.back().b1 = b1; }
		else out.push_back({ a0, a1, b0, b1 });
	}

	static bool goDown(const std::vector<int64_t>& w, int64_t c, int64_t k, int64_t N, int64_t M, int64_t& x) {
		int64_t down = w[c + k + 1], right = w[c + k - 1] + 1;
		if (down < 0 || down - k > M) down = kBad;
		if (right <= 0 || right > N) right = kBad;
		x = std::max(down, right);
		return down >= right;
	}

	// Myers search from (i, j) inside the box ending at (n, m). On success moves (i, j) past the difference.
	// With allowPartial, an exhausted budget still commits the best path if at least a third of it matched.
	bool search(int64_t& i, int64_t& j, int64_t n, int64_t m, int maxD, bool allowPartial) {
		const uint64_t *a = A + i, *b = B + j;
		const int64_t N = n - i, M = m - j;
		if (std::abs(N - M) > maxD && !allowPartial && std::min(N, M) < kSync) return false; // cannot succeed
		const int64_t c = maxD + 1;
		v.assign(2 * c + 1, kBad);
		v[c + 1] = 0;
		for (int d = 0; d <= maxD; ++d) {
			if ((int)trace.size() <= d) trace.emplace_back();
			trace[d].assign(v.begin() + (c - d - 1), v.begin() + (c + d + 2));
			for (int64_t k = -d; k <= d; k += 2) {
				int64_t x;
				goDown(v, c, k, N, M, x);
				if (x < 0) { v[c + k] = kBad; continue; }
				int64_t y = x - k;
				const int64_t x0 = x;
				while (x < N && y < M && a[x] == b[y] && x - x0 < kSync) ++x, ++y;
				v[c + k] = x;
				if (x - x0 < kSync && !(x == N && y == M)) continue;
				commit(i, j, k, d, N, M);
				i += x; j += y;
				return true;
			}
		}
		if (!allowPartial) return false;
		int64_t bestK = 0, best = -1;
		for (int64_t k = -maxD; k <= maxD; k += 2) if (v[c + k] >= 0 && 2 * v[c + k] - k > best) { best = 2 * v[c + k] - k; bestK = k; }
		if (best < 0 || (best - maxD) * 3 < best) return false;
		commit(i, j, bestK, maxD, N, M);
		i += v[c + bestK]; j += v[c + bestK] - bestK;
		return true;
	}

	void commit(int64_t i, int64_t j, int64_t k, int d, int64_t N, int64_t M) {
		std::vector<Hunk> rev;
		for (; d > 0; --d) {
			int64_t start; // x right after the edit, before its snake
			const bool down = goDown(trace[d], d + 1, k, N, M, start);
			const int64_t y = start - k;
			if (down) { rev.push_back({ i + start, i + start, j + y - 1, j + y }); ++k; }
			else { rev.push_back({ i + start - 1, i + start, j + y, j + y }); --k; }
		}
		for (size_t r = rev.size(); r--;) add(rev[r].a0, rev[r].a1, rev[r].b0, rev[r].b1);
	}

	// Calls f(position, key) for every line (run = 1) or every run of kRun lines.
	template <class F> static void keys(const uint64_t* h, int64_t from, int64_t to, int run, F f) {
		if (run == 1) { for (int64_t p = from; p < to; ++p) f(p, h[p]); return; }
		constexpr uint64_t mul = 0x9E3779B97F4A7C15ull;
		uint64_t top = 1, roll = 0;
		for (int q = 1; q < run; ++q) top *= mul;
		for (int64_t p = from; p < to; ++p) {
			if (p - from >= run) roll -= h[p - run] * top;
			roll = roll * mul + h[p];
			if (p - from >= run - 1) f(p - run + 1, mulFold(roll ^ mul, 0xE7037ED1A0B428DBull));
		}
	}

	std::vector<Anchor> findAnchors(int64_t i, int64_t n, int64_t j, int64_t m, int run) const {
		const bool swap = m - j < n - i; // the table holds the shorter side
		const uint64_t *S = swap ? B : A, *L = swap ? A : B;
		const int64_t s0 = swap ? j : i, s1 = swap ? m : n, l0 = swap ? i : j, l1 = swap ? n : m;
		uint64_t sample = 1;
		while ((uint64_t)(s1 - s0) / sample > (1u << 17)) sample *= 2;
		size_t cap = 16;
		while (cap < (size_t)(s1 - s0) / sample * 4) cap *= 2;
		struct Slot { uint64_t h; int64_t s = -1, l = -1; }; // -1 = absent, -2 = repeated
		std::vector<Slot> tab(cap);
		size_t used = 0;
		auto slot = [&](uint64_t h) -> Slot& {
			size_t p = (h >> 20) & (cap - 1);
			while (tab[p].s != -1 && tab[p].h != h) p = (p + 1) & (cap - 1);
			return tab[p];
		};
		keys(S, s0, s1, run, [&](int64_t p, uint64_t h) {
			if (h & (sample - 1)) return;
			Slot& t = slot(h);
			if (t.s != -1) { t.s = -2; return; }
			if (used * 4 > cap * 3) return; // unlucky sample: ignore the rest
			++used; t.h = h; t.s = p;
		});
		keys(L, l0, l1, run, [&](int64_t p, uint64_t h) {
			if (h & (sample - 1)) return;
			Slot& t = slot(h);
			if (t.s != -1) t.l = t.l == -1 ? p : -2;
		});
		std::vector<Anchor> c;
		for (const Slot& t : tab) if (t.s >= 0 && t.l >= 0) c.push_back(swap ? Anchor{ t.l, t.s } : Anchor{ t.s, t.l });
		std::sort(c.begin(), c.end(), [](const Anchor& x, const Anchor& y) { return x.a < y.a; });
		// Longest run of anchors that is in order on both sides.
		std::vector<int64_t> tail, prev(c.size(), -1);
		for (size_t q = 0; q < c.size(); ++q) {
			auto it = std::lower_bound(tail.begin(), tail.end(), c[q].b, [&](int64_t t, int64_t val) { return c[t].b < val; });
			if (it != tail.begin()) prev[q] = *(it - 1);
			if (it == tail.end()) tail.push_back((int64_t)q); else *it = (int64_t)q;
		}
		std::vector<Anchor> best(tail.size());
		int64_t q = tail.empty() ? -1 : tail.back();
		for (size_t r = best.size(); r--; q = prev[q]) best[r] = c[q];
		return best;
	}

	void solve(int64_t i, int64_t n, int64_t j, int64_t m, int depth) {
		while (n > i && m > j && A[n - 1] == B[m - 1]) --n, --m;
		const int budget = depth ? kGapD : kTopD;
		for (;;) {
			while (i < n && j < m && A[i] == B[j]) ++i, ++j;
			if (i == n || j == m) { add(i, n, j, m); return; }
			if (!search(i, j, n, m, budget, false)) break;
		}
		std::vector<Anchor> anchors;
		if (depth < kMaxDepth) {
			anchors = findAnchors(i, n, j, m, 1);
			const int64_t size = std::min(n - i, m - j);
			if ((int64_t)anchors.size() < std::min<int64_t>(size, 1 << 17) / 64 + 1 && size >= kRun) {
				auto runs = findAnchors(i, n, j, m, kRun);
				if (runs.size() > anchors.size()) anchors = std::move(runs);
			}
		}
		if (!anchors.empty()) return split(i, n, j, m, anchors, depth);

		const bool tiny = n - i + m - j <= kFinalD;
		while (i < n && j < m) {
			while (i < n && j < m && A[i] == B[j]) ++i, ++j;
			if (i == n || j == m || !search(i, j, n, m, tiny ? kFinalD : kTopD, !tiny)) break;
		}
		add(i, n, j, m);
	}

	void split(int64_t i, int64_t n, int64_t j, int64_t m, const std::vector<Anchor>& anchors, int depth) {
		// Box q lies between anchor q-1 (included, it matches) and anchor q.
		const size_t boxes = anchors.size() + 1;
		auto solveRange = [&](Differ& d, size_t from, size_t to) {
			for (size_t q = from; q < to; ++q)
				d.solve(q ? anchors[q - 1].a : i, q < anchors.size() ? anchors[q].a : n,
					q ? anchors[q - 1].b : j, q < anchors.size() ? anchors[q].b : m, depth + 1);
		};
		if (depth || threads < 2 || n - i + m - j < 100000) return solveRange(*this, 0, boxes);
		// Many small batches, because boxes differ widely in cost.
		const size_t batches = std::min<size_t>(boxes, threads * 16);
		std::vector<std::vector<Hunk>> part(batches);
		parallelFor(threads, batches, [&](size_t t) {
			Differ d(A, na, B, nb, 1);
			solveRange(d, boxes * t / batches, boxes * (t + 1) / batches);
			part[t] = std::move(d.out);
		});
		for (auto& p : part) for (const Hunk& h : p) add(h.a0, h.a1, h.b0, h.b1);
	}

public:
	Differ(const uint64_t* a, int64_t sizeA, const uint64_t* b, int64_t sizeB, unsigned maxThreads = 1)
		: A(a), B(b), na(sizeA), nb(sizeB), threads(maxThreads) {}

	std::vector<Hunk> run() { solve(0, na, 0, nb, 0); return std::move(out); }
};

// Where an added or removed block could equally start later, moves it down as far as it goes, so that blocks begin
// with their distinctive line ("}" and blank lines tend to come last). Blocks that meet are joined.
inline void slideDown(std::vector<Hunk>& hs, const uint64_t* A, int64_t na, const uint64_t* B, int64_t nb) {
	size_t kept = 0;
	for (size_t q = hs.size(); q--;) { // from the end, so each block knows where the next one finally starts
		Hunk h = hs[q];
		const bool last = kept == 0;
		const int64_t endA = last ? na : hs[hs.size() - kept].a0;
		if (h.a0 == h.a1) { const int64_t d = [&] { int64_t s = 0; while (h.a1 + s < endA && B[h.b0 + s] == B[h.b1 + s]) ++s; return s; }(); h.a0 += d; h.a1 += d; h.b0 += d; h.b1 += d; }
		else if (h.b0 == h.b1) { int64_t s = 0; while (h.a1 + s < endA && A[h.a0 + s] == A[h.a1 + s]) ++s; h.a0 += s; h.a1 += s; h.b0 += s; h.b1 += s; }
		if (!last && h.a1 == endA) { Hunk& n = hs[hs.size() - kept]; n.a0 = h.a0; n.b0 = h.b0; }
		else hs[hs.size() - ++kept] = h;
	}
	hs.erase(hs.begin(), hs.end() - kept);
	(void)nb;
}

// Joins an added or removed block with the difference before it when it can move up over everything between them:
// "[over] the [lazy dog the] quick" reads better as "[over the lazy dog] the quick".
inline void joinUp(std::vector<Hunk>& hs, const uint64_t* A, const uint64_t* B) {
	size_t kept = 0;
	for (size_t q = 0; q < hs.size(); ++q) {
		Hunk h = hs[q];
		if (kept && (h.a0 == h.a1) != (h.b0 == h.b1)) {
			Hunk& p = hs[kept - 1];
			const bool inB = h.a0 == h.a1;
			const uint64_t* e = inB ? B : A;
			const int64_t from = inB ? h.b0 : h.a0, to = inB ? h.b1 : h.a1, gap = h.a0 - p.a1;
			int64_t s = 0;
			while (s < gap && e[from - 1 - s] == e[to - 1 - s]) ++s;
			if (s == gap) { p.a1 = h.a1 - gap; p.b1 = h.b1 - gap; continue; }
		}
		hs[kept++] = h;
	}
	hs.resize(kept);
}

}
