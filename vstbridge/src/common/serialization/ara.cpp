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

#include <cstring>

// The interface IDs from `ARAVST3.h`. `DECLARE_CLASS_IID` only declares them.
namespace ARA {
DEF_CLASS_IID(IMainFactory)
DEF_CLASS_IID(IPlugInEntryPoint)
DEF_CLASS_IID(IPlugInEntryPoint2)
}  // namespace ARA

using namespace ARA;

namespace {

// The end offsets of each versioned struct's members, in this side's layout

constexpr std::array<size_t, 2> document_properties_ends{
    VSTBRIDGE_ARA_END(ARADocumentProperties, structSize),
    VSTBRIDGE_ARA_END(ARADocumentProperties, name)};

constexpr std::array<size_t, 4> musical_context_properties_ends{
    VSTBRIDGE_ARA_END(ARAMusicalContextProperties, structSize),
    VSTBRIDGE_ARA_END(ARAMusicalContextProperties, name),
    VSTBRIDGE_ARA_END(ARAMusicalContextProperties, orderIndex),
    VSTBRIDGE_ARA_END(ARAMusicalContextProperties, color)};

constexpr std::array<size_t, 5> region_sequence_properties_ends{
    VSTBRIDGE_ARA_END(ARARegionSequenceProperties, structSize),
    VSTBRIDGE_ARA_END(ARARegionSequenceProperties, name),
    VSTBRIDGE_ARA_END(ARARegionSequenceProperties, orderIndex),
    VSTBRIDGE_ARA_END(ARARegionSequenceProperties, musicalContextRef),
    VSTBRIDGE_ARA_END(ARARegionSequenceProperties, color)};

constexpr std::array<size_t, 9> audio_source_properties_ends{
    VSTBRIDGE_ARA_END(ARAAudioSourceProperties, structSize),
    VSTBRIDGE_ARA_END(ARAAudioSourceProperties, name),
    VSTBRIDGE_ARA_END(ARAAudioSourceProperties, persistentID),
    VSTBRIDGE_ARA_END(ARAAudioSourceProperties, sampleCount),
    VSTBRIDGE_ARA_END(ARAAudioSourceProperties, sampleRate),
    VSTBRIDGE_ARA_END(ARAAudioSourceProperties, channelCount),
    VSTBRIDGE_ARA_END(ARAAudioSourceProperties, merits64BitSamples),
    VSTBRIDGE_ARA_END(ARAAudioSourceProperties, channelArrangementDataType),
    VSTBRIDGE_ARA_END(ARAAudioSourceProperties, channelArrangement)};

constexpr std::array<size_t, 3> audio_modification_properties_ends{
    VSTBRIDGE_ARA_END(ARAAudioModificationProperties, structSize),
    VSTBRIDGE_ARA_END(ARAAudioModificationProperties, name),
    VSTBRIDGE_ARA_END(ARAAudioModificationProperties, persistentID)};

constexpr std::array<size_t, 10> playback_region_properties_ends{
    VSTBRIDGE_ARA_END(ARAPlaybackRegionProperties, structSize),
    VSTBRIDGE_ARA_END(ARAPlaybackRegionProperties, transformationFlags),
    VSTBRIDGE_ARA_END(ARAPlaybackRegionProperties, startInModificationTime),
    VSTBRIDGE_ARA_END(ARAPlaybackRegionProperties, durationInModificationTime),
    VSTBRIDGE_ARA_END(ARAPlaybackRegionProperties, startInPlaybackTime),
    VSTBRIDGE_ARA_END(ARAPlaybackRegionProperties, durationInPlaybackTime),
    VSTBRIDGE_ARA_END(ARAPlaybackRegionProperties, musicalContextRef),
    VSTBRIDGE_ARA_END(ARAPlaybackRegionProperties, regionSequenceRef),
    VSTBRIDGE_ARA_END(ARAPlaybackRegionProperties, name),
    VSTBRIDGE_ARA_END(ARAPlaybackRegionProperties, color)};

constexpr std::array<size_t, 8> restore_objects_filter_ends{
    VSTBRIDGE_ARA_END(ARARestoreObjectsFilter, structSize),
    VSTBRIDGE_ARA_END(ARARestoreObjectsFilter, documentData),
    VSTBRIDGE_ARA_END(ARARestoreObjectsFilter, audioSourceIDsCount),
    VSTBRIDGE_ARA_END(ARARestoreObjectsFilter, audioSourceArchiveIDs),
    VSTBRIDGE_ARA_END(ARARestoreObjectsFilter, audioSourceCurrentIDs),
    VSTBRIDGE_ARA_END(ARARestoreObjectsFilter, audioModificationIDsCount),
    VSTBRIDGE_ARA_END(ARARestoreObjectsFilter, audioModificationArchiveIDs),
    VSTBRIDGE_ARA_END(ARARestoreObjectsFilter, audioModificationCurrentIDs)};

constexpr std::array<size_t, 6> store_objects_filter_ends{
    VSTBRIDGE_ARA_END(ARAStoreObjectsFilter, structSize),
    VSTBRIDGE_ARA_END(ARAStoreObjectsFilter, documentData),
    VSTBRIDGE_ARA_END(ARAStoreObjectsFilter, audioSourceRefsCount),
    VSTBRIDGE_ARA_END(ARAStoreObjectsFilter, audioSourceRefs),
    VSTBRIDGE_ARA_END(ARAStoreObjectsFilter, audioModificationRefsCount),
    VSTBRIDGE_ARA_END(ARAStoreObjectsFilter, audioModificationRefs)};

constexpr std::array<size_t, 6> view_selection_ends{
    VSTBRIDGE_ARA_END(ARAViewSelection, structSize),
    VSTBRIDGE_ARA_END(ARAViewSelection, playbackRegionRefsCount),
    VSTBRIDGE_ARA_END(ARAViewSelection, playbackRegionRefs),
    VSTBRIDGE_ARA_END(ARAViewSelection, regionSequenceRefsCount),
    VSTBRIDGE_ARA_END(ARAViewSelection, regionSequenceRefs),
    VSTBRIDGE_ARA_END(ARAViewSelection, timeRange)};

constexpr std::array<size_t, 3> processing_algorithm_properties_ends{
    VSTBRIDGE_ARA_END(ARAProcessingAlgorithmProperties, structSize),
    VSTBRIDGE_ARA_END(ARAProcessingAlgorithmProperties, persistentID),
    VSTBRIDGE_ARA_END(ARAProcessingAlgorithmProperties, name)};

constexpr std::array<size_t, 18> factory_ends{
    VSTBRIDGE_ARA_END(ARAFactory, structSize),
    VSTBRIDGE_ARA_END(ARAFactory, lowestSupportedApiGeneration),
    VSTBRIDGE_ARA_END(ARAFactory, highestSupportedApiGeneration),
    VSTBRIDGE_ARA_END(ARAFactory, factoryID),
    VSTBRIDGE_ARA_END(ARAFactory, initializeARAWithConfiguration),
    VSTBRIDGE_ARA_END(ARAFactory, uninitializeARA),
    VSTBRIDGE_ARA_END(ARAFactory, plugInName),
    VSTBRIDGE_ARA_END(ARAFactory, manufacturerName),
    VSTBRIDGE_ARA_END(ARAFactory, informationURL),
    VSTBRIDGE_ARA_END(ARAFactory, version),
    VSTBRIDGE_ARA_END(ARAFactory, createDocumentControllerWithDocument),
    VSTBRIDGE_ARA_END(ARAFactory, documentArchiveID),
    VSTBRIDGE_ARA_END(ARAFactory, compatibleDocumentArchiveIDsCount),
    VSTBRIDGE_ARA_END(ARAFactory, compatibleDocumentArchiveIDs),
    VSTBRIDGE_ARA_END(ARAFactory, analyzeableContentTypesCount),
    VSTBRIDGE_ARA_END(ARAFactory, analyzeableContentTypes),
    VSTBRIDGE_ARA_END(ARAFactory, supportedPlaybackTransformationFlags),
    VSTBRIDGE_ARA_END(ARAFactory, supportsStoringAudioFileChunks)};

constexpr std::array<size_t, 11> host_instance_ends{
    VSTBRIDGE_ARA_END(ARADocumentControllerHostInstance, structSize),
    VSTBRIDGE_ARA_END(ARADocumentControllerHostInstance,
                      audioAccessControllerHostRef),
    VSTBRIDGE_ARA_END(ARADocumentControllerHostInstance,
                      audioAccessControllerInterface),
    VSTBRIDGE_ARA_END(ARADocumentControllerHostInstance,
                      archivingControllerHostRef),
    VSTBRIDGE_ARA_END(ARADocumentControllerHostInstance,
                      archivingControllerInterface),
    VSTBRIDGE_ARA_END(ARADocumentControllerHostInstance,
                      contentAccessControllerHostRef),
    VSTBRIDGE_ARA_END(ARADocumentControllerHostInstance,
                      contentAccessControllerInterface),
    VSTBRIDGE_ARA_END(ARADocumentControllerHostInstance,
                      modelUpdateControllerHostRef),
    VSTBRIDGE_ARA_END(ARADocumentControllerHostInstance,
                      modelUpdateControllerInterface),
    VSTBRIDGE_ARA_END(ARADocumentControllerHostInstance,
                      playbackControllerHostRef),
    VSTBRIDGE_ARA_END(ARADocumentControllerHostInstance,
                      playbackControllerInterface)};

constexpr std::array<size_t, 9> extension_instance_ends{
    VSTBRIDGE_ARA_END(ARAPlugInExtensionInstance, structSize),
    VSTBRIDGE_ARA_END(ARAPlugInExtensionInstance, plugInExtensionRef),
    VSTBRIDGE_ARA_END(ARAPlugInExtensionInstance, plugInExtensionInterface),
    VSTBRIDGE_ARA_END(ARAPlugInExtensionInstance, playbackRendererRef),
    VSTBRIDGE_ARA_END(ARAPlugInExtensionInstance, playbackRendererInterface),
    VSTBRIDGE_ARA_END(ARAPlugInExtensionInstance, editorRendererRef),
    VSTBRIDGE_ARA_END(ARAPlugInExtensionInstance, editorRendererInterface),
    VSTBRIDGE_ARA_END(ARAPlugInExtensionInstance, editorViewRef),
    VSTBRIDGE_ARA_END(ARAPlugInExtensionInstance, editorViewInterface)};

/**
 * The most function slots any ARA interface struct has. Used to bound
 * `ara_functions_in()` for interfaces whose struct is passed as a plain
 * pointer.
 */
constexpr size_t max_interface_functions = 255;

/**
 * The size of a channel arrangement, or 0 for a type the bridge doesn't carry.
 */
size_t channel_arrangement_size(ARAChannelArrangementDataType type,
                                ARAChannelCount channel_count) noexcept {
    switch (type) {
        case kARAChannelArrangementVST3SpeakerArrangement:
            // `Steinberg::Vst::SpeakerArrangement` is a `uint64`
            return 8;
        case kARAChannelArrangementCLAPChannelMap:
            // One `uint8_t` per channel
            return channel_count > 0 ? static_cast<size_t>(channel_count) : 0;
        case kARAChannelArrangementCLAPAmbisonicInfo:
            // `clap_ambisonic_config_t`: two `uint32_t`s
            return 8;
        default:
            return 0;
    }
}

std::vector<std::string> copy_ids(const ARAPersistentID* ids,
                                  ARASize count) {
    std::vector<std::string> result;
    if (!ids) {
        return result;
    }

    count = std::min<ARASize>(count, ara_limits::max_ids);
    result.reserve(count);
    for (ARASize i = 0; i < count; i++) {
        result.emplace_back(ids[i] ? ids[i] : "");
    }

    return result;
}

template <typename Ref>
std::vector<AraId> copy_refs(const Ref* refs, ARASize count) {
    std::vector<AraId> result;
    if (!refs) {
        return result;
    }

    count = std::min<ARASize>(count, ara_limits::max_ids);
    result.reserve(count);
    for (ARASize i = 0; i < count; i++) {
        result.push_back(ara_id(refs[i]));
    }

    return result;
}

std::vector<ARAPersistentID> id_pointers(
    const std::vector<std::string>& ids) {
    std::vector<ARAPersistentID> result;
    result.reserve(ids.size());
    for (const auto& id : ids) {
        result.push_back(id.c_str());
    }

    return result;
}

}  // namespace

