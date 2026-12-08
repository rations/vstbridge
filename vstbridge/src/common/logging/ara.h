// vstbridge: a Wine VST/CLAP plugin bridge
// Copyright (C) 2026 rations
//
// This program is free software: you can redistribute it and/or modify
// it under the terms of the GNU General Public License as published by
// the Free Software Foundation, either version 3 of the License, or
// (at your option) any later version.
//
// This program is distributed in the hope that it will be useful,
// but WITHOUT ANY WARRANTY; without even the implied warranty of
// MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
// GNU General Public License for more details.
//
// You should have received a copy of the GNU General Public License
// along with this program.  If not, see <https://www.gnu.org/licenses/>.

#pragma once

#include <ostream>
#include <sstream>

#include "../serialization/ara.h"
#include "common.h"

// Descriptions of the ARA messages for the log. Requests are written as the
// ARA function they stand for, prefixed with the document controller or plugin
// extension they're for.

void describe(std::ostream& out, const AraControl::CreateMainFactory&);
void describe(std::ostream& out, const AraControl::DestroyMainFactory&);
void describe(std::ostream& out, const AraControl::GetEntryPointFactory&);
void describe(std::ostream& out, const AraControl::InitializeAra&);
void describe(std::ostream& out, const AraControl::UninitializeAra&);
void describe(std::ostream& out, const AraControl::CreateDocumentController&);
void describe(std::ostream& out, const AraControl::Bind&);
void describe(std::ostream& out, const AraControl::DocumentCall&);
void describe(std::ostream& out, const AraControl::LegacyArchiveCall&);
void describe(std::ostream& out, const AraControl::UpdateDocumentProperties&);
void describe(std::ostream& out, const AraControl::CreateObject&);
void describe(std::ostream& out, const AraControl::UpdateObjectProperties&);
void describe(std::ostream& out, const AraControl::UpdateObjectContent&);
void describe(std::ostream& out, const AraControl::ObjectFlagCall&);
void describe(std::ostream& out, const AraControl::DestroyObject&);
void describe(std::ostream& out, const AraControl::ContentQuery&);
void describe(std::ostream& out, const AraControl::CreateContentReader&);
void describe(std::ostream& out,
              const AraControl::RequestAudioSourceContentAnalysis&);
void describe(std::ostream& out,
              const AraControl::GetPlaybackRegionHeadAndTailTime&);
void describe(std::ostream& out, const AraControl::RestoreObjectsFromArchive&);
void describe(std::ostream& out, const AraControl::StoreObjectsToArchive&);
void describe(std::ostream& out, const AraControl::ProcessingAlgorithmQuery&);
void describe(std::ostream& out,
              const AraControl::GetProcessingAlgorithmProperties&);
void describe(std::ostream& out,
              const AraControl::RequestProcessingAlgorithmForAudioSource&);
void describe(std::ostream& out, const AraControl::IsLicensedForCapabilities&);
void describe(std::ostream& out,
              const AraControl::StoreAudioSourceToAudioFileChunk&);
void describe(std::ostream& out,
              const AraControl::IsAudioModificationPreservingAudioSourceSignal&);
void describe(std::ostream& out, const AraControl::ExtensionCall&);
void describe(std::ostream& out, const AraControl::EditorViewNotifySelection&);
void describe(std::ostream& out,
              const AraControl::EditorViewNotifyHideRegionSequences&);

void describe(std::ostream& out, const AraCallback::CreateAudioReader&);
void describe(std::ostream& out, const AraCallback::ReadAudioSamples&);
void describe(std::ostream& out, const AraCallback::DestroyAudioReader&);
void describe(std::ostream& out, const AraCallback::GetArchiveSize&);
void describe(std::ostream& out, const AraCallback::ReadBytesFromArchive&);
void describe(std::ostream& out, const AraCallback::WriteBytesToArchive&);
void describe(std::ostream& out, const AraCallback::NotifyArchivingProgress&);
void describe(std::ostream& out, const AraCallback::GetDocumentArchiveId&);
void describe(std::ostream& out, const AraCallback::ContentQuery&);
void describe(std::ostream& out, const AraCallback::CreateContentReader&);
void describe(std::ostream& out,
              const AraCallback::NotifyAudioSourceAnalysisProgress&);
