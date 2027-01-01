//! Note stream v2 detector (M-2, T-1.14..T-1.17).
//!
//! Produces ordered per-frame note events (`note_on`, `note_change`, `note_off`,
//! `trust_change`) with intra-frame `cycle` timestamps, intensity in 0.125 dB
//! steps, pitch/intensity modulation tracking preserving the initial pitch, and
//! full-chip (FM, PSG, DAC) trust and seeding support.

use crate::audio_event::{AudioWrite, CHIP_FM, CHIP_PSG, FM_REGISTER_COUNT, NO_PITCH};

/// `AudioNoteEventV2::kind` values.
pub const NOTE_EVENT_V2_ON: u8 = 0;
/// Intensity or pitch change during a sustained note.
pub const NOTE_EVENT_V2_CHANGE: u8 = 1;
/// End of a sustained note.
pub const NOTE_EVENT_V2_OFF: u8 = 2;
/// Channel trust state transition (`trusted` 0 -> 1 or 1 -> 0).
pub const NOTE_EVENT_V2_TRUST_CHANGE: u8 = 3;

const FNV_SEED: u64 = 0xcbf2_9ce4_8422_2325;
const FNV_PRIME: u64 = 0x0000_0100_0000_01b3;

const CARRIER_MASK: [u8; 8] = [0x08, 0x08, 0x08, 0x08, 0x0A, 0x0E, 0x0E, 0x0F];
const OP_REG_OFF: [usize; 4] = [0x00, 0x08, 0x04, 0x0C];

const DAC_SILENCE_RANGE: u8 = 8;
const DAC_GAP_FRAMES: u32 = 6;
/// Level the DAC rests at: its samples are unsigned.
const DAC_CENTER: u8 = 0x80;
/// Samples from the start of a sound that identify it (spec 013, the
/// fingerprint of the sample).
const DAC_FINGERPRINT_SAMPLES: u8 = 16;
/// Repeats of one sample that mean a level is being held, not a sound.
const DAC_HELD_SAMPLES: u8 = 8;

fn mix(h: u64, byte: u8) -> u64 {
    (h ^ u64::from(byte)).wrapping_mul(FNV_PRIME)
}

fn midi_from_hz(hz: f64) -> u8 {
    if hz <= 0.0 || !hz.is_finite() {
        return NO_PITCH;
    }
    let m = (69.0 + 12.0 * (hz / 440.0).log2()).round();
    if !(0.0..=127.0).contains(&m) {
        NO_PITCH
    } else {
        m as u8
    }
}

/// Ordered v2 note stream event delivered per frame (T-1.14..T-1.17).
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
#[repr(C)]
pub struct AudioNoteEventV2 {
    /// Stable signature computed from initial key-on register state.
    pub signature: u64,
    /// Timbre identity excluding frequency/channel/carrier-TL.
    pub instrument: u64,
    /// Emulation frame index.
    pub frame: u32,
    /// Intra-frame timestamp in master cycles (T-1.13).
    pub cycle: u32,
    /// One of `NOTE_EVENT_V2_*`.
    pub kind: u8,
    /// Chip identifier (`CHIP_FM`, `CHIP_PSG`).
    pub chip: u8,
    /// Channel index (`0..=5` FM, `0..=3` PSG).
    pub channel: u8,
    /// Current MIDI pitch (`NO_PITCH` when pitchless).
    pub pitch: u8,
    /// Initial MIDI pitch at `note_on` (preserved across `note_change`).
    pub initial_pitch: u8,
    /// Whether this channel's fingerprints are currently trusted (`1` = yes, `0` = no).
    pub trusted: u8,
    /// Intensity in 0.125 dB steps (`0` = 0 dB, negative = attenuated).
    pub intensity_eighth_db: i16,
    /// Reserved alignment padding.
    pub _pad: u32,
}

/// Complete chip settings snapshot used to seed the v2 detector (RF-3.2, RF-3.3, T-1.16).
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
#[repr(C)]
pub struct ChipSettingsSnapshot {
    /// YM2612 512-byte register shadow (bank 0 then bank 1).
    pub fm_regs: [u8; FM_REGISTER_COUNT],
    /// SN76489 tone/noise register state (`0..=2` 10-bit period, `3` noise nibble).
    pub psg_freq: [u16; 4],
    /// SN76489 attenuation nibbles (`0..=15`, `15` = muted).
    pub psg_atten: [u8; 4],
    /// Whether YM2612 DAC mode (`0x2B` bit 7) is enabled (`1` or `0`).
    pub dac_enabled: u8,
    /// Bitmask of trusted FM channels (bits `0..=5`).
    pub fm_trusted_mask: u8,
    /// Bitmask of trusted PSG channels (bits `0..=3`).
    pub psg_trusted_mask: u8,
    /// Whether DAC channel is trusted (`1` or `0`).
    pub dac_trusted: u8,
}

