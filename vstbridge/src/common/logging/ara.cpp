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

#include "ara.h"

namespace {

const char* target_name(AraContentTarget target) noexcept {
    switch (target) {
        case AraContentTarget::musical_context:
            return "MusicalContext";
        case AraContentTarget::audio_source:
            return "AudioSource";
        case AraContentTarget::audio_modification:
            return "AudioModification";
        case AraContentTarget::playback_region:
            return "PlaybackRegion";
    }
    return "<unknown>";
}

const char* kind_name(AraControl::CreateObject::Kind kind) noexcept {
    using Kind = AraControl::CreateObject::Kind;
    switch (kind) {
        case Kind::musical_context:
            return "MusicalContext";
        case Kind::region_sequence:
            return "RegionSequence";
        case Kind::audio_source:
            return "AudioSource";
        case Kind::audio_modification:
            return "AudioModification";
        case Kind::cloned_audio_modification:
            return "AudioModification (cloned)";
        case Kind::playback_region:
            return "PlaybackRegion";
    }
    return "<unknown>";
}

void quoted(std::ostream& out, const AraOptionalString& str) {
    if (str) {
        out << '"' << *str << '"';
    } else {
        out << "<null>";
    }
}

void range(std::ostream& out, const std::optional<AraTimeRange>& time_range) {
    if (time_range) {
        out << "[" << time_range->start << ", +" << time_range->duration
            << "]";
    } else {
        out << "<null>";
    }
}

/**
 * The prefix for a call on a document controller.
 */
std::ostream& dc(std::ostream& out, AraId id) {
    return out << "dc " << id << ": ";
}

}  // namespace

void describe(std::ostream& out, const AraControl::CreateMainFactory& r) {
    out << "IPluginFactory::createInstance(cid = "
        << format_uid(Steinberg::FUID::fromTUID(r.cid.native_uid().data()))
        << ", _iid = ARA::IMainFactory) -> " << r.object;
}

void describe(std::ostream& out, const AraControl::DestroyMainFactory& r) {
    out << r.object << ": ARA::IMainFactory::~IMainFactory()";
}

void describe(std::ostream& out, const AraControl::GetEntryPointFactory& r) {
    out << r.instance_id << ": ARA::IPlugInEntryPoint::getFactory()";
}

void describe(std::ostream& out, const AraControl::InitializeAra& r) {
    out << "factory " << r.factory
        << ": ARAFactory::initializeARAWithConfiguration(desiredApiGeneration "
           "= "
        << r.desired_api_generation << ")";
}

void describe(std::ostream& out, const AraControl::UninitializeAra& r) {
    out << "factory " << r.factory << ": ARAFactory::uninitializeARA()";
}

void describe(std::ostream& out,
              const AraControl::CreateDocumentController& r) {
    out << "factory " << r.factory
        << ": ARAFactory::createDocumentControllerWithDocument(name = ";
    quoted(out, r.properties.name);
    out << ", host interfaces = <audio access: " << +r.host.audio_access
        << ", archiving: " << +r.host.archiving
        << ", content access: " << +r.host.content_access
        << ", model update: " << +r.host.model_update
        << ", playback: " << +r.host.playback << ">) -> dc " << r.dc;
}

void describe(std::ostream& out, const AraControl::Bind& r) {
    out << r.instance_id << ": ARA::IPlugInEntryPoint";
    if (r.with_roles) {
        out << "2::bindToDocumentControllerWithRoles(dc " << r.dc
            << ", knownRoles = " << r.known_roles
            << ", assignedRoles = " << r.assigned_roles << ")";
    } else {
        out << "::bindToDocumentController(dc " << r.dc << ")";
    }
    out << " -> extension " << r.extension;
}

void describe(std::ostream& out, const AraControl::DocumentCall& r) {
    using Op = AraControl::DocumentCall::Op;
    dc(out, r.dc);
    switch (r.op) {
        case Op::destroy:
            out << "destroyDocumentController()";
            break;
        case Op::begin_editing:
            out << "beginEditing()";
            break;
        case Op::end_editing:
            out << "endEditing()";
            break;
        case Op::notify_model_updates:
            out << "notifyModelUpdates()";
            break;
    }
}

