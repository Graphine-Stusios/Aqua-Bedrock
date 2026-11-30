#include "aqua/present_telemetry_ipc.hpp"
#include "aqua/telemetry_stats.hpp"

#include <Windows.h>
#include <evntrace.h>
#include <evntcons.h>
#include <tdh.h>

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstdint>
#include <cwchar>
#include <deque>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#pragma comment(lib, "tdh.lib")
#pragma comment(lib, "advapi32.lib")

namespace {

std::atomic<bool> g_stop{false};
std::mutex g_present_mutex;
std::deque<std::uint64_t> g_present_timestamps;
DWORD g_target_pid{};
std::uint64_t g_qpc_frequency{};
HANDLE g_parent_process{};
HANDLE g_game_process{};
HANDLE g_ipc_mapping{};
aqua::telemetry::PresentTelemetryIpc* g_ipc{};
TRACEHANDLE g_trace_handle{INVALID_PROCESSTRACE_HANDLE};

std::string narrow_ascii(std::wstring_view value) {
    std::string result;
    result.reserve(value.size());
    for (const wchar_t character : value) {
        if (character > 0x7f) return {};
        result.push_back(static_cast<char>(character));
    }
    return result;
}

bool event_is_present_start(EVENT_RECORD* record) {
    if (record->EventHeader.EventDescriptor.Id == 107 &&
        record->EventHeader.EventDescriptor.Opcode == 1) {
        return true;
    }

    ULONG size = 0;
    if (TdhGetEventInformation(record, 0, nullptr, nullptr, &size) !=
        ERROR_INSUFFICIENT_BUFFER || size == 0) {
        return false;
    }
    std::vector<std::uint8_t> buffer(size);
    auto* info = reinterpret_cast<TRACE_EVENT_INFO*>(buffer.data());
    if (TdhGetEventInformation(record, 0, nullptr, info, &size) != ERROR_SUCCESS) {
        return false;
    }

    const auto read_name = [&](ULONG offset) -> std::wstring_view {
        if (offset == 0 || offset >= buffer.size()) return {};
        const auto* name = reinterpret_cast<const wchar_t*>(buffer.data() + offset);
        const auto remaining = (buffer.size() - offset) / sizeof(wchar_t);
        std::size_t length = 0;
        while (length < remaining && name[length] != L'\0') ++length;
        return std::wstring_view(name, length);
    };
    const auto event_name = narrow_ascii(read_name(info->EventNameOffset));
    const auto task_name = narrow_ascii(read_name(info->TaskNameOffset));
    return aqua::telemetry::is_present_start_event(
        event_name, task_name, record->EventHeader.EventDescriptor.Id,
        record->EventHeader.EventDescriptor.Opcode);
}

ULONG WINAPI on_event(EVENT_RECORD* record) {
    if (record == nullptr || record->EventHeader.ProcessId != g_target_pid ||
        !event_is_present_start(record)) {
        return ERROR_SUCCESS;
    }
    const auto timestamp = static_cast<std::uint64_t>(
        record->EventHeader.TimeStamp.QuadPart);
    if (timestamp == 0) return ERROR_SUCCESS;
    std::lock_guard lock(g_present_mutex);
    g_present_timestamps.push_back(timestamp);
    return ERROR_SUCCESS;
}

void publish(std::string_view message) {
    if (g_ipc != nullptr) {
        aqua::telemetry::publish_present_telemetry(*g_ipc, message);
    } else {
        std::printf("%.*s\n", static_cast<int>(message.size()), message.data());
        std::fflush(stdout);
    }
}

bool parse_arguments(int argc, wchar_t** argv, DWORD& pid, DWORD& parent_pid,
                     std::wstring& mapping_name) {
    for (int i = 1; i + 1 < argc; ++i) {
        if (std::wcscmp(argv[i], L"--pid") == 0) {
            pid = static_cast<DWORD>(std::wcstoul(argv[++i], nullptr, 10));
        } else if (std::wcscmp(argv[i], L"--parent-pid") == 0) {
            parent_pid = static_cast<DWORD>(std::wcstoul(argv[++i], nullptr, 10));
        } else if (std::wcscmp(argv[i], L"--ipc-name") == 0) {
            mapping_name = argv[++i];
        }
    }
    return pid != 0 && parent_pid != 0 && !mapping_name.empty();
}

void sample_present_events() {
    double smoothed_fps = 0.0;
    bool unavailable_published = false;
    while (!g_stop.load()) {
        Sleep(8);
        if (WaitForSingleObject(g_parent_process, 0) == WAIT_OBJECT_0 ||
            WaitForSingleObject(g_game_process, 0) == WAIT_OBJECT_0) {
            g_stop.store(true);
            publish("STOPPED");
            if (g_trace_handle != INVALID_PROCESSTRACE_HANDLE) CloseTrace(g_trace_handle);
            break;
        }
        std::string command;
        if (g_ipc != nullptr &&
            aqua::telemetry::read_present_telemetry(*g_ipc, command) &&
            command == "STOP") {
            g_stop.store(true);
            publish("STOPPED");
            if (g_trace_handle != INVALID_PROCESSTRACE_HANDLE) CloseTrace(g_trace_handle);
            break;
        }

        LARGE_INTEGER now{};
        QueryPerformanceCounter(&now);
        const auto now_qpc = static_cast<std::uint64_t>(now.QuadPart);
        std::deque<std::uint64_t> samples;
        {
            std::lock_guard lock(g_present_mutex);
            while (!g_present_timestamps.empty() &&
                   now_qpc > g_present_timestamps.front() &&
                   now_qpc - g_present_timestamps.front() > g_qpc_frequency * 2) {
                g_present_timestamps.pop_front();
            }
            samples = g_present_timestamps;
        }
        if (samples.size() < 2 || now_qpc <= samples.back() ||
            now_qpc - samples.back() > g_qpc_frequency) {
            if (!unavailable_published) {
                publish("FPS — FT —");
                unavailable_published = true;
            }
            smoothed_fps = 0.0;
            continue;
        }

        const auto elapsed = aqua::telemetry::frametime_milliseconds(
            samples.front(), samples.back(), g_qpc_frequency);
        const auto measured_fps = aqua::telemetry::fps_from_present_events(
            static_cast<std::uint64_t>(samples.size() - 1),
            static_cast<double>(samples.back() - samples.front()) /
                static_cast<double>(g_qpc_frequency));
        if (!elapsed || !measured_fps || *measured_fps <= 0.0) continue;

        unavailable_published = false;
        smoothed_fps = smoothed_fps <= 0.0
            ? *measured_fps
            : smoothed_fps * 0.85 + *measured_fps * 0.15;
        const double frame_time_ms = 1000.0 / smoothed_fps;
        char output[128]{};
        std::snprintf(output, sizeof(output), "FPS %.1f FT %.2f",
                      smoothed_fps, frame_time_ms);
        publish(output);
    }
}

} // namespace

