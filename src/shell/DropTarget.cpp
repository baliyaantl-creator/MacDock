#include "pch.h"

#include "shell/DropTarget.h"

DockDropTarget::DockDropTarget(DropCallbacks callbacks) : m_callbacks(std::move(callbacks)) {}

HRESULT STDMETHODCALLTYPE DockDropTarget::QueryInterface(REFIID riid, void** ppvObject) {
    if (!ppvObject) return E_POINTER;
    if (riid == IID_IUnknown || riid == IID_IDropTarget) {
        *ppvObject = static_cast<IDropTarget*>(this);
        AddRef();
        return S_OK;
    }
    *ppvObject = nullptr;
    return E_NOINTERFACE;
}

ULONG STDMETHODCALLTYPE DockDropTarget::AddRef() {
    return static_cast<ULONG>(InterlockedIncrement(&m_refCount));
}

ULONG STDMETHODCALLTYPE DockDropTarget::Release() {
    const LONG count = InterlockedDecrement(&m_refCount);
    if (count == 0) delete this;
    return static_cast<ULONG>(count);
}

std::vector<std::wstring> DockDropTarget::ExtractFilePaths(IDataObject* pDataObj) {
    std::vector<std::wstring> paths;
    if (!pDataObj) return paths;

    FORMATETC fmt{CF_HDROP, nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL};
    STGMEDIUM stg{};
    if (FAILED(pDataObj->GetData(&fmt, &stg))) return paths;

    if (HDROP hDrop = static_cast<HDROP>(GlobalLock(stg.hGlobal))) {
        const UINT count = DragQueryFileW(hDrop, 0xFFFFFFFF, nullptr, 0);
        paths.reserve(count);
        for (UINT i = 0; i < count; ++i) {
            const UINT chars = DragQueryFileW(hDrop, i, nullptr, 0);
            if (chars == 0) continue;
            std::wstring path(chars + 1, L'\0');
            if (DragQueryFileW(hDrop, i, path.data(), chars + 1) > 0) {
                path.resize(chars);
                paths.push_back(std::move(path));
            }
        }
        GlobalUnlock(stg.hGlobal);
    }
    ReleaseStgMedium(&stg);
    return paths;
}

HRESULT STDMETHODCALLTYPE DockDropTarget::DragEnter(IDataObject* pDataObj, DWORD, POINTL pt,
                                                    DWORD* pdwEffect) {
    m_cachedPaths = ExtractFilePaths(pDataObj);
    if (!m_callbacks.onDragOver) {
        if (pdwEffect) *pdwEffect = DROPEFFECT_NONE;
        return S_OK;
    }
    const DWORD desired = m_callbacks.onDragOver(POINT{pt.x, pt.y}, m_cachedPaths);
    if (pdwEffect) *pdwEffect &= desired;
    return S_OK;
}

HRESULT STDMETHODCALLTYPE DockDropTarget::DragOver(DWORD, POINTL pt, DWORD* pdwEffect) {
    if (!m_callbacks.onDragOver) {
        if (pdwEffect) *pdwEffect = DROPEFFECT_NONE;
        return S_OK;
    }
    const DWORD desired = m_callbacks.onDragOver(POINT{pt.x, pt.y}, m_cachedPaths);
    if (pdwEffect) *pdwEffect &= desired;
    return S_OK;
}

HRESULT STDMETHODCALLTYPE DockDropTarget::DragLeave() {
    m_cachedPaths.clear();
    if (m_callbacks.onDragLeave) m_callbacks.onDragLeave();
    return S_OK;
}

HRESULT STDMETHODCALLTYPE DockDropTarget::Drop(IDataObject* pDataObj, DWORD, POINTL pt, DWORD* pdwEffect) {
    auto paths = ExtractFilePaths(pDataObj);
    if (paths.empty()) paths = m_cachedPaths;
    m_cachedPaths.clear();

    if (paths.empty() || !m_callbacks.onDrop) {
        if (pdwEffect) *pdwEffect = DROPEFFECT_NONE;
        return S_OK;
    }

    const DWORD desired = m_callbacks.onDragOver ? m_callbacks.onDragOver(POINT{pt.x, pt.y}, paths)
                                                 : DROPEFFECT_COPY;
    if (desired != DROPEFFECT_NONE) {
        m_callbacks.onDrop(POINT{pt.x, pt.y}, paths);
    }
    if (pdwEffect) *pdwEffect &= desired;
    return S_OK;
}