void describe(std::ostream& out, const AraControl::LegacyArchiveCall& r) {
    using Op = AraControl::LegacyArchiveCall::Op;
    dc(out, r.dc);
    switch (r.op) {
        case Op::begin_restoring:
            out << "beginRestoringDocumentFromArchive(";
            break;
        case Op::end_restoring:
            out << "endRestoringDocumentFromArchive(";
            break;
        case Op::store:
            out << "storeDocumentToArchive(";
            break;
    }
    out << "archive " << r.archive << ")";
}

void describe(std::ostream& out,
              const AraControl::UpdateDocumentProperties& r) {
    dc(out, r.dc) << "updateDocumentProperties(name = ";
    quoted(out, r.properties.name);
    out << ")";
}

void describe(std::ostream& out, const AraControl::CreateObject& r) {
    using Kind = AraControl::CreateObject::Kind;
    dc(out, r.dc);
    switch (r.kind) {
        case Kind::musical_context:
            out << "createMusicalContext(";
            break;
        case Kind::region_sequence:
            out << "createRegionSequence(";
            break;
        case Kind::audio_source:
            out << "createAudioSource(";
            break;
        case Kind::audio_modification:
            out << "createAudioModification(audio source " << r.parent
                << ", ";
            break;
        case Kind::cloned_audio_modification:
            out << "cloneAudioModification(audio modification " << r.parent
                << ", ";
            break;
        case Kind::playback_region:
            out << "createPlaybackRegion(audio modification " << r.parent
                << ", ";
            break;
    }
    std::visit(
        [&](const auto& properties) {
            out << "name = ";
            if constexpr (requires { properties.name; }) {
                quoted(out, properties.name);
            }
        },
        r.properties);
    out << ") -> " << r.object;
}

void describe(std::ostream& out, const AraControl::UpdateObjectProperties& r) {
    dc(out, r.dc);
    std::visit(
        [&]<typename T>(const T& properties) {
            if constexpr (std::is_same_v<T, AraMusicalContextProperties>) {
                out << "updateMusicalContextProperties(";
            } else if constexpr (std::is_same_v<T,
                                                AraRegionSequenceProperties>) {
                out << "updateRegionSequenceProperties(";
            } else if constexpr (std::is_same_v<T, AraAudioSourceProperties>) {
                out << "updateAudioSourceProperties(";
            } else if constexpr (std::is_same_v<
                                     T, AraAudioModificationProperties>) {
                out << "updateAudioModificationProperties(";
            } else {
                out << "updatePlaybackRegionProperties(";
            }
            out << r.object << ", name = ";
            quoted(out, properties.name);
            out << ")";
        },
        r.properties);
}

void describe(std::ostream& out, const AraControl::UpdateObjectContent& r) {
    dc(out, r.dc) << "update" << target_name(r.target) << "Content("
                  << r.object << ", range = ";
    range(out, r.range);
    out << ", flags = " << r.flags << ")";
}

void describe(std::ostream& out, const AraControl::ObjectFlagCall& r) {
    using Op = AraControl::ObjectFlagCall::Op;
    dc(out, r.dc);
    switch (r.op) {
        case Op::enable_audio_source_samples_access:
            out << "enableAudioSourceSamplesAccess(";
            break;
        case Op::deactivate_audio_source_for_undo_history:
            out << "deactivateAudioSourceForUndoHistory(";
            break;
        case Op::deactivate_audio_modification_for_undo_history:
            out << "deactivateAudioModificationForUndoHistory(";
            break;
    }
    out << r.object << ", " << (r.flag ? "true" : "false") << ")";
}

void describe(std::ostream& out, const AraControl::DestroyObject& r) {
    dc(out, r.dc) << "destroy" << kind_name(r.kind) << "(" << r.object << ")";
}

void describe(std::ostream& out, const AraControl::ContentQuery& r) {
    using Op = AraControl::ContentQuery::Op;
    dc(out, r.dc);
    switch (r.op) {
        case Op::is_available:
            out << "is" << target_name(r.target) << "ContentAvailable(";
            break;
        case Op::is_analysis_incomplete:
            out << "isAudioSourceContentAnalysisIncomplete(";
            break;
        case Op::get_grade:
            out << "get" << target_name(r.target) << "ContentGrade(";
            break;
    }
    out << r.object << ", type " << r.content_type << ")";
}