uint8_t ara_functions_in(const void* interface_struct,
                         size_t max_functions) noexcept {
    if (!interface_struct) {
        return 0;
    }

    const auto* words = static_cast<const uintptr_t*>(interface_struct);
    const ARASize struct_size = words[0];
    if (struct_size <= sizeof(ARASize)) {
        return 0;
    }

    size_t functions = std::min(
        {(struct_size - sizeof(ARASize)) / sizeof(void (*)()), max_functions,
         max_interface_functions});
    while (functions > 0 && words[functions] == 0) {
        functions--;
    }

    return static_cast<uint8_t>(functions);
}

std::optional<AraColor> AraColor::from(const ARAColor* color) noexcept {
    if (!color) {
        return std::nullopt;
    }

    return AraColor{color->r, color->g, color->b};
}

std::optional<AraTimeRange> AraTimeRange::from(
    const ARAContentTimeRange* range) noexcept {
    if (!range) {
        return std::nullopt;
    }

    return AraTimeRange{range->start, range->duration};
}

AraDocumentProperties AraDocumentProperties::from(
    const ARADocumentProperties* p) {
    AraDocumentProperties result;
    if (!p) {
        return result;
    }

    result.fields = ara_fields_in(p->structSize, document_properties_ends);
    if (result.fields > 1) {
        result.name = ara_string(p->name);
    }

    return result;
}

