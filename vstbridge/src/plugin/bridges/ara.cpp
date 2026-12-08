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

#include <atomic>
#include <cstring>

#include "../../common/utils.h"

using namespace ARA;

namespace {

std::atomic<AraId> next_ara_id{1};

/**
 * Whether the DAW's interface struct has a function, and it's not null.
 */
#define VSTBRIDGE_HOST_HAS(interface, Type, member) \
    ((interface) && ARA_IMPLEMENTS_FIELD(interface, Type, member) && \
     (interface)->member)

std::optional<ARAContentTimeRange> time_range(
    const std::optional<AraTimeRange>& range) {
    if (range) {
        return range->to_ara();
    } else {
        return std::nullopt;
    }
}

const ARAContentTimeRange* pointer(
    const std::optional<ARAContentTimeRange>& range) {
    return range ? &*range : nullptr;
}

// Factory slots. `ARAFactory`'s functions take no argument that says which
// factory they're called on, so every factory the bridge hands out gets its
// own set of functions. These are static functions bound to a slot index. A
// plugin library normally has a single ARA factory, and this file is part of
// every bridged plugin's own copy of the library.

constexpr size_t factory_slot_count = 32;

std::mutex factory_slots_mutex;
std::array<std::atomic<AraNativeFactory*>, factory_slot_count> factory_slots{};

template <size_t N>
struct FactorySlot {
    static void ARA_CALL
    initialize(const ARAInterfaceConfiguration* config) noexcept {
        AraNativeFactory* factory = factory_slots[N].load();
        if (!factory || !config) {
            return;
        }

        // The DAW's assert function stays here. The Wine side installs one
        // that writes the plugin's assertions to the log.
        factory->bridge.send(AraControl::InitializeAra{
            .factory = factory->info.factory,
            .desired_api_generation = config->desiredApiGeneration});
    }

    static void ARA_CALL uninitialize() noexcept {
        if (AraNativeFactory* factory = factory_slots[N].load()) {
            factory->bridge.send(
                AraControl::UninitializeAra{.factory = factory->info.factory});
        }
    }

