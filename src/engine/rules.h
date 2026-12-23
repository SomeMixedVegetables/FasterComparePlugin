// Compare options, and how they change what counts as the same text.
#pragma once
#include <atomic>
#define NOMINMAX
#include <windows.h>
#include <memory>
#include <string>
#include <string_view>
#include <boost/regex.hpp>
#include "fastdiff.h"

namespace fastdiff {

struct Options {
	bool detectMoves = true, detectSubBlock = true, detectSubLineMoves = true, detectChars = false;
	bool ignoreFolded = false, ignoreHidden = false, ignoreEmpty = false, ignoreCase = false, ignoreEOL = false;
	bool ignoreChangedSpaces = false, ignoreAllSpaces = false;
	bool regexOn = false, regexCompareMatches = false, regexUnmatchedToo = false, regexHighlight = false;
	std::wstring regex;
	int similarity = 20; // percent of text two lines must share to be shown as one changed line
	bool neverMarkIgnored = false, bookmarkSync = false, autoRecompare = false, navBar = true;
};

enum class CharType : uint8_t { Space, Word, Other };

// One character that takes part in the comparison.
struct Unit { uint32_t ch; int32_t pos; uint8_t len; CharType type; bool joint; }; // joint: text before it was left out

struct Range { int64_t from, to; };

// Lower case and character class of every BMP character, as Windows defines them.
struct CharTables {
	std::vector<wchar_t> lower = std::vector<wchar_t>(65536);
	std::vector<CharType> type = std::vector<CharType>(65536);
	CharTables() {
		for (unsigned c = 0; c < 65536; ++c) {
			lower[c] = (wchar_t)(UINT_PTR)CharLowerW((LPWSTR)(UINT_PTR)c);
			type[c] = c == ' ' || c == '\t' ? CharType::Space : IsCharAlphaNumericW((wchar_t)c) || c == '_' ? CharType::Word : CharType::Other;
		}
	}
	static const CharTables& get() { static const CharTables t; return t; }
};

class Rules {
	const CharTables& tables = CharTables::get();
	unsigned codepage;
	wchar_t wide[256] {}; // single-byte code pages
	bool lead[256] {};
	bool pattern = false;
	bool narrow = false; // the pattern also works on plain bytes, which is many times faster for lines of plain ASCII
	uint64_t id = 0;

	// Matching keeps updating counters inside the pattern, so threads sharing one would slow each other to a crawl.
	struct Patterns { uint64_t id = 0; boost::wregex wide; boost::regex narrow; };
	auto flags() const { return boost::regex::perl | boost::regex::optimize | (o.ignoreCase ? boost::regex::icase : boost::regex::perl); }
	const Patterns& mine() const {
		thread_local Patterns p;
		if (p.id != id) {
			p.wide.assign(o.regex, flags());
			if (narrow) p.narrow.assign(ascii(), flags());
			p.id = id;
		}
		return p;
	}
	std::string ascii() const { std::string s; for (wchar_t c : o.regex) s += (char)c; return s; }

	void decode(const char* s, size_t n, std::vector<Unit>& out) const {
		const auto* p = (const unsigned char*)s;
		for (size_t i = 0; i < n;) {
			uint32_t c = p[i];
			int len = 1;
			if (c >= 0x80) {
				if (codepage == CP_UTF8) {
					const int want = c >= 0xF0 && c < 0xF8 ? 4 : c >= 0xE0 ? 3 : c >= 0xC0 ? 2 : 1;
					uint32_t v = want == 4 ? c & 7 : want == 3 ? c & 15 : c & 31;
					bool ok = want > 1 && c < 0xF8 && i + want <= n;
					for (int q = 1; ok && q < want; ++q) { ok = (p[i + q] & 0xC0) == 0x80; v = v << 6 | (p[i + q] & 63); }
					if (ok) { c = v; len = want; } else c += 0x110000; // not valid text: only equal to the same byte
				} else if (lead[c] && i + 1 < n) {
					wchar_t w = 0;
					len = 2;
					c = MultiByteToWideChar(codepage, 0, s + i, 2, &w, 1) == 1 ? w : 0x110000 + c * 256 + p[i + 1];
				} else c = wide[c];
			}
			const CharType type = c < 65536 ? tables.type[c] : CharType::Other;
			if (o.ignoreCase && c < 65536) c = tables.lower[c];
			out.push_back({ c, (int32_t)i, (uint8_t)len, type, false });
			i += len;
		}
	}

