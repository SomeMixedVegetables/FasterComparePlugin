// Turns the raw line diff into what is shown: moved lines, changed lines paired by similarity, and the parts of a
// changed line that differ.
#pragma once
#include <functional>
#include "rules.h"

namespace fastdiff {

enum class Kind : uint8_t { Changed, Different, Ignored };

// A stretch of file lines where the sides are not simply equal. Changed: line by line pairs. Different: lines only in
// A and/or only in B. Ignored: lines left out of the comparison, a different number on each side.
struct Segment {
	int64_t a0, a1, b0, b1;
	int64_t row;       // display row where it starts, counting blank rows
	Kind kind;
	bool starts;       // first of a group of touching differences
	int64_t from(int s) const { return s ? b0 : a0; }
	int64_t to(int s) const { return s ? b1 : a1; }
	int64_t size(int s) const { return to(s) - from(s); }
};

struct Move { int64_t a, b, len; };           // in compared lines
struct MovedLines { int64_t from, to, other; }; // in file lines; other = where it went
struct Pair { int64_t a, b; };

struct Source { const char* text; size_t size; const LineIndex* index; std::function<size_t(int64_t)> lineStart; };

// Lines that occur once among the differences of each side, extended to their neighbours.
inline std::vector<Move> findMoves(const LineIndex& A, const LineIndex& B, const std::vector<Hunk>& hs, unsigned threads) {
	int64_t la = 0, lb = 0;
	for (const Hunk& h : hs) la += h.a1 - h.a0, lb += h.b1 - h.b0;
	if (!la || !lb) return {};
	uint64_t blank[4];
	const char* const endings[4] = { "", "\n", "\r\n", "\r" };
	for (int q = 0; q < 4; ++q) blank[q] = hashBytes(endings[q], strlen(endings[q]));
	uint64_t blankRule[4];
	for (int q = 0; q < 4; ++q) blankRule[q] = withEnding(blank[0], endings[q], 0, strlen(endings[q]));
	auto isBlank = [&](uint64_t h) { for (int q = 0; q < 4; ++q) if (h == blank[q] || h == blankRule[q]) return true; return false; };

	// Partition by hash so that each table is small. Several rounds keep memory bounded on huge differences.
	struct Item { uint64_t h; int64_t pos; }; // pos: line, ~line for B
	const int rounds = (int)((la + lb) >> 24) + 1;
	constexpr int kParts = 64;
	const size_t chunks = std::min<size_t>(hs.size(), threads * 4);
	std::vector<Pair> found;
	// Work is split by hunks for many small ones and by lines within a big one.
	struct Span { int64_t from, to; bool b; };
	std::vector<Span> spans;
	for (const Hunk& h : hs) for (int s = 0; s < 2; ++s)
		for (int64_t p = s ? h.b0 : h.a0, e = s ? h.b1 : h.a1; p < e; p += 1 << 20) spans.push_back({ p, std::min<int64_t>(e, p + (1 << 20)), s != 0 });
	(void)chunks;
	const size_t groups = std::min<size_t>(spans.size(), threads * 4);
	for (int round = 0; round < rounds; ++round) {
		std::vector<std::vector<std::vector<Item>>> bucket(groups, std::vector<std::vector<Item>>(kParts));
		parallelFor(threads, groups, [&](size_t g) {
			for (size_t q = spans.size() * g / groups; q < spans.size() * (g + 1) / groups; ++q) {
				const uint64_t* h = spans[q].b ? B.hash.get() : A.hash.get();
				for (int64_t p = spans[q].from; p < spans[q].to; ++p)
					if ((h[p] >> 40) % rounds == (uint64_t)round && !isBlank(h[p])) bucket[g][h[p] >> 58].push_back({ h[p], spans[q].b ? ~p : p });
			}
		});
		std::vector<std::vector<Pair>> part(kParts);
		parallelFor(threads, kParts, [&](size_t k) {
			size_t n = 0, cap = 16;
			for (auto& g : bucket) n += g[k].size();
			while (cap < n * 2) cap *= 2;
			struct Slot { uint64_t h = 0; int64_t a = -1, b = -1; bool used = false; };
			std::vector<Slot> tab(cap);
			for (auto& g : bucket) for (const Item& it : g[k]) {
				size_t p = it.h & (cap - 1);
				while (tab[p].used && tab[p].h != it.h) p = (p + 1) & (cap - 1);
				tab[p].used = true; tab[p].h = it.h;
				int64_t& side = it.pos < 0 ? tab[p].b : tab[p].a;
				side = side == -1 ? (it.pos < 0 ? ~it.pos : it.pos) : -2;
			}
			for (const Slot& s : tab) if (s.a >= 0 && s.b >= 0) part[k].push_back({ s.a, s.b });
		});
		for (auto& p : part) found.insert(found.end(), p.begin(), p.end());
	}
	std::sort(found.begin(), found.end(), [](const Pair& x, const Pair& y) { return x.a < y.a; });

	std::vector<Move> out;
	int64_t covered = 0;
	for (const Pair& p : found) {
		if (p.a < covered) continue;
		const Hunk& ha = *(std::partition_point(hs.begin(), hs.end(), [&](const Hunk& h) { return h.a1 <= p.a; }));
		const Hunk& hb = *(std::partition_point(hs.begin(), hs.end(), [&](const Hunk& h) { return h.b1 <= p.b; }));
		int64_t a = p.a, b = p.b, ea = p.a + 1, eb = p.b + 1;
		while (a > std::max(ha.a0, covered) && b > hb.b0 && A.hash[a - 1] == B.hash[b - 1]) --a, --b;
		while (ea < ha.a1 && eb < hb.b1 && A.hash[ea] == B.hash[eb]) ++ea, ++eb;
		out.push_back({ a, b, ea - a });
		covered = ea;
	}
	return out;
}

// Characters the two lines have in common, in order. Small cases directly, others through the diff engine.
inline int64_t commonSize(const Words& a, const Words& b, std::vector<int64_t>& row) {
	int64_t n = (int64_t)a.hash.size(), m = (int64_t)b.hash.size(), i = 0, same = 0;
	while (i < n && i < m && a.hash[i] == b.hash[i]) same += a.size(i, i + 1), ++i;
	while (n > i && m > i && a.hash[n - 1] == b.hash[m - 1]) --n, --m, same += a.size(n, n + 1);
	if (i == n || i == m) return same;
	if ((n - i) * (m - i) <= 2500) {
		row.assign(m - i + 1, 0);
		for (int64_t x = i; x < n; ++x) {
			int64_t diag = 0;
			for (int64_t y = i; y < m; ++y) {
				const int64_t up = row[y - i + 1];
				row[y - i + 1] = a.hash[x] == b.hash[y] ? diag + a.size(x, x + 1) : std::max(up, row[y - i]);
				diag = up;
			}
		}
		return same + row[m - i];
	}
	same += a.size(i, n);
	for (const Hunk& h : Differ(a.hash.data() + i, n - i, b.hash.data() + i, m - i).run()) same -= a.size(i + h.a0, i + h.a1);
	return same;
}

// Finds which lines of a difference are edited versions of each other.
class Pairer {
	static constexpr size_t kLook = 1 << 16; // how much of a very long line decides whether it is similar
	const Rules &ra, &rb;
	const bool byChar;
	std::vector<int64_t> row;
	Words wa, wb;
	using Lines = std::vector<std::string_view>;

