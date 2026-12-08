#include "common/workspace_png.hpp"
#include <iostream>
#include <array>
using namespace dbi::guest::workspace;
using Microsoft::WRL::ComPtr;
int main() {
    const auto com = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    if (FAILED(com)) return 1;
    struct Com { ~Com() { CoUninitialize(); } } scope;
    try {
        // Synthetic pixels only. No desktop, input, hive or VM operations.
        const std::array<BYTE, 16> source{0,0,255,0, 0,255,0,0, 255,0,0,0, 32,64,128,0};
        auto png = encode_workspace_png(source.data(), 2, 2);
        ComPtr<IWICImagingFactory> factory;
        capture_hresult(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory)), "factory");
        ComPtr<IWICStream> stream;
        capture_hresult(factory->CreateStream(&stream), "stream");
        capture_hresult(stream->InitializeFromMemory(png.data(), static_cast<DWORD>(png.size())), "memory");
        ComPtr<IWICBitmapDecoder> decoder;
        capture_hresult(factory->CreateDecoderFromStream(stream.Get(), nullptr, WICDecodeMetadataCacheOnLoad, &decoder), "decode");
        ComPtr<IWICBitmapFrameDecode> frame;
        capture_hresult(decoder->GetFrame(0, &frame), "frame");
        UINT width{}, height{};
        capture_hresult(frame->GetSize(&width, &height), "size");
        if (width != 2 || height != 2) throw std::runtime_error("wrong dimensions");
        std::array<BYTE, 12> pixels{};
        capture_hresult(frame->CopyPixels(nullptr, 6, static_cast<UINT>(pixels.size()), pixels.data()), "pixels");
        const std::array<BYTE, 12> expected{0,0,255, 0,255,0, 255,0,0, 32,64,128};
        if (pixels != expected) throw std::runtime_error("wrong channels or orientation");
        bool rejected{};
        try { encode_workspace_png(nullptr, 2, 2); } catch (const CaptureError&) { rejected = true; }
        if (!rejected) throw std::runtime_error("null input accepted");
        rejected = false;
        try { encode_workspace_png(source.data(), 8192, 8192); } catch (const CaptureError&) { rejected = true; }
        if (!rejected) throw std::runtime_error("oversize accepted");
        std::cout << "4 PNG invariants passed: dimensions, channels/orientation, null, size bound; synthetic pixels only\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << "\n";
        return 1;
    }
}
