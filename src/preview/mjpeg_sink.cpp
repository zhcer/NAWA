/**
 * @file mjpeg_sink.cpp
 * @brief httplib 路由、JPEG 编码线程与请求时快照
 * @date 2026-12-06
 * @details chunked provider 每连接独立序号，否则会重复推同一帧
 */
// [AI-BEGIN]
#include "nawa/preview/mjpeg_sink.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <fstream>
#include <sstream>
#include <string>

#include "httplib.h"
#include "nawa/common/log.h"
#include "nawa/common/thread_name.h"
#include "nawa/preview/jpeg_encoder.h"

namespace nawa {
namespace {

const char* kPageHtml = R"(<!doctype html>
<html lang="zh">
<head>
<meta charset="utf-8">
<title>nawa preview</title>
<style>
  body{margin:0;background:#111;color:#ddd;font:14px/1.5 system-ui,sans-serif}
  header{padding:10px 16px;background:#1b1b1b;border-bottom:1px solid #333}
  main{display:flex;flex-direction:column;align-items:center;padding:12px;gap:8px}
  img{max-width:100%;border:1px solid #444;border-radius:6px}
  code{color:#8bd}
  a{color:#8bd}
</style>
</head>
<body>
<header>nawa 实时预览 · MJPEG · <code>/snapshot.jpg</code> 单帧</header>
<main><img id="v" src="/stream" alt="stream">
<p>单帧：<code>/snapshot.jpg</code> · RTP(SDP)：<a href="/stream.sdp">/stream.sdp</a>（VLC 打开本链接）</p></main>
<script>
  const img = document.getElementById('v');
  img.onerror = () => { setTimeout(() => { img.src = '/stream?t=' + Date.now(); }, 1000); };
</script>
</body>
</html>
)";

}  // namespace

/**
 * @fn MjpegSink
 * @brief 构造 MJPEG 输出
 * @param[in] spHub 预览中枢
 * @param[in] stCfg 预览配置
 * @return 无
 */
MjpegSink::MjpegSink(std::shared_ptr<PreviewHub> spHub, const PreviewConfig& stCfg)
    : m_spHub(std::move(spHub)), m_stCfg(stCfg) {
    return;
}

/**
 * @fn ~MjpegSink
 * @brief 析构函数
 * @return 无
 */
MjpegSink::~MjpegSink() { stop(); }

/**
 * @fn setRouteRegistrar
 * @brief 注入额外路由注册回调，必须在 start 前调用
 * @param[in] fnRegistrar 回调，参数为内部 HTTP 服务器
 * @return 无
 */
void MjpegSink::setRouteRegistrar(std::function<void(httplib::Server&)> fnRegistrar) {
    m_fnRegistrar = std::move(fnRegistrar);
    return;
}

/**
 * @fn updateConfig
 * @brief 热更新编码参数（JPEG 质量等）
 * @param[in] stCfg 新配置
 * @return 无
 */
void MjpegSink::updateConfig(const PreviewConfig& stCfg) {
    std::lock_guard<std::mutex> stLock(m_muCfg);

    m_stCfg.m_s32JpegQuality = stCfg.m_s32JpegQuality;
    m_stCfg.m_s32Width = stCfg.m_s32Width;
    m_stCfg.m_s32Height = stCfg.m_s32Height;
    m_stCfg.m_s32Fps = stCfg.m_s32Fps;
    m_stCfg.m_bOverlay = stCfg.m_bOverlay;
    return;
}

/**
 * @fn getStats
 * @brief 获取 MJPEG 计数快照
 * @return 计数快照
 */
MjpegStats MjpegSink::getStats() const {
    MjpegStats stRet;

    stRet.m_szSubscribers = m_spHub->getSubscriberCount();
    stRet.m_u64Encoded = m_u64FramesEncoded.load();
    stRet.m_u64Failures = m_u64EncodeFailures.load();
    stRet.m_szLastJpegBytes = m_szLastJpegBytes.load();
    return stRet;
}

/**
 * @fn getJpegQuality
 * @brief 读取当前 JPEG 质量
 * @return 质量值
 */
int32_t MjpegSink::getJpegQuality() const {
    int32_t s32Ret = 0;

    {
        std::lock_guard<std::mutex> stLock(m_muCfg);
        s32Ret = m_stCfg.m_s32JpegQuality;
    }
    return s32Ret;
}

/**
 * @fn start
 * @brief 启动编码线程与 HTTP 服务
 * @param[out] sErr 错误信息
 * @return true 成功
 */
bool MjpegSink::start(std::string& sErr) {
    bool bRet = false;
    int32_t s32Port = 0;

    do {
        if (true == m_bRunning.load()) {
            bRet = true;
            break;
        }
        m_upServer = std::make_unique<httplib::Server>();
        s32Port = m_stCfg.m_s32HttpPort;

        // 便于对端设备（VLC 等）直接以 URL 方式打开 RTP 会话
        m_upServer->Get("/stream.sdp", [this](const httplib::Request&, httplib::Response& stRes) {
            std::ifstream ifs;
            std::stringstream ssBuf;

            if (true == m_stCfg.m_sRtpSdpFile.empty()) {
                stRes.status = 404;
                stRes.set_content("rtp is disabled", "text/plain");
                return;
            }
            ifs.open(m_stCfg.m_sRtpSdpFile, std::ios::binary);
            if (false == ifs.is_open()) {
                stRes.status = 404;
                stRes.set_content("sdp not ready", "text/plain");
                return;
            }
            ssBuf << ifs.rdbuf();
            ifs.close();
            stRes.set_content(ssBuf.str(), "application/sdp");
        });

        m_upServer->Get("/snapshot.jpg", [this](const httplib::Request&, httplib::Response& stRes) {
            std::vector<uint8_t> vecJpeg;
            uint64_t u64Seq = 0;
            std::string sErr;

            // 临时成为订阅者，驱动编码线程产出一帧
            m_spHub->addSubscriber();
            if (false == waitJpeg(vecJpeg, u64Seq, 2000)) {
                PreviewSnapshotPtr spSnap = m_spHub->waitSnapshot(u64Seq, 0);
                if (nullptr != spSnap.get()) {
                    if (true == encodeJpegBgr(spSnap->m_vecBgr.data(), spSnap->m_s32Width,
                                              spSnap->m_s32Height, spSnap->m_s32Stride,
                                              getJpegQuality(), vecJpeg, sErr)) {
                        NAWA_LOGD("preview: snapshot encoded on demand");
                    }
                }
            }
            m_spHub->removeSubscriber();

            if (true == vecJpeg.empty()) {
                stRes.status = 503;
                stRes.set_content("no frame yet", "text/plain");
                return;
            }
            stRes.set_content(reinterpret_cast<const char*>(vecJpeg.data()), vecJpeg.size(),
                              "image/jpeg");
        });

        m_upServer->Get(
            "/stream",
            [this](const httplib::Request&, httplib::Response& stRes) {
                // 每个连接独立记录已发送序号（否则每次回调都会重发同一帧）
                auto spLastSeq = std::make_shared<uint64_t>(0);
                stRes.set_chunked_content_provider(
                    "multipart/x-mixed-replace; boundary=frame",
                    [this, spLastSeq](size_t, httplib::DataSink& stSink) {
                        std::vector<uint8_t> vecJpeg;
                        std::string sHeader;
                        bool bWrote = false;

                        if (false == m_bRunning.load()) {
                            return false;
                        }
                        if (false == waitJpeg(vecJpeg, *spLastSeq, 1000)) {
                            return true;  // 超时：保持连接，继续等待
                        }
                        sHeader = "--frame\r\nContent-Type: image/jpeg\r\nContent-Length: " +
                                  std::to_string(vecJpeg.size()) + "\r\n\r\n";
                        bWrote = stSink.write(sHeader.data(), sHeader.size()) &&
                                 stSink.write(reinterpret_cast<const char*>(vecJpeg.data()),
                                              vecJpeg.size()) &&
                                 stSink.write("\r\n", 2);
                        return bWrote;
                    },
                    [this](bool) { m_spHub->removeSubscriber(); });
                m_spHub->addSubscriber();
                NAWA_LOGI("preview: mjpeg client connected (subscribers=%zu)",
                          m_spHub->getSubscriberCount());
            });

        // 调试台路由复用同一端口；未注入时退回内置静态页
        if (nullptr != m_fnRegistrar) {
            m_fnRegistrar(*m_upServer);
        } else {
            m_upServer->Get("/", [](const httplib::Request&, httplib::Response& stRes) {
                stRes.set_content(kPageHtml, "text/html; charset=utf-8");
            });
        }

        if (false == m_upServer->bind_to_port("0.0.0.0", s32Port)) {
            sErr = "preview: cannot bind http port " + std::to_string(s32Port);
            break;
        }

        m_bStop.store(false);
        m_thServer = std::thread([this] { m_upServer->listen_after_bind(); });
        m_thEncode = std::thread([this] { encodeLoop(); });
        m_bRunning.store(true);
        NAWA_LOGI("preview: mjpeg http://127.0.0.1:%d/  (stream=%d,%d @%dfps, overlay=%s)",
                  s32Port, (0 < m_stCfg.m_s32Width) ? m_stCfg.m_s32Width : 0,
                  (0 < m_stCfg.m_s32Height) ? m_stCfg.m_s32Height : 0, m_stCfg.m_s32Fps,
                  (true == m_stCfg.m_bOverlay) ? "on" : "off");
        bRet = true;
    } while (0);

    return bRet;
}

/**
 * @fn stop
 * @brief 停止服务并回收线程
 * @return 无
 */
void MjpegSink::stop() {
    if (false == m_bRunning.exchange(false)) {
        return;
    }
    m_bStop.store(true);
    m_cvJpeg.notify_all();
    if (nullptr != m_upServer.get()) {
        m_upServer->stop();
    }
    if (true == m_thServer.joinable()) {
        m_thServer.join();
    }
    if (true == m_thEncode.joinable()) {
        m_thEncode.join();
    }
    NAWA_LOGI("preview: mjpeg stopped (encoded=%llu failures=%llu)",
              static_cast<unsigned long long>(m_u64FramesEncoded.load()),
              static_cast<unsigned long long>(m_u64EncodeFailures.load()));
    return;
}

/**
 * @fn encodeLoop
 * @brief 编码线程：有订阅者时把最新快照编码为 JPEG
 * @return 无
 */
void MjpegSink::encodeLoop() {
    uint64_t u64Seq = 0;
    PreviewSnapshotPtr spSnap;
    std::vector<uint8_t> vecJpeg;
    std::string sErr;

    setCurrentThreadName("nawa-mjpeg");
    while (false == m_bStop.load()) {
        if (false == m_spHub->hasSubscribers()) {
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
            continue;
        }
        spSnap = m_spHub->waitSnapshot(u64Seq, 200);
        if (nullptr == spSnap.get()) {
            continue;
        }
        sErr.clear();
        if (false == encodeJpegBgr(spSnap->m_vecBgr.data(), spSnap->m_s32Width, spSnap->m_s32Height,
                                   spSnap->m_s32Stride, getJpegQuality(), vecJpeg, sErr)) {
            m_u64EncodeFailures.fetch_add(1);
            if (1 == m_u64EncodeFailures.load()) {
                NAWA_LOGW("preview: jpeg encode failed (%s)", sErr.c_str());
            }
            continue;
        }
        m_szLastJpegBytes.store(vecJpeg.size());
        {
            std::lock_guard<std::mutex> stLock(m_muJpeg);
            m_vecLatestJpeg.swap(vecJpeg);
            ++m_u64JpegSeq;
        }
        NAWA_LOGD("preview: encoded seq=%llu %dx%d dets=%zu", m_u64JpegSeq, spSnap->m_s32Width,
                  spSnap->m_s32Height, spSnap->m_vecDetections.size());
        m_u64FramesEncoded.fetch_add(1);
        m_cvJpeg.notify_all();
    }
    return;
}

/**
 * @fn waitJpeg
 * @brief 等待比 u64LastSeq 更新的 JPEG
 * @param[out] vecJpeg 输出 JPEG
 * @param[inout] u64LastSeq 已发送序号
 * @param[in] s32TimeoutMs 超时毫秒
 * @return true 拿到新图
 */
bool MjpegSink::waitJpeg(std::vector<uint8_t>& vecJpeg, uint64_t& u64LastSeq,
                         int32_t s32TimeoutMs) {
    bool bRet = false;
    std::unique_lock<std::mutex> stLock(m_muJpeg);

    m_cvJpeg.wait_for(stLock, std::chrono::milliseconds(std::max(0, s32TimeoutMs)), [this, u64LastSeq] {
        return (true == m_bStop.load()) || (m_u64JpegSeq > u64LastSeq && false == m_vecLatestJpeg.empty());
    });
    if (false == m_bStop.load() && m_u64JpegSeq > u64LastSeq && false == m_vecLatestJpeg.empty()) {
        vecJpeg = m_vecLatestJpeg;
        u64LastSeq = m_u64JpegSeq;
        bRet = true;
    }
    return bRet;
}

}  // namespace nawa
// [AI-END]
