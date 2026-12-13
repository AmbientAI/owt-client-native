// Copyright (C) <2018> Intel Corporation
//
// SPDX-License-Identifier: Apache-2.0
#ifndef OWT_BASE_GLOBALCONFIGURATION_H_
#define OWT_BASE_GLOBALCONFIGURATION_H_
#include <memory>
#include <string>
#include "owt/base/framegeneratorinterface.h"
#include "owt/base/videodecoderinterface.h"
#if defined(WEBRTC_WIN)
#include <windows.h>
#endif
namespace owt {
namespace base{
/** @cond */
/// Audio processing settings.
struct AudioProcessingSettings {
  /**
  @brief Auto echo cancellation enabling/disabling. By default enabled.
  @details If set to true, will enable auto echo cancellation.
  */
  bool AECEnabled;
  /**
  @brief Auto gain control enabling/disabling. By default enabled.
  @details If set to true, will enable auto gain control.
  */
  bool AGCEnabled;
  /**
  @brief Noise suppression enabling/disabling. By default enabled.
  @details If set to true, will enable AGC.
  */
  bool NSEnabled;
  /**
  @brief AEC3 enabling/disabling. By default enabled.
  @details AEC3 will only be enabled when AEC3 is enabled and AEC is
  enabled.
  */
  bool AEC3Enabled;
};
/** @endcond */
/**
 @brief configuration of global using.
 GlobalConfiguration class of setting for encoded frame and hardware accecleartion configuration.
*/
class GlobalConfiguration {
  friend class PeerConnectionDependencyFactory;
 public:
#if defined(WEBRTC_WIN)
  /**
  @brief This function sets hardware acceleration is enabled for video decoding.
  @param enabled Enbale video decoding with hardware acceleration or not.
  */
  static void SetVideoHardwareAccelerationEnabled(bool enabled) {
    hardware_acceleration_enabled_ = enabled;
  }
#endif
  /** @cond */
  /**
   @brief This function sets the capturing frame type to be encoded video frame.
   please be noted at present only vp8 and h.264 encoded frame input is supported.
   If the client configuration sets preferred coded to vp9 or h265, the encoded
   frame might not be sent out to remote.
   @param enabled Capturing frame is encoded or not.
   */
  static void SetEncodedVideoFrameEnabled(bool enabled) {
     encoded_frame_ = enabled;
  }
  /** @endcond */
  /**
   @brief This function sets the video encoder to be a custom video encoder that
   supports both raw and encoded video frames.
   @param enabled Dual video encoder is enabled or not.
   */
  static void SetDualVideoEncoderEnabled(bool enabled) {
    dual_video_encoder_ = enabled;
  }
  /**
   @brief This function sets the optimization flags for the peer connection, which
   helps improve the performance of video walls.
   @param enabled Optimization flags are enabled or not.
   */
  static void SetBweOptimizationSettingsEnabled(bool enabled) {
    bwe_optimization_settings_enabled_ = enabled;
  }
  /**
   @brief This function gets whether the BWE optimization settings are enabled or not.
   @return true or false.
   */
  static bool GetBweOptimizationSettingsEnabled() {
    return bwe_optimization_settings_enabled_;
  }
  /**
   @brief Sets the floor bitrate, in bps, that the BWE optimization settings
   apply to every video sender's encodings (RtpEncodingParameters::
   min_bitrate_bps). Only used while the BWE optimization settings are
   enabled. A floor above a sender's max bitrate is lowered to that max, since
   libwebrtc rejects min > max.
   @param bps Floor bitrate in bps. 0 or less applies no floor (libwebrtc's
   default); the default is 2 Mbps.
   */
  static void SetBweMinBitrateBps(int bps) {
    bwe_min_bitrate_bps_ = bps > 0 ? bps : 0;
  }
  /**
   @brief Gets the floor bitrate, in bps, of the BWE optimization settings.
   @return The floor bitrate in bps, or 0 when no floor is applied.
   */
  static int GetBweMinBitrateBps() {
    return bwe_min_bitrate_bps_;
  }
  /**
   @brief Sets the max bitrate, in bps, applied to every video sender's
   encodings (RtpEncodingParameters::max_bitrate_bps). It replaces libwebrtc's
   resolution default (2.5 Mbps above 960x540) and takes precedence over the
   max_bitrate of the first video encoding in the client configuration.
   @param bps Max bitrate in bps; 0 (the default) leaves senders unchanged.
   */
  static void SetVideoMaxBitrateBps(int bps) {
    video_max_bitrate_bps_ = bps > 0 ? bps : 0;
  }
  /**
   @brief Gets the max bitrate, in bps, applied to every video sender.
   @return The max bitrate in bps, or 0 when not set.
   */
  static int GetVideoMaxBitrateBps() {
    return video_max_bitrate_bps_;
  }
  /**
   @brief Enable/disable promoting the libwebrtc network_thread to SCHED_RR
   real-time scheduling. Disabled by default; opt-in per node via config because
   SCHED_RR can peg sometime CPU core in some cases.
   @param enabled Whether network_thread should run at real-time priority.
   */
  static void SetNetworkThreadRealtimeEnabled(bool enabled) {
    network_thread_realtime_enabled_ = enabled;
  }
  /**
   @brief This function gets whether network_thread real-time scheduling is enabled.
   @return true or false.
   */
  static bool GetNetworkThreadRealtimeEnabled() {
    return network_thread_realtime_enabled_;
  }
  /**
   @brief Enables the WebRTC message-execution optimisations. Default false.
   */
  static void SetWebrtcMessageExecutionOptimizationEnabled(bool enabled);
  static bool GetWebrtcMessageExecutionOptimizationEnabled() {
    return webrtc_message_execution_optimization_enabled_;
  }
  /**
   @brief Enables cancelling a publish that is still in flight when its stream
   is unpublished. Default false, which keeps the old behaviour exactly.

   Without it, two DrainPendingStreams() calls can race on one connection:
   one takes a stream off the pending list and waits in AddTrack() for the
   signaling thread, while an unpublish of the same stream runs a second drain
   that searches the transceivers, finds nothing yet and gives up. The track
   is then added and never removed, so it keeps sending to a tile the viewer
   already closed. These orphan senders pile up during hang-up bursts until
   renegotiation stalls the shard. With this on, the unpublish marks the
   in-flight stream cancelled and the publishing drain skips it (before
   AddTrack) or removes it again (after AddTrack).
   Read when each P2PPeerConnectionChannel is created; set it at startup.
   */
  static void SetCancelInflightPublishEnabled(bool enabled) {
    cancel_inflight_publish_enabled_ = enabled;
  }
  static bool GetCancelInflightPublishEnabled() {
    return cancel_inflight_publish_enabled_;
  }
  /**
   @brief Sets how many independent PeerConnectionFactory shards to run. Each
   shard owns its own network, worker and signaling threads, and each peer is
   pinned to one shard by its id, so N shards spread ICE/DTLS/RTP, media and
   SDP work across N sets of threads instead of one. Default 1, which keeps the
   single-factory behaviour exactly. Read once, when the first factory is
   created, so it must be set before any stream or PeerConnection exists.
   Values are clamped to [1, kMaxPeerConnectionFactoryShards]. With a
   customized video decoder set (SetCustomizedVideoDecoderEnabled) the SDK runs
   one factory regardless: there is a single decoder instance and only one
   factory can own it, so sharding would leave the other shards silently on
   the builtin decoder.
   @param shards Number of factory shards.
   */
  static void SetPeerConnectionFactoryShards(int shards) {
    peer_connection_factory_shards_ = shards;
  }
  static int GetPeerConnectionFactoryShards() {
    return peer_connection_factory_shards_;
  }
  static constexpr int kMaxPeerConnectionFactoryShards = 16;
  /**
   @brief Shard a peer (or stream) key runs on, for tagging application logs.
   @details Calls the SDK's own placement code, so it always agrees with where
   the peer's PeerConnection and streams are built. It never creates a
   factory, so it is safe to call before the first PeerConnection exists.
   Returns 0 with one shard or an empty key.
   @param key Remote peer id (the same string passed to Publish()).
   */
  static int GetPeerConnectionFactoryShardForKey(const std::string& key);
  /**
   @brief This function sets the audio input to be an instance of
   AudioFrameGeneratorInterface.
   @details When it is enabled, SDK will not capture audio from mic. This means
   you cannot create LocalStream other than LocalCustomizedStream.
   @param enabled Customized audio input is enabled or not.
   @param audio_frame_generator An implementation which feeds audio frames to
   SDK.
   */
  static void SetCustomizedAudioInputEnabled(
      bool enabled,
      std::unique_ptr<AudioFrameGeneratorInterface> audio_frame_generator) {
      if (enabled) {
          audio_frame_generator_ = std::move(audio_frame_generator);
      } else {
          audio_frame_generator_.reset(nullptr);
      }
  }
  /**
   @brief This function sets the temporal layers for H.264.

   This API is added as upstream has not yet passed the temporal layer setting
   in RtpEncodingParameters to H.264 encoder. Remove this API once upstream
   implementation done.

   @param num_temporal_layers Number of temporal layers for H.264. Value greater
   than 4 or smaller than 1 will be ignored.
  */
  static void SetH264EncoderTemporalLayers(int layers) {
    if (layers < 1 || layers > 4)
      return;
    h264_temporal_layers_ = layers;
  }
  /**
   @brief This function sets the customized video decoder to decode the encoded images.
   @param Customized video decoder
   */
  static void SetCustomizedVideoDecoderEnabled(
      std::unique_ptr<VideoDecoderInterface> external_video_decoder) {
    video_decoder_ = std::move(external_video_decoder);
  }
  /**
  @breif This function disables/enables auto echo cancellation.
  @details When it is enabled, SDK will turn on AEC functionality.
  @param enabled AEC is enabled or not.
  */
  static void SetAECEnabled(bool enabled) {
    audio_processing_settings_.AECEnabled = enabled;
  }
  /**
    @breif This function disables/enables auto echo cancellation 3.
    @details When it is enabled, SDK will turn on AEC3 functionality.
    @param enabled AEC3 is enabled or not.
    */
  static void SetAEC3Enabled(bool enabled) {
    audio_processing_settings_.AEC3Enabled = enabled;
  }
  /**
  @breif This function disables/enables auto gain control.
  @details When it is enabled, SDK will turn on AGC functionality.
  @param enabled AGC is enabled or not.
  */
  static void SetAGCEnabled(bool enabled) {
    audio_processing_settings_.AGCEnabled = enabled;
  }
  /**
  @breif This function disables/enables noise suppression.
  @details When it is enabled, SDK will turn on NS functionality.
  @param enabled NS is enabled or not.
  */
  static void SetNSEnabled(bool enabled) {
    audio_processing_settings_.NSEnabled = enabled;
  }
 private:
  GlobalConfiguration() {}
  virtual ~GlobalConfiguration() {}
#if defined(WEBRTC_WIN)
  /**
   @brief This function gets hardware acceleration is enabled or not.
   @return true or false.
   */
  static bool GetVideoHardwareAccelerationEnabled() {
    return hardware_acceleration_enabled_;
  }
  static bool hardware_acceleration_enabled_;
#endif
  /**
   @brief This function gets H.264 temporal layer settings.

   This is added as upstream has not yet passed the temporal layer setting
   in RtpEncodingParameters to H.264 encoder. Remove once upstream implementation
   done.

   @return temporal layer setting for H.264.
  */
  static int GetH264TemporalLayers() {
    return h264_temporal_layers_;
  }
  static int h264_temporal_layers_;
  /**
   @brief This function gets whether encoded video frame input is enabled or not.
   @return true or false.
   */
  static bool GetEncodedVideoFrameEnabled() {
     return encoded_frame_;
  }
  /**
   @brief This function gets whether the dual video encoder is enabled or not.
   @return true or false.
   */
  static bool GetDualVideoEncoderEnabled() {
    return dual_video_encoder_;
  }
  /**
   @brief This function gets whether the customized audio input is enabled or not.
   @return true or false.
   */
  static bool GetCustomizedAudioInputEnabled() {
    return audio_frame_generator_ ? true : false;
  }