	static int cls(unsigned char c) { return c == ' ' || c == '\t' ? 0 : c == '_' || c >= 0x80 || (c >= '0' && c <= '9') || ((c | 32) >= 'a' && (c | 32) <= 'z') ? 1 : 2; }

	// Percentage in common at the start and end alone, in whole words: a quick lower bound.
	int quick(std::string_view a, std::string_view b) const {
		if (ra.usesRegex()) return 0;
		const size_t n = std::min(a.size(), b.size());
		if (!n) return 0;
		size_t p = 0, q = 0;
		while (p < n && a[p] == b[p]) ++p;
		auto edge = [](std::string_view s, size_t k) { return k == 0 || k == s.size() || cls(s[k - 1]) != cls(s[k]); };
		while (!edge(a, p) || !edge(b, p)) --p;
		while (q < n - p && a[a.size() - 1 - q] == b[b.size() - 1 - q]) ++q;
		while (!edge(a, a.size() - q) || !edge(b, b.size() - q)) --q;
		return (int)(200 * (p + q) / (a.size() + b.size()));
	}

	int similarity(const Words& a, const Words& b) {
		if (byChar) {
			const int64_t n = (int64_t)a.units.size(), m = (int64_t)b.units.size();
			if (!n || !m || 200 * std::min(n, m) / (n + m) < ra.o.similarity) return -1;
			std::vector<uint64_t> x(n), y(m);
			for (int64_t q = 0; q < n; ++q) x[q] = a.units[q].ch;
			for (int64_t q = 0; q < m; ++q) y[q] = b.units[q].ch;
			int64_t diff = 0;
			for (const Hunk& h : Differ(x.data(), n, y.data(), m).run()) diff += h.a1 - h.a0 + h.b1 - h.b0;
			return (int)(100 * (n + m - diff) / (n + m));
		}
		return a.total + b.total ? (int)(200 * commonSize(a, b, row) / (a.total + b.total)) : -1;
	}
	bool similar(std::string_view a, std::string_view b) {
		if (quick(a, b) >= std::max(1, ra.o.similarity)) return true;
		a = a.substr(0, kLook); b = b.substr(0, kLook);
		wa.set(ra, a); wb.set(rb, b);
		const int s = similarity(wa, wb);
		return s >= 0 && s >= ra.o.similarity;
	}

