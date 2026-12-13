/**
 * @file rtp_sink.cpp
 * @brief RFC6184 打包（单 NAL / FU-A）、SPS/PPS 提取与 SDP 重写
 * @date 2026-12-06
 */
// [AI-BEGIN]
#include "nawa/preview/rtp_sink.h"

#include <winsock2.h>
#include <ws2tcpip.h>

#include <chrono>
#include <cstring>
#include <fstream>
#include <random>
#include <string>

#include "nawa/common/log.h"
#include "nawa/common/thread_name.h"

namespace nawa {
namespace {

const size_t kMaxPayload = 1400;  // 预留 UDP/IP 头，避免分片
const uint8_t kPayloadType = 96;

/**
 * @fn findStartCode
 * @brief 在 Annex-B 码流中查找起始码
 * @param[in] pData 数据
 * @param[in] szLen 长度
 * @param[in] szFrom 起始偏移
 * @param[out] szNalStart NAL 负载起点
 * @return 起始码位置，未找到返回 npos
 */
size_t findStartCode(const uint8_t* pData, size_t szLen, size_t szFrom, size_t& szNalStart) {
    size_t szIdx = szFrom;

    szNalStart = 0;
    for (szIdx = szFrom; szIdx + 3 <= szLen; ++szIdx) {
        if (0 == pData[szIdx] && 0 == pData[szIdx + 1] && 1 == pData[szIdx + 2]) {
            szNalStart = szIdx + 3;
            return szIdx;
        }
        if (szIdx + 4 <= szLen && 0 == pData[szIdx] && 0 == pData[szIdx + 1] &&
            0 == pData[szIdx + 2] && 1 == pData[szIdx + 3]) {
            szNalStart = szIdx + 4;
            return szIdx;
        }
    }
    return std::string::npos;
}

}  // namespace

/**
 * @fn RtpSink
 * @brief 构造 RTP 推流
 * @param[in] spHub 预览中枢
 * @param[in] stCfg 预览配置
 * @return 无
 */
RtpSink::RtpSink(std::shared_ptr<PreviewHub> spHub, const PreviewConfig& stCfg)
    : m_spHub(std::move(spHub)), m_stCfg(stCfg) {
    return;
}

/**
 * @fn ~RtpSink
 * @brief 析构函数
 * @return 无
 */
RtpSink::~RtpSink() { stop(); }

/**
 * @fn start
 * @brief 启动编码与 RTP 发送
 * @param[out] sErr 错误信息
 * @return true 成功
 */
bool RtpSink::start(std::string& sErr) {
    bool bRet = false;
    WSADATA stWsa = {0};
    sockaddr_in stAddr = {0};
    int32_t s32W = 0;
    int32_t s32H = 0;
    std::mt19937 stRng(static_cast<uint32_t>(
        std::chrono::steady_clock::now().time_since_epoch().count()));

    do {
        if (true == m_bRunning.load()) {
            bRet = true;
            break;
        }
        if (0 != WSAStartup(MAKEWORD(2, 2), &stWsa)) {
            sErr = "rtp: WSAStartup failed";
            break;
        }

        s32W = (0 < m_stCfg.m_s32Width) ? m_stCfg.m_s32Width : 1280;
        s32H = (0 < m_stCfg.m_s32Height) ? m_stCfg.m_s32Height : 720;
        s32W &= ~1;
        s32H &= ~1;
        m_u32Fps = (0 < m_stCfg.m_s32Fps) ? static_cast<uint32_t>(m_stCfg.m_s32Fps) : 30;

        m_upEncoder = std::make_unique<MfH264Encoder>();
        if (false == m_upEncoder->open(s32W, s32H, static_cast<int32_t>(m_u32Fps),
                                       std::max(1, m_stCfg.m_s32RtpBitrateKbps),
                                       m_stCfg.m_s32RtpGopFrames, sErr)) {
            break;
        }

        m_uSocket = static_cast<uintptr_t>(::socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP));
        if (static_cast<uintptr_t>(-1) == m_uSocket) {
            sErr = "rtp: socket() failed";
            break;
        }
        stAddr.sin_family = AF_INET;
        stAddr.sin_port = htons(static_cast<u_short>(m_stCfg.m_s32RtpPort));
        if (0 != ::InetPtonA(AF_INET, m_stCfg.m_sRtpHost.c_str(), &stAddr.sin_addr)) {
            // 已成功解析
        } else {
            sErr = "rtp: invalid host " + m_stCfg.m_sRtpHost;
            break;
        }
        if (0 != ::connect(static_cast<SOCKET>(m_uSocket), reinterpret_cast<sockaddr*>(&stAddr),
                           sizeof(stAddr))) {
            sErr = "rtp: connect() failed";
            break;
        }

        m_u32Ssrc = stRng();
        m_u16Seq = static_cast<uint16_t>(stRng() & 0xFFFF);
        m_u32Timestamp = 0;
        m_bStop.store(false);
        m_bRunning.store(true);
        // RTP 无连接语义：运行期间始终编码
        m_spHub->addSubscriber();
        m_thLoop = std::thread([this] { loop(); });

        NAWA_LOGI("rtp: h264 -> udp://%s:%d  (%dx%d @%ufps %dkbps)",
                  m_stCfg.m_sRtpHost.c_str(), m_stCfg.m_s32RtpPort, s32W, s32H, m_u32Fps,
                  m_stCfg.m_s32RtpBitrateKbps);
        if (false == m_stCfg.m_sRtpSdpFile.empty()) {
            writeSdp();
        }
        bRet = true;
    } while (0);

