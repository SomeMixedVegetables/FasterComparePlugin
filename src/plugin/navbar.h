// The navigation bar: a docked panel showing every difference in the whole file, one column per side. Drawn from the
// compare results, not from the editor, so its cost does not depend on file size. Included inside plugin.cpp's
// anonymous namespace.

void goToRow(int side, int64_t row);

class NavBar {
	static constexpr int kMargin = 4;
	HWND hwnd = nullptr;
	bool visible = false;
	int width = 0, height = 0; // of the picture
	std::vector<uint32_t> picture;
	int64_t rows = 0, top = -1;
	double perRow = 1; // pixels
	int barHeight = 0;

	static uint32_t rgb(int r, int g, int b) { return r << 16 | g << 8 | b; }
	static uint32_t blend(uint32_t back, uint32_t front, double f) {
		uint32_t c = 0;
		for (int s = 0; s < 24; s += 8) c |= (uint32_t)((back >> s & 255) * (1 - f) + (front >> s & 255) * f) << s;
		return c;
	}

	void draw() {
		RECT r;
		GetClientRect(hwnd, &r);
		width = std::max(0L, r.right - 2 * kMargin); height = std::max(0L, r.bottom - 2 * kMargin);
		const bool dark = nppCall(NPPM_ISDARKMODEENABLED) != 0;
		const uint32_t back = dark ? rgb(45, 45, 45) : rgb(255, 255, 255), outside = dark ? rgb(32, 32, 32) : rgb(240, 240, 240);
		picture.assign((size_t)width * height, outside);
		rows = commonRows();
		barHeight = (int)std::min<int64_t>(height, rows * 5);
		if (width < 6 || height < 6 || !cmp.active || !rows) return;
		perRow = (double)barHeight / rows;

		// How much of each pixel every kind of difference covers.
		enum { Added, Removed, Changed, Moved, Blank, Kinds };
		const uint32_t color[Kinds] = { rgb(70, 185, 85), rgb(230, 85, 85), rgb(235, 175, 30), rgb(65, 135, 235), dark ? rgb(70, 70, 70) : rgb(215, 215, 215) };
		std::vector<float> cover[2];
		for (auto& c : cover) c.assign((size_t)barHeight * Kinds, 0);
		auto fill = [&](int side, int64_t row, int64_t count, int kind) {
			if (count <= 0) return;
			const double from = row * perRow, to = (row + count) * perRow;
			for (int y = std::clamp((int)from, 0, barHeight - 1); y < barHeight && (y < to || y == (int)from); ++y)
				cover[side][(size_t)y * Kinds + kind] += (float)std::max(1e-6, std::min<double>(to, y + 1) - std::max<double>(from, y));
		};
		size_t moved[2] = {};
		for (const Segment& g : cmp.segments) {
			const int64_t tall = std::max(rowsOf(0, g.a0, g.a1), rowsOf(1, g.b0, g.b1));
			for (int s = 0; s < 2; ++s) {
				const int64_t shown = rowsOf(s, g.from(s), g.to(s));
				if (shown < tall) fill(s, g.row + shown, tall - shown, Blank);
				if (g.kind == Kind::Ignored) continue;
				if (g.kind == Kind::Changed) { fill(s, g.row, shown, Changed); continue; }
				const auto& ms = cmp.moved[s];
				int64_t at = g.from(s);
				while (moved[s] < ms.size() && ms[moved[s]].to <= at) ++moved[s];
				for (size_t q = moved[s]; q < ms.size() && ms[q].from < g.to(s); ++q) {
					const int64_t f = std::max(at, ms[q].from), t = std::min(g.to(s), ms[q].to);
					fill(s, g.row + at - g.from(s), f - at, s ? Added : Removed);
					fill(s, g.row + f - g.from(s), t - f, Moved);
					at = t;
				}
				fill(s, g.row + at - g.from(s), g.from(s) + shown - at, s ? Added : Removed);
			}
		}
		const int half = (width - 1) / 2;
		for (int y = 0; y < barHeight; ++y) for (int s = 0; s < 2; ++s) {
			const float* c = &cover[s][(size_t)y * Kinds];
			const int best = (int)(std::max_element(c, c + Blank) - c); // a difference wins over blank space, however small
			uint32_t px = back;
			if (c[best] > 0) px = blend(back, color[best], 0.7 + 0.3 * std::min(1.f, c[best]));
			else if (c[Blank] > 0.5f || (c[Blank] > 0 && perRow >= 1)) px = color[Blank];
			const bool right = cmp.viewOf[s] == 1; // columns are in the order of the views
			std::fill_n(&picture[(size_t)y * width + (right ? half + 1 : 0)], right ? width - half - 1 : half, px);
		}
	}

