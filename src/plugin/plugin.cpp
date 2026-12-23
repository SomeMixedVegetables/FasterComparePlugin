// FasterCompare - Notepad++ plugin: side-by-side compare of two open files, built for very large files.
#define NOMINMAX
#include <windows.h>
#include <windowsx.h>
#include <uxtheme.h>
#include <algorithm>
#include <cstdlib>
#include <future>
#include <string>
#include <string_view>
#include <unordered_set>
#include <vector>
#include "PluginInterface.h"
#include "Docking.h"
#include "menuCmdID.h"
#include "resource.h"
#include "../engine/results.h"

#ifdef FASTCMP_BENCH
#include "../../bench/BenchTimers.h"
#define BENCH(x) bench::x
#else
#define BENCH(x) ((void)0)
#endif

using namespace fastdiff;

extern "C" __declspec(dllexport) void beNotified(SCNotification* n);

namespace {

constexpr wchar_t kName[] = L"FasterCompare";
constexpr int DMN_CLOSE = 1050 + 1; // from Notepad++'s dockingResource.h
NppData npp;
HINSTANCE module;
bool ready = false; // Notepad++ has started

struct View {
	HWND hwnd = nullptr;
	SciFnDirect fn = nullptr;
	sptr_t ptr = 0;
	int blankStyle = 0;
	sptr_t operator()(unsigned msg, uptr_t w = 0, sptr_t l = 0) const { return fn(ptr, msg, w, l); }
	void init(HWND h) {
		hwnd = h;
		fn = (SciFnDirect)SendMessageW(h, SCI_GETDIRECTFUNCTION, 0, 0);
		ptr = SendMessageW(h, SCI_GETDIRECTPOINTER, 0, 0);
	}
} view[2];

int markAdded = -1, markRemoved = -1, markChanged = -1, markMoved = -1;
int indicInline = -1, indicMoved = -1, indicIgnored = -1;
uptr_t firstBuffer = 0;

// Rows that should be blank on one side but are not in the editor: Scintilla cannot pad above line 0, and stores the
// height of a padding block in 16 bits. While the other side scrolls through them, this side stays at row `at`.
struct Gap { int64_t at, rows; };

// Side 0 is the old file (A), side 1 the new file (B).
struct Compared {
	bool active = false;
	int viewOf[2] {};
	sptr_t doc[2] {};
	uptr_t buffer[2] {};
	sptr_t wrap[2] {}, frame[2] {}, top[2] {}, xoff[2] {};
	std::vector<Gap> gaps[2];
	std::vector<Segment> segments;
	int64_t rows = 0;                      // of the whole comparison, blank ones included
	std::vector<MovedLines> moved[2];
	std::vector<Range> invisible[2];       // folded or hidden lines that are being ignored
	std::vector<int64_t> compared[2];      // lines that took part, if some did not and that matters for colouring
	std::shared_ptr<const Rules> rules[2];
	std::unordered_set<uint64_t> marked[2], inlineDone; // keyed by segment and offset, so they survive edits elsewhere
	std::unordered_set<int64_t> ignoresDone[2];
	int64_t length[2] {};                  // of the texts, following every edit we are told about
	int64_t height[2] {};                  // rows each view had when the comparison was laid out
	int64_t padded[2] { -1, -1 };          // a line with blank rows below it
	bool edited = false;                   // lines were added or removed since the navigation bar was drawn
	bool stale = false;                    // the text changed behind our back, so nothing here can be trusted
	const View& v(int side) const { return view[viewOf[side]]; }
	// Common rows count every blank row, so matching lines have the same common row on both sides.
	int64_t toCommon(int side, int64_t row) const {
		int64_t r = row;
		for (const Gap& g : gaps[side]) if (g.at <= row) r += g.rows;
		return r;
	}
	int64_t fromCommon(int side, int64_t common, bool* missing = nullptr) const {
		int64_t skipped = 0;
		for (const Gap& g : gaps[side]) {
			if (common < g.at + skipped) break;
			if (common < g.at + skipped + g.rows) { if (missing) *missing = true; return g.at; }
			skipped += g.rows;
		}
		return common - skipped;
	}
	bool present() const { return active && v(0)(SCI_GETDOCPOINTER) == doc[0] && v(1)(SCI_GETDOCPOINTER) == doc[1]; }
	bool shown() const { return present() && !stale; }
	// Folding, wrapping or editing after the comparison: rows no longer match up by number, only by line.
	bool loose() const { for (int s = 0; s < 2; ++s) if (v(s)(SCI_VISIBLEFROMDOCLINE, v(s)(SCI_GETLINECOUNT)) != height[s]) return true; return false; }
} cmp;

LRESULT nppCall(UINT m, WPARAM w = 0, LPARAM l = 0) { return SendMessageW(npp._nppHandle, m, w, l); }
#ifdef FASTCMP_BENCH
bool dumping = false; // no dialogs while a test tool is driving
#else
constexpr bool dumping = false;
#endif
void say(const wchar_t* text) { if (dumping) return; MessageBoxW(npp._nppHandle, text, kName, MB_OK | MB_ICONINFORMATION); }

// Lines from..to-1 of a side that are on display.
int64_t rowsOf(int side, int64_t from, int64_t to) {
	int64_t n = to - from;
	const auto& hidden = cmp.invisible[side];
	if (hidden.empty()) return n;
	for (auto r = std::partition_point(hidden.begin(), hidden.end(), [&](const Range& x) { return x.to <= from; }); r != hidden.end() && r->from < to; ++r)
		n -= std::min(r->to, to) - std::max(r->from, from);
	return n;
}
int64_t commonRows() { return cmp.rows; }
void countRows() { // where each segment starts on display
	int64_t x = 0, row = 0;
	for (Segment& g : cmp.segments) {
		row += rowsOf(0, x, g.a0);
		g.row = row;
		row += std::max(rowsOf(0, g.a0, g.a1), rowsOf(1, g.b0, g.b1));
		x = g.a1;
	}
	cmp.rows = row + rowsOf(0, x, cmp.v(0)(SCI_GETLINECOUNT));
}
// The segment that holds a line, or else the last one before it (null if there is none).
const Segment* segmentAt(int side, int64_t line) {
	auto g = std::partition_point(cmp.segments.begin(), cmp.segments.end(), [&](const Segment& x) { return x.from(side) <= line; });
	return g == cmp.segments.begin() ? nullptr : &*(g - 1);
}
int64_t rowOfLine(int side, int64_t line) {
	const Segment* g = segmentAt(side, line);
	if (!g) return line;
	return line < g->to(side) ? g->row + line - g->from(side) : g->row + std::max(g->size(0), g->size(1)) + line - g->to(side);
}
int64_t lineOfRow(int side, int64_t row) {
	auto g = std::partition_point(cmp.segments.begin(), cmp.segments.end(), [&](const Segment& x) { return x.row <= row; });
	if (g == cmp.segments.begin()) return row;
	--g;
	const int64_t o = row - g->row, tall = std::max(g->size(0), g->size(1));
	return o < tall ? std::max<int64_t>(0, std::min(g->from(side) + o, g->to(side) - (g->size(side) > 0))) : g->to(side) + o - tall;
}
int64_t topRow() { // a side standing still at a gap reports the end of it, so the lower one is right
	if (cmp.loose()) return rowOfLine(0, cmp.v(0)(SCI_DOCLINEFROMVISIBLE, cmp.v(0)(SCI_GETFIRSTVISIBLELINE)));
	return std::min(cmp.toCommon(0, cmp.v(0)(SCI_GETFIRSTVISIBLELINE)), cmp.toCommon(1, cmp.v(1)(SCI_GETFIRSTVISIBLELINE)));
}

constexpr int kNavBarCommand = 10, kBookmarkCommand = 8, kAutoCommand = 9; // positions in the menu below
void checkMenu();
void navBarClosed();

#include "settings.h"
#include "navbar.h"

// Suspends painting and change notifications (which every plugin would otherwise receive) for bulk updates.
class Quiet {
	const View& v; const bool paint; sptr_t mask;
public:
	Quiet(const View& view, bool stopPaint) : v(view), paint(stopPaint), mask(view(SCI_GETMODEVENTMASK)) {
		v(SCI_SETMODEVENTMASK, 0);
		if (paint) SendMessageW(v.hwnd, WM_SETREDRAW, FALSE, 0);
	}
	~Quiet() {
		v(SCI_SETMODEVENTMASK, (uptr_t)mask);
		if (paint) { SendMessageW(v.hwnd, WM_SETREDRAW, TRUE, 0); RedrawWindow(v.hwnd, nullptr, nullptr, RDW_INVALIDATE | RDW_FRAME); }
	}
};

int viewOfBuffer(uptr_t id) { const LRESULT p = nppCall(NPPM_GETPOSFROMBUFFERID, id, 0); return p < 0 ? -1 : (int)((p >> 30) & 1); }
void activate(uptr_t id) {
	const LRESULT p = nppCall(NPPM_GETPOSFROMBUFFERID, id, 0);
	if (p >= 0) nppCall(NPPM_ACTIVATEDOC, (p >> 30) & 1, p & 0x3FFFFFFF);
}

void setupStyles() {
	const bool dark = nppCall(NPPM_ISDARKMODEENABLED) != 0;
	for (View& v : view) {
		if (!v.blankStyle) v.blankStyle = (int)v(SCI_ALLOCATEEXTENDEDSTYLES, 1);
		v(SCI_ANNOTATIONSETSTYLEOFFSET, v.blankStyle);
		v(SCI_STYLESETEOLFILLED, v.blankStyle, 1);
		v(SCI_STYLESETBACK, v.blankStyle, dark ? RGB(58, 58, 58) : RGB(230, 230, 230));
		const std::pair<int, COLORREF> marks[] = {
			{ markAdded, dark ? RGB(20, 75, 30) : RGB(205, 255, 205) },
			{ markRemoved, dark ? RGB(95, 30, 30) : RGB(255, 210, 210) },
			{ markChanged, dark ? RGB(80, 75, 20) : RGB(255, 245, 190) },
			{ markMoved, dark ? RGB(28, 60, 100) : RGB(205, 228, 255) } };
		for (auto [m, color] : marks) { v(SCI_MARKERDEFINE, m, SC_MARK_BACKGROUND); v(SCI_MARKERSETBACK, m, color); }
		const std::pair<int, COLORREF> indicators[] = {
			{ indicInline, dark ? RGB(255, 170, 40) : RGB(255, 130, 0) },
			{ indicMoved, dark ? RGB(90, 160, 255) : RGB(50, 120, 240) },
			{ indicIgnored, RGB(140, 140, 140) } };
		for (auto [i, color] : indicators) {
			v(SCI_INDICSETSTYLE, i, INDIC_FULLBOX);
			v(SCI_INDICSETFORE, i, color);
			v(SCI_INDICSETALPHA, i, 110);
			v(SCI_INDICSETOUTLINEALPHA, i, 110);
			v(SCI_INDICSETUNDER, i, 1);
		}
	}
}

void clearCompare(bool keepBar = false) {
	if (!keepBar) navBar.show(false);
	if (!cmp.active) return;
	cmp.active = false;
	for (int s = 0; s < 2; ++s) {
		const View& v = cmp.v(s);
		if (v(SCI_GETDOCPOINTER) != cmp.doc[s]) activate(cmp.buffer[s]);
		if (v(SCI_GETDOCPOINTER) != cmp.doc[s]) continue; // closed meanwhile
		Quiet q(v, true);
		v(SCI_ANNOTATIONCLEARALL);
		for (int m : { markAdded, markRemoved, markChanged, markMoved }) v(SCI_MARKERDELETEALL, m);
		for (int i : { indicInline, indicMoved, indicIgnored }) {
			v(SCI_SETINDICATORCURRENT, i);
			v(SCI_INDICATORCLEARRANGE, 0, v(SCI_GETLENGTH));
		}
		v(SCI_SETWRAPMODE, cmp.wrap[s]);
		v(SCI_SETCARETLINEFRAME, cmp.frame[s]);
	}
	cmp = {};
}

template <class H> void indexView(const View& v, LineIndex& index, const H& hasher) {
	const size_t size = (size_t)v(SCI_GETLENGTH);
	const char* text = (const char*)v(SCI_GETCHARACTERPOINTER); // the document itself, not a copy
	const unsigned threads = std::max(1u, std::thread::hardware_concurrency());
	index.build(text, size, threads, false, false, hasher);
	const bool emptyLast = !size || text[size - 1] == '\n' || text[size - 1] == '\r';
	if (index.lines + emptyLast != v(SCI_GETLINECOUNT)) index.build(text, size, threads, true, false, hasher); // has lone CRs
}

// Puts blank rows below a line. Scintilla shows an annotation of n-1 newlines as n rows.
constexpr int64_t kMaxPad = 32000;
void pad(const View& v, int64_t line, int64_t rows, std::string& blank) {
	blank.assign((size_t)std::min(rows, kMaxPad) - 1, '\n');
	v(SCI_ANNOTATIONSETTEXT, line, (sptr_t)blank.c_str());
}

uint64_t partKey(int64_t segment, int64_t offset) { return (uint64_t)segment << 32 | (uint64_t)offset; }

// Colours the different lines among lines first..last of one side. Done as they come on screen, a part of a segment
// at a time.
void markLines(int side, int64_t first, int64_t last) {
	constexpr int64_t kPart = 1024;
	const View& v = cmp.v(side);
	const auto& ss = cmp.segments;
	const auto& moved = cmp.moved[side];
	const auto& compared = cmp.compared[side];
	for (auto g = std::partition_point(ss.begin(), ss.end(), [&](const Segment& x) { return x.to(side) <= first; }); g != ss.end() && g->from(side) <= last; ++g) {
		if (g->kind == Kind::Ignored) continue;
		const int64_t len = g->size(side);
		for (int64_t p = std::max<int64_t>(0, first - g->from(side)) / kPart; p * kPart < len && g->from(side) + p * kPart <= last; ++p) {
			if (!cmp.marked[side].insert(partKey(g - ss.begin(), p)).second) continue;
			Quiet q(v, false);
			int64_t line = g->from(side) + p * kPart;
			const int64_t end = std::min(g->to(side), line + kPart);
			auto m = std::partition_point(moved.begin(), moved.end(), [&](const MovedLines& x) { return x.to <= line; });
			for (; line < end; ++line) {
				if (!compared.empty() && !std::binary_search(compared.begin(), compared.end(), line)) continue; // ignored: left plain
				while (m != moved.end() && m->to <= line) ++m;
				const bool isMoved = g->kind == Kind::Different && m != moved.end() && m->from <= line;
				v(SCI_MARKERADD, line, g->kind == Kind::Changed ? markChanged : isMoved ? markMoved : side ? markAdded : markRemoved);
			}
		}
	}
}

// Scintilla builds a height table for the whole document when the first line gets a height other than 1, which
// takes about a second for 7 million lines. Changing a fold flag builds the same table without touching the
// window, so it can run on another thread while this one is busy elsewhere.
void prepareHeights(const View& v) {
	const sptr_t was = v(SCI_GETFOLDEXPANDED, 0);
	v(SCI_SETFOLDEXPANDED, 0, !was);
	v(SCI_SETFOLDEXPANDED, 0, was);
}

void alignViews() {
	std::string blank;
	for (int s = 0; s < 2; ++s) cmp.v(s)(SCI_ANNOTATIONSETVISIBLE, ANNOTATION_STANDARD);
	// Neighbouring segments can need padding below the same line, which holds only one block, so add those up.
	Gap due[2] { { -2, 0 }, { -2, 0 } };
	auto flush = [&](int side) {
		const auto [line, rows] = due[side];
		due[side] = { -2, 0 };
		if (!rows) return;
		if (line < 0) { cmp.gaps[side].push_back({ -1, rows }); return; }
		pad(cmp.v(side), line, rows, blank);
		cmp.padded[side] = line;
		if (rows > kMaxPad) cmp.gaps[side].push_back({ line, rows - kMaxPad }); // line for now, row below
	};
	for (size_t q = cmp.segments.size(); q--;) {
		const Segment& g = cmp.segments[q];
		const int64_t extra = rowsOf(1, g.b0, g.b1) - rowsOf(0, g.a0, g.a1);
		if (!extra) continue;
		const int side = extra > 0 ? 0 : 1;
		int64_t line = g.to(side) - 1; // the padding goes below this line
		if (!cmp.invisible[side].empty()) while (line >= 0 && !cmp.v(side)(SCI_GETLINEVISIBLE, line)) --line;
		if (line != due[side].at) { flush(side); due[side].at = line; }
		due[side].rows += std::abs(extra);
	}
	flush(0); flush(1);
	for (int s = 0; s < 2; ++s) {
		std::reverse(cmp.gaps[s].begin(), cmp.gaps[s].end());
		// Halfway down the block, so that only blank rows are on screen while this side stands still.
		for (Gap& g : cmp.gaps[s]) g.at = g.at < 0 ? 0 : cmp.v(s)(SCI_VISIBLEFROMDOCLINE, g.at) + 1 + kMaxPad / 2;
	}
	BENCH(mark("align_views_ms"));
}

void syncFrom(int side) {
	const View &from = cmp.v(side), &to = cmp.v(1 - side);
	const sptr_t top = from(SCI_GETFIRSTVISIBLELINE), x = from(SCI_GETXOFFSET);
	if (top != cmp.top[side]) {
		cmp.top[side] = top;
		if (cmp.loose()) {
			// Match the line at the top with its counterpart, and keep the distance into blank rows below it.
			const int64_t line = from(SCI_DOCLINEFROMVISIBLE, top), below = top - from(SCI_VISIBLEFROMDOCLINE, line);
			const int64_t row = rowOfLine(side, line) + below, other = lineOfRow(1 - side, row);
			to(SCI_SETFIRSTVISIBLELINE, (uptr_t)(to(SCI_VISIBLEFROMDOCLINE, other) + std::max<int64_t>(0, row - rowOfLine(1 - side, other))));
		} else to(SCI_SETFIRSTVISIBLELINE, (uptr_t)cmp.fromCommon(1 - side, cmp.toCommon(side, top)));
		cmp.top[1 - side] = to(SCI_GETFIRSTVISIBLELINE);
	}
	if (x != cmp.xoff[side]) {
		cmp.xoff[side] = x;
		to(SCI_SETXOFFSET, (uptr_t)x);
		cmp.xoff[1 - side] = to(SCI_GETXOFFSET);
	}
}

std::string_view lineText(const View& v, int64_t line) {
	const int64_t s = v(SCI_POSITIONFROMLINE, line), e = v(SCI_GETLINEENDPOSITION, line);
	return e > s ? std::string_view((const char*)v(SCI_GETRANGEPOINTER, s, e - s), (size_t)(e - s)) : std::string_view();
}

// Colours the lines on screen, and within changed lines the parts that differ. Each only once.
void highlightVisible() {
	constexpr size_t kMaxLine = 100000;
	int64_t first[2], last[2];
	for (int s = 0; s < 2; ++s) {
		const View& v = cmp.v(s);
		const sptr_t t = v(SCI_GETFIRSTVISIBLELINE);
		first[s] = v(SCI_DOCLINEFROMVISIBLE, t); last[s] = v(SCI_DOCLINEFROMVISIBLE, t + v(SCI_LINESONSCREEN)) + 1;
		markLines(s, first[s], last[s]);
	}
	const View &a = cmp.v(0), &b = cmp.v(1);
	std::vector<Mark> parts[2];
	auto g = std::partition_point(cmp.segments.begin(), cmp.segments.end(), [&](const Segment& x) { return x.a1 <= first[0]; });
	for (; g != cmp.segments.end() && g->a0 <= last[0]; ++g) {
		if (g->kind != Kind::Changed) continue;
		const int64_t both = std::min(g->a1 - g->a0, g->b1 - g->b0);
		for (int64_t i = std::max<int64_t>(0, first[0] - g->a0); i < both && g->a0 + i <= last[0]; ++i) {
			if (!cmp.inlineDone.insert(partKey(g - cmp.segments.begin(), i)).second) continue;
			const auto ta = lineText(a, g->a0 + i), tb = lineText(b, g->b0 + i);
			for (auto& p : parts) p.clear();
			if (ta.size() > kMaxLine || tb.size() > kMaxLine) endsApart(ta, tb, parts[0], parts[1]);
			else try { lineDifferences(*cmp.rules[0], *cmp.rules[1], ta, tb, parts[0], parts[1]); } catch (const std::exception&) { continue; } // regex gave up
			for (int s = 0; s < 2; ++s) {
				const View& v = cmp.v(s);
				Quiet q(v, false);
				const int64_t start = v(SCI_POSITIONFROMLINE, s ? g->b0 + i : g->a0 + i);
				for (const Mark& m : parts[s]) { v(SCI_SETINDICATORCURRENT, m.moved ? indicMoved : indicInline); v(SCI_INDICATORFILLRANGE, start + m.from, m.to - m.from); }
			}
		}
	}
	if (cmp.rules[0]->usesRegex() && cmp.rules[0]->o.regexHighlight) for (int s = 0; s < 2; ++s) {
		const View& v = cmp.v(s);
		Quiet q(v, false);
		v(SCI_SETINDICATORCURRENT, indicIgnored);
		for (int64_t line = first[s]; line <= std::min<int64_t>(last[s], v(SCI_GETLINECOUNT) - 1); ++line) {
			if (!cmp.ignoresDone[s].insert(line).second) continue;
			const auto text = lineText(v, line);
			if (text.size() > kMaxLine) continue;
			try { for (const Range& r : cmp.rules[s]->ignored(text.data(), text.size())) v(SCI_INDICATORFILLRANGE, v(SCI_POSITIONFROMLINE, line) + r.from, r.to - r.from); }
			catch (const std::exception&) {}
		}
	}
}

// Keeps difference positions right after lines were added or removed by editing.
void shiftLines(int side, int64_t position, int64_t delta) {
	const View& v = cmp.v(side);
	const int64_t line = v(SCI_LINEFROMPOSITION, position), base = line + (v(SCI_POSITIONFROMLINE, line) != position);
	const int64_t row = v(SCI_VISIBLEFROMDOCLINE, line);
	for (Gap& g : cmp.gaps[side]) if (g.at > row) g.at += delta;
	auto shift = [&](int64_t& lo, int64_t& hi) {
		const bool empty = lo == hi;
		if (lo >= base) lo = std::max(base, lo + delta);
		if (empty) hi = lo;
		else if (hi > base) hi = std::max(base, hi + delta);
	};
	for (Segment& g : cmp.segments) side ? shift(g.b0, g.b1) : shift(g.a0, g.a1);
	for (MovedLines& m : cmp.moved[side]) shift(m.from, m.to);
	for (int64_t& l : cmp.compared[side]) if (l >= base) l = std::max(base, l + delta);
	for (Range& r : cmp.invisible[side]) shift(r.from, r.to);
	if (cmp.padded[side] >= base) cmp.padded[side] = std::max(base, cmp.padded[side] + delta);
	cmp.ignoresDone[side].clear();
	cmp.edited = true;
}

void goTo(const Segment& g) {
	const int side = g.b1 > g.b0 ? 1 : 0; // the side that has text to show
	const View& v = cmp.v(side);
	for (int s = 0; s < 2; ++s) cmp.v(s)(SCI_SETEMPTYSELECTION, cmp.v(s)(SCI_POSITIONFROMLINE, g.from(s)));
	v(SCI_SETFIRSTVISIBLELINE, (uptr_t)std::max<sptr_t>(0, v(SCI_VISIBLEFROMDOCLINE, g.from(side)) - v(SCI_LINESONSCREEN) / 3));
	cmp.top[side] = -1;
	syncFrom(side);
	highlightVisible();
}

// Shows a row of the whole comparison in the middle of the screen, with the cursor on it.
void goToRow(int side, int64_t row) {
	const View& v = cmp.v(side);
	if (cmp.loose()) {
		const int64_t line = std::min<int64_t>(lineOfRow(side, row), v(SCI_GETLINECOUNT) - 1);
		v(SCI_SETEMPTYSELECTION, v(SCI_POSITIONFROMLINE, line));
		v(SCI_SETFIRSTVISIBLELINE, (uptr_t)std::max<sptr_t>(0, v(SCI_VISIBLEFROMDOCLINE, line) - v(SCI_LINESONSCREEN) / 2));
		cmp.top[side] = -1;
		syncFrom(side);
		SetFocus(v.hwnd);
		highlightVisible();
		return;
	}
	const int64_t top = std::max<int64_t>(0, row - v(SCI_LINESONSCREEN) / 2);
	for (int s = 0; s < 2; ++s) {
		cmp.v(s)(SCI_SETFIRSTVISIBLELINE, (uptr_t)cmp.fromCommon(s, top));
		cmp.top[s] = cmp.v(s)(SCI_GETFIRSTVISIBLELINE);
	}
	const sptr_t before = v(SCI_GETFIRSTVISIBLELINE);
	v(SCI_SETEMPTYSELECTION, v(SCI_POSITIONFROMLINE, v(SCI_DOCLINEFROMVISIBLE, cmp.fromCommon(side, row))));
	v(SCI_SETFIRSTVISIBLELINE, before);
	SetFocus(v.hwnd);
	highlightVisible();
}

bool step(bool forward) {
	if (!cmp.shown()) return false;
	const int side = nppCall(NPPM_GETCURRENTVIEW) == cmp.viewOf[1] ? 1 : 0;
	const View& v = cmp.v(side);
	const int64_t line = v(SCI_LINEFROMPOSITION, v(SCI_GETCURRENTPOS));
	const auto& ss = cmp.segments;
	if (forward) {
		auto g = std::partition_point(ss.begin(), ss.end(), [&](const Segment& x) { return x.from(side) <= line; });
		while (g != ss.end() && !g->starts) ++g;
		if (g != ss.end()) return goTo(*g), true;
	} else {
		auto g = std::partition_point(ss.begin(), ss.end(), [&](const Segment& x) { return x.from(side) < line; });
		while (g != ss.begin()) if ((--g)->starts) return goTo(*g), true;
	}
	if (!dumping) MessageBeep(MB_OK);
	return false;
}

// Finds the two files and shows them in separate views. Returns false if there is nothing to compare.
bool positionFiles(uptr_t& oldBuf, uptr_t& newBuf) {
	newBuf = (uptr_t)nppCall(NPPM_GETCURRENTBUFFERID);
	if (!firstBuffer && cmp.shown() && (newBuf == cmp.buffer[0] || newBuf == cmp.buffer[1])) { // the same pair again
		oldBuf = cmp.buffer[0]; newBuf = cmp.buffer[1];
		return true;
	}
	const int cur = (int)nppCall(NPPM_GETCURRENTVIEW);
	const bool split = IsWindowVisible(view[0].hwnd) && IsWindowVisible(view[1].hwnd);
	if (firstBuffer && firstBuffer != newBuf && viewOfBuffer(firstBuffer) >= 0) oldBuf = firstBuffer;
	else if (split) oldBuf = (uptr_t)nppCall(NPPM_GETBUFFERIDFROMPOS, nppCall(NPPM_GETCURRENTDOCINDEX, 0, 1 - cur), 1 - cur);
	else { // the previous tab, or the next one from the first tab
		const LRESULT i = nppCall(NPPM_GETCURRENTDOCINDEX, 0, cur), count = nppCall(NPPM_GETNBOPENFILES, 0, cur ? SECOND_VIEW : PRIMARY_VIEW);
		if (count < 2) return false;
		oldBuf = (uptr_t)nppCall(NPPM_GETBUFFERIDFROMPOS, i > 0 ? i - 1 : i + 1, cur);
	}
	if (!oldBuf || oldBuf == newBuf) return false;
	if (viewOfBuffer(oldBuf) == viewOfBuffer(newBuf)) nppCall(NPPM_MENUCOMMAND, 0, IDM_VIEW_GOTO_ANOTHER_VIEW);
	activate(oldBuf);
	activate(newBuf);
	const int vo = viewOfBuffer(oldBuf), vn = viewOfBuffer(newBuf);
	return vo >= 0 && vn >= 0 && vo != vn && view[0](SCI_GETDOCPOINTER) != view[1](SCI_GETDOCPOINTER);
}

// Shows folded and hidden lines, except those being ignored, whose ranges are returned.
std::vector<Range> settleVisibility(const View& v, const Options& o) {
	std::vector<Range> folded, hidden, out;
	if (v(SCI_GETALLLINESVISIBLE)) return out;
	const int64_t lines = v(SCI_GETLINECOUNT);
	if (!o.ignoreFolded && !o.ignoreHidden) {
		v(SCI_FOLDALL, SC_FOLDACTION_EXPAND);
		v(SCI_SHOWLINES, 0, lines - 1);
		return out;
	}
	for (int64_t h = v(SCI_CONTRACTEDFOLDNEXT, 0); h >= 0;) {
		const int64_t end = v(SCI_GETLASTCHILD, h, -1) + 1;
		if (end > h + 1) folded.push_back({ h + 1, end });
		h = std::max(end, h + 1) < lines ? v(SCI_CONTRACTEDFOLDNEXT, std::max(end, h + 1)) : -1;
	}
	auto f = folded.begin();
	for (int64_t l = 0; l < lines; ++l) {
		while (f != folded.end() && f->to <= l) ++f;
		if (f != folded.end() && f->from <= l) { l = f->to - 1; continue; }
		if (v(SCI_GETLINEVISIBLE, l)) continue;
		if (!hidden.empty() && hidden.back().to == l) ++hidden.back().to; else hidden.push_back({ l, l + 1 });
	}
	if (!o.ignoreFolded) {
		for (const Range& r : folded) v(SCI_FOLDCHILDREN, r.from - 1, SC_FOLDACTION_EXPAND);
		for (const Range& r : hidden) v(SCI_HIDELINES, r.from, r.to - 1);
		return hidden;
	}
	if (!o.ignoreHidden) { for (const Range& r : hidden) v(SCI_SHOWLINES, r.from, r.to - 1); return folded; }
	out = folded;
	out.insert(out.end(), hidden.begin(), hidden.end());
	std::sort(out.begin(), out.end(), [](const Range& x, const Range& y) { return x.from < y.from; });
	return out;
}

// Pairs of compared lines the user has tied together with bookmarks: the first with the first, and so on.
std::vector<Pair> syncPoints(const LineIndex& a, const LineIndex& b) {
	std::vector<Pair> out;
	const int mask = 1 << (int)nppCall(NPPM_GETBOOKMARKID);
	auto position = [](const LineIndex& x, int64_t line) { return x.line.empty() ? std::min(line, x.count) : std::lower_bound(x.line.begin(), x.line.end(), line) - x.line.begin(); };
	for (int64_t la = -1, lb = -1;;) {
		la = cmp.v(0)(SCI_MARKERNEXT, la + 1, mask); lb = cmp.v(1)(SCI_MARKERNEXT, lb + 1, mask);
		if (la < 0 || lb < 0) return out;
		out.push_back({ position(a, la), position(b, lb) });
	}
}

// Compares the two positioned files and shows the result. Returns false if nothing differs.
bool runCompare(int64_t& linesA, bool keepPosition) {
	const unsigned threads = std::max(1u, std::thread::hardware_concurrency());
	for (int s = 0; s < 2; ++s) cmp.rules[s] = std::make_shared<Rules>(settings, (unsigned)cmp.v(s)(SCI_GETCODEPAGE));
	const Rules &ra = *cmp.rules[0], &rb = *cmp.rules[1];
	const Options& o = ra.o;

	Quiet qa(cmp.v(0), true), qb(cmp.v(1), true);
	const int64_t oldTop = keepPosition ? cmp.v(0)(SCI_DOCLINEFROMVISIBLE, cmp.v(0)(SCI_GETFIRSTVISIBLELINE)) : 0;
	for (int s = 0; s < 2; ++s) cmp.invisible[s] = settleVisibility(cmp.v(s), o);
	std::future<void> heights[2];
	{
		// Different line counts mean padding is needed, so start preparing for it now. If one file is far shorter,
		// the longer one may well need none.
		const int64_t n0 = cmp.v(0)(SCI_GETLINECOUNT), n1 = cmp.v(1)(SCI_GETLINECOUNT);
		for (int s = 0; s < 2; ++s) {
			const int64_t mine = s ? n1 : n0, other = s ? n0 : n1;
			cmp.v(s)(SCI_GETCHARACTERPOINTER); // moves the text buffer's gap, so do it before any thread starts
			if (mine != other && mine < other * 2) heights[s] = std::async(std::launch::async, prepareHeights, cmp.v(s));
		}
		LineIndex index[2];
		for (int s = 0; s < 2; ++s) {
			if (ra.raw()) indexView(cmp.v(s), index[s], WholeLine{}); else indexView(cmp.v(s), index[s], RuleLine{ cmp.rules[s].get() });
			std::vector<std::pair<int64_t, int64_t>> skip;
			for (const Range& r : cmp.invisible[s]) skip.push_back({ r.from, r.to });
			index[s].drop(skip);
			BENCH(mark(s ? "read_hash_B_ms" : "read_hash_A_ms"));
		}
		const LineIndex &a = index[0], &b = index[1];
		linesA = a.lines;

		std::vector<Hunk> hunks;
		std::vector<Pair> stops;
		if (o.bookmarkSync) stops = syncPoints(a, b);
		stops.push_back({ a.count, b.count });
		Pair at { 0, 0 };
		for (const Pair& p : stops) {
			auto part = Differ(a.hash.get() + at.a, p.a - at.a, b.hash.get() + at.b, p.b - at.b, threads).run();
			slideDown(part, a.hash.get() + at.a, p.a - at.a, b.hash.get() + at.b, p.b - at.b);
			if (stops.size() == 1) hunks = std::move(part);
			else for (const Hunk& h : part) hunks.push_back({ h.a0 + at.a, h.a1 + at.a, h.b0 + at.b, h.b1 + at.b });
			at = p;
		}
		BENCH(mark("line_diff_ms"));

		std::vector<Move> moves;
		if (o.detectMoves) moves = findMoves(a, b, hunks, threads);
		for (const Move& m : moves) {
			const MovedLines x { a.lineOf(m.a), a.lineOf(m.a + m.len - 1) + 1, b.lineOf(m.b) };
			cmp.moved[0].push_back(x);
			cmp.moved[1].push_back({ x.other, b.lineOf(m.b + m.len - 1) + 1, x.from });
		}
		auto& mb = cmp.moved[1];
		std::sort(mb.begin(), mb.end(), [](const MovedLines& x, const MovedLines& y) { return x.from < y.from; });
		BENCH(mark("find_moves_ms"));

		std::vector<Pair> pairs;
		if (o.detectSubBlock) {
			auto source = [&](int s) {
				const View& v = cmp.v(s);
				return Source { (const char*)v(SCI_GETCHARACTERPOINTER), (size_t)v(SCI_GETLENGTH), &index[s], [&v](int64_t l) { return (size_t)v(SCI_POSITIONFROMLINE, l); } };
			};
			pairs = pairLines(source(0), source(1), ra, rb, hunks, moves, threads);
		}
		cmp.segments = layOut(a, b, hunks, pairs);
		if (o.neverMarkIgnored) for (int s = 0; s < 2; ++s) cmp.compared[s] = std::move(index[s].line);
		countRows();
		BENCH(mark("pair_lines_ms"));
	}
	BENCH(mark("engine_cleanup_ms"));
	const bool differs = std::any_of(cmp.segments.begin(), cmp.segments.end(), [](const Segment& g) { return g.kind != Kind::Ignored; });
	bool pads[2] {};
	if (differs) for (const Segment& g : cmp.segments) {
		const int64_t extra = rowsOf(1, g.b0, g.b1) - rowsOf(0, g.a0, g.a1);
		pads[0] |= extra > 0 && g.a1; pads[1] |= extra < 0 && g.b1;
	}
	for (int s = 0; s < 2; ++s) if (pads[s] && !heights[s].valid()) heights[s] = std::async(std::launch::async, prepareHeights, cmp.v(s));
	for (auto& h : heights) if (h.valid()) h.get();
	BENCH(mark("prepare_heights_ms"));
	if (!differs && !keepPosition) return false;
	for (int s = 0; s < 2; ++s) {
		const View& v = cmp.v(s);
		cmp.wrap[s] = v(SCI_GETWRAPMODE);
		cmp.frame[s] = v(SCI_GETCARETLINEFRAME);
		if (!cmp.frame[s]) v(SCI_SETCARETLINEFRAME, 1); // a filled caret line would hide the difference colour
		v(SCI_SETWRAPMODE, SC_WRAP_NONE); // wrapped lines cannot line up
	}
	BENCH(mark("view_setup_ms"));
	alignViews();
	for (int s = 0; s < 2; ++s) {
		cmp.length[s] = cmp.v(s)(SCI_GETLENGTH);
		cmp.height[s] = cmp.v(s)(SCI_VISIBLEFROMDOCLINE, cmp.v(s)(SCI_GETLINECOUNT));
	}
	cmp.active = true;
	if (keepPosition) {
		cmp.v(0)(SCI_SETFIRSTVISIBLELINE, cmp.v(0)(SCI_VISIBLEFROMDOCLINE, oldTop));
		cmp.top[0] = -1;
		syncFrom(0);
		highlightVisible();
	} else goTo(*std::find_if(cmp.segments.begin(), cmp.segments.end(), [](const Segment& g) { return g.starts; }));
	return true;
}

#ifdef FASTCMP_BENCH
// Every matching line must sit on the same display row in both views.
void benchCheck(int64_t na) {
	int64_t bad = 0, checked = 0, i = 0, j = 0;
	auto run = [&](int64_t end) {
		const int64_t len = end - i;
		for (int64_t k : { (int64_t)0, len / 2, len - 1 }) if (k >= 0 && k < len) {
			++checked;
			if (cmp.toCommon(0, cmp.v(0)(SCI_VISIBLEFROMDOCLINE, i + k)) != cmp.toCommon(1, cmp.v(1)(SCI_VISIBLEFROMDOCLINE, j + k))) ++bad;
		}
	};
	int64_t changed = 0, added = 0, removed = 0, moved = 0;
	for (const Segment& g : cmp.segments) {
		run(g.a0);
		i = g.a1; j = g.b1;
		if (g.kind == Kind::Changed) changed += g.size(0);
		if (g.kind == Kind::Different) { removed += g.size(0); added += g.size(1); }
	}
	run(na);
	for (const MovedLines& m : cmp.moved[0]) moved += m.to - m.from;
	bench::value("changed", (double)changed); bench::value("added", (double)(added - moved)); bench::value("removed", (double)(removed - moved)); bench::value("moved", (double)moved);
	bench::value("align_checked", (double)checked); bench::value("align_wrong", (double)bad);
}
#endif

bool sameBytes() {
	const View &a = cmp.v(0), &b = cmp.v(1);
	const sptr_t n = a(SCI_GETLENGTH);
	return n == b(SCI_GETLENGTH) && !memcmp((const void*)a(SCI_GETCHARACTERPOINTER), (const void*)b(SCI_GETCHARACTERPOINTER), (size_t)n);
}

// keepPosition: compare the same pair again after a change, without moving.
void compareFiles(bool keepPosition) {
	uptr_t oldBuf = 0, newBuf = 0;
	if (keepPosition) { oldBuf = cmp.buffer[0]; newBuf = cmp.buffer[1]; }
	else if (!positionFiles(oldBuf, newBuf)) { clearCompare(); say(L"Open two different files to compare them."); return; }
	clearCompare(true);
	if (!keepPosition) { activate(oldBuf); activate(newBuf); }
	setupStyles();

	cmp.viewOf[0] = viewOfBuffer(oldBuf); cmp.viewOf[1] = 1 - cmp.viewOf[0];
	cmp.buffer[0] = oldBuf; cmp.buffer[1] = newBuf;
	for (int s = 0; s < 2; ++s) cmp.doc[s] = cmp.v(s)(SCI_GETDOCPOINTER);

	BENCH(start());
	int64_t linesA = 0;
	if (!runCompare(linesA, keepPosition)) {
		const bool same = sameBytes();
		cmp = {};
		navBar.show(false);
		BENCH(finish(2));
		say(same ? L"The files are identical." : L"The files match.\n\nThere are differences, but the current compare options ignore them.");
		return;
	}
	BENCH(mark("go_to_first_ms"));
	if (settings.navBar) { if (navBar.isVisible()) navBar.refresh(); else navBar.show(true); }
	BENCH(mark("nav_bar_ms"));
#ifdef FASTCMP_BENCH
	for (const View& v : view) RedrawWindow(v.hwnd, nullptr, nullptr, RDW_INVALIDATE | RDW_UPDATENOW);
	bench::mark("first_paint_ms");
	benchCheck(linesA);
	bench::finish(3);
#endif
	(void)linesA;
}

void tryCompare(bool keepPosition) {
	try { compareFiles(keepPosition); }
	catch (const std::exception& e) {
		clearCompare(); cmp = {};
		if (!dumping) MessageBoxA(npp._nppHandle, (std::string("Compare failed: ") + e.what()).c_str(), "FasterCompare", MB_OK | MB_ICONERROR);
	}
}

// Compares again shortly after the last edit.
UINT_PTR timer = 0;
ULONGLONG timerDue = 0;
void recompareLater(UINT ms) {
	timerDue = GetTickCount64() + ms;
	if (timer) return; // may be called for each of a million edits, so it only moves the time
	timer = SetTimer(nullptr, 0, 100, [](HWND, UINT, UINT_PTR id, DWORD) {
		if (GetTickCount64() < timerDue) return;
		KillTimer(nullptr, id);
		timer = 0;
		if (cmp.present() && (settings.autoRecompare || cmp.stale)) tryCompare(true);
	});
}

// Reloading a file and Replace All change the text without telling plugins about each edit. Compare again then.
bool stillValid() {
	if (!cmp.present()) return false;
	for (int s = 0; s < 2 && !cmp.stale; ++s)
		cmp.stale = cmp.v(s)(SCI_GETLENGTH) != cmp.length[s] || (cmp.padded[s] >= 0 && !cmp.v(s)(SCI_ANNOTATIONGETLINES, cmp.padded[s]));
	if (cmp.stale) recompareLater(200);
	return !cmp.stale;
}

// Notepad++ resets styles, and Scintilla forgets hidden lines, when a view shows another file or language. Files that
// are not being compared get the user's own wrapping.
void settleViews() {
	setupStyles();
	for (int s = 0; s < 2; ++s) {
		const View& v = cmp.v(s);
		const bool ours = v(SCI_GETDOCPOINTER) == cmp.doc[s];
		v(SCI_SETWRAPMODE, ours ? SC_WRAP_NONE : cmp.wrap[s]);
		v(SCI_SETCARETLINEFRAME, ours && !cmp.frame[s] ? 1 : cmp.frame[s]);
		if (ours) for (const Range& r : cmp.invisible[s]) if (v(SCI_GETLINEVISIBLE, r.from)) v(SCI_HIDELINES, r.from, r.to - 1);
	}
	if (stillValid()) {
		const int side = nppCall(NPPM_GETCURRENTVIEW) == cmp.viewOf[1] ? 1 : 0;
		cmp.top[side] = cmp.xoff[side] = -1;
		syncFrom(side);
		highlightVisible();
	}
}

void cmdSetFirst() { firstBuffer = (uptr_t)nppCall(NPPM_GETCURRENTBUFFERID); }
void cmdCompare() { tryCompare(false); firstBuffer = 0; }
void cmdClear() { clearCompare(); }
void cmdNext() { step(true); }
void cmdPrev() { step(false); }
void cmdOptions() {
	if (DialogBoxParamW(module, MAKEINTRESOURCEW(IDD_OPTIONS), npp._nppHandle, optionsProc, 0) == 1 && cmp.present()) tryCompare(true);
}
void toggle(bool Options::* option) { settings.*option = !(settings.*option); settings.save(); checkMenu(); }
void cmdBookmarks() { toggle(&Options::bookmarkSync); if (cmp.present()) tryCompare(true); }
void cmdAuto() { toggle(&Options::autoRecompare); if (cmp.present() && settings.autoRecompare) tryCompare(true); }
void cmdNavBar() {
	if (!ready) return; // Notepad++ reopens the panels of the last session at startup
	toggle(&Options::navBar);
	navBar.show(settings.navBar && cmp.active);
}
void navBarClosed() { settings.navBar = false; settings.save(); checkMenu(); }

#ifdef FASTCMP_BENCH
#include "inspect.h"
#endif

FuncItem items[] = {
	{ L"Compare", cmdCompare }, { L"Set as First to Compare", cmdSetFirst }, { L"Clear Compare", cmdClear },
	{ L"", nullptr }, { L"Next Difference", cmdNext }, { L"Previous Difference", cmdPrev },
	{ L"", nullptr }, { L"Compare Options...", cmdOptions }, { L"Use Bookmarks as Sync Points", cmdBookmarks },
	{ L"Auto Re-Compare on Change", cmdAuto }, { L"Navigation Bar", cmdNavBar } };

void checkMenu() {
	const std::pair<int, bool> checks[] = { { kBookmarkCommand, settings.bookmarkSync }, { kAutoCommand, settings.autoRecompare }, { kNavBarCommand, settings.navBar } };
	for (auto [i, on] : checks) nppCall(NPPM_SETMENUITEMCHECK, items[i]._cmdID, on);
}

}

