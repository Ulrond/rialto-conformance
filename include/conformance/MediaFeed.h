/*
 * Copyright 2026 RDK Management
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 * http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef RIALTO_CONFORMANCE_MEDIA_FEED_H_
#define RIALTO_CONFORMANCE_MEDIA_FEED_H_

/**
 * @file MediaFeed.h
 *
 * Data-path feed harness for the Firebolt interface (native IMediaPipeline) conformance
 * cases (§7.1). These cases must drive *real* elementary-stream buffers through
 * a live RialtoServer — attach a source, answer the server's need-data requests
 * with decodable samples, and reach PLAYING — rather than merely introspecting
 * synchronous getters. This header provides the two pieces every such case
 * needs:
 *
 *   1. A real elementary stream to feed, synthesised in-process with GStreamer's
 *      own encoders (the software image ships libav/ugly). The bytes are genuine
 *      ADTS AAC and H.264 that the server's decoder consumes, so a case drives
 *      the real data path while staying hermetic — no network, no asset corpus,
 *      and the same stream on every target.
 *
 *   2. An active IMediaPipelineClient that answers notifyNeedMediaData by adding
 *      the stream's segments and calling haveData, and records the playback-state
 *      notifications so a case can wait for PLAYING / EOS. This is the exact
 *      contract an external media app implements; the suite implements it the
 *      same way.
 */

#include "IMediaPipeline.h"
#include "IMediaPipelineClient.h"
#include "MediaCommon.h"

#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <vector>

namespace rialto::conformance
{
/**
 * A single encoded access unit of an elementary stream, with the presentation
 * timestamp and duration the feed stamps onto the Rialto media segment.
 */
struct EncodedFrame
{
    std::vector<uint8_t> data; ///< the encoded bytes of one access unit
    int64_t timeStamp;         ///< presentation timestamp, nanoseconds
    int64_t duration;          ///< sample duration, nanoseconds
};

/**
 * A synthesised AAC elementary stream: ADTS-framed access units plus the sample
 * rate / channel count a case declares on the Rialto audio source. ADTS is
 * self-describing, so the server's aacparse configures the decoder from the
 * bytes.
 */
struct AacElementaryStream
{
    std::vector<EncodedFrame> frames;
    uint32_t sampleRate = 0;
    uint32_t channels = 0;

    /// Total presentation duration of the stream in nanoseconds.
    int64_t totalDurationNs() const;

    /// Total encoded size of the stream in bytes — what a round that offers every
    /// frame at once asks the server's shared buffer to hold.
    size_t totalBytes() const;
};

/**
 * @brief Synthesise a short clear AAC (ADTS) elementary stream in-process.
 *
 * Encodes a test tone through GStreamer's own audiotestsrc -> avenc_aac ->
 * aacparse chain and captures the ADTS access units. The bytes are real AAC the
 * RialtoServer decoder (avdec_aac) plays; nothing is mocked.
 *
 * @param[in] numFrames  approximate number of AAC access units to produce.
 * @retval the stream; frames is empty if the encode elements are unavailable.
 */
AacElementaryStream generateAacAdtsStream(int numFrames = 50);

/**
 * A synthesised H.264 elementary stream in AVC form: length-prefixed access units
 * plus the out-of-band @c codec_data (the @c avcC record carrying SPS/PPS) and the
 * frame geometry a case declares on the Rialto video source. AVC form is
 * deliberate — its access units carry no in-band SPS/PPS, so the stream is
 * undecodable unless @c codec_data reaches the decoder. That makes reaching PLAYING
 * a field-sensitive proof that the sink parsed @c codec_data (and the
 * @c stream-format / @c alignment that select AVC form) out of the incoming CAPS
 * event (RC-CORE-MSECAPS-006).
 */
struct H264AvcElementaryStream
{
    std::vector<EncodedFrame> frames;
    std::vector<uint8_t> codecData; ///< the avcC record from the negotiated caps
    uint32_t width = 0;
    uint32_t height = 0;

    /// Total presentation duration of the stream in nanoseconds.
    int64_t totalDurationNs() const;

    /// True once frames and the codec_data (SPS/PPS) were both captured — an AVC
    /// stream missing either is unusable for the parse proof.
    bool isComplete() const { return !frames.empty() && !codecData.empty(); }
};

/**
 * @brief Synthesise a short clear H.264 elementary stream in AVC form in-process.
 *
 * Encodes a test pattern through GStreamer's own videotestsrc -> x264enc ->
 * h264parse chain, forcing @c stream-format=avc,alignment=au on the parser output
 * so SPS/PPS move out-of-band into @c codec_data. Captures the AVC access units and
 * that @c codec_data. The bytes are real H.264 the RialtoServer decoder
 * (avdec_h264) plays; nothing is mocked.
 *
 * @param[in] numFrames  approximate number of encoded frames to produce.
 * @retval the stream; isComplete() is false if the encode elements are unavailable.
 */
H264AvcElementaryStream generateH264AvcStream(int numFrames = 30);

class FeedingMediaPipelineClient;

struct FeedingPipelineDeleter
{
    std::shared_ptr<FeedingMediaPipelineClient> client;
    void operator()(firebolt::rialto::IMediaPipeline *pipeline) const;
};

using FeedingPipeline = std::unique_ptr<firebolt::rialto::IMediaPipeline, FeedingPipelineDeleter>;

/**
 * An IMediaPipelineClient that feeds a resolved elementary stream to a live
 * RialtoServer and records the playback-state notifications.
 *
 * Usage: create the client, bindFeedingPipeline() to manage its pipeline, attach a source,
 * register the source's stream with addAudioSource(id, stream), then
 * allSourcesAttached() + play(). The server's notifyNeedMediaData callbacks
 * (delivered on the client IPC thread) are answered here by adding segments and
 * calling haveData; when a source's frames are exhausted the feed reports EOS.
 *
 * The managed owner drains in-flight feeding and detaches the client before
 * destroying the pipeline, including on an early assertion return.
 */
class FeedingMediaPipelineClient : public firebolt::rialto::IMediaPipelineClient
{
public:
    FeedingMediaPipelineClient() = default;

