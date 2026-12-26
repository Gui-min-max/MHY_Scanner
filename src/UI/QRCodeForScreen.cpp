#include "QRCodeForScreen.h"

#include <chrono>
#include <thread>

#include <QFuture>
#include <QtConcurrent/QtConcurrent>
#include <opencv2/opencv.hpp>

#include "ScreenScan.h"
#include "ScreenShotDXGI.hpp"

QRCodeForScreen::QRCodeForScreen(QObject* parent) :
    QThread(parent),
    m_stop(false)
{
    m_config = &ConfigDate::getInstance();
}

QRCodeForScreen::~QRCodeForScreen()
{
    if (!this->isInterruptionRequested())
    {
        m_stop.store(false);
    }
    this->requestInterruption();
    this->wait();
}

void QRCodeForScreen::setLoginInfo1(const std::string& uid, const std::string& mid, const std::string& token)
{
    this->uid = uid;
    this->stoken = token;
    this->mid = mid;
}

void QRCodeForScreen::setLoginInfo(const std::string& uid, const std::string& token, const std::string& name)
{
    this->uid = uid;
    this->stoken = token;
    this->m_name = name;
}

void QRCodeForScreen::handleDecodedQR(const std::string& qrcodeText)
{
    if (qrcodeText.size() < 85)
    {
        return;
    }

    const std::string_view view(qrcodeText.c_str() + 79, 3);
    const std::string ticket(qrcodeText.data() + qrcodeText.size() - 24, 24);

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
                emit loginConfirm(gameType, true);
            }
        }
        else
        {
            emit loginResults(ScanRet::FAILURE_1);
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
                emit loginConfirm(GameType::Honkai3_BiliBili, true);
            }
        }
        else
        {
            emit loginResults(ScanRet::FAILURE_1);
        }
        stop();
    }
}

void QRCodeForScreen::scanLoop()
{
    threadPool.setMaxThreadCount(threadNumber);
    ScreenShotDXGI screenshotdxgi;
    int w{ 0 };
    int h{ 0 };
    if (!screenshotdxgi.InitDevice())
    {
        emit loginResults(ScanRet::FAILURE_1);
        return;
    }
    screenshotdxgi.InitDupl(0, w, h);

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

        const int frameStatus = screenshotdxgi.getFrame(100);
        if (frameStatus == 2)
        {
            continue;
        }
        if (frameStatus == 1)
        {
            screenshotdxgi.ResetDupl();
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
            screenshotdxgi.InitDupl(0, w, h);
            continue;
        }

        cv::Rect dirtyRect;
        const bool hasDirty = screenshotdxgi.getDirtyBoundingRect(dirtyRect);

        cv::Mat gray;
        const bool copied = screenshotdxgi.copyFrameToGrayMat(gray);
        screenshotdxgi.doneWithFrame();
        if (!copied || gray.empty())
        {
            continue;
        }
#ifndef SHOW
        cv::imshow("Video_Stream", gray);
        cv::waitKey(1);
#endif
        const uint64_t curFrame = frameIndex++;
        threadPool.tryStart([this, gray = std::move(gray), curFrame, hasDirty, dirtyRect]() {
            const cv::Rect* priorityPtr = (hasDirty && curFrame > 0) ? &dirtyRect : nullptr;
            const std::string qrcodeText = FastDecodeGrayQR(gray, curFrame, priorityPtr);
            if (!qrcodeText.empty())
            {
                handleDecodedQR(qrcodeText);
            }
        });
    }

    threadPool.waitForDone();
}

void QRCodeForScreen::continueLastLogin()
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

void QRCodeForScreen::run()
{
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_ABOVE_NORMAL);
    ret = ScanRet::UNKNOW;
    m_stop.store(true);

    const ServerType warmTarget = servertype;
    QThreadPool::globalInstance()->start([warmTarget]() {
        WarmupMhyConnections(warmTarget);
    });

#ifndef SHOW
    cv::namedWindow("Video_Stream", cv::WINDOW_AUTOSIZE);
#endif
    if (servertype == ServerType::Official || servertype == ServerType::BH3_BiliBili)
    {
        scanLoop();
    }
#ifndef SHOW
    cv::destroyWindow("Video_Stream");
#endif
}

void QRCodeForScreen::stop()
{
    m_stop.store(false);
}

void QRCodeForScreen::setServerType(const ServerType servertype)
{
    this->servertype = servertype;
}