void describe(std::ostream& out, const AraControl::CreateContentReader& r) {
    dc(out, r.dc) << "create" << target_name(r.target) << "ContentReader("
                  << r.object << ", type " << r.content_type << ", range = ";
    range(out, r.range);
    out << ")";
}

void describe(std::ostream& out,
              const AraControl::RequestAudioSourceContentAnalysis& r) {
    dc(out, r.dc) << "requestAudioSourceContentAnalysis(" << r.audio_source
                  << ", " << r.content_types.size() << " content types)";
}

void describe(std::ostream& out,
              const AraControl::GetPlaybackRegionHeadAndTailTime& r) {
    dc(out, r.dc) << "getPlaybackRegionHeadAndTailTime(" << r.playback_region
                  << ")";
}

void describe(std::ostream& out,
              const AraControl::RestoreObjectsFromArchive& r) {
    dc(out, r.dc) << "restoreObjectsFromArchive(archive " << r.archive_reader
                  << ", filter = ";
    if (r.filter) {
        out << "<" << r.filter->audio_source_archive_ids.size()
            << " audio sources, "
            << r.filter->audio_modification_archive_ids.size()
            << " audio modifications>";
    } else {
        out << "<null>";
    }
    out << ")";
}

void describe(std::ostream& out, const AraControl::StoreObjectsToArchive& r) {
    dc(out, r.dc) << "storeObjectsToArchive(archive " << r.archive_writer
                  << ", filter = ";
    if (r.filter) {
        out << "<" << r.filter->audio_sources.size() << " audio sources, "
            << r.filter->audio_modifications.size()
            << " audio modifications>";
    } else {
        out << "<null>";
    }
    out << ")";
}

void describe(std::ostream& out,
              const AraControl::ProcessingAlgorithmQuery& r) {
    if (r.audio_source) {
        dc(out, r.dc) << "getProcessingAlgorithmForAudioSource("
                      << r.audio_source << ")";
    } else {
        dc(out, r.dc) << "getProcessingAlgorithmsCount()";
    }
}

void describe(std::ostream& out,
              const AraControl::GetProcessingAlgorithmProperties& r) {
    dc(out, r.dc) << "getProcessingAlgorithmProperties(" << r.algorithm_index
                  << ")";
}

void describe(std::ostream& out,
              const AraControl::RequestProcessingAlgorithmForAudioSource& r) {
    dc(out, r.dc) << "requestProcessingAlgorithmForAudioSource("
                  << r.audio_source << ", " << r.algorithm_index << ")";
}

void describe(std::ostream& out,
              const AraControl::IsLicensedForCapabilities& r) {
    dc(out, r.dc) << "isLicensedForCapabilities(runModalActivationDialog = "
                  << (r.run_modal_activation_dialog_if_needed ? "true"
                                                              : "false")
                  << ", " << r.content_types.size()
                  << " content types, transformationFlags = "
                  << r.transformation_flags << ")";
}

void describe(std::ostream& out,
              const AraControl::StoreAudioSourceToAudioFileChunk& r) {
    dc(out, r.dc) << "storeAudioSourceToAudioFileChunk(archive "
                  << r.archive_writer << ", " << r.audio_source << ")";
}

void describe(
    std::ostream& out,
    const AraControl::IsAudioModificationPreservingAudioSourceSignal& r) {
    dc(out, r.dc) << "isAudioModificationPreservingAudioSourceSignal("
                  << r.audio_modification << ")";
}

