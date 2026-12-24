// SPDX-License-Identifier: BSD-2-Clause-Patent
#include <cassert>
#include "../package/Opd2515Buttons.h"

int main() {
    using namespace opd2515;
    assert(isPon(0x80000013, 0) && !isPon(0x13, 1) && !isPon(0x113, 0));
    Buttons b;
    assert(!b.sample(0x80) && !b.sample(0x80) && !b.sample(0));
    assert(!b.sample(0x80) && !b.sample(0) && !b.sample(0));
    assert(!b.sample(0x80) && b.sample(0x80) && b.held == 1);
    assert(!b.sample(0x80));
    assert(!b.sample(0xc0) && b.sample(0xc0) && b.held == 3);
    assert(!b.sample(0x40) && b.sample(0x40) && b.held == 2);
    assert(!b.sample(0x3f) && b.sample(0) && !b.held);
}
