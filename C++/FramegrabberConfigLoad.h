#pragma once

namespace FramegrabberDetail
{

/**
 * @brief Result of confirming one `Fg_loadConfig` call at its call boundary.
 *
 * The SDK success return and its no-error last-error code are both 0.
 * `Fg_loadConfig` can return success while the SDK recorded a fault for
 * the call on the calling thread's NULL last-error channel (on SDK
 * 5.11.10 it logs `FG_INVALID_CONFIGFILE` and applies nothing); such a
 * split result never confirms the load. The channel can also still hold
 * a thread-local value from an earlier call before `Fg_loadConfig` runs.
 * When that same non-zero value remains after an `FG_OK` return, the call
 * cannot be attributed the fault, so the result reports a pre-existing
 * channel value separately from a split result and never confirms.
 */
struct ConfigLoadConfirmation
{
    bool confirmed = false;
    bool preExistingChannelValue = false;
    int detailCode = 0;
};

/** @brief Classifies one `Fg_loadConfig` call from its return and channel samples around the call. */
inline ConfigLoadConfirmation confirmConfigLoad(const int sdkResult,
                                                const int lastErrorBeforeCall,
                                                const int lastErrorAfterCall)
{
    ConfigLoadConfirmation confirmation;
    if (sdkResult != 0)
    {
        confirmation.detailCode = sdkResult;
        return confirmation;
    }
    if (lastErrorAfterCall == 0)
    {
        confirmation.confirmed = true;
        return confirmation;
    }
    confirmation.detailCode = lastErrorAfterCall;
    confirmation.preExistingChannelValue =
        lastErrorBeforeCall != 0 && lastErrorBeforeCall == lastErrorAfterCall;
    return confirmation;
}

} // namespace FramegrabberDetail
