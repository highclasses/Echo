// Build helper: renders the Echo logo into res/echo.ico (PNG entries) and res/logo.png.
// Usage: makeicon.exe <out.ico> <out.png>
#include "../src/gdip.h"
#include <cstdio>

using namespace Gdiplus;

static bool PngClsid(CLSID& out) {
    UINT num = 0, size = 0;
    GetImageEncodersSize(&num, &size);
    std::vector<BYTE> buf(size);
    auto* enc = reinterpret_cast<ImageCodecInfo*>(buf.data());
    GetImageEncoders(num, size, enc);
    for (UINT i = 0; i < num; i++)
        if (wcscmp(enc[i].MimeType, L"image/png") == 0) { out = enc[i].Clsid; return true; }
    return false;
}

static std::string RenderPng(int size, bool tile, const CLSID& png) {
    Bitmap bmp(size, size, PixelFormat32bppARGB);
    {
        Graphics g(&bmp);
        g.Clear(Color(0, 0, 0, 0));
        DrawLogo(g, 0, 0, (float)size, tile);
    }
    IStream* s = nullptr;
    CreateStreamOnHGlobal(nullptr, TRUE, &s);
    bmp.Save(s, &png, nullptr);
    STATSTG st{};
    s->Stat(&st, STATFLAG_NONAME);
    std::string out((size_t)st.cbSize.QuadPart, '\0');
    LARGE_INTEGER zero{};
    s->Seek(zero, STREAM_SEEK_SET, nullptr);
    ULONG got = 0;
    s->Read(out.data(), (ULONG)out.size(), &got);
    s->Release();
    return out;
}

int wmain(int argc, wchar_t** argv) {
    if (argc < 3) { fwprintf(stderr, L"usage: makeicon <out.ico> <out.png>\n"); return 1; }
    ULONG_PTR token;
    GdiplusStartupInput in;
    GdiplusStartup(&token, &in, nullptr);
    CLSID png;
    if (!PngClsid(png)) return 1;

    const int sizes[] = { 16, 20, 24, 32, 40, 48, 64, 128, 256 };
    const int n = sizeof(sizes) / sizeof(sizes[0]);
    std::vector<std::string> imgs;
    for (int s : sizes) imgs.push_back(RenderPng(s, true, png));

    std::string ico;
    auto u16 = [&](uint16_t v) { ico.append(reinterpret_cast<char*>(&v), 2); };
    auto u32 = [&](uint32_t v) { ico.append(reinterpret_cast<char*>(&v), 4); };
    u16(0); u16(1); u16((uint16_t)n);
    uint32_t offset = 6 + 16 * n;
    for (int i = 0; i < n; i++) {
        ico += (char)(sizes[i] >= 256 ? 0 : sizes[i]);
        ico += (char)(sizes[i] >= 256 ? 0 : sizes[i]);
        ico += (char)0; ico += (char)0;
        u16(1); u16(32);
        u32((uint32_t)imgs[i].size());
        u32(offset);
        offset += (uint32_t)imgs[i].size();
    }
    for (auto& s : imgs) ico += s;

    FILE* f = _wfopen(argv[1], L"wb");
    if (!f) return 1;
    fwrite(ico.data(), 1, ico.size(), f);
    fclose(f);

    std::string big = RenderPng(512, true, png);
    f = _wfopen(argv[2], L"wb");
    if (!f) return 1;
    fwrite(big.data(), 1, big.size(), f);
    fclose(f);

    GdiplusShutdown(token);
    return 0;
}
