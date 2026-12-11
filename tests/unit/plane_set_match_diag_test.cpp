#include "session/plane_set_match.h"

#include <array>
#include <cstdio>
#include <vector>

namespace {

int failures = 0;

void check(bool condition, const char *message) {
    if (!condition) {
        ++failures;
    }
    std::printf("[%s] %s\n", condition ? "PASS" : "FAIL", message);
}

} // namespace

int main() {
    using ayther::AytherSession;
    using ayther::PlaneCellHit;
    using ayther::session::PlaneSetMatcher;
    using ayther::session::PlaneSetMemberStatus;

    // 4-member synthetic Drawing:
    // (0,0) -> Matched (anchor)
    // (1,0) -> DifferentContent (hash mismatch)
    // (0,1) -> Occupied (consumed by higher rank)
    // (-1,0) -> NotVisible (offscreen left)
    const std::array<AytherSession::PlaneSetMember, 4> members{{
        {100, 0, 0},
        {200, 1, 0},
        {300, 0, 1},
        {400, -1, 0},
    }};

    std::array<PlaneCellHit, 3> cells{};
    cells[0].hash = 100;
    cells[0].screen_x = 0;
    cells[0].screen_y = 0;
    cells[0].plane = 0;

    cells[1].hash = 999; // wrong content
    cells[1].screen_x = 8;
    cells[1].screen_y = 0;
    cells[1].plane = 0;

    cells[2].hash = 300;
    cells[2].screen_x = 0;
    cells[2].screen_y = 8;
    cells[2].plane = 0;

    const std::array<std::uint8_t, 3> consumed{0, 0, 1};
    const PlaneSetMatcher matcher{cells, 320, 224};

    std::vector<std::uint32_t> matched_cells;
    check(!matcher.match(members, 0, 0, consumed, matched_cells).has_value(),
          "match() rejects incomplete synthetic Drawing");

    const auto diag = matcher.diagnose(members, 0, 0, consumed);
    check(!diag.occurrence.has_value(), "diagnose() agrees Drawing did not match");
    check(diag.members.size() == 4, "diagnose() evaluates all 4 members without early exit");
    check(diag.visible_count == 3 && diag.matched_count == 1,
          "diagnose() reports 1 matched of 3 visible members");
    check(diag.members[0].status == PlaneSetMemberStatus::Matched,
          "member 0 is Matched");
    check(diag.members[1].status == PlaneSetMemberStatus::DifferentContent &&
              diag.members[1].expected_hash == 200 &&
              diag.members[1].actual_hash == 999,
          "member 1 is DifferentContent with expected and actual hashes");
    check(diag.members[2].status == PlaneSetMemberStatus::Occupied,
          "member 2 is Occupied");
    check(diag.members[3].status == PlaneSetMemberStatus::NotVisible,
          "member 3 is NotVisible");

    return failures == 0 ? 0 : 1;
}
