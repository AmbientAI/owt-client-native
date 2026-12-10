// Copyright (C) <2018> Intel Corporation
//
// SPDX-License-Identifier: Apache-2.0
#include "talk/owt/sdk/base/peerconnectionchannel.h"
#include <vector>
#include "talk/owt/sdk/base/sdputils.h"
#include "owt/base/globalconfiguration.h"
#include "webrtc/rtc_base/logging.h"
#include "webrtc/rtc_base/thread.h"
using namespace rtc;
namespace owt {
namespace base {
static constexpr double kVideoBitratePriority = 1.0;                  // Equal across all tiles
PeerConnectionChannel::PeerConnectionChannel(
    PeerConnectionChannelConfiguration configuration)
    : configuration_(configuration),
      peer_connection_(nullptr),
      factory_(nullptr) {}

PeerConnectionChannel::~PeerConnectionChannel() {
  if (peer_connection_ != nullptr) {
    peer_connection_->Close();
    peer_connection_ = nullptr;
  }
}
rtc::Thread* PeerConnectionChannel::FactorySignalingThread() const {
  return factory_ ? factory_->SignalingThread() : nullptr;
}
size_t PeerConnectionChannel::FactoryShardIndex() const {
  return factory_ ? factory_->shard_index() : 0;
}
bool PeerConnectionChannel::InitializePeerConnection(
    const std::string& shard_key) {
  RTC_LOG(LS_INFO) << "Initialize PeerConnection.";
  if (factory_.get() == nullptr)
    factory_ = PeerConnectionDependencyFactory::GetForKey(shard_key);
  audio_transceiver_direction_ = webrtc::RtpTransceiverDirection::kSendRecv;
  video_transceiver_direction_ = webrtc::RtpTransceiverDirection::kSendRecv;
  configuration_.enable_dtls_srtp = true;
  configuration_.sdp_semantics = webrtc::SdpSemantics::kUnifiedPlan;
  peer_connection_ =
      (factory_->CreatePeerConnection(configuration_, this)).get();
  if (!peer_connection_.get()) {
    RTC_LOG(LS_ERROR) << "Failed to initialize PeerConnection.";
    RTC_DCHECK(false);
    return false;
  }
  RTC_CHECK(peer_connection_);
  rtc::NetworkMonitorInterface* network_monitor = factory_->NetworkMonitor();
  if (network_monitor) {
    network_monitor->SignalNetworksChanged.connect(
        this, &PeerConnectionChannel::OnNetworksChanged);
  }
  return true;
}
void PeerConnectionChannel::ApplyBitrateSettings() {
  RTC_CHECK(peer_connection_);
  ApplyBitrateSettings(peer_connection_);
}
void PeerConnectionChannel::ApplyBitrateSettings(
    const rtc::scoped_refptr<webrtc::PeerConnectionInterface>& pc) {
  RTC_CHECK(pc);
  std::vector<rtc::scoped_refptr<webrtc::RtpSenderInterface>> senders =
      pc->GetSenders();
  if (senders.size() == 0) {
    RTC_LOG(LS_WARNING) << "Cannot set max bitrate without stream added.";
    return;
  }
  for (auto sender : senders) {
    auto sender_track = sender->track();
    if (sender_track == nullptr) {
      continue;
    }
    webrtc::RtpParameters rtp_parameters = sender->GetParameters();
    bool is_audio = sender_track->kind() == webrtc::MediaStreamTrackInterface::kAudioKind;
    bool is_video = sender_track->kind() == webrtc::MediaStreamTrackInterface::kVideoKind;
    for (size_t idx = 0; idx < rtp_parameters.encodings.size(); idx++) {  
      // TODO(jianlin): It may not be appropriate to set the same settings
      // on all encodings. Update the logic when upstream implement the
      // the per codec settings, and many other encoding specific setttings
      // should move here instead of modifying SDP.
      bool is_modified = false;
      if (is_audio) {
        if (configuration_.audio.size() > 0 &&
            configuration_.audio[0].max_bitrate > 0) {
          rtp_parameters.encodings[idx].max_bitrate_bps =
              absl::optional<int>(configuration_.audio[0].max_bitrate * 1024);
          is_modified = true;
        }
      } else if (is_video) {
        if (configuration_.video.size() > 0 &&
            configuration_.video[0].max_bitrate > 0) {
          rtp_parameters.encodings[idx].max_bitrate_bps =
              absl::optional<int>(configuration_.video[0].max_bitrate * 1024);
          is_modified = true;
        }
        // Node-config bitrate ceiling for every video sender. Replaces the
        // resolution default (2.5 Mbps above 960x540) and the configured
        // encoding max above. Applied on every local SDP, so tracks added on a
        // later renegotiation get it too.
        const int video_max_bitrate_bps =
            GlobalConfiguration::GetVideoMaxBitrateBps();
        if (video_max_bitrate_bps > 0) {
          rtp_parameters.encodings[idx].max_bitrate_bps =
              absl::optional<int>(video_max_bitrate_bps);
          is_modified = true;
        }
        // Gated by node config flag, if enabled, set the min bitrate and priority.
        // The floor is configurable (default 2 Mbps; 0: no floor). It never
        // exceeds the encoding's max bitrate: libwebrtc rejects min > max, and
        // SetParameters would then drop every setting above, the ceiling too.
        if (GlobalConfiguration::GetBweOptimizationSettingsEnabled()) {
          int min_bitrate_bps = GlobalConfiguration::GetBweMinBitrateBps();
          const absl::optional<int>& max_bitrate_bps =
              rtp_parameters.encodings[idx].max_bitrate_bps;
          if (max_bitrate_bps && min_bitrate_bps > *max_bitrate_bps) {
            min_bitrate_bps = *max_bitrate_bps;
          }
          if (min_bitrate_bps > 0) {
            rtp_parameters.encodings[idx].min_bitrate_bps =
                absl::optional<int>(min_bitrate_bps);
          }
          rtp_parameters.encodings[idx].bitrate_priority = kVideoBitratePriority;
          is_modified = true;
        }
      }
      if (is_modified) {
        sender->SetParameters(rtp_parameters);
      }
    }
  }
  return;
}

void PeerConnectionChannel::AddTransceiver(
    rtc::scoped_refptr<webrtc::MediaStreamTrackInterface> track,
    const webrtc::RtpTransceiverInit& init) {
  peer_connection_->AddTransceiver(track, init);
}

void PeerConnectionChannel::AddTransceiver(
    cricket::MediaType media_type,
    const webrtc::RtpTransceiverInit& init) {
  peer_connection_->AddTransceiver(media_type, init);
}

const webrtc::SessionDescriptionInterface*
PeerConnectionChannel::LocalDescription() {
  RTC_CHECK(peer_connection_);
  return peer_connection_->local_description();
}

PeerConnectionInterface::SignalingState PeerConnectionChannel::SignalingState()
    const {
  RTC_CHECK(peer_connection_);
  return peer_connection_->signaling_state();
}

void PeerConnectionChannel::OnSetRemoteSessionDescriptionSuccess() {
  RTC_LOG(LS_INFO) << "Set remote sdp success.";
  if (peer_connection_->remote_description() &&
      peer_connection_->remote_description()->type() == "offer") {
    CreateAnswer();
  }
}

void PeerConnectionChannel::OnSetRemoteSessionDescriptionFailure(
    const std::string& error) {
  RTC_LOG(LS_INFO) << "Set remote sdp failed.";
}

void PeerConnectionChannel::OnSetRemoteDescriptionComplete(
    webrtc::RTCError error) {
  if (error.ok()) {
    OnSetRemoteSessionDescriptionSuccess();
  } else {
    OnSetRemoteSessionDescriptionFailure(error.message());
  }
}

void PeerConnectionChannel::OnCreateSessionDescriptionSuccess(
    webrtc::SessionDescriptionInterface* desc) {
  RTC_LOG(LS_INFO) << "Create sdp success.";
}
void PeerConnectionChannel::OnCreateSessionDescriptionFailure(
    const std::string& error) {
  RTC_LOG(LS_INFO) << "Create sdp failed.";
}
void PeerConnectionChannel::OnSetLocalSessionDescriptionSuccess() {
  RTC_LOG(LS_INFO) << "Set local sdp success.";
}
void PeerConnectionChannel::OnSetLocalSessionDescriptionFailure(
    const std::string& error) {
  RTC_LOG(LS_INFO) << "Set local sdp failed.";
}
void PeerConnectionChannel::OnIceCandidate(
    const webrtc::IceCandidateInterface* candidate) {}
void PeerConnectionChannel::OnIceCandidatesRemoved(
    const std::vector<cricket::Candidate>& candidates) {}
void PeerConnectionChannel::OnSignalingChange(
    PeerConnectionInterface::SignalingState new_state) {}
void PeerConnectionChannel::OnAddStream(
    rtc::scoped_refptr<MediaStreamInterface> stream) {}
void PeerConnectionChannel::OnRemoveStream(
    rtc::scoped_refptr<MediaStreamInterface> stream) {}
void PeerConnectionChannel::OnDataChannel(
    rtc::scoped_refptr<webrtc::DataChannelInterface> data_channel) {}
void PeerConnectionChannel::OnRenegotiationNeeded() {}
void PeerConnectionChannel::OnIceConnectionChange(
    PeerConnectionInterface::IceConnectionState new_state) {}
void PeerConnectionChannel::OnIceGatheringChange(
    PeerConnectionInterface::IceGatheringState new_state) {}
void PeerConnectionChannel::OnNetworksChanged() {
  RTC_LOG(LS_INFO) << "PeerConnectionChannel::OnNetworksChanged.";
}
PeerConnectionChannelConfiguration::PeerConnectionChannelConfiguration()
    : RTCConfiguration() {}
}  // namespace base
}  // namespace owt