    /// Register the stream to feed for a source id returned by attachSource().
    void addAudioSource(int32_t sourceId, const AacElementaryStream &stream);

    /// Rewind the feed cursor for @p sourceId to the first frame. A seek makes
    /// the server flush and re-request data from the seek target; an MSE app
    /// re-appends from there, which for a seek-to-start this replay reproduces.
    void rewindSource(int32_t sourceId);

    /// Block until @p state has been notified, up to @p timeout.
    /// @retval true if the state was observed within the timeout.
    bool waitForPlaybackState(firebolt::rialto::PlaybackState state, std::chrono::milliseconds timeout);

    /// True if @p state has been notified at any point.
    bool sawPlaybackState(firebolt::rialto::PlaybackState state);

    /// Consume one pending notifySourceFlushed(@p sourceId), waiting up to
    /// @p timeout. Each successful wait consumes exactly one notification.
    /// @retval true if a notification was consumed.
    bool waitForSourceFlushed(int32_t sourceId, std::chrono::milliseconds timeout);

    // --- Data-protocol observation (RC-CORE-DATA-*) --------------------------
    // The feed records the shape of every need-data interaction so a case can
    // assert the documented protocol after a run, without altering the feeding.

    /// One observed notifyNeedMediaData request.
    struct NeedDataRecord
    {
        int32_t sourceId;
        size_t frameCount;
        uint32_t requestId;
        bool hadShmInfo;
    };

    /// The need-data requests observed so far (copy).
    std::vector<NeedDataRecord> needDataLog();

    /// True if a need-data ever arrived for a source whose previous request had
    /// not yet been answered with haveData (the DATA-002 violation).
    bool sawOverlappingNeedData();

    /// True if every addSegment made by the feed returned OK.
    bool allSegmentsAccepted();

    /// The set of network states notified so far (copy).
    std::set<firebolt::rialto::NetworkState> networkStatesSeen();

    /// Starve mode: when enabled, need-data requests are answered with
    /// haveData(OK) and no segments, so the server's queue drains (provokes
    /// buffer underflow).
    void setStarve(bool starve);

    /// Block until notifyBufferUnderflow(@p sourceId), up to @p timeout.
    bool waitForBufferUnderflow(int32_t sourceId, std::chrono::milliseconds timeout);

    /// True if notifyFirstFrameReceived(@p sourceId) has been observed.
    bool sawFirstFrame(int32_t sourceId);

    /// Number of notifyPosition callbacks observed, and the last reported
    /// position (ns). Position is a best-effort push notification during
    /// playback; a case observes delivery rather than requiring it.
    size_t positionUpdateCount();
    int64_t lastPosition();

    /// Number of notifyQos callbacks observed, and the last QosInfo (processed /
    /// dropped) reported. QoS delivery is vendor-element-dependent; observed.
    size_t qosCount();
    firebolt::rialto::QosInfo lastQos();

    // --- Fault feeding (RC-CORE-DATA-004/005/007/010) ------------------------
    // The conditions these rows describe live inside the server, but the client
    // decides what it offers and when — so a feed that deliberately misbehaves
    // reaches them from the public API alone. Each mode changes only what the
    // feed offers; the protocol it speaks stays the documented one.

    /// Oversupply: offer @p multiple times the requested frame count on every
    /// need-data, asking the shared buffer for more than a round can hold. A
    /// segment the server rejects is retained — the cursor does not advance — and
    /// re-offered on the next request, which is the documented NO_SPACE contract.
    /// @p multiple of 1 restores normal feeding.
    void setOversupply(size_t multiple);

    /// Withhold: record need-data requests and never answer them, leaving a
    /// request outstanding for the server to cancel.
    void setWithhold(bool withhold);

    /// Corrupt every @p nth segment offered, replacing its payload with bytes
    /// that are not a decodable access unit while the stream keeps flowing.
    /// 0 restores clean feeding.
    void setCorruptEvery(size_t nth);

    /// How many times each AddSegmentStatus came back from addSegment.
    size_t addSegmentOkCount();
    size_t addSegmentNoSpaceCount();
    size_t addSegmentErrorCount();