    static const ARADocumentControllerInstance* ARA_CALL
    create_document_controller(const ARADocumentControllerHostInstance* host,
                               const ARADocumentProperties* properties) {
        AraNativeFactory* factory = factory_slots[N].load();
        if (!factory) {
            return nullptr;
        }

        return factory->bridge.create_document_controller(*factory, host,
                                                          properties);
    }
};

struct FactorySlotFunctions {
    void(ARA_CALL* initialize)(const ARAInterfaceConfiguration*);
    void(ARA_CALL* uninitialize)();
    const ARADocumentControllerInstance*(ARA_CALL* create_document_controller)(
        const ARADocumentControllerHostInstance*,
        const ARADocumentProperties*);
};

template <size_t... I>
constexpr std::array<FactorySlotFunctions, sizeof...(I)> make_factory_slots(
    std::index_sequence<I...>) {
    return {FactorySlotFunctions{&FactorySlot<I>::initialize,
                                 &FactorySlot<I>::uninitialize,
                                 &FactorySlot<I>::create_document_controller}...};
}

constexpr std::array<FactorySlotFunctions, factory_slot_count>
    factory_slot_functions =
        make_factory_slots(std::make_index_sequence<factory_slot_count>{});

// The document controller's functions. The DAW's document controller ref is
// a pointer to the `AraNativeDocumentController`.

AraNativeDocumentController& dc_of(ARADocumentControllerRef ref) noexcept {
    return *reinterpret_cast<AraNativeDocumentController*>(ref);
}

void ARA_CALL destroy_document_controller(ARADocumentControllerRef ref) {
    AraNativeDocumentController& dc = dc_of(ref);
    dc.bridge.destroy_document_controller(dc);
}

const ARAFactory* ARA_CALL get_factory(ARADocumentControllerRef ref) {
    return &dc_of(ref).factory.factory;
}

void document_call(ARADocumentControllerRef ref,
                   AraControl::DocumentCall::Op op) {
    AraNativeDocumentController& dc = dc_of(ref);
    dc.bridge.send(AraControl::DocumentCall{.dc = dc.id, .op = op});
}

void ARA_CALL begin_editing(ARADocumentControllerRef ref) {
    document_call(ref, AraControl::DocumentCall::Op::begin_editing);
}

void ARA_CALL end_editing(ARADocumentControllerRef ref) {
    document_call(ref, AraControl::DocumentCall::Op::end_editing);
}

void ARA_CALL notify_model_updates(ARADocumentControllerRef ref) {
    document_call(ref, AraControl::DocumentCall::Op::notify_model_updates);
}

/**
 * Run a call that uses one of the DAW's archive readers or writers. The
 * archive gets an id for the duration of the call.
 */
template <typename F>
auto with_archive(AraNativeDocumentController& dc, void* host_ref, F&& fn) {
    const AraId archive = ara_new_id();
    dc.add_host_ref(archive, host_ref);
    auto result = fn(archive);
    dc.remove_host_ref(archive);

    return result;
}

ARABool legacy_archive_call(ARADocumentControllerRef ref,
                            AraControl::LegacyArchiveCall::Op op,
                            void* archive_host_ref) {
    AraNativeDocumentController& dc = dc_of(ref);
    return with_archive(dc, archive_host_ref, [&](AraId archive) {
        return static_cast<ARABool>(
            dc.bridge.send(AraControl::LegacyArchiveCall{
                .dc = dc.id, .op = op, .archive = archive}));
    });
}

ARABool ARA_CALL
begin_restoring_document_from_archive(ARADocumentControllerRef ref,
                                      ARAArchiveReaderHostRef reader) {
    return legacy_archive_call(
        ref, AraControl::LegacyArchiveCall::Op::begin_restoring, reader);
}

ARABool ARA_CALL
end_restoring_document_from_archive(ARADocumentControllerRef ref,
                                    ARAArchiveReaderHostRef reader) {
    return legacy_archive_call(
        ref, AraControl::LegacyArchiveCall::Op::end_restoring, reader);
}

ARABool ARA_CALL store_document_to_archive(ARADocumentControllerRef ref,
                                           ARAArchiveWriterHostRef writer) {
    return legacy_archive_call(ref, AraControl::LegacyArchiveCall::Op::store,
                               writer);
}

void ARA_CALL update_document_properties(
    ARADocumentControllerRef ref,
    const ARADocumentProperties* properties) {
    AraNativeDocumentController& dc = dc_of(ref);
    dc.bridge.send(AraControl::UpdateDocumentProperties{
        .dc = dc.id, .properties = AraDocumentProperties::from(properties)});
}

/**
 * Create a model object. The object's id is registered before the call, so
 * callbacks the plugin makes while creating it already resolve.
 */
AraId create_object(AraNativeDocumentController& dc,
                    AraControl::CreateObject::Kind kind,
                    AraId parent,
                    void* host_ref,
                    AraControl::CreateObject::Properties properties) {
    const AraId id = ara_new_id();
    dc.add_host_ref(id, host_ref);
    if (const auto* source = std::get_if<AraAudioSourceProperties>(&properties)) {
        std::unique_lock lock(dc.mutex);
        dc.channel_counts[id] = source->channel_count;
    }

    const bool created = dc.bridge.send(AraControl::CreateObject{
        .dc = dc.id,
        .kind = kind,
        .object = id,
        .parent = parent,
        .properties = std::move(properties)});
    if (!created) {
        dc.remove_host_ref(id);
        return 0;
    }

    return id;
}

void update_object(ARADocumentControllerRef ref,
                   void* object_ref,
                   AraControl::CreateObject::Properties properties) {
    AraNativeDocumentController& dc = dc_of(ref);
    const AraId id = ara_id(object_ref);
    if (const auto* source = std::get_if<AraAudioSourceProperties>(&properties)) {
        std::unique_lock lock(dc.mutex);
        dc.channel_counts[id] = source->channel_count;
    }

    dc.bridge.send(AraControl::UpdateObjectProperties{
        .dc = dc.id, .object = id, .properties = std::move(properties)});
}

void destroy_object(ARADocumentControllerRef ref,
                    AraControl::CreateObject::Kind kind,
                    void* object_ref) {
    AraNativeDocumentController& dc = dc_of(ref);
    const AraId id = ara_id(object_ref);
    dc.bridge.send(
        AraControl::DestroyObject{.dc = dc.id, .kind = kind, .object = id});
    dc.remove_host_ref(id);
}

void update_content(ARADocumentControllerRef ref,
                    AraContentTarget target,
                    void* object_ref,
                    const ARAContentTimeRange* range,
                    ARAContentUpdateFlags flags) {
    AraNativeDocumentController& dc = dc_of(ref);
    dc.bridge.send(AraControl::UpdateObjectContent{
        .dc = dc.id,
        .target = target,
        .object = ara_id(object_ref),
        .range = AraTimeRange::from(range),
        .flags = flags});
}

void object_flag_call(ARADocumentControllerRef ref,
                      AraControl::ObjectFlagCall::Op op,
                      void* object_ref,
                      ARABool flag) {
    AraNativeDocumentController& dc = dc_of(ref);
    dc.bridge.send(AraControl::ObjectFlagCall{
        .dc = dc.id, .op = op, .object = ara_id(object_ref), .flag = flag});
}

ARAMusicalContextRef ARA_CALL
create_musical_context(ARADocumentControllerRef ref,
                       ARAMusicalContextHostRef host_ref,
                       const ARAMusicalContextProperties* properties) {
    return ara_ref<ARAMusicalContextRef>(create_object(
        dc_of(ref), AraControl::CreateObject::Kind::musical_context, 0,
        host_ref, AraMusicalContextProperties::from(properties)));
}

void ARA_CALL update_musical_context_properties(
    ARADocumentControllerRef ref,
    ARAMusicalContextRef object,
    const ARAMusicalContextProperties* properties) {
    update_object(ref, object, AraMusicalContextProperties::from(properties));
}

void ARA_CALL update_musical_context_content(ARADocumentControllerRef ref,
                                             ARAMusicalContextRef object,
                                             const ARAContentTimeRange* range,
                                             ARAContentUpdateFlags flags) {
    update_content(ref, AraContentTarget::musical_context, object, range,
                   flags);
}

void ARA_CALL destroy_musical_context(ARADocumentControllerRef ref,
                                      ARAMusicalContextRef object) {
    destroy_object(ref, AraControl::CreateObject::Kind::musical_context,
                   object);
}

ARARegionSequenceRef ARA_CALL
create_region_sequence(ARADocumentControllerRef ref,
                       ARARegionSequenceHostRef host_ref,
                       const ARARegionSequenceProperties* properties) {
    return ara_ref<ARARegionSequenceRef>(create_object(
        dc_of(ref), AraControl::CreateObject::Kind::region_sequence, 0,
        host_ref, AraRegionSequenceProperties::from(properties)));
}

void ARA_CALL update_region_sequence_properties(
    ARADocumentControllerRef ref,
    ARARegionSequenceRef object,
    const ARARegionSequenceProperties* properties) {
    update_object(ref, object, AraRegionSequenceProperties::from(properties));
}

void ARA_CALL destroy_region_sequence(ARADocumentControllerRef ref,
                                      ARARegionSequenceRef object) {
    destroy_object(ref, AraControl::CreateObject::Kind::region_sequence,
                   object);
}

ARAAudioSourceRef ARA_CALL
create_audio_source(ARADocumentControllerRef ref,
                    ARAAudioSourceHostRef host_ref,
                    const ARAAudioSourceProperties* properties) {
    return ara_ref<ARAAudioSourceRef>(create_object(
        dc_of(ref), AraControl::CreateObject::Kind::audio_source, 0, host_ref,
        AraAudioSourceProperties::from(properties)));
}

void ARA_CALL
update_audio_source_properties(ARADocumentControllerRef ref,
                               ARAAudioSourceRef object,
                               const ARAAudioSourceProperties* properties) {
    update_object(ref, object, AraAudioSourceProperties::from(properties));
}

void ARA_CALL update_audio_source_content(ARADocumentControllerRef ref,
                                          ARAAudioSourceRef object,
                                          const ARAContentTimeRange* range,
                                          ARAContentUpdateFlags flags) {
    update_content(ref, AraContentTarget::audio_source, object, range, flags);
}

void ARA_CALL enable_audio_source_samples_access(ARADocumentControllerRef ref,
                                                 ARAAudioSourceRef object,
                                                 ARABool enable) {
    object_flag_call(
        ref, AraControl::ObjectFlagCall::Op::enable_audio_source_samples_access,
        object, enable);
}

void ARA_CALL
deactivate_audio_source_for_undo_history(ARADocumentControllerRef ref,
                                         ARAAudioSourceRef object,
                                         ARABool deactivate) {
    object_flag_call(ref,
                     AraControl::ObjectFlagCall::Op::
                         deactivate_audio_source_for_undo_history,
                     object, deactivate);
}

void ARA_CALL destroy_audio_source(ARADocumentControllerRef ref,
                                   ARAAudioSourceRef object) {
    destroy_object(ref, AraControl::CreateObject::Kind::audio_source, object);

    AraNativeDocumentController& dc = dc_of(ref);
    std::unique_lock lock(dc.mutex);
    dc.channel_counts.erase(ara_id(object));
}

ARAAudioModificationRef ARA_CALL create_audio_modification(
    ARADocumentControllerRef ref,
    ARAAudioSourceRef audio_source,
    ARAAudioModificationHostRef host_ref,
    const ARAAudioModificationProperties* properties) {
    return ara_ref<ARAAudioModificationRef>(create_object(
        dc_of(ref), AraControl::CreateObject::Kind::audio_modification,
        ara_id(audio_source), host_ref,
        AraAudioModificationProperties::from(properties)));
}

ARAAudioModificationRef ARA_CALL clone_audio_modification(
    ARADocumentControllerRef ref,
    ARAAudioModificationRef audio_modification,
    ARAAudioModificationHostRef host_ref,
    const ARAAudioModificationProperties* properties) {
    return ara_ref<ARAAudioModificationRef>(create_object(
        dc_of(ref), AraControl::CreateObject::Kind::cloned_audio_modification,
        ara_id(audio_modification), host_ref,
        AraAudioModificationProperties::from(properties)));
}

void ARA_CALL update_audio_modification_properties(
    ARADocumentControllerRef ref,
    ARAAudioModificationRef object,
    const ARAAudioModificationProperties* properties) {
    update_object(ref, object,
                  AraAudioModificationProperties::from(properties));
}

void ARA_CALL
deactivate_audio_modification_for_undo_history(ARADocumentControllerRef ref,
                                               ARAAudioModificationRef object,
                                               ARABool deactivate) {
    object_flag_call(ref,
                     AraControl::ObjectFlagCall::Op::
                         deactivate_audio_modification_for_undo_history,
                     object, deactivate);
}

void ARA_CALL destroy_audio_modification(ARADocumentControllerRef ref,
                                         ARAAudioModificationRef object) {
    destroy_object(ref, AraControl::CreateObject::Kind::audio_modification,
                   object);
}

ARAPlaybackRegionRef ARA_CALL
create_playback_region(ARADocumentControllerRef ref,
                       ARAAudioModificationRef audio_modification,
                       ARAPlaybackRegionHostRef host_ref,
                       const ARAPlaybackRegionProperties* properties) {
    return ara_ref<ARAPlaybackRegionRef>(create_object(
        dc_of(ref), AraControl::CreateObject::Kind::playback_region,
        ara_id(audio_modification), host_ref,
        AraPlaybackRegionProperties::from(properties)));
}

void ARA_CALL update_playback_region_properties(
    ARADocumentControllerRef ref,
    ARAPlaybackRegionRef object,
    const ARAPlaybackRegionProperties* properties) {
    update_object(ref, object, AraPlaybackRegionProperties::from(properties));
}

void ARA_CALL destroy_playback_region(ARADocumentControllerRef ref,
                                      ARAPlaybackRegionRef object) {
    destroy_object(ref, AraControl::CreateObject::Kind::playback_region,
                   object);
}

int32_t content_query(ARADocumentControllerRef ref,
                      AraControl::ContentQuery::Op op,
                      AraContentTarget target,
                      void* object_ref,
                      ARAContentType type) {
    AraNativeDocumentController& dc = dc_of(ref);
    return dc.bridge.send(AraControl::ContentQuery{.dc = dc.id,
                                                   .op = op,
                                                   .target = target,
                                                   .object = ara_id(object_ref),
                                                   .content_type = type});
}

ARAContentReaderRef create_content_reader(ARADocumentControllerRef ref,
                                          AraContentTarget target,
                                          void* object_ref,
                                          ARAContentType type,
                                          const ARAContentTimeRange* range) {
    AraNativeDocumentController& dc = dc_of(ref);
    if (!ara_content_type_supported(type)) {
        return nullptr;
    }

    AraContentReaderResponse response =
        dc.bridge.send(AraControl::CreateContentReader{
            .dc = dc.id,
            .target = target,
            .object = ara_id(object_ref),
            .content_type = type,
            .range = AraTimeRange::from(range)});
    if (!response.events) {
        return nullptr;
    }

    auto cache =
        std::make_unique<AraContentEventCache>(std::move(*response.events));
    AraContentEventCache* reader = cache.get();
    std::unique_lock lock(dc.mutex);
    dc.content_readers.emplace(reader, std::move(cache));

    return reinterpret_cast<ARAContentReaderRef>(reader);
}

ARABool ARA_CALL is_audio_source_content_available(ARADocumentControllerRef ref,
                                                   ARAAudioSourceRef object,
                                                   ARAContentType type) {
    return content_query(ref, AraControl::ContentQuery::Op::is_available,
                         AraContentTarget::audio_source, object, type);
}

ARABool ARA_CALL
is_audio_source_content_analysis_incomplete(ARADocumentControllerRef ref,
                                            ARAAudioSourceRef object,
                                            ARAContentType type) {
    return content_query(ref,
                         AraControl::ContentQuery::Op::is_analysis_incomplete,
                         AraContentTarget::audio_source, object, type);
}

void ARA_CALL
request_audio_source_content_analysis(ARADocumentControllerRef ref,
                                      ARAAudioSourceRef object,
                                      ARASize count,
                                      const ARAContentType types[]) {
    AraNativeDocumentController& dc = dc_of(ref);
    AraControl::RequestAudioSourceContentAnalysis request{
        .dc = dc.id, .audio_source = ara_id(object), .content_types = {}};
    if (types) {
        request.content_types.assign(
            types,
            types + std::min<ARASize>(count, ara_limits::max_content_types));
    }

    dc.bridge.send(request);
}

ARAContentGrade ARA_CALL get_audio_source_content_grade(
    ARADocumentControllerRef ref,
    ARAAudioSourceRef object,
    ARAContentType type) {
    return content_query(ref, AraControl::ContentQuery::Op::get_grade,
                         AraContentTarget::audio_source, object, type);
}

ARAContentReaderRef ARA_CALL
create_audio_source_content_reader(ARADocumentControllerRef ref,
                                   ARAAudioSourceRef object,
                                   ARAContentType type,
                                   const ARAContentTimeRange* range) {
    return create_content_reader(ref, AraContentTarget::audio_source, object,
                                 type, range);
}

ARABool ARA_CALL
is_audio_modification_content_available(ARADocumentControllerRef ref,
                                        ARAAudioModificationRef object,
                                        ARAContentType type) {
    return content_query(ref, AraControl::ContentQuery::Op::is_available,
                         AraContentTarget::audio_modification, object, type);
}

ARAContentGrade ARA_CALL get_audio_modification_content_grade(
    ARADocumentControllerRef ref,
    ARAAudioModificationRef object,
    ARAContentType type) {
    return content_query(ref, AraControl::ContentQuery::Op::get_grade,
                         AraContentTarget::audio_modification, object, type);
}

ARAContentReaderRef ARA_CALL
create_audio_modification_content_reader(ARADocumentControllerRef ref,
                                         ARAAudioModificationRef object,
                                         ARAContentType type,
                                         const ARAContentTimeRange* range) {
    return create_content_reader(ref, AraContentTarget::audio_modification,
                                 object, type, range);
}

ARABool ARA_CALL
is_playback_region_content_available(ARADocumentControllerRef ref,
                                     ARAPlaybackRegionRef object,
                                     ARAContentType type) {
    return content_query(ref, AraControl::ContentQuery::Op::is_available,
                         AraContentTarget::playback_region, object, type);
}

ARAContentGrade ARA_CALL get_playback_region_content_grade(
    ARADocumentControllerRef ref,
    ARAPlaybackRegionRef object,
    ARAContentType type) {
    return content_query(ref, AraControl::ContentQuery::Op::get_grade,
                         AraContentTarget::playback_region, object, type);
}

ARAContentReaderRef ARA_CALL
create_playback_region_content_reader(ARADocumentControllerRef ref,
                                      ARAPlaybackRegionRef object,
                                      ARAContentType type,
                                      const ARAContentTimeRange* range) {
    return create_content_reader(ref, AraContentTarget::playback_region,
                                 object, type, range);
}

// The DAW reads the plugin's content readers from the copy made when they
// were created, without a round trip

AraContentEventCache* find_content_reader(AraNativeDocumentController& dc,
                                          ARAContentReaderRef reader) {
    std::shared_lock lock(dc.mutex);
    const auto it = dc.content_readers.find(
        reinterpret_cast<const AraContentEventCache*>(reader));
    return it != dc.content_readers.end() ? it->second.get() : nullptr;
}

ARAInt32 ARA_CALL get_content_reader_event_count(ARADocumentControllerRef ref,
                                                 ARAContentReaderRef reader) {
    AraContentEventCache* cache = find_content_reader(dc_of(ref), reader);
    return cache ? cache->count() : 0;
}

const void* ARA_CALL
get_content_reader_data_for_event(ARADocumentControllerRef ref,
                                  ARAContentReaderRef reader,
                                  ARAInt32 index) {
    AraContentEventCache* cache = find_content_reader(dc_of(ref), reader);
    return cache ? cache->get(index) : nullptr;
}

void ARA_CALL destroy_content_reader(ARADocumentControllerRef ref,
                                     ARAContentReaderRef reader) {
    AraNativeDocumentController& dc = dc_of(ref);
    std::unique_lock lock(dc.mutex);
    dc.content_readers.erase(
        reinterpret_cast<const AraContentEventCache*>(reader));
}

void ARA_CALL get_playback_region_head_and_tail_time(
    ARADocumentControllerRef ref,
    ARAPlaybackRegionRef object,
    ARATimeDuration* head_time,
    ARATimeDuration* tail_time) {
    AraNativeDocumentController& dc = dc_of(ref);
    const auto response =
        dc.bridge.send(AraControl::GetPlaybackRegionHeadAndTailTime{
            .dc = dc.id, .playback_region = ara_id(object)});
    if (head_time) {
        *head_time = response.head_time;
    }
    if (tail_time) {
        *tail_time = response.tail_time;
    }
}

ARABool ARA_CALL restore_objects_from_archive(
    ARADocumentControllerRef ref,
    ARAArchiveReaderHostRef reader,
    const ARARestoreObjectsFilter* filter) {
    AraNativeDocumentController& dc = dc_of(ref);
    return with_archive(dc, reader, [&](AraId archive) {
        return static_cast<ARABool>(
            dc.bridge.send(AraControl::RestoreObjectsFromArchive{
                .dc = dc.id,
                .archive_reader = archive,
                .filter = filter ? std::optional(
                                       AraRestoreObjectsFilter::from(filter))
                                 : std::nullopt}));
    });
}

ARABool ARA_CALL store_objects_to_archive(ARADocumentControllerRef ref,
                                          ARAArchiveWriterHostRef writer,
                                          const ARAStoreObjectsFilter* filter) {
    AraNativeDocumentController& dc = dc_of(ref);
    return with_archive(dc, writer, [&](AraId archive) {
        return static_cast<ARABool>(
            dc.bridge.send(AraControl::StoreObjectsToArchive{
                .dc = dc.id,
                .archive_writer = archive,
                .filter =
                    filter ? std::optional(AraStoreObjectsFilter::from(filter))
                           : std::nullopt}));
    });
}

ARAInt32 ARA_CALL get_processing_algorithms_count(ARADocumentControllerRef ref) {
    AraNativeDocumentController& dc = dc_of(ref);
    return dc.bridge.send(
        AraControl::ProcessingAlgorithmQuery{.dc = dc.id, .audio_source = 0});
}

const ARAProcessingAlgorithmProperties* ARA_CALL
get_processing_algorithm_properties(ARADocumentControllerRef ref,
                                    ARAInt32 index) {
    AraNativeDocumentController& dc = dc_of(ref);
    auto response = dc.bridge.send(AraControl::GetProcessingAlgorithmProperties{
        .dc = dc.id, .algorithm_index = index});
    if (!response.properties) {
        return nullptr;
    }

    std::unique_lock lock(dc.mutex);
    auto& [mirror, properties] = dc.processing_algorithms[index];
    mirror = std::move(*response.properties);
    properties = mirror.to_ara();

    return &properties;
}

ARAInt32 ARA_CALL
get_processing_algorithm_for_audio_source(ARADocumentControllerRef ref,
                                          ARAAudioSourceRef object) {
    AraNativeDocumentController& dc = dc_of(ref);
    return dc.bridge.send(AraControl::ProcessingAlgorithmQuery{
        .dc = dc.id, .audio_source = ara_id(object)});
}

void ARA_CALL
request_processing_algorithm_for_audio_source(ARADocumentControllerRef ref,
                                              ARAAudioSourceRef object,
                                              ARAInt32 index) {
    AraNativeDocumentController& dc = dc_of(ref);
    dc.bridge.send(AraControl::RequestProcessingAlgorithmForAudioSource{
        .dc = dc.id, .audio_source = ara_id(object), .algorithm_index = index});
}

ARABool ARA_CALL
is_licensed_for_capabilities(ARADocumentControllerRef ref,
                             ARABool run_modal_activation_dialog_if_needed,
                             ARASize count,
                             const ARAContentType types[],
                             ARAPlaybackTransformationFlags flags) {
    AraNativeDocumentController& dc = dc_of(ref);
    AraControl::IsLicensedForCapabilities request{
        .dc = dc.id,
        .run_modal_activation_dialog_if_needed =
            run_modal_activation_dialog_if_needed,
        .content_types = {},
        .transformation_flags = flags};
    if (types) {
        request.content_types.assign(
            types,
            types + std::min<ARASize>(count, ara_limits::max_content_types));
    }

    return dc.bridge.send(request);
}

ARABool ARA_CALL
store_audio_source_to_audio_file_chunk(ARADocumentControllerRef ref,
                                       ARAArchiveWriterHostRef writer,
                                       ARAAudioSourceRef object,
                                       ARAPersistentID* document_archive_id,
                                       ARABool* open_automatically) {
    AraNativeDocumentController& dc = dc_of(ref);
    const auto response = with_archive(dc, writer, [&](AraId archive) {
        return dc.bridge.send(AraControl::StoreAudioSourceToAudioFileChunk{
            .dc = dc.id, .archive_writer = archive, .audio_source = ara_id(object)});
    });

    if (document_archive_id) {
        *document_archive_id = nullptr;
        if (response.document_archive_id) {
            // The plugin returns one of its factory's archive IDs, and hosts
            // compare the pointer with the factory's, as Celemony's test host
            // does. So this is the factory's pointer for the same ID.
            const ARAFactory& factory = dc.factory.factory;
            const std::string& id = *response.document_archive_id;
            if (factory.documentArchiveID && id == factory.documentArchiveID) {
                *document_archive_id = factory.documentArchiveID;
            }
            for (ARASize i = 0; !*document_archive_id &&
                                i < factory.compatibleDocumentArchiveIDsCount;
                 i++) {
                if (factory.compatibleDocumentArchiveIDs[i] &&
                    id == factory.compatibleDocumentArchiveIDs[i]) {
                    *document_archive_id =
                        factory.compatibleDocumentArchiveIDs[i];
                }
            }

            // Any other ID is still passed on, from a copy that lives as long
            // as the document controller
            if (!*document_archive_id) {
                std::unique_lock lock(dc.mutex);
                *document_archive_id = dc.archive_ids.insert(id).first->c_str();
            }
        }
    }
    if (open_automatically) {
        *open_automatically = response.open_automatically;
    }

    return response.result;
}

ARABool ARA_CALL is_audio_modification_preserving_audio_source_signal(
    ARADocumentControllerRef ref,
    ARAAudioModificationRef object) {
    AraNativeDocumentController& dc = dc_of(ref);
    return dc.bridge.send(
        AraControl::IsAudioModificationPreservingAudioSourceSignal{
            .dc = dc.id, .audio_modification = ara_id(object)});
}

ARADocumentControllerInterface make_document_controller_interface() noexcept {
    ARADocumentControllerInterface i{};
    i.structSize = sizeof(i);
    i.destroyDocumentController = destroy_document_controller;
    i.getFactory = get_factory;
    i.beginEditing = begin_editing;
    i.endEditing = end_editing;
    i.notifyModelUpdates = notify_model_updates;
    i.beginRestoringDocumentFromArchive = begin_restoring_document_from_archive;
    i.endRestoringDocumentFromArchive = end_restoring_document_from_archive;
    i.storeDocumentToArchive = store_document_to_archive;
    i.updateDocumentProperties = update_document_properties;
    i.createMusicalContext = create_musical_context;
    i.updateMusicalContextProperties = update_musical_context_properties;
    i.updateMusicalContextContent = update_musical_context_content;
    i.destroyMusicalContext = destroy_musical_context;
    i.createAudioSource = create_audio_source;
    i.updateAudioSourceProperties = update_audio_source_properties;
    i.updateAudioSourceContent = update_audio_source_content;
    i.enableAudioSourceSamplesAccess = enable_audio_source_samples_access;
    i.deactivateAudioSourceForUndoHistory =
        deactivate_audio_source_for_undo_history;
    i.destroyAudioSource = destroy_audio_source;
    i.createAudioModification = create_audio_modification;
    i.cloneAudioModification = clone_audio_modification;
    i.updateAudioModificationProperties = update_audio_modification_properties;
    i.deactivateAudioModificationForUndoHistory =
        deactivate_audio_modification_for_undo_history;
    i.destroyAudioModification = destroy_audio_modification;
    i.createPlaybackRegion = create_playback_region;
    i.updatePlaybackRegionProperties = update_playback_region_properties;
    i.destroyPlaybackRegion = destroy_playback_region;
    i.isAudioSourceContentAvailable = is_audio_source_content_available;
    i.isAudioSourceContentAnalysisIncomplete =
        is_audio_source_content_analysis_incomplete;
    i.requestAudioSourceContentAnalysis = request_audio_source_content_analysis;
    i.getAudioSourceContentGrade = get_audio_source_content_grade;
    i.createAudioSourceContentReader = create_audio_source_content_reader;
    i.isAudioModificationContentAvailable =
        is_audio_modification_content_available;
    i.getAudioModificationContentGrade = get_audio_modification_content_grade;
    i.createAudioModificationContentReader =
        create_audio_modification_content_reader;
    i.isPlaybackRegionContentAvailable = is_playback_region_content_available;
    i.getPlaybackRegionContentGrade = get_playback_region_content_grade;
    i.createPlaybackRegionContentReader = create_playback_region_content_reader;
    i.getContentReaderEventCount = get_content_reader_event_count;
    i.getContentReaderDataForEvent = get_content_reader_data_for_event;
    i.destroyContentReader = destroy_content_reader;
    i.createRegionSequence = create_region_sequence;
    i.updateRegionSequenceProperties = update_region_sequence_properties;
    i.destroyRegionSequence = destroy_region_sequence;
    i.getPlaybackRegionHeadAndTailTime = get_playback_region_head_and_tail_time;
    i.restoreObjectsFromArchive = restore_objects_from_archive;
    i.storeObjectsToArchive = store_objects_to_archive;
    i.getProcessingAlgorithmsCount = get_processing_algorithms_count;
    i.getProcessingAlgorithmProperties = get_processing_algorithm_properties;
    i.getProcessingAlgorithmForAudioSource =
        get_processing_algorithm_for_audio_source;
    i.requestProcessingAlgorithmForAudioSource =
        request_processing_algorithm_for_audio_source;
    i.isLicensedForCapabilities = is_licensed_for_capabilities;
    i.storeAudioSourceToAudioFileChunk = store_audio_source_to_audio_file_chunk;
    i.isAudioModificationPreservingAudioSourceSignal =
        is_audio_modification_preserving_audio_source_signal;

    return i;
}

const ARADocumentControllerInterface document_controller_interface =
    make_document_controller_interface();

// The plugin extension's functions. All of the extension's refs are pointers
// to the `AraNativeExtension`.

template <typename Ref>
void extension_call(Ref ref,
                    AraControl::ExtensionCall::Op op,
                    void* object_ref) {
    auto& extension = *reinterpret_cast<AraNativeExtension*>(ref);
    extension.bridge.send(AraControl::ExtensionCall{
        .extension = extension.id, .op = op, .object = ara_id(object_ref)});
}

void ARA_CALL playback_renderer_add_playback_region(
    ARAPlaybackRendererRef ref,
    ARAPlaybackRegionRef region) {
    extension_call(
        ref,
        AraControl::ExtensionCall::Op::playback_renderer_add_playback_region,
        region);
}

void ARA_CALL playback_renderer_remove_playback_region(
    ARAPlaybackRendererRef ref,
    ARAPlaybackRegionRef region) {
    extension_call(
        ref,
        AraControl::ExtensionCall::Op::playback_renderer_remove_playback_region,
        region);
}

void ARA_CALL editor_renderer_add_playback_region(ARAEditorRendererRef ref,
                                                  ARAPlaybackRegionRef region) {
    extension_call(
        ref, AraControl::ExtensionCall::Op::editor_renderer_add_playback_region,
        region);
}

void ARA_CALL
editor_renderer_remove_playback_region(ARAEditorRendererRef ref,
                                       ARAPlaybackRegionRef region) {
    extension_call(
        ref,
        AraControl::ExtensionCall::Op::editor_renderer_remove_playback_region,
        region);
}

void ARA_CALL editor_renderer_add_region_sequence(
    ARAEditorRendererRef ref,
    ARARegionSequenceRef sequence) {
    extension_call(
        ref, AraControl::ExtensionCall::Op::editor_renderer_add_region_sequence,
        sequence);
}

void ARA_CALL editor_renderer_remove_region_sequence(
    ARAEditorRendererRef ref,
    ARARegionSequenceRef sequence) {
    extension_call(
        ref,
        AraControl::ExtensionCall::Op::editor_renderer_remove_region_sequence,
        sequence);
}

void ARA_CALL editor_view_notify_selection(ARAEditorViewRef ref,
                                           const ARAViewSelection* selection) {
    auto& extension = *reinterpret_cast<AraNativeExtension*>(ref);
    extension.bridge.send(AraControl::EditorViewNotifySelection{
        .extension = extension.id,
        .selection = selection
                         ? std::optional(AraViewSelection::from(selection))
                         : std::nullopt});
}

void ARA_CALL editor_view_notify_hide_region_sequences(
    ARAEditorViewRef ref,
    ARASize count,
    const ARARegionSequenceRef sequences[]) {
    auto& extension = *reinterpret_cast<AraNativeExtension*>(ref);
    AraControl::EditorViewNotifyHideRegionSequences request{
        .extension = extension.id, .region_sequences = {}};
    if (sequences) {
        count = std::min<ARASize>(count, ara_limits::max_ids);
        for (ARASize i = 0; i < count; i++) {
            request.region_sequences.push_back(ara_id(sequences[i]));
        }
    }

    extension.bridge.send(request);
}

void ARA_CALL extension_set_playback_region(ARAPlugInExtensionRef ref,
                                            ARAPlaybackRegionRef region) {
    extension_call(ref,
                   AraControl::ExtensionCall::Op::extension_set_playback_region,
                   region);
}

void ARA_CALL extension_remove_playback_region(ARAPlugInExtensionRef ref,
                                               ARAPlaybackRegionRef region) {
    extension_call(
        ref, AraControl::ExtensionCall::Op::extension_remove_playback_region,
        region);
}

}  // namespace

