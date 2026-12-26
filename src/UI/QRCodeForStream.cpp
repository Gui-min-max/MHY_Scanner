#include "QRCodeForStream.h"

#include <algorithm>
#include <chrono>
#include <cstring>
#include <string>
#include <string_view>
#include <thread>

#include <opencv2/opencv.hpp>

#include "MhyApi.hpp"

#include <Windows.h>

QRCodeForStream::QRCodeForStream(QObject* parent) :
    QThread(parent),
    pAvdictionary(nullptr),
    pAVFormatContext(nullptr),
    pSwsContext(nullptr),
    pAVFrame(nullptr),
    pAVPacket(nullptr),
    pAVCodecContext(nullptr),
    m_stop(false),
    servertype(ServerType::Official)
{
    av_log_set_level(AV_LOG_FATAL);
    m_config = &(ConfigDate::getInstance());
}

QRCodeForStream::~QRCodeForStream()
{
    if (!this->isInterruptionRequested())
    {
        m_stop.store(false);
    }
    this->requestInterruption();
    this->wait();
}

void QRCodeForStream::setLoginInfo1(const std::string& uid, const std::string& mid, const std::string& token)
{
    this->uid = uid;
    this->stoken = token;
    this->mid = mid;
}

void QRCodeForStream::setLoginInfo(const std::string_view uid, const std::string_view stoken, const std::string& name)
{
    this->uid = uid;
    this->stoken = stoken;
    this->m_name = name;
}

void QRCodeForStream::setServerType(const ServerType servertype)
{
    this->servertype = servertype;
}

bool QRCodeForStream::extractGrayFrame(cv::Mat& outGray)
{
    if (!pAVFrame || pAVFrame->width <= 0 || pAVFrame->height <= 0 || pAVFrame->data[0] == nullptr)
    {
        return false;
    }

    const int w = pAVFrame->width;
    const int h = pAVFrame->height;
    switch (pAVFrame->format)
    {
    case AV_PIX_FMT_YUV420P:
    case AV_PIX_FMT_YUVJ420P:
    case AV_PIX_FMT_NV12:
    case AV_PIX_FMT_NV21:
    case AV_PIX_FMT_YUV422P:
    case AV_PIX_FMT_YUV444P:
    case AV_PIX_FMT_GRAY8:
    {
        outGray.create(h, w, CV_8UC1);
        const int srcStride = pAVFrame->linesize[0];
        if (srcStride == w)
        {
            std::memcpy(outGray.data, pAVFrame->data[0], static_cast<size_t>(w) * static_cast<size_t>(h));
        }
        else
        {
            for (int y = 0; y < h; ++y)
            {
                std::memcpy(outGray.ptr<uint8_t>(y),
                            pAVFrame->data[0] + static_cast<size_t>(y) * static_cast<size_t>(srcStride),
                            static_cast<size_t>(w));
            }
        }
        return true;
    }
    default:
    {
        if (pSwsContext == nullptr)
        {
            pSwsContext = sws_getContext(
                w, h, static_cast<AVPixelFormat>(pAVFrame->format),
                w, h, AV_PIX_FMT_GRAY8, SWS_POINT, nullptr, nullptr, nullptr);
            if (pSwsContext == nullptr)
            {
                return false;
            }
        }
        outGray.create(h, w, CV_8UC1);
        uint8_t* dstData[1] = { outGray.data };
        const int dstLinesize[1] = { static_cast<int>(outGray.step) };
        sws_scale(pSwsContext, pAVFrame->data, pAVFrame->linesize, 0, h, dstData, dstLinesize);
        return true;
    }
    }
}