ARADocumentProperties AraDocumentProperties::to_ara() const noexcept {
    ARADocumentProperties p{};
    p.structSize = ara_size_for(fields, document_properties_ends);
    p.name = ara_c_str(name);

    return p;
}

AraMusicalContextProperties AraMusicalContextProperties::from(
    const ARAMusicalContextProperties* p) {
    AraMusicalContextProperties result;
    if (!p) {
        return result;
    }

    result.fields =
        ara_fields_in(p->structSize, musical_context_properties_ends);
    if (result.fields > 1) {
        result.name = ara_string(p->name);
    }
    if (result.fields > 2) {
        result.order_index = p->orderIndex;
    }
    if (result.fields > 3) {
        result.color = AraColor::from(p->color);
    }

    return result;
}

ARAMusicalContextProperties AraMusicalContextProperties::to_ara(
    ARAColor& color_storage) const {
    ARAMusicalContextProperties p{};
    p.structSize = ara_size_for(fields, musical_context_properties_ends);
    p.name = ara_c_str(name);
    p.orderIndex = order_index;
    if (color) {
        color_storage = color->to_ara();
        p.color = &color_storage;
    }

    return p;
}

AraRegionSequenceProperties AraRegionSequenceProperties::from(
    const ARARegionSequenceProperties* p) {
    AraRegionSequenceProperties result;
    if (!p) {
        return result;
    }

    result.fields =
        ara_fields_in(p->structSize, region_sequence_properties_ends);
    if (result.fields > 1) {
        result.name = ara_string(p->name);
    }
    if (result.fields > 2) {
        result.order_index = p->orderIndex;
    }
    if (result.fields > 3) {
        result.musical_context = ara_id(p->musicalContextRef);
    }
    if (result.fields > 4) {
        result.color = AraColor::from(p->color);
    }

    return result;
}