void describe(std::ostream& out, const AraCallback::NotifyContentChanged&);
void describe(std::ostream& out, const AraCallback::NotifyDocumentDataChanged&);
void describe(std::ostream& out, const AraCallback::PlaybackRequest&);

void describe(std::ostream& out, const Ack&);
template <typename T>
void describe(std::ostream& out, const PrimitiveResponse<T>& response) {
    out << static_cast<T>(response);
}
void describe(std::ostream& out,
              const AraControl::CreateMainFactory::Response&);
void describe(std::ostream& out,
              const AraControl::CreateDocumentController::Response&);
void describe(std::ostream& out, const AraControl::Bind::Response&);
void describe(std::ostream& out, const AraContentReaderResponse&);
void describe(
    std::ostream& out,
    const AraControl::GetPlaybackRegionHeadAndTailTime::Response&);
void describe(
    std::ostream& out,
    const AraControl::GetProcessingAlgorithmProperties::Response&);
void describe(
    std::ostream& out,
    const AraControl::StoreAudioSourceToAudioFileChunk::Response&);
void describe(std::ostream& out,
              const AraCallback::CreateAudioReader::Response&);
void describe(std::ostream& out,
              const AraCallback::ReadAudioSamples::Response&);
void describe(std::ostream& out,
              const AraCallback::ReadBytesFromArchive::Response&);
void describe(std::ostream& out,
              const AraCallback::GetDocumentArchiveId::Response&);

/**
 * Whether a message is sent so often that it's only logged at the highest
 * verbosity level: audio and archive reads and writes, progress
 * notifications, and the DAW's periodic `notifyModelUpdates()`.
 */
template <typename T>
constexpr bool ara_is_frequent(const T& request) noexcept {
    if constexpr (std::is_same_v<T, AraControl::DocumentCall>) {
        return request.op == AraControl::DocumentCall::Op::notify_model_updates;
    } else {
        return std::is_same_v<T, AraControl::GetPlaybackRegionHeadAndTailTime> ||
               std::is_same_v<T, AraCallback::ReadAudioSamples> ||
               std::is_same_v<T, AraCallback::GetArchiveSize> ||
               std::is_same_v<T, AraCallback::ReadBytesFromArchive> ||
               std::is_same_v<T, AraCallback::WriteBytesToArchive> ||
               std::is_same_v<T, AraCallback::NotifyArchivingProgress> ||
               std::is_same_v<T, AraCallback::NotifyAudioSourceAnalysisProgress>;
    }
}

/**
 * Logs the ARA messages, in the same format as `Vst3Logger`. Calls nested in
 * another call are marked with `(nested)`.
 */
class AraLogger {
   public:
    AraLogger(Logger& generic_logger) : logger_(generic_logger) {}

    inline void log(const std::string& message) { logger_.log(message); }

    /**
     * Log a request if the verbosity level asks for it. Returns whether the
     * response should be logged too.
     */
    template <typename T>
    bool log_request(bool is_host_plugin, const T& request, bool nested) {
        const Logger::Verbosity min_verbosity =
            ara_is_frequent(request) ? Logger::Verbosity::all_events
                                     : Logger::Verbosity::most_events;
        if (logger_.verbosity_ < min_verbosity) [[likely]] {
            return false;
        }

        std::ostringstream message;
        message << (is_host_plugin ? "[host -> plugin] >> "
                                   : "[plugin -> host] >> ");
        if (nested) {
            message << "(nested) ";
        }
        describe(message, request);
        log(message.str());

        return true;
    }

    template <typename T>
    void log_response(bool is_host_plugin, const T& response) {
        std::ostringstream message;
        message << (is_host_plugin ? "[plugin <- host]    "
                                   : "[host <- plugin]    ");
        describe(message, response);
        log(message.str());
    }

    Logger& logger_;
};
