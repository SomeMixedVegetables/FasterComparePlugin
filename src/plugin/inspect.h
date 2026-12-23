// Test build only: writes the compare result as text, read back from the editor itself rather than from
// our own data, and checks that the two sides agree row by row. Used by tools/view.ps1.
// Included inside plugin.cpp's anonymous namespace.

struct Row { int64_t line = -1; char kind = '.'; }; // kind: ' ' same, '~' changed, '+' added, '-' removed, '.' padding, '#' past the end

Row rowAt(int side, int64_t common, int64_t rows) {
	const View& v = cmp.active ? cmp.v(side) : view[side];
	bool missing = false;
	const int64_t row = cmp.fromCommon(side, common, &missing);
	if (missing) return {};
	if (row >= rows) return { -1, '#' };
	const int64_t line = v(SCI_DOCLINEFROMVISIBLE, row);
	if (row - v(SCI_VISIBLEFROMDOCLINE, line) >= v(SCI_WRAPCOUNT, line)) return {};
	const sptr_t m = v(SCI_MARKERGET, line);
	return { line, m & (1LL << markChanged) ? '~' : m & (1LL << markAdded) ? '+' : m & (1LL << markRemoved) ? '-' : ' ' };
}

std::string_view lineText(const View& v, int64_t line) {
	const int64_t s = v(SCI_POSITIONFROMLINE, line), e = v(SCI_GETLINEENDPOSITION, line);
	return e > s ? std::string_view((const char*)v(SCI_GETRANGEPOINTER, s, e - s), (size_t)(e - s)) : std::string_view();
}

// Line text with highlighted parts in [[ ]], tabs shown as spaces, cut or padded to width.
std::string cell(const View& v, const Row& r, size_t width) {
	std::string t(1, r.kind);
	char num[24];
	if (r.line >= 0) snprintf(num, sizeof num, "%8lld ", (long long)r.line + 1); else snprintf(num, sizeof num, "%8s ", "");
	t += num;
	if (r.line >= 0) {
		const int64_t s = v(SCI_POSITIONFROMLINE, r.line);
		bool in = false;
		const auto text = lineText(v, r.line);
		for (size_t i = 0; i <= text.size() && t.size() < width; ++i) {
			const bool on = i < text.size() && v(SCI_INDICATORVALUEAT, indicInline, s + i) != 0;
			if (on != in) { t += on ? "[[" : "]]"; in = on; }
			if (i < text.size()) t += text[i] == '\t' ? ' ' : text[i];
		}
	}
	t.resize(width, ' ');
	return t;
}

void inspect(const char* path) {
	FILE* f = nullptr;
	if (fopen_s(&f, path, "wb")) return;
	auto num = [](const char* name, int64_t def) { const char* e = getenv(name); return e && *e ? _atoi64(e) : def; };
	const int64_t context = num("FASTCMP_CONTEXT", 2), limit = num("FASTCMP_ROWS", 80), width = num("FASTCMP_WIDTH", 78);

	std::string steps = getenv("FASTCMP_STEPS") ? getenv("FASTCMP_STEPS") : "";
	for (size_t p = 0; p < steps.size();) {
		const size_t e = std::min(steps.find(',', p), steps.size());
		const std::string s = steps.substr(p, e - p);
		if (s == "next") cmdNext(); else if (s == "prev") cmdPrev(); else if (s == "clear") cmdClear(); else if (s == "compare") cmdCompare();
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
		bool ok;
		if (x.kind == ' ' && y.kind == ' ') ok = lineText(a, x.line) == lineText(b, y.line);
		else if (x.kind == '~' || y.kind == '~') ok = x.kind == y.kind;
		else if (x.kind == '-') ok = y.kind == '.' || y.kind == '#';
		else if (y.kind == '+') ok = x.kind == '.' || x.kind == '#';
		else ok = (x.kind == '#' || y.kind == '#') && (x.line < 0 || lineText(a, x.line).empty()) && (y.line < 0 || lineText(b, y.line).empty());
		if (active && !ok && ++bad <= 5) fprintf(f, "MISMATCH at row %lld: left line %lld '%c', right line %lld '%c'\n",
			(long long)r, (long long)x.line + 1, x.kind, (long long)y.line + 1, y.kind);
		if (x.kind != ' ' || y.kind != ' ') { for (int64_t q = std::max(from, r - context); q <= r; ++q) print(q); showUntil = r + context; }
		else if (r <= showUntil) print(r);
	}
	a(SCI_SETFIRSTVISIBLELINE, top); b(SCI_SETFIRSTVISIBLELINE, topB);
	fprintf(f, "rows=%lld changed=%lld added=%lld removed=%lld bad_rows=%lld check=%s\n", (long long)(to - from), (long long)count['~'],
		(long long)count['+'], (long long)count['-'], (long long)bad, !active ? "no compare active" : bad ? "FAILED" : "OK");
	fclose(f);
}
