// Saved options and the Compare Options dialog. Included inside plugin.cpp's anonymous namespace.

constexpr size_t kRegexHistory = 8;
struct Settings : Options {
	std::vector<std::wstring> history; // recent patterns, newest first
	std::wstring file;

	struct Flag { const wchar_t* key; bool Options::* value; int control; };
	static constexpr Flag flags[] = {
		{ L"DetectMoves", &Options::detectMoves, IDC_MOVES }, { L"DetectSubBlockDiffs", &Options::detectSubBlock, IDC_SUBBLOCK },
		{ L"DetectSubLineMoves", &Options::detectSubLineMoves, IDC_SUBLINE }, { L"DetectCharDiffs", &Options::detectChars, IDC_CHARS },
		{ L"IgnoreFoldedLines", &Options::ignoreFolded, IDC_FOLDED }, { L"IgnoreHiddenLines", &Options::ignoreHidden, IDC_HIDDEN },
		{ L"IgnoreEmptyLines", &Options::ignoreEmpty, IDC_EMPTY }, { L"IgnoreCase", &Options::ignoreCase, IDC_CASE },
		{ L"IgnoreEOL", &Options::ignoreEOL, IDC_EOL }, { L"IgnoreChangedSpaces", &Options::ignoreChangedSpaces, IDC_CHANGEDSPACES },
		{ L"IgnoreAllSpaces", &Options::ignoreAllSpaces, IDC_ALLSPACES }, { L"IgnoreRegex", &Options::regexOn, IDC_REGEX },
		{ L"HighlightRegexIgnores", &Options::regexHighlight, IDC_REGEXHIGHLIGHT }, { L"InvertRegex", &Options::regexCompareMatches, IDC_REGEXMATCH },
		{ L"InclRegexNomatchLines", &Options::regexUnmatchedToo, IDC_REGEXUNMATCHED }, { L"NeverMarkIgnored", &Options::neverMarkIgnored, IDC_NEVERMARK },
		{ L"BookmarksAsSync", &Options::bookmarkSync, 0 }, { L"RecompareOnChange", &Options::autoRecompare, 0 }, { L"NavigationBar", &Options::navBar, 0 } };

	void load() {
		wchar_t dir[MAX_PATH] {};
		SendMessageW(npp._nppHandle, NPPM_GETPLUGINSCONFIGDIR, MAX_PATH, (LPARAM)dir);
		file = std::wstring(dir) + L"\\FasterCompare.ini";
		for (const Flag& f : flags) this->*f.value = GetPrivateProfileIntW(L"Compare", f.key, this->*f.value, file.c_str()) != 0;
		similarity = std::clamp((int)GetPrivateProfileIntW(L"Compare", L"Similarity", similarity, file.c_str()), 0, 100);
		if (ignoreAllSpaces) ignoreChangedSpaces = false;
		for (size_t q = 0; q < kRegexHistory; ++q) {
			wchar_t text[2048];
			GetPrivateProfileStringW(L"Regex", std::to_wstring(q).c_str(), L"", text, 2048, file.c_str());
			// stored between bars, because Windows trims spaces and strips quotes
			if (const size_t n = wcslen(text); n > 2) history.emplace_back(text + 1, n - 2);
		}
		if (!history.empty()) regex = history[0];
		try { Rules check(*this, CP_UTF8); } catch (const std::exception&) { regexOn = false; }
	}

	void save() const {
		if (GetFileAttributesW(file.c_str()) == INVALID_FILE_ATTRIBUTES) { // start as UTF-16, or patterns would lose characters
			HANDLE h = CreateFileW(file.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, 0, nullptr);
			DWORD n;
			if (h != INVALID_HANDLE_VALUE) { WriteFile(h, L"\xFEFF", 2, &n, nullptr); CloseHandle(h); }
		}
		for (const Flag& f : flags) WritePrivateProfileStringW(L"Compare", f.key, this->*f.value ? L"1" : L"0", file.c_str());
		WritePrivateProfileStringW(L"Compare", L"Similarity", std::to_wstring(similarity).c_str(), file.c_str());
		for (size_t q = 0; q < kRegexHistory; ++q)
			WritePrivateProfileStringW(L"Regex", std::to_wstring(q).c_str(), q < history.size() ? (L"|" + history[q] + L"|").c_str() : nullptr, file.c_str());
	}
} settings;