impl Default for ChipSettingsSnapshot {
    fn default() -> Self {
        Self {
            fm_regs: [0; FM_REGISTER_COUNT],
            psg_freq: [0; 4],
            psg_atten: [0x0F; 4],
            dac_enabled: 0,
            fm_trusted_mask: 0,
            psg_trusted_mask: 0,
            dac_trusted: 0,
        }
    }
}

#[derive(Clone, Copy, Default)]
struct ActiveVoiceState {
    on: bool,
    sig: u64,
    inst: u64,
    initial_pitch: u8,
    pitch: u8,
    intensity_eighth_db: i16,
}

/// Stateful note stream v2 detector (M-2).
pub struct NoteStreamDetectorV2 {
    pal: bool,
    frame: u32,
    fm_regs: [u8; FM_REGISTER_COUNT],
    fm_patch_seen: [bool; 6],
    fm_trusted: [bool; 6],
    fm_voice: [ActiveVoiceState; 6],
    psg_latch: u8,
    psg_freq: [u16; 4],
    psg_atten: [u8; 4],
    psg_freq_seen: [bool; 4],
    psg_trusted: [bool; 4],
    psg_voice: [ActiveVoiceState; 4],
    dac_enabled: bool,
    dac_trusted: bool,
    dac_on: bool,
    dac_wrote: bool,
    dac_min: u8,
    dac_max: u8,
    dac_silent_frames: u32,
    dac_sig: u64,
    /// Last sample written, to tell a level that is only being held.
    dac_last: u8,
    /// Times in a row `dac_last` was repeated.
    dac_repeats: u8,
    /// Samples of the sound already mixed into `dac_sig`; 0 until it starts.
    dac_sampled: u8,
    /// A frame since the sound started had signal: it is not a stray write.
    dac_heard: bool,
    events: Vec<AudioNoteEventV2>,
}

impl Default for NoteStreamDetectorV2 {
    fn default() -> Self {
        Self::new()
    }
}

impl NoteStreamDetectorV2 {
    /// Creates a new v2 detector with untrusted channels until patch writes or seeding.
    pub fn new() -> Self {
        Self {
            pal: false,
            frame: 0,
            fm_regs: [0; FM_REGISTER_COUNT],
            fm_patch_seen: [false; 6],
            fm_trusted: [false; 6],
            fm_voice: [ActiveVoiceState::default(); 6],
            psg_latch: 0,
            psg_freq: [0; 4],
            psg_atten: [0x0F; 4],
            psg_freq_seen: [false; 4],
            psg_trusted: [false; 4],
            psg_voice: [ActiveVoiceState::default(); 4],
            dac_enabled: false,
            dac_trusted: false,
            dac_on: false,
            dac_wrote: false,
            dac_min: 255,
            dac_max: 0,
            dac_silent_frames: 0,
            dac_sig: 0,
            dac_last: DAC_CENTER,
            dac_repeats: 0,
            dac_sampled: 0,
            dac_heard: false,
            events: Vec::new(),
        }
    }

    /// Selects PAL (`true`) or NTSC (`false`) clock for pitch decoding.
    pub fn set_pal(&mut self, pal: bool) {
        self.pal = pal;
    }

    /// Resets the detector to initial untrusted state.
    pub fn reset(&mut self) {
        let pal = self.pal;
        *self = Self::new();
        self.pal = pal;
    }

    /// Seeds complete chip settings (FM, PSG, DAC) and updates channel trust (T-1.16).
    pub fn seed_chip_settings(&mut self, snap: &ChipSettingsSnapshot) {
        self.fm_regs = snap.fm_regs;
        self.psg_freq = snap.psg_freq;
        self.psg_atten = snap.psg_atten;
        self.dac_enabled = snap.dac_enabled != 0;

        for ch in 0..6 {
            let trusted = (snap.fm_trusted_mask & (1u8 << ch)) != 0;
            self.fm_patch_seen[ch] = trusted;
            if self.fm_trusted[ch] != trusted {
                self.fm_trusted[ch] = trusted;
                self.push_trust_change(0, CHIP_FM, ch as u8, trusted);
            }
        }
        for ch in 0..4 {
            let trusted = (snap.psg_trusted_mask & (1u8 << ch)) != 0;
            self.psg_freq_seen[ch] = trusted;
            if self.psg_trusted[ch] != trusted {
                self.psg_trusted[ch] = trusted;
                self.push_trust_change(0, CHIP_PSG, ch as u8, trusted);
            }
        }
        let dac_t = snap.dac_trusted != 0;
        if self.dac_trusted != dac_t {
            self.dac_trusted = dac_t;
            self.push_trust_change(0, CHIP_FM, 5, dac_t);
        }
    }

