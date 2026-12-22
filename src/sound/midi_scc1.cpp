/*
 * 86Box Roland SCC-1 MIDI backend.
 *
 * Uses Nuked-SC55's CM-300/SCC-1 hardware model (GPL-2.0-or-later).
 * The independent MPU-401 owns the ISA interface; this device owns the
 * H8/532 synthesizer and PCM sound generator.
 */
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <stdexcept>
#include <string>

#include "nuked_sc55/backend/emu.h"
#include "nuked_sc55/backend/standard_romsets.h"

extern "C" {
#include <86box/86box.h>
#include <86box/device.h>
#include <86box/machine.h>
#include <86box/mem.h>
#include <86box/midi.h>
#include <86box/plat.h>
#include <86box/rom.h>
#include <86box/ui.h>
#include <86box/sound.h>
}

static constexpr int SCC1_RATE = 64000;
static constexpr int SCC1_FRAMES = SCC1_RATE / RENDER_RATE;

static const struct {
    const char *path;
    RomLocation location;
    size_t size;
} scc1_roms[] = {
    { "cm300_rom1.bin", RomLocation::ROM1, 0x8000 },
    { "cm300_rom2.bin", RomLocation::ROM2, 0x40000 },
    { "cm300_waverom1.bin", RomLocation::WAVEROM1, 0x100000 },
    { "cm300_waverom2.bin", RomLocation::WAVEROM2, 0x100000 },
    { "cm300_waverom3.bin", RomLocation::WAVEROM3, 0x100000 }
};

struct scc1_t {
    RomsetInfo roms;
    Emulator emu;
    int16_t buffer[SCC1_FRAMES * 2]{};
    int frames = 0;
    uint64_t samples = 0;
    uint64_t poll_sample = 0;
    uint128_t poll_time = 0;
    uint8_t status = 0;
    uint8_t remaining = 0;
    bool restore_status = false;
    uint8_t host_bytes[uart_buffer_size - 1]{};
    unsigned int host_len = 0;
    bool overflow_logged = false;
    bool failed = false;
};

static scc1_t *scc1;

static bool
scc1_load_roms(RomsetInfo &roms)
{
    const char *folder = device_get_config_string("rom_path");
    const bool custom = folder && *folder;
    std::string prefix = custom ? folder : "roms/sound/roland/scc1/";
    if (prefix.back() != '/' && prefix.back() != '\\')
        prefix += '/';
    for (const auto &rom : scc1_roms) {
        const auto path = prefix + rom.path;
        std::unique_ptr<FILE, int (*)(FILE *)> file(
            custom ? plat_fopen(path.c_str(), "rb") : rom_fopen(path.c_str(), (char *) "rb"), fclose);
        if (!file || fseek(file.get(), 0, SEEK_END) || ftell(file.get()) != (long) rom.size)
            return false;
        auto &data = roms.rom_data[(size_t) rom.location];
        data.resize(rom.size);
        rewind(file.get());
        if (fread(data.data(), 1, data.size(), file.get()) != data.size())
            return false;
    }
    return true;
}

static bool
scc1_supported_roms(RomsetInfo &roms)
{
    SHA256_Digest hashes[ROMLOCATION_COUNT]{};
    for (const auto &rom : scc1_roms) {
        const auto index = (size_t) rom.location;
        if (!SHA256_HashBytes(roms.rom_data[index], hashes[index]))
            return false;
    }
    for (const auto &set : GetStandardRomsetDefinitions()) {
        if (set.romset != Romset::CM300)
            continue;
        bool matches = true;
        for (const auto &rom : scc1_roms)
            matches &= hashes[(size_t) rom.location] == set.GetHash(rom.location);
        if (matches)
            return true;
    }
    return false;
}

static void
scc1_sample(void *priv, const AudioFrame<int32_t> &sample)
{
    auto *dev = static_cast<scc1_t *>(priv);
    ++dev->samples;
    const int offset = dev->frames * 2;
    AudioFrame<int16_t> out;
    Normalize(sample, out);
    dev->buffer[offset] = out.left;
    dev->buffer[offset + 1] = out.right;
    if (++dev->frames == SCC1_FRAMES) {
        givealbuffer_midi(dev->buffer, SCC1_FRAMES * 2);
        dev->frames = 0;
    }
}

static unsigned int
scc1_uart_space()
{
    const auto &mcu = scc1->emu.GetMCU();
    return (uart_buffer_size - 1 + mcu.uart_read_ptr - mcu.uart_write_ptr) % uart_buffer_size;
}

static void
scc1_overflow(const char *queue)
{
    if (!scc1->overflow_logged) {
        always_log("SCC-1: %s overflow, dropping new MIDI data. Further overflows will be suppressed.\n", queue);
        scc1->overflow_logged = true;
    }
}

static void
scc1_error(const char *reason)
{
    char title[] = "Roland SCC-1";
    char message[512];
    snprintf(message, sizeof(message), "The SCC-1 synthesizer stopped. Use Tools > Sound > MIDI output device > "
             "Restart device to try again.\n\n%s", reason);
    always_log("SCC-1: synthesizer stopped: %s\n", reason);
    ui_msgbox_header(MBX_ERROR, title, message);
}

static void
scc1_flush_host()
{
    if (!scc1->host_len || scc1->remaining || scc1->status == 0xf0 || scc1->host_len > scc1_uart_space())
        return;
    scc1->emu.PostMIDI({scc1->host_bytes, scc1->host_len});
    scc1->host_len = 0;
    scc1->restore_status = scc1->status >= 0x80 && scc1->status < 0xf0;
}

