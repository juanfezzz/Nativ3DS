// Screenshots of the suspended program, as JPEG pictures on the SD card where the Nintendo 3DS
// Camera keeps its photos (DCIM/100NIN03/HNI_0001.JPG, ...). On the console Y in the HOME Menu sent
// the picture to Nintendo 3DS Image Share, a service closed in 2018: here it is kept on the SD.
// Written with the Windows Imaging Component (no other library).
#pragma once

#include <windows.h>
#include <wincodec.h>

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <string>
#include <vector>

namespace screenshot {

// The next free name in the folder: one more than the highest HNI_nnnn there
inline std::filesystem::path next_name(const std::filesystem::path &folder) {
    int highest = 0;
    std::error_code ec;
    for (const auto &entry : std::filesystem::directory_iterator(folder, ec)) {
        const std::string name = entry.path().filename().string();
        int n = 0;
        if (std::sscanf(name.c_str(), "HNI_%4d", &n) == 1 && n > highest) highest = n;
    }
    char name[32];
    std::snprintf(name, sizeof name, "HNI_%04d.JPG", highest + 1);
    return folder / name;
}

// The EXIF date (DateTime and DateTimeOriginal, local time): the Camera's album sorts and labels the
// pictures by it; without it they went under 01/01/1900
inline void write_date(IWICBitmapFrameEncode *frame) {
    IWICMetadataQueryWriter *writer = nullptr;
    if (FAILED(frame->GetMetadataQueryWriter(&writer))) return;
    SYSTEMTIME now;
    GetLocalTime(&now);
    char date[20];
    std::snprintf(date, sizeof date, "%04u:%02u:%02u %02u:%02u:%02u", now.wYear, now.wMonth, now.wDay, now.wHour,
                  now.wMinute, now.wSecond);
    PROPVARIANT value;
    PropVariantInit(&value);
    value.vt = VT_LPSTR;
    value.pszVal = date;
    writer->SetMetadataByName(L"/app1/ifd/{ushort=306}", &value);
    writer->SetMetadataByName(L"/app1/ifd/exif/{ushort=36867}", &value);
    writer->SetMetadataByName(L"/app1/ifd/exif/{ushort=36868}", &value);
    writer->Release();
}

// RGBA pixels (width x height) to a JPEG file; false if Windows could not write it
inline bool write_jpeg(const std::filesystem::path &file, const uint8_t *rgba, int width, int height) {
    const HRESULT init = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    bool done = false;
    IWICImagingFactory *factory = nullptr;
    IWICStream *stream = nullptr;
    IWICBitmapEncoder *encoder = nullptr;
    IWICBitmapFrameEncode *frame = nullptr;
    IPropertyBag2 *options = nullptr;
    std::vector<uint8_t> bgr(size_t(width) * height * 3);
    for (size_t i = 0, n = size_t(width) * height; i < n; i++)
        bgr[i * 3] = rgba[i * 4 + 2], bgr[i * 3 + 1] = rgba[i * 4 + 1], bgr[i * 3 + 2] = rgba[i * 4];
    if (SUCCEEDED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory))) &&
        SUCCEEDED(factory->CreateStream(&stream)) &&
        SUCCEEDED(stream->InitializeFromFilename(file.wstring().c_str(), GENERIC_WRITE)) &&
        SUCCEEDED(factory->CreateEncoder(GUID_ContainerFormatJpeg, nullptr, &encoder)) &&
        SUCCEEDED(encoder->Initialize(stream, WICBitmapEncoderNoCache)) &&
        SUCCEEDED(encoder->CreateNewFrame(&frame, &options))) {
        PROPBAG2 quality{};
        quality.pstrName = const_cast<LPOLESTR>(L"ImageQuality");
        VARIANT value;
        VariantInit(&value);
        value.vt = VT_R4;
        value.fltVal = 0.95f;
        options->Write(1, &quality, &value);
        WICPixelFormatGUID format = GUID_WICPixelFormat24bppBGR;
        done = SUCCEEDED(frame->Initialize(options)) && SUCCEEDED(frame->SetSize(width, height)) &&
               SUCCEEDED(frame->SetPixelFormat(&format)) && format == GUID_WICPixelFormat24bppBGR &&
               (write_date(frame), true) &&
               SUCCEEDED(frame->WritePixels(height, width * 3, UINT(bgr.size()), bgr.data())) &&
               SUCCEEDED(frame->Commit()) && SUCCEEDED(encoder->Commit());
    }
    if (options) options->Release();
    if (frame) frame->Release();
    if (encoder) encoder->Release();
    if (stream) stream->Release();
    if (factory) factory->Release();
    if (SUCCEEDED(init)) CoUninitialize();
    if (!done) {
        std::error_code ec;
        std::filesystem::remove(file, ec);
    }
    return done;
}

// What is saved: both screens (the upper one above the lower one, centred, on black: 400x480, like
// the console's two screens), or one of them
enum class Screens { Both, Upper, Lower };

// The upper screen (400x240 RGBA) and the lower one (320x240) to a new picture in <sd>/DCIM/100NIN03;
// its path, empty if it could not be written
inline std::filesystem::path save(const std::filesystem::path &sd, const std::vector<uint8_t> &upper,
                                  const std::vector<uint8_t> &lower, Screens which) {
    constexpr int UW = 400, LW = 320, H = 240;
    if (upper.size() < size_t(UW) * H * 4 || lower.size() < size_t(LW) * H * 4) return {};
    std::vector<uint8_t> picture;
    int width = UW, height = H;
    if (which == Screens::Upper) picture = upper;
    else if (which == Screens::Lower) picture = lower, width = LW;
    else {
        height = H * 2;
        picture.assign(size_t(UW) * height * 4, 0);
        for (int y = 0; y < H; y++) {
            std::copy_n(&upper[size_t(y) * UW * 4], UW * 4, &picture[size_t(y) * UW * 4]);
            std::copy_n(&lower[size_t(y) * LW * 4], LW * 4, &picture[(size_t(H + y) * UW + (UW - LW) / 2) * 4]);
        }
        for (size_t i = 3; i < picture.size(); i += 4) picture[i] = 255;
    }
    const std::filesystem::path folder = sd / "DCIM" / "100NIN03";
    std::error_code ec;
    std::filesystem::create_directories(folder, ec);
    const std::filesystem::path file = next_name(folder);
    return write_jpeg(file, picture.data(), width, height) ? file : std::filesystem::path{};
}

} // namespace screenshot
