#define NOMINMAX
#include "MediaFoundationDecoder.hpp"

#include <windows.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <wrl/client.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <cwchar>
#include <filesystem>
#include <fstream>
#include <memory>
#include <new>
#include <optional>

namespace {

using Microsoft::WRL::ComPtr;
constexpr DWORD kAudioStream = MF_SOURCE_READER_FIRST_AUDIO_STREAM;
constexpr double kTicksPerSecond = 10000000.0;

ma_uint64 readBigEndian(const unsigned char* bytes, size_t count) {
    ma_uint64 value = 0;
    for (size_t i = 0; i < count; ++i) value = (value << 8) | bytes[i];
    return value;
}

// Fragmented M4A can omit the presentation duration. Its segment indexes
// contain timestamps and durations without having to read the audio payload.
ma_uint64 indexedLength(const wchar_t* path, UINT32 sampleRate) {
    std::ifstream file(std::filesystem::path(path), std::ios::binary | std::ios::ate);
    if (!file) return 0;
    const auto size = static_cast<std::streamoff>(file.tellg());
    double seconds = 0;
    for (std::streamoff position = 0; size - position >= 8;) {
        unsigned char header[8];
        file.seekg(position);
        if (!file.read(reinterpret_cast<char*>(header), sizeof(header))) break;
        auto boxSize = readBigEndian(header, 4);
        ma_uint64 headerSize = 8;
        if (boxSize == 1) {
            unsigned char extended[8];
            if (!file.read(reinterpret_cast<char*>(extended), sizeof(extended))) break;
            boxSize = readBigEndian(extended, sizeof(extended));
            headerSize += sizeof(extended);
        }
        if (boxSize < headerSize || boxSize > static_cast<ma_uint64>(size - position)) break;
        if (std::memcmp(header + 4, "sidx", 4) == 0 && boxSize - headerSize >= 24) {
            unsigned char index[32]{};
            const auto payload = boxSize - headerSize;
            if (!file.read(reinterpret_cast<char*>(index), std::min<ma_uint64>(payload, sizeof(index)))) break;
            const size_t fields = index[0] == 1 ? 32 : 24;
            const auto scale = readBigEndian(index + 8, 4);
            const auto count = readBigEndian(index + fields - 2, 2);
            if (index[0] <= 1 && scale && payload >= fields + count * 12) {
                file.seekg(position + static_cast<std::streamoff>(headerSize + fields));
                auto end = readBigEndian(index + 12, index[0] == 1 ? 8 : 4);
                for (ma_uint64 i = 0; i < count; ++i) {
                    unsigned char reference[12];
                    if (!file.read(reinterpret_cast<char*>(reference), sizeof(reference))) return 0;
                    end += readBigEndian(reference + 4, 4);
                }
                seconds = std::max(seconds, static_cast<double>(end) / scale);
            }
        }
        position += static_cast<std::streamoff>(boxSize);
    }
    const double frames = seconds * sampleRate;
    return frames < static_cast<double>(LLONG_MAX) ? static_cast<ma_uint64>(std::llround(frames)) : 0;
}

struct ComApartment {
    const HRESULT result = CoInitializeEx(nullptr, COINIT_MULTITHREADED);