    if (false == bRet) {
        stop();
    }
    return bRet;
}

/**
 * @fn stop
 * @brief 停止推流
 * @return 无
 */
void RtpSink::stop() {
    if (false == m_bRunning.exchange(false)) {
        return;
    }
    m_bStop.store(true);
    if (true == m_thLoop.joinable()) {
        m_thLoop.join();
    }
    m_spHub->removeSubscriber();
    if (nullptr != m_upEncoder.get()) {
        m_upEncoder->close();
        m_upEncoder.reset();
    }
    if (static_cast<uintptr_t>(-1) != m_uSocket) {
        closesocket(static_cast<SOCKET>(m_uSocket));
        m_uSocket = static_cast<uintptr_t>(-1);
    }
    NAWA_LOGI("rtp: stopped (frames=%llu packets=%llu dropped=%llu)",
              static_cast<unsigned long long>(m_u64Frames.load()),
              static_cast<unsigned long long>(m_u64Packets.load()),
              static_cast<unsigned long long>(m_u64Dropped.load()));
    return;
}

/**
 * @fn loop
 * @brief 编码 + 打包发送线程
 * @return 无
 */
void RtpSink::loop() {
    uint64_t u64Seq = 0;
    PreviewSnapshotPtr spSnap;
    H264Frame stFrame;
    std::string sErr;
    bool bSizeWarned = false;

    setCurrentThreadName("nawa-rtp");
    while (false == m_bStop.load()) {
        spSnap = m_spHub->waitSnapshot(u64Seq, 200);
        if (nullptr == spSnap.get()) {
            continue;
        }
        // 编码器（含 NV12 缓冲）在 open 时按固定尺寸分配；尺寸不符的帧必须丢弃，
        // 否则 bgrToNv12 会按旧尺寸读取更小的缓冲造成越界。
        if (spSnap->m_s32Width != m_upEncoder->getWidth() ||
            spSnap->m_s32Height != m_upEncoder->getHeight()) {
            if (false == bSizeWarned) {
                NAWA_LOGW("rtp: drop frame %dx%d (encoder expects %dx%d)", spSnap->m_s32Width,
                          spSnap->m_s32Height, m_upEncoder->getWidth(), m_upEncoder->getHeight());
                bSizeWarned = true;
            }
            m_u64Dropped.fetch_add(1);
            continue;
        }
        sErr.clear();
        if (false == m_upEncoder->encode(spSnap->m_vecBgr.data(), spSnap->m_s32Stride,
                                         m_s64FrameIndex * (10000000LL / static_cast<int64_t>(m_u32Fps)),
                                         stFrame, sErr)) {
            NAWA_LOGW("rtp: encode failed (%s)", sErr.c_str());
            continue;
        }
        ++m_s64FrameIndex;
        if (true == stFrame.m_vecAnnexB.empty()) {
            continue;  // 编码器仍在缓冲
        }
        sendFrame(stFrame);
        m_u64Frames.fetch_add(1);
    }
    return;
}

