#pragma once

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <ole2.h>
#include <shlobj.h>
#include <shellapi.h>
#include <shlwapi.h>
#endif

#include "../core/protocol.hpp"

#include <vector>
#include <string>
#include <functional>
#include <atomic>
#include <mutex>
#include <optional>

namespace cppdesk {

// Callback for reading on-demand chunk data: returns true on success
using VirtualChunkReadFn = std::function<bool(uint32_t fileIndex, uint64_t offset, uint32_t length, std::vector<uint8_t>& outData)>;

#if defined(_WIN32)

// The clipboard, open for this thread until the end of the scope. OpenClipboard(nullptr) also lets in a second thread of
// this process, which then frees the data the first one is still reading; so only one thread at a time gets here.
class OpenedClipboard {
public:
    explicit OpenedClipboard(int attempts = 1);
    ~OpenedClipboard();
    OpenedClipboard(const OpenedClipboard&) = delete;
    OpenedClipboard& operator=(const OpenedClipboard&) = delete;
    explicit operator bool() const { return open_; }

private:
    std::unique_lock<std::timed_mutex> onlyThread_;
    bool open_ = false;
};

class ShellClipboard {
public:
    static bool initializeOle();
    static void uninitializeOle();

    static UINT getFileGroupDescriptorWFormat();
    static UINT getFileContentsFormat();
    static UINT getPreferredDropEffectFormat();

    // Query physical files currently on local clipboard (CF_HDROP). outBusy: another program has the clipboard open.
    static bool getLocalClipboardFiles(std::vector<VirtualFileEntry>& outFiles, std::vector<std::wstring>& outFullPaths, bool* outBusy = nullptr);

    // Set virtual files on local clipboard via COM IDataObject
    // outGeneration receives the offer's number, for clearClipboardIfCurrent.
    static bool setVirtualClipboardFiles(const std::vector<VirtualFileEntry>& files, VirtualChunkReadFn chunkReader,
                                         uint64_t* outGeneration = nullptr);

    // Withdraws the files offered as generation, unless something else has been copied since.
    static bool clearClipboardIfCurrent(uint64_t generation);

    static std::string getLocalClipboardText();
    static bool setLocalClipboardText(const std::string& text);

    // Conflict resolution helpers: appends (1), (2), etc. if destination already exists
    static std::wstring resolveConflictFilenameW(const std::wstring& directory, const std::wstring& filename);
    static std::string resolveConflictFilename(const std::string& directory, const std::string& filename);
};

// COM IStream implementation for virtual file contents
class VirtualFileStream : public IStream {
public:
    VirtualFileStream(const VirtualFileEntry& desc, VirtualChunkReadFn chunkReader);
    virtual ~VirtualFileStream() = default;

    // IUnknown
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppvObject) override;
    ULONG STDMETHODCALLTYPE AddRef() override;
    ULONG STDMETHODCALLTYPE Release() override;

    // ISequentialStream
    HRESULT STDMETHODCALLTYPE Read(void* pv, ULONG cb, ULONG* pcbRead) override;
    HRESULT STDMETHODCALLTYPE Write(const void* pv, ULONG cb, ULONG* pcbWritten) override;

    // IStream
    HRESULT STDMETHODCALLTYPE Seek(LARGE_INTEGER dlibMove, DWORD dwOrigin, ULARGE_INTEGER* plibNewPosition) override;
    HRESULT STDMETHODCALLTYPE SetSize(ULARGE_INTEGER libNewSize) override;
    HRESULT STDMETHODCALLTYPE CopyTo(IStream* pstm, ULARGE_INTEGER cb, ULARGE_INTEGER* pcbRead, ULARGE_INTEGER* pcbWritten) override;
    HRESULT STDMETHODCALLTYPE Commit(DWORD grfCommitFlags) override;
    HRESULT STDMETHODCALLTYPE Revert() override;
    HRESULT STDMETHODCALLTYPE LockRegion(ULARGE_INTEGER libOffset, ULARGE_INTEGER cb, DWORD dwLockType) override;
    HRESULT STDMETHODCALLTYPE UnlockRegion(ULARGE_INTEGER libOffset, ULARGE_INTEGER cb, DWORD dwLockType) override;
    HRESULT STDMETHODCALLTYPE Stat(STATSTG* pstatstg, DWORD grfStatFlag) override;
    HRESULT STDMETHODCALLTYPE Clone(IStream** ppstm) override;

private:
    std::atomic<ULONG> refCount_{1};
    VirtualFileEntry   desc_;
    VirtualChunkReadFn chunkReader_;
    uint64_t           currentOffset_ = 0;
};

