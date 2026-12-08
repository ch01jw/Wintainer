#pragma once
#include <Windows.h>
#include <wincodec.h>
#include <wrl/client.h>
#include <vector>
#include <stdexcept>
#include <cstdint>

namespace dbi::guest::workspace {
struct CaptureError : std::runtime_error {
    // A static string literal: it can be kept after the exception is gone and
    // copied without allocating (needed where an allocation may itself fail).
    const char* operation;
    DWORD native_code;
    bool native_code_known;
    CaptureError(const char* operation_name, DWORD code, bool known = true)
        : std::runtime_error(operation_name), operation(operation_name), native_code(code), native_code_known(known) {}
};
inline void capture_hresult(HRESULT result, const char* operation) {
    if (FAILED(result)) throw CaptureError(operation, static_cast<DWORD>(result));
}
inline std::vector<BYTE> encode_workspace_png(const BYTE* bgra, UINT width, UINT height) {
    using Microsoft::WRL::ComPtr;
    if (!bgra || !width || !height || width > 8192 || height > 8192 ||
        static_cast<uint64_t>(width) * height > 16000000)
        throw CaptureError("png_dimensions", ERROR_INVALID_PARAMETER);
    // Use the same opaque 24bpp format as the tested SessionAgent path.
    std::vector<BYTE> bgr(static_cast<size_t>(width) * height * 3);
    for (size_t i = 0, j = 0; i < bgr.size(); i += 3, j += 4) {
        bgr[i] = bgra[j]; bgr[i + 1] = bgra[j + 1]; bgr[i + 2] = bgra[j + 2];
    }
    ComPtr<IWICImagingFactory> factory;
    ComPtr<IStream> stream;
    ComPtr<IWICBitmapEncoder> encoder;
    ComPtr<IWICBitmapFrameEncode> frame;
    capture_hresult(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory)), "png_factory");
    capture_hresult(CreateStreamOnHGlobal(nullptr, TRUE, &stream), "png_stream");
    capture_hresult(factory->CreateEncoder(GUID_ContainerFormatPng, nullptr, &encoder), "png_encoder");
    capture_hresult(encoder->Initialize(stream.Get(), WICBitmapEncoderNoCache), "png_initialize");
    capture_hresult(encoder->CreateNewFrame(&frame, nullptr), "png_frame");
    capture_hresult(frame->Initialize(nullptr), "png_frame_initialize");
    capture_hresult(frame->SetSize(width, height), "png_size");
    WICPixelFormatGUID format = GUID_WICPixelFormat24bppBGR;
    capture_hresult(frame->SetPixelFormat(&format), "png_format");
    if (format != GUID_WICPixelFormat24bppBGR)
        throw CaptureError("png_format_changed", static_cast<DWORD>(WINCODEC_ERR_UNSUPPORTEDPIXELFORMAT));
    capture_hresult(frame->WritePixels(height, width * 3, static_cast<UINT>(bgr.size()), bgr.data()), "png_pixels");
    capture_hresult(frame->Commit(), "png_frame_commit");
    capture_hresult(encoder->Commit(), "png_commit");
    STATSTG info{};
    capture_hresult(stream->Stat(&info, STATFLAG_NONAME), "png_stat");
    if (!info.cbSize.QuadPart || info.cbSize.QuadPart > 64 * 1024 * 1024)
        throw CaptureError("png_size_limit", ERROR_INVALID_DATA);
    HGLOBAL global{};
    capture_hresult(GetHGlobalFromStream(stream.Get(), &global), "png_global");
    const auto* bytes = static_cast<const BYTE*>(GlobalLock(global));
    if (!bytes) throw CaptureError("png_lock", GetLastError());
    struct Unlock { HGLOBAL value; ~Unlock() { GlobalUnlock(value); } } unlock{global};
    return {bytes, bytes + static_cast<size_t>(info.cbSize.QuadPart)};
}
}
