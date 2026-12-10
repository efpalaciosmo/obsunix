// Input to commands, and pending versus confirmed state.

#include "ui_fixture.hpp"

using namespace obsunix;
using namespace obsunix::ui;
using namespace obsunix::ui::testing;

namespace {

constexpr int kScreen = static_cast<int>(SourceSlot::Screen);
constexpr int kCamera = static_cast<int>(SourceSlot::Camera);
constexpr int kMic = static_cast<int>(SourceSlot::Microphone);

SourceDescriptor camera_device(std::string id, std::string label) {
  SourceDescriptor d;
  d.slot = SourceSlot::Camera;
  d.device_id = std::move(id);
  d.label = std::move(label);
  return d;
}

// A rig with a screen share active and both outputs ready to start.
void ready_for_outputs(StudioRig& rig) {
  rig.share_screen();
  rig.open_microphone();  // nothing for the go-live check to ask about
  rig.fakes.recording.auto_start = true;
  rig.fakes.streaming.auto_live = true;
  rig.core.submit(SetRecordingLocation{"/videos"});
  rig.core.submit(AddDestination{"Main", "rtmps://live.example/app", "key-1", CanvasId::Horizontal});
  rig.pump();
  rig.sent.clear();
}

}  // namespace

OBSUNIX_TEST(an_action_is_pending_until_the_core_confirms_it) {
  StudioRig rig;
  const auto mute = control(Action::ToggleMute);

  rig.click(mute);  // submitted, core not pumped yet
  CHECK_EQ(rig.count("SetMicMuted"), 1);
  auto v = rig.ctl.view();
  CHECK(v.mic.mute.pending);
  CHECK(!v.mic.muted);  // the confirmed value stays on screen
  CHECK_EQ(v.mic.mute.label, "Mute");

  rig.click(mute);  // a second press while pending is ignored
  CHECK_EQ(rig.count("SetMicMuted"), 1);

  rig.pump();
  v = rig.ctl.view();
  CHECK(!v.mic.mute.pending);
  CHECK(v.mic.muted);
  CHECK_EQ(v.mic.mute.label, "Unmute");
}

OBSUNIX_TEST(a_command_that_changes_nothing_does_not_stay_pending) {
  StudioRig rig;
  rig.core.submit(SetMicMuted{true});
  rig.pump();
  // The UI now believes muted; a stale toggle would resend true if it raced.
  rig.click(control(Action::ToggleMute));
  rig.pump();
  CHECK(!rig.ctl.view().mic.mute.pending);
  CHECK(!rig.ctl.view().mic.muted);
}

OBSUNIX_TEST(layout_buttons_issue_one_command_and_skip_the_current_layout) {
  StudioRig rig;
  rig.click(control(Action::SetLayout, static_cast<int>(Layout::ScreenOnly)));
  CHECK(rig.sent.empty());  // already selected

  rig.click(control(Action::SetLayout, static_cast<int>(Layout::CameraOnly)));
  CHECK_EQ(rig.count("SetLayout"), 1);
  CHECK(rig.ctl.view().layouts[1].pending);
  CHECK(rig.ctl.view().layouts[0].selected);
  rig.pump();
  CHECK(rig.ctl.view().layouts[1].selected);
  CHECK(!rig.ctl.view().layouts[1].pending);
}

OBSUNIX_TEST(screen_choose_opens_the_desktop_picker_and_replacement_keeps_the_old_source) {
  StudioRig rig;
  rig.share_screen();
  CHECK_EQ(rig.sent.back(), "SelectSource");
  REQUIRE(rig.fakes.screen.opens.size() == 1);
  CHECK(!rig.fakes.screen.opens[0].device_id);  // portal picker, no device id
  CHECK_EQ(rig.ctl.view().screen.choose.label, "Replace\xE2\x80\xA6");

  rig.fakes.screen.mode = FakeCapture::Mode::Manual;
  rig.click(control(Action::ChooseSource, kScreen));
  rig.pump();
  auto v = rig.ctl.view();
  CHECK_EQ(v.screen.status.text, "Sharing a display");  // old source still shown
  CHECK(v.screen.detail.find("replacement") != std::string::npos);

  rig.fakes.screen.cancel(rig.fakes.screen.last_session());
  rig.pump();
  v = rig.ctl.view();
  CHECK(v.screen.name != "No screen or window");
  CHECK(rig.ctl.snapshot().source(SourceSlot::Screen).status == SourceStatus::Active);
}

