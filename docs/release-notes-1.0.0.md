# FasterCompare 1.0.0

First release: a side-by-side compare plugin for 64-bit Notepad++, built to stay fast on very large files.

- Compares a pair of 500 MB files in about 1.3 seconds and a pair of 2 GB files in 5 to 7 seconds on a 2019 laptop
- Navigation bar with every difference; click to jump
- Finds moved lines and highlights what changed within a line
- Can ignore case, spaces, empty lines, line endings, folded or hidden lines, and anything a regex matches
- Bookmarks as sync points, and automatic re-compare while you edit

**Install:** close Notepad++, copy `FasterCompare.dll` from the ZIP into `C:\Program Files\Notepad++\plugins\FasterCompare\`, and start Notepad++ again. See the README for details.

**Good to know:** tested with Notepad++ 8.9.9.1 only. The DLL is not signed, so Windows or your antivirus may ask you to confirm it.
