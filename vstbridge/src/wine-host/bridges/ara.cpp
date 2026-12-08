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
#include <iostream>

#include "vst3.h"

using namespace ARA;

namespace {

/**
 * Whether the plugin's document controller interface has a function.
 */
#define VSTBRIDGE_PLUGIN_HAS(dc, member)                     \
    (dc).has(&ARADocumentControllerInterface::member,        \
             VSTBRIDGE_ARA_END(ARADocumentControllerInterface, member))

/**
 * The plugin's document controller interface and ref.
 */
#define VSTBRIDGE_DC_CALL(dc, member, ...)                          \
    (dc).plugin->documentControllerInterface->member(               \
        (dc).plugin->documentControllerRef __VA_OPT__(, ) __VA_ARGS__)

/**
 * The plugin calls this for failed assertions. It's the same function for
 * every API generation, as the API requires.
 */
void ARA_CALL log_assert(ARAAssertCategory category,
                         const void* problematic_argument,
                         const char* diagnosis) {
    std::cerr << "ARA assertion from the plugin (category " << category
              << ", argument " << problematic_argument
              << "): " << (diagnosis ? diagnosis : "<no diagnosis>")
              << std::endl;
}

ARAAssertFunction assert_function = log_assert;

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

AraWineDocumentController& dc_of(void* host_ref) noexcept {
    return *static_cast<AraWineDocumentController*>(host_ref);
}

// The DAW's audio access controller

ARAAudioReaderHostRef ARA_CALL
create_audio_reader_for_source(ARAAudioAccessControllerHostRef ref,
                               ARAAudioSourceHostRef audio_source,
                               ARABool use_64_bit_samples) {
    AraWineDocumentController& dc = dc_of(ref);
    const auto response = dc.bridge.send(AraCallback::CreateAudioReader{
        .dc = dc.id,
        .audio_source = ara_id(audio_source),
        .use_64_bit_samples = use_64_bit_samples});
    if (!response.reader) {
        return nullptr;
    }

    std::unique_lock lock(dc.mutex);
    dc.audio_readers[response.reader] = {
        .channel_count = response.channel_count,
        .use_64_bit_samples = use_64_bit_samples != kARAFalse};

    return ara_ref<ARAAudioReaderHostRef>(response.reader);
}

ARABool ARA_CALL read_audio_samples(ARAAudioAccessControllerHostRef ref,
                                    ARAAudioReaderHostRef reader_ref,
                                    ARASamplePosition position,
                                    ARASampleCount samples_per_channel,
                                    void* const buffers[]) {
    AraWineDocumentController& dc = dc_of(ref);
    const AraId reader_id = ara_id(reader_ref);

    AraWineDocumentController::AudioReader reader;
    {
        std::shared_lock lock(dc.mutex);
        const auto it = dc.audio_readers.find(reader_id);
        if (it == dc.audio_readers.end()) {
            return kARAFalse;
        }
        reader = it->second;
    }

    const size_t sample_size = reader.use_64_bit_samples ? 8 : 4;
    if (!buffers || samples_per_channel <= 0 || reader.channel_count <= 0) {
        return samples_per_channel == 0 ? kARATrue : kARAFalse;
    }

    // Larger reads are split into reads that fit in a message
    const int64_t chunk_samples = static_cast<int64_t>(
        ara_limits::reader_bytes / (reader.channel_count * sample_size));
    if (chunk_samples <= 0) {
        return kARAFalse;
    }

    for (int64_t done = 0; done < samples_per_channel;) {
        const int64_t count =
            std::min<int64_t>(chunk_samples, samples_per_channel - done);
        const auto response = dc.bridge.send(AraCallback::ReadAudioSamples{
            .dc = dc.id,
            .reader = reader_id,
            .sample_position = position + done,
            .samples_per_channel = count});

        const size_t channel_bytes = count * sample_size;
        if (!response.result ||
            response.samples.size() != channel_bytes * reader.channel_count) {
            // The API requires silence in all buffers when a read fails
            for (int32_t channel = 0; channel < reader.channel_count;
                 channel++) {
                std::memset(buffers[channel], 0,
                            samples_per_channel * sample_size);
            }
            return kARAFalse;
        }

        for (int32_t channel = 0; channel < reader.channel_count; channel++) {
            std::memcpy(
                static_cast<uint8_t*>(buffers[channel]) + (done * sample_size),
                response.samples.data() + (channel * channel_bytes),
                channel_bytes);
        }

        done += count;
    }

    return kARATrue;
}

void ARA_CALL destroy_audio_reader(ARAAudioAccessControllerHostRef ref,
                                   ARAAudioReaderHostRef reader_ref) {
    AraWineDocumentController& dc = dc_of(ref);
    const AraId reader_id = ara_id(reader_ref);
    dc.bridge.send(
        AraCallback::DestroyAudioReader{.dc = dc.id, .reader = reader_id});

    std::unique_lock lock(dc.mutex);
    dc.audio_readers.erase(reader_id);
}

// The DAW's archiving controller

ARASize ARA_CALL get_archive_size(ARAArchivingControllerHostRef ref,
                                  ARAArchiveReaderHostRef reader) {
    AraWineDocumentController& dc = dc_of(ref);
    return static_cast<ARASize>(dc.bridge.send(AraCallback::GetArchiveSize{
        .dc = dc.id, .archive_reader = ara_id(reader)}));
}

ARABool ARA_CALL read_bytes_from_archive(ARAArchivingControllerHostRef ref,
                                         ARAArchiveReaderHostRef reader,
                                         ARASize position,
                                         ARASize length,
                                         ARAByte buffer[]) {
    AraWineDocumentController& dc = dc_of(ref);
    for (ARASize done = 0; done < length;) {
        const ARASize count =
            std::min<ARASize>(ara_limits::archive_chunk, length - done);
        const auto response = dc.bridge.send(AraCallback::ReadBytesFromArchive{
            .dc = dc.id,
            .archive_reader = ara_id(reader),
            .position = position + done,
            .length = count});
        if (!response.result || response.bytes.size() != count) {
            return kARAFalse;
        }

        std::memcpy(buffer + done, response.bytes.data(), count);
        done += count;
    }

    return kARATrue;
}

ARABool ARA_CALL write_bytes_to_archive(ARAArchivingControllerHostRef ref,
                                        ARAArchiveWriterHostRef writer,
                                        ARASize position,
                                        ARASize length,
                                        const ARAByte buffer[]) {
    AraWineDocumentController& dc = dc_of(ref);
    for (ARASize done = 0; done < length;) {
        const ARASize count =
            std::min<ARASize>(ara_limits::archive_chunk, length - done);
        const ARABool result = dc.bridge.send(AraCallback::WriteBytesToArchive{
            .dc = dc.id,
            .archive_writer = ara_id(writer),
            .position = position + done,
            .bytes = std::vector<uint8_t>(buffer + done, buffer + done + count)});
        if (!result) {
            return kARAFalse;
        }

        done += count;
    }

    return kARATrue;
}

void ARA_CALL notify_document_archiving_progress(
    ARAArchivingControllerHostRef ref,
    float value) {
    AraWineDocumentController& dc = dc_of(ref);
    dc.bridge.send(AraCallback::NotifyArchivingProgress{
        .dc = dc.id, .unarchiving = false, .value = value});
}

void ARA_CALL notify_document_unarchiving_progress(
    ARAArchivingControllerHostRef ref,
    float value) {
    AraWineDocumentController& dc = dc_of(ref);
    dc.bridge.send(AraCallback::NotifyArchivingProgress{
        .dc = dc.id, .unarchiving = true, .value = value});
}

ARAPersistentID ARA_CALL
get_document_archive_id(ARAArchivingControllerHostRef ref,
                        ARAArchiveReaderHostRef reader) {
    AraWineDocumentController& dc = dc_of(ref);
    const auto response = dc.bridge.send(AraCallback::GetDocumentArchiveId{
        .dc = dc.id, .archive_reader = ara_id(reader)});
    if (!response.archive_id) {
        return nullptr;
    }

    std::unique_lock lock(dc.mutex);
    return dc.archive_ids.insert(*response.archive_id).first->c_str();
}

// The DAW's content access controller

int32_t host_content_query(void* ref,
                           bool get_grade,
                           AraContentTarget target,
                           void* object,
                           ARAContentType type) {
    AraWineDocumentController& dc = dc_of(ref);
    return dc.bridge.send(AraCallback::ContentQuery{.dc = dc.id,
                                                    .get_grade = get_grade,
                                                    .target = target,
                                                    .object = ara_id(object),
                                                    .content_type = type});
}

ARAContentReaderHostRef host_create_content_reader(
    void* ref,
    AraContentTarget target,
    void* object,
    ARAContentType type,
    const ARAContentTimeRange* range) {
    AraWineDocumentController& dc = dc_of(ref);
    if (!ara_content_type_supported(type)) {
        return nullptr;
    }

    AraContentReaderResponse response =
        dc.bridge.send(AraCallback::CreateContentReader{
            .dc = dc.id,
            .target = target,
            .object = ara_id(object),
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

    return reinterpret_cast<ARAContentReaderHostRef>(reader);
}

ARABool ARA_CALL
is_musical_context_content_available(ARAContentAccessControllerHostRef ref,
                                     ARAMusicalContextHostRef object,
                                     ARAContentType type) {
    return host_content_query(ref, false, AraContentTarget::musical_context,
                              object, type);
}

ARAContentGrade ARA_CALL
get_musical_context_content_grade(ARAContentAccessControllerHostRef ref,
                                  ARAMusicalContextHostRef object,
                                  ARAContentType type) {
    return host_content_query(ref, true, AraContentTarget::musical_context,
                              object, type);
}

ARAContentReaderHostRef ARA_CALL
create_musical_context_content_reader(ARAContentAccessControllerHostRef ref,
                                      ARAMusicalContextHostRef object,
                                      ARAContentType type,
                                      const ARAContentTimeRange* range) {
    return host_create_content_reader(ref, AraContentTarget::musical_context,
                                      object, type, range);
}

ARABool ARA_CALL
is_audio_source_content_available(ARAContentAccessControllerHostRef ref,
                                  ARAAudioSourceHostRef object,
                                  ARAContentType type) {
    return host_content_query(ref, false, AraContentTarget::audio_source,
                              object, type);
}

ARAContentGrade ARA_CALL
get_audio_source_content_grade(ARAContentAccessControllerHostRef ref,
                               ARAAudioSourceHostRef object,
                               ARAContentType type) {
    return host_content_query(ref, true, AraContentTarget::audio_source,
                              object, type);
}

ARAContentReaderHostRef ARA_CALL
create_audio_source_content_reader(ARAContentAccessControllerHostRef ref,
                                   ARAAudioSourceHostRef object,
                                   ARAContentType type,
                                   const ARAContentTimeRange* range) {
    return host_create_content_reader(ref, AraContentTarget::audio_source,
                                      object, type, range);
}

// The plugin reads the DAW's content readers from the copy made when they
// were created, without a round trip

AraContentEventCache* find_content_reader(AraWineDocumentController& dc,
                                          ARAContentReaderHostRef reader) {
    std::shared_lock lock(dc.mutex);
    const auto it = dc.content_readers.find(
        reinterpret_cast<const AraContentEventCache*>(reader));
    return it != dc.content_readers.end() ? it->second.get() : nullptr;
}

ARAInt32 ARA_CALL
get_content_reader_event_count(ARAContentAccessControllerHostRef ref,
                               ARAContentReaderHostRef reader) {
    AraContentEventCache* cache = find_content_reader(dc_of(ref), reader);
    return cache ? cache->count() : 0;
}

const void* ARA_CALL
get_content_reader_data_for_event(ARAContentAccessControllerHostRef ref,
                                  ARAContentReaderHostRef reader,
                                  ARAInt32 index) {
    AraContentEventCache* cache = find_content_reader(dc_of(ref), reader);
    return cache ? cache->get(index) : nullptr;
}

void ARA_CALL destroy_content_reader(ARAContentAccessControllerHostRef ref,
                                     ARAContentReaderHostRef reader) {
    AraWineDocumentController& dc = dc_of(ref);
    std::unique_lock lock(dc.mutex);
    dc.content_readers.erase(
        reinterpret_cast<const AraContentEventCache*>(reader));
}

// The DAW's model update controller

void ARA_CALL notify_audio_source_analysis_progress(
    ARAModelUpdateControllerHostRef ref,
    ARAAudioSourceHostRef audio_source,
    ARAAnalysisProgressState state,
    float value) {
    AraWineDocumentController& dc = dc_of(ref);
    dc.bridge.send(AraCallback::NotifyAudioSourceAnalysisProgress{
        .dc = dc.id,
        .audio_source = ara_id(audio_source),
        .state = state,
        .value = value});
}

void notify_content_changed(void* ref,
                            AraContentTarget target,
                            void* object,
                            const ARAContentTimeRange* range,
                            ARAContentUpdateFlags flags) {
    AraWineDocumentController& dc = dc_of(ref);
    dc.bridge.send(AraCallback::NotifyContentChanged{
        .dc = dc.id,
        .target = target,
        .object = ara_id(object),
        .range = AraTimeRange::from(range),
        .flags = flags});
}

void ARA_CALL
notify_audio_source_content_changed(ARAModelUpdateControllerHostRef ref,
                                    ARAAudioSourceHostRef object,
                                    const ARAContentTimeRange* range,
                                    ARAContentUpdateFlags flags) {
    notify_content_changed(ref, AraContentTarget::audio_source, object, range,
                           flags);
}

void ARA_CALL
notify_audio_modification_content_changed(ARAModelUpdateControllerHostRef ref,
                                          ARAAudioModificationHostRef object,
                                          const ARAContentTimeRange* range,
                                          ARAContentUpdateFlags flags) {
    notify_content_changed(ref, AraContentTarget::audio_modification, object,
                           range, flags);
}

void ARA_CALL
notify_playback_region_content_changed(ARAModelUpdateControllerHostRef ref,
                                       ARAPlaybackRegionHostRef object,
                                       const ARAContentTimeRange* range,
                                       ARAContentUpdateFlags flags) {
    notify_content_changed(ref, AraContentTarget::playback_region, object,
                           range, flags);
}

void ARA_CALL notify_document_data_changed(ARAModelUpdateControllerHostRef ref) {
    AraWineDocumentController& dc = dc_of(ref);
    dc.bridge.send(AraCallback::NotifyDocumentDataChanged{.dc = dc.id});
}

// The DAW's playback controller

void playback_request(void* ref,
                      AraCallback::PlaybackRequest::Op op,
                      double time = 0,
                      double duration = 0,
                      ARABool enable = kARAFalse) {
    AraWineDocumentController& dc = dc_of(ref);
    dc.bridge.send(AraCallback::PlaybackRequest{.dc = dc.id,
                                                .op = op,
                                                .time = time,
                                                .duration = duration,
                                                .enable = enable});
}

void ARA_CALL request_start_playback(ARAPlaybackControllerHostRef ref) {
    playback_request(ref, AraCallback::PlaybackRequest::Op::start);
}

void ARA_CALL request_stop_playback(ARAPlaybackControllerHostRef ref) {
    playback_request(ref, AraCallback::PlaybackRequest::Op::stop);
}

void ARA_CALL request_set_playback_position(ARAPlaybackControllerHostRef ref,
                                            ARATimePosition time) {
    playback_request(ref, AraCallback::PlaybackRequest::Op::set_position,
                     time);
}

void ARA_CALL request_set_cycle_range(ARAPlaybackControllerHostRef ref,
                                      ARATimePosition start,
                                      ARATimeDuration duration) {
    playback_request(ref, AraCallback::PlaybackRequest::Op::set_cycle_range,
                     start, duration);
}

void ARA_CALL request_enable_cycle(ARAPlaybackControllerHostRef ref,
                                   ARABool enable) {
    playback_request(ref, AraCallback::PlaybackRequest::Op::enable_cycle, 0, 0,
                     enable);
}

/**
 * The plugin's view of a playback region's properties, with the refs in it
 * resolved.
 */
template <typename Properties>
auto to_plugin_properties(AraWineDocumentController& dc,
                          const Properties& properties,
                          ARAColor& color_storage) {
    if constexpr (std::is_same_v<Properties, AraMusicalContextProperties>) {
        return properties.to_ara(color_storage);
    } else if constexpr (std::is_same_v<Properties,
                                        AraRegionSequenceProperties> ||
                         std::is_same_v<Properties,
                                        AraPlaybackRegionProperties>) {
        return properties.to_ara(color_storage,
                                 [&](AraId id) { return dc.object(id); });
    } else {
        return properties.to_ara();
    }
}

/**
 * Resolve a list of ids to the plugin's refs. Ids without an object are
 * dropped.
 */
template <typename Ref>
std::vector<Ref> resolve_all(AraWineDocumentController& dc,
                             const std::vector<AraId>& ids) {
    std::vector<Ref> refs;
    refs.reserve(ids.size());
    for (const AraId id : ids) {
        if (void* object = dc.object(id)) {
            refs.push_back(static_cast<Ref>(object));
        }
    }

    return refs;
}

}  // namespace

AraWineDocumentController::AraWineDocumentController(
    AraBridge& bridge,
    AraId id,
    const AraHostInterfaces& host) noexcept
    : bridge(bridge), id(id) {
    void* const self = this;

    // Every controller gets all of our functions. The struct sizes say which
    // ones the DAW has.
    audio_access_.structSize = ara_interface_size(host.audio_access);
    audio_access_.createAudioReaderForSource = create_audio_reader_for_source;
    audio_access_.readAudioSamples = read_audio_samples;
    audio_access_.destroyAudioReader = destroy_audio_reader;

    archiving_.structSize = ara_interface_size(host.archiving);
    archiving_.getArchiveSize = get_archive_size;
    archiving_.readBytesFromArchive = read_bytes_from_archive;
    archiving_.writeBytesToArchive = write_bytes_to_archive;
    archiving_.notifyDocumentArchivingProgress =
        notify_document_archiving_progress;
    archiving_.notifyDocumentUnarchivingProgress =
        notify_document_unarchiving_progress;
    archiving_.getDocumentArchiveID = get_document_archive_id;

    content_access_.structSize = ara_interface_size(host.content_access);
    content_access_.isMusicalContextContentAvailable =
        is_musical_context_content_available;
    content_access_.getMusicalContextContentGrade =
        get_musical_context_content_grade;
    content_access_.createMusicalContextContentReader =
        create_musical_context_content_reader;
    content_access_.isAudioSourceContentAvailable =
        is_audio_source_content_available;
    content_access_.getAudioSourceContentGrade = get_audio_source_content_grade;
    content_access_.createAudioSourceContentReader =
        create_audio_source_content_reader;
    content_access_.getContentReaderEventCount = get_content_reader_event_count;
    content_access_.getContentReaderDataForEvent =
        get_content_reader_data_for_event;
    content_access_.destroyContentReader = destroy_content_reader;

    model_update_.structSize = ara_interface_size(host.model_update);
    model_update_.notifyAudioSourceAnalysisProgress =
        notify_audio_source_analysis_progress;
    model_update_.notifyAudioSourceContentChanged =
        notify_audio_source_content_changed;
    model_update_.notifyAudioModificationContentChanged =
        notify_audio_modification_content_changed;
    model_update_.notifyPlaybackRegionContentChanged =
        notify_playback_region_content_changed;
    model_update_.notifyDocumentDataChanged = notify_document_data_changed;

    playback_.structSize = ara_interface_size(host.playback);
    playback_.requestStartPlayback = request_start_playback;
    playback_.requestStopPlayback = request_stop_playback;
    playback_.requestSetPlaybackPosition = request_set_playback_position;
    playback_.requestSetCycleRange = request_set_cycle_range;
    playback_.requestEnableCycle = request_enable_cycle;

    // The audio access and archiving controllers are required, the others
    // are null when the DAW doesn't have them
    host_instance.structSize = sizeof(host_instance);
    host_instance.audioAccessControllerHostRef =
        static_cast<ARAAudioAccessControllerHostRef>(self);
    host_instance.audioAccessControllerInterface = &audio_access_;
    host_instance.archivingControllerHostRef =
        static_cast<ARAArchivingControllerHostRef>(self);
    host_instance.archivingControllerInterface = &archiving_;
    if (host.content_access > 0) {
        host_instance.contentAccessControllerHostRef =
            static_cast<ARAContentAccessControllerHostRef>(self);
        host_instance.contentAccessControllerInterface = &content_access_;
    }
    if (host.model_update > 0) {
        host_instance.modelUpdateControllerHostRef =
            static_cast<ARAModelUpdateControllerHostRef>(self);
        host_instance.modelUpdateControllerInterface = &model_update_;
    }
    if (host.playback > 0) {
        host_instance.playbackControllerHostRef =
            static_cast<ARAPlaybackControllerHostRef>(self);
        host_instance.playbackControllerInterface = &playback_;
    }
}

void* AraWineDocumentController::object(AraId object_id) {
    if (object_id == 0) {
        return nullptr;
    }

    std::shared_lock lock(mutex);
    const auto it = objects.find(object_id);
    return it != objects.end() ? it->second : nullptr;
}

AraBridge::AraBridge(Vst3Bridge& bridge,
                     asio::io_context& io_context,
                     const ghc::filesystem::path& base_dir)
    : bridge_(bridge), endpoint_(io_context, base_dir, false, std::nullopt) {
    endpoint_.set_handler(
        [this](auto& request) { return handle(request); },
        // The DAW makes its ARA calls from its model thread, which matches the
        // plugin's GUI thread on Windows. The one call the DAW may make from
        // its audio threads is answered right away.
        [this](const auto& request, auto&& fn) {
            using T = std::decay_t<decltype(request)>;
            if constexpr (std::is_same_v<
                              T, AraControl::GetPlaybackRegionHeadAndTailTime>) {
                return fn();
            } else {
                return bridge_.do_mutual_recursion_on_gui_thread(fn);
            }
        });

    endpoint_.connect();
    receive_thread_ = Win32Thread([this]() { endpoint_.receive(); });
}

AraBridge::~AraBridge() noexcept {
    endpoint_.close();
}

void AraBridge::forget_instance(size_t instance_id) {
    std::lock_guard lock(mutex_);
    std::erase_if(extensions_, [&](const auto& entry) {
        return entry.second.instance_id == instance_id;
    });
}

std::optional<AraFactoryInfo> AraBridge::register_factory(
    const ARAFactory* factory) {
    if (!factory) {
        return std::nullopt;
    }

    std::lock_guard lock(mutex_);
    for (const auto& [id, known_factory] : factories_) {
        if (known_factory == factory) {
            return AraFactoryInfo::from(id, factory);
        }
    }

    const AraId id = next_factory_id_++;
    factories_.emplace(id, factory);

    return AraFactoryInfo::from(id, factory);
}

template <typename R, typename F>
R AraBridge::with_dc(AraId id, R fallback, F&& fn) {
    AraWineDocumentController* dc = nullptr;
    {
        std::lock_guard lock(mutex_);
        if (const auto it = dcs_.find(id); it != dcs_.end()) {
            dc = it->second.get();
        }
    }

    if (!dc || !dc->plugin) {
        std::cerr << "ARA: request for unknown document controller " << id
                  << std::endl;
        return fallback;
    }

    // The DAW doesn't destroy a document controller while it's calling it,
    // the ARA API requires that
    return fn(*dc);
}

template <typename T>
typename T::Response AraBridge::handle(T& request) {
    using Response = typename T::Response;

    if constexpr (std::is_same_v<T, AraControl::CreateMainFactory>) {
        Steinberg::TUID cid;
        const ArrayUID wine_cid = request.cid.get_wine_uid();
        std::copy(wine_cid.begin(), wine_cid.end(), cid);

        Steinberg::IPtr<IMainFactory> main_factory =
            bridge_.plugin_factory().createInstance<IMainFactory>(cid);
        if (!main_factory) {
            return Response{std::nullopt};
        }

        std::optional<AraFactoryInfo> info =
            register_factory(main_factory->getFactory());
        if (info) {
            std::lock_guard lock(mutex_);
            main_factories_.emplace(request.object, main_factory);
        }

        return Response{std::move(info)};
    } else if constexpr (std::is_same_v<T, AraControl::DestroyMainFactory>) {
        std::lock_guard lock(mutex_);
        main_factories_.erase(request.object);
        return Ack{};
    } else if constexpr (std::is_same_v<T, AraControl::GetEntryPointFactory>) {
        Steinberg::FUnknownPtr<IPlugInEntryPoint> entry_point(
            bridge_.instance_object(request.instance_id));
        if (!entry_point) {
            return Response{std::nullopt};
        }

        return Response{register_factory(entry_point->getFactory())};
    } else if constexpr (std::is_same_v<T, AraControl::InitializeAra> ||
                         std::is_same_v<T, AraControl::UninitializeAra> ||
                         std::is_same_v<T,
                                        AraControl::CreateDocumentController>) {
        const ARAFactory* factory = nullptr;
        {
            std::lock_guard lock(mutex_);
            if (const auto it = factories_.find(request.factory);
                it != factories_.end()) {
                factory = it->second;
            }
        }

        if constexpr (std::is_same_v<T, AraControl::InitializeAra>) {
            if (factory) {
                ARAInterfaceConfiguration config{};
                config.structSize = sizeof(config);
                config.desiredApiGeneration = request.desired_api_generation;
                config.assertFunctionAddress = &assert_function;
                factory->initializeARAWithConfiguration(&config);
            }
            return Ack{};
        } else if constexpr (std::is_same_v<T, AraControl::UninitializeAra>) {
            if (factory) {
                factory->uninitializeARA();
            }
            return Ack{};
        } else {
            if (!factory) {
                return Response{0};
            }

            // Registered before the call, so the plugin's callbacks while it's
            // being created resolve
            auto owned_dc = std::make_unique<AraWineDocumentController>(
                *this, request.dc, request.host);
            AraWineDocumentController& dc = *owned_dc;
            {
                std::lock_guard lock(mutex_);
                dcs_.emplace(request.dc, std::move(owned_dc));
            }

            const ARADocumentProperties properties =
                request.properties.to_ara();
            const ARADocumentControllerInstance* instance =
                factory->createDocumentControllerWithDocument(
                    &dc.host_instance, &properties);
            if (!instance || !instance->documentControllerInterface ||
                instance->structSize < kARADocumentControllerInstanceMinSize) {
                std::lock_guard lock(mutex_);
                dcs_.erase(request.dc);
                return Response{0};
            }

            dc.plugin = instance;
            return Response{ara_functions_in(
                instance->documentControllerInterface,
                (sizeof(ARADocumentControllerInterface) - sizeof(ARASize)) /
                    sizeof(void*))};
        }
    } else if constexpr (std::is_same_v<T, AraControl::Bind>) {
        const auto no_extension = Response{std::nullopt};
        return with_dc(
            request.dc, no_extension,
            [&](AraWineDocumentController& dc) -> Response {
                const Steinberg::IPtr<Steinberg::FUnknown> object =
                    bridge_.instance_object(request.instance_id);

                const ARAPlugInExtensionInstance* instance = nullptr;
                if (request.with_roles) {
                    if (Steinberg::FUnknownPtr<IPlugInEntryPoint2> entry_point(
                            object);
                        entry_point) {
                        instance = entry_point->bindToDocumentControllerWithRoles(
                            dc.plugin->documentControllerRef,
                            request.known_roles, request.assigned_roles);
                    }
                } else if (Steinberg::FUnknownPtr<IPlugInEntryPoint>
                               entry_point(object);
                           entry_point) {
                    instance = entry_point->bindToDocumentController(
                        dc.plugin->documentControllerRef);
                }
                if (!instance) {
                    return Response{std::nullopt};
                }

                std::lock_guard lock(mutex_);
                extensions_[request.extension] = {
                    .instance_id = static_cast<size_t>(request.instance_id),
                    .instance = instance};

                return Response{AraExtensionInterfaces::from(instance)};
            });
    } else if constexpr (std::is_same_v<T, AraControl::DocumentCall>) {
        return with_dc(
            request.dc, Ack{}, [&](AraWineDocumentController& dc) -> Ack {
                using Op = AraControl::DocumentCall::Op;
                switch (request.op) {
                    case Op::destroy: {
                        VSTBRIDGE_DC_CALL(dc, destroyDocumentController);
                        std::lock_guard lock(mutex_);
                        dcs_.erase(request.dc);
                    } break;
                    case Op::begin_editing:
                        VSTBRIDGE_DC_CALL(dc, beginEditing);
                        break;
                    case Op::end_editing:
                        VSTBRIDGE_DC_CALL(dc, endEditing);
                        break;
                    case Op::notify_model_updates:
                        VSTBRIDGE_DC_CALL(dc, notifyModelUpdates);
                        break;
                }
                return Ack{};
            });
    } else if constexpr (std::is_same_v<T, AraControl::LegacyArchiveCall>) {
        return with_dc(
            request.dc, Response(kARAFalse),
            [&](AraWineDocumentController& dc) -> Response {
                using Op = AraControl::LegacyArchiveCall::Op;
                switch (request.op) {
                    case Op::begin_restoring:
                        if (VSTBRIDGE_PLUGIN_HAS(
                                dc, beginRestoringDocumentFromArchive)) {
                            return VSTBRIDGE_DC_CALL(
                                dc, beginRestoringDocumentFromArchive,
                                ara_ref<ARAArchiveReaderHostRef>(
                                    request.archive));
                        }
                        break;
                    case Op::end_restoring:
                        if (VSTBRIDGE_PLUGIN_HAS(
                                dc, endRestoringDocumentFromArchive)) {
                            return VSTBRIDGE_DC_CALL(
                                dc, endRestoringDocumentFromArchive,
                                ara_ref<ARAArchiveReaderHostRef>(
                                    request.archive));
                        }
                        break;
                    case Op::store:
                        if (VSTBRIDGE_PLUGIN_HAS(dc, storeDocumentToArchive)) {
                            return VSTBRIDGE_DC_CALL(
                                dc, storeDocumentToArchive,
                                ara_ref<ARAArchiveWriterHostRef>(
                                    request.archive));
                        }
                        break;
                }
                return Response(kARAFalse);
            });
    } else if constexpr (std::is_same_v<T,
                                        AraControl::UpdateDocumentProperties>) {
        return with_dc(
            request.dc, Ack{}, [&](AraWineDocumentController& dc) -> Ack {
                const ARADocumentProperties properties =
                    request.properties.to_ara();
                VSTBRIDGE_DC_CALL(dc, updateDocumentProperties, &properties);
                return Ack{};
            });
    } else if constexpr (std::is_same_v<T, AraControl::CreateObject>) {
        return with_dc(
            request.dc, Response(false),
            [&](AraWineDocumentController& dc) -> Response {
                using Kind = AraControl::CreateObject::Kind;
                ARAColor color{};
                void* created = std::visit(
                    [&]<typename P>(const P& mirror) -> void* {
                        const auto properties =
                            to_plugin_properties(dc, mirror, color);
                        if constexpr (std::is_same_v<
                                          P, AraMusicalContextProperties>) {
                            return VSTBRIDGE_DC_CALL(
                                dc, createMusicalContext,
                                ara_ref<ARAMusicalContextHostRef>(
                                    request.object),
                                &properties);
                        } else if constexpr (std::is_same_v<
                                                 P,
                                                 AraRegionSequenceProperties>) {
                            if (!VSTBRIDGE_PLUGIN_HAS(dc,
                                                      createRegionSequence)) {
                                return nullptr;
                            }
                            return VSTBRIDGE_DC_CALL(
                                dc, createRegionSequence,
                                ara_ref<ARARegionSequenceHostRef>(
                                    request.object),
                                &properties);
                        } else if constexpr (std::is_same_v<
                                                 P, AraAudioSourceProperties>) {
                            return VSTBRIDGE_DC_CALL(
                                dc, createAudioSource,
                                ara_ref<ARAAudioSourceHostRef>(request.object),
                                &properties);
                        } else if constexpr (std::is_same_v<
                                                 P,
                                                 AraAudioModificationProperties>) {
                            void* const parent = dc.object(request.parent);
                            if (!parent) {
                                return nullptr;
                            }
                            if (request.kind ==
                                Kind::cloned_audio_modification) {
                                return VSTBRIDGE_DC_CALL(
                                    dc, cloneAudioModification,
                                    static_cast<ARAAudioModificationRef>(
                                        parent),
                                    ara_ref<ARAAudioModificationHostRef>(
                                        request.object),
                                    &properties);
                            } else {
                                return VSTBRIDGE_DC_CALL(
                                    dc, createAudioModification,
                                    static_cast<ARAAudioSourceRef>(parent),
                                    ara_ref<ARAAudioModificationHostRef>(
                                        request.object),
                                    &properties);
                            }
                        } else {
                            void* const parent = dc.object(request.parent);
                            if (!parent) {
                                return nullptr;
                            }
                            return VSTBRIDGE_DC_CALL(
                                dc, createPlaybackRegion,
                                static_cast<ARAAudioModificationRef>(parent),
                                ara_ref<ARAPlaybackRegionHostRef>(
                                    request.object),
                                &properties);
                        }
                    },
                    request.properties);
                if (!created) {
                    return Response(false);
                }

                std::unique_lock lock(dc.mutex);
                dc.objects[request.object] = created;
                return Response(true);
            });
    } else if constexpr (std::is_same_v<T, AraControl::UpdateObjectProperties>) {
        return with_dc(
            request.dc, Ack{}, [&](AraWineDocumentController& dc) -> Ack {
                void* const object = dc.object(request.object);
                if (!object) {
                    return Ack{};
                }

                ARAColor color{};
                std::visit(
                    [&]<typename P>(const P& mirror) {
                        const auto properties =
                            to_plugin_properties(dc, mirror, color);
                        if constexpr (std::is_same_v<
                                          P, AraMusicalContextProperties>) {
                            VSTBRIDGE_DC_CALL(
                                dc, updateMusicalContextProperties,
                                static_cast<ARAMusicalContextRef>(object),
                                &properties);
                        } else if constexpr (std::is_same_v<
                                                 P,
                                                 AraRegionSequenceProperties>) {
                            if (VSTBRIDGE_PLUGIN_HAS(
                                    dc, updateRegionSequenceProperties)) {
                                VSTBRIDGE_DC_CALL(
                                    dc, updateRegionSequenceProperties,
                                    static_cast<ARARegionSequenceRef>(object),
                                    &properties);
                            }
                        } else if constexpr (std::is_same_v<
                                                 P, AraAudioSourceProperties>) {
                            VSTBRIDGE_DC_CALL(
                                dc, updateAudioSourceProperties,
                                static_cast<ARAAudioSourceRef>(object),
                                &properties);
                        } else if constexpr (std::is_same_v<
                                                 P,
                                                 AraAudioModificationProperties>) {
                            VSTBRIDGE_DC_CALL(
                                dc, updateAudioModificationProperties,
                                static_cast<ARAAudioModificationRef>(object),
                                &properties);
                        } else {
                            VSTBRIDGE_DC_CALL(
                                dc, updatePlaybackRegionProperties,
                                static_cast<ARAPlaybackRegionRef>(object),
                                &properties);
                        }
                    },
                    request.properties);
                return Ack{};
            });
    } else if constexpr (std::is_same_v<T, AraControl::UpdateObjectContent>) {
        return with_dc(
            request.dc, Ack{}, [&](AraWineDocumentController& dc) -> Ack {
                void* const object = dc.object(request.object);
                const auto range = time_range(request.range);
                if (!object) {
                    return Ack{};
                }

                if (request.target == AraContentTarget::musical_context) {
                    VSTBRIDGE_DC_CALL(dc, updateMusicalContextContent,
                                      static_cast<ARAMusicalContextRef>(object),
                                      pointer(range), request.flags);
                } else if (request.target == AraContentTarget::audio_source) {
                    VSTBRIDGE_DC_CALL(dc, updateAudioSourceContent,
                                      static_cast<ARAAudioSourceRef>(object),
                                      pointer(range), request.flags);
                }
                return Ack{};
            });
    } else if constexpr (std::is_same_v<T, AraControl::ObjectFlagCall>) {
        return with_dc(
            request.dc, Ack{}, [&](AraWineDocumentController& dc) -> Ack {
                using Op = AraControl::ObjectFlagCall::Op;
                void* const object = dc.object(request.object);
                if (!object) {
                    return Ack{};
                }

                switch (request.op) {
                    case Op::enable_audio_source_samples_access:
                        VSTBRIDGE_DC_CALL(
                            dc, enableAudioSourceSamplesAccess,
                            static_cast<ARAAudioSourceRef>(object),
                            request.flag);
                        break;
                    case Op::deactivate_audio_source_for_undo_history:
                        VSTBRIDGE_DC_CALL(
                            dc, deactivateAudioSourceForUndoHistory,
                            static_cast<ARAAudioSourceRef>(object),
                            request.flag);
                        break;
                    case Op::deactivate_audio_modification_for_undo_history:
                        VSTBRIDGE_DC_CALL(
                            dc, deactivateAudioModificationForUndoHistory,
                            static_cast<ARAAudioModificationRef>(object),
                            request.flag);
                        break;
                }
                return Ack{};
            });
    } else if constexpr (std::is_same_v<T, AraControl::DestroyObject>) {
        return with_dc(
            request.dc, Ack{}, [&](AraWineDocumentController& dc) -> Ack {
                using Kind = AraControl::CreateObject::Kind;
                void* const object = dc.object(request.object);
                if (!object) {
                    return Ack{};
                }

                switch (request.kind) {
                    case Kind::musical_context:
                        VSTBRIDGE_DC_CALL(
                            dc, destroyMusicalContext,
                            static_cast<ARAMusicalContextRef>(object));
                        break;
                    case Kind::region_sequence:
                        if (VSTBRIDGE_PLUGIN_HAS(dc, destroyRegionSequence)) {
                            VSTBRIDGE_DC_CALL(
                                dc, destroyRegionSequence,
                                static_cast<ARARegionSequenceRef>(object));
                        }
                        break;
                    case Kind::audio_source:
                        VSTBRIDGE_DC_CALL(
                            dc, destroyAudioSource,
                            static_cast<ARAAudioSourceRef>(object));
                        break;
                    case Kind::audio_modification:
                    case Kind::cloned_audio_modification:
                        VSTBRIDGE_DC_CALL(
                            dc, destroyAudioModification,
                            static_cast<ARAAudioModificationRef>(object));
                        break;
                    case Kind::playback_region:
                        VSTBRIDGE_DC_CALL(
                            dc, destroyPlaybackRegion,
                            static_cast<ARAPlaybackRegionRef>(object));
                        break;
                }

                std::unique_lock lock(dc.mutex);
                dc.objects.erase(request.object);
                return Ack{};
            });
    } else if constexpr (std::is_same_v<T, AraControl::ContentQuery>) {
        return with_dc(
            request.dc, Response(0),
            [&](AraWineDocumentController& dc) -> Response {
                using Op = AraControl::ContentQuery::Op;
                void* const object = dc.object(request.object);
                const ARAContentType type = request.content_type;
                if (!object) {
                    return Response(0);
                }

                switch (request.target) {
                    case AraContentTarget::audio_source: {
                        const auto source =
                            static_cast<ARAAudioSourceRef>(object);
                        switch (request.op) {
                            case Op::is_available:
                                return VSTBRIDGE_DC_CALL(
                                    dc, isAudioSourceContentAvailable, source,
                                    type);
                            case Op::is_analysis_incomplete:
                                return VSTBRIDGE_DC_CALL(
                                    dc, isAudioSourceContentAnalysisIncomplete,
                                    source, type);
                            case Op::get_grade:
                                return VSTBRIDGE_DC_CALL(
                                    dc, getAudioSourceContentGrade, source,
                                    type);
                        }
                    } break;
                    case AraContentTarget::audio_modification: {
                        const auto modification =
                            static_cast<ARAAudioModificationRef>(object);
                        if (request.op == Op::is_available) {
                            return VSTBRIDGE_DC_CALL(
                                dc, isAudioModificationContentAvailable,
                                modification, type);
                        } else if (request.op == Op::get_grade) {
                            return VSTBRIDGE_DC_CALL(
                                dc, getAudioModificationContentGrade,
                                modification, type);
                        }
                    } break;
                    case AraContentTarget::playback_region: {
                        const auto region =
                            static_cast<ARAPlaybackRegionRef>(object);
                        if (request.op == Op::is_available) {
                            return VSTBRIDGE_DC_CALL(
                                dc, isPlaybackRegionContentAvailable, region,
                                type);
                        } else if (request.op == Op::get_grade) {
                            return VSTBRIDGE_DC_CALL(
                                dc, getPlaybackRegionContentGrade, region,
                                type);
                        }
                    } break;
                    default:
                        break;
                }
                return Response(0);
            });
    } else if constexpr (std::is_same_v<T, AraControl::CreateContentReader>) {
        return with_dc(
            request.dc, Response{},
            [&](AraWineDocumentController& dc) -> Response {
                void* const object = dc.object(request.object);
                const ARAContentType type = request.content_type;
                const auto range = time_range(request.range);
                if (!object || !ara_content_type_supported(type)) {
                    return Response{};
                }

                ARAContentReaderRef reader = nullptr;
                switch (request.target) {
                    case AraContentTarget::audio_source:
                        reader = VSTBRIDGE_DC_CALL(
                            dc, createAudioSourceContentReader,
                            static_cast<ARAAudioSourceRef>(object), type,
                            pointer(range));
                        break;
                    case AraContentTarget::audio_modification:
                        reader = VSTBRIDGE_DC_CALL(
                            dc, createAudioModificationContentReader,
                            static_cast<ARAAudioModificationRef>(object), type,
                            pointer(range));
                        break;
                    case AraContentTarget::playback_region:
                        reader = VSTBRIDGE_DC_CALL(
                            dc, createPlaybackRegionContentReader,
                            static_cast<ARAPlaybackRegionRef>(object), type,
                            pointer(range));
                        break;
                    default:
                        break;
                }
                if (!reader) {
                    return Response{};
                }

                Response response{ara_read_content_events(
                    type,
                    VSTBRIDGE_DC_CALL(dc, getContentReaderEventCount, reader),
                    [&](int32_t index) {
                        return VSTBRIDGE_DC_CALL(
                            dc, getContentReaderDataForEvent, reader, index);
                    })};
                VSTBRIDGE_DC_CALL(dc, destroyContentReader, reader);

                return response;
            });
    } else if constexpr (std::is_same_v<
                             T, AraControl::RequestAudioSourceContentAnalysis>) {
        return with_dc(
            request.dc, Ack{}, [&](AraWineDocumentController& dc) -> Ack {
                void* const object = dc.object(request.audio_source);
                if (object) {
                    VSTBRIDGE_DC_CALL(
                        dc, requestAudioSourceContentAnalysis,
                        static_cast<ARAAudioSourceRef>(object),
                        request.content_types.size(),
                        request.content_types.empty()
                            ? nullptr
                            : request.content_types.data());
                }
                return Ack{};
            });
    } else if constexpr (std::is_same_v<
                             T, AraControl::GetPlaybackRegionHeadAndTailTime>) {
        return with_dc(
            request.dc, Response{0, 0},
            [&](AraWineDocumentController& dc) -> Response {
                void* const object = dc.object(request.playback_region);
                if (!object ||
                    !VSTBRIDGE_PLUGIN_HAS(dc,
                                          getPlaybackRegionHeadAndTailTime)) {
                    return Response{0, 0};
                }

                Response response{0, 0};
                VSTBRIDGE_DC_CALL(dc, getPlaybackRegionHeadAndTailTime,
                                  static_cast<ARAPlaybackRegionRef>(object),
                                  &response.head_time, &response.tail_time);
                return response;
            });
    } else if constexpr (std::is_same_v<T,
                                        AraControl::RestoreObjectsFromArchive>) {
        return with_dc(
            request.dc, Response(kARAFalse),
            [&](AraWineDocumentController& dc) -> Response {
                if (!VSTBRIDGE_PLUGIN_HAS(dc, restoreObjectsFromArchive)) {
                    return Response(kARAFalse);
                }

                std::optional<AraRestoreObjectsFilterStorage> filter;
                if (request.filter) {
                    filter.emplace(*request.filter);
                }
                return VSTBRIDGE_DC_CALL(
                    dc, restoreObjectsFromArchive,
                    ara_ref<ARAArchiveReaderHostRef>(request.archive_reader),
                    filter ? &filter->filter : nullptr);
            });
    } else if constexpr (std::is_same_v<T, AraControl::StoreObjectsToArchive>) {
        return with_dc(
            request.dc, Response(kARAFalse),
            [&](AraWineDocumentController& dc) -> Response {
                if (!VSTBRIDGE_PLUGIN_HAS(dc, storeObjectsToArchive)) {
                    return Response(kARAFalse);
                }

                std::vector<ARAAudioSourceRef> sources;
                std::vector<ARAAudioModificationRef> modifications;
                ARAStoreObjectsFilter filter{};
                if (request.filter) {
                    sources = resolve_all<ARAAudioSourceRef>(
                        dc, request.filter->audio_sources);
                    modifications = resolve_all<ARAAudioModificationRef>(
                        dc, request.filter->audio_modifications);
                    filter.structSize = sizeof(filter);
                    filter.documentData = request.filter->document_data;
                    filter.audioSourceRefsCount = sources.size();
                    filter.audioSourceRefs =
                        sources.empty() ? nullptr : sources.data();
                    filter.audioModificationRefsCount = modifications.size();
                    filter.audioModificationRefs =
                        modifications.empty() ? nullptr : modifications.data();
                }

                return VSTBRIDGE_DC_CALL(
                    dc, storeObjectsToArchive,
                    ara_ref<ARAArchiveWriterHostRef>(request.archive_writer),
                    request.filter ? &filter : nullptr);
            });
    } else if constexpr (std::is_same_v<T, AraControl::ProcessingAlgorithmQuery>) {
        return with_dc(
            request.dc, Response(0),
            [&](AraWineDocumentController& dc) -> Response {
                if (request.audio_source == 0) {
                    if (!VSTBRIDGE_PLUGIN_HAS(dc,
                                              getProcessingAlgorithmsCount)) {
                        return Response(0);
                    }
                    return VSTBRIDGE_DC_CALL(dc, getProcessingAlgorithmsCount);
                }

                void* const object = dc.object(request.audio_source);
                if (!object || !VSTBRIDGE_PLUGIN_HAS(
                                   dc, getProcessingAlgorithmForAudioSource)) {
                    return Response(0);
                }
                return VSTBRIDGE_DC_CALL(
                    dc, getProcessingAlgorithmForAudioSource,
                    static_cast<ARAAudioSourceRef>(object));
            });
    } else if constexpr (std::is_same_v<
                             T, AraControl::GetProcessingAlgorithmProperties>) {
        return with_dc(
            request.dc, Response{},
            [&](AraWineDocumentController& dc) -> Response {
                if (!VSTBRIDGE_PLUGIN_HAS(dc,
                                          getProcessingAlgorithmProperties)) {
                    return Response{};
                }

                const ARAProcessingAlgorithmProperties* properties =
                    VSTBRIDGE_DC_CALL(dc, getProcessingAlgorithmProperties,
                                      request.algorithm_index);
                if (!properties) {
                    return Response{};
                }
                return Response{
                    AraProcessingAlgorithmProperties::from(properties)};
            });
    } else if constexpr (std::is_same_v<
                             T,
                             AraControl::RequestProcessingAlgorithmForAudioSource>) {
        return with_dc(
            request.dc, Ack{}, [&](AraWineDocumentController& dc) -> Ack {
                void* const object = dc.object(request.audio_source);
                if (object && VSTBRIDGE_PLUGIN_HAS(
                                  dc, requestProcessingAlgorithmForAudioSource)) {
                    VSTBRIDGE_DC_CALL(dc,
                                      requestProcessingAlgorithmForAudioSource,
                                      static_cast<ARAAudioSourceRef>(object),
                                      request.algorithm_index);
                }
                return Ack{};
            });
    } else if constexpr (std::is_same_v<T,
                                        AraControl::IsLicensedForCapabilities>) {
        return with_dc(
            request.dc, Response(kARAFalse),
            [&](AraWineDocumentController& dc) -> Response {
                // Plugins from before ARA 2.0 Final have no license check, and
                // the API says to treat them as licensed
                if (!VSTBRIDGE_PLUGIN_HAS(dc, isLicensedForCapabilities)) {
                    return Response(kARATrue);
                }

                return VSTBRIDGE_DC_CALL(
                    dc, isLicensedForCapabilities,
                    request.run_modal_activation_dialog_if_needed,
                    request.content_types.size(),
                    request.content_types.empty()
                        ? nullptr
                        : request.content_types.data(),
                    request.transformation_flags);
            });
    } else if constexpr (std::is_same_v<
                             T, AraControl::StoreAudioSourceToAudioFileChunk>) {
        return with_dc(
            request.dc, Response{kARAFalse, std::nullopt, kARAFalse},
            [&](AraWineDocumentController& dc) -> Response {
                void* const object = dc.object(request.audio_source);
                if (!object ||
                    !VSTBRIDGE_PLUGIN_HAS(dc,
                                          storeAudioSourceToAudioFileChunk)) {
                    return Response{kARAFalse, std::nullopt, kARAFalse};
                }

                ARAPersistentID document_archive_id = nullptr;
                ARABool open_automatically = kARAFalse;
                const ARABool result = VSTBRIDGE_DC_CALL(
                    dc, storeAudioSourceToAudioFileChunk,
                    ara_ref<ARAArchiveWriterHostRef>(request.archive_writer),
                    static_cast<ARAAudioSourceRef>(object),
                    &document_archive_id, &open_automatically);
                return Response{result, ara_string(document_archive_id),
                                open_automatically};
            });
    } else if constexpr (std::is_same_v<
                             T,
                             AraControl::
                                 IsAudioModificationPreservingAudioSourceSignal>) {
        return with_dc(
            request.dc, Response(kARAFalse),
            [&](AraWineDocumentController& dc) -> Response {
                void* const object = dc.object(request.audio_modification);
                if (!object ||
                    !VSTBRIDGE_PLUGIN_HAS(
                        dc, isAudioModificationPreservingAudioSourceSignal)) {
                    return Response(kARAFalse);
                }
                return VSTBRIDGE_DC_CALL(
                    dc, isAudioModificationPreservingAudioSourceSignal,
                    static_cast<ARAAudioModificationRef>(object));
            });
    } else if constexpr (std::is_same_v<T, AraControl::ExtensionCall> ||
                         std::is_same_v<T,
                                        AraControl::EditorViewNotifySelection> ||
                         std::is_same_v<
                             T, AraControl::EditorViewNotifyHideRegionSequences>) {
        AraWineExtension extension{};
        AraWineDocumentController* dc = nullptr;
        {
            std::lock_guard lock(mutex_);
            const auto it = extensions_.find(request.extension);
            if (it == extensions_.end()) {
                return Ack{};
            }
            extension = it->second;

            // The extension's playback regions and region sequences belong to
            // the document controller it's bound to. The plugin's refs are the
            // same in all of the DAW's document controllers, so any document
            // controller with the object will do.
            for (auto& [_, candidate] : dcs_) {
                dc = candidate.get();
                if constexpr (std::is_same_v<T, AraControl::ExtensionCall>) {
                    if (dc->object(request.object)) {
                        break;
                    }
                } else {
                    break;
                }
            }
        }

        const ARAPlugInExtensionInstance* instance = extension.instance;
        if constexpr (std::is_same_v<T, AraControl::ExtensionCall>) {
            using Op = AraControl::ExtensionCall::Op;
            void* const object = dc ? dc->object(request.object) : nullptr;
            if (!object) {
                return Ack{};
            }

            const auto region = static_cast<ARAPlaybackRegionRef>(object);
            const auto sequence = static_cast<ARARegionSequenceRef>(object);
            const auto* playback = instance->playbackRendererInterface;
            const auto* editor = instance->editorRendererInterface;
            const auto* plugin_extension = instance->plugInExtensionInterface;
            switch (request.op) {
                case Op::playback_renderer_add_playback_region:
                    if (playback) {
                        playback->addPlaybackRegion(
                            instance->playbackRendererRef, region);
                    }
                    break;
                case Op::playback_renderer_remove_playback_region:
                    if (playback) {
                        playback->removePlaybackRegion(
                            instance->playbackRendererRef, region);
                    }
                    break;
                case Op::editor_renderer_add_playback_region:
                    if (editor) {
                        editor->addPlaybackRegion(instance->editorRendererRef,
                                                  region);
                    }
                    break;
                case Op::editor_renderer_remove_playback_region:
                    if (editor) {
                        editor->removePlaybackRegion(
                            instance->editorRendererRef, region);
                    }
                    break;
                case Op::editor_renderer_add_region_sequence:
                    if (editor) {
                        editor->addRegionSequence(instance->editorRendererRef,
                                                  sequence);
                    }
                    break;
                case Op::editor_renderer_remove_region_sequence:
                    if (editor) {
                        editor->removeRegionSequence(
                            instance->editorRendererRef, sequence);
                    }
                    break;
                case Op::extension_set_playback_region:
                    if (plugin_extension) {
                        plugin_extension->setPlaybackRegion(
                            instance->plugInExtensionRef, region);
                    }
                    break;
                case Op::extension_remove_playback_region:
                    if (plugin_extension) {
                        plugin_extension->removePlaybackRegion(
                            instance->plugInExtensionRef, region);
                    }
                    break;
            }
        } else if constexpr (std::is_same_v<
                                 T, AraControl::EditorViewNotifySelection>) {
            const auto* view = instance->editorViewInterface;
            if (!view || !dc) {
                return Ack{};
            }

            if (!request.selection) {
                view->notifySelection(instance->editorViewRef, nullptr);
                return Ack{};
            }

            const auto regions = resolve_all<ARAPlaybackRegionRef>(
                *dc, request.selection->playback_regions);
            const auto sequences = resolve_all<ARARegionSequenceRef>(
                *dc, request.selection->region_sequences);
            const auto range = time_range(request.selection->time_range);
            ARAViewSelection selection{};
            selection.structSize = sizeof(selection);
            selection.playbackRegionRefsCount = regions.size();
            selection.playbackRegionRefs =
                regions.empty() ? nullptr : regions.data();
            selection.regionSequenceRefsCount = sequences.size();
            selection.regionSequenceRefs =
                sequences.empty() ? nullptr : sequences.data();
            selection.timeRange = pointer(range);
            view->notifySelection(instance->editorViewRef, &selection);
        } else {
            const auto* view = instance->editorViewInterface;
            if (!view || !dc) {
                return Ack{};
            }

            const auto sequences =
                resolve_all<ARARegionSequenceRef>(*dc, request.region_sequences);
            view->notifyHideRegionSequences(
                instance->editorViewRef, sequences.size(),
                sequences.empty() ? nullptr : sequences.data());
        }

        return Ack{};
    } else {
        static_assert(!sizeof(T), "Unhandled ARA request");
    }
}