	// Matches of the pattern as ranges of units.
	void matches(const char* s, size_t n, const std::vector<Unit>& units, std::vector<Range>& out) const {
		out.clear();
		if (narrow && std::all_of(s, s + n, [](char c) { return (unsigned char)c < 0x80; })) { // one unit per byte
			// What boost::cregex_iterator does, without its allocations on every line.
			thread_local boost::cmatch m;
			const boost::regex& pattern = mine().narrow;
			const char* at = s;
			for (auto f = boost::regex_constants::match_default; boost::regex_search(at, s + n, m, pattern, f, s);) {
				const int64_t from = m[0].first - s, to = m[0].second - s;
				if (to > from || out.empty()) out.push_back({ from, to });
				at = m[0].second;
				f = to > from ? boost::regex_constants::match_default : boost::regex_constants::match_not_initial_null;
			}
			return;
		}
		std::wstring w;
		std::vector<int> unitAt;
		w.reserve(n); unitAt.reserve(n + 1);
		for (size_t q = 0; q < units.size(); ++q) {
			uint32_t c = units[q].ch;
			if (o.ignoreCase && units[q].len == 1 && (unsigned char)s[units[q].pos] < 0x80) c = (unsigned char)s[units[q].pos]; // as typed; the pattern ignores case itself
			if (c >= 0x110000) c = 0xFFFD;
			if (c >= 0x10000) { w += (wchar_t)(0xD800 + ((c - 0x10000) >> 10)); unitAt.push_back((int)q); c = 0xDC00 + ((c - 0x10000) & 0x3FF); }
			w += (wchar_t)c; unitAt.push_back((int)q);
		}
		unitAt.push_back((int)units.size());
		for (boost::wsregex_iterator it(w.begin(), w.end(), mine().wide), end; it != end; ++it)
			if (it->length()) out.push_back({ unitAt[it->position()], unitAt[it->position() + it->length()] });
			else if (out.empty()) out.push_back({ unitAt[it->position()], unitAt[it->position()] }); // matched, but nothing
	}

public:
	const Options o;

	// Throws boost::regex_error if the pattern is wrong.
	Rules(const Options& options, unsigned cp) : codepage(cp ? cp : GetACP()), o(options) {
		if (codepage != CP_UTF8) for (int c = 0; c < 256; ++c) {
			const char b = (char)c;
			lead[c] = IsDBCSLeadByteEx(codepage, (BYTE)c) != 0;
			if (lead[c] || MultiByteToWideChar(codepage, 0, &b, 1, &wide[c], 1) != 1) wide[c] = (wchar_t)c;
		}
		if (o.regexOn && !o.regex.empty()) {
			boost::wregex check(o.regex, flags());
			pattern = true;
			static std::atomic<uint64_t> ids { 0 };
			id = ++ids;
			if (std::all_of(o.regex.begin(), o.regex.end(), [](wchar_t c) { return c < 0x80; })) try {
				boost::regex checkNarrow(ascii(), flags());
				narrow = true;
			} catch (const std::exception&) {} // names a character that only the wide form knows
		}
	}

	bool usesRegex() const { return pattern; }
	// True if lines are the same only when every byte is.
	bool raw() const { return !o.ignoreCase && !o.ignoreEOL && !o.ignoreEmpty && !o.ignoreChangedSpaces && !o.ignoreAllSpaces && !pattern; }
	bool contentRaw() const { return !o.ignoreCase && !o.ignoreChangedSpaces && !o.ignoreAllSpaces && !pattern; }

	static size_t contentLength(const char* p, size_t n) {
		if (n && p[n - 1] == '\n') --n;
		if (n && p[n - 1] == '\r') --n;
		return n;
	}

	// The characters of a line (without its ending) that are compared. Returns false if the pattern leaves the line out.
	bool units(const char* p, size_t n, std::vector<Unit>& u) const {
		u.clear();
		decode(p, n, u);
		if (pattern) {
			thread_local std::vector<Range> m;
			thread_local std::vector<Unit> kept;
			matches(p, n, u, m);
			if (o.regexCompareMatches && m.empty()) return o.regexUnmatchedToo && finish(u);
			kept.clear();
			auto take = [&](int64_t from, int64_t to) {
				for (int64_t q = from; q < to; ++q) { kept.push_back(u[q]); if (q == from) kept.back().joint = true; }
			};
			int64_t at = 0;
			for (const Range& r : m) {
				if (o.regexCompareMatches) take(r.from, r.to); else take(at, r.from);
				at = r.to;
			}
			if (!o.regexCompareMatches) take(at, (int64_t)u.size());
			const bool had = !u.empty();
			u.swap(kept);
			finish(u);
			return !had || !u.empty();
		}
		return finish(u);
	}