    ~ComApartment() {
        if (SUCCEEDED(result)) CoUninitialize();
    }
};

struct Decoder {
    ma_data_source_base base{};
    ComPtr<IMFSourceReader> reader;
    ComPtr<IMFMediaBuffer> buffer;
    ma_format format = ma_format_unknown;
    UINT32 channels = 0;
    UINT32 sampleRate = 0;
    UINT32 frameBytes = 0;
    ma_uint64 cursor = 0;
    ma_uint64 length = 0;
    DWORD bufferOffset = 0;
    bool eof = false;
    std::optional<ma_uint64> seekTarget;
};

ma_result readFrames(ma_data_source* source, void* output, ma_uint64 count, ma_uint64* read) {
    auto& decoder = *reinterpret_cast<Decoder*>(source);
    auto* out = static_cast<BYTE*>(output);
    ma_uint64 total = 0;
    ma_result result = MA_SUCCESS;

    while (total < count) {
        if (!decoder.buffer) {
            if (decoder.eof) {
                result = MA_AT_END;
                break;
            }
            ComPtr<IMFSample> sample;
            DWORD flags = 0;
            LONGLONG time = 0;
            if (FAILED(decoder.reader->ReadSample(kAudioStream, 0, nullptr, &flags, &time, &sample)) ||
                (flags & MF_SOURCE_READERF_ERROR)) {
                result = MA_IO_ERROR;
                break;
            }
            if (flags & MF_SOURCE_READERF_CURRENTMEDIATYPECHANGED) {
                result = MA_FORMAT_NOT_SUPPORTED;
                break;
            }
            decoder.eof = (flags & MF_SOURCE_READERF_ENDOFSTREAM) != 0;
            if (!sample) continue;
            if (FAILED(sample->ConvertToContiguousBuffer(&decoder.buffer))) {
                result = MA_IO_ERROR;
                break;
            }
            decoder.bufferOffset = 0;
            if (decoder.seekTarget) {
                const auto first = std::llround(time * decoder.sampleRate / kTicksPerSecond);
                const auto skip = std::max(0LL, static_cast<LONGLONG>(*decoder.seekTarget) - first);
                DWORD bytes = 0;
                if (FAILED(decoder.buffer->GetCurrentLength(&bytes))) {
                    result = MA_IO_ERROR;
                    break;
                }
                if (static_cast<ma_uint64>(skip) >= bytes / decoder.frameBytes) {
                    decoder.buffer.Reset();
                    continue;
                }
                decoder.bufferOffset = static_cast<DWORD>(skip) * decoder.frameBytes;
                decoder.seekTarget.reset();
            }
        }

        BYTE* data = nullptr;
        DWORD bytes = 0;
        if (FAILED(decoder.buffer->Lock(&data, nullptr, &bytes))) {
            result = MA_IO_ERROR;
            break;
        }
        const ma_uint64 available = (bytes - decoder.bufferOffset) / decoder.frameBytes;
        const ma_uint64 frames = std::min(count - total, available);
        const auto bytesToCopy = static_cast<DWORD>(frames * decoder.frameBytes);
        if (out && frames != 0) {
            std::memcpy(out + total * decoder.frameBytes, data + decoder.bufferOffset, bytesToCopy);
        }
        decoder.buffer->Unlock();
        total += frames;
        decoder.bufferOffset += bytesToCopy;
        if (frames == available) decoder.buffer.Reset();
    }

    decoder.cursor += total;
    if (read) *read = total;
    return result;
}

ma_result seekFrames(ma_data_source* source, ma_uint64 frame) {
    auto& decoder = *reinterpret_cast<Decoder*>(source);
    PROPVARIANT position{};
    position.vt = VT_I8;
    position.hVal.QuadPart = std::llround(frame * kTicksPerSecond / decoder.sampleRate);
    if (FAILED(decoder.reader->SetCurrentPosition(GUID_NULL, position))) return MA_BAD_SEEK;

    decoder.buffer.Reset();
    decoder.eof = false;
    decoder.cursor = frame;
    decoder.seekTarget = frame;
    return MA_SUCCESS;
}

ma_result getFormat(ma_data_source* source, ma_format* format, ma_uint32* channels,
                    ma_uint32* rate, ma_channel* map, size_t mapCapacity) {
    const auto& decoder = *reinterpret_cast<Decoder*>(source);
    if (format) *format = decoder.format;
    if (channels) *channels = decoder.channels;
    if (rate) *rate = decoder.sampleRate;
    if (map) ma_channel_map_init_standard(ma_standard_channel_map_microsoft, map, mapCapacity, decoder.channels);
    return MA_SUCCESS;
}

ma_result getCursor(ma_data_source* source, ma_uint64* cursor) {
    *cursor = reinterpret_cast<Decoder*>(source)->cursor;
    return MA_SUCCESS;
}

ma_result getLength(ma_data_source* source, ma_uint64* length) {
    *length = reinterpret_cast<Decoder*>(source)->length;
    return MA_SUCCESS;
}

const ma_data_source_vtable kDataSource{readFrames, seekFrames, getFormat, getCursor, getLength, nullptr, 0};

ma_result openFile(void*, const wchar_t* path, const ma_decoding_backend_config*,
                   const ma_allocation_callbacks*, ma_data_source** output) {
    const wchar_t* extension = std::wcsrchr(path, L'.');
    if (!extension || _wcsicmp(extension, L".m4a") != 0) return MA_FORMAT_NOT_SUPPORTED;

    // miniaudio uses a single resource-manager worker for streaming I/O.
    thread_local ComApartment apartment;
    if (FAILED(apartment.result) && apartment.result != RPC_E_CHANGED_MODE) return MA_NO_BACKEND;

    auto decoder = std::unique_ptr<Decoder>(new (std::nothrow) Decoder);
    if (!decoder) return MA_OUT_OF_MEMORY;
    ComPtr<IMFMediaType> pcm;
    ComPtr<IMFMediaType> actual;
    if (FAILED(MFCreateSourceReaderFromURL(path, nullptr, &decoder->reader)) ||
        FAILED(decoder->reader->SetStreamSelection(MF_SOURCE_READER_ALL_STREAMS, FALSE)) ||
        FAILED(decoder->reader->SetStreamSelection(kAudioStream, TRUE)) ||
        FAILED(MFCreateMediaType(&pcm)) ||
        FAILED(pcm->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Audio)) ||
        FAILED(pcm->SetGUID(MF_MT_SUBTYPE, MFAudioFormat_PCM)) ||
        FAILED(decoder->reader->SetCurrentMediaType(kAudioStream, nullptr, pcm.Get())) ||
        FAILED(decoder->reader->GetCurrentMediaType(kAudioStream, &actual))) {
        return MA_FORMAT_NOT_SUPPORTED;
    }

