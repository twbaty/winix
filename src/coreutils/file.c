/*
 * file — identify a file's type by its contents, not its name
 *
 * Usage: file [-b] [-i|--mime] [--version] [--help] FILE ...
 *   -b          brief: omit the "pathname:" prefix
 *   -i, --mime  print a MIME type instead of a prose description
 *
 * Output: "pathname: description" (POSIX form). Identification is by magic
 * bytes first, then an HTML/XML/shebang check, then a text-vs-data heuristic.
 * Because it inspects content, a file is reported by what it *is* even when
 * its extension lies (e.g. an HTML page saved as .png).
 *
 * Exit: 0 if every operand was described; >0 if any file could not be opened.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <sys/stat.h>

#define VERSION "1.0"
#define SNIFF   8192          /* bytes read from the head of the file */

static int g_brief = 0;
static int g_mime  = 0;

static void usage(const char *prog) {
    fprintf(stderr,
        "usage: %s [-b] [-i|--mime] [FILE ...]\n\n"
        "Identify each FILE's type from its contents.\n\n"
        "  -b          brief; do not prepend the file name\n"
        "  -i, --mime  report a MIME type instead of a description\n"
        "      --version\n"
        "      --help\n",
        prog);
}

/* A magic signature: bytes at a fixed offset, with prose + MIME labels. */
struct magic {
    size_t        off;
    const unsigned char *sig;
    size_t        len;
    const char   *desc;
    const char   *mime;
};

#define S(x) (const unsigned char *)(x), sizeof(x) - 1

static const struct magic MAGIC[] = {
    { 0, S("\x89PNG\r\n\x1a\n"),        "PNG image data",                    "image/png" },
    { 0, S("\xff\xd8\xff"),             "JPEG image data",                   "image/jpeg" },
    { 0, S("GIF87a"),                   "GIF image data",                    "image/gif" },
    { 0, S("GIF89a"),                   "GIF image data",                    "image/gif" },
    { 0, S("BM"),                       "PC bitmap (BMP) image data",        "image/bmp" },
    { 0, S("\x00\x00\x01\x00"),         "MS Windows icon resource",          "image/vnd.microsoft.icon" },
    { 0, S("%PDF-"),                    "PDF document",                      "application/pdf" },
    { 0, S("PK\x03\x04"),               "Zip archive data",                  "application/zip" },
    { 0, S("PK\x05\x06"),               "Zip archive data (empty)",          "application/zip" },
    { 0, S("\x1f\x8b"),                 "gzip compressed data",              "application/gzip" },
    { 0, S("BZh"),                      "bzip2 compressed data",             "application/x-bzip2" },
    { 0, S("\xfd""7zXZ\x00"),           "XZ compressed data",                "application/x-xz" },
    { 0, S("\x28\xb5\x2f\xfd"),         "Zstandard compressed data",         "application/zstd" },
    { 0, S("7z\xbc\xaf\x27\x1c"),       "7-zip archive data",                "application/x-7z-compressed" },
    { 0, S("Rar!\x1a\x07"),             "RAR archive data",                  "application/x-rar" },
    { 0, S("\x7f""ELF"),                "ELF executable",                    "application/x-executable" },
    { 0, S("MZ"),                       "MS-DOS/PE executable",              "application/x-dosexec" },
    { 0, S("\xca\xfe\xba\xbe"),         "Mach-O / Java class data",          "application/octet-stream" },
    { 0, S("\xfe\xed\xfa\xce"),         "Mach-O executable",                 "application/x-mach-binary" },
    { 0, S("\x00""asm"),                "WebAssembly (wasm) binary",         "application/wasm" },
    { 0, S("OggS"),                     "Ogg data",                          "audio/ogg" },
    { 0, S("fLaC"),                     "FLAC audio data",                   "audio/flac" },
    { 0, S("ID3"),                      "MP3 audio with ID3 tag",            "audio/mpeg" },
    { 0, S("RIFF"),                     "RIFF data (WAV/AVI/WEBP)",          "application/octet-stream" },
    { 0, S("SQLite format 3\x00"),      "SQLite 3.x database",               "application/vnd.sqlite3" },
    { 4, S("ftyp"),                     "ISO Media (MP4/MOV) data",          "video/mp4" },
    { 0, S("<?xml"),                    "XML document text",                 "text/xml" },
    { 0, S("{\\rtf"),                   "Rich Text Format data",             "text/rtf" },
    { 0, S("\xef\xbb\xbf"),             "UTF-8 Unicode (with BOM) text",     "text/plain; charset=utf-8" },
    { 0, S("\xff\xfe"),                 "UTF-16 (LE) Unicode text",          "text/plain; charset=utf-16le" },
    { 0, S("\xfe\xff"),                 "UTF-16 (BE) Unicode text",          "text/plain; charset=utf-16be" },
};

