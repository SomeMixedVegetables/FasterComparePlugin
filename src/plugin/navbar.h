// The navigation bar: a docked panel showing every difference, one column per side. Every difference gets pixels of its
// own and only long stretches are shortened, so when there are many the bar is taller than the panel and scrolls. Both
// columns share one scale, so what lines up in the files lines up here. Drawn from the compare results, not from the
// editor. Included inside plugin.cpp's anonymous namespace.

void goToRow(int side, int64_t row);

class NavBar {
	static constexpr int kMargin = 4;
	enum Color : uint8_t { Same, Added, Removed, Changed, Moved, Blank };
	struct Run { int64_t row, y; Color color[2]; }; // up to the next run
	HWND hwnd = nullptr;
	bool visible = false;
	int width = 0, height = 0; // of the picture
	std::vector<Run> runs;     // with one more at the end
	int64_t rowsPerStep = 1;   // rows that a long stretch shows as one step of the bar
	int64_t offset = 0, top = -1; // the first pixel of the bar on display; the row at the top of the editor
	int wheel = 0;
	int scale = 1;             // pixels per step

	static uint32_t rgb(int r, int g, int b) { return r << 16 | g << 8 | b; }
	static uint32_t blend(uint32_t back, uint32_t front, double f) {
		uint32_t c = 0;
		for (int s = 0; s < 24; s += 8) c |= (uint32_t)((back >> s & 255) * (1 - f) + (front >> s & 255) * f) << s;
		return c;
	}
	static bool dark() { return nppCall(NPPM_ISDARKMODEENABLED) != 0; }

	void add(int64_t row, Color a, Color b) {
		if (!runs.empty() && runs.back().color[0] == a && runs.back().color[1] == b) return;
		runs.push_back({ row, 0, { a, b } });
	}

	void layOutBar() {
		RECT r;
		GetClientRect(hwnd, &r);
		width = std::max(0L, r.right - 2 * kMargin); height = std::max(0L, r.bottom - 2 * kMargin);
		runs.clear();
		if (cmp.active && cmp.rows && height > 5) {
			std::vector<std::pair<int64_t, Color>> parts[2]; // where each color of a side ends within a segment
			size_t moved[2] = {};
			int64_t row = 0;
			for (const Segment& g : cmp.segments) {
				if (g.row > row) add(row, Same, Same);
				const int64_t shown[2] = { rowsOf(0, g.a0, g.a1), rowsOf(1, g.b0, g.b1) }, tall = std::max(shown[0], shown[1]);
				for (int s = 0; s < 2; ++s) {
					auto& p = parts[s];
					p.clear();
					const Color plain = g.kind == Kind::Ignored ? Same : g.kind == Kind::Changed ? Changed : s ? Added : Removed;
					if (g.kind == Kind::Different) {
						const auto& ms = cmp.moved[s];
						while (moved[s] < ms.size() && ms[moved[s]].to <= g.from(s)) ++moved[s];
						for (size_t q = moved[s]; q < ms.size() && ms[q].from < g.to(s); ++q) {
							p.push_back({ std::min(shown[s], ms[q].from - g.from(s)), plain });
							p.push_back({ std::min(shown[s], ms[q].to - g.from(s)), Moved });
						}
					}
					p.push_back({ shown[s], plain });
					p.push_back({ tall, Blank });
				}
				size_t at[2] = {};
				for (int64_t o = 0; o < tall;) {
					for (int s = 0; s < 2; ++s) while (parts[s][at[s]].first <= o) ++at[s];
					add(g.row + o, parts[0][at[0]].second, parts[1][at[1]].second);
					o = std::min(parts[0][at[0]].first, parts[1][at[1]].first);
				}
				row = g.row + tall;
			}
			if (cmp.rows > row) add(row, Same, Same);
			runs.push_back({ cmp.rows, 0, { Same, Same } });
			// Every run may round up by a pixel, so leave room for that if it lets the whole bar fit.
			const int64_t count = (int64_t)runs.size() - 1, room = cmp.rows > height && count <= height / 2 ? height - count : height;
			rowsPerStep = (cmp.rows + room - 1) / room;
			int64_t y = 0;
			for (size_t q = 0; q + 1 < runs.size(); ++q) { runs[q].y = y; y += (runs[q + 1].row - runs[q].row + rowsPerStep - 1) / rowsPerStep; }
			runs.back().y = y;
			scale = (int)std::clamp<int64_t>(height / y, 1, 5);
		}
		follow();
		SetWindowTheme(hwnd, dark() ? L"DarkMode_Explorer" : nullptr, nullptr);
	}