BOOL APIENTRY DllMain(HINSTANCE h, DWORD reason, LPVOID) { if (reason == DLL_PROCESS_ATTACH) module = h; return TRUE; }

extern "C" __declspec(dllexport) void setInfo(NppData d) {
	npp = d;
	view[0].init(d._scintillaMainHandle); view[1].init(d._scintillaSecondHandle);
	int m = 0;
	if (nppCall(NPPM_ALLOCATEMARKER, 4, (LPARAM)&m)) { markAdded = m; markRemoved = m + 1; markChanged = m + 2; markMoved = m + 3; }
	if (nppCall(NPPM_ALLOCATEINDICATOR, 3, (LPARAM)&m)) { indicInline = m; indicMoved = m + 1; indicIgnored = m + 2; }
	settings.load();
	for (int i : { kBookmarkCommand, kAutoCommand, kNavBarCommand }) items[i]._init2Check = i == kBookmarkCommand ? settings.bookmarkSync : i == kAutoCommand ? settings.autoRecompare : settings.navBar;
}
extern "C" __declspec(dllexport) const wchar_t* getName() { return kName; }
extern "C" __declspec(dllexport) FuncItem* getFuncsArray(int* n) { *n = (int)std::size(items); return items; }
extern "C" __declspec(dllexport) LRESULT messageProc(UINT, WPARAM, LPARAM) { return TRUE; }
extern "C" __declspec(dllexport) BOOL isUnicode() { return TRUE; }

