#pragma once
// The predicted camera, in the game (Settings::predict_camera; shared/input_feed.hpp, PredictFeed). Generic: a game adapter that
// can observe the game's mouse reads (kCapInputFeed - adapters/xray_input.cpp for X-Ray's DirectInput) and turn only the rendered
// camera (kCapViewTurn - adapters/xray_view.cpp) asks view_target, once per rendered image, for the turn: the counts the game has
// not read yet plus a forecast to the time the image is shown. The game's own input is never changed (the legacy mouse input that
// did, and the running balance it repaid, were retired in E020). Everything else - the speed, the horizon, whether to forecast -
// is here and in Shared::feed, and the turn travels with the image (CameraUpdate) so the presenter knows the camera it was
// rendered from.
#include "shared/protocol.hpp"

namespace fw::input_feed {

void set_shared(Shared* shared);  // (the add-on's present: the block the presenter reads)
void set_allowed(bool allowed);   // (the host, each present: the game adapter trusted with kCapInputFeed)
void set_install_error(const char* error);  // (the host: nullptr installed, else why not)

// One render scope binds to one producer frame token, including repeated
// constants for that token. End discards the scope even if the image was dropped.
void set_view_status(FeedReason status);  // kFeedOn permits qualification, any other value blocks turns
void set_view_allowed(bool allowed);
bool observe_reads();  // (the adapter's read hook: note what the game read - only while a turn can use it)
CameraUpdate begin_view();
bool view_target(CameraUpdate& update, double target[2]);
void publish_view(const CameraUpdate& update);
void end_view();
CameraUpdate capture(std::uint64_t frame, const Shared& shared);

// Views in flight (E048, S.T.A.L.K.E.R. 2): the game's constants for an image come some views after the view was made, so there is no
// open scope for them. The adapter keeps its views, tells each image's by its camera, and binds the image just before its constants
// reach the producer. While on, capture gives what was bound and the scope above is not used.
void set_in_flight(bool on);
bool views_in_flight();
const Shared* shared();          // (nullptr: none yet)
void set_game_play(LONG play);  // Shared::game_play (GamePlay)
CameraUpdate begin_in_flight();  // (begin_view without the scope: the adapter says itself when its images are told apart)
enum class Image { kPaired, kPlain, kLost };  // kPlain: not told which view, but none that was turned
void bind_image(std::uint64_t frame, Image image, const CameraUpdate& update);
// The image may be a turned view and is not surely one: the producer hands it over as little as an image without a camera.
bool lost_image(std::uint64_t frame);

struct Stats {
    FeedReason view_status = kViewUnavailable;
    std::uint32_t selection = kCameraOff;
    unsigned late_frames = 0, predicted_frames = 0;
    const char* install_error = "not installed (the setting has not been on yet)";  // nullptr: installed
    float horizon_ms = 0;
};
Stats stats();

}  // namespace fw::input_feed
