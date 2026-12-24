#pragma once

class FilterCommunicationPortWithReconnect
{
public:
    FilterCommunicationPortWithReconnect() : m_portClosed(true) {}

    HRESULT connect(_In_ LPCWSTR portName);

    HRESULT sendMessage(_In_reads_bytes_(inBufferSize) LPVOID inBuffer,
                        _In_ DWORD inBufferSize,
                        _Out_writes_bytes_to_opt_(outBufferSize, *bytesReturned) LPVOID outBuffer,
                        _In_ DWORD outBufferSize,
                        _Out_ LPDWORD bytesReturned
                       );

    HRESULT receiveMessage(_Out_writes_bytes_(messageBufferSize) PFILTER_MESSAGE_HEADER messageBuffer,
                           _In_ DWORD messageBufferSize,
                           _Inout_opt_ LPOVERLAPPED overlapped
                          );

    HANDLE getHandle();

    void registerReconnectCallback(std::function<void()> callback);
    void unregisterReconnectCallback();

    void close();

private:
    HRESULT reconnect();
    HRESULT doWithReconnect(std::function<HRESULT()> method);

private:
    CHandle m_port;
    std::recursive_mutex m_processingMutex;
    std::recursive_mutex m_callbackMutex;
    std::function<void()> m_reconnectCallback;
    bool m_portClosed;
    //
    // Remember connect parameter for reconnection
    //
    LPCWSTR m_portName;
};