OBSUNIX_TEST(camera_choose_lists_devices_and_selects_the_picked_one) {
  StudioRig rig;
  rig.fakes.camera.mode = FakeCapture::Mode::Succeed;
  rig.fakes.camera.available = {camera_device("cam:0", "Front camera"),
                                camera_device("cam:1", "USB webcam")};

  rig.click(control(Action::ChooseSource, kCamera));
  rig.pump();
  REQUIRE(rig.ctl.view().menu.has_value());
  CHECK_EQ(rig.ctl.view().menu->items.size(), 2u);
  CHECK_EQ(rig.ctl.view().menu->items[1].label, "USB webcam");
  CHECK_EQ(rig.count("ListSources"), 1);

  rig.click(control(Action::PickMenuItem, 1));
  rig.pump();
  CHECK(!rig.ctl.view().menu.has_value());
  REQUIRE(rig.fakes.camera.opens.size() == 1);
  CHECK_EQ(rig.fakes.camera.opens[0].device_id.value_or(""), "cam:1");
  CHECK_EQ(rig.ctl.view().camera.name, "USB webcam");
}

OBSUNIX_TEST(escape_closes_the_device_menu_and_returns_focus) {
  StudioRig rig;
  rig.click(control(Action::ChooseSource, kMic));
  rig.pump();
  REQUIRE(rig.ctl.view().menu.has_value());
  CHECK_EQ(rig.ctl.view().menu->empty_text, "No microphones found");
  rig.key(Key::Escape);
  CHECK(!rig.ctl.view().menu.has_value());
  CHECK(rig.ctl.focus() == control(Action::ChooseSource, kMic));
}

OBSUNIX_TEST(stopping_the_recording_issues_only_stop_recording) {
  StudioRig rig;
  ready_for_outputs(rig);
  rig.click(control(Action::ToggleRecording));
  rig.click(control(Action::ToggleBroadcast));
  rig.pump();
  REQUIRE(rig.ctl.snapshot().recording.phase == RecordingPhase::Recording);
  REQUIRE(rig.ctl.snapshot().destinations[0].phase == StreamPhase::Live);
  rig.sent.clear();

  rig.click(control(Action::ToggleRecording));
  rig.pump();
  CHECK_EQ(rig.sent.size(), 1u);
  CHECK_EQ(rig.sent[0], "StopRecording");
  CHECK_EQ(rig.fakes.recording.stops.size(), 1u);
  CHECK(rig.fakes.streaming.stops.empty());
  CHECK(rig.ctl.snapshot().destinations[0].phase == StreamPhase::Live);
  CHECK(rig.ctl.snapshot().recording.phase == RecordingPhase::Finalizing);
  CHECK(!rig.ctl.view().recording.action.enabled);  // finalizing: nothing to press
}

OBSUNIX_TEST(stopping_the_broadcast_issues_only_stop_broadcast) {
  StudioRig rig;
  ready_for_outputs(rig);
  rig.click(control(Action::ToggleRecording));
  rig.click(control(Action::ToggleBroadcast));
  rig.pump();
  rig.sent.clear();

  rig.click(control(Action::ToggleBroadcast));
  rig.pump();
  CHECK_EQ(rig.sent.size(), 1u);
  CHECK_EQ(rig.sent[0], "StopBroadcast");
  CHECK(rig.fakes.recording.stops.empty());
  CHECK(rig.ctl.snapshot().recording.phase == RecordingPhase::Recording);
}