    /// The chip settings the detector holds now, with the channels it trusts:
    /// what [`Self::seed_chip_settings`] takes to resume from this point
    /// (spec 015, `.arp` v12 takes).
    pub fn chip_settings(&self) -> ChipSettingsSnapshot {
        let mask = |trusted: &[bool]| {
            trusted
                .iter()
                .enumerate()
                .fold(0u8, |m, (ch, &t)| if t { m | (1u8 << ch) } else { m })
        };
        ChipSettingsSnapshot {
            fm_regs: self.fm_regs,
            psg_freq: self.psg_freq,
            psg_atten: self.psg_atten,
            dac_enabled: u8::from(self.dac_enabled),
            fm_trusted_mask: mask(&self.fm_trusted),
            psg_trusted_mask: mask(&self.psg_trusted),
            dac_trusted: u8::from(self.dac_trusted),
        }
    }

    /// Processes one frame of `AudioWrite`s ordered by intra-frame `cycle`.
    pub fn process_frame(&mut self, frame: u32, writes: &[AudioWrite]) {
        self.frame = frame;
        self.dac_wrote = false;
        self.dac_min = 255;
        self.dac_max = 0;

        let mut sorted: Vec<AudioWrite> = writes.to_vec();
        sorted.sort_by_key(|w| w.cycle);

        for w in sorted {
            match w.chip {
                CHIP_FM => self.apply_fm(w.cycle, w.addr, w.data),
                CHIP_PSG => self.apply_psg(w.cycle, w.data),
                _ => {}
            }
        }

        self.finish_dac_frame();
    }

    /// Opens or closes the DAC note of the frame. The signature comes from the
    /// first samples of the sound, wherever the frame boundary falls in them:
    /// a sound that starts at the very end of a frame opens on the next one.
    fn finish_dac_frame(&mut self) {
        let signal = self.dac_enabled
            && self.dac_wrote
            && self.dac_max.saturating_sub(self.dac_min) >= DAC_SILENCE_RANGE;
        if self.dac_on {
            if signal {
                self.dac_silent_frames = 0;
                return;
            }
            self.dac_silent_frames += 1;
            if self.dac_silent_frames >= DAC_GAP_FRAMES {
                self.dac_on = false;
                self.dac_sampled = 0;
                self.dac_heard = false;
                self.dac_silent_frames = 0;
                self.push_dac_note(NOTE_EVENT_V2_OFF);
            }
            return;
        }
        self.dac_heard = self.dac_sampled > 0 && (self.dac_heard || signal);
        // A sound shorter than the fingerprint is known by all it had.
        let complete = self.dac_sampled >= DAC_FINGERPRINT_SAMPLES || !signal;
        if self.dac_heard && self.dac_sampled > 0 && complete {
            self.dac_on = true;
            self.dac_silent_frames = u32::from(!signal);
            self.push_dac_note(NOTE_EVENT_V2_ON);
        } else if self.dac_sampled > 0 && !signal {
            // One odd sample at the end of a frame can be the start of a sound;
            // with nothing after it, it was only a new rest level.
            self.dac_silent_frames += 1;
            if self.dac_silent_frames > 1 {
                self.dac_sampled = 0;
                self.dac_silent_frames = 0;
            }
        }
    }

    fn push_dac_note(&mut self, kind: u8) {
        self.events.push(AudioNoteEventV2 {
            signature: self.dac_sig,
            instrument: self.dac_sig,
            frame: self.frame,
            cycle: 0,
            kind,
            chip: CHIP_FM,
            channel: 5,
            pitch: NO_PITCH,
            initial_pitch: NO_PITCH,
            trusted: u8::from(self.dac_trusted),
            intensity_eighth_db: 0,
            _pad: 0,
        });
    }

    /// Mixes a DAC sample into the fingerprint of the sound that starts. What
    /// comes before does not count: neither samples around the rest level nor
    /// one that only repeats the previous one.
    fn sample_dac(&mut self, data: u8) {
        let held = data == self.dac_last;
        self.dac_last = data;
        self.dac_repeats = if held {
            self.dac_repeats.saturating_add(1)
        } else {
            0
        };
        if self.dac_on || !self.dac_enabled {
            return;
        }
        if self.dac_sampled == 0 {
            if held || data.abs_diff(DAC_CENTER) < DAC_SILENCE_RANGE {
                return;
            }
            self.dac_sig = mix(mix(mix(FNV_SEED, CHIP_FM), 5), 0xDA);
        }
        if self.dac_sampled < DAC_FINGERPRINT_SAMPLES {
            if self.dac_repeats >= DAC_HELD_SAMPLES {
                self.dac_sampled = 0;
                return;
            }
            self.dac_sig = mix(self.dac_sig, data);
            self.dac_sampled += 1;
        }
    }

    /// Returns all buffered v2 events.
    pub fn events(&self) -> &[AudioNoteEventV2] {
        &self.events
    }

    /// Clears buffered v2 events while keeping channel and trust state intact.
    pub fn clear_events(&mut self) {
        self.events.clear();
    }