/**
 * @fn sendFrame
 * @brief 把一帧 Annex-B 码流打包成 RTP 并发送
 * @param[in] stFrame H.264 帧
 * @return 无
 */
void RtpSink::sendFrame(const H264Frame& stFrame) {
    size_t szPos = 0;
    size_t szNalStart = 0;
    size_t szNalEnd = 0;
    size_t szNext = 0;
    size_t szNextNalStart = 0;
    size_t szLen = stFrame.m_vecAnnexB.size();
    const uint8_t* pData = stFrame.m_vecAnnexB.data();
    uint8_t u8NalType = 0;

    szPos = findStartCode(pData, szLen, 0, szNalStart);
    while (std::string::npos != szPos) {
        szNext = findStartCode(pData, szLen, szNalStart, szNextNalStart);
        szNalEnd = (std::string::npos == szNext) ? szLen : szNext;
        if (szNalEnd > szNalStart) {
            szLen = szLen;  // 保持可读
            u8NalType = pData[szNalStart] & 0x1F;
            if (7 == u8NalType && true == m_vecSps.empty()) {
                m_vecSps.assign(pData + szNalStart, pData + szNalEnd);
            } else if (8 == u8NalType && true == m_vecPps.empty()) {
                m_vecPps.assign(pData + szNalStart, pData + szNalEnd);
            }
            sendNal(pData + szNalStart, szNalEnd - szNalStart, m_u32Timestamp,
                    (std::string::npos == szNext));
        }
        if (std::string::npos == szNext) {
            break;
        }
        szPos = szNext;
        szNalStart = szNextNalStart;
    }

    m_u32Timestamp += 90000u / m_u32Fps;
    if (false == m_bSpsInSdp && false == m_vecSps.empty() && false == m_vecPps.empty()) {
        writeSdp();  // SPS/PPS 到手后重写，补上 sprop-parameter-sets
    }
    return;
}

/**
 * @fn sendNal
 * @brief 发送单个 NAL（必要时 FU-A 分片）
 * @param[in] pNal NAL 数据
 * @param[in] szLen NAL 长度
 * @param[in] u32Ts RTP 时间戳
 * @param[in] bLast 是否为该帧最后一个 NAL
 * @return 无
 */
void RtpSink::sendNal(const uint8_t* pNal, size_t szLen, uint32_t u32Ts, bool bLast) {
    uint8_t achPacket[1500] = {0};
    uint8_t achHdr[12] = {0};
    size_t szOffset = 0;
    size_t szChunk = 0;
    size_t szCopy = 0;
    bool bFuA = (szLen > kMaxPayload);
    uint8_t u8NalHeader = pNal[0];
    uint8_t u8Nri = static_cast<uint8_t>(u8NalHeader & 0x60);
    int32_t s32Sent = 0;

    do {
        achHdr[0] = 0x80;                       // V=2
        achHdr[1] = kPayloadType & 0x7F;        // M=0
        achHdr[2] = static_cast<uint8_t>(m_u16Seq >> 8);
        achHdr[3] = static_cast<uint8_t>(m_u16Seq & 0xFF);
        achHdr[4] = static_cast<uint8_t>(u32Ts >> 24);
        achHdr[5] = static_cast<uint8_t>(u32Ts >> 16);
        achHdr[6] = static_cast<uint8_t>(u32Ts >> 8);
        achHdr[7] = static_cast<uint8_t>(u32Ts & 0xFF);
        achHdr[8] = static_cast<uint8_t>(m_u32Ssrc >> 24);
        achHdr[9] = static_cast<uint8_t>(m_u32Ssrc >> 16);
        achHdr[10] = static_cast<uint8_t>(m_u32Ssrc >> 8);
        achHdr[11] = static_cast<uint8_t>(m_u32Ssrc & 0xFF);

        if (false == bFuA) {
            if (12 + szLen > sizeof(achPacket)) {
                break;
            }
            std::memcpy(achPacket, achHdr, 12);
            std::memcpy(achPacket + 12, pNal, szLen);
            if (true == bLast) {
                achPacket[1] |= 0x80;  // Marker
            }
            s32Sent = ::send(static_cast<SOCKET>(m_uSocket), reinterpret_cast<const char*>(achPacket),
                             static_cast<int>(12 + szLen), 0);
            if (0 < s32Sent) {
                m_u64Packets.fetch_add(1);
            } else {
                m_u64Dropped.fetch_add(1);
            }
            ++m_u16Seq;
            break;
        }

        // FU-A 分片
        szOffset = 1;  // 跳过原始 NAL 头
        while (szOffset < szLen) {
            szChunk = szLen - szOffset;
            szCopy = (szChunk > (kMaxPayload - 2)) ? (kMaxPayload - 2) : szChunk;
            std::memcpy(achPacket, achHdr, 12);
            achPacket[12] = static_cast<uint8_t>((u8Nri | 28));  // FU-A
            achPacket[13] = static_cast<uint8_t>((u8NalHeader & 0x1F));  // 原始类型
            if (1 == szOffset) {
                achPacket[13] |= 0x80;  // Start
            }
            if ((szOffset + szCopy) >= szLen) {
                achPacket[13] |= 0x40;  // End
                if (true == bLast) {
                    achPacket[1] |= 0x80;  // Marker
                }
            }
            std::memcpy(achPacket + 14, pNal + szOffset, szCopy);
            s32Sent = ::send(static_cast<SOCKET>(m_uSocket),
                             reinterpret_cast<const char*>(achPacket),
                             static_cast<int>(14 + szCopy), 0);
            if (0 < s32Sent) {
                m_u64Packets.fetch_add(1);
            } else {
                m_u64Dropped.fetch_add(1);
            }
            ++m_u16Seq;
            szOffset += szCopy;
        }
    } while (0);
    return;
}