AraId ara_new_id() noexcept {
    return next_ara_id.fetch_add(1);
}

namespace {

// The oldest API generation the bridge can offer the DAW. On ARM, ARA starts at
// 2.0 Final: `ARAInterface.h` doesn't declare the older generations there. A
// Windows plugin in the ARM64EC host is x64 code and can still report them.
#if ARA_CPU_ARM
constexpr ARAAPIGeneration lowest_offered_api_generation =
    kARAAPIGeneration_2_0_Final;
#else
constexpr ARAAPIGeneration lowest_offered_api_generation =
    kARAAPIGeneration_1_0_Draft;
#endif

}  // namespace

AraNativeFactory::AraNativeFactory(AraPluginBridge& bridge, AraFactoryInfo info)
    : bridge(bridge), info(std::move(info)) {
    for (const auto& id : this->info.compatible_document_archive_ids) {
        compatible_ids_.push_back(id.c_str());
    }
    for (const auto type : this->info.analyzeable_content_types) {
        content_types_.push_back(type);
    }

    factory.structSize = ara_size_for(this->info.fields, ara_factory_ends());
    factory.lowestSupportedApiGeneration =
        std::max<ARAAPIGeneration>(this->info.lowest_api_generation,
                                   lowest_offered_api_generation);
    // The bridge implements the API up to 2.3, so it doesn't offer anything
    // newer even if the plugin would support it
    factory.highestSupportedApiGeneration =
        std::min<ARAAPIGeneration>(this->info.highest_api_generation,
                                   kARAAPIGeneration_2_3_Final);
    factory.factoryID = ara_c_str(this->info.factory_id);
    factory.plugInName = ara_c_str(this->info.plugin_name);
    factory.manufacturerName = ara_c_str(this->info.manufacturer_name);
    factory.informationURL = ara_c_str(this->info.information_url);
    factory.version = ara_c_str(this->info.version);
    factory.documentArchiveID = ara_c_str(this->info.document_archive_id);
    factory.compatibleDocumentArchiveIDsCount = compatible_ids_.size();
    factory.compatibleDocumentArchiveIDs =
        compatible_ids_.empty() ? nullptr : compatible_ids_.data();
    factory.analyzeableContentTypesCount = content_types_.size();
    factory.analyzeableContentTypes =
        content_types_.empty() ? nullptr : content_types_.data();
    factory.supportedPlaybackTransformationFlags =
        this->info.supported_playback_transformation_flags;
    factory.supportsStoringAudioFileChunks =
        this->info.supports_storing_audio_file_chunks;
}