/* Skip a UTF-8 BOM and leading ASCII whitespace for text-shape probes. */
static size_t skip_ws(const unsigned char *b, size_t n) {
    size_t i = 0;
    if (n >= 3 && b[0] == 0xef && b[1] == 0xbb && b[2] == 0xbf) i = 3;
    while (i < n && (b[i] == ' ' || b[i] == '\t' || b[i] == '\r' || b[i] == '\n')) i++;
    return i;
}

/* Case-insensitive match of needle at b+i. */
static int imatch(const unsigned char *b, size_t n, size_t i, const char *needle) {
    size_t k = 0;
    for (; needle[k]; k++) {
        if (i + k >= n) return 0;
        if (tolower(b[i + k]) != tolower((unsigned char)needle[k])) return 0;
    }
    return 1;
}

static int looks_like_html(const unsigned char *b, size_t n) {
    size_t i = skip_ws(b, n);
    return imatch(b, n, i, "<!doctype html") || imatch(b, n, i, "<html")
        || imatch(b, n, i, "<head")          || imatch(b, n, i, "<!--")
        || imatch(b, n, i, "<script")        || imatch(b, n, i, "<meta");
}

static int looks_like_shebang(const unsigned char *b, size_t n) {
    return n >= 2 && b[0] == '#' && b[1] == '!';
}

/* Classify the head as text and, if so, say which flavour. NULL => not text. */
static const char *text_kind(const unsigned char *b, size_t n) {
    int hi = 0;
    for (size_t i = 0; i < n; i++) {
        unsigned char c = b[i];
        if (c == '\0') return NULL;                 /* NUL => treat as binary */
        if (c >= 0x80) { hi = 1; continue; }
        if (c < 0x09 || (c > 0x0d && c < 0x20)) return NULL;  /* stray control */
    }
    return hi ? "UTF-8 Unicode text" : "ASCII text";
}

/* Describe one open file. Fills desc/mime; returns the printed phrase. */
static const char *identify(FILE *fp) {
    static char out[64];
    unsigned char buf[SNIFF];
    size_t n = fread(buf, 1, sizeof(buf), fp);

    if (n == 0) return g_mime ? "inode/x-empty" : "empty";

    for (size_t m = 0; m < sizeof(MAGIC) / sizeof(MAGIC[0]); m++) {
        const struct magic *e = &MAGIC[m];
        if (n >= e->off + e->len && memcmp(buf + e->off, e->sig, e->len) == 0)
            return g_mime ? e->mime : e->desc;
    }
    if (looks_like_html(buf, n))    return g_mime ? "text/html"          : "HTML document text";
    if (looks_like_shebang(buf, n)) return g_mime ? "text/x-script"      : "script text executable";

    const char *t = text_kind(buf, n);
    if (t) {
        if (g_mime) return "text/plain";
        snprintf(out, sizeof(out), "%s", t);
        return out;
    }
    return g_mime ? "application/octet-stream" : "data";
}

static int describe(const char *path) {
    struct stat st;
    const char *phrase;

    if (stat(path, &st) == 0 && (st.st_mode & S_IFMT) == S_IFDIR)
        phrase = g_mime ? "inode/directory" : "directory";
    else {
        FILE *fp = fopen(path, "rb");
        if (!fp) {
            if (g_brief) printf("cannot open\n");
            else         printf("%s: cannot open (No such file or directory)\n", path);
            return 1;
        }
        phrase = identify(fp);
        fclose(fp);
    }
    if (g_brief) printf("%s\n", phrase);
    else         printf("%s: %s\n", path, phrase);
    return 0;
}

int main(int argc, char *argv[]) {
    int argi = 1;

    for (; argi < argc && argv[argi][0] == '-' && argv[argi][1]; argi++) {
        const char *a = argv[argi];
        if (!strcmp(a, "--version")) { printf("file %s (Winix)\n", VERSION); return 0; }
        if (!strcmp(a, "--help"))    { usage(argv[0]); return 0; }
        if (!strcmp(a, "--mime"))    { g_mime = 1; continue; }
        if (!strcmp(a, "--"))        { argi++; break; }
        if (a[0] == '-' && a[1] != '-') {          /* combined short flags: -bi */
            for (size_t k = 1; a[k]; k++) {
                if (a[k] == 'b')      g_brief = 1;
                else if (a[k] == 'i') g_mime  = 1;
                else { fprintf(stderr, "file: invalid option -- '%c'\n", a[k]); return 1; }
            }
            continue;
        }
        fprintf(stderr, "file: unrecognized option '%s'\n", a);
        return 1;
    }

    if (argi >= argc) { usage(argv[0]); return 1; }

    int rc = 0;
    for (int i = argi; i < argc; i++)
        rc |= describe(argv[i]);
    return rc;
}