	// Byte ranges of a line that the pattern leaves out.
	std::vector<Range> ignored(const char* p, size_t n) const {
		std::vector<Range> out;
		if (!pattern) return out;
		std::vector<Unit> u;
		decode(p, n, u);
		std::vector<Range> m;
		matches(p, n, u, m);
		if (o.regexCompareMatches && m.empty() && o.regexUnmatchedToo) return out;
		auto byteAt = [&](int64_t q) { return q < (int64_t)u.size() ? (int64_t)u[q].pos : (int64_t)n; };
		auto add = [&](int64_t from, int64_t to) { if (from < to) out.push_back({ byteAt(from), byteAt(to) }); };
		int64_t at = 0;
		for (const Range& r : m) { if (o.regexCompareMatches) add(at, r.from); else add(r.from, r.to); at = r.to; }
		if (o.regexCompareMatches) add(at, (int64_t)u.size());
		return out;
	}

private:
	bool finish(std::vector<Unit>& u) const {
		auto space = [](const Unit& x) { return x.type == CharType::Space; };
		if (o.ignoreAllSpaces) {
			bool gap = false;
			size_t k = 0;
			for (const Unit& x : u) if (space(x)) gap = true; else { u[k] = x; u[k++].joint |= gap; gap = false; }
			u.resize(k);
		} else if (o.ignoreChangedSpaces) {
			size_t b = 0, e = u.size(), k = 0;
			while (b < e && space(u[b])) ++b;
			while (e > b && space(u[e - 1])) --e;
			for (size_t q = b; q < e; ++q) {
				if (space(u[q]) && k && space(u[k - 1]) && !u[q].joint) { u[k - 1].len = (uint8_t)std::min(255, u[q].pos + u[q].len - u[k - 1].pos); continue; }
				u[k] = u[q];
				if (space(u[k])) u[k].ch = ' ';
				++k;
			}
			u.resize(k);
		}
		return true;
	}
};

inline uint64_t withEnding(uint64_t h, const char* p, size_t content, size_t n) {
	return content == n ? h : mulFold(h ^ (n - content == 2 ? 0x2545F4914F6CDD1Dull : p[content] == '\n' ? 0xD6E8FEB86659FD93ull : 0xA0761D6478BD642Full), 0xE7037ED1A0B428DBull);
}

// Hashes lines so that equal hashes mean "the same under these rules".
struct RuleLine {
	static constexpr bool drops = true;
	const Rules* rules;
	mutable std::string text;
	mutable std::vector<Unit> u;

	bool operator()(const char* p, size_t n, uint64_t& h) const {
		const Options& o = rules->o;
		const size_t len = Rules::contentLength(p, n);
		bool empty = len == 0;
		if (rules->contentRaw()) h = hashBytes(p, len);
		else {
			text.clear();
			bool ascii = !rules->usesRegex();
			for (size_t i = 0; ascii && i < len; ++i) ascii = (unsigned char)p[i] < 0x80;
			if (ascii) {
				size_t b = 0, e = len;
				auto space = [](char c) { return c == ' ' || c == '\t'; };
				if (o.ignoreChangedSpaces) { while (b < e && space(p[b])) ++b; while (e > b && space(p[e - 1])) --e; }
				for (; b < e; ++b) {
					char c = p[b];
					if (space(c)) {
						if (o.ignoreAllSpaces) continue;
						if (o.ignoreChangedSpaces) { if (space(p[b - 1])) continue; c = ' '; }
					} else if (o.ignoreCase && c >= 'A' && c <= 'Z') c |= 32;
					text += c;
				}
			} else {
				if (!rules->units(p, len, u)) return false;
				for (const Unit& x : u) {
					const uint32_t c = x.ch;
					if (c < 0x80) text += (char)c;
					else if (c < 0x800) { text += (char)(0xC0 | c >> 6); text += (char)(0x80 | (c & 63)); }
					else { text += (char)(0xE0 | (c >> 12 & 15)); text += (char)(0x80 | (c >> 6 & 63)); text += (char)(0x80 | (c & 63)); if (c >= 0x10000) text += (char)(0xF0 | (c >> 16 & 15)), text += (char)(c >> 20); }
				}
			}
			h = hashBytes(text.data(), text.size());
			empty = text.empty();
		}
		if (empty && (o.ignoreEmpty || (rules->usesRegex() && o.regexCompareMatches && !o.regexUnmatchedToo))) return false;
		if (!o.ignoreEOL) h = withEnding(h, p, len, n);
		return true;
	}
};

struct Token { int32_t u0, u1; CharType type; };

// A line split into words, runs of spaces and runs of other characters.
struct Words {
	std::vector<Unit> units;
	std::vector<Token> tokens;
	std::vector<uint64_t> hash;
	int64_t total = 0; // characters

	void set(const Rules& rules, std::string_view line) {
		tokens.clear(); hash.clear(); total = 0;
		if (!rules.units(line.data(), line.size(), units)) { units.clear(); return; }
		for (int32_t i = 0; i < (int32_t)units.size();) {
			int32_t j = i;
			uint64_t h = 0x9E3779B97F4A7C15ull;
			do h = mulFold(h ^ units[j].ch, 0xE7037ED1A0B428DBull) + 1; while (++j < (int32_t)units.size() && units[j].type == units[i].type && !units[j].joint);
			tokens.push_back({ i, j, units[i].type }); hash.push_back(h);
			total += j - i;
			i = j;
		}
	}
	int64_t size(int64_t from, int64_t to) const { return from < to ? tokens[to - 1].u1 - tokens[from].u0 : 0; }
	Range bytes(int64_t from, int64_t to) const { return { units[tokens[from].u0].pos, units[tokens[to - 1].u1 - 1].pos + units[tokens[to - 1].u1 - 1].len }; }
};

}
