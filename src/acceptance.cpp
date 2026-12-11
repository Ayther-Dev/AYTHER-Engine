// Installed C++ API of the acceptance reference (spec 014, IR-7.04): a value
// type over the core's C ABI, which owns the format and its validation.

#include <ayther/ayther_core_ffi.h>
#include <ayther/engine/acceptance.hpp>

#include <memory>

namespace ayther::engine {
namespace {

struct HandleDeleter {
  void operator()(AytherAcceptanceReference *h) const noexcept {
    ayther_acceptance_free(h);
  }
};
using Handle = std::unique_ptr<AytherAcceptanceReference, HandleDeleter>;

std::string copy(const char *s) { return s ? std::string(s) : std::string(); }

std::string utf8_path(const std::filesystem::path &path) {
  const std::u8string u8 = path.u8string();
  return std::string(u8.begin(), u8.end());
}

Error error_of(const AytherAcceptanceReference *h) {
  const std::string code = copy(ayther_acceptance_error_code(h));
  const ErrorCode kind =
      code == "reference.io" ? ErrorCode::Io : ErrorCode::BadFormat;
  return Error{kind, code + ": " + copy(ayther_acceptance_error_message(h))};
}

} // namespace

Result<AcceptanceReference>
read_acceptance_reference(const std::filesystem::path &path) {
  const std::string p = utf8_path(path);
  const Handle h{ayther_acceptance_read(p.c_str())};
  if (!h) {
    return Error{ErrorCode::Internal,
                 "acceptance reference handle allocation failed"};
  }
  if (ayther_acceptance_error_code(h.get()) != nullptr) {
    return error_of(h.get());
  }
  AcceptanceReference r;
  r.take_id = copy(ayther_acceptance_take_id(h.get()));
  r.take = copy(ayther_acceptance_take(h.get()));
  r.provider = copy(ayther_acceptance_provider(h.get()));
  const std::uint32_t elements = ayther_acceptance_element_count(h.get());
  r.elements.reserve(elements);
  for (std::uint32_t i = 0; i < elements; ++i) {
    AcceptanceElement e;
    std::uint32_t intervals = 0;
    (void)ayther_acceptance_element(h.get(), i, &e.id, &intervals);
    e.name = copy(ayther_acceptance_element_name(h.get(), i));
    e.intervals.resize(intervals);
    for (std::uint32_t k = 0; k < intervals; ++k) {
      (void)ayther_acceptance_element_interval(
          h.get(), i, k, &e.intervals[k].first, &e.intervals[k].second);
    }
    r.elements.push_back(std::move(e));
  }
  const std::uint32_t doubtful = ayther_acceptance_doubtful_count(h.get());
  r.doubtful.resize(doubtful);
  for (std::uint32_t i = 0; i < doubtful; ++i) {
    (void)ayther_acceptance_doubtful(h.get(), i, &r.doubtful[i].first,
                                     &r.doubtful[i].last);
    r.doubtful[i].note = copy(ayther_acceptance_doubtful_note(h.get(), i));
  }
  const std::uint32_t accepted = ayther_acceptance_accepted_count(h.get());
  r.accepted.resize(accepted);
  for (std::uint32_t i = 0; i < accepted; ++i) {
    AcceptanceAccepted &a = r.accepted[i];
    std::uint32_t kind = AYTHER_ACCEPTANCE_MISSING;
    (void)ayther_acceptance_accepted(h.get(), i, &a.element, &a.first, &a.last,
                                     &kind);
    a.kind = kind == AYTHER_ACCEPTANCE_EXTRA
                 ? AcceptanceDiscrepancyKind::extra
                 : AcceptanceDiscrepancyKind::missing;
    a.reason = copy(ayther_acceptance_accepted_reason(h.get(), i));
  }
  return r;
}

Result<void> write_acceptance_reference(const std::filesystem::path &path,
                                        const AcceptanceReference &reference) {
  const Handle h{ayther_acceptance_new()};
  if (!h) {
    return Result<void>::fail(ErrorCode::Internal,
                              "acceptance reference handle allocation failed");
  }
  ayther_acceptance_set_take(h.get(), reference.take_id.c_str(),
                             reference.take.c_str());
  for (const AcceptanceElement &e : reference.elements) {
    const std::uint32_t i =
        ayther_acceptance_add_element(h.get(), e.id, e.name.c_str());
    for (const auto &[first, last] : e.intervals) {
      (void)ayther_acceptance_add_interval(h.get(), i, first, last);
    }
  }
  for (const AcceptanceDoubtful &d : reference.doubtful) {
    ayther_acceptance_add_doubtful(h.get(), d.first, d.last, d.note.c_str());
  }
  for (const AcceptanceAccepted &a : reference.accepted) {
    const std::uint32_t kind = a.kind == AcceptanceDiscrepancyKind::extra
                                   ? AYTHER_ACCEPTANCE_EXTRA
                                   : AYTHER_ACCEPTANCE_MISSING;
    (void)ayther_acceptance_add_accepted(h.get(), a.element, a.first, a.last,
                                         kind, a.reason.c_str());
  }
  if (reference.provider != "tessera") {
    return Result<void>::fail(ErrorCode::BadFormat,
                              "reference.provider: provider '" +
                                  reference.provider +
                                  "' is not 'tessera' (R-21)");
  }
  const std::string p = utf8_path(path);
  if (!ayther_acceptance_write(h.get(), p.c_str())) {
    return error_of(h.get());
  }
  return {};
}

} // namespace ayther::engine
