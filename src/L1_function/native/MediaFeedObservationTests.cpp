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

#include <ut.h>

#include "conformance/MediaFeed.h"
#include "conformance/TierGate.h"

#include <chrono>

namespace
{
class L1MediaFeedObservationTests : public UTCore
{
};
} // namespace

UT_ADD_TEST_TO_GROUP(L1MediaFeedObservationTests, UT_TESTS_L1);

// Harness regression: queued callbacks must neither coalesce nor remain latched.
UT_ADD_TEST(L1MediaFeedObservationTests, FlushWaitsConsumeNotificationsPerSource)
{
    CONFORMANCE_CORE_TEST();

    rialto::conformance::FeedingMediaPipelineClient client;
    constexpr int32_t kAudioSource = 7;
    constexpr int32_t kOtherSource = 9;
    constexpr std::chrono::milliseconds kNoWait{0};

    UT_ASSERT_FALSE(client.waitForSourceFlushed(kAudioSource, kNoWait));
    client.notifySourceFlushed(kAudioSource);
    client.notifySourceFlushed(kAudioSource);
    client.notifySourceFlushed(kOtherSource);

    UT_ASSERT_TRUE(client.waitForSourceFlushed(kAudioSource, kNoWait));
    UT_ASSERT_TRUE(client.waitForSourceFlushed(kAudioSource, kNoWait));
    UT_ASSERT_FALSE(client.waitForSourceFlushed(kAudioSource, kNoWait));
    UT_ASSERT_TRUE(client.waitForSourceFlushed(kOtherSource, kNoWait));
    UT_ASSERT_FALSE(client.waitForSourceFlushed(kOtherSource, kNoWait));

    client.notifySourceFlushed(kAudioSource);
    UT_ASSERT_TRUE(client.waitForSourceFlushed(kAudioSource, kNoWait));
    UT_ASSERT_FALSE(client.waitForSourceFlushed(kAudioSource, kNoWait));
}
