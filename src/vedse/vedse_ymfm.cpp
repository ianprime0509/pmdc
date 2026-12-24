#include "vedse_ymfm.h"

#include <cstring>
#include <deque>
#include <memory>
#include <new>

#include "ymfm_opn.h"

namespace {

constexpr uint32_t ym2203_clock = 3993600;
constexpr uint32_t ym2608_clock = 7987200;

// A chip of any OPN type, so the backend does not carry three copies of the
// port and clock logic.
struct chip_interface {
    virtual ~chip_interface() = default;
    virtual void reset() = 0;
    virtual uint8_t read(uint32_t offset) = 0;
    virtual void write(uint32_t offset, uint8_t data) = 0;
    virtual void generate(int32_t *out) = 0;
    virtual uint32_t sample_rate(uint32_t clock) = 0;
};

template <typename Chip>
struct chip_model final : chip_interface {
    chip_model(ymfm::ymfm_interface &intf, double ssg_gain)
        : chip(intf), ssg_gain(ssg_gain) {
        // MIN is the lowest rate YMFM offers, which for the OPN family is
        // three times the FM rate. MAX would repeat every FM sample 18 times
        // for no audible gain and an 18x larger buffer for the host.
        chip.set_fidelity(ymfm::OPN_FIDELITY_MIN);
    }

    void reset() override { chip.reset(); }

    uint8_t read(uint32_t offset) override { return chip.read(offset); }

    void write(uint32_t offset, uint8_t data) override {
        chip.write(offset, data);
    }

    void generate(int32_t *out) override {
        typename Chip::output_data sample;
        chip.generate(&sample);
        // The OPNA family puts FM on two outputs and mixes its three SSG
        // channels into a third; the OPN chips are mono and keep the SSG
        // channels separate, so they are summed here.
        int32_t left = sample.data[0];
        int32_t right = sample.data[Chip::FM_OUTPUTS == 2 ? 1 : 0];
        int32_t ssg = 0;
        for (uint32_t i = 0; i < Chip::SSG_OUTPUTS; i++) {
            ssg += sample.data[Chip::FM_OUTPUTS + i];
        }
        // YMFM returns the raw 0..max level of the SSG channels, so the sum
        // carries a large DC offset; the board AC-couples it. Remove the
        // offset with a one-pole high-pass, or the mixer output sits far off
        // centre and clips. The mix level then scales it down to what the
        // board's mixer, rather than the chip, produces.
        double ac = ssg - ssg_in + ssg_offset * ssg_pole;
        ssg_in = ssg;
        ssg_offset = ac;
        int32_t sample_out = (int32_t)(ac * ssg_gain);
        out[0] = left + sample_out;
        out[1] = right + sample_out;
    }

    uint32_t sample_rate(uint32_t clock) override {
        return chip.sample_rate(clock);
    }

    Chip chip;
    // Mix level of the AC-coupled SSG output, from the config.
    double ssg_gain;
    // One-pole DC blocker for the SSG output, which the board AC-couples.
    // The pole sits at about 2 Hz for the OPN family's sample rate.
    static constexpr double ssg_pole = 0.9999;
    double ssg_in = 0;
    double ssg_offset = 0;
};

} // namespace

struct vedse_ymfm : ymfm::ymfm_interface {
    explicit vedse_ymfm(const struct vedse_ymfm_config &config);

    // ymfm_interface. Only the BUSY handshake is modeled: the editor polls the
    // chip through rdychk (:869) and never uses the FM timers, so the base
    // class's no-op timer and IRQ handling is left in place.
    void ymfm_set_busy_end(uint32_t clocks) override;
    bool ymfm_is_busy() override;

    uint8_t inb(uint16_t port);
    void outb(uint16_t port, uint8_t value);
    void generate(uint32_t samples, int32_t *out);

    // Port accesses take time on hardware, so they advance the emulated clock
    // and clock the chip. The samples they produce are buffered for generate()
    // to hand out.
    void advance_clock(uint32_t clocks);
    void clock_chip();
    bool chip_offset(uint16_t port, uint32_t *offset) const;
    bool port_masked(uint32_t offset) const;

    struct vedse_ymfm_config config;
    std::unique_ptr<chip_interface> chip;

    uint32_t rate = 0;
    uint64_t clocks = 0;
    // The clock of the next chip sample, and the samples the chip produced
    // while the editor was programming it.
    uint64_t next_sample_clock = 0;
    std::deque<int32_t> pending;
    uint64_t busy_end = 0;
    uint32_t clocks_per_sample = 1;

    // NEC OPNA ID port, which the editor's probes read and switch off and on
    // (:1218-1288).
    uint8_t opna_id = 0x00;
};

vedse_ymfm::vedse_ymfm(const struct vedse_ymfm_config &cfg) : config(cfg) {
    switch (config.chip) {
    case VEDSE_YMFM_YM2203:
        chip.reset(new chip_model<ymfm::ym2203>(*this, config.ssg_gain));
        break;
    case VEDSE_YMFM_YM2608:
        chip.reset(new chip_model<ymfm::ym2608>(*this, config.ssg_gain));
        break;
    case VEDSE_YMFM_YMF288:
        chip.reset(new chip_model<ymfm::ymf288>(*this, config.ssg_gain));
        break;
    }

    uint32_t input_clock = config.input_clock;
    if (input_clock == 0) {
        input_clock = config.chip == VEDSE_YMFM_YM2203 ? ym2203_clock
                                                       : ym2608_clock;
    }
    rate = chip->sample_rate(input_clock);
    // Rounded, not truncated: YMF288's sample rate does not divide its clock
    // evenly, and a truncated step would run the clock 0.7% fast.
    clocks_per_sample = rate != 0 ? (input_clock + rate / 2) / rate : 1;
    if (clocks_per_sample == 0) clocks_per_sample = 1;
    next_sample_clock = clocks_per_sample;

    chip->reset();
}