    fn push_trust_change(&mut self, cycle: u32, chip: u8, channel: u8, trusted: bool) {
        self.events.push(AudioNoteEventV2 {
            signature: 0,
            instrument: 0,
            frame: self.frame,
            cycle,
            kind: NOTE_EVENT_V2_TRUST_CHANGE,
            chip,
            channel,
            pitch: NO_PITCH,
            initial_pitch: NO_PITCH,
            trusted: u8::from(trusted),
            intensity_eighth_db: 0,
            _pad: 0,
        });
    }

    fn apply_fm(&mut self, cycle: u32, addr: u16, data: u8) {
        let reg = (addr & 0x1FF) as usize;
        self.fm_regs[reg] = data;
        let bank = if reg >= 0x100 { 1 } else { 0 };
        let lo = reg & 0xFF;

        if reg == 0x28 {
            self.handle_fm_key(cycle, data);
            return;
        }
        if reg == 0x2A {
            self.dac_wrote = true;
            self.dac_min = self.dac_min.min(data);
            self.dac_max = self.dac_max.max(data);
            self.sample_dac(data);
            return;
        }
        if reg == 0x2B {
            self.dac_enabled = (data & 0x80) != 0;
            if self.dac_enabled && !self.dac_trusted {
                self.dac_trusted = true;
                self.push_trust_change(cycle, CHIP_FM, 5, true);
            }
            return;
        }

        // Patch register writes establish channel trust (0xB0..=0xB2 algorithm).
        if (0xB0..=0xB2).contains(&lo) {
            let ch = bank * 3 + (lo - 0xB0);
            self.fm_patch_seen[ch] = true;
            if !self.fm_trusted[ch] {
                self.fm_trusted[ch] = true;
                self.push_trust_change(cycle, CHIP_FM, ch as u8, true);
            }
        }

        // Frequency (0xA0..=0xA6) or carrier TL (0x40..=0x4F) changes on an active note emit note_change.
        if (0xA0..=0xA2).contains(&lo) {
            let ch = bank * 3 + (lo - 0xA0);
            self.maybe_emit_fm_change(cycle, ch);
        } else if (0x40..=0x4F).contains(&lo) {
            let ch = bank * 3 + (lo & 0x03);
            if ch < 6 && (lo & 0x03) != 3 {
                self.maybe_emit_fm_change(cycle, ch);
            }
        }
    }

    fn maybe_emit_fm_change(&mut self, cycle: u32, ch: usize) {
        if !self.fm_voice[ch].on {
            return;
        }
        let new_pitch = self.fm_pitch_now(ch);
        let new_intensity = self.fm_intensity_eighth_db(ch);
        let v = &mut self.fm_voice[ch];
        if new_pitch != v.pitch || new_intensity != v.intensity_eighth_db {
            v.pitch = new_pitch;
            v.intensity_eighth_db = new_intensity;
            self.events.push(AudioNoteEventV2 {
                signature: v.sig,
                instrument: v.inst,
                frame: self.frame,
                cycle,
                kind: NOTE_EVENT_V2_CHANGE,
                chip: CHIP_FM,
                channel: ch as u8,
                pitch: new_pitch,
                initial_pitch: v.initial_pitch,
                trusted: u8::from(self.fm_trusted[ch]),
                intensity_eighth_db: new_intensity,
                _pad: 0,
            });
        }
    }

    fn handle_fm_key(&mut self, cycle: u32, data: u8) {
        let lo = data & 0x03;
        if lo == 3 {
            return;
        }
        let ch = (lo + if data & 0x04 != 0 { 3 } else { 0 }) as usize;
        if ch == 5 && self.dac_enabled {
            return;
        }
        let on = (data & 0xF0) != 0;
        if on && !self.fm_voice[ch].on {
            let sig = self.fm_signature(ch);
            let inst = self.fm_instrument(ch);
            let pitch = self.fm_pitch_now(ch);
            let intensity = self.fm_intensity_eighth_db(ch);
            self.fm_voice[ch] = ActiveVoiceState {
                on: true,
                sig,
                inst,
                initial_pitch: pitch,
                pitch,
                intensity_eighth_db: intensity,
            };
            self.events.push(AudioNoteEventV2 {
                signature: sig,
                instrument: inst,
                frame: self.frame,
                cycle,
                kind: NOTE_EVENT_V2_ON,
                chip: CHIP_FM,
                channel: ch as u8,
                pitch,
                initial_pitch: pitch,
                trusted: u8::from(self.fm_trusted[ch]),
                intensity_eighth_db: intensity,
                _pad: 0,
            });
        } else if !on && self.fm_voice[ch].on {
            let v = self.fm_voice[ch];
            self.fm_voice[ch].on = false;
            self.events.push(AudioNoteEventV2 {
                signature: v.sig,
                instrument: v.inst,
                frame: self.frame,
                cycle,
                kind: NOTE_EVENT_V2_OFF,
                chip: CHIP_FM,
                channel: ch as u8,
                pitch: v.pitch,
                initial_pitch: v.initial_pitch,
                trusted: u8::from(self.fm_trusted[ch]),
                intensity_eighth_db: v.intensity_eighth_db,
                _pad: 0,
            });
        }
    }

