// Deterministic test-file generator for the compare benchmark.
// gen <outA> <outB> <sizeMB> <unique|repeat|short> <editsPerMillionLines> [shape]
// Shapes: scatter (default), blocks (5000-line blocks cut or inserted), swap (halves exchanged), slice (B is 1% of A,
// from the middle), sparse (B is every 100th line), alldiff (every line modified), unrelated, head (20% new lines on top).
// Edits: 60% modify a line, 20% insert a line, 20% delete a line.
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

static uint64_t mix(uint64_t x) { // splitmix64
	x += 0x9E3779B97F4A7C15ull;
	x = (x ^ (x >> 30)) * 0xBF58476D1CE4E5B9ull;
	x = (x ^ (x >> 27)) * 0x94D049BB133111EBull;
	return x ^ (x >> 31);
}

static int makeLine(char* s, size_t cap, uint64_t id, bool unique) {
	static const char* lvl[] = { "INFO", "WARN", "DEBUG", "ERROR" };
	static const char* mod[] = { "network", "storage", "scheduler", "auth", "render", "parser", "cache", "worker" };
	const uint64_t h = mix(id);
	if (unique)
		return snprintf(s, cap, "%010llu %s [%s] request %08x finished in %u ms, status=%u\r\n",
			(unsigned long long)id, lvl[h & 3], mod[(h >> 2) & 7], (unsigned)(h >> 32), (unsigned)(h >> 8) % 5000, 200 + (unsigned)(h >> 24) % 300);
	return snprintf(s, cap, "%s [%s] request %08x finished in %u ms, status=%u\r\n",
		lvl[h & 3], mod[(h >> 2) & 7], (unsigned)(h >> 32), (unsigned)(h >> 8) % 5000, 200 + (unsigned)(h >> 24) % 300);
}

static int shaped(char** v) {
	FILE* a = fopen(v[1], "wb"); FILE* b = fopen(v[2], "wb");
	if (!a || !b) { perror("open"); return 1; }
	setvbuf(a, nullptr, _IOFBF, 1 << 22); setvbuf(b, nullptr, _IOFBF, 1 << 22);
	const std::string kind = v[4], shape = v[6];
	const uint64_t ppm = strtoull(v[5], nullptr, 10);
	const uint64_t L = (strtoull(v[3], nullptr, 10) << 20) / (kind == "short" ? 4 : kind == "unique" ? 76 : 65);
	uint64_t planted = 0; // edits made (deleted + inserted lines): an upper bound on the minimal diff
	char s[256];
	auto line = [&](FILE* f, uint64_t i) {
		int n;
		if (kind == "short") n = snprintf(s, sizeof s, "%c%s\r\n", "{};x /"[mix(i ^ 0xABCD) % 6], mix(i) & 1 ? "" : "}");
		else n = makeLine(s, sizeof s, kind == "unique" ? i : mix(i ^ 0xABCD) % 2000, kind == "unique");
		if (fwrite(s, 1, n, f) != (size_t)n) { perror("write"); exit(1); }
	};
	auto fresh = [&](uint64_t i) { fprintf(b, "new line %016llx\r\n", (unsigned long long)mix(i ^ 0xF00D)); ++planted; };
	auto edited = [&](uint64_t i) { if (mix(i ^ 0x5EED) % 1000000 < ppm) { fresh(i); ++planted; } else line(b, i); };
	for (uint64_t i = 0; i < L; ++i) line(a, i);
	if (shape == "head") for (uint64_t i = 0; i < L / 5; ++i) fresh(~i);
	if (shape == "swap") { for (uint64_t i = L / 2; i < L; ++i) edited(i); for (uint64_t i = 0; i < L / 2; ++i) edited(i); planted += L / 2 * 2; }
	else for (uint64_t i = 0; i < L; ++i) {
		if (shape == "blocks" && mix(i ^ 0xB10C) % 100000 == 0) {
			if (mix(i) & 1) { const uint64_t n = i + 5000 < L ? 5000 : L - i; planted += n; i += n - 1; continue; }
			for (uint64_t q = 0; q < 5000; ++q) line(b, mix(i) / 2 + q);
			planted += 5000;
		}
		if (shape == "slice" && (i < L / 2 || i >= L / 2 + L / 100)) { ++planted; continue; }
		if (shape == "sparse" && i % 100) { ++planted; continue; }
		if (shape == "alldiff") { fputc('x', b); line(b, i); planted += 2; continue; }
		if (shape == "unrelated") { fresh(i); ++planted; continue; }
		edited(i);
	}
	if (fclose(a) || fclose(b)) { perror("close"); return 1; }
	printf("lines=%llu planted_edits=%llu\n", (unsigned long long)L, (unsigned long long)planted);
	return 0;
}

int main(int c, char** v) {
	if (c < 6) { fprintf(stderr, "usage: gen outA outB sizeMB unique|repeat|short editsPerMillion [shape]\n"); return 2; }
	if (c > 6 && strcmp(v[6], "scatter")) return shaped(v);
	FILE* a = fopen(v[1], "wb"); FILE* b = fopen(v[2], "wb");
	if (!a || !b) { perror("open"); return 1; }
	setvbuf(a, nullptr, _IOFBF, 1 << 22); setvbuf(b, nullptr, _IOFBF, 1 << 22);
	const uint64_t target = strtoull(v[3], nullptr, 10) << 20, ppm = strtoull(v[5], nullptr, 10);
	const bool unique = !strcmp(v[4], "unique");
	uint64_t bytes = 0, lines = 0, mod = 0, ins = 0, del = 0;
	char s[256], t[256];
	for (; bytes < target; ++lines) {
		const uint64_t id = unique ? lines : mix(lines ^ 0xABCD) % 2000; // repeat: only 2000 distinct lines
		const int n = makeLine(s, sizeof s, id, unique);
		if (fwrite(s, 1, n, a) != (size_t)n) { perror("write"); return 1; }
		bytes += n;
		const uint64_t r = mix(lines ^ 0x5EED);
		if (r % 1000000 >= ppm) { fwrite(s, 1, n, b); continue; }
		const unsigned k = (r >> 40) % 10;
		if (k < 6) { // modify: change the status number at the end
			++mod;
			const int m = snprintf(t, sizeof t, "%.*s9%03u\r\n", n - 5, s, (unsigned)(r >> 44) % 1000);
			fwrite(t, 1, m, b);
		} else if (k < 8) {
			++ins;
			fwrite(s, 1, n, b);
			const int m = snprintf(t, sizeof t, "inserted line %016llx\r\n", (unsigned long long)r);
			fwrite(t, 1, m, b);
		} else ++del;
	}
	if (fclose(a) || fclose(b)) { perror("close"); return 1; }
	printf("lines=%llu modified=%llu inserted=%llu deleted=%llu\n", (unsigned long long)lines,
		(unsigned long long)mod, (unsigned long long)ins, (unsigned long long)del);
}
