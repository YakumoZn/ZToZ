#include "text_source.h"
#include "settings.h"
#include <gdiplus.h>
#include <vector>
#include <string>
#include <memory>
#include <fstream>
#include <iterator>
#include <cmath>
#include <cstdint>

#pragma comment(lib, "gdiplus.lib")

using namespace Gdiplus;

namespace z2z {

static std::wstring utf8_to_w(const std::string& s) { return wide_from_utf8(s); }

static bool read_utf8_file(const std::wstring& path, std::string& out) {
    std::ifstream ifs(path, std::ios::binary);
    if (!ifs) return false;
    std::string data((std::istreambuf_iterator<char>(ifs)), std::istreambuf_iterator<char>());
    // 去掉 UTF-8 BOM
    if (data.size() >= 3 && (unsigned char)data[0] == 0xEF &&
        (unsigned char)data[1] == 0xBB && (unsigned char)data[2] == 0xBF)
        data.erase(0, 3);
    out = std::move(data);
    return true;
}

static int font_style(const TextProps& p) {
    int s = FontStyleRegular;
    if (p.bold) s |= FontStyleBold;
    if (p.italic) s |= FontStyleItalic;
    return s;
}

static Gdiplus::Color to_color(const float c[4]) {
    auto cl = [](float v) { return v < 0.0f ? 0 : (v > 1.0f ? 255 : (int)(v * 255.0f + 0.5f)); };
    return Gdiplus::Color((BYTE)cl(c[3]), (BYTE)cl(c[0]), (BYTE)cl(c[1]), (BYTE)cl(c[2]));
}

static void split_lines(const std::wstring& s, std::vector<std::wstring>& out) {
    out.clear();
    size_t start = 0;
    while (true) {
        size_t nl = s.find(L'\n', start);
        if (nl == std::wstring::npos) { out.push_back(s.substr(start)); break; }
        out.push_back(s.substr(start, nl - start));
        start = nl + 1;
    }
}

void TextSource::release() {
    if (texture) { texture->Release(); texture = nullptr; }
    if (tex) { tex->Release(); tex = nullptr; }
    width = height = 0;
}

void TextSource::ensure_updated(ID3D11DeviceContext* ctx, const TextProps& p) {
    if (!ctx) return;

    std::string effective = p.text;
    if (p.read_from_file && !p.file_path.empty()) {
        ULONGLONG now = GetTickCount64();
        if (!have_mtime_ || now - last_poll_ms_ >= 1000) {
            last_poll_ms_ = now;
            std::wstring wpath = wide_from_utf8(p.file_path);
            WIN32_FILE_ATTRIBUTE_DATA attr{};
            if (GetFileAttributesExW(wpath.c_str(), GetFileExInfoStandard, &attr)) {
                FILETIME m = attr.ftLastWriteTime;
                if (!have_mtime_ || CompareFileTime(&m, &last_mtime_) != 0) {
                    last_mtime_ = m;
                    have_mtime_ = true;
                    std::string content;
                    if (read_utf8_file(wpath, content)) loaded_text_ = std::move(content);
                }
            }
        }
        effective = loaded_text_;
    }

    // 内容 + 样式 + 文件 mtime 组成签名，变化才重绘
    std::string sig;
    sig.reserve(effective.size() + p.file_path.size() + 128);
    sig += effective; sig.push_back('\x1f');
    sig += p.font_name; sig.push_back('\x1f');
    sig += std::to_string(p.font_size); sig.push_back('\x1f');
    sig += std::to_string(font_style(p)); sig.push_back('\x1f');
    for (int i = 0; i < 4; ++i) { sig += std::to_string(p.color[i]); sig.push_back(','); }
    sig.push_back('\x1f');
    sig += p.antialias ? '1' : '0';
    sig += std::to_string(p.align); sig.push_back('\x1f');
    sig += p.outline ? '1' : '0';
    sig += std::to_string(p.outline_size);
    for (int i = 0; i < 4; ++i) { sig += std::to_string(p.outline_color[i]); sig.push_back(','); }
    sig.push_back('\x1f');
    for (int i = 0; i < 4; ++i) { sig += std::to_string(p.bg_color[i]); sig.push_back(','); }
    sig.push_back('\x1f');
    sig += p.read_from_file ? '1' : '0';
    sig += p.file_path;
    sig.push_back('\x1f');
    sig += p.custom_extents ? '1' : '0';
    sig += std::to_string(p.extents_w);
    sig += std::to_string(p.extents_h);
    sig += p.word_wrap ? '1' : '0';

    if (sig == sig_ && tex) return;
    sig_ = sig;
    render(ctx, effective, p);
}

void TextSource::render(ID3D11DeviceContext* ctx, const std::string& effective_text, const TextProps& p) {
    std::wstring wtext = utf8_to_w(effective_text);
    std::wstring wfont = utf8_to_w(p.font_name);

    // 字体族（不可用则回退常见字体）
    std::wstring fam = wfont;
    if (!Gdiplus::FontFamily(fam.c_str()).IsAvailable()) {
        fam = L"Microsoft YaHei";
        if (!Gdiplus::FontFamily(fam.c_str()).IsAvailable()) {
            fam = L"Arial";
            if (!Gdiplus::FontFamily(fam.c_str()).IsAvailable()) fam = L"Tahoma";
        }
    }
    Gdiplus::FontFamily ff(fam.c_str());
    int style = font_style(p);
    Gdiplus::Font font(&ff, (REAL)p.font_size, style, UnitPixel);

    Gdiplus::Bitmap tmp(1, 1, PixelFormat32bppARGB);
    Graphics mg(&tmp);
    mg.SetPageUnit(UnitPixel);
    REAL line_h = font.GetHeight(&mg);
    if (line_h < 1.0f) line_h = 1.0f;

    const float pad = 6.0f;   // 每边安全边距（总留白 ≥6px，防贴边裁切）

    // 1) 按硬换行拆分
    std::vector<std::wstring> hard;
    split_lines(wtext, hard);
    if (hard.empty()) hard.push_back(L"");

    // 2) 自定义文本区 + 自动换行：按词贪婪换行
    std::vector<std::wstring> lines;
    if (p.custom_extents && p.word_wrap && p.extents_w > 0) {
        REAL wrap_w = (REAL)p.extents_w - pad * 2.0f;
        if (wrap_w < 1.0f) wrap_w = 1.0f;
        for (auto& seg : hard) {
            std::wstring cur;
            size_t i = 0, n = seg.size();
            while (i <= n) {
                size_t j = seg.find(L' ', i);
                if (j == std::wstring::npos) j = n;
                std::wstring word = seg.substr(i, j - i);
                std::wstring test = cur.empty() ? word : cur + L" " + word;
                Gdiplus::RectF mb;
                mg.MeasureString(test.c_str(), -1, &font, Gdiplus::PointF(0, 0), &mb);
                if (mb.Width <= wrap_w || cur.empty()) cur = test;
                else { lines.push_back(cur); cur = word; }
                if (j == n) break;
                i = j + 1;
            }
            lines.push_back(cur);
        }
    } else {
        lines = hard;
    }
    if (lines.empty()) lines.push_back(L"");

    Gdiplus::StringFormat fmt;
    fmt.SetAlignment(StringAlignmentNear);
    fmt.SetLineAlignment(StringAlignmentNear);
    fmt.SetFormatFlags(StringFormatFlagsNoWrap);

    // 3) 构造每行 GraphicsPath（原点处）并测量宽度/自然宽度
    std::vector<std::unique_ptr<Gdiplus::GraphicsPath>> paths(lines.size());
    std::vector<REAL> widths(lines.size());
    REAL natural_w = 1.0f;
    {
        REAL y = 0.0f;
        for (size_t i = 0; i < lines.size(); ++i) {
            paths[i] = std::make_unique<Gdiplus::GraphicsPath>();
            paths[i]->AddString(lines[i].c_str(), -1, &ff, style, (REAL)p.font_size, Gdiplus::PointF(0, y), &fmt);
            RectF b;
            paths[i]->GetBounds(&b);
            widths[i] = b.Width;
            if (b.Width > natural_w) natural_w = b.Width;
            y += line_h;
        }
    }

    // 描边笔（用于 DrawPath 与 GetBounds 精确几何包围盒）
    std::unique_ptr<Gdiplus::Pen> open;
    if (p.outline && p.outline_size > 0) {
        open = std::make_unique<Gdiplus::Pen>(to_color(p.outline_color), (REAL)p.outline_size * 2.0f);
        open->SetLineJoin(LineJoinRound);
    }

    // 4) 对齐 + 内缩变换（自定义文本区左缘内缩 pad）
    REAL content_w = p.custom_extents ? ((REAL)p.extents_w - pad * 2.0f) : natural_w;
    if (content_w < 1.0f) content_w = 1.0f;
    for (size_t i = 0; i < lines.size(); ++i) {
        REAL dx = 0.0f;
        if (p.align == 1) dx = (content_w - widths[i]) * 0.5f;
        else if (p.align == 2) dx = (content_w - widths[i]);
        if (p.custom_extents) dx += pad;
        if (dx != 0.0f) {
            Gdiplus::Matrix m(1.0f, 0.0f, 0.0f, 1.0f, dx, 0.0f);
            paths[i]->Transform(&m);
        }
    }

    // 5) 所有实际笔画（含斜体/中文外溢/描边）的精确几何包围盒
    RectF ub; bool have = false;
    for (size_t i = 0; i < lines.size(); ++i) {
        RectF b;
        paths[i]->GetBounds(&b, nullptr, open.get());
        if (!have) { ub = b; have = true; }
        else {
            REAL x1 = ub.X < b.X ? ub.X : b.X;
            REAL y1 = ub.Y < b.Y ? ub.Y : b.Y;
            REAL x2 = (ub.X + ub.Width) > (b.X + b.Width) ? (ub.X + ub.Width) : (b.X + b.Width);
            REAL y2 = (ub.Y + ub.Height) > (b.Y + b.Height) ? (ub.Y + ub.Height) : (b.Y + b.Height);
            ub = RectF(x1, y1, x2 - x1, y2 - y1);
        }
    }

    // 6) 位图尺寸：自适应按精确包围盒，自定义文本区固定 extents
    int w, h;
    if (p.custom_extents) {
        w = p.extents_w > 0 ? p.extents_w : 1;
        h = p.extents_h > 0 ? p.extents_h : 1;
    } else {
        w = (int)std::ceil(ub.Width + pad * 2.0f);
        h = (int)std::ceil(ub.Height + pad * 2.0f);
    }
    if (w < 1) w = 1; if (h < 1) h = 1;
    if (w > 16384) w = 16384; if (h > 16384) h = 16384;

    Gdiplus::Bitmap bmp(w, h, PixelFormat32bppARGB);
    Graphics g(&bmp);
    g.SetPageUnit(UnitPixel);
    g.SetTextRenderingHint(TextRenderingHintAntiAliasGridFit);
    g.SetSmoothingMode(p.antialias ? SmoothingModeAntiAlias : SmoothingModeNone);
    g.Clear(Gdiplus::Color(0, 0, 0, 0));

    // 背景（默认透明 alpha=0 不绘制）
    if (p.bg_color[3] > 0.001f) {
        Gdiplus::SolidBrush bg(to_color(p.bg_color));
        g.FillRectangle(&bg, 0, 0, w, h);
    }

    // 7) 自适应模式整体平移到安全边距内（自定义文本区已按 pad 内缩，直接绘制）
    if (!p.custom_extents) {
        Gdiplus::Matrix tr(1.0f, 0.0f, 0.0f, 1.0f, -ub.X + pad, -ub.Y + pad);
        for (size_t i = 0; i < lines.size(); ++i) paths[i]->Transform(&tr);
    }

    for (size_t i = 0; i < lines.size(); ++i) {
        if (p.outline && open)
            g.DrawPath(open.get(), paths[i].get());
        Gdiplus::SolidBrush brush(to_color(p.color));
        g.FillPath(&brush, paths[i].get());
    }

    // 读取像素并预乘 Alpha（GDI+ 32bppARGB 内存序 B,G,R,A → 0xAARRGGBB 预乘）
    Gdiplus::Rect rc(0, 0, w, h);
    BitmapData bd{};
    if (bmp.LockBits(&rc, ImageLockModeRead, PixelFormat32bppARGB, &bd) != Gdiplus::Ok) return;

    std::vector<uint32_t> px((size_t)w * h);
    for (int row = 0; row < h; ++row) {
        const uint8_t* src = (const uint8_t*)bd.Scan0 + (size_t)row * bd.Stride;
        uint32_t* dst = px.data() + (size_t)row * w;
        for (int col = 0; col < w; ++col) {
            uint32_t a = src[col * 4 + 3];
            uint32_t r = src[col * 4 + 2] * a / 255;
            uint32_t g = src[col * 4 + 1] * a / 255;
            uint32_t b = src[col * 4 + 0] * a / 255;
            dst[col] = (a << 24) | (r << 16) | (g << 8) | b;
        }
    }
    bmp.UnlockBits(&bd);

    ID3D11Device* dev = nullptr;
    ctx->GetDevice(&dev);
    if (!dev) return;

    if (tex) { tex->Release(); tex = nullptr; }
    if (texture) { texture->Release(); texture = nullptr; }

    D3D11_TEXTURE2D_DESC td{};
    td.Width = (UINT)w; td.Height = (UINT)h; td.MipLevels = 1; td.ArraySize = 1;
    td.Format = DXGI_FORMAT_B8G8R8A8_UNORM;   // 内存 B,G,R,A 与 GDI+ 一致（预乘）
    td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_DEFAULT;
    td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    D3D11_SUBRESOURCE_DATA init{};
    init.pSysMem = px.data();
    init.SysMemPitch = (UINT)w * 4;
    if (SUCCEEDED(dev->CreateTexture2D(&td, &init, &tex)))
        dev->CreateShaderResourceView(tex, nullptr, &texture);
    dev->Release();

    width = w; height = h;
}

} // namespace z2z
