#include "recorded_observation.h"

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <sstream>

namespace ayther::session {

namespace {

constexpr char kMagic[4] = {'A', 'Y', 'O', 'B'};

void write_u8(std::vector<std::uint8_t> &out, std::uint8_t v) {
    out.push_back(v);
}

void write_u16(std::vector<std::uint8_t> &out, std::uint16_t v) {
    out.push_back(static_cast<std::uint8_t>(v & 0xFF));
    out.push_back(static_cast<std::uint8_t>((v >> 8) & 0xFF));
}

void write_u32(std::vector<std::uint8_t> &out, std::uint32_t v) {
    for (int i = 0; i < 4; ++i) {
        out.push_back(static_cast<std::uint8_t>((v >> (i * 8)) & 0xFF));
    }
}

void write_i32(std::vector<std::uint8_t> &out, std::int32_t v) {
    write_u32(out, static_cast<std::uint32_t>(v));
}

void write_u64(std::vector<std::uint8_t> &out, std::uint64_t v) {
    for (int i = 0; i < 8; ++i) {
        out.push_back(static_cast<std::uint8_t>((v >> (i * 8)) & 0xFF));
    }
}

void write_blob(std::vector<std::uint8_t> &out, std::span<const std::uint8_t> blob) {
    write_u32(out, static_cast<std::uint32_t>(blob.size()));
    out.insert(out.end(), blob.begin(), blob.end());
}

class Reader {
  public:
    explicit Reader(std::span<const std::uint8_t> bytes) : bytes_(bytes) {}

    bool read_u8(std::uint8_t &out) {
        if (pos_ + 1 > bytes_.size()) {
            return false;
        }
        out = bytes_[pos_++];
        return true;
    }

    bool read_u16(std::uint16_t &out) {
        if (pos_ + 2 > bytes_.size()) {
            return false;
        }
        out = static_cast<std::uint16_t>(bytes_[pos_]) |
              (static_cast<std::uint16_t>(bytes_[pos_ + 1]) << 8);
        pos_ += 2;
        return true;
    }

    bool read_u32(std::uint32_t &out) {
        if (pos_ + 4 > bytes_.size()) {
            return false;
        }
        out = 0;
        for (int i = 0; i < 4; ++i) {
            out |= static_cast<std::uint32_t>(bytes_[pos_ + i]) << (i * 8);
        }
        pos_ += 4;
        return true;
    }

    bool read_i32(std::int32_t &out) {
        std::uint32_t u = 0;
        if (!read_u32(u)) {
            return false;
        }
        out = static_cast<std::int32_t>(u);
        return true;
    }

    bool read_u64(std::uint64_t &out) {
        if (pos_ + 8 > bytes_.size()) {
            return false;
        }
        out = 0;
        for (int i = 0; i < 8; ++i) {
            out |= static_cast<std::uint64_t>(bytes_[pos_ + i]) << (i * 8);
        }
        pos_ += 8;
        return true;
    }

    bool read_blob(std::vector<std::uint8_t> &out) {
        std::uint32_t len = 0;
        if (!read_u32(len) || pos_ + len > bytes_.size()) {
            return false;
        }
        out.assign(bytes_.begin() + static_cast<std::ptrdiff_t>(pos_),
                   bytes_.begin() + static_cast<std::ptrdiff_t>(pos_ + len));
        pos_ += len;
        return true;
    }

    bool check_magic() {
        if (pos_ + 4 > bytes_.size()) {
            return false;
        }
        for (int i = 0; i < 4; ++i) {
            if (static_cast<char>(bytes_[pos_ + i]) != kMagic[i]) {
                return false;
            }
        }
        pos_ += 4;
        return true;
    }

    [[nodiscard]] bool at_end() const noexcept { return pos_ == bytes_.size(); }