AraNativeDocumentController::AraNativeDocumentController(
    AraPluginBridge& bridge,
    AraNativeFactory& factory,
    AraId id,
    const ARADocumentControllerHostInstance& host_instance) noexcept
    : bridge(bridge), factory(factory), id(id) {
    std::memcpy(&host, &host_instance,
                std::min<size_t>(host_instance.structSize, sizeof(host)));
    host.structSize = sizeof(host);

    interface = document_controller_interface;
    instance.structSize = sizeof(instance);
    instance.documentControllerRef =
        reinterpret_cast<ARADocumentControllerRef>(this);
    instance.documentControllerInterface = &interface;
}

void AraNativeDocumentController::add_host_ref(AraId object, void* ref) {
    std::unique_lock lock(mutex);
    host_refs[object] = ref;
}

void AraNativeDocumentController::remove_host_ref(AraId object) {
    std::unique_lock lock(mutex);
    host_refs.erase(object);
}

void* AraNativeDocumentController::host_ref(AraId object) {
    std::shared_lock lock(mutex);
    const auto it = host_refs.find(object);
    return it != host_refs.end() ? it->second : nullptr;
}

AraNativeExtension::AraNativeExtension(
    AraPluginBridge& bridge,
    AraId id,
    size_t instance_id,
    const AraExtensionInterfaces& interfaces) noexcept
    : bridge(bridge), id(id), instance_id(instance_id) {
    void* const self = this;

    extension_interface_.setPlaybackRegion = extension_set_playback_region;
    extension_interface_.removePlaybackRegion =
        extension_remove_playback_region;
    extension_interface_.structSize =
        ara_interface_size(interfaces.extension);

    playback_renderer_interface_.addPlaybackRegion =
        playback_renderer_add_playback_region;
    playback_renderer_interface_.removePlaybackRegion =
        playback_renderer_remove_playback_region;
    playback_renderer_interface_.structSize =
        ara_interface_size(interfaces.playback_renderer);

    editor_renderer_interface_.addPlaybackRegion =
        editor_renderer_add_playback_region;
    editor_renderer_interface_.removePlaybackRegion =
        editor_renderer_remove_playback_region;
    editor_renderer_interface_.addRegionSequence =
        editor_renderer_add_region_sequence;
    editor_renderer_interface_.removeRegionSequence =
        editor_renderer_remove_region_sequence;
    editor_renderer_interface_.structSize =
        ara_interface_size(interfaces.editor_renderer);

    editor_view_interface_.notifySelection = editor_view_notify_selection;
    editor_view_interface_.notifyHideRegionSequences =
        editor_view_notify_hide_region_sequences;
    editor_view_interface_.structSize =
        ara_interface_size(interfaces.editor_view);

    instance.structSize = sizeof(instance);
    if (interfaces.extension > 0) {
        instance.plugInExtensionRef =
            static_cast<ARAPlugInExtensionRef>(self);
        instance.plugInExtensionInterface = &extension_interface_;
    }
    if (interfaces.playback_renderer > 0) {
        instance.playbackRendererRef =
            static_cast<ARAPlaybackRendererRef>(self);
        instance.playbackRendererInterface = &playback_renderer_interface_;
    }
    if (interfaces.editor_renderer > 0) {
        instance.editorRendererRef = static_cast<ARAEditorRendererRef>(self);
        instance.editorRendererInterface = &editor_renderer_interface_;
    }
    if (interfaces.editor_view > 0) {
        instance.editorViewRef = static_cast<ARAEditorViewRef>(self);
        instance.editorViewInterface = &editor_view_interface_;
    }
}