static void
scc1_render_until(uint64_t end)
{
    if (scc1->failed)
        return;
    try {
        /* Pace by PCM samples, as the MCU clock differs between models. */
        const auto deadline = scc1->emu.GetMCU().cycles + 480000;
        while (scc1->samples < end) {
            if (scc1->emu.GetMCU().cycles >= deadline)
                throw std::runtime_error("PCM output stalled");
            scc1->emu.Step();
        }
        scc1_flush_host();
    } catch (const std::exception &error) {
        scc1->failed = true;
        scc1_error(error.what());
    }
}

static void
scc1_poll(void)
{
    scc1->poll_time = timer_get_now_u64();
    scc1->poll_sample += SCC1_FRAMES;
    scc1_render_until(scc1->poll_sample);
}

/* Use the transmitter's emulated deadline, even when several timers fire in one CPU slice. */
static void
scc1_sync()
{
    const auto elapsed = (int128_t) (timer_get_now_u64() - scc1->poll_time);
    const auto period = TIMER_USEC * (1000000 / RENDER_RATE);
    if (elapsed > 0 && period) {
        const auto frames = elapsed >= period ? SCC1_FRAMES : (uint64_t) (elapsed * SCC1_FRAMES / period);
        scc1_render_until(scc1->poll_sample + frames);
    }
}

static int
scc1_write(uint8_t byte)
{
    scc1_sync();
    const bool restore = scc1->restore_status && byte < 0x80;
    if (scc1->failed)
        return 1;
    if (scc1_uart_space() < (restore ? 2u : 1u)) {
        scc1_overflow("UART");
        return 1;
    }
    if (restore)
        scc1->emu.PostMIDI(scc1->status);
    scc1->emu.PostMIDI(byte);
    if (byte >= 0xf8)
        return 1;

    /* Track message boundaries without buffering guest SysEx or delaying its bytes. */
    scc1->restore_status = false;
    if (byte >= 0x80) {
        scc1->status = byte;
        const auto length = MIDI_evt_len[byte];
        scc1->remaining = length ? length - 1 : 0;
    } else {
        if (!scc1->remaining && scc1->status >= 0x80 && scc1->status < 0xf0)
            scc1->remaining = MIDI_evt_len[scc1->status] - 1;
        if (scc1->remaining)
            --scc1->remaining;
    }
    scc1_flush_host();
    return 1;
}

static void
scc1_send_bytes(uint8_t *data, unsigned int length)
{
    scc1_sync();
    if (scc1->failed)
        return;
    if (length > sizeof(scc1->host_bytes) - scc1->host_len) {
        scc1_overflow("host command queue");
        return;
    }
    memcpy(scc1->host_bytes + scc1->host_len, data, length);
    scc1->host_len += length;
    scc1_flush_host();
}

static void
scc1_msg(uint8_t *msg)
{
    if (msg[0] >= 0xf8)
        scc1_write(msg[0]);
    else
        scc1_send_bytes(msg, MIDI_evt_len[msg[0]]);
}

static void *
scc1_start(std::unique_ptr<scc1_t> dev)
{
    /* LoadRomset unscrambles the physical PCM ROM address/data wiring. */
    if (!LoadRomset(dev->roms, nullptr) || !dev->emu.Init({}) ||
        !dev->emu.LoadRoms(Romset::CM300, dev->roms))
        throw std::runtime_error("Could not initialize the SCC-1 ROMs.");
    /* LoadRom copies the bytes. Replace the vectors to free their capacity too. */
    dev->roms = RomsetInfo();
    dev->emu.Reset();
    dev->emu.SetSampleCallback(scc1_sample, dev.get());

    auto *midi = static_cast<midi_device_t *>(calloc(1, sizeof(midi_device_t)));
    if (!midi)
        throw std::bad_alloc();
    dev->poll_time = timer_get_now_u64();
    al_set_midi(SCC1_RATE, SCC1_FRAMES * 2);
    midi->play_msg = scc1_msg;
    midi->play_sysex = scc1_send_bytes;
    midi->write = scc1_write;
    midi->poll = scc1_poll;
    scc1 = dev.release();
    midi_out_init(midi);
    return scc1;
}

static void *
scc1_init(const device_t *)
{
    if (!machine_has_bus(machine, MACHINE_BUS_ISA))
        return nullptr;

    try {
        auto dev = std::make_unique<scc1_t>();
        if (!scc1_load_roms(dev->roms) || !scc1_supported_roms(dev->roms)) {
            char title[] = "Roland SCC-1";
            char message[] = "Missing or unsupported SCC-1 ROM set. Select the folder containing "
                             "all five cm300_*.bin files in the MIDI output settings.";
            ui_msgbox_header(MBX_ERROR, title, message);
            return nullptr;
        }
        return scc1_start(std::move(dev));
    } catch (const std::exception &error) {
        scc1_error(error.what());
        return nullptr;
    }
}

static void
scc1_close(void *priv)
{
    delete static_cast<scc1_t *>(priv);
    scc1 = nullptr;
}

static const device_config_t scc1_config[] = {
    { .name = "rom_path", .description = "ROM folder", .type = CONFIG_DIRNAME, .default_string = "" },
    { .name = "", .description = "", .type = CONFIG_END }
};

extern const device_t scc1_device = {
    .name = "Roland SCC-1",
    .internal_name = "scc1",
    .flags = DEVICE_ISA,
    .local = 0,
    .init = scc1_init,
    .close = scc1_close,
    .reset = nullptr,
    .available = nullptr,
    .speed_changed = nullptr,
    .force_redraw = nullptr,
    .config = scc1_config
};