void QRCodeForStream::handleDecodedQR(const std::string& qrcodeText)
{
    if (qrcodeText.size() < 85)
    {
        return;
    }

    const std::string_view view(qrcodeText.c_str() + 79, 3);
    const std::string ticket(qrcodeText.c_str() + qrcodeText.size() - 24, 24);

    if (servertype == ServerType::Official)
    {
        if (!setGameType.contains(view))
        {
            return;
        }
        std::unique_lock<std::mutex> lock(mtx, std::try_to_lock);
        if (!lock.owns_lock() || !m_stop.load())
        {
            return;
        }
        if (lastTicket == ticket)
        {
            return;
        }
        setGameType[view]();
        std::string pUrl = PandaScanQRCode(scanUrl.data(), ticket, gameType);
        if (!pUrl.empty())
        {
            passportUrl = pUrl;
            lastTicket = ticket;
            if (autoLogin.load(std::memory_order_relaxed))
            {
                continueLastLogin();
            }
            else
            {
                Q_EMIT loginConfirm(gameType, false);
            }
        }
        else
        {
            Q_EMIT loginResults(ScanRet::FAILURE_1);
        }
        stop();
    }
    else if (servertype == ServerType::BH3_BiliBili)
    {
        if (view != "8F3")
        {
            return;
        }
        std::unique_lock<std::mutex> lock(mtx, std::try_to_lock);
        if (!lock.owns_lock() || !m_stop.load())
        {
            return;
        }
        if (lastTicket == ticket)
        {
            return;
        }
        if (ret = scanCheck(ticket); ret == ScanRet::SUCCESS)
        {
            lastTicket = ticket;
            if (autoLogin.load(std::memory_order_relaxed))
            {
                continueLastLogin();
            }
            else
            {
                Q_EMIT loginConfirm(GameType::Honkai3_BiliBili, false);
            }
        }
        else
        {
            Q_EMIT loginResults(ret);
        }
        stop();
    }
}

void QRCodeForStream::scanLoop()
{
    uint64_t frameIndex = 0;
    auto lastWarmup = std::chrono::steady_clock::now();

    while (m_stop.load())
    {
        const auto now = std::chrono::steady_clock::now();
        if (now - lastWarmup >= std::chrono::seconds(25))
        {
            lastWarmup = now;
            const ServerType warmTarget = servertype;
            QThreadPool::globalInstance()->start([warmTarget]() {
                WarmupMhyConnections(warmTarget);
            });
        }

        if (av_read_frame(pAVFormatContext, pAVPacket) < 0)
        {
            ret = ScanRet::LIVESTOP;
            break;
        }
        if (pAVPacket->stream_index != videoStreamIndex)
        {
            av_packet_unref(pAVPacket);
            continue;
        }
        avcodec_send_packet(pAVCodecContext, pAVPacket);
        av_packet_unref(pAVPacket);
        if (pAVFrame == nullptr)
        {
            std::cerr << "Error allocating frame" << std::endl;
            ret = ScanRet::LIVESTOP;
            break;
        }

        while (avcodec_receive_frame(pAVCodecContext, pAVFrame) == 0)
        {
            cv::Mat gray;
            if (extractGrayFrame(gray))
            {
#ifndef SHOW
                cv::imshow("Video_Stream", gray);
                cv::waitKey(1);
#endif
                const uint64_t curFrame = frameIndex++;
                threadPool.tryStart([this, gray = std::move(gray), curFrame]() {
                    const std::string qrcodeText = FastDecodeGrayQR(gray, curFrame);
                    if (!qrcodeText.empty())
                    {
                        handleDecodedQR(qrcodeText);
                    }
                });
            }
            av_frame_unref(pAVFrame);
        }
    }
}

void QRCodeForStream::setStreamHW()
{
    videoStreamWidth = pAVCodecContext->width;
    videoStreamHeight = pAVCodecContext->height;
}

void QRCodeForStream::stop()
{
    m_stop.store(false);
}

void QRCodeForStream::setUrl(const std::string& url, const std::map<std::string, std::string> heard)
{
    streamUrl = url;
    for (const auto& it : heard)
    {
        av_dict_set(&pAvdictionary, it.first.c_str(), it.second.c_str(), 0);
    }
    av_dict_set(&pAvdictionary, "fflags", "nobuffer", 0);
    av_dict_set(&pAvdictionary, "flags", "low_delay", 0);
    av_dict_set(&pAvdictionary, "analyzeduration", "0", 0);
    av_dict_set(&pAvdictionary, "probesize", "32768", 0);
    av_dict_set(&pAvdictionary, "max_delay", "0", 0);
    av_dict_set(&pAvdictionary, "rw_timeout", "5000000", 0);
}