AraAudioSourceProperties AraAudioSourceProperties::from(
    const ARAAudioSourceProperties* p) {
    AraAudioSourceProperties result;
    if (!p) {
        return result;
    }

    result.fields = ara_fields_in(p->structSize, audio_source_properties_ends);
    if (result.fields > 1) {
        result.name = ara_string(p->name);
    }
    if (result.fields > 2) {
        result.persistent_id = ara_string(p->persistentID);
    }
    if (result.fields > 3) {
        result.sample_count = p->sampleCount;
    }
    if (result.fields > 4) {
        result.sample_rate = p->sampleRate;
    }
    if (result.fields > 5) {
        result.channel_count = p->channelCount;
    }
    if (result.fields > 6) {
        result.merits_64_bit_samples = p->merits64BitSamples;
    }
    if (result.fields > 8) {
        const size_t size = channel_arrangement_size(
            p->channelArrangementDataType, p->channelCount);
        if (p->channelArrangement && size > 0 &&
            size <= ara_limits::max_channels) {
            const auto* data =
                static_cast<const uint8_t*>(p->channelArrangement);
            result.channel_arrangement_data_type =
                p->channelArrangementDataType;
            result.channel_arrangement.assign(data, data + size);
        } else {
            result.channel_arrangement_data_type =
                kARAChannelArrangementUndefined;
        }
    } else if (result.fields > 7) {
        // Only the type without the data isn't useful to anyone
        result.fields = 7;
    }

    return result;
}

