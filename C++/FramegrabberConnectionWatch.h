#pragma once

#include <chrono>
#include <functional>
#include <utility>

namespace FramegrabberDetail
{

/**
 * @brief Watches for hardware that went away while a capture waits for images.
 *
 * A missing image alone means nothing: a camera that waits for a trigger is silent. Only the
 * board and the camera can say that they are gone. Both are asked, without writing anything,
 * while no image arrives, and are reported lost after kMisses questions in a row without an
 * answer. A question that is not answered at the start of the capture, when both are known
 * to be there, does not work with this hardware and is never asked again.
 */
class ConnectionWatch
{
public:
    enum class State { Connected, CameraLost, BoardLost };
    using Clock = std::chrono::steady_clock;
    static constexpr std::chrono::seconds kInterval{2};
    static constexpr int kMisses = 3;

    ConnectionWatch(std::function<bool()> boardAnswers, std::function<bool()> cameraAnswers,
                    const Clock::time_point now)
        : _boardAnswers(std::move(boardAnswers))
        , _cameraAnswers(std::move(cameraAnswers))
        , _askedAt(now)
    {
        if (!_boardAnswers()) _boardAnswers = nullptr;
        if (!_cameraAnswers()) _cameraAnswers = nullptr;
    }

    void frameArrived(const Clock::time_point now) noexcept
    {
        _askedAt = now;
        _boardMisses = 0;
        _cameraMisses = 0;
    }

    /** @brief Asks the hardware when a wait without an image has gone on long enough. */
    [[nodiscard]] State waitedWithoutFrame(const Clock::time_point now)
    {
        if (now - _askedAt < kInterval) return State::Connected;
        _askedAt = now;
        if (_boardAnswers && !_boardAnswers())
        {
            // The camera cannot be reached through a board that does not answer.
            return ++_boardMisses < kMisses ? State::Connected : State::BoardLost;
        }
        _boardMisses = 0;
        if (_cameraAnswers && !_cameraAnswers())
        {
            return ++_cameraMisses < kMisses ? State::Connected : State::CameraLost;
        }
        _cameraMisses = 0;
        return State::Connected;
    }

    /** @brief Whether the board is gone now, for an acquisition that already ended with an error. */
    [[nodiscard]] bool boardGone() const { return _boardAnswers && !_boardAnswers(); }

private:
    std::function<bool()> _boardAnswers;
    std::function<bool()> _cameraAnswers;
    Clock::time_point _askedAt;
    int _boardMisses = 0;
    int _cameraMisses = 0;
};

} // namespace FramegrabberDetail