auto QRCodeForStream::init() -> bool
{
    pAVFormatContext = avformat_alloc_context();
    if (pAVFormatContext == nullptr)
    {
        std::cerr << "Error allocating format context" << std::endl;
        return false;
    }
    pAVFormatContext->flags |= AVFMT_FLAG_NOBUFFER | AVFMT_FLAG_FLUSH_PACKETS;

    if (avformat_open_input(&pAVFormatContext, streamUrl.c_str(), nullptr, &pAvdictionary) != 0)
    {
        std::cerr << "Error opening input file" << std::endl;
        return false;
    }
    if (avformat_find_stream_info(pAVFormatContext, nullptr) < 0)
    {
        std::cerr << "Error finding stream information" << std::endl;
        return false;
    }
    AVStream* videoStream = nullptr;
    for (unsigned int i = 0; i < pAVFormatContext->nb_streams; i++)
    {
        if (pAVFormatContext->streams[i]->codecpar->codec_type == AVMEDIA_TYPE_VIDEO && videoStream == nullptr)
        {
            videoStream = pAVFormatContext->streams[i];
            videoStreamIndex = videoStream->index;
        }
        else
        {
            pAVFormatContext->streams[i]->discard = AVDISCARD_ALL;
        }
    }
    if (videoStream == nullptr)
    {
        std::cerr << "No video stream found" << std::endl;
        return false;
    }
    const AVCodec* decoder{ avcodec_find_decoder(videoStream->codecpar->codec_id) };
    if (decoder == nullptr)
    {
        std::cerr << "Codec not found" << std::endl;
        return false;
    }
    pAVCodecContext = avcodec_alloc_context3(decoder);
    avcodec_parameters_to_context(pAVCodecContext, videoStream->codecpar);
    pAVCodecContext->flags |= AV_CODEC_FLAG_LOW_DELAY;
    pAVCodecContext->flags2 |= AV_CODEC_FLAG2_FAST;
    pAVCodecContext->thread_type = FF_THREAD_SLICE;
    const int hwThreads = static_cast<int>(std::thread::hardware_concurrency());
    pAVCodecContext->thread_count = (std::max)(1, (std::min)(4, hwThreads > 0 ? hwThreads : 2));
    if (avcodec_open2(pAVCodecContext, decoder, nullptr) < 0)
    {
        std::cerr << "Error opening codec" << std::endl;
        return false;
    }
    setStreamHW();
    pSwsContext = nullptr;
    pAVPacket = av_packet_alloc();
    pAVFrame = av_frame_alloc();
    return true;
}

void QRCodeForStream::continueLastLogin()
{
    switch (servertype)
    {
        using enum ServerType;
    case Official:
    {
        if (!QRCodeLogin<QRLoginAction::Scan>(stoken, mid, passportUrl))
        {
            Q_EMIT loginResults(ScanRet::FAILURE_2);
            break;
        }
        if (QRCodeLogin<QRLoginAction::Confirm>(stoken, mid, passportUrl))
        {
            Q_EMIT loginResults(ScanRet::SUCCESS);
        }
        else
        {
            Q_EMIT loginResults(ScanRet::FAILURE_2);
        }
    }
    break;
    case BH3_BiliBili:
    {
        if (bh3Combo.valid)
        {
            ret = scanConfirmWithCombo(lastTicket, bh3Combo.open_id, bh3Combo.combo_token, bh3Combo.combo_id, m_name);
            if (ret == ScanRet::FAILURE_2)
            {
                ret = scanConfirm(lastTicket, uid, stoken, m_name);
            }
        }
        else
        {
            ret = scanConfirm(lastTicket, uid, stoken, m_name);
        }
        Q_EMIT loginResults(ret);
    }
    break;
    default:
        break;
    }
}

void QRCodeForStream::run()
{
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_ABOVE_NORMAL);
    threadPool.setMaxThreadCount(threadNumber);
    m_stop.store(true);
    ret = ScanRet::UNKNOW;

    const ServerType warmTarget = servertype;
    QThreadPool::globalInstance()->start([warmTarget]() {
        WarmupMhyConnections(warmTarget);
    });

    if (init())
    {
#ifndef SHOW
        cv::namedWindow("Video_Stream", cv::WINDOW_AUTOSIZE);
        cv::resizeWindow("Video_Stream", videoStreamWidth / 2, videoStreamHeight / 2);
#endif
        scanLoop();
    }
    else
    {
        ret = ScanRet::STREAMERROR;
    }

    threadPool.waitForDone();

    if (ret == ScanRet::LIVESTOP || ret == ScanRet::STREAMERROR)
    {
        emit loginResults(ret);
    }
#ifndef SHOW
    cv::destroyWindow("Video_Stream");
#endif
    avformat_close_input(&pAVFormatContext);
    avcodec_free_context(&pAVCodecContext);
    sws_freeContext(pSwsContext);
    av_dict_free(&pAvdictionary);
    av_frame_free(&pAVFrame);
    av_packet_free(&pAVPacket);
    pAVFormatContext = nullptr;
    pAVCodecContext = nullptr;
    pSwsContext = nullptr;
    pAvdictionary = nullptr;
    pAVFrame = nullptr;
    pAVPacket = nullptr;
}