INT_PTR CALLBACK optionsProc(HWND dlg, UINT msg, WPARAM wp, LPARAM) {
	auto on = [&](int id) { return IsDlgButtonChecked(dlg, id) == BST_CHECKED; };
	auto enable = [&](int id, bool yes) { EnableWindow(GetDlgItem(dlg, id), yes); };
	auto refresh = [&] {
		for (int id : { IDC_SUBLINE, IDC_CHARS, IDC_SIMILARITY }) enable(id, on(IDC_SUBBLOCK));
		for (int id : { IDC_REGEXHIGHLIGHT, IDC_REGEXTEXT, IDC_REGEXIGNORE, IDC_REGEXMATCH }) enable(id, on(IDC_REGEX));
		enable(IDC_REGEXUNMATCHED, on(IDC_REGEX) && on(IDC_REGEXMATCH));
	};
	switch (msg) {
	case WM_INITDIALOG:
		for (const auto& f : Settings::flags) if (f.control) CheckDlgButton(dlg, f.control, settings.*f.value ? BST_CHECKED : BST_UNCHECKED);
		CheckRadioButton(dlg, IDC_REGEXIGNORE, IDC_REGEXMATCH, settings.regexCompareMatches ? IDC_REGEXMATCH : IDC_REGEXIGNORE);
		SetDlgItemInt(dlg, IDC_SIMILARITY, settings.similarity, FALSE);
		SendDlgItemMessageW(dlg, IDC_SIMILARITY, EM_SETLIMITTEXT, 3, 0);
		for (const auto& r : settings.history) SendDlgItemMessageW(dlg, IDC_REGEXTEXT, CB_ADDSTRING, 0, (LPARAM)r.c_str());
		SendDlgItemMessageW(dlg, IDC_REGEXTEXT, CB_LIMITTEXT, 2000, 0);
		SetDlgItemTextW(dlg, IDC_REGEXTEXT, settings.regex.c_str());
		refresh();
		SendMessageW(npp._nppHandle, NPPM_DARKMODESUBCLASSANDTHEME, 0x0000000B, (LPARAM)dlg); // dmfInit
		return TRUE;
	case WM_COMMAND:
		switch (LOWORD(wp)) {
		case IDC_CHANGEDSPACES: if (on(IDC_CHANGEDSPACES)) CheckDlgButton(dlg, IDC_ALLSPACES, BST_UNCHECKED); return TRUE;
		case IDC_ALLSPACES: if (on(IDC_ALLSPACES)) CheckDlgButton(dlg, IDC_CHANGEDSPACES, BST_UNCHECKED); return TRUE;
		case IDC_SUBBLOCK: case IDC_REGEX: case IDC_REGEXIGNORE: case IDC_REGEXMATCH: refresh(); return TRUE;
		case IDCANCEL: EndDialog(dlg, 0); return TRUE;
		case IDOK: {
			Settings next = settings;
			for (const auto& f : Settings::flags) if (f.control) next.*f.value = on(f.control);
			next.similarity = std::clamp((int)GetDlgItemInt(dlg, IDC_SIMILARITY, nullptr, FALSE), 0, 100);
			wchar_t text[2048] {};
			GetDlgItemTextW(dlg, IDC_REGEXTEXT, text, 2048);
			next.regex = text;
			if (next.regexOn && next.regex.empty()) next.regexOn = false;
			try { Rules check(next, CP_UTF8); }
			catch (const std::exception& e) {
				MessageBoxA(dlg, (std::string("The regex is not valid:\n\n") + e.what()).c_str(), "FasterCompare", MB_OK | MB_ICONWARNING);
				SetFocus(GetDlgItem(dlg, IDC_REGEXTEXT));
				return TRUE;
			}
			if (!next.regex.empty()) {
				std::erase(next.history, next.regex);
				next.history.insert(next.history.begin(), next.regex);
				if (next.history.size() > kRegexHistory) next.history.resize(kRegexHistory);
			}
			settings = next;
			settings.save();
			EndDialog(dlg, 1);
			return TRUE;
		} }
	}
	return FALSE;
}
