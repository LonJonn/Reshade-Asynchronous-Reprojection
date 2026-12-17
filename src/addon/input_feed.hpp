#pragma once
// The predicted camera, in the game (Settings::predict_camera; shared/input_feed.hpp, PredictFeed). Generic: a game adapter that
// can reach the game's mouse reads (kCapInputFeed - adapters/xray_input.cpp for X-Ray's DirectInput) calls change_at_read at each
// read and adds the change to what the game reads, then says what it placed. Everything else - the speed, the horizon, whether
// to feed, what was fed - is here and in Shared::feed, so the presenter takes out of the camera it shows exactly what reached
// the game.
//
// The game's camera is kept ahead of the player's by the fed total; each read moves that total to the prediction now, so a stop,
// the feature turned off or the adapter no longer trusted gives it all back at the next read.
#include "shared/protocol.hpp"

namespace fw::input_feed {

void set_shared(Shared* shared);  // (the add-on's present: the block the presenter reads)
void set_allowed(bool allowed);   // (the host, each present: the game adapter trusted with kCapInputFeed)
void set_install_error(const char* error);  // (the host: nullptr installed, else why not)

// At one of the game's mouse reads: the counts to add to what it reads now (0, 0: nothing to change). A change asked for is held
// back from other reads until placed() says what came of it - a game reading on two threads at once is never fed the same
// change twice.
void change_at_read(int& dx, int& dy);
// What was placed of the change asked for (dx, dy from change_at_read): all of it, part, or nothing (the read had no room:
// missed - asked for again at the next read). Called once after every change_at_read that gave a change.
void placed(int asked_x, int asked_y, int dx, int dy);
void missed();

// One render scope binds to one producer frame token, including repeated
// constants for that token. End discards the scope even if the image was dropped.
void set_view_status(FeedReason status);  // kFeedOn permits qualification, any other value blocks turns
void set_view_allowed(bool allowed);
bool observe_reads();
CameraUpdate begin_view();
bool view_target(CameraUpdate& update, double target[2]);
void publish_view(const CameraUpdate& update);
void end_view();
CameraUpdate capture(std::uint64_t frame, const Shared& shared);

struct Stats {
    FeedReason view_status = kViewUnavailable;
    std::uint32_t selection = kCameraOff;
    unsigned late_frames = 0, predicted_frames = 0;
    const char* install_error = "not installed (the setting has not been on yet)";  // nullptr: installed
    LONG reason = kFeedOff;  // at the last read
    long reads = 0, fed_reads = 0, missed = 0, fed_x = 0, fed_y = 0;
    float horizon_ms = 0;
};
Stats stats();

}  // namespace fw::input_feed