	void paint() {
		PAINTSTRUCT ps;
		HDC dc = BeginPaint(hwnd, &ps);
		RECT r;
		GetClientRect(hwnd, &r);
		const bool dark = nppCall(NPPM_ISDARKMODEENABLED) != 0;
		HBRUSH brush = CreateSolidBrush(dark ? RGB(32, 32, 32) : RGB(240, 240, 240));
		RECT edge[4] = { { 0, 0, r.right, kMargin }, { 0, kMargin + height, r.right, r.bottom }, { 0, kMargin, kMargin, kMargin + height }, { kMargin + width, kMargin, r.right, kMargin + height } };
		for (const RECT& e : edge) FillRect(dc, &e, brush);
		DeleteObject(brush);
		if (!picture.empty()) {
			std::vector<uint32_t> shown = picture;
			if (cmp.shown() && barHeight) { // the part of the file on screen
				top = topRow();
				const int y0 = std::clamp((int)(top * perRow), 0, barHeight - 1);
				const int y1 = std::clamp((int)((top + view[0](SCI_LINESONSCREEN)) * perRow), std::min(y0 + 3, barHeight - 1), barHeight - 1);
				const uint32_t ink = dark ? rgb(235, 235, 235) : rgb(40, 40, 40);
				for (int y = y0; y <= y1; ++y) for (int x = 0; x < width; ++x) {
					uint32_t& p = shown[(size_t)y * width + x];
					p = y == y0 || y == y1 || x == 0 || x == width - 1 ? blend(p, ink, 0.75) : blend(p, ink, 0.18);
				}
			}
			BITMAPINFO bi {};
			bi.bmiHeader = { sizeof(BITMAPINFOHEADER), width, -height, 1, 32, BI_RGB };
			SetDIBitsToDevice(dc, kMargin, kMargin, width, height, 0, 0, 0, height, shown.data(), &bi, DIB_RGB_COLORS);
		}
		EndPaint(hwnd, &ps);
	}

	void click(int x, int y) {
		if (!cmp.shown() || !barHeight) return;
		goToRow(cmp.viewOf[0] == (x < kMargin + width / 2 ? 0 : 1) ? 0 : 1, rowAt(y - kMargin));
	}

	static INT_PTR CALLBACK proc(HWND h, UINT msg, WPARAM wp, LPARAM lp);

public:
	int64_t rowAt(int y) const { // the first difference under that pixel, or else the row itself
		y = std::clamp(y, 0, barHeight - 1);
		const int64_t from = (int64_t)(y / perRow), to = std::max<int64_t>(from + 1, (int64_t)((y + 1) / perRow));
		if (perRow >= 1) return std::min(from, rows - 1);
		auto g = std::partition_point(cmp.segments.begin(), cmp.segments.end(), [&](const Segment& s) { return s.row + std::max(s.size(0), s.size(1)) <= from; });
		while (g != cmp.segments.end() && g->kind == Kind::Ignored) ++g;
		return g != cmp.segments.end() && g->row < to ? std::max(from, g->row) : from;
	}
	bool isVisible() const { return visible; }
	int pixels() const { return barHeight; }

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
	void refresh() { if (visible) { draw(); InvalidateRect(hwnd, nullptr, FALSE); } } // results or colours changed
	void scrolled() { if (visible && topRow() != top) InvalidateRect(hwnd, nullptr, FALSE); }

	void handle(UINT msg, WPARAM wp, LPARAM lp) {
		switch (msg) {
		case WM_PAINT: paint(); break;
		case WM_SIZE: refresh(); break;
		case WM_LBUTTONDOWN: SetCapture(hwnd); click(GET_X_LPARAM(lp), GET_Y_LPARAM(lp)); break;
		case WM_MOUSEMOVE: if (GetCapture() == hwnd) click(GET_X_LPARAM(lp), GET_Y_LPARAM(lp)); break;
		case WM_LBUTTONUP: ReleaseCapture(); break;
		case WM_MOUSEWHEEL: if (cmp.shown()) view[0](SCI_LINESCROLL, 0, -GET_WHEEL_DELTA_WPARAM(wp) / WHEEL_DELTA * view[0](SCI_LINESONSCREEN)); break;
		}
	}
	std::string describe() const; // test build
} navBar;

INT_PTR CALLBACK NavBar::proc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
	if (msg == WM_INITDIALOG) { SetWindowLongPtrW(h, DWLP_USER, lp); return FALSE; }
	auto* self = (NavBar*)GetWindowLongPtrW(h, DWLP_USER);
	if (!self) return FALSE;
	switch (msg) {
	case WM_PAINT: case WM_SIZE: case WM_LBUTTONDOWN: case WM_MOUSEMOVE: case WM_LBUTTONUP: case WM_MOUSEWHEEL:
		self->handle(msg, wp, lp);
		return TRUE;
	case WM_ERASEBKGND: SetWindowLongPtrW(h, DWLP_MSGRESULT, 1); return TRUE;
	case WM_NOTIFY:
		if (((NMHDR*)lp)->hwndFrom == npp._nppHandle && LOWORD(((NMHDR*)lp)->code) == DMN_CLOSE) { self->visible = false; navBarClosed(); }
		return FALSE;
	}
	return FALSE;
}
