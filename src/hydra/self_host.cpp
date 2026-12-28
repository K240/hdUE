#include "self_host.h"
#include <cstdlib>
#include <iterator>
#include <string>
#include <windows.h>
#include <process.h>
extern "C" int __cdecl _crt_atexit(void(__cdecl*)(void));
namespace {
// Never released: Unreal cannot restart in a process.
std::shared_ptr<hdue::Backend>* Host = nullptr;
DWORD Owner = 0;
// Unreal changes the working folder, and husk still has files to write.
wchar_t Folder[32768];
// Unreal has to stop while its threads still run. A handler of this DLL would
// come after ExitProcess ended them, and the process would hang there.
void __cdecl stop() {
    if (Host && GetCurrentThreadId() == Owner) try { (*Host)->shutdown(); } catch (...) {}
}
}
void HdUESelfHostStart(const std::shared_ptr<hdue::Backend>& backend) {
    const char* project = std::getenv("HDUE_PROJECT");
    if (Host || !project || !*project) return;
    HdueStatus status{}; status.struct_size = sizeof(status);
    if (backend->api().get_status(&status) != HDUE_OK || status.state != HDUE_STATE_COLD) return;
    const auto instance = GetModuleHandleW(nullptr);
    WNDCLASSW type{}; type.hInstance = instance; type.lpfnWndProc = DefWindowProcW; type.lpszClassName = L"HdUESelfHost"; RegisterClassW(&type);
    const auto window = CreateWindowExW(0, type.lpszClassName, L"hdUE", WS_OVERLAPPEDWINDOW, 0, 0, 640, 360, nullptr, nullptr, instance, nullptr);
    if (!window) throw std::runtime_error("Cannot create the window Unreal needs");
    HdueInitDesc init{}; init.struct_size = sizeof(init); init.instance_handle = reinterpret_cast<uint64_t>(instance);
    init.window_handle = reinterpret_cast<uint64_t>(window); init.project_path = project; init.map_path = "/Game/HdUETest";
    init.extra_arguments = std::getenv("HDUE_EXTRA_ARGS");
    GetCurrentDirectoryW(DWORD(std::size(Folder)), Folder);
    backend->initialize(init);
    if (*Folder) SetCurrentDirectoryW(Folder);
    Host = new std::shared_ptr<hdue::Backend>(backend); Owner = GetCurrentThreadId();
    _crt_atexit(stop);
}
bool HdUESelfHostTick() {
    if (!Host) return false;
    if (GetCurrentThreadId() != Owner) throw std::runtime_error("Hydra renders on another thread than the one that started Unreal");
    MSG message; while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) { TranslateMessage(&message); DispatchMessageW(&message); }
    (*Host)->require((*Host)->api().tick(), "tick");
    if (*Folder) SetCurrentDirectoryW(Folder);
    return true;
}
