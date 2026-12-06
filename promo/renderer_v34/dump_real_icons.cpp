#include "pch.h"

#include <wincodec.h>
#include <cstdio>
#include <filesystem>
#include <string>
#include <vector>

#include "app/Config.h"
#include "core/StringUtil.h"
#include "shell/AppResolver.h"
#include "shell/IconExtractor.h"
#include "ui/MacAppIcons.h"

static bool SaveBgraPng(const std::wstring& path, const IconBitmap& bmp) {
    if (bmp.Empty()) return false;
    winrt::com_ptr<IWICImagingFactory> wic;
    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
                                IID_PPV_ARGS(wic.put()))) ||
        !wic) {
        return false;
    }
    winrt::com_ptr<IWICStream> stream;
    if (FAILED(wic->CreateStream(stream.put()))) return false;
    if (FAILED(stream->InitializeFromFilename(path.c_str(), GENERIC_WRITE))) return false;
    winrt::com_ptr<IWICBitmapEncoder> enc;
    if (FAILED(wic->CreateEncoder(GUID_ContainerFormatPng, nullptr, enc.put()))) return false;
    if (FAILED(enc->Initialize(stream.get(), WICBitmapEncoderNoCache))) return false;
    winrt::com_ptr<IWICBitmapFrameEncode> frame;
    if (FAILED(enc->CreateNewFrame(frame.put(), nullptr))) return false;
    if (FAILED(frame->Initialize(nullptr))) return false;
    if (FAILED(frame->SetSize(static_cast<UINT>(bmp.width), static_cast<UINT>(bmp.height)))) return false;
    WICPixelFormatGUID pf = GUID_WICPixelFormat32bppBGRA;
    if (FAILED(frame->SetPixelFormat(&pf))) return false;
    std::vector<uint8_t> straight(bmp.bgra.size());
    for (size_t i = 0; i + 3 < bmp.bgra.size(); i += 4) {
        const uint8_t a = bmp.bgra[i + 3];
        if (a == 0) {
            straight[i] = straight[i + 1] = straight[i + 2] = straight[i + 3] = 0;
        } else if (a == 255) {
            straight[i] = bmp.bgra[i];
            straight[i + 1] = bmp.bgra[i + 1];
            straight[i + 2] = bmp.bgra[i + 2];
            straight[i + 3] = 255;
        } else {
            straight[i] = static_cast<uint8_t>(std::min<int>(255, (bmp.bgra[i] * 255 + a / 2) / a));
            straight[i + 1] = static_cast<uint8_t>(std::min<int>(255, (bmp.bgra[i + 1] * 255 + a / 2) / a));
            straight[i + 2] = static_cast<uint8_t>(std::min<int>(255, (bmp.bgra[i + 2] * 255 + a / 2) / a));
            straight[i + 3] = a;
        }
    }
    if (FAILED(frame->WritePixels(static_cast<UINT>(bmp.height), static_cast<UINT>(bmp.width * 4),
                                  static_cast<UINT>(straight.size()), straight.data()))) {
        return false;
    }
    if (FAILED(frame->Commit())) return false;
    if (FAILED(enc->Commit())) return false;
    return true;
}

int main() {
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    const std::wstring outDir = L"real_icons";
    std::filesystem::create_directories(outDir);

    const DockConfig cfg = DockConfig::LoadOrCreateDefault();
    const int px = 192;

    FILE* manifest = nullptr;
    _wfopen_s(&manifest, (outDir + L"\\icons.txt").c_str(), L"wb");

    int idx = 0;
    for (const auto& item : cfg.pinned) {
        IconBitmap bmp;
        if (!item.customIcon.empty()) {
            bmp = IconExtractor::ExtractFileImage(item.customIcon, px);
        }
        if (bmp.Empty() && cfg.useMacSystemIcons) {
            bmp = MacAppIcons::TryRenderForTarget(item.target, item.name, px);
        }
        if (bmp.Empty()) {
            bmp = IconExtractor::Extract(item.target, px);
        }
        wchar_t fname[64]{};
        swprintf_s(fname, L"pin_%02d.png", idx);
        const std::wstring full = outDir + L"\\" + fname;
        const bool ok = SaveBgraPng(full, bmp);
        std::printf("[%02d] %s -> %s (%dx%d)\n", idx, Str::ToUtf8(item.name).c_str(), ok ? "OK" : "FAIL",
                    bmp.width, bmp.height);
        if (ok && manifest) {
            const std::string line = Str::ToUtf8(fname) + "|" + Str::ToUtf8(item.name) + "\n";
            fwrite(line.data(), 1, line.size(), manifest);
        }
        ++idx;
    }

    auto dlBmp = MacAppIcons::Render(MacSystemIconKind::DownloadsFolder, px);
    SaveBgraPng(outDir + L"\\mod_downloads.png", dlBmp);
    std::printf("[mod] downloads -> %dx%d\n", dlBmp.width, dlBmp.height);

    auto trBmp = MacAppIcons::Render(MacSystemIconKind::TrashEmpty, px);
    SaveBgraPng(outDir + L"\\mod_trash.png", trBmp);
    std::printf("[mod] trash -> %dx%d\n", trBmp.width, trBmp.height);

    auto finderBmp = MacAppIcons::Render(MacSystemIconKind::Finder, px);
    SaveBgraPng(outDir + L"\\mod_finder.png", finderBmp);

    auto settingsBmp = MacAppIcons::Render(MacSystemIconKind::SystemSettings, px);
    SaveBgraPng(outDir + L"\\mod_settings.png", settingsBmp);

    if (manifest) fclose(manifest);
    CoUninitialize();
    return 0;
}
