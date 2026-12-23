// Test build only: writes the compare result as text, read back from the editor itself rather than from
// our own data, and checks that the two sides agree row by row. Used by tools/view.ps1.
// Included inside plugin.cpp's anonymous namespace.

struct Row { int64_t line = -1; char kind = '.'; }; // kind: ' ' same, '~' changed, '+' added, '-' removed, '>' moved, '.' padding, '#' past the end

Row rowAt(int side, int64_t common, int64_t rows) {
	const View& v = cmp.active ? cmp.v(side) : view[side];
	bool missing = false;
	const int64_t row = cmp.fromCommon(side, common, &missing);
	if (missing) return {};
	if (row >= rows) return { -1, '#' };
	const int64_t line = v(SCI_DOCLINEFROMVISIBLE, row);
	if (row - v(SCI_VISIBLEFROMDOCLINE, line) >= v(SCI_WRAPCOUNT, line)) return {};
	const sptr_t m = v(SCI_MARKERGET, line);
	return { line, m & (1LL << markChanged) ? '~' : m & (1LL << markAdded) ? '+' : m & (1LL << markRemoved) ? '-' : m & (1LL << markMoved) ? '>' : ' ' };
}

// Line text with highlighted parts in brackets, tabs shown as spaces, cut or padded to width (0 = as long as it is).
std::string cell(const View& v, const Row& r, size_t width) {
	std::string t(1, r.kind);
	char num[24];
	if (r.line >= 0) snprintf(num, sizeof num, "%8lld ", (long long)r.line + 1); else snprintf(num, sizeof num, "%8s ", "");
	t += num;
	if (r.line >= 0) {
		const int64_t s = v(SCI_POSITIONFROMLINE, r.line);
		int in = 0;
		const auto text = lineText(v, r.line);
		for (size_t i = 0; i <= text.size() && (!width || t.size() < width); ++i) {
			int on = 0; // [[ ]] differs, {{ }} moved within the line, << >> left out by the pattern
			if (i < text.size()) on = v(SCI_INDICATORVALUEAT, indicInline, s + i) ? 1 : v(SCI_INDICATORVALUEAT, indicMoved, s + i) ? 2 : v(SCI_INDICATORVALUEAT, indicIgnored, s + i) ? 3 : 0;
			static const char *const open[] = { "", "[[", "{{", "<<" }, *const close[] = { "", "]]", "}}", ">>" };
			if (on != in) { t += close[in]; t += open[on]; in = on; }
			if (i < text.size()) t += text[i] == '\t' ? ' ' : text[i];
		}
	}
	if (width) t.resize(width, ' ');
	return t;
}

// The navigation bar as text: runs of pixel rows with the same colours, left | right.
std::string NavBar::describe() const {
	std::string out = "navbar: " + std::to_string(width) + "x" + std::to_string(height) + " bar=" + std::to_string(barHeight) + " rows=" + std::to_string(rows) + "\n";
	if (width < 6 || !barHeight) return out;
	auto name = [](uint32_t p) {
		const int r = p >> 16 & 255, g = p >> 8 & 255, b = p & 255;
		if (r == g && g == b) return r > 240 || r < 50 ? "same" : "blank";
		return b > r + 20 ? "moved" : g > r + 20 ? "added" : r > g + 80 ? "removed" : "changed";
	};
	std::string last;
	int shown = 0;
	for (int y = 0; y < barHeight; ++y) {
		const std::string now = std::string(name(picture[(size_t)y * width + 1])) + " | " + name(picture[(size_t)y * width + width - 2]);
		if (now != last && ++shown <= 40) out += "  y=" + std::to_string(y) + ": " + now + "\n";
		last = now;
	}
	return out + "  (" + std::to_string(shown) + " runs)\n";
}