ARAAudioSourceProperties AraAudioSourceProperties::to_ara() const noexcept {
    ARAAudioSourceProperties p{};
    p.structSize = ara_size_for(fields, audio_source_properties_ends);
    p.name = ara_c_str(name);
    p.persistentID = ara_c_str(persistent_id);
    p.sampleCount = sample_count;
    p.sampleRate = sample_rate;
    p.channelCount = channel_count;
    p.merits64BitSamples = merits_64_bit_samples;

    // The other side may have sent anything, so this only passes on an
    // arrangement that has the size its type needs
    const size_t size = channel_arrangement_size(channel_arrangement_data_type,
                                                 channel_count);
    if (size > 0 && channel_arrangement.size() == size) {
        p.channelArrangementDataType = channel_arrangement_data_type;
        p.channelArrangement = channel_arrangement.data();
    } else {
        p.channelArrangementDataType = kARAChannelArrangementUndefined;
        p.channelArrangement = nullptr;
    }

    return p;
}

AraAudioModificationProperties AraAudioModificationProperties::from(
    const ARAAudioModificationProperties* p) {
    AraAudioModificationProperties result;
    if (!p) {
        return result;
    }

    result.fields =
        ara_fields_in(p->structSize, audio_modification_properties_ends);
    if (result.fields > 1) {
        result.name = ara_string(p->name);
    }
    if (result.fields > 2) {
        result.persistent_id = ara_string(p->persistentID);
    }

    return result;
}

ARAAudioModificationProperties AraAudioModificationProperties::to_ara()
    const noexcept {
    ARAAudioModificationProperties p{};
    p.structSize = ara_size_for(fields, audio_modification_properties_ends);
    p.name = ara_c_str(name);
    p.persistentID = ara_c_str(persistent_id);

    return p;
}

AraPlaybackRegionProperties AraPlaybackRegionProperties::from(
    const ARAPlaybackRegionProperties* p) {
    AraPlaybackRegionProperties result;
    if (!p) {
        return result;
    }

    result.fields =
        ara_fields_in(p->structSize, playback_region_properties_ends);
    if (result.fields > 1) {
        result.transformation_flags = p->transformationFlags;
    }
    if (result.fields > 2) {
        result.start_in_modification_time = p->startInModificationTime;
    }
    if (result.fields > 3) {
        result.duration_in_modification_time = p->durationInModificationTime;
    }
    if (result.fields > 4) {
        result.start_in_playback_time = p->startInPlaybackTime;
    }
    if (result.fields > 5) {
        result.duration_in_playback_time = p->durationInPlaybackTime;
    }
    if (result.fields > 6) {
        result.musical_context = ara_id(p->musicalContextRef);
    }
    if (result.fields > 7) {
        result.region_sequence = ara_id(p->regionSequenceRef);
    }
    if (result.fields > 8) {
        result.name = ara_string(p->name);
    }
    if (result.fields > 9) {
        result.color = AraColor::from(p->color);
    }

    return result;
}

