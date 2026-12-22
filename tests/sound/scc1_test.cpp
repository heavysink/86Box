#include <gtest/gtest.h>
#include <algorithm>
#include <cstring>
#include <cmath>
#include <initializer_list>
#include <map>
#include <string>
#include <vector>

#include "../../src/sound/midi_scc1.cpp"

extern "C" {
#include <86box/timer.h>
#include <86box/snd_mpu401.h>
}

namespace {
std::map<std::string, std::vector<uint8_t>> rom_files;
midi_device_t *output;
bool isa = true;
const char *rom_folder = "";
int output_rate, output_samples, audio_buffers;
int error_count, overflow_count;
std::string last_error;
bool capture_audio;
std::vector<int16_t> captured_audio;
const device_t *added_device;
int configured_base = 0x330, configured_irq = 2;
uint16_t installed_base;
uint8_t (*io_read)(uint16_t, void *);
void (*io_write)(uint16_t, uint8_t, void *);
void *io_priv;
}

extern "C" {
int machine;
const device_t device_none = { .name = "None", .internal_name = "none" };
const device_t opl4_midi_device = {};
int device_available(const device_t *) { return 1; }
void device_close(const device_t *) { abort(); }
const char *device_get_internal_name(const device_t *dev) { return dev->internal_name; }
void sound_output_init(void) { abort(); }
void sound_output_close(void) { abort(); }
uint32_t plat_get_ticks(void) { return 0; }
void plat_delay_ms(uint32_t) { abort(); }

int ui_msgbox_header(int flags, char *, char *message)
{
    EXPECT_TRUE(flags & MBX_ERROR);
    ++error_count;
    last_error = message;
    return 0;
}
const char *device_get_config_string(const char *name) { return !strcmp(name, "rom_path") ? rom_folder : nullptr; }
FILE *plat_fopen(const char *path, const char *mode) { return fopen(path, mode); }
FILE *rom_fopen(const char *path, char *)
{
    // Production rom_fopen searches configured ROM roots only for this prefix.
    constexpr char prefix[] = "roms/sound/roland/scc1/";
    if (strncmp(path, prefix, sizeof(prefix) - 1))
        return nullptr;
    auto it = rom_files.find(path + sizeof(prefix) - 1);
    if (it == rom_files.end())
        return nullptr;
    FILE *file = tmpfile();
    if (!file)
        return nullptr;
    fwrite(it->second.data(), 1, it->second.size(), file);
    rewind(file);
    return file;
}
int machine_has_bus(int, uintptr_t bus) { return isa ? !!(bus & MACHINE_BUS_ISA) : !!(bus & MACHINE_BUS_MCA); }
void (pclog)(const char *, ...) {}
void always_log(const char *format, ...)
{
    if (strstr(format, "overflow"))
        ++overflow_count;
}
void al_set_midi(int rate, int samples) { output_rate = rate; output_samples = samples; }
void sound_give(const void *buffer, uint8_t src, int size)
{
    EXPECT_EQ(src, I_MIDI);
    EXPECT_EQ(size, 1280);
    ++audio_buffers;
    if (capture_audio) {
        const auto *samples = static_cast<const int16_t *>(buffer);
        captured_audio.insert(captured_audio.end(), samples, samples + size);
    }
}
void *device_add(const device_t *device) { added_device = device; return nullptr; }
int device_get_config_int(const char *name) { return !strcmp(name, "irq") ? configured_irq : 0; }
int device_get_config_hex16(const char *) { return configured_base; }
uint64_t TIMER_USEC = 1ULL << 32, tsc;
int timer_cb_active;
uint128_t timer_cb_ts;
void fatal(const char *, ...) { abort(); }
void timer_on_auto(pc_timer_t *, double) { abort(); }
void timer_stop(pc_timer_t *timer) { timer_disable(timer); }
void picint_common(uint16_t, int, int, uint8_t *) {}
void timer_enable(pc_timer_t *timer) { timer->flags |= TIMER_ENABLED; }
void timer_disable(pc_timer_t *timer) { timer->flags &= ~TIMER_ENABLED; }
void timer_add(pc_timer_t *timer, void (*callback)(void *), void *priv, int)
{
    timer->callback = callback;
    timer->priv = priv;
}
uint8_t mca_add(uint8_t (*)(uint16_t, void *), void (*)(uint16_t, uint8_t, void *),
                uint8_t (*)(void *), void (*)(void *), void *) { return 0; }
void io_sethandler(uint16_t base, uint16_t size,
                   uint8_t (*read)(uint16_t, void *), uint16_t (*)(uint16_t, void *), uint32_t (*)(uint16_t, void *),
                   void (*write)(uint16_t, uint8_t, void *), void (*)(uint16_t, uint16_t, void *),
                   void (*)(uint16_t, uint32_t, void *), void *priv)
{
    if (size == 2) {
        installed_base = base;
        io_read = read;
        io_write = write;
        io_priv = priv;
    }
}
void io_removehandler(uint16_t, uint16_t,
                      uint8_t (*)(uint16_t, void *), uint16_t (*)(uint16_t, void *), uint32_t (*)(uint16_t, void *),
                      void (*)(uint16_t, uint8_t, void *), void (*)(uint16_t, uint16_t, void *),
                      void (*)(uint16_t, uint32_t, void *), void *) {}

}

