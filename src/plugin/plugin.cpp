// FasterCompare - Notepad++ plugin: side-by-side compare of two open files, built for very large files.
#define NOMINMAX
#include <windows.h>
#include <algorithm>
#include <cstdlib>
#include <future>
#include <string>
#include <string_view>
#include <unordered_set>
#include <vector>
#include "PluginInterface.h"
#include "menuCmdID.h"
#include "../engine/fastdiff.h"

#ifdef FASTCMP_BENCH
#include "../../bench/BenchTimers.h"
#define BENCH(x) bench::x
#else
#define BENCH(x) ((void)0)
#endif

using namespace fastdiff;

namespace {

constexpr wchar_t kName[] = L"FasterCompare";
NppData npp;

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

int markAdded = -1, markRemoved = -1, markChanged = -1, indicInline = -1;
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
	std::vector<Hunk> hunks;
	std::unordered_set<uint64_t> marked[2], inlineDone; // keyed by hunk and offset, so they survive edits elsewhere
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
	bool shown() const { return active && v(0)(SCI_GETDOCPOINTER) == doc[0] && v(1)(SCI_GETDOCPOINTER) == doc[1]; }
} cmp;

LRESULT nppCall(UINT m, WPARAM w = 0, LPARAM l = 0) { return SendMessageW(npp._nppHandle, m, w, l); }
#ifdef FASTCMP_BENCH
bool dumping = false; // no dialogs while a test tool is driving
#else
constexpr bool dumping = false;
#endif
void say(const wchar_t* text) { if (dumping) return; MessageBoxW(npp._nppHandle, text, kName, MB_OK | MB_ICONINFORMATION); }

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
			{ markChanged, dark ? RGB(80, 75, 20) : RGB(255, 245, 190) } };
		for (auto [m, color] : marks) { v(SCI_MARKERDEFINE, m, SC_MARK_BACKGROUND); v(SCI_MARKERSETBACK, m, color); }
		v(SCI_INDICSETSTYLE, indicInline, INDIC_FULLBOX);
		v(SCI_INDICSETFORE, indicInline, dark ? RGB(255, 170, 40) : RGB(255, 130, 0));
		v(SCI_INDICSETALPHA, indicInline, 110);
		v(SCI_INDICSETOUTLINEALPHA, indicInline, 110);
		v(SCI_INDICSETUNDER, indicInline, 1);
	}
}

void clearCompare() {
	if (!cmp.active) return;
	cmp.active = false;
	for (int s = 0; s < 2; ++s) {
		const View& v = cmp.v(s);
		if (v(SCI_GETDOCPOINTER) != cmp.doc[s]) activate(cmp.buffer[s]);
		if (v(SCI_GETDOCPOINTER) != cmp.doc[s]) continue; // closed meanwhile
		Quiet q(v, true);
		v(SCI_ANNOTATIONCLEARALL);
		for (int m : { markAdded, markRemoved, markChanged }) v(SCI_MARKERDELETEALL, m);
		v(SCI_SETINDICATORCURRENT, indicInline);
		v(SCI_INDICATORCLEARRANGE, 0, v(SCI_GETLENGTH));
		v(SCI_SETWRAPMODE, cmp.wrap[s]);
		v(SCI_SETCARETLINEFRAME, cmp.frame[s]);
	}
	cmp = {};
}

void indexView(const View& v, LineIndex& index) {
	const size_t size = (size_t)v(SCI_GETLENGTH);
	const char* text = (const char*)v(SCI_GETCHARACTERPOINTER); // the document itself, not a copy
	const unsigned threads = std::max(1u, std::thread::hardware_concurrency());
	index.build(text, size, threads, false, false);
	const bool emptyLast = !size || text[size - 1] == '\n' || text[size - 1] == '\r';
	if (index.count + emptyLast != v(SCI_GETLINECOUNT)) index.build(text, size, threads, true, false); // has lone CRs
}

// Puts blank rows below a line. Scintilla shows an annotation of n-1 newlines as n rows.
constexpr int64_t kMaxPad = 32000;
void pad(const View& v, int64_t line, int64_t rows, std::string& blank) {
	blank.assign((size_t)std::min(rows, kMaxPad) - 1, '\n');
	v(SCI_ANNOTATIONSETTEXT, line, (sptr_t)blank.c_str());
}