AraRestoreObjectsFilter AraRestoreObjectsFilter::from(
    const ARARestoreObjectsFilter* p) {
    AraRestoreObjectsFilter result;
    if (!p) {
        return result;
    }

    // `kARARestoreObjectsFilterMinSize` is the whole struct, so a shorter
    // filter isn't valid
    result.fields = ara_fields_in(p->structSize, restore_objects_filter_ends);
    if (result.fields < restore_objects_filter_ends.size()) {
        result.fields = 0;
        return result;
    }

    result.document_data = p->documentData;
    result.audio_source_archive_ids =
        copy_ids(p->audioSourceArchiveIDs, p->audioSourceIDsCount);
    if (p->audioSourceCurrentIDs) {
        result.audio_source_current_ids =
            copy_ids(p->audioSourceCurrentIDs, p->audioSourceIDsCount);
    }
    result.audio_modification_archive_ids = copy_ids(
        p->audioModificationArchiveIDs, p->audioModificationIDsCount);
    if (p->audioModificationCurrentIDs) {
        result.audio_modification_current_ids = copy_ids(
            p->audioModificationCurrentIDs, p->audioModificationIDsCount);
    }

    return result;
}

AraRestoreObjectsFilterStorage::AraRestoreObjectsFilterStorage(
    const AraRestoreObjectsFilter& f)
    : filter(),
      source_archive_ids_(id_pointers(f.audio_source_archive_ids)),
      modification_archive_ids_(id_pointers(f.audio_modification_archive_ids)) {
    // A current ID list maps the archive IDs one to one. One that doesn't
    // match can't have come from a valid filter, so it's dropped.
    if (f.audio_source_current_ids &&
        f.audio_source_current_ids->size() == source_archive_ids_.size()) {
        source_current_ids_ = id_pointers(*f.audio_source_current_ids);
    }
    if (f.audio_modification_current_ids &&
        f.audio_modification_current_ids->size() ==
            modification_archive_ids_.size()) {
        modification_current_ids_ =
            id_pointers(*f.audio_modification_current_ids);
    }

    filter.structSize = ara_size_for(f.fields, restore_objects_filter_ends);
    filter.documentData = f.document_data;
    filter.audioSourceIDsCount = source_archive_ids_.size();
    filter.audioSourceArchiveIDs =
        source_archive_ids_.empty() ? nullptr : source_archive_ids_.data();
    filter.audioSourceCurrentIDs =
        source_current_ids_.empty() ? nullptr : source_current_ids_.data();
    filter.audioModificationIDsCount = modification_archive_ids_.size();
    filter.audioModificationArchiveIDs = modification_archive_ids_.empty()
                                             ? nullptr
                                             : modification_archive_ids_.data();
    filter.audioModificationCurrentIDs =
        modification_current_ids_.empty() ? nullptr
                                          : modification_current_ids_.data();
}

AraStoreObjectsFilter AraStoreObjectsFilter::from(
    const ARAStoreObjectsFilter* p) {
    AraStoreObjectsFilter result;
    if (!p) {
        return result;
    }

    result.fields = ara_fields_in(p->structSize, store_objects_filter_ends);
    if (result.fields < store_objects_filter_ends.size()) {
        result.fields = 0;
        return result;
    }

    result.document_data = p->documentData;
    result.audio_sources =
        copy_refs(p->audioSourceRefs, p->audioSourceRefsCount);
    result.audio_modifications =
        copy_refs(p->audioModificationRefs, p->audioModificationRefsCount);

    return result;
}

AraViewSelection AraViewSelection::from(const ARAViewSelection* p) {
    AraViewSelection result;
    if (!p) {
        return result;
    }

    result.fields = ara_fields_in(p->structSize, view_selection_ends);
    if (result.fields > 2) {
        result.playback_regions =
            copy_refs(p->playbackRegionRefs, p->playbackRegionRefsCount);
    }
    if (result.fields > 4) {
        result.region_sequences =
            copy_refs(p->regionSequenceRefs, p->regionSequenceRefsCount);
    }
    if (result.fields > 5) {
        result.time_range = AraTimeRange::from(p->timeRange);
    }

    return result;
}