OBSUNIX_TEST(a_broadcast_can_be_stopped_while_connecting) {
  StudioRig rig;
  ready_for_outputs(rig);
  rig.fakes.streaming.auto_live = false;
  rig.click(control(Action::ToggleBroadcast));
  rig.pump();
  REQUIRE(rig.ctl.snapshot().destinations[0].phase == StreamPhase::Connecting);
  CHECK_EQ(rig.ctl.view().broadcast.action.label, "Stop broadcast");
  rig.click(control(Action::ToggleBroadcast));
  rig.pump();
  CHECK_EQ(rig.sent.back(), "StopBroadcast");
  CHECK(rig.ctl.snapshot().destinations[0].phase == StreamPhase::Stopping);
}

OBSUNIX_TEST(a_typed_key_reaches_the_core_and_is_never_shown) {
  StudioRig rig;
  rig.share_screen();
  rig.open_microphone();
  rig.fakes.streaming.auto_live = true;
  rig.sent.clear();

  rig.click(control(Action::AddDestination));
  CHECK(rig.ctl.wants_text_input());
  rig.type("Main");
  rig.key(Key::Tab);
  rig.type("rtmps://live.example/app ");  // pasted with a trailing space
  rig.key(Key::Tab);
  rig.type("sk_secret_1\n");
  CHECK(all_text(rig.frame).find("sk_secret_1") == std::string::npos);
  CHECK(all_text(rig.frame).find("rtmps://live.example/app") != std::string::npos);
  CHECK(rig.sent.empty());  // nothing is sent until the editor is confirmed
  rig.key(Key::Enter);
  rig.pump();
  CHECK_EQ(rig.sent.size(), 1u);
  CHECK_EQ(rig.sent[0], "AddDestination");

  rig.click(control(Action::ToggleBroadcast));
  rig.pump();
  REQUIRE(rig.fakes.streaming.starts.size() == 1);
  CHECK_EQ(rig.fakes.streaming.starts[0].key, "sk_secret_1");
  CHECK_EQ(rig.fakes.streaming.starts[0].endpoint, "rtmps://live.example/app");
  CHECK(rig.ctl.snapshot().destinations[0].phase == StreamPhase::Live);
  CHECK(all_text(rig.frame).find("sk_secret_1") == std::string::npos);
}

OBSUNIX_TEST(a_refused_command_shows_the_core_reason_and_can_be_dismissed) {
  StudioRig rig;
  rig.share_screen();
  rig.core.submit(SetRecordingLocation{"/videos"});
  rig.pump();
  // The share ends before the press reaches the core, which refuses to start.
  rig.core.submit(RemoveSource{SourceSlot::Screen});
  rig.click(control(Action::ToggleRecording));
  rig.pump();
  const auto v = rig.ctl.view();
  REQUIRE(v.notice.has_value());
  CHECK(v.notice->text.find("video source") != std::string::npos);
  CHECK(rig.ctl.snapshot().recording.phase == RecordingPhase::Idle);
  CHECK(!v.recording.action.pending);
  rig.click(control(Action::DismissNotice));
  CHECK(!rig.ctl.view().notice.has_value());
}

OBSUNIX_TEST(a_failed_destination_shows_the_reason_and_can_be_retried) {
  StudioRig rig;
  ready_for_outputs(rig);
  rig.fakes.streaming.auto_live = false;
  rig.click(control(Action::ToggleBroadcast));
  rig.pump();
  rig.fakes.streaming.fail(rig.fakes.streaming.last_session(),
                           {ErrorKind::OutputFailed, "The server rejected the connection"});
  rig.pump();
  const auto id = rig.ctl.snapshot().destinations[0].id;
  auto row = rig.ctl.view().broadcast.rows[0];
  CHECK_EQ(row.status.text, "Failed");
  CHECK_EQ(row.detail, "The server rejected the connection");
  REQUIRE(row.retry.has_value());

  rig.fakes.streaming.auto_live = true;
  rig.sent.clear();
  rig.click(control(Action::RetryDestination, id));
  rig.pump();
  CHECK_EQ(rig.sent.size(), 2u);  // off and on again
  CHECK_EQ(rig.fakes.streaming.starts.size(), 2u);
  CHECK(rig.destination(id).phase == StreamPhase::Live);
  CHECK(rig.destination(id).enabled);
}

