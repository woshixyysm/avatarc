// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
// Minimal in-memory WIC PNG helpers shared by native exporters.
#include <string>
#include <vector>
#ifdef _WIN32
#include <windows.h>
#include <wincodec.h>
#include <objbase.h>
#endif

namespace ysm2f::pngio {

inline bool decode(const std::vector<unsigned char>& bytes, int& w, int& h, std::vector<unsigned char>& rgba, std::string& err) {
#ifdef _WIN32
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    IWICImagingFactory* factory = nullptr;
    IWICBitmapDecoder* dec = nullptr;
    IWICBitmapFrameDecode* frame = nullptr;
    IWICBitmapSource* conv = nullptr;
    IStream* stream = nullptr;
    bool ok = false;
    do {
        if (bytes.empty()) break;
        if (CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory)) != S_OK || !factory) break;
        if (CreateStreamOnHGlobal(nullptr, TRUE, &stream) != S_OK || !stream) break;
        ULONG cb = static_cast<ULONG>(bytes.size()), wr = 0;
        if (stream->Write(bytes.data(), cb, &wr) != S_OK || wr != cb) break;
        LARGE_INTEGER zero{};
        if (stream->Seek(zero, STREAM_SEEK_SET, nullptr) != S_OK) break;
        if (factory->CreateDecoderFromStream(stream, nullptr, WICDecodeMetadataCacheOnLoad, &dec) != S_OK || !dec) break;
        if (dec->GetFrame(0, &frame) != S_OK || !frame) break;
        if (WICConvertBitmapSource(GUID_WICPixelFormat32bppRGBA, frame, &conv) != S_OK || !conv) break;
        UINT uw = 0, uh = 0;
        if (conv->GetSize(&uw, &uh) != S_OK || uw == 0 || uh == 0) break;
        w = static_cast<int>(uw); h = static_cast<int>(uh);
        rgba.assign(static_cast<size_t>(w) * h * 4, 0);
        if (conv->CopyPixels(nullptr, static_cast<UINT>(w) * 4, static_cast<UINT>(rgba.size()), rgba.data()) != S_OK) break;
        ok = true;
    } while (false);
    if (stream) stream->Release();
    if (conv) conv->Release();
    if (frame) frame->Release();
    if (dec) dec->Release();
    if (factory) factory->Release();
    CoUninitialize();
    if (!ok) err = "WIC PNG decode failed";
    return ok;
#else
    err = "WIC unavailable on this platform"; return false;
#endif
}

inline bool encode(int w, int h, const std::vector<unsigned char>& rgba, std::vector<unsigned char>& out, std::string& err) {
#ifdef _WIN32
    if (w <= 0 || h <= 0 || rgba.size() < static_cast<size_t>(w) * h * 4) { err = "invalid image size"; return false; }
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    IWICImagingFactory* factory = nullptr;
    IWICBitmapEncoder* enc = nullptr;
    IWICBitmapFrameEncode* frame = nullptr;
    IPropertyBag2* bag = nullptr;
    IStream* stream = nullptr;
    bool ok = false;
    out.clear();
    do {
        if (CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory)) != S_OK || !factory) break;
        if (CreateStreamOnHGlobal(nullptr, TRUE, &stream) != S_OK || !stream) break;
        if (factory->CreateEncoder(GUID_ContainerFormatPng, nullptr, &enc) != S_OK || !enc) break;
        if (enc->Initialize(stream, WICBitmapEncoderNoCache) != S_OK) break;
        if (enc->CreateNewFrame(&frame, &bag) != S_OK || !frame || !bag) break;
        if (frame->Initialize(bag) != S_OK || frame->SetSize(static_cast<UINT>(w), static_cast<UINT>(h)) != S_OK) break;
        WICPixelFormatGUID pf = GUID_WICPixelFormat32bppRGBA;
        if (frame->SetPixelFormat(&pf) != S_OK) break;
        std::vector<unsigned char> bgraCopy;
        const BYTE* srcBytes = rgba.data();
        if (IsEqualGUID(pf, GUID_WICPixelFormat32bppBGRA)) {
            bgraCopy = rgba;
            for (size_t i = 0; i + 3 < bgraCopy.size(); i += 4) std::swap(bgraCopy[i], bgraCopy[i + 2]);
            srcBytes = bgraCopy.data();
        }
        if (frame->WritePixels(static_cast<UINT>(h), static_cast<UINT>(w) * 4, static_cast<UINT>(rgba.size()), const_cast<BYTE*>(srcBytes)) != S_OK) break;
        if (frame->Commit() != S_OK || enc->Commit() != S_OK) break;
        STATSTG stg{}; stream->Stat(&stg, STATFLAG_DEFAULT);
        LARGE_INTEGER zero{}; stream->Seek(zero, STREAM_SEEK_SET, nullptr);
        out.resize(static_cast<size_t>(stg.cbSize.QuadPart));
        ULONG rd = 0;
        if (stream->Read(out.data(), static_cast<ULONG>(out.size()), &rd) != S_OK || rd != out.size()) break;
        ok = true;
    } while (false);
    if (bag) bag->Release();
    if (frame) frame->Release();
    if (enc) enc->Release();
    if (stream) stream->Release();
    if (factory) factory->Release();
    CoUninitialize();
    if (!ok) err = "WIC PNG encode failed";
    return ok;
#else
    err = "WIC unavailable"; return false;
#endif
}

} // namespace ysm2f::pngio
