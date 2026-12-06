/**
 * @file preview_hub.cpp
 * @brief 快照缩放/叠加框与订阅者等待实现
 * @date 2026-12-06
 */
// [AI-BEGIN]
#include "nawa/preview/preview_hub.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstring>

#include "nawa/preview/text_draw.h"

namespace nawa {
namespace {

// 叠加文字放大倍数：按画面高度自适应（1080p → 3 倍，720p → 2 倍），保证远看可读
constexpr int32_t kTextScaleMin = 2;
constexpr int32_t kTextScaleMax = 5;

// 标签文字颜色：黑字压在类别色底衬上，任何画面上都清晰
const uint8_t kAchTextColor[3] = {0, 0, 0};

/**
 * @fn pickTextScale
 * @brief 依据画面高度选择文字放大倍数
 * @param[in] s32Height 画面高度
 * @return 放大倍数
 */
int32_t pickTextScale(int32_t s32Height) {
    int32_t s32Ret = 0;

    s32Ret = s32Height / 360;
    s32Ret = (kTextScaleMin > s32Ret) ? kTextScaleMin : s32Ret;
    s32Ret = (kTextScaleMax < s32Ret) ? kTextScaleMax : s32Ret;
    return s32Ret;
}

// 按类别取色的高对比调色板（BGRA 顺序与内存一致）
const uint8_t kAchPalette[8][3] = {
    {0, 255, 0},    {255, 128, 0}, {0, 191, 255}, {255, 0, 255},
    {0, 255, 255},  {255, 255, 0}, {128, 0, 255}, {255, 255, 255}};

/**
 * @fn drawRectFilled
 * @brief 在 BGR 快照上填充实心矩形（标签底衬）
 * @param[inout] stSnap 目标快照
 * @param[in] s32X1 左上 x
 * @param[in] s32Y1 左上 y
 * @param[in] s32X2 右下 x
 * @param[in] s32Y2 右下 y
 * @param[in] pColor BGR 颜色
 * @return 无
 */
void drawRectFilled(PreviewSnapshot& stSnap, int32_t s32X1, int32_t s32Y1, int32_t s32X2,
                    int32_t s32Y2, const uint8_t* pColor) {
    int32_t s32X = 0;
    int32_t s32Y = 0;

    s32X1 = std::max(0, std::min(s32X1, stSnap.m_s32Width - 1));
    s32X2 = std::max(0, std::min(s32X2, stSnap.m_s32Width - 1));
    s32Y1 = std::max(0, std::min(s32Y1, stSnap.m_s32Height - 1));
    s32Y2 = std::max(0, std::min(s32Y2, stSnap.m_s32Height - 1));
    if (s32X2 < s32X1 || s32Y2 < s32Y1) {
        return;
    }
    for (s32Y = s32Y1; s32Y <= s32Y2; ++s32Y) {
        for (s32X = s32X1; s32X <= s32X2; ++s32X) {
            uint8_t* pPix = stSnap.m_vecBgr.data() +
                            static_cast<size_t>(s32Y) * static_cast<size_t>(stSnap.m_s32Stride) +
                            static_cast<size_t>(s32X) * 3;
            std::memcpy(pPix, pColor, 3);
        }
    }
    return;
}

// 已占用的标签区域，用于多目标时自动错开
struct LabelRect {
    int32_t m_s32X1 = 0;
    int32_t m_s32Y1 = 0;
    int32_t m_s32X2 = 0;
    int32_t m_s32Y2 = 0;
};

/**
 * @fn overlapsAny
 * @brief 判断候选标签区域是否与已绘制区域相交
 * @param[in] vecUsed 已占用区域
 * @param[in] stCand 候选区域
 * @return true 相交
 */
bool overlapsAny(const std::vector<LabelRect>& vecUsed, const LabelRect& stCand) {
    bool bRet = false;

    for (const auto& stUsed : vecUsed) {
        if (stCand.m_s32X2 <= stUsed.m_s32X1 || stCand.m_s32X1 >= stUsed.m_s32X2) {
            continue;
        }
        if (stCand.m_s32Y2 <= stUsed.m_s32Y1 || stCand.m_s32Y1 >= stUsed.m_s32Y2) {
            continue;
        }
        bRet = true;
        break;
    }
    return bRet;
}

/**
 * @fn getPaletteColor
 * @brief 按类别取叠加框颜色
 * @param[in] s32ClassId 类别编号
 * @return BGR 三元组指针
 */
const uint8_t* getPaletteColor(int32_t s32ClassId) {
    const uint8_t* pRet = kAchPalette[0];
    int32_t s32Idx = 0;

    s32Idx = (0 <= s32ClassId) ? (s32ClassId % 8) : 0;
    pRet = kAchPalette[s32Idx];
    return pRet;
}

/**
 * @fn drawRect
 * @brief 在 BGR 帧上画空心矩形
 * @param[inout] stSnap 目标快照
 * @param[in] s32X1 左上 x
 * @param[in] s32Y1 左上 y
 * @param[in] s32X2 右下 x
 * @param[in] s32Y2 右下 y
 * @param[in] pColor BGR 颜色
 * @param[in] s32Thickness 线宽
 * @return 无
 */
void drawRect(PreviewSnapshot& stSnap, int32_t s32X1, int32_t s32Y1, int32_t s32X2, int32_t s32Y2,
              const uint8_t* pColor, int32_t s32Thickness) {
    int32_t s32X = 0;
    int32_t s32Y = 0;
    int32_t s32T = 0;

    s32X1 = std::max(0, std::min(s32X1, stSnap.m_s32Width - 1));
    s32X2 = std::max(0, std::min(s32X2, stSnap.m_s32Width - 1));
    s32Y1 = std::max(0, std::min(s32Y1, stSnap.m_s32Height - 1));
    s32Y2 = std::max(0, std::min(s32Y2, stSnap.m_s32Height - 1));
    if (s32X2 <= s32X1 || s32Y2 <= s32Y1) {
        return;
    }

    for (s32T = 0; s32T < s32Thickness; ++s32T) {
        // 上边与下边
        s32Y = s32Y1 + s32T;
        if (s32Y <= s32Y2) {
            for (s32X = s32X1; s32X <= s32X2; ++s32X) {
                uint8_t* pPix = stSnap.m_vecBgr.data() +
                                static_cast<size_t>(s32Y) * stSnap.m_s32Stride + s32X * 3;
                std::memcpy(pPix, pColor, 3);
            }
        }
        s32Y = s32Y2 - s32T;
        if (s32Y1 <= s32Y && s32Y != s32Y1 + s32T) {
            for (s32X = s32X1; s32X <= s32X2; ++s32X) {
                uint8_t* pPix = stSnap.m_vecBgr.data() +
                                static_cast<size_t>(s32Y) * stSnap.m_s32Stride + s32X * 3;
                std::memcpy(pPix, pColor, 3);
            }
        }
        // 左边与右边
        s32X = s32X1 + s32T;
        if (s32X <= s32X2) {
            for (s32Y = s32Y1; s32Y <= s32Y2; ++s32Y) {
                uint8_t* pPix = stSnap.m_vecBgr.data() +
                                static_cast<size_t>(s32Y) * stSnap.m_s32Stride + s32X * 3;
                std::memcpy(pPix, pColor, 3);
            }
        }
        s32X = s32X2 - s32T;
        if (s32X1 <= s32X && s32X != s32X1 + s32T) {
            for (s32Y = s32Y1; s32Y <= s32Y2; ++s32Y) {
                uint8_t* pPix = stSnap.m_vecBgr.data() +
                                static_cast<size_t>(s32Y) * stSnap.m_s32Stride + s32X * 3;
                std::memcpy(pPix, pColor, 3);
            }
        }
    }
    return;
}

}  // namespace

/**
 * @fn PreviewHub
 * @brief 构造预览中枢
 * @param[in] stCfg 预览配置
 * @return 无
 */
PreviewHub::PreviewHub(const PreviewConfig& stCfg) : m_stCfg(stCfg) {
    if (1 > m_stCfg.m_s32Fps) {
        m_stCfg.m_s32Fps = 30;
    }
    if (0 > m_stCfg.m_s32JpegQuality) {
        m_stCfg.m_s32JpegQuality = 70;
    }
    return;
}

/**
 * @fn publish
 * @brief 发布一帧（缩放 + 叠加框），非阻塞
 * @param[in] stSrc 源图像视图
 * @param[in] vecDets 当前帧检测结果（原图坐标）
 * @return 无
 */
void PreviewHub::publish(const ImageView& stSrc, const std::vector<Detection>& vecDets) {
    int32_t s32DstW = 0;
    int32_t s32DstH = 0;
    int32_t s32Channels = 0;
    int32_t s32X = 0;
    int32_t s32Y = 0;
    int32_t s32Sx = 0;
    int32_t s32Sy = 0;
    int32_t s32IdxR = 0;
    int32_t s32IdxG = 1;
    int32_t s32IdxB = 2;
    int32_t s32BoxX1 = 0;
    int32_t s32BoxY1 = 0;
    int32_t s32BoxX2 = 0;
    int32_t s32BoxY2 = 0;
    int32_t s32LabelY = 0;
    LabelRect stLabel;
    float f32ScaleX = 0.f;
    float f32ScaleY = 0.f;
    int64_t s64NowNs = 0;
    int32_t s32CfgWidth = 0;
    int32_t s32CfgHeight = 0;
    bool bOverlay = false;
    const uint8_t* pSrcRow = nullptr;
    PreviewSnapshotPtr spSnap;
    size_t szIdx = 0;

    do {
        if (true == stSrc.isEmpty()) {
            break;
        }
        {
            std::lock_guard<std::mutex> stLock(m_mu);
            if (true == m_bStop || 0 == m_szSubscribers) {
                break;
            }
            s64NowNs = std::chrono::duration_cast<std::chrono::nanoseconds>(
                           std::chrono::steady_clock::now().time_since_epoch())
                           .count();
            if (0 != m_s64LastPublishNs &&
                (s64NowNs - m_s64LastPublishNs) < (1000000000LL / m_stCfg.m_s32Fps)) {
                break;  // 节流
            }
            m_s64LastPublishNs = s64NowNs;
            // 配置在锁内取快照，保证与热更新不撕裂
            s32CfgWidth = m_stCfg.m_s32Width;
            s32CfgHeight = m_stCfg.m_s32Height;
            bOverlay = m_stCfg.m_bOverlay;
        }

        s32DstW = (0 < s32CfgWidth) ? s32CfgWidth : stSrc.m_s32Width;
        s32DstH = (0 < s32CfgHeight) ? s32CfgHeight : stSrc.m_s32Height;
        s32Channels = stSrc.getChannels();
        if (4 == s32Channels) {
            s32IdxR = 2;
            s32IdxG = 1;
            s32IdxB = 0;
        } else if (3 == s32Channels) {
            s32IdxR = 2;
            s32IdxG = 1;
            s32IdxB = 0;
        } else {
            s32IdxR = 0;
            s32IdxG = 0;
            s32IdxB = 0;
        }

        spSnap = std::make_shared<PreviewSnapshot>();
        spSnap->m_s32Width = s32DstW;
        spSnap->m_s32Height = s32DstH;
        spSnap->m_s32Stride = s32DstW * 3;
        spSnap->m_vecBgr.resize(static_cast<size_t>(spSnap->m_s32Stride) * s32DstH);
        spSnap->m_s64TsNs = s64NowNs;

        // 最近邻缩放 + 通道整理为 BGR24
        f32ScaleX = static_cast<float>(stSrc.m_s32Width) / static_cast<float>(s32DstW);
        f32ScaleY = static_cast<float>(stSrc.m_s32Height) / static_cast<float>(s32DstH);
        for (s32Y = 0; s32Y < s32DstH; ++s32Y) {
            s32Sy = static_cast<int32_t>(s32Y * f32ScaleY);
            s32Sy = std::min(s32Sy, stSrc.m_s32Height - 1);
            pSrcRow = stSrc.m_pData + static_cast<size_t>(s32Sy) * stSrc.m_s32Stride;
            uint8_t* pDstRow = spSnap->m_vecBgr.data() + static_cast<size_t>(s32Y) * spSnap->m_s32Stride;
            for (s32X = 0; s32X < s32DstW; ++s32X) {
                s32Sx = static_cast<int32_t>(s32X * f32ScaleX);
                s32Sx = std::min(s32Sx, stSrc.m_s32Width - 1);
                const uint8_t* pPix = pSrcRow + static_cast<size_t>(s32Sx) * s32Channels;
                pDstRow[s32X * 3 + 0] = pPix[static_cast<size_t>(s32IdxB)];
                pDstRow[s32X * 3 + 1] = pPix[static_cast<size_t>(s32IdxG)];
                pDstRow[s32X * 3 + 2] = pPix[static_cast<size_t>(s32IdxR)];
            }
        }

        // 叠加检测框：框内左上角显示「类别名 + 目标持续时间」
        if (true == bOverlay) {
            char achLabel[64] = {0};
            int32_t s32TextScale = pickTextScale(s32DstH);
            int32_t s32TextH = 7 * s32TextScale;
            int32_t s32LabelW = 0;
            std::vector<LabelRect> vecUsedLabels;

            f32ScaleX = static_cast<float>(s32DstW) / static_cast<float>(stSrc.m_s32Width);
            f32ScaleY = static_cast<float>(s32DstH) / static_cast<float>(stSrc.m_s32Height);
            for (szIdx = 0; szIdx < vecDets.size(); ++szIdx) {
                const Detection& stDet = vecDets[szIdx];
                const uint8_t* pColor = getPaletteColor(stDet.m_s32ClassId);

                s32BoxX1 = static_cast<int32_t>(stDet.m_stBox.m_f32X1 * f32ScaleX);
                s32BoxY1 = static_cast<int32_t>(stDet.m_stBox.m_f32Y1 * f32ScaleY);
                s32BoxX2 = static_cast<int32_t>(stDet.m_stBox.m_f32X2 * f32ScaleX);
                s32BoxY2 = static_cast<int32_t>(stDet.m_stBox.m_f32Y2 * f32ScaleY);
                drawRect(*spSnap, s32BoxX1, s32BoxY1, s32BoxX2, s32BoxY2, pColor, 3);

                if (true == stDet.m_sLabel.empty()) {
                    continue;
                }
                std::snprintf(achLabel, sizeof(achLabel), "%s %.1fs", stDet.m_sLabel.c_str(),
                              static_cast<double>(stDet.m_f32AgeSec));
                s32LabelW = measureTextWidth(achLabel, s32TextScale) + 6;
                stLabel.m_s32X1 = std::max(0, s32BoxX1 + 2);
                stLabel.m_s32X2 = std::min(spSnap->m_s32Width - 1, stLabel.m_s32X1 + s32LabelW);
                stLabel.m_s32Y1 = std::max(0, s32BoxY1 + 2);
                stLabel.m_s32Y2 = stLabel.m_s32Y1 + s32TextH + 4;
                // 与已画标签重叠时整体下移，避免多目标时文字糊在一起
                while (true == overlapsAny(vecUsedLabels, stLabel) &&
                       (stLabel.m_s32Y2 + s32TextH + 4) < spSnap->m_s32Height) {
                    ++stLabel.m_s32Y1;
                    ++stLabel.m_s32Y2;
                }
                vecUsedLabels.push_back(stLabel);
                // 类别色做底衬、黑色文字，保证在任何画面上都可读
                drawRectFilled(*spSnap, stLabel.m_s32X1, stLabel.m_s32Y1, stLabel.m_s32X2,
                               stLabel.m_s32Y2, pColor);
                drawTextBgr(spSnap->m_vecBgr.data(), spSnap->m_s32Width, spSnap->m_s32Height,
                            spSnap->m_s32Stride, stLabel.m_s32X1 + 3, stLabel.m_s32Y1 + 2, achLabel,
                            kAchTextColor, s32TextScale);
            }
        }

        spSnap->m_vecDetections = vecDets;
        {
            std::lock_guard<std::mutex> stLock(m_mu);
            if (true == m_bStop) {
                break;
            }
            spSnap->m_u64Seq = ++m_u64Seq;
            m_spLatest = spSnap;
        }
        m_cv.notify_all();
    } while (0);
    return;
}

/**
 * @fn waitSnapshot
 * @brief 等待比 u64LastSeq 更新的快照
 * @param[inout] u64LastSeq 已收到的最大序号
 * @param[in] s32TimeoutMs 超时毫秒
 * @return 快照指针；超时或停止返回 nullptr
 */
PreviewSnapshotPtr PreviewHub::waitSnapshot(uint64_t& u64LastSeq, int32_t s32TimeoutMs) {
    PreviewSnapshotPtr spRet;
    std::unique_lock<std::mutex> stLock(m_mu);

    m_cv.wait_for(stLock, std::chrono::milliseconds(std::max(0, s32TimeoutMs)), [this, u64LastSeq] {
        return (true == m_bStop) ||
               (nullptr != m_spLatest && m_spLatest->m_u64Seq > u64LastSeq);
    });
    if (false == m_bStop && nullptr != m_spLatest && m_spLatest->m_u64Seq > u64LastSeq) {
        spRet = m_spLatest;
        u64LastSeq = spRet->m_u64Seq;
    }
    return spRet;
}

/**
 * @fn addSubscriber
 * @brief 订阅者 +1
 * @return 无
 */
void PreviewHub::addSubscriber() {
    std::lock_guard<std::mutex> stLock(m_mu);

    ++m_szSubscribers;
    return;
}

/**
 * @fn removeSubscriber
 * @brief 订阅者 -1
 * @return 无
 */
void PreviewHub::removeSubscriber() {
    std::lock_guard<std::mutex> stLock(m_mu);

    if (0 < m_szSubscribers) {
        --m_szSubscribers;
    }
    return;
}

/**
 * @fn getSubscriberCount
 * @brief 获取当前订阅者数量
 * @return 订阅者数量
 */
size_t PreviewHub::getSubscriberCount() const {
    size_t szRet = 0;

    {
        std::lock_guard<std::mutex> stLock(m_mu);
        szRet = m_szSubscribers;
    }
    return szRet;
}

/**
 * @fn hasSubscribers
 * @brief 是否有订阅者
 * @return true 有
 */
bool PreviewHub::hasSubscribers() const { return 0 < getSubscriberCount(); }

/**
 * @fn getConfig
 * @brief 获取预览配置
 * @return 配置引用
 */
const PreviewConfig& PreviewHub::getConfig() const { return m_stCfg; }

/**
 * @fn updateConfig
 * @brief 热更新预览参数（缩放尺寸、节流帧率、是否叠加框）
 * @param[in] stCfg 新配置，下一个发布周期生效
 * @return 无
 */
void PreviewHub::updateConfig(const PreviewConfig& stCfg) {
    std::lock_guard<std::mutex> stLock(m_mu);

    m_stCfg.m_s32Fps = (1 > stCfg.m_s32Fps) ? 1 : stCfg.m_s32Fps;
    m_stCfg.m_s32Width = stCfg.m_s32Width;
    m_stCfg.m_s32Height = stCfg.m_s32Height;
    m_stCfg.m_bOverlay = stCfg.m_bOverlay;
    m_stCfg.m_s32JpegQuality = stCfg.m_s32JpegQuality;
    return;
}

/**
 * @fn stop
 * @brief 停止分发并唤醒等待者
 * @return 无
 */
void PreviewHub::stop() {
    {
        std::lock_guard<std::mutex> stLock(m_mu);
        m_bStop = true;
    }
    m_cv.notify_all();
    return;
}

}  // namespace nawa
// [AI-END]
