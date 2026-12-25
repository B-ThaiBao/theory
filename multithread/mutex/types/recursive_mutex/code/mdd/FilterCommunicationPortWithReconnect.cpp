#include "stdafx.h"
#include "FilterCommunicationPortWithReconnect.h"

const int kRetryRequestsCount = 1;

HRESULT FilterCommunicationPortWithReconnect::connect(LPCWSTR portName)
{
    m_portName = portName;

    HRESULT hr = ::FilterConnectCommunicationPort(portName, 0, nullptr, 0, nullptr, &m_port.m_h);

    if (S_OK == hr)
    {
        m_portClosed = false;
    }

    return hr;
}

HRESULT FilterCommunicationPortWithReconnect::sendMessage(LPVOID inBuffer, DWORD inBufferSize, LPVOID outBuffer, DWORD outBufferSize, LPDWORD bytesReturned)
{
    return doWithReconnect([&]{ return ::FilterSendMessage(m_port, inBuffer, inBufferSize, outBuffer, outBufferSize, bytesReturned); });
}

HRESULT FilterCommunicationPortWithReconnect::receiveMessage(PFILTER_MESSAGE_HEADER messageBuffer, DWORD messageBufferSize, LPOVERLAPPED overlapped)
{
    return doWithReconnect([&]{ return ::FilterGetMessage(m_port, messageBuffer, messageBufferSize, overlapped); });
}

HANDLE FilterCommunicationPortWithReconnect::getHandle()
{
    return m_port.m_h;
}

HRESULT FilterCommunicationPortWithReconnect::reconnect()
{
    const int kRetryCount = 60;
    const int kTimeDelay = 500;

    HRESULT hr = S_OK;

    for (int i = 0; i < kRetryCount; ++i)
    {
        if (m_portClosed)
        {
            break;
        }

        m_port.Close();

        hr = connect(m_portName);

        if (S_OK == hr)
        {
            return hr;
        }

        ::Sleep(kTimeDelay);
    }

    if (S_OK != hr)
    {
        m_portClosed = true;
    }

    return hr;
}

HRESULT FilterCommunicationPortWithReconnect::doWithReconnect(std::function<HRESULT()> method)
{
    HRESULT hr = E_HANDLE;

    for (int i = 0;;++i)
    {
        std::unique_lock<std::recursive_mutex> lock(m_processingMutex);

        hr = method();
        if (S_OK == hr || HRESULT_FROM_WIN32(ERROR_IO_PENDING) == hr)
        {
            break;
        }

        if (i >= kRetryRequestsCount)
        {
            break;
        }

        if (E_HANDLE == hr)
        {
            hr = reconnect();

            std::lock_guard<std::recursive_mutex> callbackLock(m_callbackMutex);

            if (!m_portClosed && m_reconnectCallback)
            {
                m_reconnectCallback();
            }
        }
    }

    return hr;
}

void FilterCommunicationPortWithReconnect::registerReconnectCallback(std::function<void()> callback)
{
    std::lock_guard<std::recursive_mutex> lock(m_callbackMutex);
    m_reconnectCallback = callback;
}

void FilterCommunicationPortWithReconnect::unregisterReconnectCallback()
{
    std::lock_guard<std::recursive_mutex> lock(m_callbackMutex);
    m_reconnectCallback = nullptr;
}

void FilterCommunicationPortWithReconnect::close()
{
    m_port.Close();
    m_portClosed = true;
}