class SCC1 : public testing::Test {
protected:
    void SetUp() override
    {
        tsc = timer_cb_ts = 0;
        timer_cb_active = 0;
        isa = true;
        error_count = overflow_count = 0;
        last_error.clear();
        output = nullptr;
        audio_buffers = 0;
        capture_audio = false;
        captured_audio.clear();
        added_device = nullptr;
        mpu401_standalone_enable = 0;
        char name[] = "scc1";
        midi_output_device_current = midi_out_device_get_from_internal_name(name);
        rom_folder = "";
        configured_base = 0x330;
        configured_irq = 2;
        for (const auto &rom : scc1_roms)
            rom_files[rom.path].assign(rom.size, 0);
        // Synthetic H8 firmware: reset at 0x100, then BRA to itself.
        auto &mcu = rom_files[scc1_roms[0].path];
        mcu[2] = 1;
        mcu[0x100] = 0x20;
        mcu[0x101] = 0xfe;
    }
    void *StartSynthetic()
    {
        auto dev = std::make_unique<scc1_t>();
        if (!scc1_load_roms(dev->roms))
            return nullptr;
        auto *started = scc1_start(std::move(dev));
        output = midi_out->m_out_device;
        return started;
    }
    void TearDown() override
    {
        midi_in = nullptr;
        if (scc1)
            scc1_device.close(scc1);
        midi_out_close();
        output = nullptr;
        rom_files.clear();
    }
};

TEST_F(SCC1, RequiresEveryRomAtExactSize)
{
    RomsetInfo roms;
    ASSERT_TRUE(scc1_load_roms(roms));
    for (const auto &rom : scc1_roms) {
        auto &data = rom_files[rom.path];
        data.pop_back();
        EXPECT_FALSE(scc1_load_roms(roms));
        EXPECT_EQ(scc1_device.init(&scc1_device), nullptr);
        data.resize(rom.size + 1);
        EXPECT_FALSE(scc1_load_roms(roms));
        data.resize(rom.size);
    }
    rom_files.erase(scc1_roms[0].path);
    EXPECT_FALSE(scc1_load_roms(roms));
}

TEST_F(SCC1, RejectsMachinesWithoutISA)
{
    isa = false;
    EXPECT_EQ(scc1_device.init(&scc1_device), nullptr);
    mpu401_device_add();
    EXPECT_EQ(added_device, nullptr);
}

TEST_F(SCC1, StartsAndReopensStereoOutput)
{
    for (int attempt = 0; attempt < 2; ++attempt) {
        ASSERT_NE(StartSynthetic(), nullptr);
        ASSERT_NE(output, nullptr);
        EXPECT_EQ(output_rate, 64000);
        EXPECT_EQ(output_samples, 1280);
        // 29 slots plus one overhead slot, with 2x oversampling: 64 kHz.
        PCM_Write(scc1->emu.GetPCM(), 0x3d, 28);
        PCM_Write(scc1->emu.GetPCM(), 0x3c, 0x40);
        auto cycles = scc1->emu.GetMCU().cycles;
        audio_buffers = 0;
        output->poll();
        EXPECT_LE(scc1->emu.GetMCU().cycles - cycles, 240000u);
        EXPECT_GE(scc1->emu.GetMCU().cycles - cycles, 239000u);
        EXPECT_EQ(scc1->samples, 640u);
        EXPECT_EQ(audio_buffers, 1);
        scc1_device.close(scc1);
        midi_out_close();
        output = nullptr;
    }
}

TEST_F(SCC1, PassesRawMidiAndDoesNotOverwriteFullUART)
{
    ASSERT_NE(StartSynthetic(), nullptr);
    const uint8_t message[] = {0x90, 60, 100, 61, 100, 0xf8, 0xf0, 0x41, 0xf7};
    auto &mcu = scc1->emu.GetMCU();
    for (auto byte : message)
        EXPECT_EQ(output->write(byte), 1);
    EXPECT_EQ(mcu.uart_write_ptr, sizeof(message));
    EXPECT_EQ(memcmp(mcu.uart_buffer, message, sizeof(message)), 0);
    for (unsigned i = sizeof(message); i < uart_buffer_size - 1; ++i)
        output->write(0x55);
    output->write(0xaa);
    EXPECT_EQ(mcu.uart_write_ptr, uart_buffer_size - 1);
    EXPECT_EQ(mcu.uart_buffer[0], 0x90);
    EXPECT_EQ(overflow_count, 1);
    output->write(0xbb);
    EXPECT_EQ(overflow_count, 1);
    mcu.uart_read_ptr = 1;
    output->write(0xcc);
    EXPECT_EQ(mcu.uart_buffer[uart_buffer_size - 1], 0xcc);
}

TEST_F(SCC1, EnablingTransmitInterruptWithEmptyRegisterRequestsService)
{
    ASSERT_NE(StartSynthetic(), nullptr);
    auto &mcu = scc1->emu.GetMCU();
    ASSERT_TRUE(mcu.dev_register[DEV_SSR] & 0x80);
    MCU_Write(mcu, 0xff80 + DEV_SCR, 0xfc);
    EXPECT_TRUE(mcu.interrupt_pending.Contains(INTERRUPT_SOURCE_UART_TX));
    MCU_Write(mcu, 0xff80 + DEV_SCR, 0x7c);
    EXPECT_FALSE(mcu.interrupt_pending.Contains(INTERRUPT_SOURCE_UART_TX));
}

