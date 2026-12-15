/**
 * @file test_core.cpp
 * @brief 无框架单测：letterbox、解码、NMS 与帧池
 * @date 2026-12-06
 */
// [AI-BEGIN]
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

#include "nawa/common/frame.h"
#include "nawa/dialog/sentence_split.h"
#include "nawa/io/frame_pool.h"
#include "nawa/postprocess/tracker.h"
#include "nawa/postprocess/yolo_decode.h"
#include "nawa/preprocess/preprocess.h"

namespace {

int32_t g_s32Failures = 0;

/**
 * @fn check
 * @brief 断言检查并输出结果
 * @param[in] bOk 条件是否成立
 * @param[in] pWhat 检查项描述
 * @return 无
 */
void check(bool bOk, const char* pWhat) {
    if (false == bOk) {
        std::printf("FAIL: %s\n", pWhat);
        ++g_s32Failures;
    } else {
        std::printf("ok  : %s\n", pWhat);
    }
    return;
}

/**
 * @fn checkNear
 * @brief 浮点近似断言
 * @param[in] f32Got 实测值
 * @param[in] f32Want 期望值
 * @param[in] f32Tol 容差
 * @param[in] pWhat 检查项描述
 * @return 无
 */
void checkNear(float f32Got, float f32Want, float f32Tol, const char* pWhat) {
    bool bOk = false;

    bOk = std::fabs(f32Got - f32Want) <= f32Tol;
    if (false == bOk) {
        std::printf("FAIL: %s (got %.3f want %.3f)\n", pWhat, f32Got, f32Want);
    }
    check(bOk, pWhat);
    return;
}

/**
 * @fn makeDetection
 * @brief 构造单目标 v8 布局输出张量
 * @param[in] s32ClassId 类别
 * @param[in] f32Cx 中心 x
 * @param[in] f32Cy 中心 y
 * @param[in] f32W 宽
 * @param[in] f32H 高
 * @param[in] f32Score 置信度
 * @param[in] s32Anchors 锚点数
 * @return 输出张量
 */
nawa::Tensor makeDetection(int32_t s32ClassId, float f32Cx, float f32Cy, float f32W, float f32H,
                           float f32Score, int32_t s32Anchors = 2) {
    nawa::Tensor stTensor;
    int32_t s32Attr = 0;

    stTensor.m_vecShape = {1, 84, s32Anchors};
    stTensor.m_vecData.assign(static_cast<size_t>(84 * s32Anchors), 0.f);
    stTensor.m_vecData[static_cast<size_t>(0 * s32Anchors + 0)] = f32Cx;
    stTensor.m_vecData[static_cast<size_t>(1 * s32Anchors + 0)] = f32Cy;
    stTensor.m_vecData[static_cast<size_t>(2 * s32Anchors + 0)] = f32W;
    stTensor.m_vecData[static_cast<size_t>(3 * s32Anchors + 0)] = f32H;
    s32Attr = 4 + s32ClassId;
    stTensor.m_vecData[static_cast<size_t>(s32Attr * s32Anchors + 0)] = f32Score;
    return stTensor;
}

/**
 * @fn testLetterbox
 * @brief 测试 letterbox 缩放、填充与通道顺序
 * @return 无
 */
void testLetterbox() {
    nawa::PreprocessConfig stCfg;
    nawa::Preprocessor stPre(stCfg);
    nawa::Buffer stBuf(320 * 240 * 3);
    nawa::ImageView stView;
    nawa::PreprocessOutput stOut;
    std::string sErr;
    int32_t s32X = 0;
    int32_t s32Y = 0;
    uint8_t* pPixel = nullptr;
    size_t szPlane = 0;
    size_t szInside = 0;

    for (s32Y = 0; s32Y < 240; ++s32Y) {
        for (s32X = 0; s32X < 320; ++s32X) {
            pPixel = stBuf.getPtr() + (static_cast<size_t>(s32Y) * 320 + s32X) * 3;
            pPixel[0] = 10;  // B
            pPixel[1] = 20;  // G
            pPixel[2] = 30;  // R
        }
    }
    stView.m_pData = stBuf.getPtr();
    stView.m_s32Width = 320;
    stView.m_s32Height = 240;
    stView.m_s32Stride = 320 * 3;
    stView.m_enFormat = nawa::PixelFormat::NAWA_PIXEL_FORMAT_BGR8;

    check(stPre.letterbox(stView, stOut, sErr), "letterbox succeeds");
    check(640 == stOut.m_s32Width && 640 == stOut.m_s32Height, "letterbox output is 640x640");
    checkNear(stOut.m_f32Scale, 2.0f, 1e-4f, "letterbox scale");
    check(0 == stOut.m_s32PadX && 80 == stOut.m_s32PadY, "letterbox padding");

    szPlane = 640u * 640u;
    checkNear(stOut.m_vecData[0], 114.f / 255.f, 1e-3f, "letterbox top pad value");
    szInside = static_cast<size_t>(80 + 10) * 640 + 10;
    checkNear(stOut.m_vecData[szInside], 30.f / 255.f, 1e-2f, "letterbox R channel order");
    checkNear(stOut.m_vecData[szPlane + szInside], 20.f / 255.f, 1e-2f, "letterbox G channel order");
    checkNear(stOut.m_vecData[2 * szPlane + szInside], 10.f / 255.f, 1e-2f, "letterbox B channel order");
    return;
}

/**
 * @fn testDecode
 * @brief 测试 v8 布局解码与置信度过滤
 * @return 无
 */
void testDecode() {
    nawa::Tensor stTensor = makeDetection(0, 320.f, 320.f, 100.f, 100.f, 0.9f);
    nawa::DecodeParams stParams;
    std::vector<nawa::Detection> vecDets;
    std::vector<nawa::Detection> vecNone;
    nawa::Tensor stLow = makeDetection(5, 320.f, 320.f, 50.f, 50.f, 0.1f);
    std::string sErr;

    check(nawa::decodeYolo(stTensor, stParams, 2.0f, 0, 80, 320, 240, vecDets, sErr), "decode succeeds");
    check(1 == vecDets.size(), "decode finds one detection");
    if (1 == vecDets.size()) {
        checkNear(vecDets[0].m_stBox.m_f32X1, 135.f, 0.5f, "decode x1");
        checkNear(vecDets[0].m_stBox.m_f32Y1, 95.f, 0.5f, "decode y1");
        checkNear(vecDets[0].m_stBox.m_f32X2, 185.f, 0.5f, "decode x2");
        checkNear(vecDets[0].m_stBox.m_f32Y2, 145.f, 0.5f, "decode y2");
        check(0 == vecDets[0].m_s32ClassId, "decode class id");
        check("person" == vecDets[0].m_sLabel, "decode label");
    }

    check(nawa::decodeYolo(stLow, stParams, 2.0f, 0, 80, 320, 240, vecNone, sErr), "decode low-conf runs");
    check(true == vecNone.empty(), "decode filters low confidence");
    return;
}

/**
 * @fn testDecodeEnd2End
 * @brief 测试 end2end 布局解码
 * @return 无
 */
void testDecodeEnd2End() {
    nawa::Tensor stTensor;
    nawa::DecodeParams stParams;
    std::vector<nawa::Detection> vecDets;
    std::string sErr;

    stTensor.m_vecShape = {1, 300, 6};
    stTensor.m_vecData.assign(static_cast<size_t>(300 * 6), 0.f);
    stTensor.m_vecData[0] = 100.f;  // x1
    stTensor.m_vecData[1] = 180.f;  // y1
    stTensor.m_vecData[2] = 200.f;  // x2
    stTensor.m_vecData[3] = 280.f;  // y2
    stTensor.m_vecData[4] = 0.8f;   // score
    stTensor.m_vecData[5] = 2.f;    // class

    check(nawa::decodeYolo(stTensor, stParams, 2.0f, 0, 80, 320, 240, vecDets, sErr),
          "decode end2end succeeds");
    check(1 == vecDets.size(), "decode end2end finds one detection");
    if (1 == vecDets.size()) {
        checkNear(vecDets[0].m_stBox.m_f32X1, 50.f, 0.5f, "end2end x1");
        checkNear(vecDets[0].m_stBox.m_f32Y1, 50.f, 0.5f, "end2end y1");
        checkNear(vecDets[0].m_stBox.m_f32X2, 100.f, 0.5f, "end2end x2");
        checkNear(vecDets[0].m_stBox.m_f32Y2, 100.f, 0.5f, "end2end y2");
        check(2 == vecDets[0].m_s32ClassId, "end2end class id");
    }
    return;
}

/**
 * @fn testNms
 * @brief 测试 NMS 抑制与跨类别保留
 * @return 无
 */
void testNms() {
    std::vector<nawa::Detection> vecDets(2);
    std::vector<nawa::Detection> vecTwo(2);

    vecDets[0].m_s32ClassId = 0;
    vecDets[0].m_f32Score = 0.9f;
    vecDets[0].m_stBox = {0.f, 0.f, 100.f, 100.f};
    vecDets[1].m_s32ClassId = 0;
    vecDets[1].m_f32Score = 0.8f;
    vecDets[1].m_stBox = {5.f, 5.f, 100.f, 100.f};
    nawa::nmsInPlace(vecDets, 0.45f);
    check(1 == vecDets.size(), "nms suppresses duplicate");

    vecTwo[0].m_s32ClassId = 0;
    vecTwo[0].m_stBox = {0.f, 0.f, 100.f, 100.f};
    vecTwo[1].m_s32ClassId = 1;
    vecTwo[1].m_stBox = {0.f, 0.f, 100.f, 100.f};
    nawa::nmsInPlace(vecTwo, 0.45f);
    check(2 == vecTwo.size(), "nms keeps different classes");
    return;
}

/**
 * @fn testFramePool
 * @brief 测试帧池分配与回收
 * @return 无
 */
void testFramePool() {
    nawa::FramePool stPool(2, 16);
    auto spA = stPool.acquire();
    auto spB = stPool.acquire();
    auto spC = stPool.acquire();
    nawa::FrameHandle spD;

    check(nullptr != spA.get() && nullptr != spB.get(), "pool hands out slots");
    check(nullptr == spC.get(), "pool returns nullptr when exhausted");
    spA.reset();
    check(1 == stPool.getFreeCount(), "released slot returns to pool");
    spD = stPool.acquire();
    check(nullptr != spD.get(), "released slot can be reacquired");
    return;
}

/**
 * @fn testTracker
 * @brief 测试跟踪器：跨帧 ID 稳定、持续时间递增、丢失超限后移除
 * @return 无
 */
void testTracker() {
    nawa::SimpleTracker stTracker(0.3f, 3);
    std::vector<nawa::Detection> vecDets;
    nawa::Detection stDet;
    int32_t s32FirstId = -1;
    int32_t s32Idx = 0;

    // 第 0 秒：一个目标出现，应分配新 ID 且时间从 0 开始
    stDet.m_stBox = {0.f, 0.f, 100.f, 100.f};
    stDet.m_s32ClassId = 0;
    vecDets.push_back(stDet);
    stTracker.update(vecDets, 0.0);
    s32FirstId = vecDets[0].m_s32TrackId;
    check(0 <= s32FirstId, "tracker assigns id on first sight");
    check(std::fabs(vecDets[0].m_f32AgeSec) < 1e-4f, "new target age starts at zero");

    // 第 2 秒：轻微位移仍应关联到同一 ID，持续时间变成 2 秒
    vecDets.clear();
    stDet.m_stBox = {3.f, 3.f, 101.f, 101.f};
    vecDets.push_back(stDet);
    stTracker.update(vecDets, 2.0);
    check(s32FirstId == vecDets[0].m_s32TrackId, "same target keeps id across frames");
    check(std::fabs(vecDets[0].m_f32AgeSec - 2.f) < 1e-3f, "age accumulates per target");

    // 第 2 秒新增一个目标：必须分配不同 ID，且各自计时独立
    stDet.m_stBox = {500.f, 500.f, 600.f, 600.f};
    stDet.m_s32ClassId = 1;
    vecDets.push_back(stDet);
    stTracker.update(vecDets, 2.0);
    check(vecDets[0].m_s32TrackId != vecDets[1].m_s32TrackId, "distinct targets get distinct ids");
    check(std::fabs(vecDets[1].m_f32AgeSec) < 1e-4f, "second target has its own timer");
    check(2 == stTracker.getTrackCount(), "tracker keeps both targets");

    // 连续空帧超过 maxMissed：目标应被移除
    vecDets.clear();
    for (s32Idx = 0; s32Idx < 5; ++s32Idx) {
        stTracker.update(vecDets, 3.0 + s32Idx);
    }
    check(0 == stTracker.getTrackCount(), "stale tracks are dropped after max missed frames");
    return;
}

/**
 * @fn testSentenceSplit
 * @brief 播报分句：句末必断、逗号够长才断、超长强制断
 * @return 无
 */
void testSentenceSplit() {
    std::vector<std::string> vecParts;

    vecParts = nawa::splitSpeechSentences("你好。今天不错！");
    check(2 == vecParts.size(), "split: hard breaks produce one chunk per sentence");
    check("你好。" == vecParts[0], "split: first chunk keeps its punctuation");

    // 逗号前不足 16 码点不断句
    vecParts = nawa::splitSpeechSentences("一二三四，五六七八。");
    check(1 == vecParts.size(), "split: short clause is not broken at comma");
    check(10 == nawa::countCodepoints(vecParts[0]), "split: chunk keeps every codepoint");

    // 逗号前达到 16 码点则断句
    vecParts = nawa::splitSpeechSentences("一二三四五六七八九十，一二三四五六七，八九");
    check(2 <= vecParts.size(), "split: long clause is broken at comma");

    // 无标点超长句按 32 码点强制切
    vecParts = nawa::splitSpeechSentences(std::string(70, 'a'));
    check(3 == vecParts.size(), "split: long text without punctuation is force split");
    check(32 == nawa::countCodepoints(vecParts[0]), "split: force split boundary is 32 chars");
    return;
}

}  // namespace

/**
 * @fn main
 * @brief 单元测试入口
 * @return 0: 全部通过, 1: 存在失败
 */
int main() {
    int32_t s32Ret = 0;

    testLetterbox();
    testDecode();
    testDecodeEnd2End();
    testNms();
    testFramePool();
    testTracker();
    testSentenceSplit();
    if (0 != g_s32Failures) {
        std::printf("\n%d test(s) failed\n", g_s32Failures);
        s32Ret = 1;
    } else {
        std::printf("\nall tests passed\n");
    }
    return s32Ret;
}
// [AI-END]