    fn fm_pitch_now(&self, ch: usize) -> u8 {
        let bank = if ch < 3 { 0 } else { 0x100 };
        let idx = ch % 3;
        let a4 = self.fm_regs[bank + 0xA4 + idx];
        let fnum = (u32::from(a4 & 0x07) << 8) | u32::from(self.fm_regs[bank + 0xA0 + idx]);
        if fnum == 0 {
            return NO_PITCH;
        }
        let block = (a4 >> 3) & 7;
        let clk = if self.pal { 7_600_489.0 } else { 7_670_453.0 };
        let freq = fnum as f64 * ((1u32 << block) as f64 / 2.0) * clk / (144.0 * 1_048_576.0);
        midi_from_hz(freq)
    }

    fn fm_intensity_eighth_db(&self, ch: usize) -> i16 {
        let bank = if ch < 3 { 0 } else { 0x100 };
        let idx = ch % 3;
        let algo = (self.fm_regs[bank + 0xB0 + idx] & 0x07) as usize;
        let mask = CARRIER_MASK[algo];
        let mut min_tl = 127u8;
        for (op, &off) in OP_REG_OFF.iter().enumerate() {
            if (mask & (1u8 << op)) != 0 {
                let tl = self.fm_regs[bank + 0x40 + off + idx] & 0x7F;
                min_tl = min_tl.min(tl);
            }
        }
        // YM2612 TL step is 0.75 dB = 6 * 0.125 dB.
        -i16::from(min_tl) * 6
    }

    fn fm_signature(&self, ch: usize) -> u64 {
        let bank = if ch < 3 { 0 } else { 0x100 };
        let idx = ch % 3;
        let mut h = mix(mix(FNV_SEED, CHIP_FM), ch as u8);
        let algo = (self.fm_regs[bank + 0xB0 + idx] & 0x07) as usize;
        let carriers = CARRIER_MASK[algo];
        for r in (0x30..=0x9F).step_by(4) {
            let off = r - (r & 0x0C);
            let is_carrier_tl = off == 0x40 && (carriers & (1u8 << ((r >> 2) & 3))) != 0;
            if !is_carrier_tl {
                h = mix(h, self.fm_regs[bank + r + idx]);
            }
        }
        h = mix(h, self.fm_regs[bank + 0xB0 + idx]);
        h = mix(h, self.fm_regs[bank + 0xA0 + idx]);
        mix(h, self.fm_regs[bank + 0xA4 + idx])
    }

    fn fm_instrument(&self, ch: usize) -> u64 {
        let bank = if ch < 3 { 0 } else { 0x100 };
        let idx = ch % 3;
        let mut h = mix(FNV_SEED, CHIP_FM);
        let algo = (self.fm_regs[bank + 0xB0 + idx] & 0x07) as usize;
        let carriers = CARRIER_MASK[algo];
        for r in (0x30..=0x9F).step_by(4) {
            let off = r - (r & 0x0C);
            let is_carrier_tl = off == 0x40 && (carriers & (1u8 << ((r >> 2) & 3))) != 0;
            if !is_carrier_tl {
                h = mix(h, self.fm_regs[bank + r + idx]);
            }
        }
        mix(h, self.fm_regs[bank + 0xB0 + idx])
    }

    fn apply_psg(&mut self, cycle: u32, data: u8) {
        if (data & 0x80) != 0 {
            let index = ((data >> 4) & 0x07) as usize;
            self.psg_latch = index as u8;
            let nib = data & 0x0F;
            if (index & 1) == 1 {
                let ch = index >> 1;
                self.psg_atten[ch] = nib;
                self.handle_psg_atten(cycle, ch, nib);
            } else if index == 6 {
                self.psg_freq[3] = u16::from(nib);
                self.mark_psg_trusted(cycle, 3);
            } else {
                let ch = index >> 1;
                self.psg_freq[ch] = (self.psg_freq[ch] & 0x3F0) | u16::from(nib);
                self.mark_psg_trusted(cycle, ch);
                self.maybe_emit_psg_change(cycle, ch);
            }
        } else {
            let index = self.psg_latch as usize;
            if (index & 1) == 0 && index <= 4 {
                let ch = index >> 1;
                self.psg_freq[ch] = (self.psg_freq[ch] & 0x00F) | (u16::from(data & 0x3F) << 4);
                self.mark_psg_trusted(cycle, ch);
                self.maybe_emit_psg_change(cycle, ch);
            }
        }
    }

