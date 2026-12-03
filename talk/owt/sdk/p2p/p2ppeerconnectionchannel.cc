// Copyright (C) <2018> Intel Corporation
//
// SPDX-License-Identifier: Apache-2.0
//
// NOTE: Log severity — all [CONN-DIAG] logs in this file use RTC_LOG(LS_ERROR)
// regardless of their actual severity. This is because the appliance binary sets
// OWT log severity to kError (see main.cc: owt::base::Logging::Severity(kError)),
// which silently drops LS_INFO and LS_WARNING. Informational lifecycle events
// are logged at LS_ERROR purely to make them visible; they are not actual errors.
// Lines marked "// LS_INFO (elevated to LS_ERROR — see file header note)" below
// should be reverted to their correct severity once the binary-level fix is done.
//
// TODO: Fix at binary level — configure OWT to emit LS_INFO or lower so log
// levels here can be set correctly (LS_INFO for lifecycle events, LS_WARNING
// for non-critical issues, LS_ERROR only for genuine failures).
#include <thread>
#include <vector>
#include <iostream>
#include "talk/owt/sdk/base/eventtrigger.h"
#include "talk/owt/sdk/base/functionalobserver.h"
#include "talk/owt/sdk/base/sdputils.h"
#include "talk/owt/sdk/base/sysinfo.h"
#include "talk/owt/sdk/include/cpp/owt/base/globalconfiguration.h"
#include "talk/owt/sdk/p2p/p2ppeerconnectionchannel.h"
#include "webrtc/rtc_base/logging.h"
#include "webrtc/api/task_queue/default_task_queue_factory.h"