	// Best in-order pairing of a small box.
	void exact(const Lines& A, const Lines& B, int64_t i0, int64_t i1, int64_t j0, int64_t j1, std::vector<Pair>& out) {
		const int64_t n = i1 - i0, m = j1 - j0;
		std::vector<Words> x(n), y(m);
		for (int64_t q = 0; q < n; ++q) x[q].set(ra, A[i0 + q].substr(0, kLook));
		for (int64_t q = 0; q < m; ++q) y[q].set(rb, B[j0 + q].substr(0, kLook));
		std::vector<int> sim(n * m), best((n + 1) * (m + 1), 0);
		for (int64_t i = n; i--;) for (int64_t j = m; j--;) {
			const int s = sim[i * m + j] = similarity(x[i], y[j]);
			int& t = best[i * (m + 1) + j];
			t = std::max(best[(i + 1) * (m + 1) + j], best[i * (m + 1) + j + 1]);
			if (s >= 0 && s >= ra.o.similarity) t = std::max(t, best[(i + 1) * (m + 1) + j + 1] + s + 1);
		}
		for (int64_t i = 0, j = 0; i < n && j < m;) {
			const int t = best[i * (m + 1) + j], s = sim[i * m + j];
			if (s >= 0 && s >= ra.o.similarity && t == best[(i + 1) * (m + 1) + j + 1] + s + 1) { out.push_back({ i0 + i, j0 + j }); ++i; ++j; }
			else if (t == best[(i + 1) * (m + 1) + j]) ++i; else ++j;
		}
	}

	// Pairs of lines that share a word found nowhere else in the box, in order on both sides.
	std::vector<Pair> wordAnchors(const Lines& A, const Lines& B, int64_t i0, int64_t i1, int64_t j0, int64_t j1, unsigned threads) const {
		struct Hit { uint64_t h; int64_t line; };
		const int64_t shorter = std::min(i1 - i0, j1 - j0);
		uint64_t sample = 1;
		while ((uint64_t)shorter * 8 / sample > (1u << 18)) sample *= 2;
		const bool fold = ra.o.ignoreCase;
		auto collect = [&](const Lines& L, int64_t from, int64_t to) {
			const size_t parts = (size_t)std::clamp<int64_t>((to - from) >> 12, 1, threads * 4);
			std::vector<std::vector<Hit>> part(parts);
			parallelFor(threads, parts, [&](size_t t) {
				char low[64];
				for (int64_t l = from + (to - from) * t / parts; l < from + (to - from) * (int64_t)(t + 1) / (int64_t)parts; ++l) {
					const std::string_view s = L[l];
					for (size_t p = 0; p < s.size();) {
						if (cls(s[p]) != 1) { ++p; continue; }
						size_t e = p + 1;
						while (e < s.size() && cls(s[e]) == 1) ++e;
						const char* w = s.data() + p;
						const size_t n = e - p;
						if (fold && n <= sizeof low) { for (size_t q = 0; q < n; ++q) low[q] = w[q] >= 'A' && w[q] <= 'Z' ? w[q] | 32 : w[q]; w = low; }
						const uint64_t h = hashBytes(w, n);
						if (!(h & (sample - 1))) part[t].push_back({ h, l });
						p = e;
					}
				}
			});
			std::vector<Hit> all;
			for (auto& p : part) all.insert(all.end(), p.begin(), p.end());
			std::sort(all.begin(), all.end(), [](const Hit& x, const Hit& y) { return x.h != y.h ? x.h < y.h : x.line < y.line; });
			// keep words seen on one line only
			size_t k = 0;
			for (size_t q = 0; q < all.size();) {
				size_t e = q + 1;
				bool one = true;
				for (; e < all.size() && all[e].h == all[q].h; ++e) one &= all[e].line == all[q].line;
				if (one) all[k++] = all[q];
				q = e;
			}
			all.resize(k);
			return all;
		};
		const auto x = collect(A, i0, i1), y = collect(B, j0, j1);
		std::vector<Pair> c;
		for (size_t p = 0, q = 0; p < x.size() && q < y.size();) {
			if (x[p].h < y[q].h) ++p; else if (y[q].h < x[p].h) ++q;
			else c.push_back({ x[p++].line, y[q++].line });
		}
		std::sort(c.begin(), c.end(), [](const Pair& s, const Pair& t) { return s.a != t.a ? s.a < t.a : s.b > t.b; });
		std::vector<int64_t> tail, prev(c.size(), -1);
		for (size_t q = 0; q < c.size(); ++q) {
			auto it = std::lower_bound(tail.begin(), tail.end(), c[q].b, [&](int64_t t, int64_t v) { return c[t].b < v; });
			if (it != tail.begin()) prev[q] = *(it - 1);
			if (it == tail.end()) tail.push_back((int64_t)q); else *it = (int64_t)q;
		}
		std::vector<Pair> best(tail.size());
		int64_t q = tail.empty() ? -1 : tail.back();
		for (size_t r = best.size(); r--; q = prev[q]) best[r] = c[q];
		return best;
	}

public:
	Pairer(const Rules& a, const Rules& b) : ra(a), rb(b), byChar(a.o.detectChars && a.o.ignoreAllSpaces) {}

