// Shared-mode WASAPI output capture with a QPC timestamp for every packet.
#include <audioclient.h>
#include <mmdeviceapi.h>
#include <windows.h>
#include <wrl/client.h>

#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

using Microsoft::WRL::ComPtr;

void check(HRESULT hr, const char *operation) {
    if (FAILED(hr)) {
        std::fprintf(stderr, "%s failed (0x%08lx)\n", operation, static_cast<unsigned long>(hr));
        throw std::runtime_error(operation);
    }
}

bool capture(const std::filesystem::path &directory, unsigned seconds) {
    ComPtr<IMMDeviceEnumerator> devices;
    check(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL,
                           IID_PPV_ARGS(&devices)), "CoCreateInstance");
    ComPtr<IMMDevice> endpoint;
    check(devices->GetDefaultAudioEndpoint(eRender, eMultimedia, &endpoint), "GetDefaultAudioEndpoint");
    ComPtr<IAudioClient> client;
    check(endpoint->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr,
                             reinterpret_cast<void **>(client.GetAddressOf())), "Activate");
    WAVEFORMATEX *mix = nullptr;
    check(client->GetMixFormat(&mix), "GetMixFormat");
    const std::unique_ptr<WAVEFORMATEX, decltype(&CoTaskMemFree)> format(mix, CoTaskMemFree);
    const auto tag = mix->wFormatTag == WAVE_FORMAT_EXTENSIBLE
        ? reinterpret_cast<const WAVEFORMATEXTENSIBLE *>(mix)->SubFormat.Data1 : mix->wFormatTag;
    if (tag != WAVE_FORMAT_PCM && tag != WAVE_FORMAT_IEEE_FLOAT) {
        throw std::runtime_error("Unexpected endpoint sample format");
    }
    constexpr auto loopbackEvent = AUDCLNT_STREAMFLAGS_LOOPBACK | AUDCLNT_STREAMFLAGS_EVENTCALLBACK;
    check(client->Initialize(AUDCLNT_SHAREMODE_SHARED, loopbackEvent, 0, 0, mix, nullptr), "Initialize");
    const std::unique_ptr<void, decltype(&CloseHandle)> event(CreateEventW(nullptr, FALSE, FALSE, nullptr), CloseHandle);
    if (!event) {
        throw std::runtime_error("CreateEventW failed");
    }
    check(client->SetEventHandle(event.get()), "SetEventHandle");
    ComPtr<IAudioCaptureClient> stream;
    check(client->GetService(IID_PPV_ARGS(&stream)), "GetService");

    std::ofstream csv(directory / "packets.csv");
    std::ofstream data(directory / "endpoint.pcm", std::ios::binary);
    std::ofstream metadata(directory / "endpoint.txt");
    csv.exceptions(std::ios::badbit | std::ios::failbit);
    data.exceptions(std::ios::badbit | std::ios::failbit);
    metadata.exceptions(std::ios::badbit | std::ios::failbit);
    metadata << mix->nSamplesPerSec << ',' << mix->nChannels << ',' << mix->wBitsPerSample << ',' << tag << '\n';
    metadata.close();
    csv << "device_frame,qpc_100ns,frames,flags\n";
    check(client->Start(), "Start");
    std::ofstream(directory / "ready").put('\n');

    std::vector<char> silence;
    const auto finish = GetTickCount64() + seconds * 1000ULL;
    unsigned packets = 0;
    while (GetTickCount64() < finish) {
        if (WaitForSingleObject(event.get(), 100) == WAIT_FAILED) {
            throw std::runtime_error("WaitForSingleObject failed");
        }
        UINT32 available = 0;
        check(stream->GetNextPacketSize(&available), "GetNextPacketSize");
        while (available) {
            BYTE *bytes = nullptr;
            UINT32 frames = 0;
            DWORD flags = 0;
            UINT64 device = 0;
            UINT64 qpc = 0;
            check(stream->GetBuffer(&bytes, &frames, &flags, &device, &qpc), "GetBuffer");
            const auto size = std::size_t(frames) * mix->nBlockAlign;
            if (flags & AUDCLNT_BUFFERFLAGS_SILENT) {
                silence.resize(size);
                data.write(silence.data(), size);
            } else {
                data.write(reinterpret_cast<char *>(bytes), size);
            }
            csv << device << ',' << qpc << ',' << frames << ',' << flags << '\n';
            check(stream->ReleaseBuffer(frames), "ReleaseBuffer");
            ++packets;
            check(stream->GetNextPacketSize(&available), "GetNextPacketSize");
        }
    }
    check(client->Stop(), "Stop");
    return packets != 0;
}

int wmain(int argc, wchar_t **argv) {
    if (argc != 3) {
        std::fprintf(stderr, "Usage: loopback.exe OUTPUT_DIRECTORY SECONDS\n");
        return 2;
    }
    const auto status = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    if (FAILED(status)) {
        return 1;
    }
    int result = 1;
    try {
        result = capture(argv[1], std::stoul(argv[2])) ? 0 : 3;
    } catch (const std::exception &error) {
        std::fprintf(stderr, "%s\n", error.what());
    }
    CoUninitialize();
    return result;
}