    UINT32 bits = 0;
    if (FAILED(actual->GetUINT32(MF_MT_AUDIO_BITS_PER_SAMPLE, &bits)) ||
        FAILED(actual->GetUINT32(MF_MT_AUDIO_NUM_CHANNELS, &decoder->channels)) ||
        FAILED(actual->GetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND, &decoder->sampleRate)) ||
        FAILED(actual->GetUINT32(MF_MT_AUDIO_BLOCK_ALIGNMENT, &decoder->frameBytes)) ||
        decoder->channels == 0 || decoder->sampleRate == 0) return MA_FORMAT_NOT_SUPPORTED;
    switch (bits) {
        case 8: decoder->format = ma_format_u8; break;
        case 16: decoder->format = ma_format_s16; break;
        case 24: decoder->format = ma_format_s24; break;
        case 32: decoder->format = ma_format_s32; break;
        default: return MA_FORMAT_NOT_SUPPORTED;
    }
    if (decoder->frameBytes != decoder->channels * (bits / 8)) return MA_FORMAT_NOT_SUPPORTED;

    PROPVARIANT duration{};
    if (SUCCEEDED(decoder->reader->GetPresentationAttribute(MF_SOURCE_READER_MEDIASOURCE, MF_PD_DURATION, &duration)) &&
        duration.vt == VT_UI8) {
        decoder->length = static_cast<ma_uint64>(std::llround(duration.uhVal.QuadPart * decoder->sampleRate / kTicksPerSecond));
    }
    PropVariantClear(&duration);
    if (decoder->length == 0) decoder->length = indexedLength(path, decoder->sampleRate);
    if (decoder->length == 0) return MA_FORMAT_NOT_SUPPORTED;

    ma_data_source_config config = ma_data_source_config_init();
    config.vtable = &kDataSource;
    const ma_result result = ma_data_source_init(&config, &decoder->base);
    if (result != MA_SUCCESS) return result;
    *output = decoder.release();
    return MA_SUCCESS;
}

void closeFile(void*, ma_data_source* source, const ma_allocation_callbacks*) {
    auto* decoder = reinterpret_cast<Decoder*>(source);
    ma_data_source_uninit(&decoder->base);
    delete decoder;
}

}

ma_decoding_backend_vtable g_mediaFoundationDecoder{nullptr, nullptr, openFile, nullptr, closeFile};

bool startMediaFoundation() {
    return SUCCEEDED(MFStartup(MF_VERSION, MFSTARTUP_LITE));
}

void stopMediaFoundation() {
    MFShutdown();
}