TEST_F(SCC1, HostQueueDropsOnlyWholeMessagesAndReportsOverflowOnce)
{
    ASSERT_NE(StartSynthetic(), nullptr);
    output->write(0xf0);
    uint8_t msg[] = {0xb0, 123, 0};
    for (unsigned i = 0; i < uart_buffer_size / 3 + 3; ++i)
        output->play_msg(msg);
    EXPECT_EQ(overflow_count, 1);
    EXPECT_EQ(scc1->host_len, 3 * ((uart_buffer_size - 1) / 3));
    EXPECT_EQ(scc1->emu.GetMCU().uart_write_ptr, 1u);
}

TEST_F(SCC1, AcceptsHostMidiCommands)
{
    ASSERT_NE(StartSynthetic(), nullptr);
    uint8_t msg[] = {0xb0, 123, 0, 0};
    uint8_t reset[] = {0xf0, 0x41, 0xf7};
    output->play_msg(msg);
    output->play_sysex(reset, sizeof(reset));
    auto &mcu = scc1->emu.GetMCU();
    ASSERT_EQ(mcu.uart_write_ptr, 6u);
    EXPECT_EQ(memcmp(mcu.uart_buffer, msg, 3), 0);
    EXPECT_EQ(memcmp(mcu.uart_buffer + 3, reset, sizeof(reset)), 0);
}

TEST_F(SCC1, HostCommandsWaitForGuestMessagesAndRestoreRunningStatus)
{
    ASSERT_NE(StartSynthetic(), nullptr);
    auto &mcu = scc1->emu.GetMCU();
    uint8_t off[] = {0xb0, 123, 0}, reset[] = {0xf0, 0x41, 0xf7}, clock[] = {0xf8};
    output->write(0x90);
    output->write(60);
    output->play_msg(off);
    output->play_msg(clock);
    EXPECT_EQ(mcu.uart_write_ptr, 3u);
    output->write(100);
    output->write(0xf8);
    output->write(61);
    output->play_sysex(reset, sizeof(reset));
    output->write(101);
    output->write(62);
    output->write(102);
    output->play_msg(off);
    output->write(0xc1); // Explicit status supersedes the interrupted running status.
    output->write(2);
    output->play_msg(off);
    output->write(3);
    const uint8_t expected[] = {0x90, 60, 0xf8, 100, 0xb0, 123, 0, 0xf8,
                                0x90, 61, 101, 0xf0, 0x41, 0xf7, 0x90, 62, 102,
                                0xb0, 123, 0, 0xc1, 2, 0xb0, 123, 0, 0xc1, 3};
    ASSERT_EQ(mcu.uart_write_ptr, sizeof(expected));
    EXPECT_EQ(memcmp(mcu.uart_buffer, expected, sizeof(expected)), 0);
}

TEST_F(SCC1, HostCommandsDoNotSplitSysExOrSystemCommon)
{
    ASSERT_NE(StartSynthetic(), nullptr);
    auto &mcu = scc1->emu.GetMCU();
    uint8_t off[] = {0xb0, 123, 0}, reset[] = {0xf0, 0x41, 0xf7};
    output->write(0xf0);
    output->write(0x7d);
    output->play_sysex(reset, sizeof(reset));
    output->write(0xf8);
    output->play_msg(off);
    output->write(1);
    EXPECT_EQ(mcu.uart_write_ptr, 4u);
    output->write(0xf7);
    output->write(0xf2);
    output->play_msg(off);
    output->write(2);
    output->write(3);
    const uint8_t expected[] = {0xf0, 0x7d, 0xf8, 1, 0xf7, 0xf0, 0x41, 0xf7,
                                0xb0, 123, 0, 0xf2, 2, 3, 0xb0, 123, 0};
    ASSERT_EQ(mcu.uart_write_ptr, sizeof(expected));
    EXPECT_EQ(memcmp(mcu.uart_buffer, expected, sizeof(expected)), 0);
}

TEST_F(SCC1, HostMessagesAreNeverTruncatedAtUartCapacity)
{
    ASSERT_NE(StartSynthetic(), nullptr);
    auto &mcu = scc1->emu.GetMCU();
    uint8_t off[] = {0xb0, 123, 0};
    mcu.uart_write_ptr = uart_buffer_size - 3;
    output->play_msg(off);
    EXPECT_EQ(mcu.uart_write_ptr, uart_buffer_size - 3);
    mcu.uart_read_ptr = 1;
    output->poll();
    EXPECT_EQ(mcu.uart_write_ptr, 0u);
    EXPECT_EQ(memcmp(mcu.uart_buffer + uart_buffer_size - 3, off, 3), 0);
}

// Payload-only checks drain the production transmitter without advancing other devices.
static void drain(mpu_t *mpu)
{
    auto &timer = mpu->tx.timer;
    while (timer_is_enabled(&timer)) {
        timer_disable(&timer);
        timer.callback(timer.priv);
    }
}