	void box(const Lines& A, const Lines& B, int64_t i0, int64_t i1, int64_t j0, int64_t j1, std::vector<Pair>& out, unsigned threads, int depth = 0) {
		constexpr int kSure = 75;
		while (i0 < i1 && j0 < j1 && quick(A[i0], B[j0]) >= kSure) out.push_back({ i0++, j0++ });
		int64_t tail = 0;
		while (i0 < i1 && j0 < j1 && quick(A[i1 - 1], B[j1 - 1]) >= kSure) --i1, --j1, ++tail;
		const int64_t n = i1 - i0, m = j1 - j0;
		if (n && m) {
			if (n == 1 && m == 1) { if (similar(A[i0], B[j0])) out.push_back({ i0, j0 }); }
			else if (n * m <= 1024) exact(A, B, i0, i1, j0, j1, out);
			else {
				std::vector<Pair> anchors;
				if (depth < 8) anchors = wordAnchors(A, B, i0, i1, j0, j1, threads);
				std::erase_if(anchors, [&](const Pair& p) { return !similar(A[p.a], B[p.b]); });
				if (anchors.empty()) {
					for (int64_t q = 0; q < std::min(n, m); ++q) if (similar(A[i0 + q], B[j0 + q])) out.push_back({ i0 + q, j0 + q });
				} else {
					anchors.push_back({ i1, j1 });
					const size_t batches = threads > 1 ? std::min<size_t>(anchors.size(), threads * 16) : 1;
					std::vector<std::vector<Pair>> part(batches);
					parallelFor(threads, batches, [&](size_t t) {
						Pairer mine(ra, rb);
						for (size_t q = anchors.size() * t / batches; q < anchors.size() * (t + 1) / batches; ++q) {
							mine.box(A, B, q ? anchors[q - 1].a + 1 : i0, anchors[q].a, q ? anchors[q - 1].b + 1 : j0, anchors[q].b, part[t], 1, depth + 1);
							if (q + 1 < anchors.size()) part[t].push_back(anchors[q]);
						}
					});
					for (auto& p : part) out.insert(out.end(), p.begin(), p.end());
				}
			}
		}
		for (int64_t q = 0; q < tail; ++q) out.push_back({ i1 + q, j1 + q });
	}
};

// Changed line pairs of every difference, as compared lines in order.
inline std::vector<Pair> pairLines(const Source& a, const Source& b, const Rules& ra, const Rules& rb, const std::vector<Hunk>& hs, const std::vector<Move>& moves, unsigned threads) {
	std::vector<Range> movedA, movedB;
	for (const Move& m : moves) { movedA.push_back({ m.a, m.a + m.len }); movedB.push_back({ m.b, m.b + m.len }); }
	std::sort(movedB.begin(), movedB.end(), [](const Range& x, const Range& y) { return x.from < y.from; });

	struct Job { size_t hunk, posA, posB; };
	std::vector<Job> jobs, big;
	for (size_t q = 0; q < hs.size(); ++q) {
		const Hunk& h = hs[q];
		if (h.a0 == h.a1 || h.b0 == h.b1) continue;
		(h.a1 - h.a0 + h.b1 - h.b0 > 20000 ? big : jobs).push_back({ q, a.lineStart(a.index->lineOf(h.a0)), b.lineStart(b.index->lineOf(h.b0)) });
	}
	struct Text { std::vector<std::string_view> text; std::vector<int64_t> line; };
	auto load = [](const Source& s, size_t pos, int64_t from, int64_t to, const std::vector<Range>& moved, Text& t) {
		t.text.clear(); t.line.clear();
		int64_t fileLine = s.index->lineOf(from), next = from;
		auto m = std::partition_point(moved.begin(), moved.end(), [&](const Range& r) { return r.to <= from; });
		while (next < to) {
			size_t end = pos;
			const void* nl = memchr(s.text + pos, '\n', s.size - pos);
			end = nl ? (const char*)nl - s.text + 1 : s.size;
			if (s.index->splitCR) if (const void* cr = memchr(s.text + pos, '\r', end - pos)) {
				const size_t c = (const char*)cr - s.text + 1;
				if (!(c < s.size && s.text[c] == '\n')) end = c;
			}
			if (s.index->lineOf(next) == fileLine) {
				while (m != moved.end() && m->to <= next) ++m;
				if (m == moved.end() || next < m->from) { t.text.emplace_back(s.text + pos, Rules::contentLength(s.text + pos, end - pos)); t.line.push_back(next); }
				++next;
			}
			pos = end; ++fileLine;
		}
	};
	auto solve = [&](Pairer& pairer, const Job& j, Text& x, Text& y, std::vector<Pair>& out, unsigned inner) {
		const Hunk& h = hs[j.hunk];
		load(a, j.posA, h.a0, h.a1, movedA, x);
		load(b, j.posB, h.b0, h.b1, movedB, y);
		const size_t at = out.size();
		pairer.box(x.text, y.text, 0, (int64_t)x.text.size(), 0, (int64_t)y.text.size(), out, inner);
		for (size_t q = at; q < out.size(); ++q) out[q] = { x.line[out[q].a], y.line[out[q].b] };
	};
	const size_t batches = std::min<size_t>(jobs.size(), threads * 32);
	std::vector<std::vector<Pair>> part(batches + big.size());
	parallelFor(threads, batches, [&](size_t t) {
		Pairer pairer(ra, rb);
		Text x, y;
		for (size_t q = jobs.size() * t / batches; q < jobs.size() * (t + 1) / batches; ++q) solve(pairer, jobs[q], x, y, part[t], 1);
	});
	for (size_t q = 0; q < big.size(); ++q) { Pairer pairer(ra, rb); Text x, y; solve(pairer, big[q], x, y, part[batches + q], threads); }
	std::vector<Pair> all;
	for (auto& p : part) all.insert(all.end(), p.begin(), p.end());
	if (!big.empty()) std::sort(all.begin(), all.end(), [](const Pair& x, const Pair& y) { return x.a < y.a; });
	return all;
}

// Lays the differences out in file lines.
inline std::vector<Segment> layOut(const LineIndex& A, const LineIndex& B, const std::vector<Hunk>& hs, const std::vector<Pair>& pairs) {
	std::vector<Segment> out;
	int64_t x = 0, y = 0; // file lines laid out so far
	auto emit = [&](Kind k, int64_t a1, int64_t b1) {
		if (a1 == x && b1 == y) return;
		if (!out.empty() && out.back().a1 == x && out.back().b1 == y && out.back().kind == k) { out.back().a1 = a1; out.back().b1 = b1; }
		else out.push_back({ x, a1, y, b1, 0, k, false });
		x = a1; y = b1;
	};
	const bool gaps = !A.line.empty() || !B.line.empty();
	// Lines left out before the next compared ones matter only if they differ in number.
	auto reach = [&](int64_t fa, int64_t fb) {
		if (fa - x != fb - y) emit(Kind::Ignored, fa, fb);
		else x = fa, y = fb;
	};
	auto same = [&](int64_t i, int64_t e, int64_t j) {
		if (!gaps) { x += e - i; y += e - i; return; }
		for (; i < e; ++i, ++j) { reach(A.lineOf(i), B.lineOf(j)); ++x; ++y; }
	};
	int64_t i = 0, j = 0;
	auto p = pairs.begin();
	for (const Hunk& h : hs) {
		same(i, h.a0, j);
		i = h.a0; j = h.b0;
		reach(h.a0 < h.a1 ? A.lineOf(h.a0) : x, h.b0 < h.b1 ? B.lineOf(h.b0) : y);
		auto differ = [&](int64_t a1, int64_t b1) { // lines i..a1 and j..b1 stand alone
			if (i < a1 || j < b1) emit(Kind::Different, i < a1 ? A.lineOf(a1 - 1) + 1 : x, j < b1 ? B.lineOf(b1 - 1) + 1 : y);
			i = a1; j = b1;
		};
		for (; p != pairs.end() && p->a < h.a1; ++p) {
			differ(p->a, p->b);
			const int64_t fa = A.lineOf(i), fb = B.lineOf(j);
			reach(fa, fb);
			emit(Kind::Changed, fa + 1, fb + 1);
			++i; ++j;
		}
		differ(h.a1, h.b1);
	}
	same(i, A.count, j);
	if (gaps) reach(A.lines, B.lines);
	for (size_t q = 0; q < out.size(); ++q) {
		const Segment* prev = q ? &out[q - 1] : nullptr;
		out[q].starts = out[q].kind != Kind::Ignored && !(prev && prev->kind != Kind::Ignored && prev->a1 == out[q].a0 && prev->b1 == out[q].b0);
	}
	return out;
}

struct Mark { int64_t from, to; bool moved; }; // bytes within the line

// The same for lines too long to look at closely: everything between their common start and end.
inline void endsApart(std::string_view a, std::string_view b, std::vector<Mark>& ma, std::vector<Mark>& mb) {
	const size_t n = std::min(a.size(), b.size());
	size_t p = 0, q = 0;
	while (p < n && a[p] == b[p]) ++p;
	while (q < n - p && a[a.size() - 1 - q] == b[b.size() - 1 - q]) ++q;
	auto inside = [](std::string_view s, size_t at) { return at < s.size() && ((unsigned char)s[at] & 0xC0) == 0x80; }; // within a UTF-8 character
	while (p && (inside(a, p) || inside(b, p))) --p;
	while (q && inside(a, a.size() - q)) --q;
	if (p + q < a.size()) ma.push_back({ (int64_t)p, (int64_t)(a.size() - q), false });
	if (p + q < b.size()) mb.push_back({ (int64_t)p, (int64_t)(b.size() - q), false });
}

// The parts of two paired lines that differ.
inline void lineDifferences(const Rules& ra, const Rules& rb, std::string_view la, std::string_view lb, std::vector<Mark>& ma, std::vector<Mark>& mb) {
	const Options& o = ra.o;
	Words a, b;
	a.set(ra, la); b.set(rb, lb);
	auto charHunks = [&](int64_t a0, int64_t a1, int64_t b0, int64_t b1) {
		std::vector<uint64_t> x, y;
		for (int64_t q = a0; q < a1; ++q) x.push_back(a.units[q].ch);
		for (int64_t q = b0; q < b1; ++q) y.push_back(b.units[q].ch);
		auto hs = Differ(x.data(), a1 - a0, y.data(), b1 - b0).run();
		for (Hunk& h : hs) h.a0 += a0, h.a1 += a0, h.b0 += b0, h.b1 += b0;
		return hs;
	};
	auto unitBytes = [](const Words& w, int64_t from, int64_t to, bool moved) { return Mark{ w.units[from].pos, w.units[to - 1].pos + w.units[to - 1].len, moved }; };
	// Pieces of the same content that occur once among the differences of each side have moved within the line.
	auto movedParts = [&](const std::vector<Hunk>& hs, auto hashA, auto hashB, std::vector<char>& movedA, std::vector<char>& movedB) {
		movedA.assign(hs.size(), 0); movedB.assign(hs.size(), 0);
		if (!o.detectSubLineMoves || hs.size() > 2000) return;
		struct Key { uint64_t h; int64_t len; size_t at; bool b; };
		std::vector<Key> keys;
		for (size_t q = 0; q < hs.size(); ++q) {
			auto add = [&](int64_t from, int64_t to, auto hash, bool side) {
				if (from == to) return;
				uint64_t h = 1;
				for (int64_t p = from; p < to; ++p) h = mulFold(h ^ hash(p), 0x9E3779B97F4A7C15ull) + 1;
				keys.push_back({ h, to - from, q, side });
			};
			add(hs[q].a0, hs[q].a1, hashA, false); add(hs[q].b0, hs[q].b1, hashB, true);
		}
		std::sort(keys.begin(), keys.end(), [](const Key& s, const Key& t) { return s.h != t.h ? s.h < t.h : s.b < t.b; });
		for (size_t q = 0; q < keys.size();) {
			size_t e = q + 1;
			while (e < keys.size() && keys[e].h == keys[q].h) ++e;
			if (e - q == 2 && !keys[q].b && keys[q + 1].b) movedA[keys[q].at] = movedB[keys[q + 1].at] = 1;
			q = e;
		}
	};
	std::vector<char> movedA, movedB;
	if (o.detectChars && o.ignoreAllSpaces) {
		const auto hs = charHunks(0, (int64_t)a.units.size(), 0, (int64_t)b.units.size());
		movedParts(hs, [&](int64_t p) { return a.units[p].ch; }, [&](int64_t p) { return b.units[p].ch; }, movedA, movedB);
		for (size_t q = 0; q < hs.size(); ++q) {
			if (hs[q].a1 > hs[q].a0) ma.push_back(unitBytes(a, hs[q].a0, hs[q].a1, movedA[q]));
			if (hs[q].b1 > hs[q].b0) mb.push_back(unitBytes(b, hs[q].b0, hs[q].b1, movedB[q]));
		}
		return;
	}
	auto hs = Differ(a.hash.data(), (int64_t)a.hash.size(), b.hash.data(), (int64_t)b.hash.size()).run();
	joinUp(hs, a.hash.data(), b.hash.data());
	slideDown(hs, a.hash.data(), (int64_t)a.hash.size(), b.hash.data(), (int64_t)b.hash.size());
	movedParts(hs, [&](int64_t p) { return a.hash[p]; }, [&](int64_t p) { return b.hash[p]; }, movedA, movedB);
	for (size_t q = 0; q < hs.size(); ++q) {
		const Hunk& h = hs[q];
		const int64_t a0 = h.a1 > h.a0 ? a.tokens[h.a0].u0 : 0, a1 = h.a1 > h.a0 ? a.tokens[h.a1 - 1].u1 : 0;
		const int64_t b0 = h.b1 > h.b0 ? b.tokens[h.b0].u0 : 0, b1 = h.b1 > h.b0 ? b.tokens[h.b1 - 1].u1 : 0;
		if (a0 == a1 || b0 == b1 || movedA[q] || movedB[q]) {
			if (a0 < a1) ma.push_back(unitBytes(a, a0, a1, movedA[q]));
			if (b0 < b1) mb.push_back(unitBytes(b, b0, b1, movedB[q]));
			continue;
		}
		if (o.detectChars) {
			const auto cs = charHunks(a0, a1, b0, b1);
			int64_t same = a1 - a0 + b1 - b0;
			for (const Hunk& c : cs) same -= c.a1 - c.a0 + c.b1 - c.b0;
			if (same * 100 / (a1 - a0 + b1 - b0) + 1 > 75) { // only if the words are nearly the same
				for (const Hunk& c : cs) {
					if (c.a1 > c.a0) ma.push_back(unitBytes(a, c.a0, c.a1, false));
					if (c.b1 > c.b0) mb.push_back(unitBytes(b, c.b0, c.b1, false));
				}
				continue;
			}
		}
		// Punctuation and spaces that match at either end are not part of the difference.
		int64_t s = 0, e = 0;
		const int64_t n = std::min(a1 - a0, b1 - b0);
		auto plain = [](const Unit& x, const Unit& y) { return x.ch == y.ch && x.type != CharType::Word; };
		while (s < n && plain(a.units[a0 + s], b.units[b0 + s])) ++s;
		while (e < n - s && plain(a.units[a1 - 1 - e], b.units[b1 - 1 - e])) ++e;
		if (a0 + s < a1 - e) ma.push_back(unitBytes(a, a0 + s, a1 - e, false));
		if (b0 + s < b1 - e) mb.push_back(unitBytes(b, b0 + s, b1 - e, false));
	}
}

}