OBSUNIX_TEST(tab_walks_the_focus_order_and_wraps) {
  StudioRig rig;
  const auto order = focus_order(rig.ctl.view());
  REQUIRE(order.size() > 8);
  CHECK(!rig.ctl.focus().has_value());
  rig.key(Key::Tab);
  CHECK(rig.ctl.focus() == order.front());
  for (std::size_t i = 1; i < order.size(); ++i) {
    rig.key(Key::Tab);
    CHECK(rig.ctl.focus() == order[i]);
  }
  rig.key(Key::Tab);
  CHECK(rig.ctl.focus() == order.front());  // wraps
  rig.key(Key::Tab, true);
  CHECK(rig.ctl.focus() == order.back());   // and back
}

OBSUNIX_TEST(every_focusable_control_is_on_screen_and_reachable) {
  StudioRig rig;
  for (auto id : focus_order(rig.ctl.view())) CHECK(rig.has_hit(id));
}

OBSUNIX_TEST(arrows_move_between_layouts_and_enter_selects) {
  StudioRig rig;
  rig.focus_on(control(Action::SetLayout, Layout::ScreenOnly));
  rig.key(Key::Right);
  CHECK(rig.ctl.focus() == control(Action::SetLayout, Layout::CameraOnly));
  CHECK(rig.sent.empty());  // moving focus selects nothing
  rig.key(Key::Enter);
  rig.pump();
  CHECK(rig.ctl.snapshot().scene.layout == Layout::CameraOnly);
  rig.key(Key::Left);
  rig.key(Key::Left);
  CHECK(rig.ctl.focus() == control(Action::SetLayout, Layout::ScreenWithCameraOverlay));
}

OBSUNIX_TEST(space_and_enter_press_the_focused_button) {
  StudioRig rig;
  rig.ctl.key_press({Key::Tab});
  while (rig.ctl.focus() != control(Action::ToggleMute)) rig.key(Key::Tab);
  rig.key(Key::Space);
  rig.pump();
  CHECK(rig.ctl.snapshot().scene.mic.muted);
  rig.key(Key::Enter);
  rig.pump();
  CHECK(!rig.ctl.snapshot().scene.mic.muted);
}

OBSUNIX_TEST(the_gain_slider_responds_to_keys_and_pointer) {
  StudioRig rig;
  while (rig.ctl.focus() != control(Action::MicGain)) rig.key(Key::Tab);
  rig.key(Key::Right);
  rig.pump();
  CHECK(std::abs(rig.ctl.snapshot().scene.mic.gain - 1.05f) < 1e-4f);
  rig.key(Key::Home);
  rig.pump();
  CHECK_EQ(rig.ctl.snapshot().scene.mic.gain, 0.0f);
  rig.key(Key::End);
  rig.pump();
  CHECK_EQ(rig.ctl.snapshot().scene.mic.gain, MicSettings::kMaxGain);

  const auto r = rig.rect_of(control(Action::MicGain));
  rig.ctl.pointer_press(r.x + r.w * 0.5f, r.y + r.h / 2);
  CHECK(rig.ctl.view().mic.gain_pending);  // dragging shows the pending value
  rig.ctl.pointer_motion(r.x + r.w * 0.25f, r.y + r.h / 2);
  rig.ctl.pointer_release(r.x + r.w * 0.25f, r.y + r.h / 2);
  rig.pump();
  CHECK(std::abs(rig.ctl.snapshot().scene.mic.gain - 1.0f) < 0.02f);
  CHECK(!rig.ctl.view().mic.gain_pending);
}