TEST_F(SCC1, TransmitterPacesBytesBackpressuresAndCancelsPendingDataOnReset)
{
    ASSERT_NE(StartSynthetic(), nullptr);
    PCM_Write(scc1->emu.GetPCM(), 0x3d, 28);
    PCM_Write(scc1->emu.GetPCM(), 0x3c, 0x40);
    mpu_t mpu{};
    mpu401_init(&mpu, 0x330, 2, M_INTELLIGENT, 0);
    io_write(0x331, 0x3f, io_priv);
    ASSERT_EQ(io_read(0x330, io_priv), MSG_MPU_ACK);
    auto &mcu = scc1->emu.GetMCU();
    const auto start = mcu.uart_write_ptr;
    for (int i = 0; i < 258; ++i)
        io_write(0x330, 0xf8, io_priv);
    EXPECT_TRUE(io_read(0x331, io_priv) & 0x40);
    io_write(0x330, 0xfa, io_priv);
    EXPECT_EQ(mpu.tx.count, 258u);
    EXPECT_EQ(mcu.uart_write_ptr, start);
    auto &timer = mpu.tx.timer;
    timer_cb_active = 1;
    tsc = 30000; // The CPU has run past the deadlines of these timer callbacks.
    for (unsigned i = 1; i <= 64; ++i) {
        const auto us = i * MIDI_BYTE_US;
        if (us / 10000 != (us - MIDI_BYTE_US) / 10000) {
            timer_cb_ts = (us / 10000) * 10000 * TIMER_USEC;
            output->poll();
            EXPECT_EQ(scc1->samples, us / 10000 * 640u);
        }
        ASSERT_TRUE(timer_is_enabled(&timer));
        ASSERT_EQ(timer.ts_integer, i * 320u);
        timer_cb_ts = ((uint128_t) timer.ts_integer << 32) | timer.ts_frac;
        timer_disable(&timer);
        timer.callback(timer.priv);
        EXPECT_EQ(mcu.uart_write_ptr, start + i);
        EXPECT_EQ(mcu.uart_buffer[start + i - 1], 0xf8);
        EXPECT_FALSE(io_read(0x331, io_priv) & 0x40);
        const auto target = us * 64 / 1000;
        EXPECT_GE(scc1->samples, target);
        EXPECT_LE(scc1->samples, target + 1);
    }
    timer_cb_ts = 30000 * TIMER_USEC;
    output->poll();
    EXPECT_EQ(scc1->samples, 1920u);
    EXPECT_EQ(audio_buffers, 3);
    io_write(0x331, 0xff, io_priv);
    EXPECT_FALSE(timer_is_enabled(&timer));
    EXPECT_EQ(mpu.tx.count, 0u);
    EXPECT_EQ(mpu.mode, M_INTELLIGENT);
    EXPECT_EQ(mcu.uart_write_ptr, start + 64 + 16 * 3); // Only reset's All Notes Off.
}

TEST_F(SCC1, ForcesIndependentMPUAndPreservesOtherBackends)
{
    mpu401_device_add();
    EXPECT_EQ(added_device, &scc1_mpu401_device);
    EXPECT_EQ(mpu401_standalone_enable, 1);
    midi_output_device_current = 0;
    added_device = nullptr;
    mpu401_standalone_enable = 0;
    mpu401_device_add();
    EXPECT_EQ(added_device, nullptr);
    mpu401_standalone_enable = 1;
    mpu401_device_add();
    EXPECT_EQ(added_device, &mpu401_device);
    isa = false;
    mpu401_device_add();
    EXPECT_EQ(added_device, &mpu401_mca_device);
}

TEST_F(SCC1, ExposesOnlyDocumentedJumpers)
{
    const auto *config = scc1_mpu401_device.config;
    EXPECT_EQ(config[0].default_int, 0x330);
    EXPECT_EQ(config[1].default_int, 2);
    for (int i = 0; i < 4; ++i)
        EXPECT_EQ(config[0].selection[i].value, 0x330 + 2 * i);
    EXPECT_STREQ(config[0].selection[4].description, "");
    for (int i = 0; i < 6; ++i)
        EXPECT_EQ(config[1].selection[i].value, 2 + i);
    EXPECT_STREQ(config[1].selection[6].description, "");
}

TEST_F(SCC1, EveryJumperCombinationSupportsIntelligentAndUARTCommands)
{
    ASSERT_NE(StartSynthetic(), nullptr);
    for (configured_base = 0x330; configured_base <= 0x336; configured_base += 2) {
        for (configured_irq = 2; configured_irq <= 7; ++configured_irq) {
            auto *mpu = static_cast<mpu_t *>(scc1_mpu401_device.init(&scc1_mpu401_device));
            ASSERT_NE(mpu, nullptr);
            EXPECT_EQ(installed_base, configured_base);
            EXPECT_EQ(mpu->irq, configured_irq);
            EXPECT_EQ(mpu->mode, M_INTELLIGENT);
            io_write(installed_base + 1, 0xac, io_priv);
            EXPECT_EQ(io_read(installed_base, io_priv), MSG_MPU_ACK);
            EXPECT_EQ(io_read(installed_base, io_priv), MPU401_VERSION);
            io_write(installed_base + 1, 0x3f, io_priv);
            EXPECT_EQ(io_read(installed_base, io_priv), MSG_MPU_ACK);
            EXPECT_EQ(mpu->mode, M_UART);
            auto &mcu = scc1->emu.GetMCU();
            auto start = mcu.uart_write_ptr;
            io_write(installed_base, 0x90, io_priv);
            io_write(installed_base, 60, io_priv);
            io_write(installed_base, 100, io_priv);
            drain(mpu);
            EXPECT_EQ(mcu.uart_write_ptr, (start + 3) % uart_buffer_size);
            EXPECT_EQ(mcu.uart_buffer[start], 0x90);
            scc1_mpu401_device.close(mpu);
        }
    }
}

static void command(uint8_t cmd, std::initializer_list<uint8_t> data = {})
{
    io_write(installed_base + 1, cmd, io_priv);
    ASSERT_EQ(io_read(installed_base, io_priv), MSG_MPU_ACK);
    for (auto byte : data)
        io_write(installed_base, byte, io_priv);
    drain(static_cast<mpu_t *>(io_priv));
}

