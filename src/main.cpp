#include "pch.h"

#include "app/App.h"
#include "core/Log.h"
#include "shell/SystemAudio.h"
#include "shell/SystemControl.h"
#include "shell/TaskbarController.h"
#include "stage/StageManager.h"
#include "ui/WindowTrafficLights.h"

namespace {

LONG WINAPI CrashFilter(EXCEPTION_POINTERS*) {
    SystemControl::RestoreGammaRamp();
    WindowTrafficLights::EmergencyRestoreAllStyles();
    StageManager::EmergencyRestoreWindows();
    TaskbarController::EmergencyRestoreTaskbar();
    return EXCEPTION_CONTINUE_SEARCH;
}

}  // namespace

int WINAPI wWinMain(HINSTANCE hInst, HINSTANCE, PWSTR, int) {
    // 防止多开实例冲突（允许通过环境变量指定隔离测试实例，不干扰日常单实例保护）。
    wchar_t mutexName[128] = L"Local\\MacDockSingleInstanceMutex";
    wchar_t customMutex[64]{};
    if (GetEnvironmentVariableW(L"MACDOCK_INSTANCE_TAG", customMutex, ARRAYSIZE(customMutex)) > 0) {
        swprintf_s(mutexName, L"Local\\MacDockSingleInstanceMutex_%s", customMutex);
    }

    HANDLE singleMutex = CreateMutexW(nullptr, TRUE, mutexName);
    if (singleMutex && GetLastError() == ERROR_ALREADY_EXISTS) {
        CloseHandle(singleMutex);
        return 0;
    }

    SetUnhandledExceptionFilter(&CrashFilter);

    const HRESULT oleHr = OleInitialize(nullptr);
    if (FAILED(oleHr)) {
        winrt::init_apartment(winrt::apartment_type::single_threaded);
    }

    int exitCode = 0;
    try {
        App app;
        exitCode = app.Run(hInst);
    } catch (const winrt::hresult_error& e) {
        LOG(L"Fatal WinRT error 0x%08X: %s", static_cast<unsigned>(e.code().value), e.message().c_str());
        MessageBoxW(nullptr, e.message().c_str(), L"MacDock 启动失败", MB_ICONERROR | MB_OK);
        exitCode = 1;
    } catch (const std::exception& e) {
        LOG(L"Fatal exception: %S", e.what());
        MessageBoxA(nullptr, e.what(), "MacDock 启动失败", MB_ICONERROR | MB_OK);
        exitCode = 1;
    }

    SystemControl::RestoreGammaRamp();
    WindowTrafficLights::EmergencyRestoreAllStyles();
    StageManager::EmergencyRestoreWindows();
    TaskbarController::EmergencyRestoreTaskbar();
    SystemAudio::Shutdown();
    if (SUCCEEDED(oleHr)) OleUninitialize();
    if (singleMutex) CloseHandle(singleMutex);
    return exitCode;
}