/**
 * @fn writeSdp
 * @brief 写出 SDP 文件（含 sprop-parameter-sets）
 * @return 无
 */
void RtpSink::writeSdp() {
    std::ofstream ofs;
    std::string sSdp;
    std::string sSprop;

    do {
        if (true == m_stCfg.m_sRtpSdpFile.empty()) {
            break;
        }
        if (false == m_vecSps.empty() && false == m_vecPps.empty()) {
            sSprop = "a=fmtp:96 packetization-mode=1;sprop-parameter-sets=" + base64(m_vecSps.data(), m_vecSps.size()) +
                     "," + base64(m_vecPps.data(), m_vecPps.size()) + "\r\n";
        }
        sSdp = "v=0\r\n"
               "o=- 0 0 IN IP4 " + m_stCfg.m_sRtpHost + "\r\n"
               "s=nawa\r\n"
               "c=IN IP4 " + m_stCfg.m_sRtpHost + "\r\n"
               "t=0 0\r\n"
               "m=video " + std::to_string(m_stCfg.m_s32RtpPort) + " RTP/AVP 96\r\n"
               "a=rtpmap:96 H264/90000\r\n" +
               sSprop + "a=control:track1\r\n";
        ofs.open(m_stCfg.m_sRtpSdpFile, std::ios::binary | std::ios::trunc);
        if (false == ofs.is_open()) {
            NAWA_LOGW("rtp: cannot write sdp %s", m_stCfg.m_sRtpSdpFile.c_str());
            break;
        }
        ofs << sSdp;
        ofs.close();
        if (false == sSprop.empty()) {
            m_bSpsInSdp = true;
        }
        NAWA_LOGI("rtp: sdp written to %s (sprop=%s)", m_stCfg.m_sRtpSdpFile.c_str(),
                  (false == sSprop.empty()) ? "yes" : "pending");
    } while (0);
    return;
}

/**
 * @fn base64
 * @brief 标准 base64 编码
 * @param[in] pData 数据
 * @param[in] szLen 长度
 * @return 编码字符串
 */
std::string RtpSink::base64(const uint8_t* pData, size_t szLen) {
    std::string sRet;
    static const char* kTable =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    size_t szIdx = 0;
    uint32_t u32Acc = 0;
    int32_t s32Bits = 0;

    for (szIdx = 0; szIdx < szLen; ++szIdx) {
        u32Acc = (u32Acc << 8) | pData[szIdx];
        s32Bits += 8;
        while (s32Bits >= 6) {
            s32Bits -= 6;
            sRet.push_back(kTable[(u32Acc >> s32Bits) & 0x3F]);
        }
    }
    if (0 < s32Bits) {
        sRet.push_back(kTable[(u32Acc << (6 - s32Bits)) & 0x3F]);
    }
    while (0 != (sRet.size() % 4)) {
        sRet.push_back('=');
    }
    return sRet;
}

}  // namespace nawa
// [AI-END]