    fn mark_psg_trusted(&mut self, cycle: u32, ch: usize) {
        self.psg_freq_seen[ch] = true;
        if !self.psg_trusted[ch] {
            self.psg_trusted[ch] = true;
            self.push_trust_change(cycle, CHIP_PSG, ch as u8, true);
        }
    }

    fn psg_pitch_now(&self, ch: usize) -> u8 {
        if ch >= 3 {
            return NO_PITCH;
        }
        let n = match self.psg_freq[ch] & 0x3FF {
            0 => 1024u32,
            v => u32::from(v),
        };
        let clk = if self.pal { 3_546_895.0 } else { 3_579_545.0 };
        midi_from_hz(clk / (32.0 * f64::from(n)))
    }

    fn psg_intensity_eighth_db(atten: u8) -> i16 {
        // SN76489 attenuation step is 2.0 dB = 16 * 0.125 dB.
        -i16::from(atten & 0x0F) * 16
    }

    fn handle_psg_atten(&mut self, cycle: u32, ch: usize, atten: u8) {
        let on = atten != 0x0F;
        let intensity = Self::psg_intensity_eighth_db(atten);
        if on && !self.psg_voice[ch].on {
            let pitch = self.psg_pitch_now(ch);
            let sig = mix(
                mix(
                    mix(mix(FNV_SEED, CHIP_PSG), ch as u8),
                    (self.psg_freq[ch] & 0xFF) as u8,
                ),
                (self.psg_freq[ch] >> 8) as u8,
            );
            let inst = mix(mix(FNV_SEED, CHIP_PSG), u8::from(ch == 3));
            self.psg_voice[ch] = ActiveVoiceState {
                on: true,
                sig,
                inst,
                initial_pitch: pitch,
                pitch,
                intensity_eighth_db: intensity,
            };
            self.events.push(AudioNoteEventV2 {
                signature: sig,
                instrument: inst,
                frame: self.frame,
                cycle,
                kind: NOTE_EVENT_V2_ON,
                chip: CHIP_PSG,
                channel: ch as u8,
                pitch,
                initial_pitch: pitch,
                trusted: u8::from(self.psg_trusted[ch]),
                intensity_eighth_db: intensity,
                _pad: 0,
            });
        } else if on && self.psg_voice[ch].on {
            self.maybe_emit_psg_change(cycle, ch);
        } else if !on && self.psg_voice[ch].on {
            let v = self.psg_voice[ch];
            self.psg_voice[ch].on = false;
            self.events.push(AudioNoteEventV2 {
                signature: v.sig,
                instrument: v.inst,
                frame: self.frame,
                cycle,
                kind: NOTE_EVENT_V2_OFF,
                chip: CHIP_PSG,
                channel: ch as u8,
                pitch: v.pitch,
                initial_pitch: v.initial_pitch,
                trusted: u8::from(self.psg_trusted[ch]),
                intensity_eighth_db: v.intensity_eighth_db,
                _pad: 0,
            });
        }
    }