TEST_F(SCC1, TransportCommandsSendAndRememberTheSameByte)
{
    ASSERT_NE(StartSynthetic(), nullptr);
    midi_t input{};
    input.midi_realtime = 1;
    midi_in = &input;
    mpu_t mpu{};
    mpu401_init(&mpu, 0x330, 2, M_INTELLIGENT, 0);
    auto &mcu = scc1->emu.GetMCU();
    const auto start = mcu.uart_write_ptr;
    command(0x02);
    EXPECT_EQ(mpu.state.last_rtcmd, 0xfa);
    mpu.clock.measure_counter = 12;
    command(0x01);
    mpu.clock.measure_counter = 0;
    command(0x03);
    EXPECT_EQ(mpu.state.last_rtcmd, 0xfb);
    EXPECT_EQ(mpu.clock.measure_counter, 12);
    command(0x20);
    EXPECT_EQ(mpu.state.rec, M_RECON);
    const uint8_t expected[] = {0xfa, 0xfc, 0xfb};
    ASSERT_EQ(mcu.uart_write_ptr, start + sizeof(expected));
    EXPECT_EQ(memcmp(mcu.uart_buffer + start, expected, sizeof(expected)), 0);
    EXPECT_EQ(io_read(installed_base, io_priv), 0); // Initial recording counter.
    mpu.clock.rec_counter = 42;
    command(0x15);
    EXPECT_EQ(io_read(installed_base, io_priv), 42);
    EXPECT_EQ(io_read(installed_base, io_priv), MSG_MPU_END);
    EXPECT_FALSE(mpu.queue_used);
}

TEST_F(SCC1, ExternalTransportControlsPlaybackAndRecordingOnce)
{
    ASSERT_NE(StartSynthetic(), nullptr);
    midi_t input{};
    input.midi_realtime = 1;
    midi_in = &input;
    mpu_t mpu{};
    mpu401_init(&mpu, 0x330, 2, M_INTELLIGENT, 0);
    auto &mcu = scc1->emu.GetMCU();
    command(0x30); // Disable All Notes Off to isolate transport bytes.
    command(0x20);
    ASSERT_EQ(mpu.state.rec, M_RECSTB);
    const auto transport = [&](uint8_t byte, bool forward) {
        const auto start = mcu.uart_write_ptr;
        MPU401_InputMsg(&mpu, &byte, 1);
        drain(&mpu);
        EXPECT_EQ(mcu.uart_write_ptr, start + forward);
        if (forward) {
            EXPECT_EQ(mcu.uart_buffer[start], byte);
        }
        // MIDI input packet only, with no extra command acknowledgement or recording reply.
        EXPECT_EQ(io_read(installed_base, io_priv), 0xff);
        EXPECT_EQ(io_read(installed_base, io_priv), byte);
        EXPECT_FALSE(mpu.queue_used);
        EXPECT_FALSE(mpu.state.block_ack);
    };
    transport(0xfa, true);
    EXPECT_TRUE(mpu.state.playing);
    EXPECT_EQ(mpu.state.rec, M_RECON);
    EXPECT_TRUE(timer_is_enabled(&mpu.mpu401_event_callback));
    transport(0xfc, true);
    EXPECT_FALSE(mpu.state.playing);
    EXPECT_EQ(mpu.state.rec, M_RECOFF);
    EXPECT_FALSE(timer_is_enabled(&mpu.mpu401_event_callback));
    transport(0xfb, true);
    EXPECT_TRUE(mpu.state.playing);
    EXPECT_EQ(mpu.state.last_rtcmd, 0xfb);
    command(0x90); // Ignore external transport.
    transport(0xfc, false);
    EXPECT_TRUE(mpu.state.playing);
    command(0x91);
    command(0x32); // Stop locally without forwarding.
    command(0x95); // The clock to the host runs independently of playback.
    transport(0xfc, false);
    EXPECT_FALSE(mpu.state.playing);
    EXPECT_TRUE(timer_is_enabled(&mpu.mpu401_event_callback));
    command(0x94);
    EXPECT_FALSE(timer_is_enabled(&mpu.mpu401_event_callback));
}

TEST_F(SCC1, RealtimeInputPreservesEachPortsRunningStatus)
{
    ASSERT_NE(StartSynthetic(), nullptr);
    mpu_t first{}, second{};
    mpu401_init(&first, 0x330, 2, M_INTELLIGENT, 0);
    mpu401_init(&second, 0x332, 3, M_INTELLIGENT, 0);
    uint8_t on[] = {0x90, 60, 100}, program[] = {0xc1, 1}, start = 0xfa, next[] = {61, 90};
    MPU401_InputMsg(&first, on, sizeof(on));
    MPU401_InputMsg(&second, program, sizeof(program));
    MPU401_InputMsg(&first, &start, 1);
    auto &mcu = scc1->emu.GetMCU();
    const auto pos = mcu.uart_write_ptr;
    MPU401_InputMsg(&first, next, sizeof(next));
    drain(&first);
    EXPECT_EQ(next[0], 61);
    EXPECT_EQ(next[1], 90);
    const uint8_t expected[] = {0x90, 61, 90};
    ASSERT_EQ(mcu.uart_write_ptr, pos + sizeof(expected));
    EXPECT_EQ(memcmp(mcu.uart_buffer + pos, expected, sizeof(expected)), 0);
    mpu401_reset(&first);
    EXPECT_EQ(first.state.input_status, 0);
}