    /// True once a segment the server rejected with NO_SPACE was accepted on a
    /// later request — the retain-and-resend half of RC-CORE-DATA-004.
    bool sawNoSpaceSegmentAccepted();

    /// notifyCancelNeedMediaData observation.
    size_t cancelCount();
    bool sawCancel(int32_t sourceId);

    /// notifyPlaybackError observation: how many arrived, the last one, and the
    /// playback state in force when it did (RC-CORE-DATA-010 asserts that state
    /// is the one playback was already in).
    size_t playbackErrorCount();
    firebolt::rialto::PlaybackError lastPlaybackError();
    firebolt::rialto::PlaybackState stateAtLastPlaybackError();

    /// The most recently notified playback state.
    firebolt::rialto::PlaybackState lastPlaybackState();

    // --- IMediaPipelineClient ------------------------------------------------
    void notifyDuration(int64_t duration) override;
    void notifyPosition(int64_t position) override;
    void notifyNativeSize(uint32_t width, uint32_t height, double aspect) override;
    void notifyNetworkState(firebolt::rialto::NetworkState state) override;
    void notifyPlaybackState(firebolt::rialto::PlaybackState state) override;
    void notifyVideoData(bool hasData) override;
    void notifyAudioData(bool hasData) override;
    void notifyNeedMediaData(int32_t sourceId, size_t frameCount, uint32_t needDataRequestId,
                             const std::shared_ptr<firebolt::rialto::MediaPlayerShmInfo> &shmInfo) override;
    void notifyCancelNeedMediaData(int32_t sourceId) override;
    void notifyQos(int32_t sourceId, const firebolt::rialto::QosInfo &qosInfo) override;
    void notifyBufferUnderflow(int32_t sourceId) override;
    void notifyFirstFrameReceived(int32_t sourceId) override;
    void notifyPlaybackError(int32_t sourceId, firebolt::rialto::PlaybackError error) override;
    void notifySourceFlushed(int32_t sourceId) override;
    void notifyPlaybackInfo(const firebolt::rialto::PlaybackInfo &playbackInfo) override;

private:
    friend struct FeedingPipelineDeleter;
    friend FeedingPipeline bindFeedingPipeline(
        std::unique_ptr<firebolt::rialto::IMediaPipeline> pipeline,
        const std::shared_ptr<FeedingMediaPipelineClient> &client);

    void setPipeline(firebolt::rialto::IMediaPipeline *pipeline);

    /// Per-source feed cursor over the registered stream.
    struct SourceFeed
    {
        AacElementaryStream stream;
        size_t nextFrame = 0;
    };

    // Lock before m_mutex; binding/teardown waits for the entire feeding callback.
    std::mutex m_feedMutex;
    std::mutex m_mutex;
    std::condition_variable m_cv;
    firebolt::rialto::IMediaPipeline *m_pipeline = nullptr;
    std::map<int32_t, SourceFeed> m_feeds;
    std::set<firebolt::rialto::PlaybackState> m_statesSeen;
    std::map<int32_t, size_t> m_pendingFlushNotifications;

    // Data-protocol observation.
    std::vector<NeedDataRecord> m_needDataLog;
    std::set<int32_t> m_pendingNeedData; ///< sources with an unanswered request
    bool m_overlappingNeedData = false;
    bool m_allSegmentsAccepted = true;
    std::set<firebolt::rialto::NetworkState> m_networkStatesSeen;
    bool m_starve = false;
    std::set<int32_t> m_underflowSources;
    std::set<int32_t> m_firstFrameSources;
    size_t m_positionUpdates = 0;
    int64_t m_lastPosition = -1;
    size_t m_qosCount = 0;
    firebolt::rialto::QosInfo m_lastQos{0, 0};

    // Fault feeding.
    size_t m_oversupply = 1;
    bool m_withhold = false;
    size_t m_corruptEvery = 0;
    size_t m_segmentsOffered = 0;
    size_t m_addOk = 0;
    size_t m_addNoSpace = 0;
    size_t m_addError = 0;
    /// Absolute frame index rejected with NO_SPACE, per source, awaiting a retry.
    std::map<int32_t, size_t> m_noSpaceFrame;
    bool m_noSpaceSegmentAccepted = false;
    size_t m_cancelCount = 0;
    std::set<int32_t> m_cancelledSources;
    size_t m_playbackErrorCount = 0;
    firebolt::rialto::PlaybackError m_lastPlaybackError = firebolt::rialto::PlaybackError::UNKNOWN;
    firebolt::rialto::PlaybackState m_lastState = firebolt::rialto::PlaybackState::UNKNOWN;
    firebolt::rialto::PlaybackState m_stateAtLastError = firebolt::rialto::PlaybackState::UNKNOWN;
};

/// Bind one pipeline per feed client and quiesce feeding before its destruction.
FeedingPipeline bindFeedingPipeline(std::unique_ptr<firebolt::rialto::IMediaPipeline> pipeline,
                                   const std::shared_ptr<FeedingMediaPipelineClient> &client);

} // namespace rialto::conformance

#endif // RIALTO_CONFORMANCE_MEDIA_FEED_H_
