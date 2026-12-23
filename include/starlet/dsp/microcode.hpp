#pragma once

#include <cstdint>
#include <memory>

namespace starlet::dsp {

// Host models of the audio DSP's microcode (docs/DSP-microcode.md).

constexpr std::uint32_t kAramBytes = 0x1000000;

// IRAM hashes of the modelled microcode (microcode_hash).
constexpr std::uint32_t kJaudioEarlyHash = 0x64d75375;        // Luigi's Mansion (GLME01)
constexpr std::uint32_t kAnimalCrossingHash = 0xc94d7207;     // Animal Crossing (GAFE01)
constexpr std::uint32_t kJasystemHash = 0x9a483303;           // Super Mario Sunshine (GMSE01)
constexpr std::uint32_t kWindWakerHash = 0xb7f560f5;          // The Wind Waker (GZLE01)
constexpr std::uint32_t kPikmin2Hash = 0x7d3da25c;            // Pikmin 2 (GPVE01)
constexpr std::uint32_t kTwilightPrincessHash = 0x395266e1;   // Twilight Princess (GZ2E01)
constexpr std::uint32_t kGalaxyHash = 0x3591f8b3;             // Super Mario Galaxy (RMGE01)
constexpr std::uint32_t kAxHash = 0x3ea5d488;                 // the SDK's AX library (Resident Evil 4, GRBE08)
constexpr std::uint32_t kAxEarlyHash = 0x64bc6168;            // its early version, from MusyX (Mario Party 4, GMPE01)
constexpr std::uint32_t kAxWiiHash = 0x656c0732;              // the Wii SDK's AX (New Super Mario Bros. Wii, SMNE01)

// What a DSP DMA moves, for a host whose main memory holds it in another byte order.
enum class DmaData {
    samples,   // 16-bit
    voice,     // a voice block or its first words, in the microcode's layout
    effects,   // the effect-line table, in the microcode's layout
    table,     // 32-bit values
    output,    // the mixed 16-bit output
};

// Called on the thread that delivers mails unless noted.
class Host {
public:
    virtual ~Host() = default;
    // A mail for the CPU; with `interrupt` the DSP interrupt rises when it reaches the mailbox.
    // The later JASystem model sends its mails from its render thread, the Wii AX model its
    // end-of-list mail.
    virtual void send_mail(std::uint32_t mail, bool interrupt) = 0;
    // The DSP interrupt without a mail.
    virtual void raise_interrupt() = 0;
    // The DSP interrupt, called on the model's render thread.
    virtual void post_interrupt() = 0;
    // Physical address, big-endian; nullptr outside RAM. Called on the render thread too.
    virtual std::uint8_t* main_memory(std::uint32_t address, std::uint32_t size) = 0;
    // False outside RAM. The default writes big-endian through main_memory.
    virtual bool dma_from_dsp(std::uint32_t address, const std::uint16_t* words, std::uint32_t count);
    // `address` is the one the microcode programs; false outside RAM. Called on the render thread
    // too. The defaults use main_memory and dma_from_dsp at address & 0x01FFFFFF.
    virtual bool read_main(std::uint32_t address, std::uint16_t* words, std::uint32_t count, DmaData data);
    virtual bool write_main(std::uint32_t address, const std::uint16_t* words, std::uint32_t count, DmaData data);
    // kAramBytes of ARAM, valid for the model's lifetime.
    virtual const std::uint8_t* aram() = 0;
    // The early JAudio model's 4K-word data memory at block setup, after each voice and at block
    // end. The host may overwrite it.
    virtual void checkpoint(std::uint16_t* /*dram*/) {}
    // One line without a newline; any thread.
    virtual void log(const char* /*line*/) {}
};

struct Options {
    // 1: CPU cost every 10 s; 2: commands; 3: effect lines and voice starts.
    int verbosity = 0;
    // Render on the mail thread, so that every DMA and interrupt falls between the mails that bound
    // it (recording, comparison, virtual time).
    bool render_inline = false;
    // Buses and effect lines still run.
    bool skip_voices = false;
    // Also read the words the microcode's DMA fetches and then ignores, for a recorder or a
    // checkpoint that observes them.
    bool full_reads = false;
};

class Microcode {
public:
    virtual ~Microcode() = default;
    virtual const char* name() const = 0;
    // After the boot ROM's upload.
    virtual void start() = 0;
    // From the CPU, in order.
    virtual void mail(std::uint32_t) = 0;
    // The CPU's interrupt to the DSP (control register bit 1).
    virtual void cpu_interrupt() {}
};

// FNV-1a over the IRAM image as the boot ROM uploads it.
std::uint32_t microcode_hash(const std::uint8_t* iram, std::uint32_t size);
// nullptr for a microcode without a model. The host outlives the model.
std::unique_ptr<Microcode> create_microcode(std::uint32_t hash, Host&, const Options& = {});

} // namespace starlet::dsp