	int64_t yOf(int64_t row) const { // in the whole bar
		auto r = std::partition_point(runs.begin(), runs.end() - 1, [&](const Run& x) { return x.row <= row; });
		if (r != runs.begin()) --r;
		return std::min(r->y + std::max<int64_t>(0, row - r->row) / rowsPerStep, runs.back().y) * scale;
	}

	void setOffset(int64_t y) {
		offset = std::clamp<int64_t>(y, 0, std::max<int64_t>(0, pixels() - height));
		SCROLLINFO si { sizeof(si), SIF_RANGE | SIF_PAGE | SIF_POS, 0, (int)std::max<int64_t>(0, pixels() - 1), (UINT)height, (int)offset };
		if (pixels() <= height) si.nMax = 0;
		SetScrollInfo(hwnd, SB_VERT, &si, TRUE); // hides the scroll bar when everything fits
	}

	void follow() { // keeps the part of the file on screen in the panel
		int64_t y = offset;
		if (!runs.empty() && cmp.shown()) {
			top = topRow();
			const int64_t y0 = yOf(top), y1 = yOf(top + view[0](SCI_LINESONSCREEN)) + 1;
			if (y0 < offset - height || y1 > offset + 2 * height || y1 - y0 > height) y = (y0 + y1 - height) / 2;
			else if (y0 < offset) y = y0;
			else if (y1 > offset + height) y = y1 - height;
		}
		setOffset(y);
	}

	void paint() {
		PAINTSTRUCT ps;
		HDC dc = BeginPaint(hwnd, &ps);
		RECT r;
		GetClientRect(hwnd, &r);
		const bool night = dark();
		const uint32_t outside = night ? rgb(32, 32, 32) : rgb(240, 240, 240), ink = night ? rgb(235, 235, 235) : rgb(40, 40, 40);
		const uint32_t color[] = { night ? rgb(45, 45, 45) : rgb(255, 255, 255), rgb(70, 185, 85), rgb(230, 85, 85), rgb(240, 185, 50), rgb(65, 135, 235),
			night ? rgb(75, 75, 75) : rgb(215, 215, 215) };
		const int w = r.right, h = r.bottom;
		std::vector<uint32_t> p((size_t)w * h, outside);
		if (!runs.empty() && width > 5) {
			const int bar = (int)std::min<int64_t>(height, pixels() - offset), half = (width - 1) / 2, left = cmp.viewOf[0]; // columns in the order of the views
			auto run = std::partition_point(runs.begin(), runs.end() - 1, [&](const Run& x) { return x.y * scale <= offset; }) - 1;
			int64_t y0 = -1, y1 = -1;
			if (cmp.shown()) { top = topRow(); y0 = yOf(top) - offset; y1 = std::max(y0 + 3, yOf(top + view[0](SCI_LINESONSCREEN)) - offset); }
			for (int y = 0; y < bar; ++y) {
				while (run[1].y * scale <= offset + y) ++run;
				uint32_t* line = &p[(size_t)(y + kMargin) * w + kMargin];
				std::fill_n(line, half, color[run->color[left]]);
				std::fill_n(line + half + 1, width - half - 1, color[run->color[1 - left]]);
				if (y >= y0 && y <= y1) for (int x = 0; x < width; ++x) line[x] = blend(line[x], ink, y == y0 || y == y1 || x == 0 || x == width - 1 ? 0.75 : 0.15);
			}
		}
		BITMAPINFO bi {};
		bi.bmiHeader = { sizeof(BITMAPINFOHEADER), w, -h, 1, 32, BI_RGB };
		if (!p.empty()) SetDIBitsToDevice(dc, 0, 0, w, h, 0, 0, 0, h, p.data(), &bi, DIB_RGB_COLORS);
		EndPaint(hwnd, &ps);
	}

	void click(int x, int y) {
		if (!cmp.shown() || runs.empty()) return;
		goToRow(cmp.viewOf[0] == (x < kMargin + width / 2 ? 0 : 1) ? 0 : 1, rowAt(offset + std::clamp(y - kMargin, 0, std::max(0, height - 1))));
	}