OBSUNIX_TEST(text_fields_edit_on_code_point_boundaries) {
  StudioRig rig;
  rig.click(control(Action::EditLocation));
  CHECK(rig.ctl.wants_text_input());
  rig.type("/v\xC3\xAD" "deos");
  CHECK_EQ(rig.ctl.view().location.text, "/v\xC3\xAD" "deos");
  rig.key(Key::Backspace);
  rig.key(Key::Backspace);
  CHECK_EQ(rig.ctl.view().location.text, "/v\xC3\xAD" "de");
  rig.key(Key::Left);
  rig.key(Key::Left);
  rig.key(Key::Backspace);  // removes the two-byte i-acute whole
  CHECK_EQ(rig.ctl.view().location.text, "/vde");
  rig.type("x\ny\x01");  // a pasted line break and control char are dropped
  CHECK_EQ(rig.ctl.view().location.text, "/vxyde");
  rig.key(Key::Home);
  rig.key(Key::Right);
  rig.key(Key::Delete);
  CHECK_EQ(rig.ctl.view().location.text, "/xyde");
  CHECK(rig.sent.empty());  // editing alone sends nothing
  rig.key(Key::Enter);
  rig.pump();
  CHECK_EQ(rig.sent.back(), "SetRecordingLocation");
  CHECK_EQ(rig.ctl.snapshot().recording.location.string(), "/xyde");
}

OBSUNIX_TEST(typing_outside_a_text_field_is_ignored) {
  StudioRig rig;
  rig.type("hello");
  CHECK_EQ(rig.ctl.view().location.text, "");
  CHECK(!rig.ctl.wants_text_input());
}

OBSUNIX_TEST(fields_are_locked_while_their_output_runs) {
  StudioRig rig;
  ready_for_outputs(rig);
  rig.click(control(Action::ToggleRecording));
  rig.pump();
  CHECK(!rig.ctl.view().location.enabled);
  CHECK(!rig.has_hit(control(Action::EditLocation)));
  CHECK(rig.has_hit(control(Action::AddDestination)));  // the broadcast is independent
}

OBSUNIX_TEST(start_recording_sends_the_typed_location_first) {
  StudioRig rig;
  rig.share_screen();
  rig.fakes.recording.auto_start = true;
  rig.sent.clear();
  rig.click(control(Action::EditLocation));
  rig.type("/home/me/Videos");
  rig.click(control(Action::ToggleRecording));
  rig.pump();
  CHECK_EQ(rig.sent.size(), 2u);
  CHECK_EQ(rig.sent[0], "SetRecordingLocation");
  CHECK_EQ(rig.sent[1], "StartRecording");
  CHECK(rig.ctl.snapshot().recording.phase == RecordingPhase::Recording);
}

OBSUNIX_TEST(closing_with_idle_outputs_needs_no_confirmation) {
  StudioRig rig;
  CHECK(rig.ctl.request_close());
}

OBSUNIX_TEST(closing_during_a_recording_offers_keep_open_or_stop_and_close) {
  StudioRig rig;
  ready_for_outputs(rig);
  rig.click(control(Action::ToggleRecording));
  rig.pump();

  CHECK(!rig.ctl.request_close());
  rig.redraw();
  REQUIRE(rig.ctl.view().dialog.has_value());
  CHECK(!rig.ctl.close_ready());
  // The dialog is modal: only its own controls are reachable.
  for (const auto& h : rig.frame.hits) {
    CHECK(h.id.action == Action::KeepOpen || h.id.action == Action::StopOutputsAndClose);
  }

  rig.key(Key::Escape);  // keep the studio open
  CHECK(!rig.ctl.view().dialog.has_value());
  CHECK(rig.ctl.snapshot().recording.phase == RecordingPhase::Recording);

  CHECK(!rig.ctl.request_close());
  rig.redraw();
  rig.click(control(Action::StopOutputsAndClose));
  rig.pump();
  CHECK_EQ(rig.sent.back(), "StopRecording");
  CHECK(rig.ctl.view().dialog->waiting);
  CHECK(!rig.ctl.close_ready());  // not until the file is finalized

  rig.fakes.recording.saved(rig.fakes.recording.last_session(), "/videos/a.mkv");
  rig.pump();
  CHECK(rig.ctl.close_ready());
}

