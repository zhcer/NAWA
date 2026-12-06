/**
 * @file video_devices.cpp
 * @brief 基于 Media Foundation 的视频采集设备枚举实现
 * @date 2026-12-06
 * @details HTTP 工作线程无 COM 环境，这里用局部 ComScope 补齐；MFStartup 走进程级引用计数
 */
#include "nawa/io/video_devices.h"

#include <mfapi.h>
#include <mfidl.h>
#include <objbase.h>
#include <windows.h>

#include <string>

#include "nawa/common/log.h"
#include "nawa/io/mf_runtime.h"

namespace nawa {
namespace {

/**
 * @class ComScope
 * @brief 为当前线程临时初始化 MTA COM，析构时按需反初始化
 */
class ComScope {
public:
    /**
     * @fn ComScope
     * @brief 初始化 COM
     * @return 无
     */
    ComScope() {
        // CoInitializeEx 返回 S_FALSE 表示同模式重复初始化，同样需要配对 CoUninitialize
        m_bOwn = SUCCEEDED(CoInitializeEx(nullptr, COINIT_MULTITHREADED));
        return;
    }

    /**
     * @fn ~ComScope
     * @brief 反初始化 COM
     * @return 无
     */
    ~ComScope() {
        if (true == m_bOwn) {
            CoUninitialize();
        }
        return;
    }

    ComScope(const ComScope&) = delete;
    ComScope& operator=(const ComScope&) = delete;

    /**
     * @fn isOk
     * @brief COM 是否可用
     * @return true 可用
     */
    bool isOk() const { return m_bOwn; }

private:
    bool m_bOwn = false;
};

/**
 * @fn narrow
 * @brief 宽字符串转 UTF-8
 * @param[in] pwchText 宽字符串
 * @return UTF-8 字符串
 */
std::string narrow(const wchar_t* pwchText) {
    std::string sRet;
    int32_t s32Len = 0;
    std::wstring wsText;

    do {
        if (nullptr == pwchText) {
            break;
        }
        wsText = pwchText;
        if (true == wsText.empty()) {
            break;
        }
        s32Len = WideCharToMultiByte(CP_UTF8, 0, wsText.c_str(), static_cast<int>(wsText.size()),
                                     nullptr, 0, nullptr, nullptr);
        if (0 >= s32Len) {
            break;
        }
        sRet.resize(static_cast<size_t>(s32Len));
        WideCharToMultiByte(CP_UTF8, 0, wsText.c_str(), static_cast<int>(wsText.size()),
                            sRet.data(), s32Len, nullptr, nullptr);
    } while (0);

    return sRet;
}

/**
 * @fn readActivateString
 * @brief 读取激活对象的字符串属性
 * @param[in] pActivate 设备激活对象
 * @param[in] guidKey 属性键
 * @return 属性值（缺失时为空）
 */
std::string readActivateString(IMFActivate* pActivate, const GUID& guidKey) {
    std::string sRet;
    PWSTR pwchValue = nullptr;
    UINT32 u32Len = 0;

    do {
        if (nullptr == pActivate) {
            break;
        }
        if (FAILED(pActivate->GetAllocatedString(guidKey, &pwchValue, &u32Len))) {
            break;
        }
        sRet = narrow(pwchValue);
        CoTaskMemFree(pwchValue);
        pwchValue = nullptr;
    } while (0);

    return sRet;
}

}  // namespace

/**
 * @fn enumerateVideoDevices
 * @brief 枚举当前系统的视频采集设备
 * @param[out] vecOut 设备列表（按索引顺序）
 * @param[out] sErr 错误信息
 * @return true 成功（设备数为 0 也算成功）
 */
bool enumerateVideoDevices(std::vector<VideoDeviceInfo>& vecOut, std::string& sErr) {
    bool bRet = false;
    bool bMfAcquired = false;
    ComScope stCom;
    IMFAttributes* pAttrs = nullptr;
    IMFActivate** ppDevices = nullptr;
    UINT32 u32Count = 0;
    UINT32 u32Idx = 0;

    do {
        vecOut.clear();
        if (false == stCom.isOk()) {
            sErr = "CoInitializeEx failed on this thread";
            break;
        }
        if (false == mfAcquire(sErr)) {
            break;
        }
        bMfAcquired = true;
        if (FAILED(MFCreateAttributes(&pAttrs, 1))) {
            sErr = "MFCreateAttributes failed";
            break;
        }
        pAttrs->SetGUID(MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE,
                        MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE_VIDCAP_GUID);
        if (FAILED(MFEnumDeviceSources(pAttrs, &ppDevices, &u32Count))) {
            sErr = "MFEnumDeviceSources failed";
            break;
        }
        for (u32Idx = 0; u32Idx < u32Count; ++u32Idx) {
            VideoDeviceInfo stInfo;

            stInfo.m_s32Index = static_cast<int32_t>(u32Idx);
            stInfo.m_sName = readActivateString(
                ppDevices[u32Idx], MF_DEVSOURCE_ATTRIBUTE_FRIENDLY_NAME);
            if (true == stInfo.m_sName.empty()) {
                stInfo.m_sName = "camera " + std::to_string(u32Idx);
            }
            stInfo.m_sSymbolicLink = readActivateString(
                ppDevices[u32Idx], MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE_VIDCAP_SYMBOLIC_LINK);
            vecOut.push_back(std::move(stInfo));
        }
        bRet = true;
    } while (0);

    if (nullptr != ppDevices) {
        for (u32Idx = 0; u32Idx < u32Count; ++u32Idx) {
            ppDevices[u32Idx]->Release();
        }
        CoTaskMemFree(ppDevices);
        ppDevices = nullptr;
    }
    if (nullptr != pAttrs) {
        pAttrs->Release();
        pAttrs = nullptr;
    }
    if (true == bMfAcquired) {
        mfRelease();
    }

    return bRet;
}

}  // namespace nawa