TEST_F(SCC1, RetriggersOnlyHeldNotesAndReleasesZeroVelocity)
{
    ASSERT_NE(StartSynthetic(), nullptr);
    mpu_t mpu{};
    mpu401_init(&mpu, 0x330, 2, M_INTELLIGENT, 0);
    auto &mcu = scc1->emu.GetMCU();
    const auto start = mcu.uart_write_ptr;
    command(0xd0, {0x90, 63, 100});
    command(0xd0, {0x90, 63, 90});
    command(0xd0, {0x90, 63, 0});
    command(0xd0, {0x90, 63, 80});
    command(0xd0, {0x80, 63, 64});
    const uint8_t expected[] = {0x90, 63, 100, 0x80, 63, 0, 0x90, 63, 90,
                                0x90, 63, 0, 0x90, 63, 80, 0x80, 63, 64};
    ASSERT_EQ(mcu.uart_write_ptr, start + sizeof(expected));
    EXPECT_EQ(memcmp(mcu.uart_buffer + start, expected, sizeof(expected)), 0);
}

TEST_F(SCC1, MidiInputAndTrackReleaseTheirOwnNotes)
{
    ASSERT_NE(StartSynthetic(), nullptr);
    mpu_t mpu{};
    mpu401_init(&mpu, 0x330, 2, M_INTELLIGENT, 0);
    auto &mcu = scc1->emu.GetMCU();
    uint8_t on[] = {0x90, 60, 80}, off[] = {0x90, 60, 0};
    command(0xd0, {0x90, 60, 100});
    MPU401_InputMsg(&mpu, on, sizeof(on));
    drain(&mpu);
    auto start = mcu.uart_write_ptr;
    MPU401_InputMsg(&mpu, off, sizeof(off));
    drain(&mpu);
    EXPECT_EQ(mcu.uart_write_ptr, start);
    command(0xd0, {0x80, 60, 64});
    EXPECT_EQ(mcu.uart_write_ptr, start + 3);
    MPU401_InputMsg(&mpu, on, sizeof(on));
    command(0xd0, {0x90, 60, 100});
    start = mcu.uart_write_ptr;
    command(0xd0, {0x90, 60, 0});
    EXPECT_EQ(mcu.uart_write_ptr, start);
    MPU401_InputMsg(&mpu, off, sizeof(off));
    drain(&mpu);
    EXPECT_EQ(mcu.uart_write_ptr, start + 3);

    command(0xd0, {0x90, 60, 100});
    MPU401_InputMsg(&mpu, on, sizeof(on));
    drain(&mpu);
    start = mcu.uart_write_ptr;
    uint8_t allOff[] = {0xb0, 123, 0};
    MPU401_InputMsg(&mpu, allOff, sizeof(allOff));
    drain(&mpu);
    EXPECT_EQ(mcu.uart_write_ptr, start);
    command(0xd0, {0x80, 60, 64});
    EXPECT_EQ(mcu.uart_write_ptr, start + 3);
}

TEST_F(SCC1, ResetCancelsTrackAndClearsHeldKeys)
{
    ASSERT_NE(StartSynthetic(), nullptr);
    mpu_t mpu{};
    mpu401_init(&mpu, 0x330, 2, M_INTELLIGENT, 0);
    command(0xd0, {0x90, 60, 100});
    uint8_t on[] = {0x90, 61, 80};
    MPU401_InputMsg(&mpu, on, sizeof(on));
    command(0xec, {1});
    command(0xb8);
    command(0x0a);
    mpu.mpu401_event_callback.callback(&mpu);
    ASSERT_EQ(io_read(installed_base, io_priv), 0xf0);
    io_write(installed_base, 0, io_priv);
    command(0xff);
    EXPECT_FALSE(mpu.state.track_req);
    EXPECT_FALSE(mpu.state.send_now);
    EXPECT_FALSE(timer_is_enabled(&mpu.mpu401_eoi_callback));
    EXPECT_EQ(mpu.chanref[0].key[1], 0u);
    EXPECT_EQ(mpu.inputref[0].key[1], 0u);
    auto &mcu = scc1->emu.GetMCU();
    const auto start = mcu.uart_write_ptr;
    command(0xdf, {0xf0, 0x7d, 1, 0xf7});
    EXPECT_EQ(mcu.uart_write_ptr, start + 4);
}

TEST_F(SCC1, TempoRepliesAreDataAndRespectClockLimits)
{
    ASSERT_NE(StartSynthetic(), nullptr);
    for (const auto *device : {&mpu401_device, &scc1_mpu401_device}) {
        std::unique_ptr<mpu_t, void (*)(void *)> mpu(
            static_cast<mpu_t *>(device->init(device)), device->close);
        ASSERT_NE(mpu, nullptr);
        const int limit = device == &scc1_mpu401_device ? 240 : 208;
        for (int bpm : {0, 120, 255, 120, 208, 230, 240, 241, 249, 250}) {
            command(0xe0, {static_cast<uint8_t>(bpm)});
            command(0xaf);
            const int expected = std::clamp(bpm, 8, 250);
            EXPECT_EQ(io_read(installed_base, io_priv), expected);
            EXPECT_EQ(mpu->clock.freq, 120 * std::min(expected, limit));
            EXPECT_FALSE(mpu->state.track_req);
            EXPECT_FALSE(mpu->state.cond_req);
            auto &mcu = scc1->emu.GetMCU();
            const auto start = mcu.uart_write_ptr;
            command(0xdf, {0xf0, 0x7d, 1, 0xf7});
            EXPECT_EQ(mcu.uart_write_ptr, start + 4);
        }
        command(0xe0, {120});
        command(0x0a);
        command(0xe1, {32});
        EXPECT_EQ(timer_get_remaining_us(&mpu->mpu401_event_callback), 8333u);
        command(0xb1);
        EXPECT_EQ(mpu->clock.freq, 14400);
        EXPECT_EQ(timer_get_remaining_us(&mpu->mpu401_event_callback), 4166u);
    }
}

