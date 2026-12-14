#include "FramegrabberConfigLoad.h"

#include <iostream>

namespace
{

int failures = 0;

void expect(const bool condition, const char* message)
{
    if (!condition)
    {
        std::cerr << "FAIL: " << message << '\n';
        ++failures;
    }
}

} // namespace

int main()
{
    using FramegrabberDetail::confirmConfigLoad;

    // Supported success control: FG_OK return with a clean channel confirms.
    {
        const auto result = confirmConfigLoad(0, 0, 0);
        expect(result.confirmed, "FG_OK with clean channel confirms");
        expect(!result.preExistingChannelValue, "clean channel is not pre-existing");
        expect(result.detailCode == 0, "confirmed load reports no detail error");
    }

    // Split result: FG_OK return with a genuine operation fault recorded on
    // a clean channel must never confirm (the SDK 5.11.10 false-success shape).
    {
        const auto result = confirmConfigLoad(0, 0, -5000);
        expect(!result.confirmed, "FG_OK with FG_INVALID_CONFIGFILE does not confirm");
        expect(!result.preExistingChannelValue, "clean baseline reports a split fault");
        expect(result.detailCode == -5000, "split result reports the channel fault");
    }
    {
        const auto result = confirmConfigLoad(0, 0, -101);
        expect(!result.confirmed, "FG_OK with file-not-found channel does not confirm");
        expect(!result.preExistingChannelValue, "clean baseline reports -101 as split fault");
        expect(result.detailCode == -101, "split missing-file result reports -101");
    }

    // A non-zero channel value already present before the call makes an
    // FG_OK result unconfirmed without blaming the current call for the
    // pre-existing value. If the channel changed during the call, the new
    // value is attributed as a split fault instead.
    {
        const auto result = confirmConfigLoad(0, -5000, -5000);
        expect(!result.confirmed, "FG_OK with pre-existing channel value does not confirm");
        expect(result.preExistingChannelValue, "unchanged channel value is pre-existing");
        expect(result.detailCode == -5000, "pre-existing result keeps its channel code");
    }
    {
        const auto result = confirmConfigLoad(0, -5000, -101);
        expect(!result.confirmed, "FG_OK with changed channel fault does not confirm");
        expect(!result.preExistingChannelValue, "changed channel value is a split fault");
        expect(result.detailCode == -101, "changed channel fault reports the new code");
    }
    {
        const auto result = confirmConfigLoad(0, -5000, 0);
        expect(result.confirmed, "FG_OK with clean channel after the call confirms");
        expect(!result.preExistingChannelValue, "cleared channel is not pre-existing");
        expect(result.detailCode == 0, "cleared channel reports no detail error");
    }

    // A failing return never confirms, whatever the channel holds, and its
    // own code remains the reported detail.
    {
        const auto result = confirmConfigLoad(-5000, 0, 0);
        expect(!result.confirmed, "failing return does not confirm");
        expect(!result.preExistingChannelValue, "failing return excludes pre-existing blame");
        expect(result.detailCode == -5000, "failing return reports its own code");
    }
    {
        const auto result = confirmConfigLoad(-5000, -5000, -5000);
        expect(!result.confirmed, "failing return with same channel does not confirm");
        expect(!result.preExistingChannelValue, "failing return keeps its own classification");
        expect(result.detailCode == -5000, "failing return with same channel reports its code");
    }
    {
        const auto result = confirmConfigLoad(-2076, 0, -101);
        expect(!result.confirmed, "failing return with channel fault does not confirm");
        expect(!result.preExistingChannelValue, "failing return ignores channel change");
        expect(result.detailCode == -2076, "failing return dominates the detail");
    }

    if (failures == 0)
        std::cout << "Config load confirmation tests passed.\n";
    return failures;
}