OBSUNIX_TEST(keeping_the_studio_open_while_outputs_stop_cancels_the_close) {
  StudioRig rig;
  ready_for_outputs(rig);
  rig.click(control(Action::ToggleRecording));
  rig.pump();
  CHECK(!rig.ctl.request_close());
  rig.redraw();
  rig.click(control(Action::StopOutputsAndClose));
  rig.pump();
  REQUIRE(rig.ctl.view().dialog->waiting);

  rig.click(control(Action::KeepOpen));
  CHECK(!rig.ctl.view().dialog.has_value());
  rig.fakes.recording.saved(rig.fakes.recording.last_session(), "/videos/a.mkv");
  rig.pump();
  CHECK(!rig.ctl.close_ready());
}

OBSUNIX_TEST(a_request_to_end_stops_the_outputs_without_asking) {
  StudioRig rig;
  CHECK(rig.ctl.shut_down());  // nothing running: close at once

  ready_for_outputs(rig);
  rig.click(control(Action::ToggleRecording));
  rig.click(control(Action::ToggleBroadcast));
  rig.pump();
  rig.sent.clear();
  CHECK(!rig.ctl.shut_down());
  rig.pump();
  CHECK_EQ(rig.sent.size(), 2u);
  CHECK(rig.ctl.view().dialog->waiting);
  CHECK(!rig.ctl.close_ready());  // not until the file is finalized
  rig.fakes.recording.saved(rig.fakes.recording.last_session(), "/videos/a.mkv");
  rig.fakes.streaming.stopped(rig.ctl.snapshot().destinations[0].session);
  rig.pump();
  CHECK(rig.ctl.close_ready());
}

OBSUNIX_TEST(going_live_with_nothing_odd_asks_nothing) {
  StudioRig rig;
  ready_for_outputs(rig);
  rig.click(control(Action::ToggleBroadcast));
  CHECK(!rig.ctl.view().preflight.has_value());
  CHECK_EQ(rig.count("StartBroadcast"), 1);
}

OBSUNIX_TEST(going_live_warns_about_a_muted_mic_and_a_missing_camera) {
  StudioRig rig;
  ready_for_outputs(rig);
  rig.core.submit(SetLayout{Layout::ScreenWithCameraOverlay});
  rig.core.submit(SetMicMuted{true});
  rig.pump();
  rig.sent.clear();

  rig.click(control(Action::ToggleBroadcast));
  auto v = rig.ctl.view();
  REQUIRE(v.preflight.has_value());
  REQUIRE_EQ(v.preflight->warnings.size(), 2u);
  CHECK(v.preflight->warnings[0].find("muted") != std::string::npos);
  CHECK(v.preflight->warnings[1].find("Camera") == 0);
  CHECK(v.preflight->warnings[1].find("horizontal") != std::string::npos);
  CHECK(v.preflight->warnings[1].find("vertical") == std::string::npos);  // nothing sent there
  CHECK(rig.sent.empty());
  // Modal, and the safe choice has the focus.
  for (const auto& h : rig.frame.hits) {
    CHECK(h.id.action == Action::CancelGoLive || h.id.action == Action::ConfirmGoLive);
  }
  CHECK(rig.ctl.focus() == control(Action::CancelGoLive));

  rig.key(Key::Escape);
  CHECK(!rig.ctl.view().preflight.has_value());
  CHECK(rig.ctl.focus() == control(Action::ToggleBroadcast));
  CHECK(rig.sent.empty());

  rig.key(Key::Enter);  // asked again
  REQUIRE(rig.ctl.view().preflight.has_value());
  rig.click(control(Action::ConfirmGoLive));
  rig.pump();
  CHECK(!rig.ctl.view().preflight.has_value());
  CHECK_EQ(rig.count("StartBroadcast"), 1);
  CHECK(rig.ctl.snapshot().destinations[0].phase == StreamPhase::Live);
}