using namespace rtc;
namespace owt {
namespace p2p {
using std::string;
enum P2PPeerConnectionChannel::SessionState : int {
  kSessionStateReady = 1,   // Indicate the channel is ready. This is the initial state.
  kSessionStateOffered,     // Indicates local client has sent a user agent and
                            // waiting for an remote SDP.
  kSessionStatePending,     // Indicates local client received an user agent and
                            // waiting for user's response.
  kSessionStateMatched,     // Indicates both sides agreed to start a WebRTC
                            // session. One of them will send an offer soon.
  kSessionStateConnecting,  // Indicates both sides are trying to connect to the
                            // other side.
  kSessionStateConnected,   // Indicates PeerConnection has been established.
};
// Signaling message type
const string kMessageTypeKey = "type";
const string kMessageDataKey = "data";
const string kChatClosed = "chat-closed";
const string kChatSignal = "chat-signal";
const string kChatTrackSources = "chat-track-sources";
const string kChatStreamInfo = "chat-stream-info";
const string kChatTracksAdded = "chat-tracks-added";
const string kChatTracksRemoved = "chat-tracks-removed";
const string kChatDataReceived = "chat-data-received";
const string kChatUserAgent = "chat-ua";
// Track information member key
const string kTrackIdKey = "id";
const string kTrackSourceKey = "source";
// Stream information member key
const string kStreamIdKey = "id";
const string kStreamTracksKey = "tracks";
const string kStreamAudioSourceKey = "audio";
const string kStreamVideoSourceKey = "video";
const string kStreamSourceKey = "source";
// Session description member key
const string kSessionDescriptionTypeKey = "type";
const string kSessionDescriptionSdpKey = "sdp";
// ICE candidate member key
const string kIceCandidateSdpNameKey = "candidate";
const string kIceCandidateSdpMidKey = "sdpMid";
const string kIceCandidateSdpMLineIndexKey = "sdpMLineIndex";
// UA member keys
// SDK section
const string kUaSdkKey = "sdk";
const string kUaSdkTypeKey = "type";
const string kUaSdkVersionKey = "version";
// Runtime section
const string kUaRuntimeKey = "runtime";
const string kUaRuntimeNameKey = "name";
const string kUaRuntimeVersionKey = "version";
// OS section
const string kUaOsKey = "os";
const string kUaOsNameKey = "name";
const string kUaOsVersionKey = "version";
// Capabilities section
const string kUaCapabilitiesKey = "capabilities";
const string kUaContinualGatheringKey = "continualIceGathering";
const string kUaUnifiedPlanKey = "unifiedPlan";
const string kUaStreamRemovableKey = "streamRemovable";
const string kUaIgnoresDataChannelAcksKey = "ignoreDataChannelAcks";
// Text message sent through data channel
const string kDataChannelLabelForTextMessage = "message";
const string kTextMessageDataKey = "data";
const string kTextMessageIdKey = "id";
const int kStaleThresholdSecs = 300; // 5 min
P2PPeerConnectionChannel::P2PPeerConnectionChannel(
    PeerConnectionChannelConfiguration configuration,
    const std::string& local_id,
    const std::string& remote_id,
    P2PSignalingSenderInterface* sender,
    std::shared_ptr<rtc::TaskQueue> event_queue)
    : PeerConnectionChannel(configuration),
      signaling_sender_(sender),
      local_id_(local_id),
      remote_id_(remote_id),
      session_state_(kSessionStateReady),
      negotiation_needed_(false),
      pending_remote_sdp_(nullptr),
      last_disconnect_(
          std::chrono::time_point<std::chrono::system_clock>::max()),
      reconnect_timeout_(10),
      message_seq_num_(0),
      remote_side_supports_plan_b_(false),
      remote_side_supports_remove_stream_(false),
      remote_side_supports_unified_plan_(true),
      is_creating_offer_(false),
      remote_side_supports_continual_ice_gathering_(true),
      remote_side_ignores_datachannel_acks_(false),
      ua_sent_(false),
      stop_send_needed_(true),
      remote_side_offline_(false),
      ended_(false),
      created_time_(std::chrono::system_clock::now()) {
  RTC_CHECK(signaling_sender_);
  // Pin this peer to a factory shard by its remote id. AmbientClient keys the
  // peer's streams on the same id (LocalCustomizedStreamParameters::ShardKey),
  // which is what keeps every track on the same factory as its PeerConnection.
  InitializePeerConnection(remote_id_);
  if (PeerConnectionDependencyFactory::ShardCount() > 1) {
    // LS_ERROR only because OWT runs at kError; this is informational.
    RTC_LOG(LS_ERROR) << "[CONN-DIAG] event=factory_shard_selected peerid="
                      << remote_id_ << " shard="
                      << PeerConnectionDependencyFactory::ShardIndexForKey(
                             remote_id_)
                      << " shards="
                      << PeerConnectionDependencyFactory::ShardCount();
  }
  CreateDataChannel(kDataChannelLabelForTextMessage);
  if (event_queue) {
    event_queue_ = event_queue;
  } else {
    auto task_queue_factory_ = webrtc::CreateDefaultTaskQueueFactory();
    event_queue_ =
        std::make_unique<rtc::TaskQueue>(task_queue_factory_->CreateTaskQueue(
            "P2PClientEventQueue", webrtc::TaskQueueFactory::Priority::NORMAL));
  }
}
P2PPeerConnectionChannel::P2PPeerConnectionChannel(
    PeerConnectionChannelConfiguration configuration,
    const std::string& local_id,
    const std::string& remote_id,
    P2PSignalingSenderInterface* sender)
    : P2PPeerConnectionChannel(configuration,
                               local_id,
                               remote_id,
                               sender,
                               nullptr) {}

P2PPeerConnectionChannel::~P2PPeerConnectionChannel() {
  if (signaling_sender_) {
    SendStop(nullptr, nullptr);
    delete signaling_sender_;
  }
  if (peer_connection_ != nullptr) {
    peer_connection_->Close();
  }
}
// Returns a copy of the reference. If the reference is not null, then caller can invoke methods locking
rtc::scoped_refptr<webrtc::PeerConnectionInterface> P2PPeerConnectionChannel::GetPeerConnectionRef() {
  rtc::scoped_refptr<webrtc::PeerConnectionInterface> temp_pc_;
  {
    const std::lock_guard<std::mutex> lock(ended_mutex_);
    if (!ended_) {
      temp_pc_ = peer_connection_;
    }
  }
  return temp_pc_;
}

void P2PPeerConnectionChannel::ClearPendingStreams() {
  RTC_LOG(LS_INFO) << "Clearing pending streams.";
  {
    std::lock_guard<std::mutex> lock(pending_publish_streams_mutex_);
    pending_publish_streams_.clear();
  }
  {
    std::lock_guard<std::mutex> lock(pending_unpublish_streams_mutex_);
    pending_unpublish_streams_.clear();
  }
}

void P2PPeerConnectionChannel::PublishBatch(std::vector<std::shared_ptr<LocalStream>> streams,
    std::function<void(std::shared_ptr<LocalStream>)> on_success,
    std::function<void(std::unique_ptr<Exception>)> on_failure)
{
  // Add reference to peer connection until end of function.
  rtc::scoped_refptr<webrtc::PeerConnectionInterface> temp_pc_ = GetPeerConnectionRef();

  if (!temp_pc_) {
    RTC_LOG(LS_INFO) << "Peer connection closed, returning.";
    // Skip on_success callback because we haven't published anything.
    ClearPendingStreams();
    if (on_failure) {
      std::unique_ptr<Exception> e(
          new Exception(ExceptionType::kP2PClientRemoteNotExisted,
                        "Peer connection closed."));
      on_failure(std::move(e));
    }
    return;
  }

  auto stream_labels = std::vector<std::string>();
  std::for_each(streams.begin(), streams.end(), [&stream_labels](std::shared_ptr<LocalStream> stream) {
    if (stream) {
      // Calling [stream|track]->id() runs on signaling_thread, so call outside of locks
      stream_labels.push_back(stream->MediaStream()->id());
    } else {
      RTC_LOG(LS_INFO) << "Local stream cannot be nullptr. Skipping.";
    }
  });

  {
    std::lock_guard<std::mutex> lock(published_streams_mutex_);
    for (const auto &stream_label : stream_labels) {
      if (published_streams_.find(stream_label) != published_streams_.end() ||
          publishing_streams_.find(stream_label) != publishing_streams_.end()) {
        if (on_failure) {
          std::unique_ptr<Exception> e(
              new Exception(ExceptionType::kP2PClientInvalidArgument,
                            "The stream is already published."));
          on_failure(std::move(e));
        }
      }
    }
  }

  // Prune null streams
  streams.erase(std::remove_if(streams.begin(), streams.end(), [](std::shared_ptr<LocalStream> stream) {
    return !stream;
  }), streams.end());


  for (auto stream : streams) {
    RTC_LOG(LS_INFO) << "Publishing a local stream.";

    // Send chat-closed to workaround known browser bugs, together with
    // user agent information once and once only.
    {
      std::lock_guard<std::mutex> lock(stop_send_mutex_);
      if (stop_send_needed_) {
        SendStop(nullptr, nullptr);
        stop_send_needed_ = false;
      }
      if (!ua_sent_) {
        SendUaInfo();
        ua_sent_ = true;
      }
    }
    rtc::scoped_refptr<webrtc::MediaStreamInterface> media_stream =
        stream->MediaStream();
    // Calling [stream|track]->id() runs on signaling_thread, so call outside of locks
    std::string stream_id = media_stream->id();
    std::pair<std::string, std::string> stream_track_info;
    for (const auto& track : media_stream->GetAudioTracks()) {
      std::string track_id = track->id();
      {
        std::lock_guard<std::mutex> lock(local_stream_tracks_info_mutex_);
        if (local_stream_tracks_info_.find(track_id) ==
            local_stream_tracks_info_.end()) {
          stream_track_info = std::make_pair(track_id, stream_id);
          local_stream_tracks_info_.insert(stream_track_info);
        }
      }
    }
    for (const auto& track : media_stream->GetVideoTracks()) {
      std::string track_id = track->id();
      {
        std::lock_guard<std::mutex> lock(local_stream_tracks_info_mutex_);
        if (local_stream_tracks_info_.find(track_id) ==
            local_stream_tracks_info_.end()) {
          stream_track_info = std::make_pair(track_id, stream_id);
          local_stream_tracks_info_.insert(stream_track_info);
        }
      }
    }
    if (on_success) {
      on_success(stream);
    }
  }

  // Update the pending publish streams
  {
    std::lock_guard<std::mutex> lock(pending_publish_streams_mutex_);
    pending_publish_streams_.insert(pending_publish_streams_.end(), streams.begin(), streams.end());
  }
  {
    std::lock_guard<std::mutex> lock(published_streams_mutex_);
    std::copy(stream_labels.begin(), stream_labels.end(), std::inserter(publishing_streams_, publishing_streams_.end()));
  }
  RTC_LOG(LS_INFO) << "Session state: " << session_state_;

  // With the batched call, we make a single call to DrainPendingStreams() for
  // the entire batch.
  DrainPendingStreams();
}

void P2PPeerConnectionChannel::Publish(
    std::shared_ptr<LocalStream> stream,
    std::function<void()> on_success,
    std::function<void(std::unique_ptr<Exception>)> on_failure) {
  // LS_INFO (elevated to LS_ERROR — see file header note)
  RTC_LOG(LS_ERROR) << "[CONN-DIAG] event=Publishing a local stream. peerid=" << remote_id_
                   << " session_state=" << session_state_;
  // Add reference to peer connection until end of function.
  rtc::scoped_refptr<webrtc::PeerConnectionInterface> temp_pc_ = GetPeerConnectionRef();
  if (!temp_pc_) {
    RTC_LOG(LS_INFO) << "Peer connection closed, returning.";
    // Skip on_success callback because we haven't published anything.
    ClearPendingStreams();
    if (on_failure) {
      std::unique_ptr<Exception> e(
          new Exception(ExceptionType::kP2PClientRemoteNotExisted,
                        "Peer connection closed."));
      on_failure(std::move(e));
    }
    return;
  }

  if (!CheckNullPointer((uintptr_t)stream.get(), on_failure)) {
    RTC_LOG(LS_INFO) << "Local stream cannot be nullptr.";
    return;
  }
  // A track made by one factory shard must never be added to a PeerConnection
  // of another: their proxies are bound to different threads, so the sender
  // would marshal worker-to-worker across shards and could park two shards'
  // threads on each other. Callers key the stream and the peer identically, so
  // this cannot trip today; it is here to fail such a publish loudly instead
  // of letting it hang. With one shard both sides are always 0.
  if (stream->FactoryShard() != FactoryShardIndex()) {
    RTC_LOG(LS_ERROR) << "[CONN-DIAG][ERROR] event=factory_shard_mismatch peerid="
                      << remote_id_ << " stream_shard=" << stream->FactoryShard()
                      << " pc_shard=" << FactoryShardIndex();
    if (on_failure) {
      std::unique_ptr<Exception> e(new Exception(
          ExceptionType::kP2PClientInvalidArgument,
          "The stream was created for a different factory shard."));
      on_failure(std::move(e));
    }
    return;
  }
  RTC_CHECK(stream->MediaStream());
  std::string stream_label = stream->MediaStream()->id();
  {
    std::lock_guard<std::mutex> lock(published_streams_mutex_);
    if (published_streams_.find(stream_label) != published_streams_.end() ||
        publishing_streams_.find(stream_label) != publishing_streams_.end()) {
      if (on_failure) {
        std::unique_ptr<Exception> e(
            new Exception(ExceptionType::kP2PClientInvalidArgument,
                          "The stream is already published."));
        on_failure(std::move(e));
      }
      return;
    }
  }
  // Send chat-closed to workaround known browser bugs, together with
  // user agent information once and once only.
  {
    std::lock_guard<std::mutex> lock(stop_send_mutex_);
    if (stop_send_needed_) {
      SendStop(nullptr, nullptr);
      stop_send_needed_ = false;
    }
    if (!ua_sent_) {
      SendUaInfo();
      ua_sent_ = true;
    }
  }
  rtc::scoped_refptr<webrtc::MediaStreamInterface> media_stream =
      stream->MediaStream();
  // Calling [stream|track]->id() runs on signaling_thread, so call outside of locks
  std::string stream_id = media_stream->id();
  std::pair<std::string, std::string> stream_track_info;
  for (const auto& track : media_stream->GetAudioTracks()) {
    std::string track_id = track->id();
    {
      std::lock_guard<std::mutex> lock(local_stream_tracks_info_mutex_);
      if (local_stream_tracks_info_.find(track_id) ==
          local_stream_tracks_info_.end()) {
        stream_track_info = std::make_pair(track_id, stream_id);
        local_stream_tracks_info_.insert(stream_track_info);
      }
    }
  }
  for (const auto& track : media_stream->GetVideoTracks()) {
    std::string track_id = track->id();
    {
      std::lock_guard<std::mutex> lock(local_stream_tracks_info_mutex_);
      if (local_stream_tracks_info_.find(track_id) ==
          local_stream_tracks_info_.end()) {
        stream_track_info = std::make_pair(track_id, stream_id);
        local_stream_tracks_info_.insert(stream_track_info);
      }
    }
  }
  {
    std::lock_guard<std::mutex> lock(pending_publish_streams_mutex_);
    pending_publish_streams_.push_back(stream);
  }
  {
    std::lock_guard<std::mutex> lock(published_streams_mutex_);
    publishing_streams_.insert(stream_label);
  }
  // LS_INFO (elevated to LS_ERROR — see file header note)
  RTC_LOG(LS_ERROR) << "[CONN-DIAG] event=stream_queued_for_publish peerid=" << remote_id_
                   << " session_state=" << session_state_
                   << " pending_streams=" << pending_publish_streams_.size();
  if (on_success) {
    on_success();
  }
  // For encoded (packet passthrough) streams, defer AddTrack() until signaling
  // is stable. Calling AddTrack() during have-local-offer breaks the video
  // send stream setup and AddOrUpdateSink is never called on the video source.
  // OnSignalingChange(kStable) will call DrainPendingStreams() once stable.
  if (!stream->IsEncoded() ||
      temp_pc_->signaling_state() == webrtc::PeerConnectionInterface::kStable) {
    DrainPendingStreams();
  }
}

void P2PPeerConnectionChannel::Send(
    const std::string& message,
    std::function<void()> on_success,
    std::function<void(std::unique_ptr<Exception>)> on_failure) {
  // Send chat-closed to workaround known browser bugs, together with
  // user agent information once and once only.
  {
    std::lock_guard<std::mutex> lock(stop_send_mutex_);
    if (stop_send_needed_) {
      SendStop(nullptr, nullptr);
      stop_send_needed_ = false;
    }
    if (!ua_sent_) {
      SendUaInfo();
      ua_sent_ = true;
    }
  }
  // Try to send the text message.
  Json::Value content;
  if (message_seq_num_ == INT_MAX) {
    message_seq_num_ = 0;
  }
  int message_id = message_seq_num_++;
  content[kTextMessageIdKey] = std::to_string(message_id);
  content[kTextMessageDataKey] = message;
  std::string data = rtc::JsonValueToString(content);
  rtc::scoped_refptr<webrtc::DataChannelInterface> temp_dc_;
  {
    std::lock_guard<std::mutex> lock(ended_mutex_);
    if (!ended_) {
      temp_dc_ = data_channel_;
    }
  }
  if (temp_dc_ && temp_dc_->state() == webrtc::DataChannelInterface::DataState::kOpen) {
    temp_dc_->Send(CreateDataBuffer(data));
  } else {
    {
      std::lock_guard<std::mutex> lock(pending_messages_mutex_);
      pending_messages_.push_back(data);
    }
  }
  if (on_success) {
    on_success();
  }
  (void) on_failure; // UNUSED
  DrainPendingMessages();
}
void P2PPeerConnectionChannel::ChangeSessionState(SessionState state) {
  RTC_LOG(LS_INFO) << "PeerConnectionChannel change session state : " << state;
  session_state_ = state;
}
void P2PPeerConnectionChannel::AddObserver(
    P2PPeerConnectionChannelObserver* observer) {
  observers_.push_back(observer);
}
void P2PPeerConnectionChannel::RemoveObserver(
    P2PPeerConnectionChannelObserver* observer) {
  observers_.erase(std::remove(observers_.begin(), observers_.end(), observer),
                   observers_.end());
}
void P2PPeerConnectionChannel::CreateOffer() {
  // Get reference so peer_connection_ is not deleted before calling CreateOffer.
  {
    std::lock_guard<std::mutex> lock(is_creating_offer_mutex_);
    if (is_creating_offer_) {
      // Store creating offer request.
      negotiation_needed_ = true;
      return;
    } else {
      is_creating_offer_ = true;
    }
  }
  rtc::scoped_refptr<webrtc::PeerConnectionInterface> temp_pc_ = GetPeerConnectionRef();
  // LS_INFO (elevated to LS_ERROR — see file header note)
  RTC_LOG(LS_ERROR) << "[CONN-DIAG] event=create_offer peerid=" << remote_id_;
  negotiation_needed_ = false;
  scoped_refptr<FunctionalCreateSessionDescriptionObserver> observer =
      FunctionalCreateSessionDescriptionObserver::Create(
          std::bind(
              &P2PPeerConnectionChannel::OnCreateSessionDescriptionSuccess,
              this, std::placeholders::_1),
          std::bind(
              &P2PPeerConnectionChannel::OnCreateSessionDescriptionFailure,
              this, std::placeholders::_1));
  if (temp_pc_) {
    temp_pc_->CreateOffer(
        observer, webrtc::PeerConnectionInterface::RTCOfferAnswerOptions());
  }
}
void P2PPeerConnectionChannel::CreateAnswer() {
  // LS_INFO (elevated to LS_ERROR — see file header note)
  RTC_LOG(LS_ERROR) << "[CONN-DIAG] event=create_answer peerid=" << remote_id_;
  // Get reference so peer_connection_ is not deleted before calling CreateAnswer
  rtc::scoped_refptr<webrtc::PeerConnectionInterface> temp_pc_ = GetPeerConnectionRef();
  scoped_refptr<FunctionalCreateSessionDescriptionObserver> observer =
      FunctionalCreateSessionDescriptionObserver::Create(
          std::bind(
              &P2PPeerConnectionChannel::OnCreateSessionDescriptionSuccess,
              this, std::placeholders::_1),
          std::bind(
              &P2PPeerConnectionChannel::OnCreateSessionDescriptionFailure,
              this, std::placeholders::_1));
  if (temp_pc_) {
    temp_pc_->CreateAnswer(
        observer, webrtc::PeerConnectionInterface::RTCOfferAnswerOptions());
  }
}
void P2PPeerConnectionChannel::SendSignalingMessage(
    const Json::Value& data,
    std::function<void()> on_success,
    std::function<void(std::unique_ptr<Exception>)> on_failure) {
  RTC_CHECK(signaling_sender_);
  std::string json_string = rtc::JsonValueToString(data);
  signaling_sender_->SendSignalingMessage(
      json_string, remote_id_, on_success,
      [=](std::unique_ptr<Exception> exception) {
        if (exception->Type() == ExceptionType::kP2PMessageTargetUnreachable) {
          remote_side_offline_ = true;
          ExceptionType type = exception->Type();
          std::string msg = exception->Message();
        }
        if (on_failure)
          on_failure(std::move(exception));
      });
}
void P2PPeerConnectionChannel::OnIncomingSignalingMessage(
    const std::string& message) {
  RTC_LOG(LS_INFO) << "OnIncomingMessage: " << message;
  RTC_DCHECK(!message.empty());
  Json::Reader reader;
  Json::Value json_message;
  if (!reader.parse(message, json_message)) {
    RTC_LOG(LS_WARNING) << "Cannot parse incoming message.";
    return;
  }
  std::string message_type;
  rtc::GetStringFromJsonObject(json_message, kMessageTypeKey, &message_type);
  if (message_type.empty()) {
    RTC_LOG(LS_WARNING) << "Cannot get type from incoming message.";
    return;
  }
  // LS_INFO (elevated to LS_ERROR — see file header note)
  RTC_LOG(LS_ERROR) << "[CONN-DIAG] event=incoming_message peerid=" << remote_id_
                    << " msg_type=" << message_type;
  if (message_type == kChatUserAgent) {
    // Send back user agent info once and only once
    {
      std::lock_guard<std::mutex> lock(stop_send_mutex_);
      if (!ua_sent_) {
        SendUaInfo();
        ua_sent_ = true;
        stop_send_needed_ = false;
      }
    }
    Json::Value ua;
    rtc::GetValueFromJsonObject(json_message, kMessageDataKey, &ua);
    OnMessageUserAgent(ua);
  } else if (message_type == kChatTrackSources) {
    Json::Value track_sources;
    rtc::GetValueFromJsonObject(json_message, kMessageDataKey, &track_sources);
    OnMessageTrackSources(track_sources);
  } else if (message_type == kChatStreamInfo) {
    Json::Value stream_info;
    rtc::GetValueFromJsonObject(json_message, kMessageDataKey, &stream_info);
    OnMessageStreamInfo(stream_info);
  } else if (message_type == kChatSignal) {
    Json::Value signal;
    rtc::GetValueFromJsonObject(json_message, kMessageDataKey, &signal);
    OnMessageSignal(signal);
  } else if (message_type == kChatTracksAdded) {
    Json::Value tracks;
    rtc::GetValueFromJsonObject(json_message, kMessageDataKey, &tracks);
    OnMessageTracksAdded(tracks);
  } else if (message_type == kChatClosed) {
    OnMessageStop();
  } else {
    RTC_LOG(LS_WARNING) << "Received unknown message type : " << message_type;
    return;
  }
}
void P2PPeerConnectionChannel::OnMessageUserAgent(Json::Value& ua) {
  // LS_INFO (elevated to LS_ERROR — see file header note)
  RTC_LOG(LS_ERROR) << "[CONN-DIAG] event=ua_received peerid=" << remote_id_
                   << " session_state=" << session_state_;
  HandleRemoteCapability(ua);
  switch (session_state_) {
    case kSessionStateReady:
    case kSessionStatePending:
      ChangeSessionState(kSessionStateMatched);
      break;
    default:
      RTC_LOG(LS_INFO)
          << "Ignore user agent information because already connected.";
  }
}
void P2PPeerConnectionChannel::OnMessageStop() {
  // LS_INFO (elevated to LS_ERROR — see file header note)
  RTC_LOG(LS_ERROR) << "[CONN-DIAG] event=Remote user stopped. peerid=" << remote_id_
                   << " session_state=" << session_state_;
  ClosePeerConnection();
  ChangeSessionState(kSessionStateReady);
}
void P2PPeerConnectionChannel::OnMessageSignal(Json::Value& message) {
  string type;
  string desc;
  rtc::GetStringFromJsonObject(message, kSessionDescriptionTypeKey, &type);
  // LS_INFO (elevated to LS_ERROR — see file header note)
  RTC_LOG(LS_ERROR) << "[CONN-DIAG] event=signal_received peerid=" << remote_id_
                   << " msg_type=" << type
                   << " session_state=" << session_state_;
  // Store reference so peer_connection_ is not deleted until function ends
  rtc::scoped_refptr<webrtc::PeerConnectionInterface> temp_pc_ = GetPeerConnectionRef();
  if (!temp_pc_) {
    RTC_LOG(LS_INFO) << "Peer connection closed, returning.";
    return;
  }

  if (type == "offer" || type == "answer") {
    if (type == "offer" && session_state_ == kSessionStateMatched) {
      ChangeSessionState(kSessionStateConnecting);
    }
    string sdp;
    if (!rtc::GetStringFromJsonObject(message, kSessionDescriptionSdpKey,
                                      &sdp)) {
      RTC_LOG(LS_WARNING) << "Cannot parse received sdp.";
      return;
    }
    std::unique_ptr<webrtc::SessionDescriptionInterface> desc(
        webrtc::CreateSessionDescription(type, sdp, nullptr));
    if (!desc) {
      RTC_LOG(LS_ERROR) << "[CONN-DIAG][ERROR] event=Failed to create session description. peerid=" << remote_id_
                        << " msg_type=" << type;
      return;
    }
    if (type == "offer" && temp_pc_ && temp_pc_->signaling_state() != webrtc::PeerConnectionInterface::kStable) {
      // LS_INFO (elevated to LS_ERROR — see file header note)
      RTC_LOG(LS_ERROR) << "[CONN-DIAG] event=sdp_offer_queued peerid=" << remote_id_
                        << " signaling_state=" << static_cast<int>(temp_pc_->signaling_state());
      pending_remote_sdp_ = std::move(desc);
    } else {
      scoped_refptr<FunctionalSetRemoteDescriptionObserver> observer =
          FunctionalSetRemoteDescriptionObserver::Create(std::bind(
              &P2PPeerConnectionChannel::OnSetRemoteDescriptionComplete, this,
              std::placeholders::_1));
      std::string sdp_string;
      if (!desc->ToString(&sdp_string)) {
        RTC_LOG(LS_ERROR) << "[CONN-DIAG][ERROR] event=Error parsing local description. peerid=" << remote_id_
                          << " msg_type=" << type;
        RTC_DCHECK(false);
      }
      std::vector<AudioCodec> audio_codecs;
      for (auto& audio_enc_param : configuration_.audio) {
        audio_codecs.push_back(audio_enc_param.codec.name);
      }
      sdp_string = SdpUtils::SetPreferAudioCodecs(sdp_string, audio_codecs);
      std::vector<VideoCodec> video_codecs;
      for (auto& video_enc_param : configuration_.video) {
        video_codecs.push_back(video_enc_param.codec.name);
      }
      sdp_string = SdpUtils::SetPreferVideoCodecs(sdp_string, video_codecs);
      std::unique_ptr<webrtc::SessionDescriptionInterface> new_desc(
          webrtc::CreateSessionDescription(desc->type(), sdp_string, nullptr));
      // Synchronous call. After done, will invoke OnSetRemoteDescription. If
      // remote sent an offer, we create answer for it.
      // LS_INFO (elevated to LS_ERROR — see file header note)
      RTC_LOG(LS_ERROR) << "[CONN-DIAG] event=set_remote_description peerid=" << remote_id_
                       << " msg_type=" << type;
      temp_pc_->SetRemoteDescription(std::move(new_desc), observer);
      pending_remote_sdp_.reset();
    }
  } else if (type == "candidates") {
    // LS_INFO (elevated to LS_ERROR — see file header note)
    RTC_LOG(LS_ERROR) << "[CONN-DIAG][ICE] event=remote_candidate_received peerid=" << remote_id_;
    string sdp_mid;
    string candidate;
    int sdp_mline_index;
    rtc::GetStringFromJsonObject(message, kIceCandidateSdpMidKey, &sdp_mid);
    rtc::GetStringFromJsonObject(message, kIceCandidateSdpNameKey, &candidate);
    rtc::GetIntFromJsonObject(message, kIceCandidateSdpMLineIndexKey,
                            &sdp_mline_index);
    webrtc::IceCandidateInterface* ice_candidate = webrtc::CreateIceCandidate(
        sdp_mid, sdp_mline_index, candidate, nullptr);
    if (temp_pc_->remote_description()){
      if (!temp_pc_->AddIceCandidate(ice_candidate)) {
        RTC_LOG(LS_WARNING) << "Failed to add remote candidate.";
      }
    } else{
      rtc::CritScope cs(&pending_remote_candidates_crit_);
      pending_remote_candidates_.push_back(
          std::unique_ptr<webrtc::IceCandidateInterface>(ice_candidate));
      RTC_LOG(LS_INFO) << "Remote candidate is stored because remote "
                             "session description is missing.";
    }
  }
}
void P2PPeerConnectionChannel::OnMessageTracksAdded(
    Json::Value& stream_tracks) {
  // LS_INFO (elevated to LS_ERROR — see file header note)
  RTC_LOG(LS_ERROR) << "[CONN-DIAG] event=tracks_added_ack peerid=" << remote_id_
                   << " track_count=" << stream_tracks.size();
  // Find the streams with track information, and add them to published stream
  // list.
  for (Json::Value::ArrayIndex idx = 0; idx != stream_tracks.size(); idx++) {
    std::string track_id = stream_tracks[idx].asString();
    std::lock_guard<std::mutex> lock(local_stream_tracks_info_mutex_);
    if (local_stream_tracks_info_.find(track_id) !=
        local_stream_tracks_info_.end()) {
      std::string stream_label = local_stream_tracks_info_[track_id];
      {
        std::lock_guard<std::mutex> lock(published_streams_mutex_);
        auto it = published_streams_.find(stream_label);
        if (it == published_streams_.end())
          published_streams_.insert(stream_label);
        auto it_publishing = publishing_streams_.find(stream_label);
        if (it_publishing != publishing_streams_.end())
          publishing_streams_.erase(it_publishing);
      }
    }
  }
}

void P2PPeerConnectionChannel::OnMessageTrackSources(
    Json::Value& track_sources) {
  string id;
  string source;
  for (Json::Value::ArrayIndex idx = 0; idx != track_sources.size(); idx++) {
    rtc::GetStringFromJsonObject(track_sources[idx], kTrackIdKey, &id);
    rtc::GetStringFromJsonObject(track_sources[idx], kTrackSourceKey, &source);
    // Track source information collect.
    std::pair<std::string, std::string> track_source_info;
    track_source_info = std::make_pair(id, source);
    rtc::CritScope cs(&remote_track_source_info_crit_);
    remote_track_source_info_.insert(track_source_info);
  }
}
void P2PPeerConnectionChannel::OnMessageStreamInfo(Json::Value& stream_info) {
  // Stream information is useless in native layer.
}
void P2PPeerConnectionChannel::OnSignalingChange(
    PeerConnectionInterface::SignalingState new_state) {
  static const char* kSigStateNames[] = {
    "kStable","kHaveLocalOffer","kHaveLocalPrAnswer","kHaveRemoteOffer","kHaveRemotePrAnswer","kClosed"
  };
  const char* state_name = (new_state >= 0 && new_state <= 5) ? kSigStateNames[new_state] : "unknown";
  // LS_INFO (elevated to LS_ERROR — see file header note)
  RTC_LOG(LS_ERROR) << "[CONN-DIAG] event=signaling_state peerid=" << remote_id_
                   << " state=" << state_name << " (" << new_state << ")";

  rtc::scoped_refptr<webrtc::PeerConnectionInterface> temp_pc_ = GetPeerConnectionRef();
  if (!temp_pc_) {
    RTC_LOG(LS_INFO) << "Peer connection closed, returning.";
    ClearPendingStreams();
    return;
  }

  switch (new_state) {
    case PeerConnectionInterface::SignalingState::kStable:
      if (pending_remote_sdp_) {
        // LS_INFO (elevated to LS_ERROR — see file header note)
        RTC_LOG(LS_ERROR) << "[CONN-DIAG] event=retrying_queued_sdp peerid=" << remote_id_;
        scoped_refptr<FunctionalSetRemoteDescriptionObserver> observer =
            FunctionalSetRemoteDescriptionObserver::Create(std::bind(
                &P2PPeerConnectionChannel::OnSetRemoteDescriptionComplete, this,
                std::placeholders::_1));
        std::string sdp_string;
        if (!pending_remote_sdp_->ToString(&sdp_string)) {
          RTC_LOG(LS_ERROR) << "[CONN-DIAG][ERROR] event=Error parsing local description. peerid=" << remote_id_
                            << " msg_type=queued_offer";
          RTC_DCHECK(false);
        }
        std::vector<AudioCodec> audio_codecs;
        for (auto& audio_enc_param : configuration_.audio) {
          audio_codecs.push_back(audio_enc_param.codec.name);
        }
        sdp_string = SdpUtils::SetPreferAudioCodecs(sdp_string, audio_codecs);
        std::vector<VideoCodec> video_codecs;
        for (auto& video_enc_param : configuration_.video) {
          video_codecs.push_back(video_enc_param.codec.name);
        }
        sdp_string = SdpUtils::SetPreferVideoCodecs(sdp_string, video_codecs);
        std::unique_ptr<webrtc::SessionDescriptionInterface> new_desc(
            webrtc::CreateSessionDescription(pending_remote_sdp_->type(),
                                             sdp_string, nullptr));
        pending_remote_sdp_.reset();
        temp_pc_->SetRemoteDescription(std::move(new_desc), observer);
      } else {
        // Post DrainPendingStreams asynchronously so AddTrack() is not called
        // from within the WebRTC signaling callback. Calling AddTrack() from
        // within OnSignalingChange causes WebRTC to produce an offer with an
        // empty a=msid-semantic, preventing the video send stream from being
        // activated (AddOrUpdateSink never called on the video source).
        event_queue_->PostTask([this] { DrainPendingStreams(); });
      }
      DrainPendingRemoteCandidates();
      break;
    case PeerConnectionInterface::SignalingState::kHaveRemoteOffer:
      DrainPendingRemoteCandidates();
      break;
    default:
      break;
  }
}
void P2PPeerConnectionChannel::OnAddStream(
    rtc::scoped_refptr<MediaStreamInterface> stream) {
  Json::Value stream_tracks;
  {
    rtc::CritScope cs(&remote_track_source_info_crit_);
    for (const auto& track : stream->GetAudioTracks()) {
      stream_tracks.append(track->id());
    }
    for (const auto& track : stream->GetVideoTracks()) {
      stream_tracks.append(track->id());
    }
  }
  std::shared_ptr<RemoteStream> remote_stream(
      new RemoteStream(stream, remote_id_));
  EventTrigger::OnEvent1<P2PPeerConnectionChannelObserver*,
                         std::allocator<P2PPeerConnectionChannelObserver*>,
                         void (owt::p2p::P2PPeerConnectionChannelObserver::*)(
                             std::shared_ptr<RemoteStream>),
                         std::shared_ptr<RemoteStream>>(
      observers_, event_queue_,
      &P2PPeerConnectionChannelObserver::OnStreamAdded, remote_stream);
  remote_streams_[stream->id()] = remote_stream;
  // Send the ack for the newly added stream tracks.
  Json::Value json_tracks;
  json_tracks[kMessageTypeKey] = kChatTracksAdded;
  json_tracks[kMessageDataKey] = stream_tracks;
  SendSignalingMessage(json_tracks);
}
void P2PPeerConnectionChannel::OnRemoveStream(
    rtc::scoped_refptr<MediaStreamInterface> stream) {
  if (remote_streams_.find(stream->id()) == remote_streams_.end()) {
    RTC_LOG(LS_WARNING) << "Remove an invalid stream.";
    RTC_DCHECK(false);
    return;
  }
  std::shared_ptr<RemoteStream> remote_stream = remote_streams_[stream->id()];
  remote_stream->TriggerOnStreamEnded();
  remote_streams_.erase(stream->id());
  rtc::CritScope cs(&remote_track_source_info_crit_);
  for (const auto& track : stream->GetAudioTracks())
    remote_track_source_info_.erase(track->id());
  for (const auto& track : stream->GetVideoTracks())
    remote_track_source_info_.erase(track->id());
}
void P2PPeerConnectionChannel::OnDataChannel(
    rtc::scoped_refptr<webrtc::DataChannelInterface> data_channel) {
  // If a new data channel is create, delete the old one to save resource.
  // Currently only one data channel for one connection. If we are going to
  // support multiple data channels(one for text, one for large files), replace
  // |data_channel_| with a map.
  if (data_channel_) {
    data_channel_->UnregisterObserver();
  }
  data_channel_ = data_channel;
  data_channel_->RegisterObserver(this);
}
void P2PPeerConnectionChannel::OnNegotiationNeeded() {
  rtc::scoped_refptr<webrtc::PeerConnectionInterface> temp_pc_neg_ = GetPeerConnectionRef();
  int sig_state = temp_pc_neg_ ? static_cast<int>(temp_pc_neg_->signaling_state()) : -1;
  // LS_INFO (elevated to LS_ERROR — see file header note)
  RTC_LOG(LS_ERROR) << "[CONN-DIAG] event=negotiation_needed peerid=" << remote_id_
                   << " signaling_state=" << sig_state;
  rtc::scoped_refptr<webrtc::PeerConnectionInterface> temp_pc_ = GetPeerConnectionRef();
  if (temp_pc_ && temp_pc_->signaling_state() == PeerConnectionInterface::SignalingState::kStable) {
    CreateOffer();
  } else if (temp_pc_) {
    negotiation_needed_ = true;
  }
}
void P2PPeerConnectionChannel::OnRenegotiationNeeded() {
  // LS_INFO (elevated to LS_ERROR — see file header note)
  RTC_LOG(LS_ERROR) << "[CONN-DIAG] event=renegotiation_needed peerid=" << remote_id_;
  CreateOffer();
}

void P2PPeerConnectionChannel::OnIceConnectionChange(
    PeerConnectionInterface::IceConnectionState new_state) {
  static const char* kIceConnStateNames[] = {
    "New","Checking","Connected","Completed","Failed","Disconnected","Closed","Max"
  };
  const char* ice_conn_name = (new_state >= 0 && new_state <= 7) ? kIceConnStateNames[new_state] : "unknown";
  // LS_INFO (elevated to LS_ERROR — see file header note)
  RTC_LOG(LS_ERROR) << "[CONN-DIAG][ICE] event=IceConnectionState peerid=" << remote_id_
                   << " shard=" << FactoryShardIndex()
                   << " state=" << ice_conn_name << " (" << new_state << ")";
  switch (new_state) {
    case webrtc::PeerConnectionInterface::kIceConnectionConnected:
    case webrtc::PeerConnectionInterface::kIceConnectionCompleted:
      ChangeSessionState(kSessionStateConnected);
      // reset |last_disconnect_|.
      {
        std::lock_guard<std::mutex> lock(last_disconnect_mutex_);
        last_disconnect_ =
            std::chrono::time_point<std::chrono::system_clock>::max();
      }
      DrainPendingStreams();
      break;
    case webrtc::PeerConnectionInterface::kIceConnectionDisconnected:
      // LS_INFO (elevated to LS_ERROR — see file header note)
      RTC_LOG(LS_ERROR) << "[CONN-DIAG][ICE] event=disconnected peerid=" << remote_id_;
      // {
      //   std::lock_guard<std::mutex> lock(last_disconnect_mutex_);
      //   last_disconnect_ = std::chrono::system_clock::now();
      // }

 //      // Check state after a period of time.
 //      std::thread([this]() {
 //        // Extends lifetime of this with ref until detached thread exits.
	// auto ref = shared_from_this();
 //        std::this_thread::sleep_for(std::chrono::seconds(reconnect_timeout_));
	// int secs_since_disconnect = 0;
	// {
	//   std::lock_guard<std::mutex> lock(last_disconnect_mutex_);
 //          if (last_disconnect_ != std::chrono::time_point<std::chrono::system_clock>::max()) {
	//     secs_since_disconnect = std::chrono::duration_cast<std::chrono::seconds>(
	// 	std::chrono::system_clock::now() - last_disconnect_).count();
	//   }
	// }
	// if (secs_since_disconnect >= reconnect_timeout_) {
 //          RTC_LOG(LS_ERROR) << "Detect reconnection failed, stop this session.";
 //          Stop(nullptr, nullptr);
 //        } else {
 //          RTC_LOG(LS_ERROR) << "Detect reconnection succeed.";
 //        }
 //      }).detach();
      break;
    case webrtc::PeerConnectionInterface::kIceConnectionClosed:
      CleanLastPeerConnection();
      break;
    case webrtc::PeerConnectionInterface::kIceConnectionFailed:
      RTC_LOG(LS_ERROR) << "[CONN-DIAG][ICE][WARN] event=ice_failed peerid=" << remote_id_
                        << " remote_streams_count=" << remote_streams_.size();
      for (std::unordered_map<std::string,
                              std::shared_ptr<RemoteStream>>::iterator it =
               remote_streams_.begin();
           it != remote_streams_.end(); it++)
        it->second->TriggerOnStreamEnded();
      remote_streams_.clear();
      {
        rtc::CritScope cs(&remote_track_source_info_crit_);
        remote_track_source_info_.clear();
      }
      break;
    default:
      break;
  }
}
void P2PPeerConnectionChannel::OnIceGatheringChange(
    PeerConnectionInterface::IceGatheringState new_state) {
  static const char* kGatherStateNames[] = {"kIceGatheringNew","kIceGatheringGathering","kIceGatheringComplete"};
  const char* gs_name = (new_state >= 0 && new_state <= 2) ? kGatherStateNames[new_state] : "unknown";
  // LS_INFO (elevated to LS_ERROR — see file header note)
  RTC_LOG(LS_ERROR) << "[CONN-DIAG][ICE] event=gathering_state peerid=" << remote_id_
                   << " state=" << gs_name << " (" << new_state << ")";
}
void P2PPeerConnectionChannel::OnIceCandidate(
    const webrtc::IceCandidateInterface* candidate) {
  // LS_INFO (elevated to LS_ERROR — see file header note)
  RTC_LOG(LS_ERROR) << "[CONN-DIAG][ICE] event=local_candidate peerid=" << remote_id_
                   << " sdp_mid=" << candidate->sdp_mid()
                   << " type=" << candidate->candidate().type();
  Json::Value signal;
  signal[kSessionDescriptionTypeKey] = "candidates";
  signal[kIceCandidateSdpMLineIndexKey] = candidate->sdp_mline_index();
  signal[kIceCandidateSdpMidKey] = candidate->sdp_mid();
  string sdp;
  if (!candidate->ToString(&sdp)) {
    RTC_LOG(LS_ERROR) << "[CONN-DIAG][ICE][ERROR] event=Failed to serialize candidate. peerid=" << remote_id_;
    return;
  }
  signal[kIceCandidateSdpNameKey] = sdp;
  Json::Value json;
  json[kMessageTypeKey] = kChatSignal;
  json[kMessageDataKey] = signal;
  SendSignalingMessage(json);
}
// AMBIENT: Fires when ICE nominates a candidate pair, and again whenever the
// selected pair changes mid-call (e.g. srflx -> relay failover). This is the
// only place that reports the path media is ACTUALLY using; GetConnectionStats
// gives a snapshot, this gives the transitions. remote_id_ is the peerid.
// Candidate::type() uses WebRTC internal names: local(host)/stun(srflx)/relay/prflx.
// LS_ERROR (not LS_INFO): the appliance sets owt log severity to kError, so
// INFO/WARNING are filtered out. Log at ERROR so this always emits.
void P2PPeerConnectionChannel::OnIceSelectedCandidatePairChanged(
    const cricket::CandidatePairChangeEvent& event) {
  const cricket::Candidate& local = event.selected_candidate_pair.local;
  const cricket::Candidate& remote = event.selected_candidate_pair.remote;
  // LS_INFO (elevated to LS_ERROR — see file header note)
  RTC_LOG(LS_ERROR) << "[CONN-DIAG][ICE] event=selected_pair_changed peerid=" << remote_id_
                    << " local=" << local.type() << "://" << local.address().ToString()
                    << " remote=" << remote.type() << "://" << remote.address().ToString()
                    << " local_protocol=" << local.protocol()
                    << " remote_relay_protocol=" << remote.relay_protocol()
                    << " is_relay="
                    << ((local.type() == "relay" || remote.type() == "relay")
                            ? "true"
                            : "false")
                    << " reason=" << event.reason;
}
void P2PPeerConnectionChannel::OnCreateSessionDescriptionSuccess(
    webrtc::SessionDescriptionInterface* desc) {
  // LS_INFO (elevated to LS_ERROR — see file header note)
  RTC_LOG(LS_ERROR) << "[CONN-DIAG] event=sdp_created peerid=" << remote_id_
                   << " type=" << desc->type();
  // Snapshot instead of checking ended_ and then reading peer_connection_:
  // a close on another thread between the two would leave a null member.
  rtc::scoped_refptr<webrtc::PeerConnectionInterface> temp_pc_ = GetPeerConnectionRef();
  if (!temp_pc_) { return; }
  scoped_refptr<FunctionalSetSessionDescriptionObserver> observer =
      FunctionalSetSessionDescriptionObserver::Create(
          std::bind(
              &P2PPeerConnectionChannel::OnSetLocalSessionDescriptionSuccess,
              this),
          std::bind(
              &P2PPeerConnectionChannel::OnSetLocalSessionDescriptionFailure,
              this, std::placeholders::_1));
  temp_pc_->SetLocalDescription(observer);
}
void P2PPeerConnectionChannel::OnCreateSessionDescriptionFailure(
    const std::string& error) {
  RTC_LOG(LS_ERROR) << "[CONN-DIAG][ERROR] event=Create sdp failed. peerid=" << remote_id_
                   << " err=" << error;
  Stop(nullptr, nullptr);
}
void P2PPeerConnectionChannel::OnSetLocalSessionDescriptionSuccess() {
  // LS_INFO (elevated to LS_ERROR — see file header note)
  RTC_LOG(LS_ERROR) << "[CONN-DIAG] event=set_local_sdp_success peerid=" << remote_id_;
  {
    std::lock_guard<std::mutex> lock(is_creating_offer_mutex_);
    is_creating_offer_ = false;
  }
  rtc::scoped_refptr<webrtc::PeerConnectionInterface> temp_pc_ = GetPeerConnectionRef();
  if (!temp_pc_)
  {
    RTC_LOG(LS_INFO) << "Peer connection is closed, returning.";
    return;
  }
  // Setting maximum bandwidth here. Both calls use temp_pc_, never the
  // peer_connection_ member: ClosePeerConnection() can clear the member from a
  // pool thread at any point after the check above, and LocalDescription()'s
  // RTC_CHECK(peer_connection_) would then abort the process.
  ApplyBitrateSettings(temp_pc_);
  auto desc = temp_pc_->local_description();
  if (!desc) {
    RTC_LOG(LS_ERROR) << "[CONN-DIAG][WARN] event=local_description_missing peerid=" << remote_id_;
    return;
  }
  string sdp;
  desc->ToString(&sdp);
  Json::Value signal;
  signal[kSessionDescriptionTypeKey] = desc->type();
  signal[kSessionDescriptionSdpKey] = sdp;
  Json::Value json;
  json[kMessageTypeKey] = kChatSignal;
  json[kMessageDataKey] = signal;
  // The fourth signaling message of SDP to remote peer.
  SendSignalingMessage(json);
}
void P2PPeerConnectionChannel::OnSetLocalSessionDescriptionFailure(
    const std::string& error) {
  RTC_LOG(LS_ERROR) << "[CONN-DIAG][ERROR] event=Set local sdp failed. peerid=" << remote_id_
                   << " err=" << error;
  Stop(nullptr, nullptr);
}
void P2PPeerConnectionChannel::OnSetRemoteSessionDescriptionSuccess() {
  rtc::scoped_refptr<webrtc::PeerConnectionInterface> temp_pc_ = GetPeerConnectionRef();
  if (!temp_pc_) { return; }
  // LS_INFO (elevated to LS_ERROR — see file header note)
  RTC_LOG(LS_ERROR) << "[CONN-DIAG] event=set_remote_sdp_success peerid=" << remote_id_
                   << " session_state=" << session_state_;
  // The base class reads peer_connection_ directly, which a concurrent close
  // can clear; this is the same logic on the snapshot.
  const webrtc::SessionDescriptionInterface* remote = temp_pc_->remote_description();
  if (remote && remote->type() == "offer") {
    CreateAnswer();
  }
}
void P2PPeerConnectionChannel::OnSetRemoteSessionDescriptionFailure(
    const std::string& error) {
  RTC_LOG(LS_ERROR) << "[CONN-DIAG][ERROR] event=Set remote sdp failed. peerid=" << remote_id_
                   << " err=" << error;
  std::cout << "Set remote_sdp FAILED" << std::endl << std::endl;
  Stop(nullptr, nullptr);
}
bool P2PPeerConnectionChannel::CheckNullPointer(
    uintptr_t pointer,
    std::function<void(std::unique_ptr<Exception>)> on_failure) {
  if (pointer)
    return true;
  if (on_failure != nullptr) {
    std::unique_ptr<Exception> e(new Exception(
        ExceptionType::kP2PClientInvalidArgument, "Nullptr is not allowed."));
    on_failure(std::move(e));
  }
  return false;
}

void P2PPeerConnectionChannel::TriggerOnStopped() {
  for (std::vector<P2PPeerConnectionChannelObserver*>::iterator it =
       observers_.begin(); it != observers_.end(); it++) {
    (*it)->OnStopped(remote_id_);
  }
}

void P2PPeerConnectionChannel::CleanLastPeerConnection() {
  pending_remote_sdp_.reset();
  negotiation_needed_ = false;
  {
    std::lock_guard<std::mutex> lock(last_disconnect_mutex_);
    last_disconnect_ = std::chrono::time_point<std::chrono::system_clock>::max();
  }
}
void P2PPeerConnectionChannel::Unpublish(
    std::shared_ptr<LocalStream> stream,
    std::function<void()> on_success,
    std::function<void(std::unique_ptr<Exception>)> on_failure) {
  rtc::scoped_refptr<webrtc::PeerConnectionInterface> temp_pc_ = GetPeerConnectionRef();
  if (!temp_pc_) {
    RTC_LOG(LS_INFO) << "Peer connection closed, returning.";
    // Skip on_success callback because technically we did not unpublish anything.
    ClearPendingStreams();
    if (on_failure) {
      std::unique_ptr<Exception> e(
          new Exception(ExceptionType::kP2PClientRemoteNotExisted,
                        "Peer connection closed."));
      on_failure(std::move(e));
    }
    return;
  }

  if (!CheckNullPointer((uintptr_t)stream.get(), on_failure)) {
    RTC_LOG(LS_WARNING) << "Local stream cannot be nullptr.";
    return;
  }
  // if (!remote_side_supports_remove_stream_) {
  //   if (on_failure != nullptr) {
  //     RTC_LOG(LS_WARNING) << "Remote side does not support removeStream.";
  //     std::unique_ptr<Exception> e(
  //         new Exception(ExceptionType::kP2PClientUnsupportedMethod,
  //                       "Remote side does not support unpublish."));
  //     on_failure(std::move(e));
  //   }
  //   return;
  // }
  RTC_CHECK(stream->MediaStream());
  // Calling MediaStream->id() runs on signaling_thread, so must be outside locks.
  std::string stream_id = stream->MediaStream()->id();
  {
    std::lock_guard<std::mutex> lock(published_streams_mutex_);
    auto it = published_streams_.find(stream_id);
    if (it == published_streams_.end()) {
      // if (on_failure) {
      //   std::unique_ptr<Exception> e(
      //       new Exception(ExceptionType::kP2PClientInvalidArgument,
      //                     "The stream is not published."));
      //   on_failure(std::move(e));
      // }
      // return;
      // LS_INFO (elevated to LS_ERROR — see file header note)
      RTC_LOG(LS_ERROR) << "[CONN-DIAG] event=Did not find published stream. peerid=" << remote_id_;
    } else {
      // LS_INFO (elevated to LS_ERROR — see file header note)
      RTC_LOG(LS_ERROR) << "[CONN-DIAG] event=Found published stream. peerid=" << remote_id_;
      published_streams_.erase(it);
    }
  }
  {
    std::lock_guard<std::mutex> lock(pending_unpublish_streams_mutex_);
    pending_unpublish_streams_.push_back(stream);
  }
  if (on_success) {
    on_success();
  }
  DrainPendingStreams();
}

void P2PPeerConnectionChannel::UnpublishBatch(std::vector<std::shared_ptr<LocalStream>> streams,
    std::function<void()> on_success,
    std::function<void(std::unique_ptr<Exception>)> on_failure) {
  rtc::scoped_refptr<webrtc::PeerConnectionInterface> temp_pc_ = GetPeerConnectionRef();
  if (!temp_pc_) {
    RTC_LOG(LS_INFO) << "Peer connection closed, returning.";
    // Skip on_success callback because technically we did not unpublish anything.
    ClearPendingStreams();
    if (on_failure) {
      std::unique_ptr<Exception> e(
          new Exception(ExceptionType::kP2PClientRemoteNotExisted,
                        "Peer connection closed."));
      on_failure(std::move(e));
    }
    return;
  }

  for (auto stream : streams) {
    if (!CheckNullPointer((uintptr_t)stream.get(), on_failure)) {
      RTC_LOG(LS_WARNING) << "Local stream cannot be nullptr. Continuing";
      continue;
    }

    RTC_CHECK(stream->MediaStream());
    // Calling MediaStream->id() runs on signaling_thread, so must be outside locks.
    std::string stream_id = stream->MediaStream()->id();
    {
      std::lock_guard<std::mutex> lock(published_streams_mutex_);
      auto it = published_streams_.find(stream_id);
      if (it == published_streams_.end()) {
        RTC_LOG(LS_ERROR) << "Did not find published stream.";
      } else {
        RTC_LOG(LS_ERROR) << "Found published stream.";
        published_streams_.erase(it);
      }
    }
    {
      std::lock_guard<std::mutex> lock(pending_unpublish_streams_mutex_);
      pending_unpublish_streams_.push_back(stream);
    }
    if (on_success) {
      on_success();
    }
  }
  DrainPendingStreams();
}

void P2PPeerConnectionChannel::Stop(
    std::function<void()> on_success,
    std::function<void(std::unique_ptr<Exception>)> on_failure) {
  // LS_INFO (elevated to LS_ERROR — see file header note)
  RTC_LOG(LS_ERROR) << "[CONN-DIAG] event=stop_called peerid=" << remote_id_
                   << " session_state=" << session_state_;
  switch (session_state_) {
    case kSessionStateConnecting:
    case kSessionStateConnected:
    case kSessionStateMatched:
    case kSessionStateOffered:

      SendStop(nullptr, nullptr);
      ClosePeerConnection();
      {
        std::lock_guard<std::mutex> lock(stop_send_mutex_);
        stop_send_needed_ = false;
      }
      ChangeSessionState(kSessionStateReady);
      break;
    default:
      if (on_failure != nullptr) {
        std::unique_ptr<Exception> e(
            new Exception(ExceptionType::kP2PClientInvalidState,
                          "Cannot stop a session haven't started."));
        on_failure(std::move(e));
      }
      return;
  }
  if (on_success != nullptr) {
    on_success();
  }
}
void P2PPeerConnectionChannel::GetConnectionStats(
    std::function<void(std::shared_ptr<ConnectionStats>)> on_success,
    std::function<void(std::unique_ptr<Exception>)> on_failure) {
  rtc::scoped_refptr<webrtc::PeerConnectionInterface> temp_pc_ = GetPeerConnectionRef();
  if (on_success == nullptr) {
    if (on_failure != nullptr) {
      std::unique_ptr<Exception> e(
          new Exception(ExceptionType::kP2PClientInvalidArgument,
                        "on_success cannot be nullptr. Please provide "
                        "on_success to get connection stats data."));
      on_failure(std::move(e));
    }
    return;
  }
  rtc::scoped_refptr<FunctionalStatsObserver> observer =
      FunctionalStatsObserver::Create(std::move(on_success));
  if (temp_pc_) {
    temp_pc_->GetStats(
      observer, nullptr,
      webrtc::PeerConnectionInterface::kStatsOutputLevelStandard);
  }
}

void P2PPeerConnectionChannel::GetConnectionStats(
    std::function<void(std::shared_ptr<RTCStatsReport>)> on_success,
    std::function<void(std::unique_ptr<Exception>)> on_failure) {
  rtc::scoped_refptr<webrtc::PeerConnectionInterface> temp_pc_ = GetPeerConnectionRef();
  if (on_success == nullptr) {
    if (on_failure != nullptr) {
      std::unique_ptr<Exception> e(
          new Exception(ExceptionType::kP2PClientInvalidArgument,
                        "on_success cannot be nullptr. Please provide "
                        "on_success to get connection stats data."));
      on_failure(std::move(e));
    }
    return;
  }
  rtc::scoped_refptr<FunctionalStandardRTCStatsCollectorCallback> observer =
      FunctionalStandardRTCStatsCollectorCallback::Create(
          std::move(on_success));
  if (temp_pc_) {
    temp_pc_->GetStats(observer);
  }
}

void P2PPeerConnectionChannel::GetStats(
    std::function<void(const webrtc::StatsReports& reports)> on_success,
    std::function<void(std::unique_ptr<Exception>)> on_failure) {
  rtc::scoped_refptr<webrtc::PeerConnectionInterface> temp_pc_ = GetPeerConnectionRef();
  if (on_success == nullptr) {
    if (on_failure != nullptr) {
      std::unique_ptr<Exception> e(
          new Exception(ExceptionType::kP2PClientInvalidArgument,
                        "on_success cannot be nullptr. Please provide "
                        "on_success to get connection stats data."));
      on_failure(std::move(e));
    }
    return;
  }
  if (session_state_ != kSessionStateConnected) {
    if (on_failure != nullptr) {
      std::unique_ptr<Exception> e(
          new Exception(ExceptionType::kP2PClientInvalidState,
                        "Cannot get connection stats in this state. Please "
                        "try it after connection is established."));
      on_failure(std::move(e));
    }
    return;
  }
  RTC_LOG(LS_INFO) << "Get native stats";
  rtc::scoped_refptr<FunctionalNativeStatsObserver> observer =
      FunctionalNativeStatsObserver::Create(std::move(on_success));
  if (temp_pc_) {
    temp_pc_->GetStats(
        observer, nullptr,
        webrtc::PeerConnectionInterface::kStatsOutputLevelStandard);
  }
}
bool P2PPeerConnectionChannel::HaveLocalOffer() {
  rtc::scoped_refptr<webrtc::PeerConnectionInterface> temp_pc_ = GetPeerConnectionRef();
  if (temp_pc_) {
    return temp_pc_->signaling_state() == webrtc::PeerConnectionInterface::kHaveLocalOffer;
  } else {
    return false;
  }
}
std::shared_ptr<LocalStream> P2PPeerConnectionChannel::GetLatestLocalStream() {
  return latest_local_stream_;
}
std::function<void()>
P2PPeerConnectionChannel::GetLatestPublishSuccessCallback() {
  return latest_publish_success_callback_;
}
std::function<void(std::unique_ptr<Exception>)>
P2PPeerConnectionChannel::GetLatestPublishFailureCallback() {
  return latest_publish_failure_callback_;
}
bool P2PPeerConnectionChannel::IsAbandoned() {
  return remote_side_offline_;
}
bool P2PPeerConnectionChannel::IsStale() {
  bool is_stale = false;
  rtc::scoped_refptr<webrtc::PeerConnectionInterface> temp_pc_ = GetPeerConnectionRef();
  if (temp_pc_) {
    auto now = std::chrono::system_clock::now();
    auto age = std::chrono::duration_cast<std::chrono::seconds>(now - created_time_).count();
    auto ice_state = temp_pc_->ice_connection_state();
    auto signaling_state = temp_pc_->signaling_state();
    is_stale = (age > kStaleThresholdSecs) &&
               ((ice_state == webrtc::PeerConnectionInterface::kIceConnectionNew)
                || ((ice_state == webrtc::PeerConnectionInterface::kIceConnectionFailed) &&
                   (signaling_state == webrtc::PeerConnectionInterface::kHaveLocalOffer)));
    // LS_INFO (elevated to LS_ERROR — see file header note)
    RTC_LOG(LS_ERROR) << "[CONN-DIAG] event=is_stale peerid=" << remote_id_
                      << " age_secs=" << age
                      << " ice_state=" << ice_state
                      << " signaling_state=" << signaling_state
                      << " is_stale=" << is_stale;
  } else {
    is_stale = true;
  }
  return is_stale;
}
void P2PPeerConnectionChannel::DrainPendingStreams() {
  RTC_LOG(LS_INFO) << "Draining pending stream";
  ChangeSessionState(kSessionStateConnecting);
  rtc::scoped_refptr<webrtc::PeerConnectionInterface> temp_pc_ = GetPeerConnectionRef();
  // Move contents of pending vectors to a temporary vector so
  // lock can be released before iterating over the streams.
  // First to publish the pending_publish_streams_ list.
  std::vector<std::shared_ptr<LocalStream>> publish_snapshot;
  {
    std::lock_guard<std::mutex> lock(pending_publish_streams_mutex_);
    for (auto it = pending_publish_streams_.begin();
         it != pending_publish_streams_.end(); ++it) {
      std::shared_ptr<LocalStream> stream = *it;
      publish_snapshot.push_back(stream);
    }
    pending_publish_streams_.clear();
  }
  // Then to unpublish the pending_unpublish_streams_ list.
  std::vector<std::shared_ptr<LocalStream>> unpublish_snapshot;
  {
    std::lock_guard<std::mutex> lock(pending_unpublish_streams_mutex_);
    for (auto it = pending_unpublish_streams_.begin();
         it != pending_unpublish_streams_.end(); ++it) {
      std::shared_ptr<LocalStream> stream = *it;
      unpublish_snapshot.push_back(stream);
    }
    pending_unpublish_streams_.clear();
  }
  // Snapshot vectors have no contention, safe to call webrtc methods.
  if (temp_pc_) {
    // Snapshot vector has no thread contention, safe to call webrtc methods.
    for (auto it = publish_snapshot.begin(); it != publish_snapshot.end(); ++it) {
      std::shared_ptr<LocalStream> stream = *it;

      // Skip publishing streams that will then be unpublished
      bool is_to_be_unpublished = false;
      for (auto& un_stream : unpublish_snapshot) {
        if (stream == un_stream) { // comparison of pointers;
          // LS_INFO (elevated to LS_ERROR — see file header note)
          RTC_LOG(LS_ERROR) << "[CONN-DIAG] event=Trying to Publish and Unpublish stream. peerid=" << remote_id_;
          is_to_be_unpublished = true;
          break;
        }
      }
      if (is_to_be_unpublished) continue;

      std::string audio_track_source = "mic";
      std::string video_track_source = "camera";
      if (stream->Source().audio == owt::base::AudioSourceInfo::kScreenCast) {
        audio_track_source = "screen-cast";
      }
      if (stream->Source().video == owt::base::VideoSourceInfo::kScreenCast) {
        video_track_source = "screen-cast";
      }
      // Collect stream and tracks information.
      rtc::scoped_refptr<webrtc::MediaStreamInterface> media_stream =
          stream->MediaStream();
      std::string stream_id = stream->Id();
      Json::Value track_info;
      Json::Value track_sources;
      Json::Value stream_tracks;
      Json::Value stream_sources;
      for (const auto& track : media_stream->GetAudioTracks()) {
        // Signaling.
        stream_tracks.append(track->id());
        stream_sources[kStreamAudioSourceKey] = audio_track_source;
        track_info[kTrackIdKey] = track->id();
        track_info[kTrackSourceKey] = audio_track_source;
        track_sources.append(track_info);
        temp_pc_->AddTrack(track, {stream_id});
      }
      for (const auto& track : media_stream->GetVideoTracks()) {
        // Signaling.
        stream_tracks.append(track->id());
        stream_sources[kStreamVideoSourceKey] = video_track_source;
        track_info[kTrackIdKey] = track->id();
        track_info[kTrackSourceKey] = video_track_source;
        track_sources.append(track_info);
        temp_pc_->AddTrack(track, {stream_id});
      }
      // The second signaling message of track sources to remote peer.
      Json::Value json_track_sources;
      json_track_sources[kMessageTypeKey] = kChatTrackSources;
      json_track_sources[kMessageDataKey] = track_sources;
      SendSignalingMessage(json_track_sources);
      // The third signaling message of stream information to remote peer.
      Json::Value json_stream_info;
      json_stream_info[kMessageTypeKey] = kChatStreamInfo;
      Json::Value stream_info;
      stream_info[kStreamIdKey] = media_stream->id();
      stream_info[kStreamTracksKey] = stream_tracks;
      stream_info[kStreamSourceKey] = stream_sources;
      json_stream_info[kMessageDataKey] = stream_info;
      SendSignalingMessage(json_stream_info);
    }
    for (auto it = unpublish_snapshot.begin(); it != unpublish_snapshot.end(); ++it) {
      std::shared_ptr<LocalStream> stream = *it;
      scoped_refptr<webrtc::MediaStreamInterface> media_stream =
          stream->MediaStream();
      RTC_CHECK(temp_pc_);
      // Hop to THIS peer's factory shard, not the Get() singleton: with more
      // than one shard, temp_pc_'s proxies are bound to its own shard's
      // signaling thread, so running the walk on another shard's thread would
      // marshal every proxy call and park two signaling threads on each other.
      rtc::Thread* signaling_thread =
          GlobalConfiguration::GetWebrtcMessageExecutionOptimizationEnabled()
              ? FactorySignalingThread()
              : nullptr;
      const bool hop = signaling_thread != nullptr && !signaling_thread->IsCurrent();

      size_t n_transceivers = 0;
      int scanned = 0, hit_index = -1;
      int trackless_before_hit = 0, stopped_before_hit = 0;

      // Every step here is a signaling proxy call, so off-thread each one marshals.
      // Running unpublish_track() on signaling_thread makes the whole walk a single hop.
      auto unpublish_track =
          [&](const rtc::scoped_refptr<webrtc::MediaStreamTrackInterface>& track) {
            RTC_DCHECK(signaling_thread != nullptr && signaling_thread->IsCurrent());
            // Per track, not cumulative: a miss must leave hit_index at -1 rather
            // than inheriting the previous track's hit.
            scanned = trackless_before_hit = stopped_before_hit = 0;
            hit_index = -1;
            const auto& transceivers = temp_pc_->GetTransceivers();
            n_transceivers = transceivers.size();
            int index = 0;
            for (auto& transceiver : transceivers) {
              const auto& ttrack = transceiver->sender()->track();
              if (ttrack == nullptr) {
                ++trackless_before_hit;
              }
              if (transceiver->stopped()) {
                ++stopped_before_hit;
              }
              if (ttrack != nullptr && ttrack->id() == track->id()) {
                hit_index = index;
                temp_pc_->RemoveTrack(transceiver->sender());
                transceiver->Stop();
                break;
              }
              ++index;
            }
            scanned = index;
          };

      // LS_INFO (elevated to LS_ERROR — see file header note)
      // TODO (atharva): Check if failed and stopped transceivers are 
      // growing at high rate and should we clean them up as well to 
      // reduce interations of for loop.
      auto log_unpublish = [&] {
        RTC_LOG(LS_ERROR) << "[CONN-DIAG] event=drain_unpublish peerid=" << remote_id_
                          << " on_signaling_thread="
                          << GlobalConfiguration::GetWebrtcMessageExecutionOptimizationEnabled()
                          << " transceivers=" << n_transceivers
                          << " scanned=" << scanned
                          << " hit_index=" << hit_index
                          << " trackless_before_hit=" << trackless_before_hit
                          << " stopped_before_hit=" << stopped_before_hit;
      };

      for (const auto& track : media_stream->GetAudioTracks()) {
        if (hop) {
          signaling_thread->Invoke<void>(RTC_FROM_HERE, [&] { unpublish_track(track); });
          log_unpublish();
          continue;
        }
        const auto& transceivers = temp_pc_->GetTransceivers();
        for (auto& transceiver : transceivers) {
          const auto& ttrack = transceiver->sender()->track();
          if (ttrack != nullptr && ttrack->id() == track->id()) {
            temp_pc_->RemoveTrack(transceiver->sender());
            transceiver->Stop();
            break;
          }
        }
      }
      for (const auto& track : media_stream->GetVideoTracks()) {
        if (hop) {
          signaling_thread->Invoke<void>(RTC_FROM_HERE, [&] { unpublish_track(track); });
          log_unpublish();
          continue;
        }
        const auto& transceivers = temp_pc_->GetTransceivers();
        for (auto& transceiver : transceivers) {
          const auto& ttrack = transceiver->sender()->track();
          if (ttrack != nullptr && ttrack->id() == track->id()) {
            temp_pc_->RemoveTrack(transceiver->sender());
            transceiver->Stop();
            break;
          }
        }
      }
    }
  }
  publish_snapshot.clear();
  unpublish_snapshot.clear();
}
void P2PPeerConnectionChannel::SendStop(
    std::function<void()> on_success,
    std::function<void(std::unique_ptr<Exception>)> on_failure) {
  RTC_LOG(LS_INFO) << "Send stop.";
  Json::Value json;
  json[kMessageTypeKey] = kChatClosed;
  SendSignalingMessage(json, on_success, on_failure);
}
// Only function that holds locks while calling WebRTC methods. Any deadlock is here.
void P2PPeerConnectionChannel::ClosePeerConnection() {
  // LS_INFO (elevated to LS_ERROR — see file header note)
  RTC_LOG(LS_ERROR) << "[CONN-DIAG] event=close_peer_connection peerid=" << remote_id_
                   << " shard=" << FactoryShardIndex()
                   << " already_ended=" << ended_;
  // Reference to peer connection  that outlives the scope of the locks.
  rtc::scoped_refptr<webrtc::PeerConnectionInterface> temp_pc_;
  rtc::scoped_refptr<webrtc::DataChannelInterface> temp_dc_;
  {
    std::lock_guard<std::mutex> lock(ended_mutex_);
    if (!ended_) {
      ended_ = true;
      temp_pc_ = peer_connection_;
      temp_dc_ = data_channel_;
      peer_connection_ = nullptr;
      data_channel_ = nullptr;
    }
  }
  if (temp_pc_) {
    temp_pc_->Close();
    {
      std::lock_guard<std::mutex> lock(pending_unpublish_streams_mutex_);
      pending_unpublish_streams_.clear();
    }
    {
      std::lock_guard<std::mutex> lock(pending_publish_streams_mutex_);
      pending_publish_streams_.clear();
    }
    {
      rtc::CritScope cs(&pending_remote_candidates_crit_);
      pending_remote_candidates_.clear();
    }
    TriggerOnStopped();
  }
}
void P2PPeerConnectionChannel::CheckWaitedList() {
  RTC_LOG(LS_INFO) << "CheckWaitedList";
  if (!pending_publish_streams_.empty() ||
      !pending_unpublish_streams_.empty()) {
    DrainPendingStreams();
  } else if (negotiation_needed_) {
    CreateOffer();
  }
}

void P2PPeerConnectionChannel::OnDataChannelStateChange() {
  if (data_channel_) {
    // LS_INFO (elevated to LS_ERROR — see file header note)
    RTC_LOG(LS_ERROR) << "[CONN-DIAG] event=datachannel_state peerid=" << remote_id_
                     << " state=" << data_channel_->state();
    if (data_channel_->state() == webrtc::DataChannelInterface::DataState::kOpen) {
      DrainPendingMessages();
    }
  }
}
void P2PPeerConnectionChannel::OnDataChannelMessage(
    const webrtc::DataBuffer& buffer) {
  if (buffer.binary) {
    RTC_LOG(LS_WARNING) << "Binary data is not supported.";
    return;
  }
  std::string data = std::string(buffer.data.data<char>(), buffer.data.size());
  // Parse the received message with its id and data.
  Json::Reader reader;
  Json::Value json_data;
  if (!reader.parse(data, json_data)) {
    RTC_LOG(LS_WARNING) << "Cannot parse incoming text message.";
    return;
  }
  std::string message_id;
  rtc::GetStringFromJsonObject(json_data, kTextMessageIdKey, &message_id);
  if (message_id.empty()) {
    RTC_LOG(LS_WARNING) << "Cannot get id from incoming text message.";
    return;
  }
  std::string message;
  rtc::GetStringFromJsonObject(json_data, kTextMessageDataKey, &message);
  if (message.empty()) {
    RTC_LOG(LS_WARNING) << "Cannot get content from incoming text message.";
    return;
  }
  // Send the ack for text message.
  if (!remote_side_ignores_datachannel_acks_) {
    Json::Value ack;
    ack[kMessageTypeKey] = kChatDataReceived;
    ack[kMessageDataKey] = message_id;
    SendSignalingMessage(ack);
  }
  // Deal with the received text message.
  for (std::vector<P2PPeerConnectionChannelObserver*>::iterator it =
           observers_.begin();
       it != observers_.end(); ++it) {
    (*it)->OnMessageReceived(remote_id_, message);
  }
}
void P2PPeerConnectionChannel::CreateDataChannel(const std::string& label) {
  webrtc::DataChannelInit config;
  data_channel_ = peer_connection_->CreateDataChannel(label, &config);
  if (data_channel_)
    data_channel_->RegisterObserver(this);
}
webrtc::DataBuffer P2PPeerConnectionChannel::CreateDataBuffer(
    const std::string& data) {
  rtc::CopyOnWriteBuffer buffer(data.c_str(), data.length());
  webrtc::DataBuffer data_buffer(buffer, false);
  return data_buffer;
}
void P2PPeerConnectionChannel::DrainPendingMessages() {
  std::vector<std::string> messages_snapshot;
  rtc::scoped_refptr<webrtc::DataChannelInterface> temp_dc_;
  {
    std::lock_guard<std::mutex> lock(ended_mutex_);
    if (!ended_) {
      temp_dc_ = data_channel_;
    }
  }
  if (temp_dc_) {
    std::lock_guard<std::mutex> lock(pending_messages_mutex_);
    RTC_LOG(LS_INFO) << "Draining pending messages. Message queue size: "
                   << pending_messages_.size();
    for (const auto& m : pending_messages_) {
      messages_snapshot.push_back(m);
    }
    pending_messages_.clear();

    // After releasing locks, safe to call Send
    for (const auto& msg : messages_snapshot) {
      temp_dc_->Send(CreateDataBuffer(msg));
    }
  }
}
void P2PPeerConnectionChannel::DrainPendingRemoteCandidates() {
  rtc::scoped_refptr<webrtc::PeerConnectionInterface> temp_pc_ = GetPeerConnectionRef();
  // If we didn't get a connection ref, that means that the connection already got closed
  // and pending remote candidates have already been cleared.
  if (temp_pc_ && temp_pc_->remote_description()) {
    rtc::CritScope cs(&pending_remote_candidates_crit_);
    // LS_INFO (elevated to LS_ERROR — see file header note)
    RTC_LOG(LS_ERROR) << "[CONN-DIAG][ICE] event=drain_pending_candidates peerid=" << remote_id_
                      << " count=" << pending_remote_candidates_.size();
    for (const auto& ice_candidate : pending_remote_candidates_) {
      if (!temp_pc_->AddIceCandidate(ice_candidate.get())) {
        RTC_LOG(LS_WARNING) << "Failed to add remote candidate.";
      }
    }
    pending_remote_candidates_.clear();
  }
}
Json::Value P2PPeerConnectionChannel::UaInfo() {
  Json::Value ua;
  // SDK info includes verison and type.
  Json::Value sdk;
  SysInfo sys_info = SysInfo::GetInstance();
  sdk[kUaSdkVersionKey] = sys_info.sdk.version;
  sdk[kUaSdkTypeKey] = sys_info.sdk.type;
  // Runtime values  with system information.
  Json::Value runtime;
  runtime[kUaRuntimeNameKey] = sys_info.runtime.name;
  runtime[kUaRuntimeVersionKey] = sys_info.runtime.version;
  // OS info includes OS name and OS version.
  Json::Value os;
  os[kUaOsNameKey] = sys_info.os.name;
  os[kUaOsVersionKey] = sys_info.os.version;
  // Capabilities and customized configuration
  // TODO: currently default to support Plan-B and stream removable.
  Json::Value capabilities;
  capabilities[kUaContinualGatheringKey] =
      (configuration_.continual_gathering_policy ==
       webrtc::PeerConnectionInterface::ContinualGatheringPolicy::
           GATHER_CONTINUALLY);
  capabilities[kUaUnifiedPlanKey] = true;
  capabilities[kUaStreamRemovableKey] = true;
  capabilities[kUaIgnoresDataChannelAcksKey] = true;
  ua[kUaSdkKey] = sdk;
  ua[kUaRuntimeKey] = runtime;
  ua[kUaOsKey] = os;
  ua[kUaCapabilitiesKey] = capabilities;
  return ua;
}
void P2PPeerConnectionChannel::HandleRemoteCapability(Json::Value& ua) {
  Json::Value capabilities;
  rtc::GetValueFromJsonObject(ua, kUaCapabilitiesKey, &capabilities);
  rtc::GetBoolFromJsonObject(capabilities, kUaContinualGatheringKey,
                             &remote_side_supports_continual_ice_gathering_);
  rtc::GetBoolFromJsonObject(capabilities, kUaUnifiedPlanKey,
                             &remote_side_supports_unified_plan_);
  remote_side_supports_plan_b_ = !remote_side_supports_unified_plan_;
  // Firefox is now on unified plan semantics, so supports removing streams.
  rtc::GetBoolFromJsonObject(capabilities, kUaIgnoresDataChannelAcksKey,
                             &remote_side_ignores_datachannel_acks_);
  remote_side_supports_remove_stream_ = true;
  RTC_LOG(LS_INFO) << "Remote side supports removing stream? "
                   << remote_side_supports_remove_stream_;
  RTC_LOG(LS_INFO) << "Remote side supports WebRTC Plan B? "
                   << remote_side_supports_plan_b_;
  RTC_LOG(LS_INFO) << "Remote side supports WebRTC Unified Plan?"
                   << remote_side_supports_unified_plan_;
  RTC_LOG(LS_INFO) << "Remote side ignores data channel acks?"
                   << remote_side_ignores_datachannel_acks_;
}
void P2PPeerConnectionChannel::SendUaInfo() {
  Json::Value json;
  json[kMessageTypeKey] = kChatUserAgent;
  Json::Value ua = UaInfo();
  json[kMessageDataKey] = ua;
  SendSignalingMessage(json);
}
}  // namespace p2p
}  // namespace owt
