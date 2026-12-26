#pragma once

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <vector>

#include <d3d11.h>
#include <dxgi1_2.h>
#include <opencv2/core.hpp>

#pragma comment(lib, "d3d11.lib")

class ScreenShotDXGI
{
public:
    ScreenShotDXGI() :
        m_Device(nullptr),
        m_Context(nullptr),
        m_DeskDupl(nullptr),
        m_AcquiredDesktopImage(nullptr),
        m_AcquiredDesktopImage_copy(nullptr),
        selectedAdapter(nullptr),
        m_monitorIdx(0),
        m_width(0),
        m_height(0)
    {
    }
    ~ScreenShotDXGI()
    {
        ResetDupl();

        if (m_Context)
        {
            m_Context->Release();
            m_Context = nullptr;
        }

        if (m_Device)
        {
            m_Device->Release();
            m_Device = nullptr;
        }

        if (selectedAdapter)
        {
            selectedAdapter->Release();
            selectedAdapter = nullptr;
        }
    }

    void ResetDupl()
    {
        if (m_AcquiredDesktopImage)
        {
            m_AcquiredDesktopImage->Release();
            m_AcquiredDesktopImage = nullptr;
        }
        if (m_AcquiredDesktopImage_copy)
        {
            m_AcquiredDesktopImage_copy->Release();
            m_AcquiredDesktopImage_copy = nullptr;
        }
        if (m_DeskDupl)
        {
            m_DeskDupl->Release();
            m_DeskDupl = nullptr;
        }
        m_DeskDupl_state = false;
        m_stagingWidth = 0;
        m_stagingHeight = 0;
        m_lastFrameInfo = {};
    }

    bool InitDevice()
    {
        ChooseAdapter();

        HRESULT hr{ S_OK };
        D3D_FEATURE_LEVEL FeatureLevels[] = {
            D3D_FEATURE_LEVEL_11_0,
            D3D_FEATURE_LEVEL_10_1,
            D3D_FEATURE_LEVEL_10_0,
            D3D_FEATURE_LEVEL_9_1
        };
        UINT NumFeatureLevels = ARRAYSIZE(FeatureLevels);

        D3D_FEATURE_LEVEL FeatureLevel;

        hr = D3D11CreateDevice(
            selectedAdapter,
            D3D_DRIVER_TYPE_UNKNOWN,
            nullptr,
            D3D11_CREATE_DEVICE_BGRA_SUPPORT,
            FeatureLevels,
            NumFeatureLevels,
            D3D11_SDK_VERSION,
            &m_Device,
            &FeatureLevel,
            &m_Context);
        if (SUCCEEDED(hr))
        {
            return true;
        }
        return false;
    }

    bool InitDupl(UINT monitorIdx, int& duplWidth, int& duplHeight)
    {
        if (!m_Device)
        {
            return false;
        }
        m_monitorIdx = monitorIdx;
        HRESULT hr = S_FALSE;
        IDXGIDevice* DxgiDevice = nullptr;
        hr = m_Device->QueryInterface(__uuidof(IDXGIDevice), reinterpret_cast<void**>(&DxgiDevice));
        if (FAILED(hr))
        {
            return false;
        }

        IDXGIAdapter* DxgiAdapter = nullptr;
        hr = DxgiDevice->GetParent(__uuidof(IDXGIAdapter), reinterpret_cast<void**>(&DxgiAdapter));
        DxgiDevice->Release();
        DxgiDevice = nullptr;
        if (FAILED(hr))
        {
            return false;
        }

        IDXGIOutput* DxgiOutput = nullptr;
        hr = DxgiAdapter->EnumOutputs(m_monitorIdx, &DxgiOutput);
        DxgiAdapter->Release();
        DxgiAdapter = nullptr;
        if (FAILED(hr))
        {
            return false;
        }

        IDXGIOutput1* DxgiOutput1 = nullptr;
        hr = DxgiOutput->QueryInterface(__uuidof(IDXGIOutput1), reinterpret_cast<void**>(&DxgiOutput1));

        DxgiOutput->Release();
        DxgiOutput = nullptr;

        if (FAILED(hr))
        {
            return false;
        }

        hr = DxgiOutput1->DuplicateOutput(m_Device, &m_DeskDupl);
        DxgiOutput1->Release();
        DxgiOutput1 = nullptr;

        if (FAILED(hr))
        {
            return false;
        }

        DXGI_OUTDUPL_DESC outDuplDesc;
        m_DeskDupl->GetDesc(&outDuplDesc);

        duplWidth = static_cast<int>(outDuplDesc.ModeDesc.Width);
        duplHeight = static_cast<int>(outDuplDesc.ModeDesc.Height);
        m_width = duplWidth;
        m_height = duplHeight;

        m_DeskDupl_state = true;
        return true;
    }