uint64_t partKey(int64_t hunk, int64_t offset) { return (uint64_t)hunk << 32 | (uint64_t)offset; }

// Colours the changed lines among lines first..last of one side. Done as they come on screen, a part of a hunk at a time.
void markLines(int side, int64_t first, int64_t last) {
	constexpr int64_t kPart = 1024;
	const View& v = cmp.v(side);
	auto lo = [&](const Hunk& h) { return side ? h.b0 : h.a0; };
	auto hi = [&](const Hunk& h) { return side ? h.b1 : h.a1; };
	auto& hs = cmp.hunks;
	for (auto h = std::partition_point(hs.begin(), hs.end(), [&](const Hunk& x) { return hi(x) <= first; }); h != hs.end() && lo(*h) <= last; ++h) {
		const int64_t len = hi(*h) - lo(*h), both = std::min(h->a1 - h->a0, h->b1 - h->b0);
		for (int64_t p = std::max<int64_t>(0, first - lo(*h)) / kPart; p * kPart < len && lo(*h) + p * kPart <= last; ++p) {
			if (!cmp.marked[side].insert(partKey(h - hs.begin(), p)).second) continue;
			Quiet q(v, false);
			for (int64_t i = p * kPart; i < std::min(len, (p + 1) * kPart); ++i)
				v(SCI_MARKERADD, lo(*h) + i, i < both ? markChanged : side ? markAdded : markRemoved);
		}
	}
}

// Scintilla builds a height table for the whole document when the first line gets a height other than 1, which
// takes about a second for 7 million lines. Changing a fold flag builds the same table without touching the
// window, so it can run on another thread while this one is busy elsewhere.
void prepareHeights(const View& v) {
	v(SCI_SETFOLDEXPANDED, 0, 0);
	v(SCI_SETFOLDEXPANDED, 0, 1);
}

void alignViews() {
	const View &a = cmp.v(0), &b = cmp.v(1);
	std::string blank;
	for (const View* v : { &a, &b }) v->operator()(SCI_ANNOTATIONSETVISIBLE, ANNOTATION_STANDARD);
	for (size_t q = cmp.hunks.size(); q--;) {
		const Hunk& h = cmp.hunks[q];
		const int64_t extra = (h.b1 - h.b0) - (h.a1 - h.a0), rows = std::abs(extra);
		if (!extra) continue;
		const int side = extra > 0 ? 0 : 1;
		const int64_t end = side ? h.b1 : h.a1; // the padding goes below line end - 1
		if (end) pad(cmp.v(side), end - 1, rows, blank);
		if (!end) cmp.gaps[side].push_back({ -1, rows });
		else if (rows > kMaxPad) cmp.gaps[side].push_back({ end - 1, rows - kMaxPad }); // line for now, row below
	}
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
		to(SCI_SETFIRSTVISIBLELINE, (uptr_t)cmp.fromCommon(1 - side, cmp.toCommon(side, top)));
		cmp.top[1 - side] = to(SCI_GETFIRSTVISIBLELINE);
	}
	if (x != cmp.xoff[side]) {
		cmp.xoff[side] = x;
		to(SCI_SETXOFFSET, (uptr_t)x);
		cmp.xoff[1 - side] = to(SCI_GETXOFFSET);
	}
}

struct Tokens { std::vector<uint64_t> hash; std::vector<int64_t> start; };

Tokens tokenize(const View& v, int64_t line) {
	const int64_t s = v(SCI_POSITIONFROMLINE, line), e = v(SCI_GETLINEENDPOSITION, line);
	const char* p = (const char*)v(SCI_GETRANGEPOINTER, s, e - s);
	auto word = [](unsigned char c) { return c >= 0x80 || c == '_' || (c >= '0' && c <= '9') || ((c | 32) >= 'a' && (c | 32) <= 'z'); };
	Tokens t;
	for (int64_t i = 0; i < e - s;) {
		int64_t j = i + 1;
		if (word(p[i])) while (j < e - s && word(p[j])) ++j;
		t.hash.push_back(hashBytes(p + i, j - i)); t.start.push_back(s + i);
		i = j;
	}
	t.start.push_back(e);
	return t;
}

