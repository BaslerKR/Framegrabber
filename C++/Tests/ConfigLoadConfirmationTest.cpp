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
    using FramegrabberDetail::configLoadConfirmed;
    using FramegrabberDetail::configLoadErrorDetail;

    // Supported success control: FG_OK return with a clean channel confirms.
    expect(configLoadConfirmed(0, 0), "FG_OK with clean channel confirms");
    expect(configLoadErrorDetail(0, 0) == 0, "confirmed load reports no detail error");

    // Split result: FG_OK return with a genuine operation fault recorded on
    // the channel must never confirm (the SDK 5.11.10 false-success shape).
    expect(!configLoadConfirmed(0, -5000), "FG_OK with FG_INVALID_CONFIGFILE does not confirm");
    expect(configLoadErrorDetail(0, -5000) == -5000, "split result reports the channel fault");
    expect(!configLoadConfirmed(0, -101), "FG_OK with file-not-found channel does not confirm");
    expect(configLoadErrorDetail(0, -101) == -101, "split missing-file result reports -101");

    // A failing return never confirms, whatever the channel holds, and its
    // own code remains the reported detail.
    expect(!configLoadConfirmed(-5000, 0), "failing return does not confirm");
    expect(configLoadErrorDetail(-5000, 0) == -5000, "failing return reports its own code");
    expect(!configLoadConfirmed(-2076, -101), "failing return with channel fault does not confirm");
    expect(configLoadErrorDetail(-2076, -101) == -2076, "failing return dominates the detail");

    if (failures == 0)
        std::cout << "Config load confirmation tests passed.\n";
    return failures;
}