void vedse_ymfm::ymfm_set_busy_end(uint32_t clocks) {
    busy_end = this->clocks + clocks;
}

bool vedse_ymfm::ymfm_is_busy() { return clocks < busy_end; }

// Hardware clocks the chip continuously, so a register write that follows
// another by a few microseconds is seen one chip sample later rather than in
// the same instant. The editor relies on that for the keyoff/keyon pair it
// writes in one pass, which only restarts the envelope when the chip sees the
// two writes as separate clocks (:848-858).
void vedse_ymfm::advance_clock(uint32_t clocks) {
    this->clocks += clocks;
    while (this->clocks >= next_sample_clock) clock_chip();
}

void vedse_ymfm::clock_chip() {
    int32_t frame[2] = {0, 0};
    chip->generate(frame);
    pending.push_back(frame[0]);
    pending.push_back(frame[1]);
    next_sample_clock += clocks_per_sample;
}

bool vedse_ymfm::chip_offset(uint16_t port, uint32_t *offset) const {
    if (port < config.base_port) return false;
    uint32_t delta = static_cast<uint32_t>(port - config.base_port);
    if (config.board == VEDSE_YMFM_BOARD_VA) {
        if (delta > 3) return false;
        *offset = delta;
        return true;
    }
    if (delta > 6 || (delta & 1) != 0) return false;
    *offset = delta >> 1;
    return true;
}

// The 86B decodes the chip's upper bank (base+4/6) only once the OPNA is turned
// on, which is what lets check_86b recognise the board while the bypassed
// interface reads as an open bus (:1243-1251).
bool vedse_ymfm::port_masked(uint32_t offset) const {
    return config.board == VEDSE_YMFM_BOARD_PC98_86B && offset >= 2 &&
           (opna_id & 1) == 0;
}

uint8_t vedse_ymfm::inb(uint16_t port) {
    advance_clock(clocks_per_sample);

    uint32_t offset;
    if (chip_offset(port, &offset)) {
        if (port_masked(offset)) return 0xff;
        return chip->read(offset);
    }

    if (config.board != VEDSE_YMFM_BOARD_VA && port == 0xa460) return opna_id;
    return 0xff;
}

void vedse_ymfm::outb(uint16_t port, uint8_t value) {
    advance_clock(clocks_per_sample);

    uint32_t offset;
    if (chip_offset(port, &offset)) {
        if (port_masked(offset)) return;
        chip->write(offset, value);
        return;
    }

    if (config.board != VEDSE_YMFM_BOARD_VA && port == 0xa460) opna_id = value;
    // 5Fh is the editor's settle delay and the PIC ports are not chip state; a
    // real-hardware host models them.
}

void vedse_ymfm::generate(uint32_t samples, int32_t *out) {
    for (uint32_t i = 0; i < samples; i++) {
        // Samples the chip produced while the editor programmed it come first,
        // so the stream stays continuous across a port access.
        if (pending.empty()) advance_clock(clocks_per_sample);
        int32_t left = pending.front();
        pending.pop_front();
        int32_t right = pending.front();
        pending.pop_front();
        if (out != nullptr) {
            out[2 * i] = left;
            out[2 * i + 1] = right;
        }
    }
}

extern "C" void vedse_ymfm_default_config(struct vedse_ymfm_config *config) {
    std::memset(config, 0, sizeof(*config));
    config->chip = VEDSE_YMFM_YM2608;
    config->board = VEDSE_YMFM_BOARD_PC98;
    config->base_port = 0x088;
    config->ssg_gain = VEDSE_YMFM_SSG_GAIN_DEFAULT;
}

extern "C" struct vedse_ymfm *vedse_ymfm_create(const struct vedse_ymfm_config *config) {
    if (config == nullptr) return nullptr;
    switch (config->chip) {
    case VEDSE_YMFM_YM2203:
    case VEDSE_YMFM_YM2608:
    case VEDSE_YMFM_YMF288:
        break;
    default:
        return nullptr;
    }
    // Nothing may unwind through the C ABI: the chip allocates during
    // construction.
    try {
        return new (std::nothrow) vedse_ymfm(*config);
    } catch (...) {
        return nullptr;
    }
}

extern "C" void vedse_ymfm_destroy(struct vedse_ymfm *ymfm) { delete ymfm; }

extern "C" uint8_t vedse_ymfm_inb(struct vedse_ymfm *ymfm, uint16_t port) {
    return ymfm->inb(port);
}

extern "C" void vedse_ymfm_outb(struct vedse_ymfm *ymfm, uint16_t port, uint8_t value) {
    ymfm->outb(port, value);
}

extern "C" void vedse_ymfm_generate(struct vedse_ymfm *ymfm, uint32_t samples, int32_t *out) {
    ymfm->generate(samples, out);
}

extern "C" uint32_t vedse_ymfm_sample_rate(const struct vedse_ymfm *ymfm) {
    return ymfm->rate;
}