// Highlights the differing words of changed lines currently on screen, once per line.
void highlightVisible() {
	constexpr int64_t kMaxLine = 20000;
	const View &a = cmp.v(0), &b = cmp.v(1);
	const sptr_t top = a(SCI_GETFIRSTVISIBLELINE);
	const int64_t first = a(SCI_DOCLINEFROMVISIBLE, top), last = a(SCI_DOCLINEFROMVISIBLE, top + a(SCI_LINESONSCREEN)) + 1;
	for (int s = 0; s < 2; ++s) {
		const View& v = cmp.v(s);
		const sptr_t t = v(SCI_GETFIRSTVISIBLELINE);
		markLines(s, v(SCI_DOCLINEFROMVISIBLE, t), v(SCI_DOCLINEFROMVISIBLE, t + v(SCI_LINESONSCREEN)) + 1);
	}
	auto h = std::partition_point(cmp.hunks.begin(), cmp.hunks.end(), [&](const Hunk& x) { return x.a1 <= first; });
	for (; h != cmp.hunks.end() && h->a0 <= last; ++h) {
		const int64_t both = std::min(h->a1 - h->a0, h->b1 - h->b0);
		for (int64_t i = std::max<int64_t>(0, first - h->a0); i < both && h->a0 + i <= last; ++i) {
			const int64_t la = h->a0 + i, lb = h->b0 + i;
			if (!cmp.inlineDone.insert(partKey(h - cmp.hunks.begin(), i)).second) continue;
			if (a(SCI_LINELENGTH, la) > kMaxLine || b(SCI_LINELENGTH, lb) > kMaxLine) continue;
			const Tokens ta = tokenize(a, la), tb = tokenize(b, lb);
			const auto parts = Differ(ta.hash.data(), (int64_t)ta.hash.size(), tb.hash.data(), (int64_t)tb.hash.size()).run();
			Quiet qa(a, false), qb(b, false);
			a(SCI_SETINDICATORCURRENT, indicInline); b(SCI_SETINDICATORCURRENT, indicInline);
			for (const Hunk& p : parts) {
				if (p.a1 > p.a0) a(SCI_INDICATORFILLRANGE, ta.start[p.a0], ta.start[p.a1] - ta.start[p.a0]);
				if (p.b1 > p.b0) b(SCI_INDICATORFILLRANGE, tb.start[p.b0], tb.start[p.b1] - tb.start[p.b0]);
			}
		}
	}
}

// Keeps difference positions right after lines were added or removed by editing.
void shiftHunks(int side, int64_t position, int64_t delta) {
	const View& v = cmp.v(side);
	const int64_t line = v(SCI_LINEFROMPOSITION, position), base = line + (v(SCI_POSITIONFROMLINE, line) != position);
	const int64_t row = v(SCI_VISIBLEFROMDOCLINE, line);
	for (Gap& g : cmp.gaps[side]) if (g.at > row) g.at += delta;
	for (Hunk& h : cmp.hunks) {
		int64_t &lo = side ? h.b0 : h.a0, &hi = side ? h.b1 : h.a1;
		const bool empty = lo == hi;
		if (lo >= base) lo = std::max(base, lo + delta);
		if (empty) hi = lo;
		else if (hi > base) hi = std::max(base, hi + delta);
	}
}

void goTo(const Hunk& h) {
	const int side = h.b1 > h.b0 ? 1 : 0; // the side that has text to show
	const View& v = cmp.v(side);
	const int64_t line = side ? h.b0 : h.a0;
	for (int s = 0; s < 2; ++s) cmp.v(s)(SCI_SETEMPTYSELECTION, cmp.v(s)(SCI_POSITIONFROMLINE, s ? h.b0 : h.a0));
	v(SCI_SETFIRSTVISIBLELINE, (uptr_t)std::max<sptr_t>(0, v(SCI_VISIBLEFROMDOCLINE, line) - v(SCI_LINESONSCREEN) / 3));
	cmp.top[side] = -1;
	syncFrom(side);
	highlightVisible();
}

