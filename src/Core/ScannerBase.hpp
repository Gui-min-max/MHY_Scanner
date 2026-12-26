#pragma once

#include <atomic>
#include <cstdint>
#include <functional>
#include <map>
#include <string>
#include <string_view>
#include <utility>

#include <opencv2/core.hpp>
#include <ReadBarcode.h>
#include <BarcodeFormat.h>

#include "ApiDefs.hpp"

inline std::string FastDecodeGrayQR(const cv::Mat& gray, uint64_t frameIndex, const cv::Rect* priorityRect = nullptr)
{
    if (gray.empty() || gray.type() != CV_8UC1)
    {
        return {};
    }

    static const ZXing::ReaderOptions kFastOpts = ZXing::ReaderOptions()
                                                      .setFormats(ZXing::BarcodeFormat::QRCode)
                                                      .setBinarizer(ZXing::Binarizer::FixedThreshold)
                                                      .setTryHarder(false)
                                                      .setTryRotate(false)
                                                      .setTryInvert(false)
                                                      .setMaxNumberOfSymbols(1);

    const cv::Rect fullRect(0, 0, gray.cols, gray.rows);
    auto scanSubRect = [&](const cv::Rect& r) -> std::string {
        const cv::Rect clamped = r & fullRect;
        if (clamped.width < 64 || clamped.height < 64)
        {
            return {};
        }
        const uint8_t* ptr = gray.ptr<uint8_t>(clamped.y) + clamped.x;
        auto res = ZXing::ReadBarcode(
            { ptr, clamped.width, clamped.height, ZXing::ImageFormat::Lum, static_cast<int>(gray.step) },
            kFastOpts);
        return res.isValid() ? res.text() : std::string{};
    };

    if (priorityRect != nullptr)
    {
        if (std::string text = scanSubRect(*priorityRect); !text.empty())
        {
            return text;
        }
    }

    const cv::Rect centerRoi(gray.cols / 4, gray.rows / 5, gray.cols / 2, (gray.rows * 3) / 5);
    if (std::string text = scanSubRect(centerRoi); !text.empty())
    {
        return text;
    }

    if (frameIndex == 0 || (frameIndex % 4) == 0)
    {
        return scanSubRect(fullRect);
    }

    return {};
}

class ScannerBase
{
public:
    struct BH3ComboCache
    {
        bool valid{ false };
        std::string open_id{};
        std::string combo_token{};
        std::string combo_id{};
    };

    void setAutoLogin(bool enabled)
    {
        autoLogin.store(enabled, std::memory_order_relaxed);
    }

    void setBH3ComboCache(std::string openId, std::string comboToken, std::string comboId)
    {
        bh3Combo.open_id = std::move(openId);
        bh3Combo.combo_token = std::move(comboToken);
        bh3Combo.combo_id = std::move(comboId);
        bh3Combo.valid = true;
    }

    void clearBH3ComboCache()
    {
        bh3Combo = {};
    }

    GameType gameType{};
    std::string_view scanUrl{};
    std::string_view confirmUrl{};
    std::string lastTicket;
    std::string passportUrl;
    std::string uid;
    std::string mid;
    std::string stoken{};
    std::atomic<bool> autoLogin{ false };
    BH3ComboCache bh3Combo{};
    std::map<std::string_view, std::function<void()>> setGameType{
        { "8F3", [this]() {
             gameType = GameType::Honkai3;
             scanUrl = api::mhy::bh3::qrcode_scan;
         } },
        { "9E&", [this]() {
             gameType = GameType::Genshin;
             scanUrl = api::mhy::hk4e::qrcode_scan;
         } },
        { "8F%", [this]() {
             gameType = GameType::HonkaiStarRail;
             scanUrl = api::mhy::hkrpg::qrcode_scan;
         } },
        { "%BA", [this]() {
             gameType = GameType::ZenlessZoneZero;
             scanUrl = api::mhy::nap::qrcode_scan;
         } },
    };
};