OBSUNIX_TEST(going_live_warns_about_a_silent_or_absent_microphone) {
  StudioRig rig;
  ready_for_outputs(rig);
  const auto warns = [&](const char* about) {
    rig.click(control(Action::ToggleBroadcast));
    const auto v = rig.ctl.view();
    if (!v.preflight) return false;
    const bool found = v.preflight->warnings[0].find(about) != std::string::npos;
    rig.key(Key::Escape);
    return found;
  };

  rig.ctl.set_mic_level(0.0f);
  rig.fakes.clock.advance(std::chrono::seconds(4));
  CHECK(warns("no sound"));

  rig.ctl.set_mic_level(0.4f);  // heard again
  rig.ctl.set_mic_level(0.0f);  // a short pause is not silence
  rig.fakes.clock.advance(std::chrono::seconds(1));
  CHECK(!warns("no sound"));
  rig.pump();
  REQUIRE(rig.ctl.snapshot().broadcasting);
  rig.click(control(Action::ToggleBroadcast));  // stopping never asks
  CHECK(!rig.ctl.view().preflight.has_value());
  rig.pump();
  rig.fakes.streaming.stopped(rig.ctl.snapshot().destinations[0].session);

  rig.core.submit(RemoveSource{SourceSlot::Microphone});
  rig.pump();
  CHECK(warns("No microphone"));
}

OBSUNIX_TEST(pointer_press_and_release_on_different_controls_activates_nothing) {
  StudioRig rig;
  const auto a = rig.rect_of(control(Action::ToggleMute));
  const auto b = rig.rect_of(control(Action::SetLayout, static_cast<int>(Layout::CameraOnly)));
  rig.ctl.pointer_press(a.x + 2, a.y + 2);
  rig.ctl.pointer_release(b.x + 2, b.y + 2);
  rig.pump();
  CHECK(rig.sent.empty());
}

OBSUNIX_TEST(hover_tracks_the_topmost_control) {
  StudioRig rig;
  const auto r = rig.rect_of(control(Action::ToggleMute));
  rig.ctl.pointer_motion(r.x + 3, r.y + 3);
  CHECK(rig.ctl.hover() == control(Action::ToggleMute));
  rig.ctl.pointer_leave();
  CHECK(!rig.ctl.hover().has_value());
}

OBSUNIX_TEST(elapsed_text_advances_with_the_clock) {
  StudioRig rig;
  ready_for_outputs(rig);
  rig.click(control(Action::ToggleRecording));
  rig.pump();
  CHECK(rig.ctl.tick());
  CHECK(!rig.ctl.tick());  // nothing changed
  rig.fakes.clock.advance(std::chrono::seconds(3));
  CHECK(rig.ctl.tick());
  CHECK_EQ(rig.ctl.view().recording.elapsed, "00:03");
}

OBSUNIX_TEST(a_second_ui_observer_and_the_core_agree_on_state) {
  // The controller rebuilds state from updates only.
  StudioRig rig;
  ready_for_outputs(rig);
  rig.click(control(Action::ToggleRecording));
  rig.pump();
  CHECK(rig.ctl.snapshot() == rig.core.snapshot());
}

OBSUNIX_TEST(recording_folder_chooser_preserves_location_on_cancel_and_submits_the_granted_path) {
  int requests = 0;
  StudioHooks hooks;
  hooks.choose_recording_folder = [&] { ++requests; };
  StudioRig rig(std::move(hooks));
  ready_for_outputs(rig);
  const auto browse = control(Action::ChooseRecordingFolder);

  rig.click(browse);
  CHECK(!rig.has_hit(browse));
  CHECK_EQ(requests, 1);
  REQUIRE(rig.ctl.view().recording.choose_folder);
  CHECK(rig.ctl.view().recording.choose_folder->pending);
  CHECK(!rig.ctl.view().recording.action.enabled);
  rig.ctl.recording_folder_chosen({});
  CHECK(rig.sent.empty());
  CHECK_EQ(rig.ctl.view().location.text, "/videos");
  rig.redraw();

  rig.click(browse);
  CHECK_EQ(requests, 2);
  rig.ctl.recording_folder_chosen("/run/user/1000/doc/22/Videos");
  CHECK_EQ(rig.count("SetRecordingLocation"), 1);
  rig.pump();
  CHECK_EQ(rig.ctl.view().location.text, "/run/user/1000/doc/22/Videos");
  rig.click(control(Action::ToggleRecording));
  rig.pump();
  CHECK(rig.ctl.snapshot().recording.phase == RecordingPhase::Recording);
  CHECK(!rig.ctl.view().recording.choose_folder->enabled);
}