    /*
     * @brief Get
     * @param timeout
     * @return 0 success
     * @return 1 duplication error (needs ResetDupl + InitDupl)
     * @return 2 wait timeout / no new frame
     */
    int getFrame(int timeout = 100)
    {
        if (!m_DeskDupl_state || !m_DeskDupl)
        {
            return 1;
        }
        if (m_AcquiredDesktopImage)
        {
            m_AcquiredDesktopImage->Release();
            m_AcquiredDesktopImage = nullptr;
        }

        IDXGIResource* DesktopResource = nullptr;
        DXGI_OUTDUPL_FRAME_INFO FrameInfo{};

        HRESULT hr = m_DeskDupl->AcquireNextFrame(timeout, &FrameInfo, &DesktopResource);

        if (FAILED(hr))
        {
            if (DesktopResource)
            {
                DesktopResource->Release();
                DesktopResource = nullptr;
            }
            if (hr == DXGI_ERROR_WAIT_TIMEOUT)
            {
                return 2;
            }
            m_DeskDupl_state = false;
            return 1;
        }

        m_lastFrameInfo = FrameInfo;

        hr = DesktopResource->QueryInterface(__uuidof(ID3D11Texture2D), reinterpret_cast<void**>(&m_AcquiredDesktopImage));

        DesktopResource->Release();
        DesktopResource = nullptr;

        if (FAILED(hr))
        {
            return 2;
        }
        return 0;
    }

    bool getDirtyBoundingRect(cv::Rect& outRect)
    {
        if (!m_DeskDupl_state || !m_DeskDupl || m_lastFrameInfo.TotalMetadataBufferSize == 0)
        {
            return false;
        }
        if (m_dirtyRectBuffer.size() < m_lastFrameInfo.TotalMetadataBufferSize)
        {
            m_dirtyRectBuffer.resize(m_lastFrameInfo.TotalMetadataBufferSize);
        }

        UINT bufSize = 0;
        HRESULT hr = m_DeskDupl->GetFrameDirtyRects(
            static_cast<UINT>(m_dirtyRectBuffer.size()),
            reinterpret_cast<RECT*>(m_dirtyRectBuffer.data()),
            &bufSize);
        if (FAILED(hr) || bufSize < sizeof(RECT))
        {
            return false;
        }

        const size_t count = bufSize / sizeof(RECT);
        const RECT* rects = reinterpret_cast<const RECT*>(m_dirtyRectBuffer.data());

        int minX = rects[0].left;
        int minY = rects[0].top;
        int maxX = rects[0].right;
        int maxY = rects[0].bottom;
        for (size_t i = 1; i < count; ++i)
        {
            minX = (std::min)(minX, static_cast<int>(rects[i].left));
            minY = (std::min)(minY, static_cast<int>(rects[i].top));
            maxX = (std::max)(maxX, static_cast<int>(rects[i].right));
            maxY = (std::max)(maxY, static_cast<int>(rects[i].bottom));
        }

        constexpr int kPad = 16;
        minX = (std::max)(0, minX - kPad);
        minY = (std::max)(0, minY - kPad);
        maxX = (std::min)(m_width, maxX + kPad);
        maxY = (std::min)(m_height, maxY + kPad);

        if (maxX <= minX || maxY <= minY)
        {
            return false;
        }
        outRect = cv::Rect(minX, minY, maxX - minX, maxY - minY);
        return true;
    }

    bool copyFrameToGrayMat(cv::Mat& outGray)
    {
        if (!m_AcquiredDesktopImage || !m_Context || !m_Device)
        {
            return false;
        }

        if (!ensureStagingTexture())
        {
            return false;
        }

        m_Context->CopyResource(m_AcquiredDesktopImage_copy, m_AcquiredDesktopImage);

        D3D11_MAPPED_SUBRESOURCE mapRes{};
        UINT subresource = D3D11CalcSubresource(0, 0, 0);
        HRESULT hr = m_Context->Map(m_AcquiredDesktopImage_copy, subresource, D3D11_MAP_READ, 0, &mapRes);
        if (FAILED(hr) || mapRes.pData == nullptr)
        {
            return false;
        }

        outGray.create(m_stagingHeight, m_stagingWidth, CV_8UC1);
        const uint8_t* baseSrc = static_cast<const uint8_t*>(mapRes.pData);
        for (int y = 0; y < m_stagingHeight; ++y)
        {
            const uint8_t* srcRow = baseSrc + static_cast<size_t>(y) * static_cast<size_t>(mapRes.RowPitch);
            uint8_t* dstRow = outGray.ptr<uint8_t>(y);
            for (int x = 0; x < m_stagingWidth; ++x)
            {
                dstRow[x] = srcRow[x * 4 + 1];
            }
        }

        m_Context->Unmap(m_AcquiredDesktopImage_copy, subresource);
        return true;
    }