	void scrollBar(int what) {
		SCROLLINFO si { sizeof(si), SIF_TRACKPOS };
		int64_t y = offset;
		switch (what) {
		case SB_THUMBTRACK: case SB_THUMBPOSITION: GetScrollInfo(hwnd, SB_VERT, &si); y = si.nTrackPos; break;
		case SB_PAGEDOWN: y += height; break;
		case SB_PAGEUP: y -= height; break;
		case SB_LINEDOWN: y += 20; break;
		case SB_LINEUP: y -= 20; break;
		case SB_TOP: y = 0; break;
		case SB_BOTTOM: y = pixels(); break;
		}
		setOffset(y);
		InvalidateRect(hwnd, nullptr, FALSE);
	}

	static INT_PTR CALLBACK proc(HWND h, UINT msg, WPARAM wp, LPARAM lp);

public:
	int64_t pixels() const { return runs.empty() ? 0 : runs.back().y * scale; } // height of the whole bar
	int64_t rowAt(int64_t y) const {
		y = std::clamp<int64_t>(y / scale, 0, runs.back().y - 1);
		auto r = std::partition_point(runs.begin(), runs.end() - 1, [&](const Run& x) { return x.y <= y; }) - 1;
		return r->row + (y - r->y) * rowsPerStep;
	}
	bool isVisible() const { return visible; }

	void show(bool yes) {
		if (yes == visible && !yes) return;
		HWND focus = GetFocus();
		if (yes && !hwnd) {
			hwnd = CreateDialogParamW(module, MAKEINTRESOURCEW(IDD_NAVBAR), npp._nppHandle, proc, (LPARAM)this);
			if (!hwnd) return;
			static tTbData data;
			data.hClient = hwnd; data.pszName = L"Differences"; data.dlgID = kNavBarCommand;
			data.uMask = DWS_DF_CONT_RIGHT; data.pszModuleName = L"FasterCompare.dll";
			nppCall(NPPM_DMMREGASDCKDLG, 0, (LPARAM)&data);
		}
		nppCall(yes ? NPPM_DMMSHOW : NPPM_DMMHIDE, 0, (LPARAM)hwnd);
		visible = yes;
		if (yes) refresh();
		if (focus && focus != hwnd) SetFocus(focus);
	}
	void refresh() { if (visible) { layOutBar(); InvalidateRect(hwnd, nullptr, FALSE); } } // results or colours changed
	void scrolled() { if (visible && topRow() != top) follow(), InvalidateRect(hwnd, nullptr, FALSE); }

	void handle(UINT msg, WPARAM wp, LPARAM lp) {
		switch (msg) {
		case WM_PAINT: paint(); break;
		case WM_SIZE: refresh(); break;
		case WM_VSCROLL: scrollBar(LOWORD(wp)); break;
		case WM_LBUTTONDOWN: SetCapture(hwnd); click(GET_X_LPARAM(lp), GET_Y_LPARAM(lp)); break;
		case WM_MOUSEMOVE: if (GetCapture() == hwnd) click(GET_X_LPARAM(lp), GET_Y_LPARAM(lp)); break;
		case WM_LBUTTONUP: ReleaseCapture(); break;
		case WM_MOUSEWHEEL:
			wheel += GET_WHEEL_DELTA_WPARAM(wp); // touchpads send many small steps
			if (cmp.shown()) view[0](SCI_LINESCROLL, 0, -(wheel / WHEEL_DELTA) * view[0](SCI_LINESONSCREEN));
			wheel %= WHEEL_DELTA;
			break;
		}
	}
	std::string describe() const; // test build
} navBar;

INT_PTR CALLBACK NavBar::proc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
	if (msg == WM_INITDIALOG) { SetWindowLongPtrW(h, DWLP_USER, lp); return FALSE; }
	auto* self = (NavBar*)GetWindowLongPtrW(h, DWLP_USER);
	if (!self) return FALSE;
	switch (msg) {
	case WM_PAINT: case WM_SIZE: case WM_VSCROLL: case WM_LBUTTONDOWN: case WM_MOUSEMOVE: case WM_LBUTTONUP: case WM_MOUSEWHEEL:
		self->handle(msg, wp, lp);
		return TRUE;
	case WM_ERASEBKGND: SetWindowLongPtrW(h, DWLP_MSGRESULT, 1); return TRUE;
	case WM_NOTIFY:
		if (((NMHDR*)lp)->hwndFrom == npp._nppHandle && LOWORD(((NMHDR*)lp)->code) == DMN_CLOSE) { self->visible = false; navBarClosed(); }
		return FALSE;
	}
	return FALSE;
}