AraMainFactoryProxy::AraMainFactoryProxy(AraPluginBridge& bridge,
                                         AraId object,
                                         const ARAFactory* factory) noexcept
    : bridge_(bridge), object_(object), factory_(factory) {
    FUNKNOWN_CTOR
}

AraMainFactoryProxy::~AraMainFactoryProxy() noexcept {
    FUNKNOWN_DTOR
    bridge_.send(AraControl::DestroyMainFactory{.object = object_});
}

IMPLEMENT_REFCOUNT(AraMainFactoryProxy)

Steinberg::tresult PLUGIN_API
AraMainFactoryProxy::queryInterface(const Steinberg::TUID _iid, void** obj) {
    QUERY_INTERFACE(_iid, obj, Steinberg::FUnknown::iid, ARA::IMainFactory)
    QUERY_INTERFACE(_iid, obj, ARA::IMainFactory::iid, ARA::IMainFactory)

    *obj = nullptr;
    return Steinberg::kNoInterface;
}

const ARAFactory* PLUGIN_API AraMainFactoryProxy::getFactory() {
    return factory_;
}

AraPluginBridge::AraPluginBridge(asio::io_context& io_context,
                                 const ghc::filesystem::path& base_dir,
                                 Logger& generic_logger)
    : logger_(generic_logger),
      endpoint_(io_context, base_dir, true, std::ref(logger_)) {
    endpoint_.set_handler(
        [this](auto& request) { return handle(request); },
        [](const auto&, auto&& fn) { return fn(); });
}

