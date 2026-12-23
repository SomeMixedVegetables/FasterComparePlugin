# FasterCompare

A Notepad++ plugin that compares two files side by side, built to stay fast on very large files (500 MB to 2 GB).

## Install

You need 64-bit Notepad++. FasterCompare was tested with version 8.9.9.1; older versions have not been tried.

1. Download `FasterCompare-<version>-x64.zip` from the Releases page.
2. Close Notepad++.
3. Create the folder `C:\Program Files\Notepad++\plugins\FasterCompare` and copy `FasterCompare.dll` from the ZIP into it. The folder must have exactly this name.
4. Start Notepad++. The commands are under **Plugins > FasterCompare**.

If the plugin does not show up, right-click `FasterCompare.dll`, choose **Properties**, tick **Unblock** if it is there, and start Notepad++ again.

To update, replace the DLL while Notepad++ is closed. To uninstall, delete the folder.

## Use

Open two files and choose **Plugins > FasterCompare > Compare**. The current file is compared with the one in the other view, or else with the previous tab. To pick the pair yourself, choose **Set as First to Compare** in the older file, then **Compare** in the newer one.

| Command | What it does |
|---|---|
| Compare | Compares two files, or the same two again |
| Set as First to Compare | Marks the current file as the old one for the next compare |
| Clear Compare | Removes the colours and blank rows |
| Next / Previous Difference | Jumps between differences |
| Compare Options... | What to detect and what to ignore |
| Use Bookmarks as Sync Points | Lines up the first bookmark in one file with the first in the other, and so on |
| Auto Re-Compare on Change | Compares again shortly after you stop typing |
| Navigation Bar | Shows or hides the panel with all differences; click it to jump |

Lines are green when added, red when removed, yellow when changed (with the changed parts highlighted) and blue when moved. Grey rows are blank space that keeps the two sides lined up.

### Options

- **Detect:** moved lines, changed lines within a block, moves within a line, single characters
- **Ignore:** folded, hidden or empty lines, upper and lower case, line endings, changed or all spaces
- **Regex:** ignore what a pattern matches, or compare only what it matches
- **Display:** how similar two lines must be to count as changed, and whether ignored lines are coloured

Settings are kept in `FasterCompare.ini` in the Notepad++ plugin configuration folder.

## Speed

Time to compare and show the result with default options, not counting the time Notepad++ takes to open the files:

| Pair of files | FasterCompare | ComparePlus 3.1.0 |
|---|---|---|
| 500 MB, 1% of lines edited | about 1.3 s | 39 s |
| 1 GB, 1% of lines edited | about 3 s | 113 s |
| 2 GB, 1% of lines edited | 5 to 7 s | 227 s |

Measured with generated log files on a laptop with an Intel i7-8665U and 16 GB of memory. Your files and computer will give other numbers. `bench/` has the tools used.

## Limits

- 64-bit Notepad++ only.
- Large files need memory: comparing a pair of 1 GB files took about 3 GB, and a pair of 2 GB files about 6 GB, including Notepad++ itself.
- Ignoring regex matches is much slower than the other options: about 15 s for a pair of 500 MB files.
- After typing or folding on one side, nearby rows can be out of line until you compare again. Scrolling stays in step.
- One comparison at a time.

## Build

With Visual Studio and its C++ tools installed:

```powershell
.\tools\build.ps1      # build\FasterCompare.dll
.\tools\release.ps1    # release\FasterCompare-<version>-x64.zip
```

## Licence

GNU General Public License v3, see [LICENSE](LICENSE). Includes [Boost.Regex](third_party/boost_regex) (Boost Software License 1.0) and header files from Notepad++ and Scintilla. The options and the navigation bar follow the design of [ComparePlus](https://github.com/pnedev/comparePlus).