void step(bool forward) {
	if (!cmp.shown()) return;
	const int side = nppCall(NPPM_GETCURRENTVIEW) == cmp.viewOf[1] ? 1 : 0;
	const View& v = cmp.v(side);
	const int64_t line = v(SCI_LINEFROMPOSITION, v(SCI_GETCURRENTPOS));
	auto at = [&](const Hunk& h) { return side ? h.b0 : h.a0; };
	auto& hs = cmp.hunks;
	if (forward) {
		auto it = std::partition_point(hs.begin(), hs.end(), [&](const Hunk& h) { return at(h) <= line; });
		if (it != hs.end()) return goTo(*it);
	} else {
		auto it = std::partition_point(hs.begin(), hs.end(), [&](const Hunk& h) { return at(h) < line; });
		if (it != hs.begin()) return goTo(*(it - 1));
	}
	MessageBeep(MB_OK);
}

// Finds the two files and shows them in separate views. Returns false if there is nothing to compare.
bool positionFiles(uptr_t& oldBuf, uptr_t& newBuf) {
	newBuf = (uptr_t)nppCall(NPPM_GETCURRENTBUFFERID);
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
	int64_t changed = 0, added = 0, removed = 0;
	for (const Hunk& h : cmp.hunks) {
		run(h.a0);
		i = h.a1; j = h.b1;
		const int64_t la = h.a1 - h.a0, lb = h.b1 - h.b0, both = std::min(la, lb);
		changed += both; removed += la - both; added += lb - both;
	}
	run(na);
	bench::value("changed", (double)changed); bench::value("added", (double)added); bench::value("removed", (double)removed);
	bench::value("align_checked", (double)checked); bench::value("align_wrong", (double)bad);
}
#endif

// Compares the two positioned files and shows the result. Returns false if they are identical.
bool runCompare(int64_t& linesA) {
	Quiet qa(cmp.v(0), true), qb(cmp.v(1), true);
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
		LineIndex a, b;
		indexView(cmp.v(0), a); BENCH(mark("read_hash_A_ms"));
		indexView(cmp.v(1), b); BENCH(mark("read_hash_B_ms"));
		linesA = a.count;
		cmp.hunks = Differ(a.hash.get(), a.count, b.hash.get(), b.count, std::max(1u, std::thread::hardware_concurrency())).run();
		BENCH(mark("line_diff_ms"));
	}
	BENCH(mark("engine_cleanup_ms"));
	bool pads[2] {};
	for (const Hunk& h : cmp.hunks) {
		const int64_t extra = (h.b1 - h.b0) - (h.a1 - h.a0);
		pads[0] |= extra > 0 && h.a1; pads[1] |= extra < 0 && h.b1;
	}
	for (int s = 0; s < 2; ++s) if (pads[s] && !heights[s].valid()) heights[s] = std::async(std::launch::async, prepareHeights, cmp.v(s));
	for (auto& h : heights) if (h.valid()) h.get();
	BENCH(mark("prepare_heights_ms"));
	if (cmp.hunks.empty()) return false;
	for (int s = 0; s < 2; ++s) {
		const View& v = cmp.v(s);
		cmp.wrap[s] = v(SCI_GETWRAPMODE);
		cmp.frame[s] = v(SCI_GETCARETLINEFRAME);
		if (!cmp.frame[s]) v(SCI_SETCARETLINEFRAME, 1); // a filled caret line would hide the difference colour
		v(SCI_SETWRAPMODE, SC_WRAP_NONE); // wrapped or folded lines cannot line up
		if (!v(SCI_GETALLLINESVISIBLE)) { v(SCI_FOLDALL, SC_FOLDACTION_EXPAND); v(SCI_SHOWLINES, 0, v(SCI_GETLINECOUNT) - 1); }
	}
	BENCH(mark("view_setup_ms"));
	alignViews();
	cmp.active = true;
	goTo(cmp.hunks.front());
	return true;
}