void describe(std::ostream& out, const AraControl::ExtensionCall& r) {
    using Op = AraControl::ExtensionCall::Op;
    out << "extension " << r.extension << ": ";
    switch (r.op) {
        case Op::playback_renderer_add_playback_region:
            out << "ARAPlaybackRendererInterface::addPlaybackRegion(";
            break;
        case Op::playback_renderer_remove_playback_region:
            out << "ARAPlaybackRendererInterface::removePlaybackRegion(";
            break;
        case Op::editor_renderer_add_playback_region:
            out << "ARAEditorRendererInterface::addPlaybackRegion(";
            break;
        case Op::editor_renderer_remove_playback_region:
            out << "ARAEditorRendererInterface::removePlaybackRegion(";
            break;
        case Op::editor_renderer_add_region_sequence:
            out << "ARAEditorRendererInterface::addRegionSequence(";
            break;
        case Op::editor_renderer_remove_region_sequence:
            out << "ARAEditorRendererInterface::removeRegionSequence(";
            break;
        case Op::extension_set_playback_region:
            out << "ARAPlugInExtensionInterface::setPlaybackRegion(";
            break;
        case Op::extension_remove_playback_region:
            out << "ARAPlugInExtensionInterface::removePlaybackRegion(";
            break;
    }
    out << r.object << ")";
}

void describe(std::ostream& out,
              const AraControl::EditorViewNotifySelection& r) {
    out << "extension " << r.extension
        << ": ARAEditorViewInterface::notifySelection(";
    if (r.selection) {
        out << "<" << r.selection->playback_regions.size()
            << " playback regions, " << r.selection->region_sequences.size()
            << " region sequences, range = ";
        range(out, r.selection->time_range);
        out << ">";
    } else {
        out << "<null>";
    }
    out << ")";
}

void describe(std::ostream& out,
              const AraControl::EditorViewNotifyHideRegionSequences& r) {
    out << "extension " << r.extension
        << ": ARAEditorViewInterface::notifyHideRegionSequences("
        << r.region_sequences.size() << " region sequences)";
}

void describe(std::ostream& out, const AraCallback::CreateAudioReader& r) {
    dc(out, r.dc) << "createAudioReaderForSource(" << r.audio_source
                  << ", use64BitSamples = "
                  << (r.use_64_bit_samples ? "true" : "false") << ")";
}

void describe(std::ostream& out, const AraCallback::ReadAudioSamples& r) {
    dc(out, r.dc) << "readAudioSamples(reader " << r.reader << ", position "
                  << r.sample_position << ", " << r.samples_per_channel
                  << " samples)";
}

void describe(std::ostream& out, const AraCallback::DestroyAudioReader& r) {
    dc(out, r.dc) << "destroyAudioReader(" << r.reader << ")";
}

void describe(std::ostream& out, const AraCallback::GetArchiveSize& r) {
    dc(out, r.dc) << "getArchiveSize(archive " << r.archive_reader << ")";
}

void describe(std::ostream& out, const AraCallback::ReadBytesFromArchive& r) {
    dc(out, r.dc) << "readBytesFromArchive(archive " << r.archive_reader
                  << ", position " << r.position << ", " << r.length
                  << " bytes)";
}

void describe(std::ostream& out, const AraCallback::WriteBytesToArchive& r) {
    dc(out, r.dc) << "writeBytesToArchive(archive " << r.archive_writer
                  << ", position " << r.position << ", " << r.bytes.size()
                  << " bytes)";
}

void describe(std::ostream& out,
              const AraCallback::NotifyArchivingProgress& r) {
    dc(out, r.dc) << "notifyDocument"
                  << (r.unarchiving ? "Unarchiving" : "Archiving")
                  << "Progress(" << r.value << ")";
}

void describe(std::ostream& out, const AraCallback::GetDocumentArchiveId& r) {
    dc(out, r.dc) << "getDocumentArchiveID(archive " << r.archive_reader
                  << ")";
}

void describe(std::ostream& out, const AraCallback::ContentQuery& r) {
    dc(out, r.dc) << (r.get_grade ? "get" : "is") << target_name(r.target)
                  << (r.get_grade ? "ContentGrade(" : "ContentAvailable(")
                  << r.object << ", type " << r.content_type << ")";
}

void describe(std::ostream& out, const AraCallback::CreateContentReader& r) {
    dc(out, r.dc) << "create" << target_name(r.target) << "ContentReader("
                  << r.object << ", type " << r.content_type << ", range = ";
    range(out, r.range);
    out << ")";
}

void describe(std::ostream& out,
              const AraCallback::NotifyAudioSourceAnalysisProgress& r) {
    dc(out, r.dc) << "notifyAudioSourceAnalysisProgress(" << r.audio_source
                  << ", state " << r.state << ", " << r.value << ")";
}