AraProcessingAlgorithmProperties AraProcessingAlgorithmProperties::from(
    const ARAProcessingAlgorithmProperties* p) {
    AraProcessingAlgorithmProperties result;
    if (!p) {
        return result;
    }

    result.fields =
        ara_fields_in(p->structSize, processing_algorithm_properties_ends);
    if (result.fields > 1) {
        result.persistent_id = ara_string(p->persistentID);
    }
    if (result.fields > 2) {
        result.name = ara_string(p->name);
    }

    return result;
}

ARAProcessingAlgorithmProperties AraProcessingAlgorithmProperties::to_ara()
    const noexcept {
    ARAProcessingAlgorithmProperties p{};
    p.structSize = ara_size_for(fields, processing_algorithm_properties_ends);
    p.persistentID = ara_c_str(persistent_id);
    p.name = ara_c_str(name);

    return p;
}

const std::array<size_t, 18>& ara_factory_ends() noexcept {
    return factory_ends;
}

AraFactoryInfo AraFactoryInfo::from(AraId factory, const ARAFactory* p) {
    AraFactoryInfo result;
    result.factory = factory;
    if (!p) {
        return result;
    }

    result.fields = ara_fields_in(p->structSize, factory_ends);
    if (result.fields > 1) {
        result.lowest_api_generation = p->lowestSupportedApiGeneration;
    }
    if (result.fields > 2) {
        result.highest_api_generation = p->highestSupportedApiGeneration;
    }
    if (result.fields > 3) {
        result.factory_id = ara_string(p->factoryID);
    }
    if (result.fields > 6) {
        result.plugin_name = ara_string(p->plugInName);
    }
    if (result.fields > 7) {
        result.manufacturer_name = ara_string(p->manufacturerName);
    }
    if (result.fields > 8) {
        result.information_url = ara_string(p->informationURL);
    }
    if (result.fields > 9) {
        result.version = ara_string(p->version);
    }
    if (result.fields > 11) {
        result.document_archive_id = ara_string(p->documentArchiveID);
    }
    if (result.fields > 13) {
        result.compatible_document_archive_ids =
            copy_ids(p->compatibleDocumentArchiveIDs,
                     p->compatibleDocumentArchiveIDsCount);
    }
    if (result.fields > 15 && p->analyzeableContentTypes) {
        const ARASize count =
            std::min<ARASize>(p->analyzeableContentTypesCount,
                              ara_limits::max_content_types);
        result.analyzeable_content_types.assign(
            p->analyzeableContentTypes, p->analyzeableContentTypes + count);
    }
    if (result.fields > 16) {
        result.supported_playback_transformation_flags =
            p->supportedPlaybackTransformationFlags;
    }
    if (result.fields > 17) {
        result.supports_storing_audio_file_chunks =
            p->supportsStoringAudioFileChunks;
    }

    return result;
}

AraHostInterfaces AraHostInterfaces::from(
    const ARADocumentControllerHostInstance* p) noexcept {
    AraHostInterfaces result;
    if (!p) {
        return result;
    }

    const uint8_t fields = ara_fields_in(p->structSize, host_instance_ends);
    if (fields > 2) {
        result.audio_access = ara_functions_in(
            p->audioAccessControllerInterface, max_interface_functions);
    }
    if (fields > 4) {
        result.archiving = ara_functions_in(p->archivingControllerInterface,
                                            max_interface_functions);
    }
    if (fields > 6) {
        result.content_access = ara_functions_in(
            p->contentAccessControllerInterface, max_interface_functions);
    }
    if (fields > 8) {
        result.model_update = ara_functions_in(
            p->modelUpdateControllerInterface, max_interface_functions);
    }
    if (fields > 10) {
        result.playback = ara_functions_in(p->playbackControllerInterface,
                                           max_interface_functions);
    }

    return result;
}

AraExtensionInterfaces AraExtensionInterfaces::from(
    const ARAPlugInExtensionInstance* p) noexcept {
    AraExtensionInterfaces result;
    if (!p) {
        return result;
    }

    const uint8_t fields =
        ara_fields_in(p->structSize, extension_instance_ends);
    if (fields > 2) {
        result.extension = ara_functions_in(p->plugInExtensionInterface,
                                            max_interface_functions);
    }
    if (fields > 4) {
        result.playback_renderer = ara_functions_in(
            p->playbackRendererInterface, max_interface_functions);
    }
    if (fields > 6) {
        result.editor_renderer = ara_functions_in(p->editorRendererInterface,
                                                  max_interface_functions);
    }
    if (fields > 8) {
        result.editor_view = ara_functions_in(p->editorViewInterface,
                                              max_interface_functions);
    }

    return result;
}