void compareFiles() {
	uptr_t oldBuf = 0, newBuf = 0;
	clearCompare();
	if (!positionFiles(oldBuf, newBuf)) { say(L"Open two different files to compare them."); return; }
	setupStyles();

	cmp.viewOf[0] = viewOfBuffer(oldBuf); cmp.viewOf[1] = 1 - cmp.viewOf[0];
	cmp.buffer[0] = oldBuf; cmp.buffer[1] = newBuf;
	for (int s = 0; s < 2; ++s) cmp.doc[s] = cmp.v(s)(SCI_GETDOCPOINTER);

	BENCH(start());
	int64_t linesA = 0;
	if (!runCompare(linesA)) { cmp = {}; BENCH(finish(2)); say(L"The files are identical."); return; }
	BENCH(mark("go_to_first_ms"));
#ifdef FASTCMP_BENCH
	for (const View& v : view) RedrawWindow(v.hwnd, nullptr, nullptr, RDW_INVALIDATE | RDW_UPDATENOW);
	bench::mark("first_paint_ms");
	benchCheck(linesA);
	bench::finish(3);
#endif
	(void)linesA;
}

void cmdSetFirst() { firstBuffer = (uptr_t)nppCall(NPPM_GETCURRENTBUFFERID); }
void cmdCompare() {
	try { compareFiles(); }
	catch (const std::exception& e) {
		clearCompare(); cmp = {};
		MessageBoxA(npp._nppHandle, (std::string("Compare failed: ") + e.what()).c_str(), "FasterCompare", MB_OK | MB_ICONERROR);
	}
	firstBuffer = 0;
}
void cmdClear() { clearCompare(); }
void cmdNext() { step(true); }
void cmdPrev() { step(false); }

#ifdef FASTCMP_BENCH
#include "inspect.h"
#endif

FuncItem items[] = {
	{ L"Compare", cmdCompare }, { L"Set as First to Compare", cmdSetFirst }, { L"Clear Compare", cmdClear },
	{ L"", nullptr }, { L"Next Difference", cmdNext }, { L"Previous Difference", cmdPrev } };

}

BOOL APIENTRY DllMain(HINSTANCE, DWORD, LPVOID) { return TRUE; }

extern "C" __declspec(dllexport) void setInfo(NppData d) {
	npp = d;
	view[0].init(d._scintillaMainHandle); view[1].init(d._scintillaSecondHandle);
	int m = 0;
	if (nppCall(NPPM_ALLOCATEMARKER, 3, (LPARAM)&m)) { markAdded = m; markRemoved = m + 1; markChanged = m + 2; }
	if (nppCall(NPPM_ALLOCATEINDICATOR, 1, (LPARAM)&m)) indicInline = m;
}
extern "C" __declspec(dllexport) const wchar_t* getName() { return kName; }
extern "C" __declspec(dllexport) FuncItem* getFuncsArray(int* n) { *n = (int)std::size(items); return items; }
extern "C" __declspec(dllexport) LRESULT messageProc(UINT, WPARAM, LPARAM) { return TRUE; }
extern "C" __declspec(dllexport) BOOL isUnicode() { return TRUE; }

extern "C" __declspec(dllexport) void beNotified(SCNotification* n) {
	switch (n->nmhdr.code) {
#ifdef FASTCMP_BENCH
	case NPPN_READY:
		if (getenv("CMPBENCH_OUT")) cmdCompare();
		else if (const char* dump = getenv("FASTCMP_DUMP")) {
			dumping = true;
			cmdCompare();
			inspect(dump);
			TerminateProcess(GetCurrentProcess(), 0);
		}
		break;
#endif
	case SCN_UPDATEUI:
		if (cmp.shown()) for (int s = 0; s < 2; ++s) if (n->nmhdr.hwndFrom == cmp.v(s).hwnd) { syncFrom(s); highlightVisible(); }
		break;
	case SCN_MODIFIED:
		if (cmp.active && n->linesAdded) for (int s = 0; s < 2; ++s)
			if (n->nmhdr.hwndFrom == cmp.v(s).hwnd && cmp.v(s)(SCI_GETDOCPOINTER) == cmp.doc[s]) shiftHunks(s, n->position, n->linesAdded);
		break;
	case NPPN_FILEBEFORECLOSE:
		if (cmp.active && (n->nmhdr.idFrom == cmp.buffer[0] || n->nmhdr.idFrom == cmp.buffer[1])) clearCompare();
		if (n->nmhdr.idFrom == firstBuffer) firstBuffer = 0;
		break;
	}
}