int wmain(int argc, wchar_t** argv) {
    DWORD pid = 0;
    DWORD parent_pid = 0;
    std::wstring mapping_name;
    if (!parse_arguments(argc, argv, pid, parent_pid, mapping_name)) {
        std::printf("UNAVAILABLE elevated=0 error=invalid-arguments\n");
        return 2;
    }
    g_target_pid = pid;

    LARGE_INTEGER frequency{};
    if (!QueryPerformanceFrequency(&frequency) || frequency.QuadPart <= 0) {
        std::printf("UNAVAILABLE elevated=0 error=qpc\n");
        return 1;
    }
    g_qpc_frequency = static_cast<std::uint64_t>(frequency.QuadPart);

    g_ipc_mapping = OpenFileMappingW(FILE_MAP_ALL_ACCESS, FALSE, mapping_name.c_str());
    if (g_ipc_mapping == nullptr) {
        std::printf("UNAVAILABLE elevated=0 error=ipc-open-%lu\n", GetLastError());
        return 1;
    }
    g_ipc = static_cast<aqua::telemetry::PresentTelemetryIpc*>(
        MapViewOfFile(g_ipc_mapping, FILE_MAP_ALL_ACCESS, 0, 0,
                      sizeof(aqua::telemetry::PresentTelemetryIpc)));
    if (g_ipc == nullptr) {
        const auto error = GetLastError();
        CloseHandle(g_ipc_mapping);
        g_ipc_mapping = nullptr;
        std::printf("UNAVAILABLE elevated=0 error=ipc-map-%lu\n", error);
        return 1;
    }

    g_parent_process = OpenProcess(SYNCHRONIZE, FALSE, parent_pid);
    g_game_process = OpenProcess(SYNCHRONIZE, FALSE, pid);
    if (g_parent_process == nullptr || g_game_process == nullptr) {
        publish("UNAVAILABLE elevated=0 error=process-monitor");
        if (g_parent_process != nullptr) CloseHandle(g_parent_process);
        if (g_game_process != nullptr) CloseHandle(g_game_process);
        UnmapViewOfFile(g_ipc);
        CloseHandle(g_ipc_mapping);
        return 1;
    }

    GUID provider{};
    provider.Data1 = 0x802EC45A;
    provider.Data2 = 0x1E99;
    provider.Data3 = 0x4B83;
    provider.Data4[0] = 0x99;
    provider.Data4[1] = 0x20;
    provider.Data4[2] = 0x87;
    provider.Data4[3] = 0xC9;
    provider.Data4[4] = 0x82;
    provider.Data4[5] = 0x77;
    provider.Data4[6] = 0xBA;
    provider.Data4[7] = 0x9D;

    TRACEHANDLE session = 0;
    std::vector<std::uint8_t> properties_buffer(
        sizeof(EVENT_TRACE_PROPERTIES) + 256);
    auto* properties =
        reinterpret_cast<EVENT_TRACE_PROPERTIES*>(properties_buffer.data());
    std::memset(properties, 0, properties_buffer.size());
    properties->Wnode.BufferSize =
        static_cast<ULONG>(properties_buffer.size());
    properties->Wnode.ClientContext = 1;
    properties->Wnode.Flags = WNODE_FLAG_TRACED_GUID;
    properties->LogFileMode = EVENT_TRACE_REAL_TIME_MODE;
    properties->BufferSize = 64;
    properties->MinimumBuffers = 4;
    properties->MaximumBuffers = 32;

    auto* session_name = reinterpret_cast<wchar_t*>(
        properties_buffer.data() + sizeof(EVENT_TRACE_PROPERTIES));
    swprintf_s(session_name, 128, L"AquaBedrockPresent-%lu-%lu",
               static_cast<unsigned long>(pid),
               static_cast<unsigned long>(parent_pid));
    properties->LoggerNameOffset = sizeof(EVENT_TRACE_PROPERTIES);

    ULONG status = StartTraceW(&session, session_name, properties);
    if (status != ERROR_SUCCESS) {
        char message[128]{};
        std::snprintf(message, sizeof(message),
                      "UNAVAILABLE elevated=%d error=%lu",
                      status == ERROR_ACCESS_DENIED,
                      static_cast<unsigned long>(status));
        publish(message);
        CloseHandle(g_parent_process);
        CloseHandle(g_game_process);
        UnmapViewOfFile(g_ipc);
        CloseHandle(g_ipc_mapping);
        return 1;
    }

    status = EnableTraceEx2(session, &provider, EVENT_CONTROL_CODE_ENABLE_PROVIDER,
                            TRACE_LEVEL_VERBOSE, 0xFFFFFFFFFFFFFFFFULL,
                            0, 0, nullptr);
    if (status != ERROR_SUCCESS) {
        char message[128]{};
        std::snprintf(message, sizeof(message),
                      "UNAVAILABLE elevated=%d error=%lu",
                      status == ERROR_ACCESS_DENIED,
                      static_cast<unsigned long>(status));
        publish(message);
        ControlTraceW(session, session_name, properties, EVENT_TRACE_CONTROL_STOP);
        CloseHandle(g_parent_process);
        CloseHandle(g_game_process);
        UnmapViewOfFile(g_ipc);
        CloseHandle(g_ipc_mapping);
        return 1;
    }

    EVENT_TRACE_LOGFILEW logfile{};
    logfile.LoggerName = session_name;
    logfile.ProcessTraceMode =
        PROCESS_TRACE_MODE_REAL_TIME | PROCESS_TRACE_MODE_EVENT_RECORD;
    logfile.EventRecordCallback =
        reinterpret_cast<PEVENT_RECORD_CALLBACK>(on_event);
    g_trace_handle = OpenTraceW(&logfile);
    if (g_trace_handle == INVALID_PROCESSTRACE_HANDLE) {
        char message[128]{};
        std::snprintf(message, sizeof(message),
                      "UNAVAILABLE elevated=0 error=%lu",
                      static_cast<unsigned long>(GetLastError()));
        publish(message);
        ControlTraceW(session, session_name, properties, EVENT_TRACE_CONTROL_STOP);
        CloseHandle(g_parent_process);
        CloseHandle(g_game_process);
        UnmapViewOfFile(g_ipc);
        CloseHandle(g_ipc_mapping);
        return 1;
    }

    std::thread sampler(sample_present_events);
    ProcessTrace(&g_trace_handle, 1, nullptr, nullptr);
    g_stop.store(true);
    if (sampler.joinable()) sampler.join();
    ControlTraceW(session, session_name, properties, EVENT_TRACE_CONTROL_STOP);
    CloseTrace(g_trace_handle);
    CloseHandle(g_parent_process);
    CloseHandle(g_game_process);
    UnmapViewOfFile(g_ipc);
    CloseHandle(g_ipc_mapping);
    return 0;
}