void inspect(const char* path) {
	FILE* f = nullptr;
	if (fopen_s(&f, path, "wb")) return;
	ShowWindow(npp._nppHandle, SW_SHOWNOACTIVATE); // started minimised, but the panels need a real size
	SetWindowPos(npp._nppHandle, HWND_BOTTOM, 0, 0, 1300, 800, SWP_NOACTIVATE);
	auto num = [](const char* name, int64_t def) { const char* e = getenv(name); return e && *e ? _atoi64(e) : def; };
	const int64_t context = num("FASTCMP_CONTEXT", 2), limit = num("FASTCMP_ROWS", 80), width = num("FASTCMP_WIDTH", 78);

	// Lines to fold or hide before comparing, as "side:from-to,...", counted from 1.
	auto ranges = [&](const char* name, auto f) {
		const char* e = getenv(name);
		for (int side, from, to, used; e && sscanf_s(e, "%d:%d-%d%n", &side, &from, &to, &used) == 3; e += used + (e[used] == ',')) f(side, from - 1, to - 1);
	};
	if (getenv("FASTCMP_HIDE") || getenv("FASTCMP_FOLD") || getenv("FASTCMP_BOOKMARK")) { cmdCompare(); cmdClear(); } // puts the files side by side first
	ranges("FASTCMP_HIDE", [](int s, int from, int to) { view[s](SCI_HIDELINES, from, to); });
	ranges("FASTCMP_FOLD", [](int s, int from, int to) {
		for (int l = from; l <= to; ++l) view[s](SCI_SETFOLDLEVEL, l, l == from ? SC_FOLDLEVELBASE | SC_FOLDLEVELHEADERFLAG : SC_FOLDLEVELBASE + 1);
		view[s](SCI_FOLDLINE, from, SC_FOLDACTION_CONTRACT);
	});
	ranges("FASTCMP_BOOKMARK", [](int s, int from, int) { view[s](SCI_MARKERADD, from, nppCall(NPPM_GETBOOKMARKID)); });
	cmdCompare();

	std::string steps = getenv("FASTCMP_STEPS") ? getenv("FASTCMP_STEPS") : "";
	for (size_t p = 0; p < steps.size();) {
		const size_t e = std::min(steps.find(',', p), steps.size());
		const std::string s = steps.substr(p, e - p);
		if (s == "next") cmdNext(); else if (s == "prev") cmdPrev(); else if (s == "clear") cmdClear(); else if (s == "compare") cmdCompare(); else if (s == "again") tryCompare(true);
		else if (s == "scroll" && cmp.active) {
			int64_t bad = 0, steps = 0;
			for (int side = 0; side < 2; ++side) {
				const int64_t rows = cmp.v(side)(SCI_VISIBLEFROMDOCLINE, cmp.v(side)(SCI_GETLINECOUNT)) - 200;
				for (int64_t t = 0; t < rows; t += std::max<int64_t>(1, rows / 5000), ++steps) {
					cmp.v(side)(SCI_SETFIRSTVISIBLELINE, (uptr_t)t); cmp.top[side] = -1; syncFrom(side);
					bool still = false;
					const int64_t want = cmp.fromCommon(1 - side, cmp.toCommon(side, t), &still), got = cmp.v(1 - side)(SCI_GETFIRSTVISIBLELINE);
					const int64_t most = cmp.v(1 - side)(SCI_VISIBLEFROMDOCLINE, cmp.v(1 - side)(SCI_GETLINECOUNT)) - 200;
					if (want < most && (got != want || (!still && cmp.toCommon(1 - side, got) != cmp.toCommon(side, t)))) ++bad;
				}
			}
			fprintf(f, "scroll: %lld positions, %lld wrong\n", (long long)steps, (long long)bad);
		}
		else if (s.rfind("click", 0) == 0 && cmp.active) { // click<percent> on the right half of the navigation bar
			const int64_t row = navBar.rowAt((int)(navBar.pixels() * atof(s.c_str() + 5) / 100));
			goToRow(1, row);
			fprintf(f, "click: went to row %lld, top row now %lld\n", (long long)row, (long long)topRow());
		}
		else if (s == "wait") { // let timers run, as they would while the user is idle
			const ULONGLONG until = GetTickCount64() + 2000;
			for (MSG m; GetTickCount64() < until; Sleep(10)) while (PeekMessageW(&m, nullptr, 0, 0, PM_REMOVE)) { TranslateMessage(&m); DispatchMessageW(&m); }
		}
		else if (s == "break") view[0](SCI_ANNOTATIONSETTEXT, 4, (sptr_t)"\n"); // misalign on purpose, to test the check
		else if (s == "insert") view[1](SCI_INSERTTEXT, view[1](SCI_POSITIONFROMLINE, 2), (sptr_t)"typed 1\ntyped 2\n"); // edit after comparing
		else fprintf(f, "unknown step '%s'\n", s.c_str());
		p = e + 1;
	}

	const bool active = cmp.active;
	const View &a = active ? cmp.v(0) : view[0], &b = active ? cmp.v(1) : view[1];
	for (const View* v : { &a, &b }) {
		const View& w = *v;
		const int64_t caret = w(SCI_GETCURRENTPOS);
		fprintf(f, "%s: lines=%lld top_row=%lld caret_line=%lld selected=%lld\n", v == &a ? "left " : "right", (long long)w(SCI_GETLINECOUNT),
			(long long)w(SCI_GETFIRSTVISIBLELINE), (long long)w(SCI_LINEFROMPOSITION, caret) + 1, (long long)std::abs(w(SCI_GETANCHOR) - caret));
	}

	const int64_t ra = a(SCI_VISIBLEFROMDOCLINE, a(SCI_GETLINECOUNT)), rb = b(SCI_VISIBLEFROMDOCLINE, b(SCI_GETLINECOUNT));
	const int64_t from = 0, to = std::max(cmp.toCommon(0, ra - 1), cmp.toCommon(1, rb - 1)) + 1;
	int64_t count[128] {}, bad = 0, printed = 0, lastPrinted = from - 1, showUntil = from - 1;
	auto print = [&](int64_t r) {
		if (printed >= limit || r <= lastPrinted) return;
		if (r > lastPrinted + 1) fprintf(f, "  ...\n");
		if (active) { a(SCI_SETFIRSTVISIBLELINE, (uptr_t)cmp.fromCommon(0, r)); b(SCI_SETFIRSTVISIBLELINE, (uptr_t)cmp.fromCommon(1, r)); highlightVisible(); } // highlights are made on demand
		fprintf(f, "%s | %s\n", cell(a, rowAt(0, r, ra), width).c_str(), cell(b, rowAt(1, r, rb), width).c_str());
		lastPrinted = r; ++printed;
	};
	const sptr_t top = a(SCI_GETFIRSTVISIBLELINE), topB = b(SCI_GETFIRSTVISIBLELINE);
	for (int64_t r = from; r < to; ++r) {
		if (active) for (int s = 0; s < 2; ++s) { // lines are coloured on demand
			const int64_t q = cmp.fromCommon(s, r);
			if (q < (s ? rb : ra)) { const int64_t l = cmp.v(s)(SCI_DOCLINEFROMVISIBLE, q); markLines(s, l, l); }
		}
		const Row x = rowAt(0, r, ra), y = rowAt(1, r, rb);
		++count[(int)x.kind]; if (y.kind == '+') ++count['+'];
		// Lines the options leave out may face anything that is not coloured.
		auto out = [&](int s, const Row& k) {
			if (k.line < 0) return true;
			const View& v = cmp.v(s);
			for (const Range& h : cmp.invisible[s]) if (h.from <= k.line && k.line < h.to) return true;
			const int64_t p = v(SCI_POSITIONFROMLINE, k.line), n = v(SCI_LINELENGTH, k.line);
			uint64_t h;
			return !n || !RuleLine{ cmp.rules[s].get() }(n ? (const char*)v(SCI_GETRANGEPOINTER, p, n) : "", (size_t)n, h);
		};
		auto hash = [&](int s, const Row& k) {
			const View& v = cmp.v(s);
			const int64_t p = v(SCI_POSITIONFROMLINE, k.line), n = v(SCI_LINELENGTH, k.line);
			uint64_t h = 0;
			RuleLine{ cmp.rules[s].get() }(n ? (const char*)v(SCI_GETRANGEPOINTER, p, n) : "", (size_t)n, h);
			return h;
		};
		bool ok = true;
		if (active) {
			if (x.kind == '~' || y.kind == '~') ok = x.kind == y.kind;
			else if (x.kind == ' ' && y.kind == ' ') ok = hash(0, x) == hash(1, y) || (out(0, x) && out(1, y));
			else if (x.kind == ' ') ok = out(0, x);
			else if (y.kind == ' ') ok = out(1, y);
		}
		if (active && !ok && ++bad <= 5) fprintf(f, "MISMATCH at row %lld: left line %lld '%c', right line %lld '%c'\n",
			(long long)r, (long long)x.line + 1, x.kind, (long long)y.line + 1, y.kind);
		if (x.kind != ' ' || y.kind != ' ') { for (int64_t q = std::max(from, r - context); q <= r; ++q) print(q); showUntil = r + context; }
		else if (r <= showUntil) print(r);
	}
	if (const char* list = getenv("FASTCMP_LIST"); list && active) {
		for (int64_t r = from; r < to; r += 5) { a(SCI_SETFIRSTVISIBLELINE, (uptr_t)cmp.fromCommon(0, r)); b(SCI_SETFIRSTVISIBLELINE, (uptr_t)cmp.fromCommon(1, r)); highlightVisible(); }
		FILE* l = nullptr;
		if (!fopen_s(&l, list, "wb")) {
			for (int s = 0; s < 2; ++s) for (int64_t i = 0; i < cmp.v(s)(SCI_GETLINECOUNT); ++i) {
				const Row k = [&] { const sptr_t m = cmp.v(s)(SCI_MARKERGET, i); return Row { i, m & (1LL << markChanged) ? '~' : m & (1LL << markAdded) ? '+' : m & (1LL << markRemoved) ? '-' : m & (1LL << markMoved) ? '>' : ' ' }; }();
				fprintf(l, "%d %lld %c %s\n", s, (long long)i + 1, k.kind, k.kind == '~' ? cell(cmp.v(s), k, 0).c_str() + 10 : "");
			}
			fclose(l);
		}
	}
	a(SCI_SETFIRSTVISIBLELINE, top); b(SCI_SETFIRSTVISIBLELINE, topB);
	if (navBar.isVisible()) fprintf(f, "%s", navBar.describe().c_str());
	fprintf(f, "rows=%lld changed=%lld added=%lld removed=%lld moved=%lld bad_rows=%lld check=%s\n", (long long)(to - from), (long long)count['~'],
		(long long)count['+'], (long long)count['-'], (long long)count['>'], (long long)bad, !active ? "no compare active" : bad ? "FAILED" : "OK");
	fclose(f);
}
