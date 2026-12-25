#include "StdAfx.h"
#include "WamfImpl.h"
#include "../LibWamf/DriverApi.h"

WamfImpl::WamfImpl() : m_callback(), m_stopEvent(true, true)
{
}

WamfImpl::~WamfImpl()
{
    m_port.close();
    unregisterCallback();
}

void WamfImpl::destroy()
{
    delete this;
}

HRESULT WamfImpl::open()
{
    return m_port.connect(WamfAPI::kPortName);
}

HRESULT WamfImpl::blockDrive(_In_ LPCWSTR drive, _In_ bool block)
{
    WamfAPI::User::BlockDriveRequest request(drive, block);

    DWORD dummy;
    return m_port.sendMessage(&request, sizeof(request), nullptr, 0, &dummy);
}

HRESULT WamfImpl::isDriveBlocked(_In_ LPCWSTR drive)
{
    WamfAPI::User::IsDriveBlockedRequest request(drive);
    WamfAPI::User::IsDriveBlockedResponse response = {};

    DWORD bytesReturned = 0;

    HRESULT hr = m_port.sendMessage(&request, sizeof(request), &response, sizeof(response), &bytesReturned);

    if (FAILED(hr))
    {
        return hr;
    }

    if (bytesReturned != sizeof(response))
    {
        return E_UNEXPECTED;
    }

    return response.m_blocked ? S_OK : S_FALSE;
}

HRESULT WamfImpl::allowThisThread(_In_ bool allow)
{
    WamfAPI::User::AllowThisThreadRequest request(allow);

    DWORD dummy;
    return m_port.sendMessage(&request, sizeof(request), nullptr, 0, &dummy);
}

HRESULT WamfImpl::setAutoblock(_In_ bool autoblock)
{
    WamfAPI::User::SetAutoblockRequest request(autoblock);

    DWORD dummy;
    return m_port.sendMessage(&request, sizeof(request), nullptr, 0, &dummy);
}

HRESULT WamfImpl::registerCallback(_In_ IWamfCallback* callback)
{
    unregisterCallback();

    m_callback = callback;
    m_stopEvent.Reset();
    m_thread = std::thread(&WamfImpl::processRequests, this);
    m_port.registerReconnectCallback([&]{ allowNotifications(true); });

    allowNotifications(true);

    return S_OK;
}

void WamfImpl::unregisterCallback()
{
    if (m_thread.joinable())
    {
        m_port.unregisterReconnectCallback();
        allowNotifications(false);

        m_stopEvent.Set();

        m_thread.join();
        m_callback = nullptr;
    }
}

HRESULT WamfImpl::allowNotifications(_In_ bool allow)
{
    WamfAPI::User::AllowNotificationsRequest request(allow);

    DWORD dummy;
    return m_port.sendMessage(&request, sizeof(request), nullptr, 0, &dummy);
}

void WamfImpl::processRequests()
{
    CEvent overlappedEvent(true, false);
    
    OVERLAPPED overlapped = {};
    overlapped.hEvent = overlappedEvent;

    std::vector<byte>   message(sizeof(FILTER_MESSAGE_HEADER) + sizeof(WamfAPI::Kernel::Request));
    auto                messageHeader = reinterpret_cast<FILTER_MESSAGE_HEADER*>(&message.front());
    auto                baseRequest = reinterpret_cast<const WamfAPI::Kernel::Request*>(messageHeader + 1);

    for (;;)
    {
        //
        // Get a message from the driver.
        //

        HRESULT hr = m_port.receiveMessage(messageHeader, static_cast<DWORD>(message.size()), &overlapped);

        if (HRESULT_FROM_WIN32(ERROR_IO_PENDING) == hr)
        {
            HANDLE handles[] = { overlappedEvent, m_stopEvent };
            
            if (WAIT_OBJECT_0 != ::WaitForMultipleObjects(ARRAYSIZE(handles), handles, false, INFINITE))
            {
                ::CancelIo(m_port.getHandle());
                break;
            }

            DWORD dummy;
            hr = ::GetOverlappedResult(m_port.getHandle(), &overlapped, &dummy, false) ? S_OK : AtlHresultFromLastError();
        }

        if (FAILED(hr))
        {
            const int kDelayBeforeNextAttemptMilliseconds = 500;

            if (WAIT_TIMEOUT == ::WaitForSingleObject(m_stopEvent, kDelayBeforeNextAttemptMilliseconds))
            {
                continue;
            }

            break;
        }

        //
        // Dispatch the message.
        //

        switch (baseRequest->m_header.m_type)
        {
        case WamfAPI::Kernel::kOnDriveBlocked:
        {
            auto request = &baseRequest->m_onDriveBlockedRequest;

            m_callback->onDriveBlocked(request->m_volumePath);
        }
        break;

        case WamfAPI::Kernel::kOnDrivePlugged:
        {
            auto request = &baseRequest->m_onDrivePluggedRequest;

            m_callback->onDrivePlugged(request->m_volumePath);
        }
        break;

		case WamfAPI::Kernel::kOnDriveUnplugged:
		{
			auto request = &baseRequest->m_onDrivePluggedRequest;

			m_callback->onDriveUnplugged( request->m_volumePath );
		}
		break;

        default:
            assert(!"Unexpected");
        }
    }
}
