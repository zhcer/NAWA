#pragma once
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <map>
#include <string>
#include <cstdint>
#include <mutex>
#include <vector>
#include "nawa/neural/addressing.h"

namespace nawa {
/// 最近一次推理的墙钟耗时和累计次数。
struct ModelMeter {
    std::atomic<int64_t> count{0}, micros{-1}, active{0};
    std::atomic<const char*> reason{"尚未调用"};
    int64_t load() const { return count.load(); }
};
struct ModelCall {
    ModelMeter& meter;
    std::chrono::steady_clock::time_point start=std::chrono::steady_clock::now();
    ModelCall(ModelMeter& metric,const char* cause):meter(metric) {
        ++meter.count;
        ++meter.active;
        meter.reason=cause;
    }
    ~ModelCall() {
        meter.micros=std::chrono::duration_cast<std::chrono::microseconds>(
            std::chrono::steady_clock::now()-start).count();
        --meter.active;
    }
};
/// 本机实时音频和推理调度的共享计数器，时间均为 steady_clock 毫秒。
struct WakeRuntime {
    std::mutex sampleMutex;
    std::string lastSpeech, sampleWav;
    static int64_t now() {
        return std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now().time_since_epoch()).count();
    }
    bool enabled=false, adaptive=false, echo=false, gazeWake=false, proactive=false;
    std::atomic<int64_t> gazeUntil{0},returnEvent{0};
    int64_t absentSince=-1, lastEvent=-1, lastGaze=-1;
    int gazeCount=0;
    /// 由编排线程串行投递，摄像头断流不算离开。
    void observePresence(bool present,bool looking,int64_t time) {
        if(!present && absentSince<0) absentSince=time;
        if(present && absentSince>=0) {
            if(proactive && time-absentSince>=60000 && (lastEvent<0 || time-lastEvent>=1800000)
                && !awake() && !speaking && !listening) {
                returnEvent=time;
                lastEvent=time;
            }
            absentSince=-1;
        }
        if(!present || !looking || time-lastGaze>2500) gazeCount=0;
        if(present && looking) {
            lastGaze=time;
            gazeCount=std::min(3,gazeCount+1);
            if(gazeWake && gazeCount>=2) gazeUntil=time+2000;
        } else gazeUntil=0;
    }
    int window=30000;
    std::atomic<bool> speaking{false}, ready{false}, listening{false};
    std::atomic<int64_t> until{0}, playbackEnd{0};
    std::atomic<int64_t> hits{0},denied{0},echoes{0},nextFace{0},ttsStart{0};
    std::atomic<uint64_t> playbackGeneration{0};
    ModelMeter vad,kws,asr,speaker,llm,tts,face,det,emotion;
    std::atomic<bool> audioReady{false};
    std::atomic<bool> netReady{false}, netEnabled{false}, netProfile{false};
    std::atomic<float> netScore{0.0F}, netSimilarity{0.0F};
    std::atomic<int> netVersion{0};
    std::mutex addressingMutex;
    neural::MultimodalState addressingState;
    neural::AddressingCandidate addressingCandidate;
    void updateAddressing(const neural::MultimodalState& state, bool shadow=true) {
        std::lock_guard<std::mutex> lock(addressingMutex);
        addressingState = state;
        addressingCandidate = neural::fuseAddressing(state, shadow);
    }
    neural::AddressingCandidate addressing() {
        std::lock_guard<std::mutex> lock(addressingMutex);
        return addressingCandidate;
    }
    std::atomic<uint64_t> netFrames{0}, netHits{0}, streamHits{0};
    std::atomic<int> streamLeadMs{-1};
    std::atomic<bool> needObjects{false},needFace{false};
    std::mutex visual;
    std::condition_variable updated;
    uint64_t objectSeq=0,faceSeq=0;
    std::map<std::string,int32_t> objects;
    bool visible=false;
    std::string gaze, expression;
    bool awake() const { return now()<until.load(); }
    void renew() { until=now()+window; }
    bool overlap(int64_t begin) const {
        return speaking || (playbackEnd>0 && begin<=playbackEnd.load()+350);
    }
    /// 4 kHz 参考环，按块估计直达回声延迟和增益，仅抵消强相关分量。
    std::mutex mutex;
    std::vector<float> reference=std::vector<float>(8000);
    size_t cursor=0;
    void render(const int16_t* pcm,int n,int rate) {
        if(!echo || rate<4000) return;
        std::lock_guard<std::mutex> lock(mutex);
        for(int i=0;i<n*4000/rate;++i) {
            reference[cursor++%reference.size()]=pcm[i*rate/4000]/32768.f;
        }
    }
    void cancel(float* pcm,int n) {
        if(!echo || n<128 || n>16000 || !overlap(now())) return;
        std::lock_guard<std::mutex> lock(mutex);
        const size_t len=n/4, size=reference.size();
        double energy=1e-8,best=0,gain=0;
        size_t pos=0;
        for(size_t i=0;i<len;++i) energy+=pcm[i*4]*pcm[i*4];
        for(size_t lag=0;lag<=2000 && lag+len<=cursor;lag++) {
            double cross=0,power=1e-8;
            const size_t start=cursor-len-lag;
            for(size_t i=0;i<len;i+=2) {
                float r=reference[(start+i)%size];
                cross+=pcm[i*4]*r;
                power+=r*r;
            }
            double score=cross*cross*2/(power*energy);
            if(score>best) {best=score;gain=cross/power;pos=start;}
        }
        if(best>0.60 && energy>1e-5) {
            ++echoes;
            for(int i=0;i<n;++i) pcm[i]=std::clamp(pcm[i]-float(gain)*reference[(pos+i/4)%size],-1.f,1.f);
        }
    }
};
inline WakeRuntime& wakeRuntime() {static WakeRuntime state;return state;}
} // namespace nawa
