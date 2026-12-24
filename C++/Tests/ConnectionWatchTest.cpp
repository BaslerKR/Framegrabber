// The connection check of a waiting capture, against stand-ins for the board and the camera.
#include "FramegrabberConnectionWatch.h"

#include <chrono>
#include <cstdio>

namespace
{
using Watch = FramegrabberDetail::ConnectionWatch;
using State = Watch::State;
using std::chrono::seconds;

int failures = 0;

void expect(const bool condition, const char* message)
{
    if (!condition)
    {
        std::fprintf(stderr, "FAIL: %s\n", message);
        ++failures;
    }
}

struct Hardware
{
    bool board = true;
    bool camera = true;
    int boardQuestions = 0;
    int cameraQuestions = 0;
    Watch::Clock::time_point now{};

    Watch watch()
    {
        return Watch([this] { ++boardQuestions; return board; }, [this] { ++cameraQuestions; return camera; }, now);
    }

    /** One wait of the capture loop without an image; the SDK call waits one second. */
    State wait(Watch& watch)
    {
        now += seconds{1};
        return watch.waitedWithoutFrame(now);
    }

    /** The first state that is not Connected within @p waits, and after how many of them. */
    State waitUpTo(Watch& watch, const int waits, int* after = nullptr)
    {
        for (int index = 1; index <= waits; ++index)
        {
            const State state = wait(watch);
            if (state == State::Connected) continue;
            if (after) *after = index;
            return state;
        }
        return State::Connected;
    }
};

void aHealthyCameraThatWaitsForItsTriggerIsNeverEnded()
{
    Hardware hardware;
    Watch watch = hardware.watch();
    expect(hardware.waitUpTo(watch, 3600) == State::Connected, "An hour without images ended a healthy capture.");
    expect(hardware.cameraQuestions == 1 + 1800, "The camera is asked every second wait, not at every one.");
}

void aCameraThatStopsAnsweringIsLost()
{
    Hardware hardware;
    Watch watch = hardware.watch();
    hardware.camera = false;
    int after = 0;
    expect(hardware.waitUpTo(watch, 60, &after) == State::CameraLost, "The silent camera was not reported.");
    expect(after == 6, "A lost camera is reported after three questions, two seconds apart.");
}

void oneUnansweredQuestionDoesNotEndTheCapture()
{
    Hardware hardware;
    Watch watch = hardware.watch();
    for (int round = 0; round < 20; ++round)
    {
        hardware.camera = false;
        expect(hardware.waitUpTo(watch, 4) == State::Connected, "Two misses in a row ended the capture.");
        hardware.camera = true;
        expect(hardware.waitUpTo(watch, 2) == State::Connected, "An answer after two misses ended the capture.");
    }
}

void imagesKeepTheHardwareFromBeingAsked()
{
    Hardware hardware;
    Watch watch = hardware.watch();
    hardware.camera = false;
    for (int index = 0; index < 100; ++index)
    {
        expect(hardware.wait(watch) == State::Connected, "A capture with images was ended.");
        watch.frameArrived(hardware.now);
    }
    expect(hardware.cameraQuestions == 1 && hardware.boardQuestions == 1, "Hardware was asked while images arrived.");
    int after = 0;
    expect(hardware.waitUpTo(watch, 60, &after) == State::CameraLost && after == 6,
           "Images did not reset the count.");
}

void aBoardThatStopsAnsweringIsLostAndNotTheCamera()
{
    Hardware hardware;
    Watch watch = hardware.watch();
    hardware.board = false;
    hardware.camera = false;
    expect(watch.boardGone(), "The missing board was not seen at once.");
    int after = 0;
    expect(hardware.waitUpTo(watch, 60, &after) == State::BoardLost && after == 6, "The board was not reported.");
    expect(hardware.cameraQuestions == 1, "The camera was asked through a board that does not answer.");
}

void aQuestionThatNeverWorkedIsNotAsked()
{
    Hardware hardware;
    hardware.board = false;
    hardware.camera = false;
    Watch watch = hardware.watch();
    expect(hardware.waitUpTo(watch, 600) == State::Connected, "An unsupported question ended the capture.");
    expect(!watch.boardGone(), "An unsupported board question reported the board gone.");
    expect(hardware.cameraQuestions == 1 && hardware.boardQuestions == 1, "An unsupported question was repeated.");
}

} // namespace

int main()
{
    aHealthyCameraThatWaitsForItsTriggerIsNeverEnded();
    aCameraThatStopsAnsweringIsLost();
    oneUnansweredQuestionDoesNotEndTheCapture();
    imagesKeepTheHardwareFromBeingAsked();
    aBoardThatStopsAnsweringIsLostAndNotTheCamera();
    aQuestionThatNeverWorkedIsNotAsked();
    return failures == 0 ? 0 : 1;
}