// COM IEnumFORMATETC implementation
class ShellEnumFormatEtc : public IEnumFORMATETC {
public:
    explicit ShellEnumFormatEtc(const std::vector<FORMATETC>& formats);
    virtual ~ShellEnumFormatEtc() = default;

    // IUnknown
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppvObject) override;
    ULONG STDMETHODCALLTYPE AddRef() override;
    ULONG STDMETHODCALLTYPE Release() override;

    // IEnumFORMATETC
    HRESULT STDMETHODCALLTYPE Next(ULONG celt, FORMATETC* rgelt, ULONG* pceltFetched) override;
    HRESULT STDMETHODCALLTYPE Skip(ULONG celt) override;
    HRESULT STDMETHODCALLTYPE Reset() override;
    HRESULT STDMETHODCALLTYPE Clone(IEnumFORMATETC** ppenum) override;

private:
    std::atomic<ULONG>     refCount_{1};
    std::vector<FORMATETC> formats_;
    size_t                 currentIndex_ = 0;
};

// COM IDataObject implementation supporting CFSTR_FILEDESCRIPTORW and CFSTR_FILECONTENTS
class ShellDataObject : public IDataObject {
public:
    ShellDataObject(const std::vector<VirtualFileEntry>& files, VirtualChunkReadFn chunkReader);
    virtual ~ShellDataObject() = default;

    // IUnknown
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppvObject) override;
    ULONG STDMETHODCALLTYPE AddRef() override;
    ULONG STDMETHODCALLTYPE Release() override;

    // IDataObject
    HRESULT STDMETHODCALLTYPE GetData(FORMATETC* pformatetcIn, STGMEDIUM* pmedium) override;
    HRESULT STDMETHODCALLTYPE GetDataHere(FORMATETC* pformatetc, STGMEDIUM* pmedium) override;
    HRESULT STDMETHODCALLTYPE QueryGetData(FORMATETC* pformatetc) override;
    HRESULT STDMETHODCALLTYPE GetCanonicalFormatEtc(FORMATETC* pformatectIn, FORMATETC* pformatetcOut) override;
    HRESULT STDMETHODCALLTYPE SetData(FORMATETC* pformatetc, STGMEDIUM* pmedium, BOOL fRelease) override;
    HRESULT STDMETHODCALLTYPE EnumFormatEtc(DWORD dwDirection, IEnumFORMATETC** ppenumFormatEtc) override;
    HRESULT STDMETHODCALLTYPE DAdvise(FORMATETC* pformatetc, DWORD advf, IAdviseSink* pAdvSink, DWORD* pdwConnection) override;
    HRESULT STDMETHODCALLTYPE DUnadvise(DWORD dwConnection) override;
    HRESULT STDMETHODCALLTYPE EnumDAdvise(IEnumSTATDATA** ppenumAdvise) override;

private:
    std::atomic<ULONG>            refCount_{1};
    std::vector<VirtualFileEntry> files_;
    VirtualChunkReadFn            chunkReader_;
};

#else

class ShellClipboard {
public:
    static bool initializeOle() { return true; }
    static void uninitializeOle() {}

    static uint32_t getFileGroupDescriptorWFormat() { return 0; }
    static uint32_t getFileContentsFormat() { return 0; }
    static uint32_t getPreferredDropEffectFormat() { return 0; }

    // Files another app copied (X11 text/uri-list, macOS file URLs); false when there are none. outBusy: X11, that is not
    // certain, as the owner did not answer or there is none for the moment.
    static bool getLocalClipboardFiles(std::vector<VirtualFileEntry>& outFiles, std::vector<std::wstring>& outFullPaths, bool* outBusy = nullptr);
    // Offers the peer's files to other apps. Nothing is fetched until an app pastes; then every file is fetched
    // through chunkReader into a staging folder, which later pastes reuse.
    // outGeneration receives the offer's number, for clearClipboardIfCurrent.
    static bool setVirtualClipboardFiles(const std::vector<VirtualFileEntry>& files, VirtualChunkReadFn chunkReader,
                                         uint64_t* outGeneration = nullptr);
    // Withdraws the files offered by setVirtualClipboardFiles.
    static void clearClipboard();
    // Withdraws them only while the offer numbered generation is still the current one (nullopt: always).
    static bool clearClipboardIfCurrent(std::optional<uint64_t> generation);

    static std::string getLocalClipboardText();
    static bool setLocalClipboardText(const std::string& text);

    static std::wstring resolveConflictFilenameW(const std::wstring& directory, const std::wstring& filename);
    static std::string resolveConflictFilename(const std::string& directory, const std::string& filename);
};

#endif

} // namespace cppdesk
