/**
 * @file thread_name.cpp
 * @brief 线程命名的 Windows 实现（SetThreadDescription / GetThreadDescription）
 * @date 2026-12-13
 */
// [AI-BEGIN]
#include "nawa/common/thread_name.h"

#include <windows.h>

#include <string>

namespace nawa {
namespace {

/**
 * @fn widen
 * @brief UTF-8 转 UTF-16
 * @param[in] sText UTF-8 文本
 * @return 宽字符串
 */
std::wstring widen(const std::string& sText) {
    std::wstring wsRet;
    int32_t s32Len = 0;

    if (false == sText.empty()) {
        s32Len = MultiByteToWideChar(CP_UTF8, 0, sText.c_str(), static_cast<int>(sText.size()),
                                     nullptr, 0);
        if (0 < s32Len) {
            wsRet.resize(static_cast<size_t>(s32Len));
            MultiByteToWideChar(CP_UTF8, 0, sText.c_str(), static_cast<int>(sText.size()),
                                wsRet.data(), s32Len);
        }
    }
    return wsRet;
}

/**
 * @fn narrow
 * @brief UTF-16 转 UTF-8
 * @param[in] wsText 宽字符串
 * @return UTF-8 文本
 */
std::string narrow(const std::wstring& wsText) {
    std::string sRet;
    int32_t s32Len = 0;

    if (false == wsText.empty()) {
        s32Len = WideCharToMultiByte(CP_UTF8, 0, wsText.c_str(), static_cast<int>(wsText.size()),
                                     nullptr, 0, nullptr, nullptr);
        if (0 < s32Len) {
            sRet.resize(static_cast<size_t>(s32Len));
            WideCharToMultiByte(CP_UTF8, 0, wsText.c_str(), static_cast<int>(wsText.size()),
                                sRet.data(), s32Len, nullptr, nullptr);
        }
    }
    return sRet;
}

}  // namespace

/**
 * @fn setCurrentThreadName
 * @brief 给当前线程命名
 * @param[in] sName 名字
 * @return 无
 */
void setCurrentThreadName(const std::string& sName) {
    std::wstring wsName = widen(sName);

    if (false == wsName.empty()) {
        SetThreadDescription(GetCurrentThread(), wsName.c_str());
    }
    return;
}

/**
 * @fn getCurrentThreadName
 * @brief 读取当前线程名字
 * @return 名字；未命名时返回空串
 */
std::string getCurrentThreadName() {
    std::string sRet;
    PWSTR pName = nullptr;

    if (SUCCEEDED(GetThreadDescription(GetCurrentThread(), &pName)) && nullptr != pName) {
        sRet = narrow(pName);
        LocalFree(pName);
    }
    return sRet;
}

}  // namespace nawa
// [AI-END]