extern "C" __declspec(dllexport) void beNotified(SCNotification* n) {
	switch (n->nmhdr.code) {
	case NPPN_READY:
		ready = true;
#ifdef FASTCMP_BENCH
		if (getenv("CMPBENCH_OUT")) cmdCompare();
		else if (const char* dump = getenv("FASTCMP_DUMP")) {
			dumping = true;
			inspect(dump);
			TerminateProcess(GetCurrentProcess(), 0);
		}
#endif
		break;
	case NPPN_DARKMODECHANGED:
	case NPPN_WORDSTYLESUPDATED:
		if (cmp.active) { setupStyles(); navBar.refresh(); }
		break;
	case SCN_UPDATEUI:
		if (stillValid()) for (int s = 0; s < 2; ++s) if (n->nmhdr.hwndFrom == cmp.v(s).hwnd) {
			if (cmp.edited) { cmp.edited = false; countRows(); navBar.refresh(); }
			syncFrom(s);
			highlightVisible();
			navBar.scrolled();
		}
		break;
	case NPPN_BUFFERACTIVATED:
	case NPPN_LANGCHANGED:
		if (cmp.active) settleViews();
		break;
	case NPPN_GLOBALMODIFIED:
		if (cmp.active) for (uptr_t b : cmp.buffer) if ((uptr_t)n->nmhdr.hwndFrom == b) { cmp.stale = true; recompareLater(200); }
		break;
	case SCN_MODIFIED:
		if (cmp.active && (n->modificationType & (SC_MOD_INSERTTEXT | SC_MOD_DELETETEXT))) for (int s = 0; s < 2; ++s)
			if (n->nmhdr.hwndFrom == cmp.v(s).hwnd && cmp.v(s)(SCI_GETDOCPOINTER) == cmp.doc[s]) {
				cmp.length[s] += n->modificationType & SC_MOD_INSERTTEXT ? n->length : -n->length;
				if (n->linesAdded) shiftLines(s, n->position, n->linesAdded);
				if (settings.autoRecompare) recompareLater(n->linesAdded ? 500 : 1000);
			}
		break;
	case NPPN_FILEBEFORECLOSE:
		if (cmp.active && (n->nmhdr.idFrom == cmp.buffer[0] || n->nmhdr.idFrom == cmp.buffer[1])) clearCompare();
		if (n->nmhdr.idFrom == firstBuffer) firstBuffer = 0;
		break;
	}
}