void describe(std::ostream& out, const AraCallback::NotifyContentChanged& r) {
    dc(out, r.dc) << "notify" << target_name(r.target) << "ContentChanged("
                  << r.object << ", range = ";
    range(out, r.range);
    out << ", flags = " << r.flags << ")";
}

void describe(std::ostream& out,
              const AraCallback::NotifyDocumentDataChanged& r) {
    dc(out, r.dc) << "notifyDocumentDataChanged()";
}

void describe(std::ostream& out, const AraCallback::PlaybackRequest& r) {
    using Op = AraCallback::PlaybackRequest::Op;
    dc(out, r.dc);
    switch (r.op) {
        case Op::start:
            out << "requestStartPlayback()";
            break;
        case Op::stop:
            out << "requestStopPlayback()";
            break;
        case Op::set_position:
            out << "requestSetPlaybackPosition(" << r.time << ")";
            break;
        case Op::set_cycle_range:
            out << "requestSetCycleRange(" << r.time << ", +" << r.duration
                << ")";
            break;
        case Op::enable_cycle:
            out << "requestEnableCycle(" << (r.enable ? "true" : "false")
                << ")";
            break;
    }
}

void describe(std::ostream& out, const Ack&) {
    out << "ACK";
}

void describe(std::ostream& out,
              const AraControl::CreateMainFactory::Response& r) {
    if (r.factory) {
        out << "<ARAFactory " << r.factory->factory << " for ";
        quoted(out, r.factory->plugin_name);
        out << ", API generations " << r.factory->lowest_api_generation
            << " to " << r.factory->highest_api_generation << ">";
    } else {
        out << "<null>";
    }
}

void describe(std::ostream& out,
              const AraControl::CreateDocumentController::Response& r) {
    if (r.functions > 0) {
        out << "<document controller with " << +r.functions << " functions>";
    } else {
        out << "<null>";
    }
}

void describe(std::ostream& out, const AraControl::Bind::Response& r) {
    if (r.interfaces) {
        out << "<extension: " << +r.interfaces->extension
            << ", playback renderer: " << +r.interfaces->playback_renderer
            << ", editor renderer: " << +r.interfaces->editor_renderer
            << ", editor view: " << +r.interfaces->editor_view << ">";
    } else {
        out << "<null>";
    }
}

void describe(std::ostream& out, const AraContentReaderResponse& r) {
    if (r.events) {
        std::visit(
            [&](const auto& list) {
                out << "<" << list.events.size() << " events>";
            },
            *r.events);
    } else {
        out << "<null>";
    }
}

void describe(
    std::ostream& out,
    const AraControl::GetPlaybackRegionHeadAndTailTime::Response& r) {
    out << "head " << r.head_time << ", tail " << r.tail_time;
}

void describe(
    std::ostream& out,
    const AraControl::GetProcessingAlgorithmProperties::Response& r) {
    if (r.properties) {
        out << "<";
        quoted(out, r.properties->name);
        out << ">";
    } else {
        out << "<null>";
    }
}

void describe(
    std::ostream& out,
    const AraControl::StoreAudioSourceToAudioFileChunk::Response& r) {
    out << (r.result ? "true" : "false") << ", documentArchiveID = ";
    quoted(out, r.document_archive_id);
    out << ", openAutomatically = "
        << (r.open_automatically ? "true" : "false");
}

void describe(std::ostream& out,
              const AraCallback::CreateAudioReader::Response& r) {
    if (r.reader) {
        out << "reader " << r.reader << " with " << r.channel_count
            << " channels";
    } else {
        out << "<null>";
    }
}

void describe(std::ostream& out,
              const AraCallback::ReadAudioSamples::Response& r) {
    out << (r.result ? "true" : "false") << ", " << r.samples.size()
        << " bytes";
}

void describe(std::ostream& out,
              const AraCallback::ReadBytesFromArchive::Response& r) {
    out << (r.result ? "true" : "false") << ", " << r.bytes.size() << " bytes";
}

void describe(std::ostream& out,
              const AraCallback::GetDocumentArchiveId::Response& r) {
    quoted(out, r.archive_id);
}