AraPluginBridge::~AraPluginBridge() noexcept {
    endpoint_.close();

    std::lock_guard lock(factory_slots_mutex);
    for (auto& slot : factory_slots) {
        AraNativeFactory* factory = slot.load();
        if (factory && &factory->bridge == this) {
            slot.store(nullptr);
        }
    }
}

void AraPluginBridge::connect() {
    endpoint_.connect();
    receive_thread_ = std::jthread([&]() {
        set_realtime_priority(false);
        pthread_setname_np(pthread_self(), "ara-callbacks");

        endpoint_.receive();
    });
}

const ARAFactory* AraPluginBridge::factory_for(
    const std::optional<AraFactoryInfo>& info) {
    if (!info) {
        return nullptr;
    }

    std::lock_guard lock(factories_mutex_);
    if (const auto it = factories_.find(info->factory); it != factories_.end()) {
        return &it->second->factory;
    }

    // The plugin's factory has to support an API generation the bridge
    // implements and can offer. 1 is the first generation, 1.0 Draft.
    if (info->lowest_api_generation < 1 ||
        info->lowest_api_generation > kARAAPIGeneration_2_3_Final ||
        info->highest_api_generation < info->lowest_api_generation ||
        info->highest_api_generation < lowest_offered_api_generation ||
        info->fields < ara_fields_in(kARAFactoryMinSize, ara_factory_ends())) {
        logger_.log("ARA: the plugin's ARA factory is not supported (API "
                    "generations " +
                    std::to_string(info->lowest_api_generation) + " to " +
                    std::to_string(info->highest_api_generation) + ")");
        return nullptr;
    }

    auto factory = std::make_unique<AraNativeFactory>(*this, *info);

    std::lock_guard slots_lock(factory_slots_mutex);
    for (size_t slot = 0; slot < factory_slot_count; slot++) {
        if (!factory_slots[slot].load()) {
            factory->factory.initializeARAWithConfiguration =
                factory_slot_functions[slot].initialize;
            factory->factory.uninitializeARA =
                factory_slot_functions[slot].uninitialize;
            factory->factory.createDocumentControllerWithDocument =
                factory_slot_functions[slot].create_document_controller;
            factory_slots[slot].store(factory.get());

            const ARAFactory* result = &factory->factory;
            factories_.emplace(info->factory, std::move(factory));

            return result;
        }
    }

    logger_.log("ARA: all " + std::to_string(factory_slot_count) +
                " factory slots are in use, not offering ARA");
    return nullptr;
}

const ARADocumentControllerInstance* AraPluginBridge::create_document_controller(
    AraNativeFactory& factory,
    const ARADocumentControllerHostInstance* host_instance,
    const ARADocumentProperties* properties) {
    if (!host_instance || !properties) {
        return nullptr;
    }

    const AraId id = ara_new_id();
    auto owned_dc = std::make_unique<AraNativeDocumentController>(
        *this, factory, id, *host_instance);
    AraNativeDocumentController& dc = *owned_dc;
    {
        // Registered before the call, so the plugin's callbacks while it's
        // being created resolve
        std::unique_lock lock(dcs_mutex_);
        dcs_.emplace(id, std::move(owned_dc));
    }

    const auto response =
        send(AraControl::CreateDocumentController{
            .factory = factory.info.factory,
            .dc = id,
            .host = AraHostInterfaces::from(host_instance),
            .properties = AraDocumentProperties::from(properties)});
    if (response.functions == 0) {
        std::unique_lock lock(dcs_mutex_);
        dcs_.erase(id);
        return nullptr;
    }

    dc.interface.structSize = ara_interface_size(std::min<uint8_t>(
        response.functions,
        (sizeof(ARADocumentControllerInterface) - sizeof(ARASize)) /
            sizeof(void*)));

    return &dc.instance;
}