  /**
   @brief This function gets whether auto echo cancellation is enabled or not.
   @return true or false.
   */
  static bool GetAECEnabled() {
    return audio_processing_settings_.AECEnabled ? true : false;
  }
  /**
   @brief This function gets whether auto echo cancellation 3 is enabled or not.
   @return true or false.
   */
  static bool GetAEC3Enabled() {
    return audio_processing_settings_.AEC3Enabled ? true : false;
  }
  /**
  @brief This function gets whether auto gain control is enabled or not.
  @return true or false.
  */
  static bool GetAGCEnabled() {
    return audio_processing_settings_.AGCEnabled ? true : false;
  }
  /**
  @brief This function gets whether noise suppression is enabled or not.
  @return true or false.
  */
  static bool GetNSEnabled() {
    return audio_processing_settings_.NSEnabled ? true : false;
  }

  /**
   @brief This function returns audio frame generator.
   */
  static std::unique_ptr<AudioFrameGeneratorInterface> GetAudioFrameGenerator(){
    return std::move(audio_frame_generator_);
  }
  // Encoded video frame flag.
   /**
   * Default is false. If it is set to true, only streams with encoded frame can
   * be published.
   */
  static bool encoded_frame_;
  /**
   * Default is false. If it is set to true, uses a dual video encoder that
   * supports both raw and encoded video frames.
   */
  static bool dual_video_encoder_;
  /**
   * Default is false. If it is set to true, uses BWE optimization settings.
   */
  static bool bwe_optimization_settings_enabled_;
  /**
   * Default is 2 Mbps. Floor bitrate in bps applied with the BWE optimization
   * settings; 0 applies no floor.
   */
  static int bwe_min_bitrate_bps_;
  /**
   * Default is 0 (not set). Max bitrate in bps for every video sender.
   */
  static int video_max_bitrate_bps_;
  /**
   * Default is false. If true, network_thread is promoted to SCHED_RR.
   */
  static bool network_thread_realtime_enabled_;
  static bool webrtc_message_execution_optimization_enabled_;
  /**
   * Default is false. See SetCancelInflightPublishEnabled().
   */
  static bool cancel_inflight_publish_enabled_;
  /**
   * Default is 1 (one factory). See SetPeerConnectionFactoryShards().
   */
  static int peer_connection_factory_shards_;
  static std::unique_ptr<AudioFrameGeneratorInterface> audio_frame_generator_;
  /**
   @brief This function returns flag indicating whether customized video decoder is enabled or not
   @return Boolean flag indicating whether customized video decoder is enabled or not
   */
  static bool GetCustomizedVideoDecoderEnabled() {
    return video_decoder_ ? true : false;
  }
  /**
   @brief This function gets customized video decoder
   @return Customized video decoder
   */
  static std::unique_ptr<VideoDecoderInterface> GetCustomizedVideoDecoder() {
    return std::move(video_decoder_);
  }
  /**
   * Customized video decoder. Default is nullptr.
   */
  static std::unique_ptr<VideoDecoderInterface> video_decoder_;

  static AudioProcessingSettings audio_processing_settings_;
};
}
}
#endif  // OWT_BASE_GLOBALCONFIGURATION_H_