bool ara_content_type_supported(ARAContentType type) noexcept {
    switch (type) {
        case kARAContentTypeNotes:
        case kARAContentTypeTempoEntries:
        case kARAContentTypeBarSignatures:
        case kARAContentTypeStaticTuning:
        case kARAContentTypeKeySignatures:
        case kARAContentTypeSheetChords:
            return true;
        default:
            return false;
    }
}

AraContentEventCache::AraContentEventCache(AraContentEvents events)
    : events_(std::move(events)) {
    // The converted structs point into `events_`' strings, so `events_` must
    // not change after this
    std::visit(
        [&]<typename T>(const AraEventList<T>& list) {
            if constexpr (std::is_same_v<T, AraNote>) {
                std::vector<ARAContentNote> out;
                out.reserve(list.events.size());
                for (const auto& e : list.events) {
                    out.push_back({e.frequency, e.pitch_number, e.volume,
                                   e.start_position, e.attack_duration,
                                   e.note_duration, e.signal_duration});
                }
                converted_ = std::move(out);
            } else if constexpr (std::is_same_v<T, AraTempoEntry>) {
                std::vector<ARAContentTempoEntry> out;
                out.reserve(list.events.size());
                for (const auto& e : list.events) {
                    out.push_back({e.time_position, e.quarter_position});
                }
                converted_ = std::move(out);
            } else if constexpr (std::is_same_v<T, AraBarSignature>) {
                std::vector<ARAContentBarSignature> out;
                out.reserve(list.events.size());
                for (const auto& e : list.events) {
                    out.push_back({e.numerator, e.denominator, e.position});
                }
                converted_ = std::move(out);
            } else if constexpr (std::is_same_v<T, AraTuning>) {
                std::vector<ARAContentTuning> out;
                out.reserve(list.events.size());
                for (const auto& e : list.events) {
                    ARAContentTuning tuning{};
                    tuning.concertPitchFrequency = e.concert_pitch_frequency;
                    tuning.root = e.root;
                    std::copy(e.tunings.begin(), e.tunings.end(),
                              std::begin(tuning.tunings));
                    tuning.name = ara_c_str(e.name);
                    out.push_back(tuning);
                }
                converted_ = std::move(out);
            } else if constexpr (std::is_same_v<T, AraKeySignature>) {
                std::vector<ARAContentKeySignature> out;
                out.reserve(list.events.size());
                for (const auto& e : list.events) {
                    ARAContentKeySignature key{};
                    key.root = e.root;
                    std::copy(e.intervals.begin(), e.intervals.end(),
                              std::begin(key.intervals));
                    key.name = ara_c_str(e.name);
                    key.position = e.position;
                    out.push_back(key);
                }
                converted_ = std::move(out);
            } else if constexpr (std::is_same_v<T, AraChord>) {
                std::vector<ARAContentChord> out;
                out.reserve(list.events.size());
                for (const auto& e : list.events) {
                    ARAContentChord chord{};
                    chord.root = e.root;
                    chord.bass = e.bass;
                    std::copy(e.intervals.begin(), e.intervals.end(),
                              std::begin(chord.intervals));
                    chord.name = ara_c_str(e.name);
                    chord.position = e.position;
                    out.push_back(chord);
                }
                converted_ = std::move(out);
            }
        },
        events_);
}

int32_t AraContentEventCache::count() const noexcept {
    return std::visit(
        [](const auto& v) { return static_cast<int32_t>(v.size()); },
        converted_);
}

const void* AraContentEventCache::get(int32_t index) const noexcept {
    return std::visit(
        [index](const auto& v) -> const void* {
            if (index < 0 || static_cast<size_t>(index) >= v.size()) {
                return nullptr;
            }
            return &v[index];
        },
        converted_);
}