TEST_F(SCC1, TrackRejectsMissingStatusAndIgnoresTrailingData)
{
    ASSERT_NE(StartSynthetic(), nullptr);
    std::unique_ptr<mpu_t, void (*)(void *)> mpu(
        static_cast<mpu_t *>(scc1_mpu401_device.init(&scc1_mpu401_device)), scc1_mpu401_device.close);
    ASSERT_NE(mpu, nullptr);
    auto &mcu = scc1->emu.GetMCU();
    const auto start = mcu.uart_write_ptr;
    const auto data = [](uint8_t byte) { io_write(installed_base, byte, io_priv); };
    command(0xec, {1}); // Enable track 0.
    command(0xb8);
    command(0x0a);
    const auto request = [&]() {
        mpu->mpu401_event_callback.callback(mpu.get());
        EXPECT_EQ(io_read(installed_base, io_priv), 0xf0);
        data(1); // Play on the next tick.
    };
    request();
    data(60); // Running status without a preceding channel message.
    ASSERT_FALSE(mpu->state.track_req);
    EXPECT_EQ(mpu->playbuf[0].vlength, 0);
    request();
    EXPECT_EQ(mcu.uart_write_ptr, start);
    data(0x94);
    data(60);
    data(100);
    data(42); // No new request yet.
    ASSERT_EQ(mpu->playbuf[0].vlength, 3);
    request();
    data(61);
    data(90);
    request();
    data(0xc4);
    data(19);
    request();
    data(20);
    request();
    const uint8_t expected[] = {0x94, 60, 100, 0x94, 61, 90, 0xc4, 19, 0xc4, 20};
    drain(mpu.get());
    ASSERT_EQ(mcu.uart_write_ptr, start + sizeof(expected));
    EXPECT_EQ(memcmp(mcu.uart_buffer + start, expected, sizeof(expected)), 0);
}

TEST_F(SCC1, ConductorAcceptsConsecutiveSysExBeforeTempo)
{
    ASSERT_NE(StartSynthetic(), nullptr);
    auto *mpu = static_cast<mpu_t *>(scc1_mpu401_device.init(&scc1_mpu401_device));
    ASSERT_NE(mpu, nullptr);
    auto &mcu = scc1->emu.GetMCU();
    const auto start = mcu.uart_write_ptr;
    const auto data = [](uint8_t byte) { io_write(installed_base, byte, io_priv); };
    for (auto cmd : {0xc5, 0x8f, 0xb8, 0x0a})
        command(cmd);
    mpu->mpu401_event_callback.callback(mpu);
    EXPECT_EQ(io_read(installed_base, io_priv), MSG_MPU_COMMAND_REQ);
    const auto conductor = [&](uint8_t command) {
        data(0);
        data(command);
        if (command == 0xe0)
            data(230);
        data(42); // Extra data must not extend a completed command.
        EXPECT_EQ(mpu->state.data_onoff, -1);
        auto &timer = mpu->mpu401_eoi_callback;
        EXPECT_TRUE(timer_is_enabled(&timer));
        timer_disable(&timer);
        timer.callback(mpu);
        EXPECT_EQ(io_read(installed_base, io_priv), MSG_MPU_COMMAND_REQ);
    };
    const uint8_t messages[] = {0xf0, 0x7d, 1, 0xf7, 0xf0, 0x7d, 2, 0xf7};
    for (auto byte : messages) {
        if (byte == 0xf0)
            conductor(0xdf);
        data(byte);
    }
    conductor(0xe0);
    drain(mpu);
    EXPECT_EQ(mcu.uart_write_ptr, start + sizeof(messages));
    EXPECT_EQ(memcmp(mcu.uart_buffer + start, messages, sizeof(messages)), 0);
    EXPECT_EQ(mpu->clock.freq, 120 * 230);
    scc1_mpu401_device.close(mpu);
}

TEST_F(SCC1, InvalidJumpersFallBackToFactoryDefaults)
{
    for (int base : {0, 0x331, 0x338, 0x220}) {
        configured_base = base;
        configured_irq = 9;
        auto *mpu = static_cast<mpu_t *>(scc1_mpu401_device.init(&scc1_mpu401_device));
        ASSERT_NE(mpu, nullptr);
        EXPECT_EQ(installed_base, 0x330);
        EXPECT_EQ(mpu->irq, 2);
        scc1_mpu401_device.close(mpu);
    }
}

TEST_F(SCC1, RejectsUnknownFirmwareBeforeExecutingIt)
{
    EXPECT_EQ(scc1_device.available, nullptr);
    EXPECT_EQ(scc1_device.init(&scc1_device), nullptr);
    EXPECT_EQ(midi_out, nullptr);
}

TEST_F(SCC1, CoreErrorsStopSynthesizerWithoutExitingHost)
{
    auto &rom = rom_files[scc1_roms[0].path];
    rom[0x100] = 0xff;
    rom[0x101] = 0xff;
    ASSERT_NE(StartSynthetic(), nullptr);
    output->poll();
    EXPECT_TRUE(scc1->failed);
    EXPECT_EQ(error_count, 1);
    EXPECT_NE(last_error.find("Restart device"), std::string::npos);
    auto cycles = scc1->emu.GetMCU().cycles;
    output->write(0x90);
    output->poll();
    EXPECT_EQ(error_count, 1);
    EXPECT_EQ(scc1->emu.GetMCU().cycles, cycles);
}

