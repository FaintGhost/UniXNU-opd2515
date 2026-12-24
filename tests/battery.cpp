// SPDX-License-Identifier: BSD-2-Clause-Patent
#include <cassert>
#include <initializer_list>
#include "../package/Opd2515BatteryPoll.h"

using Poll = opd2515::BatteryPoll;
using Result = Poll::Result;

static void exercise(int capacity, int current, int expected) {
    Poll p;
    Poll::Request q;
    const int values[] = {2, 1, capacity, 3915000, current, 3300, 0};
    const unsigned props[] = {0, 2, 4, 7, 9, 12, 0};
    for (unsigned i = 0; i < Poll::count; ++i) {
        assert(p.request(q) && !p.request(q));
        assert(q.owner == 0x800a && q.type == 1 && !q.battery && !q.value);
        assert(q.op == (i == 6 ? 0x32u : 0x30u) && q.property == props[i]);
        Poll::Reply r = {q.owner, q.type, q.op, q.property, values[i], 0};
        assert(p.receive(&r, sizeof(r)-1) == Result::Ignore);
        for (auto field : {&r.owner, &r.type, &r.op, &r.property}) {
            ++*field;
            assert(p.receive(&r, sizeof(r)) == Result::Ignore);
            --*field;
        }
        const Result status = p.receive(&r, sizeof(r));
        assert(status == (i < 6 ? Result::Next : expected < 0 ? Result::Failed : Result::Complete));
        assert(p.receive(&r, sizeof(r)) == Result::Ignore);
    }
    assert(!p.request(q));
    if (expected >= 0) {
        assert(p.percent() == expected && p.millivolts() == 3915);
        assert(p.milliamps() == -(current / 1000));
    }
}

int main() {
    exercise(5239, 109000, 52);
    exercise(50, -890000, 1);
    exercise(100, 0, 1);
    exercise(10000, 0, 100);
    exercise(-1, 0, -1);
    exercise(10001, 0, -1);
    Poll p;
    Poll::Request q;
    assert(p.request(q));
    Poll::Reply error = {q.owner, q.type, q.op, q.property, 0, -1};
    assert(p.receive(&error, sizeof(error)) == Result::Failed && !p.request(q));
}
