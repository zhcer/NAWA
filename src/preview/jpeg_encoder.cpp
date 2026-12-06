/**
 * @file jpeg_encoder.cpp
 * @brief WIC 内存流编码：BGR24 -> JPEG
 * @date 2026-12-06
 * @details CreateStreamOnHGlobal 必须用 fDeleteOnRelease=FALSE，否则双重释放
 */
// [AI-BEGIN]
#include "nawa/preview/jpeg_encoder.h"

#include <windows.h>

#include <wincodec.h>

#include <cstring>

#include "nawa/common/log.h"

namespace nawa {
namespace {

// WIC 工厂只需创建一次，进程内复用
IWICImagingFactory* getWicFactory() {
    static IWICImagingFactory* s_pFactory = nullptr;
    static bool s_bTried = false;
    HRESULT hResult = S_OK;

    if (false == s_bTried) {
        s_bTried = true;
        hResult = CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
                                   IID_PPV_ARGS(&s_pFactory));
        if (FAILED(hResult)) {
            s_pFactory = nullptr;
        }
    }
    return s_pFactory;
}

}  // namespace

/**
 * @fn encodeJpegBgr
 * @brief 用 WIC 将 BGR24 图像编码为 JPEG
 * @param[in] pData BGR 数据
 * @param[in] s32Width 宽
 * @param[in] s32Height 高
 * @param[in] s32Stride 行字节数
 * @param[in] s32Quality 质量 0~100
 * @param[out] vecOut 输出的 JPEG 字节流
 * @param[out] sErr 错误信息
 * @return true 成功
 */
bool encodeJpegBgr(const uint8_t* pData, int32_t s32Width, int32_t s32Height, int32_t s32Stride,
                   int32_t s32Quality, std::vector<uint8_t>& vecOut, std::string& sErr) {
    bool bRet = false;
    IWICImagingFactory* pFactory = nullptr;
    IWICStream* pStream = nullptr;
    IWICBitmapEncoder* pEncoder = nullptr;
    IWICBitmapFrameEncode* pFrame = nullptr;
    IPropertyBag2* pProps = nullptr;
    IStream* pIStream = nullptr;
    HGLOBAL hMem = nullptr;
    STATSTG stStat = {0};
    void* pLocked = nullptr;
    PROPBAG2 stOption = {0};
    VARIANT varValue;
    HRESULT hResult = S_OK;

    vecOut.clear();
    do {
        pFactory = getWicFactory();
        if (nullptr == pFactory) {
            sErr = "WIC factory unavailable";
            break;
        }

        hMem = ::GlobalAlloc(GMEM_MOVEABLE, 1);  // 占位，稍后按需增长由 IStream 处理
        if (nullptr == hMem) {
            sErr = "GlobalAlloc failed";
            break;
        }
        // 第二个参数必须为 FALSE：否则 IStream 在 Release 时会自行 GlobalFree(hMem)，
        // 与本函数末尾的 GlobalFree 构成双重释放，进程退出时 CRT 报堆损坏。
        if (FAILED(::CreateStreamOnHGlobal(hMem, FALSE, &pIStream))) {
            sErr = "CreateStreamOnHGlobal failed";
            break;
        }

        hResult = pFactory->CreateStream(&pStream);
        if (FAILED(hResult)) {
            sErr = "WIC CreateStream failed";
            break;
        }
        if (FAILED(pStream->InitializeFromIStream(pIStream))) {
            sErr = "InitializeFromIStream failed";
            break;
        }
        if (FAILED(pFactory->CreateEncoder(GUID_ContainerFormatJpeg, nullptr, &pEncoder))) {
            sErr = "CreateEncoder(jpeg) failed";
            break;
        }
        if (FAILED(pEncoder->Initialize(pStream, WICBitmapEncoderNoCache))) {
            sErr = "encoder Initialize failed";
            break;
        }
        if (FAILED(pEncoder->CreateNewFrame(&pFrame, &pProps))) {
            sErr = "CreateNewFrame failed";
            break;
        }

        VariantInit(&varValue);
        stOption.pstrName = const_cast<LPOLESTR>(L"ImageQuality");
        varValue.vt = VT_R4;
        varValue.fltVal = static_cast<float>(s32Quality) / 100.f;
        pProps->Write(1, &stOption, &varValue);

        if (FAILED(pFrame->Initialize(pProps))) {
            sErr = "frame Initialize failed";
            break;
        }
        if (FAILED(pFrame->SetSize(static_cast<UINT>(s32Width), static_cast<UINT>(s32Height)))) {
            sErr = "frame SetSize failed";
            break;
        }
        WICPixelFormatGUID stFormat = GUID_WICPixelFormat24bppBGR;
        if (FAILED(pFrame->SetPixelFormat(&stFormat))) {
            sErr = "frame SetPixelFormat failed";
            break;
        }
        if (FAILED(pFrame->WritePixels(static_cast<UINT>(s32Height), static_cast<UINT>(s32Stride),
                                       static_cast<UINT>(s32Stride * s32Height),
                                       const_cast<BYTE*>(pData)))) {
            sErr = "frame WritePixels failed";
            break;
        }
        if (FAILED(pFrame->Commit())) {
            sErr = "frame Commit failed";
            break;
        }
        if (FAILED(pEncoder->Commit())) {
            sErr = "encoder Commit failed";
            break;
        }

        if (FAILED(pIStream->Stat(&stStat, STATFLAG_NONAME))) {
            sErr = "stream Stat failed";
            break;
        }
        if (FAILED(::GetHGlobalFromStream(pIStream, &hMem))) {
            sErr = "GetHGlobalFromStream failed";
            break;
        }
        pLocked = ::GlobalLock(hMem);
        if (nullptr == pLocked) {
            sErr = "GlobalLock failed";
            break;
        }
        vecOut.resize(static_cast<size_t>(stStat.cbSize.QuadPart));
        std::memcpy(vecOut.data(), pLocked, vecOut.size());
        bRet = true;
    } while (0);

    if (nullptr != pLocked) {
        ::GlobalUnlock(hMem);
    }
    if (nullptr != pProps) {
        pProps->Release();
    }
    if (nullptr != pFrame) {
        pFrame->Release();
    }
    if (nullptr != pEncoder) {
        pEncoder->Release();
    }
    if (nullptr != pStream) {
        pStream->Release();
    }
    if (nullptr != pIStream) {
        pIStream->Release();
    }
    if (nullptr != hMem) {
        ::GlobalFree(hMem);
    }
    return bRet;
}

}  // namespace nawa
// [AI-END]