TEST_F(SCC1, UnscramblesPhysicalSampleROMs)
{
    // Physical address bit 2 maps to linear bit 0; data bit 2 maps to bit 0.
    rom_files[scc1_roms[2].path][4] = 4;
    ASSERT_NE(StartSynthetic(), nullptr);
    EXPECT_EQ(scc1->emu.GetPCM().waverom1[1], 1);
    EXPECT_EQ(scc1->emu.GetPCM().waverom1[4], 0);
    for (const auto &data : scc1->roms.rom_data)
        EXPECT_EQ(data.capacity(), 0u);
}

TEST_F(SCC1, PacesBySamplesWith24VoiceFirmware)
{
    ASSERT_NE(StartSynthetic(), nullptr);
    PCM_Write(scc1->emu.GetPCM(), 0x3d, 23);
    PCM_Write(scc1->emu.GetPCM(), 0x3c, 0x40);
    for (int i = 0; i < 100; ++i)
        output->poll();
    EXPECT_EQ(scc1->samples, 64000u);
    EXPECT_EQ(audio_buffers, 100);
    EXPECT_FALSE(scc1->failed);
}

TEST_F(SCC1, ExplicitFolderDoesNotFallBackToDefaultRoms)
{
    EXPECT_EQ(scc1_device.config[0].type, CONFIG_DIRNAME);
    EXPECT_STREQ(scc1_device.config[0].name, "rom_path");
    rom_folder = "nonexistent SCC-1 folder/";
    RomsetInfo roms;
    EXPECT_FALSE(scc1_load_roms(roms));
}

TEST_F(SCC1, ExternalRomPlayback)
{
    const char *directory = getenv("SCC1_ROM_DIR");
    if (!directory)
        GTEST_SKIP() << "Set SCC1_ROM_DIR to a complete, named SCC-1 ROM set";
    rom_folder = directory;
    ASSERT_NE(scc1_device.init(&scc1_device), nullptr);
    std::unique_ptr<mpu_t, void (*)(void *)> mpu(
        static_cast<mpu_t *>(scc1_mpu401_device.init(&scc1_mpu401_device)), scc1_mpu401_device.close);
    ASSERT_NE(mpu, nullptr);
    io_write(installed_base + 1, 0x3f, io_priv);
    ASSERT_EQ(io_read(installed_base, io_priv), MSG_MPU_ACK);

    const auto run = [&](int polls) {
        for (int i = 0; i < polls && !scc1->failed; ++i) {
            const auto end = tsc + 10000;
            auto &timer = mpu->tx.timer;
            while (timer_is_enabled(&timer) && timer.ts_integer <= end) {
                tsc = timer.ts_integer;
                timer_disable(&timer);
                timer.callback(timer.priv);
            }
            tsc = end;
            midi_poll();
        }
    };
    const auto send = [](std::initializer_list<uint8_t> message) {
        for (auto byte : message)
            io_write(installed_base, byte, io_priv);
    };
    const auto measure = [&]() {
        captured_audio.clear();
        capture_audio = true;
        run(100);
        capture_audio = false;
        if (captured_audio.empty())
            return 0.0;
        // Measure AC energy: the emulated DAC has a constant DC offset at idle.
        double mean[2]{};
        for (size_t i = 0; i < captured_audio.size(); ++i)
            mean[i & 1] += captured_audio[i];
        for (auto &channel : mean)
            channel /= captured_audio.size() / 2;
        double energy = 0;
        for (size_t i = 0; i < captured_audio.size(); ++i) {
            const double sample = captured_audio[i] - mean[i & 1];
            energy += sample * sample;
        }
        return sqrt(energy / captured_audio.size()) / 32768.0;
    };
    run(300);
    ASSERT_FALSE(scc1->failed);
    const double quiet = measure();
    // The GS section only receives MPU output (SCC-1 manual, p. 12).
    send({0xf0, 0x41, 0x10, 0x42, 0x11, 0x40, 0x00, 0x04, 0x00, 0x00, 0x01, 0x3b, 0xf7});
    run(10);
    EXPECT_TRUE(io_read(installed_base + 1, io_priv) & 0x80);
    uint8_t external[] = {0x90, 65, 110};
    MPU401_InputMsg(mpu.get(), external, sizeof(external));
    for (auto byte : external)
        EXPECT_EQ(io_read(installed_base, io_priv), byte);
    // A sustained organ note makes the reset's audible effect measurable.
    send({0xc0, 19, 0x90, 60, 100});
    run(10);
    const double note = measure();
    EXPECT_GT(note, quiet * 4 + 0.0001);
    EXPECT_EQ(captured_audio.size(), 128000u);
    send({0xf0, 0x41, 0x10, 0x42, 0x12, 0x40, 0x00, 0x7f, 0x00, 0x41, 0xf7});
    run(200);
    const double reset = measure();
    EXPECT_LT(reset, note * 0.1);
    EXPECT_FALSE(scc1->failed);
    EXPECT_EQ(scc1->emu.GetMCU().uart_read_ptr, scc1->emu.GetMCU().uart_write_ptr);
    printf("SCC-1 ROM playback AC RMS: quiet=%.8f note=%.8f reset=%.8f\n", quiet, note, reset);
}