    fn maybe_emit_psg_change(&mut self, cycle: u32, ch: usize) {
        if !self.psg_voice[ch].on {
            return;
        }
        let new_pitch = self.psg_pitch_now(ch);
        let new_intensity = Self::psg_intensity_eighth_db(self.psg_atten[ch]);
        let v = &mut self.psg_voice[ch];
        if new_pitch != v.pitch || new_intensity != v.intensity_eighth_db {
            v.pitch = new_pitch;
            v.intensity_eighth_db = new_intensity;
            self.events.push(AudioNoteEventV2 {
                signature: v.sig,
                instrument: v.inst,
                frame: self.frame,
                cycle,
                kind: NOTE_EVENT_V2_CHANGE,
                chip: CHIP_PSG,
                channel: ch as u8,
                pitch: new_pitch,
                initial_pitch: v.initial_pitch,
                trusted: u8::from(self.psg_trusted[ch]),
                intensity_eighth_db: new_intensity,
                _pad: 0,
            });
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn fm_w(cycle: u32, addr: u16, data: u8) -> AudioWrite {
        AudioWrite {
            cycle,
            addr,
            data,
            chip: CHIP_FM,
        }
    }

    fn psg_w(cycle: u32, data: u8) -> AudioWrite {
        AudioWrite {
            cycle,
            addr: 0,
            data,
            chip: CHIP_PSG,
        }
    }

    /// T-DET-1 & T-DET-2: note_on and note_off preserve intra-frame cycles and 0.125 dB intensity.
    #[test]
    fn t_det_1_and_2_note_on_off_cycle_and_eighth_db_intensity() {
        let mut d = NoteStreamDetectorV2::new();
        // FM ch0: algo 0, carrier op3 TL=4 (-3.0 dB = -24 eighth-dB), A4 (fnum=1083, block=4).
        d.process_frame(
            1,
            &[
                fm_w(100, 0xB0, 0x00),
                fm_w(110, 0x4C, 0x04),
                fm_w(120, 0xA4, 0x24),
                fm_w(130, 0xA0, 0x3B),
                fm_w(200, 0x28, 0xF0),
            ],
        );
        d.process_frame(3, &[fm_w(500, 0x28, 0x00)]);

        let note_ons: Vec<_> = d
            .events()
            .iter()
            .filter(|e| e.kind == NOTE_EVENT_V2_ON)
            .collect();
        let note_offs: Vec<_> = d
            .events()
            .iter()
            .filter(|e| e.kind == NOTE_EVENT_V2_OFF)
            .collect();
        assert_eq!(note_ons.len(), 1);
        assert_eq!(note_offs.len(), 1);
        assert_eq!(note_ons[0].cycle, 200);
        assert_eq!(note_ons[0].pitch, 69);
        assert_eq!(note_ons[0].intensity_eighth_db, -24);
        assert_eq!(note_offs[0].cycle, 500);
        assert_eq!(note_offs[0].frame, 3);
    }

    /// T-DET-3 & T-DET-4: note_change for intensity and pitch (vibrato/portamento) preserves initial_pitch.
    #[test]
    fn t_det_3_and_4_note_change_intensity_and_vibrato() {
        let mut d = NoteStreamDetectorV2::new();
        // PSG ch0: n=254 (A4 = 69), atten=0 (0 dB), then atten=2 (-4 dB = -32 eighth-dB),
        // then pitch bend to n=226 (B4 = 71).
        d.process_frame(
            0,
            &[
                psg_w(10, 0x80 | 0x0E),
                psg_w(20, 0x0F),
                psg_w(30, 0x90), // note_on at 0 dB, pitch 69
            ],
        );
        d.process_frame(1, &[psg_w(100, 0x92)]); // intensity change -> -32 eighth-dB
        d.process_frame(2, &[psg_w(200, 0x80 | 0x02), psg_w(210, 0x0E)]); // pitch change -> 71

        let changes: Vec<_> = d
            .events()
            .iter()
            .filter(|e| e.kind == NOTE_EVENT_V2_CHANGE)
            .collect();
        assert!(changes.len() >= 2);
        assert_eq!(changes[0].intensity_eighth_db, -32);
        assert_eq!(changes[0].initial_pitch, 69);
        let last = changes.last().unwrap();
        assert_eq!(last.pitch, 71);
        assert_eq!(last.initial_pitch, 69);
    }

    /// T-DET-5 & T-DET-6: channel untrusted until patch writes, or trusted immediately via seed.
    #[test]
    fn t_det_5_and_6_trust_change_and_chip_seeding() {
        let mut d = NoteStreamDetectorV2::new();
        // T-DET-5: key-on without patch writes -> trusted == 0.
        d.process_frame(0, &[fm_w(50, 0x28, 0xF0)]);
        let on_untrusted = d
            .events()
            .iter()
            .find(|e| e.kind == NOTE_EVENT_V2_ON)
            .unwrap();
        assert_eq!(on_untrusted.trusted, 0);

        // Patch write later emits trust_change(trusted=1).
        d.process_frame(1, &[fm_w(60, 0xB0, 0x02)]);
        assert!(
            d.events()
                .iter()
                .any(|e| e.kind == NOTE_EVENT_V2_TRUST_CHANGE && e.channel == 0 && e.trusted == 1)
        );

        // T-DET-6: seed_chip_settings makes channel trusted from frame 0.
        let mut seeded = NoteStreamDetectorV2::new();
        let mut snap = ChipSettingsSnapshot::default();
        snap.fm_regs[0xB0] = 0x04;
        snap.fm_regs[0xA4] = 0x24;
        snap.fm_regs[0xA0] = 0x3B;
        snap.fm_trusted_mask = 0x01;
        seeded.seed_chip_settings(&snap);
        seeded.process_frame(0, &[fm_w(100, 0x28, 0xF0)]);
        let on_seeded = seeded
            .events()
            .iter()
            .find(|e| e.kind == NOTE_EVENT_V2_ON)
            .unwrap();
        assert_eq!(on_seeded.trusted, 1);
        assert_eq!(on_seeded.pitch, 69);
    }

    #[test]
    fn dac_note_on_off_reset_clear_and_edge_cases() {
        assert_eq!(midi_from_hz(0.0), NO_PITCH);
        assert_eq!(midi_from_hz(-10.0), NO_PITCH);
        assert_eq!(midi_from_hz(1.0e9), NO_PITCH);

        let mut d = NoteStreamDetectorV2::default();
        d.set_pal(true);

        // Unknown chip write is ignored; 0x2B enables DAC + trust_change; 0x2A swing triggers ON.
        d.process_frame(
            0,
            &[
                AudioWrite {
                    cycle: 10,
                    addr: 0,
                    data: 0,
                    chip: 99,
                },
                fm_w(20, 0x2B, 0x80),
                fm_w(30, 0x2A, 0x40),
                fm_w(40, 0x2A, 0x60),
            ],
        );
        assert!(
            d.events()
                .iter()
                .any(|e| e.kind == NOTE_EVENT_V2_TRUST_CHANGE && e.channel == 5 && e.trusted == 1)
        );
        // Two samples do not identify a sound yet: it opens once it is over.
        assert!(d.events().iter().all(|e| e.kind != NOTE_EVENT_V2_ON));
        d.process_frame(1, &[]);
        assert!(
            d.events()
                .iter()
                .any(|e| e.kind == NOTE_EVENT_V2_ON && e.channel == 5 && e.pitch == NO_PITCH)
        );

        d.clear_events();
        assert!(d.events().is_empty());

        // 6 silent frames trigger DAC NOTE_EVENT_V2_OFF.
        for f in 2..=DAC_GAP_FRAMES {
            d.process_frame(f, &[]);
        }
        assert!(
            d.events()
                .iter()
                .any(|e| e.kind == NOTE_EVENT_V2_OFF && e.channel == 5)
        );

        d.reset();
        assert!(d.events().is_empty());
        assert!(d.pal);
    }

    /// Plays `samples` after `rest` idle ones, `per_frame` to a frame, and then
    /// silence. Returns the note-ons and note-offs.
    fn dac_notes(
        d: &mut NoteStreamDetectorV2,
        idle: u8,
        rest: usize,
        samples: &[u8],
        per_frame: usize,
    ) -> Vec<AudioNoteEventV2> {
        let mut stream = vec![idle; rest];
        stream.extend_from_slice(samples);
        d.clear_events();
        d.process_frame(0, &[fm_w(0, 0x2B, 0x80)]);
        let mut frame = 1;
        for chunk in stream.chunks(per_frame) {
            let writes: Vec<_> = (1..).zip(chunk).map(|(c, &b)| fm_w(c, 0x2A, b)).collect();
            d.process_frame(frame, &writes);
            frame += 1;
        }
        for _ in 0..DAC_GAP_FRAMES + 1 {
            d.process_frame(frame, &[]);
            frame += 1;
        }
        d.events()
            .iter()
            .filter(|e| e.kind == NOTE_EVENT_V2_ON || e.kind == NOTE_EVENT_V2_OFF)
            .copied()
            .collect()
    }

    fn sample(seed: u8) -> Vec<u8> {
        (0..400u32)
            .map(|i| (0x80 + ((i * 37 + u32::from(seed) * 11) % 97) as i32 - 48) as u8)
            .collect()
    }

    #[test]
    fn dac_signature_is_the_sample_wherever_the_frame_falls() {
        let (one, two) = (sample(1), sample(2));
        let mut d = NoteStreamDetectorV2::new();
        let signature = |d: &mut NoteStreamDetectorV2, s: &[u8], idle, rest| {
            let n = dac_notes(d, idle, rest, s, 130);
            assert_eq!(n.len(), 2, "one note, rest {rest} idle {idle:#x}");
            assert_eq!(
                (n[0].kind, n[1].kind),
                (NOTE_EVENT_V2_ON, NOTE_EVENT_V2_OFF)
            );
            assert_eq!(n[0].signature, n[1].signature);
            assert_eq!(n[0].instrument, n[0].signature);
            n[0].signature
        };
        let first = signature(&mut d, &one, 0x80, 0);
        let second = signature(&mut d, &two, 0x80, 0);
        assert_ne!(first, second, "two samples, two signatures");
        // The same detector goes on: what sounded before does not count, nor
        // where in the frame it starts, nor the level held meanwhile.
        for rest in 0..=260 {
            assert_eq!(signature(&mut d, &one, 0x80, rest), first);
            assert_eq!(signature(&mut d, &two, 0x80, rest), second);
        }
        for idle in [0x00, 0x7F, 0x81, 0xFF] {
            for rest in [200, 255, 259, 260] {
                assert_eq!(signature(&mut d, &one, idle, rest), first, "idle {idle:#x}");
            }
        }
    }

    #[test]
    fn dac_short_sounds_and_rest_levels() {
        let mut d = NoteStreamDetectorV2::new();
        // Shorter than the fingerprint: known by all it had.
        let short = dac_notes(&mut d, 0x80, 0, &[0x40, 0xC0, 0x50], 130);
        let other = dac_notes(&mut d, 0x80, 0, &[0x40, 0xC0, 0x51], 130);
        assert_eq!((short.len(), other.len()), (2, 2));
        assert_ne!(short[0].signature, other[0].signature);
        // A new level that is only held is not a sound, and leaves no mark.
        d.clear_events();
        for f in 0..4 {
            d.process_frame(f, &[fm_w(1, 0x2A, 0x20)]);
        }
        assert!(d.events().is_empty());
        let again = dac_notes(&mut d, 0x20, 130, &[0x40, 0xC0, 0x50], 130);
        assert_eq!(again[0].signature, short[0].signature);
    }
}