  private:
    std::span<const std::uint8_t> bytes_;
    std::size_t pos_ = 0;
};

} // namespace

std::vector<std::uint8_t>
serialize_recorded_observations(const RecordedObservationFile &file) {
    std::vector<std::uint8_t> out;
    out.insert(out.end(), std::begin(kMagic), std::end(kMagic));
    write_u32(out, file.format_version);
    write_u32(out, static_cast<std::uint32_t>(file.frames.size()));

    for (const auto &frame : file.frames) {
        write_u32(out, frame.frame_index);
        write_u8(out, frame.video_mode);
        write_u8(out, frame.has_sprite_outcome ? 1U : 0U);
        write_u16(out, 0U);

        write_blob(out, frame.vram);
        write_blob(out, frame.cram);
        write_blob(out, frame.vsram);
        write_blob(out, frame.vdp_regs);
        write_blob(out, frame.parsed_sprites);
        if (frame.has_sprite_outcome) {
            write_blob(out, frame.sprite_outcome);
        } else {
            write_u32(out, 0U);
        }

        write_u32(out, static_cast<std::uint32_t>(frame.recognition.elements.size()));
        for (const auto &el : frame.recognition.elements) {
            write_u64(out, el.element_id);
            write_u8(out, el.kind);
            write_u8(out, el.rank);
            write_u8(out, el.plane);
            write_u8(out, el.variant_flags);
            write_i32(out, el.screen_x);
            write_i32(out, el.screen_y);
            write_i32(out, el.plane_x);
            write_i32(out, el.plane_y);
            write_u32(out, el.variant_id);
            write_u32(out, static_cast<std::uint32_t>(el.claimed_members.size()));
            for (const std::uint32_t member : el.claimed_members) {
                write_u32(out, member);
            }
        }
    }
    return out;
}

RecordedObservationIoResult
deserialize_recorded_observations(std::span<const std::uint8_t> bytes,
                                  RecordedObservationFile &out) {
    Reader r(bytes);
    if (!r.check_magic()) {
        return {false, "Invalid recorded observation magic"};
    }

    std::uint32_t version = 0;
    if (!r.read_u32(version)) {
        return {false, "Truncated recorded observation header"};
    }
    if (version == 0 || version > RecordedObservationFile::kCurrentFormatVersion) {
        return {false, "Unsupported recorded observation format version: " +
                           std::to_string(version)};
    }

    std::uint32_t frame_count = 0;
    if (!r.read_u32(frame_count)) {
        return {false, "Truncated recorded observation frame count"};
    }

    RecordedObservationFile parsed;
    parsed.format_version = version;
    parsed.frames.reserve(frame_count);

    for (std::uint32_t f = 0; f < frame_count; ++f) {
        RecordedFrameObservation frame;
        std::uint8_t has_outcome = 0;
        std::uint16_t reserved = 0;
        if (!r.read_u32(frame.frame_index) || !r.read_u8(frame.video_mode) ||
            !r.read_u8(has_outcome) || !r.read_u16(reserved)) {
            return {false, "Truncated frame header"};
        }
        frame.has_sprite_outcome = (has_outcome != 0);

        if (!r.read_blob(frame.vram) || !r.read_blob(frame.cram) ||
            !r.read_blob(frame.vsram) || !r.read_blob(frame.vdp_regs) ||
            !r.read_blob(frame.parsed_sprites) || !r.read_blob(frame.sprite_outcome)) {
            return {false, "Truncated frame observation payload"};
        }

        std::uint32_t elem_count = 0;
        if (!r.read_u32(elem_count)) {
            return {false, "Truncated recognition element count"};
        }
        frame.recognition.elements.reserve(elem_count);
        for (std::uint32_t e = 0; e < elem_count; ++e) {
            RecordedRecognizedElement el;
            std::uint32_t claimed_count = 0;
            if (!r.read_u64(el.element_id) || !r.read_u8(el.kind) ||
                !r.read_u8(el.rank) || !r.read_u8(el.plane) ||
                !r.read_u8(el.variant_flags) || !r.read_i32(el.screen_x) ||
                !r.read_i32(el.screen_y) || !r.read_i32(el.plane_x) ||
                !r.read_i32(el.plane_y) || !r.read_u32(el.variant_id) ||
                !r.read_u32(claimed_count)) {
                return {false, "Truncated recognized element"};
            }
            el.claimed_members.reserve(claimed_count);
            for (std::uint32_t m = 0; m < claimed_count; ++m) {
                std::uint32_t member = 0;
                if (!r.read_u32(member)) {
                    return {false, "Truncated claimed member list"};
                }
                el.claimed_members.push_back(member);
            }
            frame.recognition.elements.push_back(std::move(el));
        }

        parsed.frames.push_back(std::move(frame));
    }

    if (!r.at_end()) {
        return {false, "Unexpected trailing bytes in recorded observation"};
    }

    out = std::move(parsed);
    return {true, {}};
}

RecordedObservationIoResult
write_recorded_observations(const std::string &path,
                            const RecordedObservationFile &file) {
    const auto bytes = serialize_recorded_observations(file);
    const std::filesystem::path target(path);
    const std::filesystem::path tmp(path + ".tmp");

    {
        std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
        if (!out.good()) {
            return {false, "Failed to open temporary file for writing: " + tmp.string()};
        }
        out.write(reinterpret_cast<const char *>(bytes.data()),
                  static_cast<std::streamsize>(bytes.size()));
        out.flush();
        if (!out.good()) {
            return {false, "Failed while writing recorded observations: " + tmp.string()};
        }
    }

    std::error_code ec;
    std::filesystem::rename(tmp, target, ec);
    if (ec) {
        std::filesystem::remove(tmp, ec);
        return {false, "Failed to atomically replace recorded observations file: " + path};
    }
    return {true, {}};
}

RecordedObservationIoResult
read_recorded_observations(const std::string &path,
                           RecordedObservationFile &out) {
    std::ifstream in(path, std::ios::binary);
    if (!in.good()) {
        return {false, "Failed to open recorded observation file: " + path};
    }
    std::vector<std::uint8_t> bytes((std::istreambuf_iterator<char>(in)),
                                    std::istreambuf_iterator<char>());
    return deserialize_recorded_observations(bytes, out);
}

std::vector<std::string>
diff_recognition(const RecordedRecognition &expected,
                 const RecordedRecognition &actual) {
    std::vector<std::string> diffs;
    if (expected.elements.size() != actual.elements.size()) {
        std::ostringstream os;
        os << "element count mismatch: expected " << expected.elements.size()
           << ", actual " << actual.elements.size();
        diffs.push_back(os.str());
        return diffs;
    }

    for (std::size_t i = 0; i < expected.elements.size(); ++i) {
        const auto &a = expected.elements[i];
        const auto &b = actual.elements[i];
        if (a.element_id != b.element_id) {
            std::ostringstream os;
            os << "element[" << i << "] id mismatch: expected " << a.element_id
               << ", actual " << b.element_id;
            diffs.push_back(os.str());
        }
        if (a.screen_x != b.screen_x || a.screen_y != b.screen_y ||
            a.plane_x != b.plane_x || a.plane_y != b.plane_y || a.plane != b.plane) {
            std::ostringstream os;
            os << "element[" << i << "] position mismatch";
            diffs.push_back(os.str());
        }
        if (a.variant_id != b.variant_id || a.variant_flags != b.variant_flags) {
            std::ostringstream os;
            os << "element[" << i << "] variant mismatch";
            diffs.push_back(os.str());
        }
        if (a.claimed_members != b.claimed_members) {
            std::ostringstream os;
            os << "element[" << i << "] claimed members mismatch (expected "
               << a.claimed_members.size() << ", actual "
               << b.claimed_members.size() << ")";
            diffs.push_back(os.str());
        }
    }
    return diffs;
}

RecordedObservationFile make_synthetic_recorded_observation_sample() {
    RecordedObservationFile file;
    file.format_version = RecordedObservationFile::kCurrentFormatVersion;

    for (std::uint32_t f = 0; f < 3; ++f) {
        RecordedFrameObservation frame;
        frame.frame_index = f;
        frame.video_mode = 1; // H40
        frame.has_sprite_outcome = (f % 2 == 0);
        frame.vram.assign(256, static_cast<std::uint8_t>(0x10 + f));
        frame.cram.assign(128, static_cast<std::uint8_t>(0x20 + f));
        frame.vsram.assign(80, static_cast<std::uint8_t>(0x00));
        frame.vdp_regs.assign(24, static_cast<std::uint8_t>(0x00));
        frame.vdp_regs[0x0C] = 0x81; // H40
        frame.parsed_sprites.assign(20, static_cast<std::uint8_t>(0x01 + f));
        if (frame.has_sprite_outcome) {
            frame.sprite_outcome.assign(80, static_cast<std::uint8_t>(0x03));
        }

        RecordedRecognizedElement el;
        el.element_id = 1001 + f;
        el.kind = 2; // Drawing
        el.rank = 2;
        el.plane = 0;
        el.screen_x = 64;
        el.screen_y = 40;
        el.plane_x = 8;
        el.plane_y = 5;
        el.claimed_members = {0, 1, 2, 3};
        frame.recognition.elements.push_back(std::move(el));

        file.frames.push_back(std::move(frame));
    }
    return file;
}

} // namespace ayther::session
