// nn::audio's types, laid out as the game has them
#pragma once

#include <cstddef>
#include <cstdint>

namespace nx {

// nn::audio::AudioOutBuffer: what hle_audio.cpp keeps in it (the game only passes it to them)
struct AudioOutBuffer {
    const int16_t* data;
    uint64_t capacity;
    uint64_t size;  // in bytes
};

struct AudioOutParameter {
    uint32_t sample_rate;
    uint16_t channel_count;
    uint16_t _reserved_6;
};
static_assert(sizeof(AudioOutParameter) == 0x8);

// nn::audio::dsp: what the processor runs, a list header (0x20 bytes) then the commands
struct CommandListProcessor {
    uint64_t list;
    uint64_t cursor;  // at the end, after Process
    uint64_t list_size;
    uint32_t process_time_max;  // Process stops before a command whose estimated time would go past it
    uint32_t command_count;
    uint32_t sample_count;
    uint8_t _unk_24[0x4];  // Setup copies the sample count here too
    uint32_t sample_rate;
    uint8_t _pad_2c[0x4];
    uint64_t mix_buffers;  // sample_count int32 samples each
    uint32_t mix_buffer_count;
    uint32_t processed_command_count;
};
static_assert(offsetof(CommandListProcessor, process_time_max) == 0x18);
static_assert(offsetof(CommandListProcessor, command_count) == 0x1c);
static_assert(offsetof(CommandListProcessor, sample_rate) == 0x28);
static_assert(offsetof(CommandListProcessor, processed_command_count) == 0x3c);

struct CommandHeader {
    uint32_t magic;  // 0xcafebabe
    uint8_t enabled;
    uint8_t id;
    int16_t size;  // to the next command
    uint32_t estimated_time;
    uint8_t _unk_c[0x4];
};
static_assert(sizeof(CommandHeader) == 0x10);

struct DeviceSinkCommand {
    CommandHeader header;
    uint8_t _unk_10[0x10];
    char name[0x100];  // NUL-terminated
    uint8_t _unk_120[0x8];
    uint64_t buffers;  // the mix buffers, int32 samples (the upsampler's when there is one)
    uint32_t input_count;
    int16_t inputs[6];  // the buffer of each channel
    uint8_t _pad_140[0x8];
};
static_assert(offsetof(DeviceSinkCommand, name) == 0x20);
static_assert(offsetof(DeviceSinkCommand, buffers) == 0x128);
static_assert(offsetof(DeviceSinkCommand, inputs) == 0x134);
static_assert(sizeof(DeviceSinkCommand) == 0x148);  // its header's size

struct RenderMode {
    uint32_t execution_mode;
    uint32_t rendering_device;
};

// os::SystemEventType of an inter-process event
struct SystemEvent {
    uint8_t multi_wait_object_list[0x10];
    bool auto_clear;
    uint8_t state;
    bool readable_handle_managed;
    bool writable_handle_managed;
    uint32_t readable_handle;
    uint32_t writable_handle;
};
static_assert(offsetof(SystemEvent, readable_handle) == 0x14);

}  // namespace nx