void AraPluginBridge::destroy_document_controller(
    AraNativeDocumentController& dc) {
    const AraId id = dc.id;
    send(AraControl::DocumentCall{.dc = id,
                                  .op = AraControl::DocumentCall::Op::destroy});

    std::unique_lock lock(dcs_mutex_);
    dcs_.erase(id);
}

const ARAPlugInExtensionInstance* AraPluginBridge::bind(
    size_t instance_id,
    ARADocumentControllerRef document_controller_ref,
    bool with_roles,
    ARAPlugInInstanceRoleFlags known_roles,
    ARAPlugInInstanceRoleFlags assigned_roles) {
    if (!document_controller_ref) {
        return nullptr;
    }

    const AraId extension_id = ara_new_id();
    const auto response = send(AraControl::Bind{
        .instance_id = instance_id,
        .dc = dc_of(document_controller_ref).id,
        .extension = extension_id,
        .with_roles = with_roles,
        .known_roles = known_roles,
        .assigned_roles = assigned_roles});
    if (!response.interfaces) {
        return nullptr;
    }

    auto extension = std::make_unique<AraNativeExtension>(
        *this, extension_id, instance_id, *response.interfaces);
    const ARAPlugInExtensionInstance* result = &extension->instance;

    std::lock_guard lock(extensions_mutex_);
    extensions_.emplace(extension_id, std::move(extension));

    return result;
}

void AraPluginBridge::forget_instance(size_t instance_id) {
    std::lock_guard lock(extensions_mutex_);
    std::erase_if(extensions_, [&](const auto& entry) {
        return entry.second->instance_id == instance_id;
    });
}

template <typename F, typename R>
R AraPluginBridge::with_dc(AraId id, R fallback, F&& fn) {
    AraNativeDocumentController* dc = nullptr;
    {
        std::shared_lock lock(dcs_mutex_);
        if (const auto it = dcs_.find(id); it != dcs_.end()) {
            dc = it->second.get();
        }
    }

    if (!dc) {
        logger_.log("ARA: the plugin used unknown document controller " +
                    std::to_string(id));
        return fallback;
    }

    // The document controller isn't destroyed while the plugin is in one of
    // its callbacks, the ARA API requires that
    return fn(*dc);
}