    bool copyFrameToBuffer(BYTE** buffer, long bufferSize)
    {
        if (!m_AcquiredDesktopImage || !m_Context || !m_Device || !buffer || !*buffer)
        {
            return false;
        }

        if (!ensureStagingTexture())
        {
            return false;
        }

        m_Context->CopyResource(m_AcquiredDesktopImage_copy, m_AcquiredDesktopImage);

        D3D11_MAPPED_SUBRESOURCE mapRes{};
        UINT subresource = D3D11CalcSubresource(0, 0, 0);

        HRESULT hr = m_Context->Map(m_AcquiredDesktopImage_copy, subresource, D3D11_MAP_READ, 0, &mapRes);
        if (FAILED(hr) || mapRes.pData == nullptr)
        {
            return false;
        }
        BYTE* dptr = *buffer;
        const size_t rowBytes = static_cast<size_t>(m_stagingWidth) * 4;
        if (mapRes.RowPitch == rowBytes && static_cast<size_t>(bufferSize) >= rowBytes * static_cast<size_t>(m_stagingHeight))
        {
            memcpy_s(dptr, bufferSize, mapRes.pData, rowBytes * static_cast<size_t>(m_stagingHeight));
        }
        else
        {
            const uint8_t* baseSrc = static_cast<const uint8_t*>(mapRes.pData);
            size_t remaining = static_cast<size_t>(bufferSize);
            for (int y = 0; y < m_stagingHeight && remaining >= rowBytes; ++y)
            {
                std::memcpy(dptr + static_cast<size_t>(y) * rowBytes,
                            baseSrc + static_cast<size_t>(y) * static_cast<size_t>(mapRes.RowPitch),
                            rowBytes);
                remaining -= rowBytes;
            }
        }
        m_Context->Unmap(m_AcquiredDesktopImage_copy, subresource);
        return true;
    }

    bool doneWithFrame()
    {
        if (!m_DeskDupl)
        {
            return false;
        }
        HRESULT hr = m_DeskDupl->ReleaseFrame();
        if (FAILED(hr))
        {
            return false;
        }

        if (m_AcquiredDesktopImage)
        {
            m_AcquiredDesktopImage->Release();
            m_AcquiredDesktopImage = nullptr;
        }

        return true;
    }

private:
    bool ensureStagingTexture()
    {
        if (m_AcquiredDesktopImage_copy)
        {
            return true;
        }
        D3D11_TEXTURE2D_DESC desc{};
        m_AcquiredDesktopImage->GetDesc(&desc);
        D3D11_TEXTURE2D_DESC copyImageDesc{};
        copyImageDesc.Width = desc.Width;
        copyImageDesc.Height = desc.Height;
        copyImageDesc.Format = desc.Format;
        copyImageDesc.ArraySize = 1;
        copyImageDesc.BindFlags = 0;
        copyImageDesc.MiscFlags = 0;
        copyImageDesc.SampleDesc.Count = 1;
        copyImageDesc.SampleDesc.Quality = 0;
        copyImageDesc.MipLevels = 1;
        copyImageDesc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        copyImageDesc.Usage = D3D11_USAGE_STAGING;
        HRESULT hr = m_Device->CreateTexture2D(&copyImageDesc, nullptr, &m_AcquiredDesktopImage_copy);
        if (FAILED(hr))
        {
            return false;
        }
        m_stagingWidth = static_cast<int>(desc.Width);
        m_stagingHeight = static_cast<int>(desc.Height);
        return true;
    }

    void ChooseAdapter()
    {
        if (selectedAdapter)
        {
            selectedAdapter->Release();
            selectedAdapter = nullptr;
        }
        IDXGIFactory1* dxgiFactory{ nullptr };
        HRESULT hr{ CreateDXGIFactory1(__uuidof(IDXGIFactory1), (void**)&dxgiFactory) };

        if (FAILED(hr))
        {
            return;
        }
        IDXGIAdapter1* candidate{ nullptr };
        for (UINT i = 0; dxgiFactory->EnumAdapters1(i, &candidate) != DXGI_ERROR_NOT_FOUND; ++i)
        {
            DXGI_ADAPTER_DESC1 desc{};
            candidate->GetDesc1(&desc);
            if (!(desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE))
            {
                selectedAdapter = candidate;
                break;
            }
            candidate->Release();
            candidate = nullptr;
        }
        dxgiFactory->Release();
    }

private:
    ID3D11Device* m_Device;
    ID3D11DeviceContext* m_Context;
    IDXGIOutputDuplication* m_DeskDupl;
    bool m_DeskDupl_state = false;

    UINT m_monitorIdx;
    int m_width;
    int m_height;
    int m_stagingWidth{ 0 };
    int m_stagingHeight{ 0 };
    DXGI_OUTDUPL_FRAME_INFO m_lastFrameInfo{};
    std::vector<BYTE> m_dirtyRectBuffer;
    ID3D11Texture2D* m_AcquiredDesktopImage;
    ID3D11Texture2D* m_AcquiredDesktopImage_copy;

    IDXGIAdapter1* selectedAdapter;
};
