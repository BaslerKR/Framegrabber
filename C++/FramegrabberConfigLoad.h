#pragma once

namespace FramegrabberDetail
{

/**
 * @brief Decides whether an `Fg_loadConfig` call confirmed its effect.
 *
 * The SDK success return and its no-error last-error code are both 0.
 * `Fg_loadConfig` can return success while the SDK recorded a fault for
 * the call on the calling thread's NULL last-error channel (on SDK
 * 5.11.10 it logs `FG_INVALID_CONFIGFILE` and applies nothing); such a
 * split result never confirms the load.
 */
inline bool configLoadConfirmed(const int sdkResult, const int lastErrorAfterCall)
{
    return sdkResult == 0 && lastErrorAfterCall == 0;
}

/** @brief SDK error detail to report for a load: the return code, or the sampled channel on a split result. */
inline int configLoadErrorDetail(const int sdkResult, const int lastErrorAfterCall)
{
    return sdkResult != 0 ? sdkResult : lastErrorAfterCall;
}

} // namespace FramegrabberDetail