OBSUNIX_TEST(the_video_dialog_changes_one_setting_at_a_time) {
  StudioRig rig;
  CHECK_EQ(rig.ctl.view().video.summary, "720p \xC2\xB7 30 fps \xC2\xB7 3 Mbps (auto)");
  rig.click(control(Action::OpenVideo));
  rig.click(control(Action::VideoResolution, static_cast<int>(Resolution::P1080)));
  rig.pump();
  rig.click(control(Action::VideoFrameRate, 60));
  rig.pump();
  rig.click(control(Action::VideoBitrate, 9000));
  rig.pump();
  CHECK_EQ(rig.core.snapshot().video, (VideoSettings{Resolution::P1080, 60, 9000}));
  CHECK_EQ(rig.count("SetVideoSettings"), 3);
  rig.click(control(Action::VideoBitrate, 9000));  // already set
  CHECK_EQ(rig.count("SetVideoSettings"), 3);
  rig.click(control(Action::CloseVideo));
  CHECK(!rig.ctl.view().video_dialog);
  CHECK_EQ(rig.ctl.view().video.summary, "1080p \xC2\xB7 60 fps \xC2\xB7 9 Mbps");
}

OBSUNIX_TEST(video_settings_are_locked_while_an_output_runs) {
  StudioRig rig;
  ready_for_outputs(rig);
  rig.click(control(Action::ToggleRecording));
  rig.pump();
  rig.click(control(Action::OpenVideo));
  CHECK(rig.ctl.view().video_dialog->locked);
  CHECK(!rig.has_hit(control(Action::VideoFrameRate, 60)));
  CHECK(rig.has_hit(control(Action::CloseVideo)));
}

OBSUNIX_TEST(picking_a_service_fills_the_server_and_keeps_what_was_typed) {
  StudioRig rig;
  rig.click(control(Action::AddDestination));
  rig.click(control(Action::DestinationService, 1));
  auto e = *rig.ctl.view().editor;
  CHECK_EQ(e.name.text, "YouTube");
  CHECK_EQ(e.endpoint.text, std::string(kStreamServices[1].endpoint));
  CHECK_EQ(e.service, 1u);
  rig.click(control(Action::DestinationService, 2));
  CHECK_EQ(rig.ctl.view().editor->name.text, "Twitch");
  rig.click(control(Action::DestinationService, 0));
  CHECK_EQ(rig.ctl.view().editor->endpoint.text, "");
  CHECK_EQ(rig.ctl.view().editor->name.text, "");
}

OBSUNIX_TEST(a_recording_that_cannot_start_has_a_disabled_button) {
  StudioRig rig;
  CHECK(!rig.ctl.view().recording.action.enabled);  // nothing to record
  rig.share_screen();
  CHECK(!rig.ctl.view().recording.action.enabled);  // nowhere to save it
  rig.core.submit(SetRecordingLocation{"/videos"});
  rig.pump();
  CHECK(rig.ctl.view().recording.action.enabled);
}

OBSUNIX_TEST(a_chosen_only_location_takes_no_typing) {
  StudioHooks hooks;
  hooks.choose_recording_folder = [] {};
  hooks.typed_location = false;
  StudioRig rig(std::move(hooks));
  CHECK(!rig.ctl.view().location.enabled);
  CHECK(!rig.has_hit(control(Action::EditLocation)));
  CHECK(rig.has_hit(control(Action::ChooseRecordingFolder)));
}