template <typename T>
typename T::Response AraPluginBridge::handle(T& request) {
    using Response = typename T::Response;

    if constexpr (std::is_same_v<T, AraCallback::CreateAudioReader>) {
        return with_dc(
            request.dc, Response{0, 0},
            [&](AraNativeDocumentController& dc) -> Response {
                const auto* audio = dc.host.audioAccessControllerInterface;
                void* const source = dc.host_ref(request.audio_source);
                if (!source ||
                    !VSTBRIDGE_HOST_HAS(audio,
                                        ARAAudioAccessControllerInterface,
                                        createAudioReaderForSource)) {
                    return Response{0, 0};
                }

                ARAAudioReaderHostRef reader =
                    audio->createAudioReaderForSource(
                        dc.host.audioAccessControllerHostRef,
                        static_cast<ARAAudioSourceHostRef>(source),
                        request.use_64_bit_samples);
                if (!reader) {
                    return Response{0, 0};
                }

                const AraId id = ara_new_id();
                std::unique_lock lock(dc.mutex);
                const int32_t channel_count = dc.channel_counts[request.audio_source];
                dc.audio_readers[id] = {
                    .host_ref = reader,
                    .channel_count = channel_count,
                    .use_64_bit_samples = request.use_64_bit_samples != 0};

                return Response{id, channel_count};
            });
    } else if constexpr (std::is_same_v<T, AraCallback::ReadAudioSamples>) {
        return with_dc(
            request.dc, Response{kARAFalse, {}},
            [&](AraNativeDocumentController& dc) -> Response {
                AraNativeDocumentController::AudioReader reader;
                {
                    std::shared_lock lock(dc.mutex);
                    const auto it = dc.audio_readers.find(request.reader);
                    if (it == dc.audio_readers.end()) {
                        return Response{kARAFalse, {}};
                    }
                    reader = it->second;
                }

                // The Wine side splits reads to fit the message size limit,
                // and this checks it did
                const size_t sample_size = reader.use_64_bit_samples ? 8 : 4;
                if (reader.channel_count <= 0 ||
                    reader.channel_count >
                        static_cast<int32_t>(ara_limits::max_channels) ||
                    request.samples_per_channel <= 0 ||
                    static_cast<size_t>(request.samples_per_channel) >
                        ara_limits::reader_bytes /
                            (reader.channel_count * sample_size)) {
                    return Response{kARAFalse, {}};
                }

                const size_t channel_bytes =
                    request.samples_per_channel * sample_size;
                Response response{kARAFalse, {}};
                response.samples.resize(channel_bytes * reader.channel_count);
                std::vector<void*> buffers(reader.channel_count);
                for (int32_t channel = 0; channel < reader.channel_count;
                     channel++) {
                    buffers[channel] =
                        response.samples.data() + (channel * channel_bytes);
                }

                response.result =
                    dc.host.audioAccessControllerInterface->readAudioSamples(
                        dc.host.audioAccessControllerHostRef, reader.host_ref,
                        request.sample_position, request.samples_per_channel,
                        buffers.data());
                if (!response.result) {
                    response.samples.clear();
                }

                return response;
            });
    } else if constexpr (std::is_same_v<T, AraCallback::DestroyAudioReader>) {
        return with_dc(
            request.dc, Ack{}, [&](AraNativeDocumentController& dc) -> Ack {
                ARAAudioReaderHostRef reader;
                {
                    std::unique_lock lock(dc.mutex);
                    const auto it = dc.audio_readers.find(request.reader);
                    if (it == dc.audio_readers.end()) {
                        return Ack{};
                    }
                    reader = it->second.host_ref;
                    dc.audio_readers.erase(it);
                }

                dc.host.audioAccessControllerInterface->destroyAudioReader(
                    dc.host.audioAccessControllerHostRef, reader);
                return Ack{};
            });
    } else if constexpr (std::is_same_v<T, AraCallback::GetArchiveSize>) {
        return with_dc(
            request.dc, Response(0),
            [&](AraNativeDocumentController& dc) -> Response {
                void* const reader = dc.host_ref(request.archive_reader);
                if (!reader) {
                    return Response(0);
                }

                return Response(dc.host.archivingControllerInterface->getArchiveSize(
                    dc.host.archivingControllerHostRef,
                    static_cast<ARAArchiveReaderHostRef>(reader)));
            });
    } else if constexpr (std::is_same_v<T, AraCallback::ReadBytesFromArchive>) {
        return with_dc(
            request.dc, Response{kARAFalse, {}},
            [&](AraNativeDocumentController& dc) -> Response {
                void* const reader = dc.host_ref(request.archive_reader);
                if (!reader || request.length > ara_limits::archive_chunk) {
                    return Response{kARAFalse, {}};
                }

                Response response{kARAFalse, {}};
                response.bytes.resize(request.length);
                response.result =
                    dc.host.archivingControllerInterface->readBytesFromArchive(
                        dc.host.archivingControllerHostRef,
                        static_cast<ARAArchiveReaderHostRef>(reader),
                        request.position, request.length,
                        response.bytes.data());
                if (!response.result) {
                    response.bytes.clear();
                }

                return response;
            });
    } else if constexpr (std::is_same_v<T, AraCallback::WriteBytesToArchive>) {
        return with_dc(
            request.dc, Response(kARAFalse),
            [&](AraNativeDocumentController& dc) -> Response {
                void* const writer = dc.host_ref(request.archive_writer);
                if (!writer) {
                    return Response(kARAFalse);
                }

                return Response(
                    dc.host.archivingControllerInterface->writeBytesToArchive(
                        dc.host.archivingControllerHostRef,
                        static_cast<ARAArchiveWriterHostRef>(writer),
                        request.position, request.bytes.size(),
                        request.bytes.data()));
            });
    } else if constexpr (std::is_same_v<T, AraCallback::NotifyArchivingProgress>) {
        return with_dc(
            request.dc, Ack{}, [&](AraNativeDocumentController& dc) -> Ack {
                const auto* archiving = dc.host.archivingControllerInterface;
                if (request.unarchiving) {
                    archiving->notifyDocumentUnarchivingProgress(
                        dc.host.archivingControllerHostRef, request.value);
                } else {
                    archiving->notifyDocumentArchivingProgress(
                        dc.host.archivingControllerHostRef, request.value);
                }
                return Ack{};
            });
    } else if constexpr (std::is_same_v<T, AraCallback::GetDocumentArchiveId>) {
        return with_dc(
            request.dc, Response{},
            [&](AraNativeDocumentController& dc) -> Response {
                const auto* archiving = dc.host.archivingControllerInterface;
                void* const reader = dc.host_ref(request.archive_reader);
                if (!reader ||
                    !VSTBRIDGE_HOST_HAS(archiving,
                                        ARAArchivingControllerInterface,
                                        getDocumentArchiveID)) {
                    return Response{};
                }

                return Response{ara_string(archiving->getDocumentArchiveID(
                    dc.host.archivingControllerHostRef,
                    static_cast<ARAArchiveReaderHostRef>(reader)))};
            });
    } else if constexpr (std::is_same_v<T, AraCallback::ContentQuery>) {
        return with_dc(
            request.dc, Response(0),
            [&](AraNativeDocumentController& dc) -> Response {
                const auto* content = dc.host.contentAccessControllerInterface;
                void* const object = dc.host_ref(request.object);
                if (!content || !object) {
                    return Response(0);
                }

                const auto host = dc.host.contentAccessControllerHostRef;
                switch (request.target) {
                    case AraContentTarget::musical_context:
                        return Response(
                            request.get_grade
                                ? content->getMusicalContextContentGrade(
                                      host,
                                      static_cast<ARAMusicalContextHostRef>(
                                          object),
                                      request.content_type)
                                : content->isMusicalContextContentAvailable(
                                      host,
                                      static_cast<ARAMusicalContextHostRef>(
                                          object),
                                      request.content_type));
                    case AraContentTarget::audio_source:
                        return Response(
                            request.get_grade
                                ? content->getAudioSourceContentGrade(
                                      host,
                                      static_cast<ARAAudioSourceHostRef>(
                                          object),
                                      request.content_type)
                                : content->isAudioSourceContentAvailable(
                                      host,
                                      static_cast<ARAAudioSourceHostRef>(
                                          object),
                                      request.content_type));
                    default:
                        return Response(0);
                }
            });
    } else if constexpr (std::is_same_v<T, AraCallback::CreateContentReader>) {
        return with_dc(
            request.dc, Response{},
            [&](AraNativeDocumentController& dc) -> Response {
                const auto* content = dc.host.contentAccessControllerInterface;
                void* const object = dc.host_ref(request.object);
                if (!content || !object ||
                    !ara_content_type_supported(request.content_type)) {
                    return Response{};
                }

                const auto host = dc.host.contentAccessControllerHostRef;
                const auto range = time_range(request.range);
                ARAContentReaderHostRef reader = nullptr;
                switch (request.target) {
                    case AraContentTarget::musical_context:
                        reader = content->createMusicalContextContentReader(
                            host,
                            static_cast<ARAMusicalContextHostRef>(object),
                            request.content_type, pointer(range));
                        break;
                    case AraContentTarget::audio_source:
                        reader = content->createAudioSourceContentReader(
                            host, static_cast<ARAAudioSourceHostRef>(object),
                            request.content_type, pointer(range));
                        break;
                    default:
                        break;
                }
                if (!reader) {
                    return Response{};
                }

                Response response{ara_read_content_events(
                    request.content_type,
                    content->getContentReaderEventCount(host, reader),
                    [&](int32_t index) {
                        return content->getContentReaderDataForEvent(
                            host, reader, index);
                    })};
                content->destroyContentReader(host, reader);

                return response;
            });
    } else if constexpr (std::is_same_v<T, AraCallback::NotifyAudioSourceAnalysisProgress>) {
        return with_dc(
            request.dc, Ack{}, [&](AraNativeDocumentController& dc) -> Ack {
                const auto* update = dc.host.modelUpdateControllerInterface;
                void* const source = dc.host_ref(request.audio_source);
                if (update && source) {
                    update->notifyAudioSourceAnalysisProgress(
                        dc.host.modelUpdateControllerHostRef,
                        static_cast<ARAAudioSourceHostRef>(source),
                        request.state, request.value);
                }
                return Ack{};
            });
    } else if constexpr (std::is_same_v<T, AraCallback::NotifyContentChanged>) {
        return with_dc(
            request.dc, Ack{}, [&](AraNativeDocumentController& dc) -> Ack {
                const auto* update = dc.host.modelUpdateControllerInterface;
                void* const object = dc.host_ref(request.object);
                if (!update || !object) {
                    return Ack{};
                }

                const auto host = dc.host.modelUpdateControllerHostRef;
                const auto range = time_range(request.range);
                switch (request.target) {
                    case AraContentTarget::audio_source:
                        update->notifyAudioSourceContentChanged(
                            host, static_cast<ARAAudioSourceHostRef>(object),
                            pointer(range), request.flags);
                        break;
                    case AraContentTarget::audio_modification:
                        update->notifyAudioModificationContentChanged(
                            host,
                            static_cast<ARAAudioModificationHostRef>(object),
                            pointer(range), request.flags);
                        break;
                    case AraContentTarget::playback_region:
                        if (VSTBRIDGE_HOST_HAS(
                                update, ARAModelUpdateControllerInterface,
                                notifyPlaybackRegionContentChanged)) {
                            update->notifyPlaybackRegionContentChanged(
                                host,
                                static_cast<ARAPlaybackRegionHostRef>(object),
                                pointer(range), request.flags);
                        }
                        break;
                    default:
                        break;
                }
                return Ack{};
            });
    } else if constexpr (std::is_same_v<T, AraCallback::NotifyDocumentDataChanged>) {
        return with_dc(
            request.dc, Ack{}, [&](AraNativeDocumentController& dc) -> Ack {
                const auto* update = dc.host.modelUpdateControllerInterface;
                if (VSTBRIDGE_HOST_HAS(update,
                                       ARAModelUpdateControllerInterface,
                                       notifyDocumentDataChanged)) {
                    update->notifyDocumentDataChanged(
                        dc.host.modelUpdateControllerHostRef);
                }
                return Ack{};
            });
    } else if constexpr (std::is_same_v<T, AraCallback::PlaybackRequest>) {
        return with_dc(
            request.dc, Ack{}, [&](AraNativeDocumentController& dc) -> Ack {
                const auto* playback = dc.host.playbackControllerInterface;
                if (!playback) {
                    return Ack{};
                }

                const auto host = dc.host.playbackControllerHostRef;
                switch (request.op) {
                    case AraCallback::PlaybackRequest::Op::start:
                        playback->requestStartPlayback(host);
                        break;
                    case AraCallback::PlaybackRequest::Op::stop:
                        playback->requestStopPlayback(host);
                        break;
                    case AraCallback::PlaybackRequest::Op::set_position:
                        playback->requestSetPlaybackPosition(host,
                                                             request.time);
                        break;
                    case AraCallback::PlaybackRequest::Op::set_cycle_range:
                        playback->requestSetCycleRange(host, request.time,
                                                       request.duration);
                        break;
                    case AraCallback::PlaybackRequest::Op::enable_cycle:
                        playback->requestEnableCycle(host, request.enable);
                        break;
                }
                return Ack{};
            });
    } else {
        static_assert(!sizeof(T), "Unhandled ARA callback");
    }
}
