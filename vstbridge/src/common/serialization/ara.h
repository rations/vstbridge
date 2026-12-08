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

// Messages and data for bridging Celemony's ARA2 API (Audio Random Access)
// between a native Linux DAW and a Windows ARA plugin. ARA is a C API of
// function tables and opaque references that the DAW and the plugin normally
// call in-process, so every call and every reference crosses the process
// boundary here.
//
// How references work: every ARA object gets one 64-bit id, minted by the side
// that creates it (`AraId`, never 0). For model objects the host creates
// (musical contexts, region sequences, audio sources, audio modifications,
// playback regions) the native side mints the id before the call is sent, the
// Wine side gives the plugin that id as the object's host ref, and the native
// side gives the DAW the same id as the plugin's ref. Both sides map the id to
// the real ref they hold. Nothing that crosses the boundary is ever a pointer,
// and a callback the plugin makes while an object is still being created
// already resolves.
//
// Struct versioning: ARA structs grow by appending members, and `structSize`
// says which members a struct has. The member offsets differ between x86 (ARA
// packs structs to 1 byte) and ARM (8 bytes), so this never sends `structSize`
// itself. It sends how many leading members are present, and the receiving
// side rebuilds `structSize` from its own layout.

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <variant>
#include <vector>

#include <ARAVST3.h>

#include <bitsery/ext/std_variant.h>
#include <bitsery/traits/array.h>
#include <bitsery/traits/string.h>
#include <bitsery/traits/vector.h>

#include "../bitsery/ext/in-place-optional.h"
#include "../bitsery/ext/in-place-variant.h"
#include "common.h"
#include "vst3/base.h"

/**
 * Whether this build of the plugin host can host ARA plugins. ARA plugins are
 * 64-bit only, so the 32-bit hosts report that the plugin has no ARA support.
 * ARM64EC defines `__x86_64__` and gets the x64 struct layout its x64 plugins
 * use.
 */
#if defined(__x86_64__) || defined(__aarch64__)
#define VSTBRIDGE_ARA_HOST 1
#else
#define VSTBRIDGE_ARA_HOST 0
#endif

/**
 * An ARA object reference as it crosses the process boundary. 0 means null.
 */
using AraId = native_size_t;

/**
 * Turn a reference we handed out back into its id. Every reference the bridge
 * hands to the DAW or to the plugin is the object's id.
 */
template <typename Ref>
inline AraId ara_id(Ref ref) noexcept {
    return static_cast<AraId>(reinterpret_cast<uintptr_t>(ref));
}

/**
 * Turn an id into the opaque reference we hand to the DAW or the plugin.
 */
template <typename Ref>
inline Ref ara_ref(AraId id) noexcept {
    return reinterpret_cast<Ref>(static_cast<uintptr_t>(id));
}

/**
 * Limits for data coming from the other side. Every container that's
 * deserialized is bounded by these.
 */
namespace ara_limits {
constexpr size_t max_string = 1 << 16;
constexpr size_t max_ids = 1 << 20;
constexpr size_t max_content_types = 256;
constexpr size_t max_events = 1 << 22;
constexpr size_t max_channels = 1 << 13;
/**
 * The most archive bytes one message carries. Larger reads and writes are
 * split.
 */
constexpr size_t archive_chunk = 1 << 20;
/**
 * The most sample bytes, over all channels, one `readAudioSamples()` message
 * carries. Larger reads are split.
 */
constexpr size_t reader_bytes = 1 << 22;
}  // namespace ara_limits

/**
 * The end offset of a struct member in this side's layout.
 */
#define VSTBRIDGE_ARA_END(T, member) \
    (offsetof(ARA::T, member) + sizeof(ARA::T::member))

/**
 * The number of leading members of a versioned struct that `struct_size`
 * covers, given the end offsets of its members. Member 0 is `structSize`.
 */
template <size_t N>
inline uint8_t ara_fields_in(ARA::ARASize struct_size,
                             const std::array<size_t, N>& ends) noexcept {
    uint8_t fields = 0;
    while (fields < N && struct_size >= ends[fields]) {
        fields++;
    }
    return fields;
}

/**
 * The `structSize` for a versioned struct with `fields` leading members, in
 * this side's layout.
 */
template <size_t N>
inline ARA::ARASize ara_size_for(uint8_t fields,
                                 const std::array<size_t, N>& ends) noexcept {
    if (fields == 0) {
        return 0;
    }
    return ends[std::min<size_t>(fields, N) - 1];
}

/**
 * The number of function slots an ARA interface struct (a `structSize`
 * followed by function pointers) has filled in: the slots `structSize` covers,
 * minus trailing null pointers. A null slot in the middle stays counted, and
 * the other side then answers that call with the API's default.
 */
uint8_t ara_functions_in(const void* interface_struct,
                         size_t max_functions) noexcept;

/**
 * The `structSize` for an interface struct with `functions` function slots.
 */
inline ARA::ARASize ara_interface_size(uint8_t functions) noexcept {
    return sizeof(ARA::ARASize) + (functions * sizeof(void (*)()));
}

/**
 * `ARAColor`.
 */
struct AraColor {
    float r;
    float g;
    float b;

    static std::optional<AraColor> from(const ARA::ARAColor* color) noexcept;
    ARA::ARAColor to_ara() const noexcept { return {r, g, b}; }

    template <typename S>
    void serialize(S& s) {
        s.value4b(r);
        s.value4b(g);
        s.value4b(b);
    }
};

/**
 * `ARAContentTimeRange`.
 */
struct AraTimeRange {
    double start;
    double duration;

    static std::optional<AraTimeRange> from(
        const ARA::ARAContentTimeRange* range) noexcept;
    ARA::ARAContentTimeRange to_ara() const noexcept {
        return {start, duration};
    }

    template <typename S>
    void serialize(S& s) {
        s.value8b(start);
        s.value8b(duration);
    }
};

namespace bitsery {
template <typename S>
void serialize_optional_text(S& s, std::optional<std::string>& text) {
    s.ext(text, ext::InPlaceOptional{},
          [](S& s, std::string& v) { s.text1b(v, ara_limits::max_string); });
}
}  // namespace bitsery

/**
 * A null-terminated string that may be null. `c_str()` gives the pointer to
 * pass on, valid as long as this object.
 */
using AraOptionalString = std::optional<std::string>;

inline AraOptionalString ara_string(const char* str) {
    return str ? AraOptionalString(str) : std::nullopt;
}

inline const char* ara_c_str(const AraOptionalString& str) noexcept {
    return str ? str->c_str() : nullptr;
}

// The `to_ara()` functions below return ARA structs whose pointers point into
// the mirror object, so the mirror has to outlive the struct. `Resolve` turns
// an `AraId` into the reference the receiving side passes on (`void*`).

/**
 * `ARADocumentProperties`.
 */
struct AraDocumentProperties {
    uint8_t fields = 0;
    AraOptionalString name;

    static AraDocumentProperties from(const ARA::ARADocumentProperties* p);
    ARA::ARADocumentProperties to_ara() const noexcept;

    template <typename S>
    void serialize(S& s) {
        s.value1b(fields);
        bitsery::serialize_optional_text(s, name);
    }
};

/**
 * `ARAMusicalContextProperties`.
 */
struct AraMusicalContextProperties {
    uint8_t fields = 0;
    AraOptionalString name;
    int32_t order_index = 0;
    std::optional<AraColor> color;

    static AraMusicalContextProperties from(
        const ARA::ARAMusicalContextProperties* p);
    ARA::ARAMusicalContextProperties to_ara(ARA::ARAColor& color_storage) const;

    template <typename S>
    void serialize(S& s) {
        s.value1b(fields);
        bitsery::serialize_optional_text(s, name);
        s.value4b(order_index);
        s.ext(color, bitsery::ext::InPlaceOptional{});
    }
};

/**
 * `ARARegionSequenceProperties`.
 */
struct AraRegionSequenceProperties {
    uint8_t fields = 0;
    AraOptionalString name;
    int32_t order_index = 0;
    AraId musical_context = 0;
    std::optional<AraColor> color;

    static AraRegionSequenceProperties from(
        const ARA::ARARegionSequenceProperties* p);
    template <typename Resolve>
    ARA::ARARegionSequenceProperties to_ara(ARA::ARAColor& color_storage,
                                            Resolve&& resolve) const;

    template <typename S>
    void serialize(S& s) {
        s.value1b(fields);
        bitsery::serialize_optional_text(s, name);
        s.value4b(order_index);
        s.value8b(musical_context);
        s.ext(color, bitsery::ext::InPlaceOptional{});
    }
};

/**
 * `ARAAudioSourceProperties`. The channel arrangement is copied for the
 * arrangement types a Windows plugin can use: a VST3 `SpeakerArrangement` (8
 * bytes), a CLAP channel map (`channelCount` bytes) and a CLAP
 * `clap_ambisonic_config_t` (8 bytes). The others (Core Audio, AAX) are passed
 * on as undefined.
 */
struct AraAudioSourceProperties {
    uint8_t fields = 0;
    AraOptionalString name;
    AraOptionalString persistent_id;
    int64_t sample_count = 0;
    double sample_rate = 0;
    int32_t channel_count = 0;
    int32_t merits_64_bit_samples = 0;
    int32_t channel_arrangement_data_type = 0;
    std::vector<uint8_t> channel_arrangement;

    static AraAudioSourceProperties from(
        const ARA::ARAAudioSourceProperties* p);
    ARA::ARAAudioSourceProperties to_ara() const noexcept;

    template <typename S>
    void serialize(S& s) {
        s.value1b(fields);
        bitsery::serialize_optional_text(s, name);
        bitsery::serialize_optional_text(s, persistent_id);
        s.value8b(sample_count);
        s.value8b(sample_rate);
        s.value4b(channel_count);
        s.value4b(merits_64_bit_samples);
        s.value4b(channel_arrangement_data_type);
        s.container1b(channel_arrangement, ara_limits::max_channels);
    }
};

/**
 * `ARAAudioModificationProperties`.
 */
struct AraAudioModificationProperties {
    uint8_t fields = 0;
    AraOptionalString name;
    AraOptionalString persistent_id;

    static AraAudioModificationProperties from(
        const ARA::ARAAudioModificationProperties* p);
    ARA::ARAAudioModificationProperties to_ara() const noexcept;

    template <typename S>
    void serialize(S& s) {
        s.value1b(fields);
        bitsery::serialize_optional_text(s, name);
        bitsery::serialize_optional_text(s, persistent_id);
    }
};

/**
 * `ARAPlaybackRegionProperties`.
 */
struct AraPlaybackRegionProperties {
    uint8_t fields = 0;
    int32_t transformation_flags = 0;
    double start_in_modification_time = 0;
    double duration_in_modification_time = 0;
    double start_in_playback_time = 0;
    double duration_in_playback_time = 0;
    AraId musical_context = 0;
    AraId region_sequence = 0;
    AraOptionalString name;
    std::optional<AraColor> color;

    static AraPlaybackRegionProperties from(
        const ARA::ARAPlaybackRegionProperties* p);
    template <typename Resolve>
    ARA::ARAPlaybackRegionProperties to_ara(ARA::ARAColor& color_storage,
                                            Resolve&& resolve) const;

    template <typename S>
    void serialize(S& s) {
        s.value1b(fields);
        s.value4b(transformation_flags);
        s.value8b(start_in_modification_time);
        s.value8b(duration_in_modification_time);
        s.value8b(start_in_playback_time);
        s.value8b(duration_in_playback_time);
        s.value8b(musical_context);
        s.value8b(region_sequence);
        bitsery::serialize_optional_text(s, name);
        s.ext(color, bitsery::ext::InPlaceOptional{});
    }
};

/**
 * A list of persistent IDs that may be null as a whole.
 */
using AraOptionalIdList = std::optional<std::vector<std::string>>;

/**
 * `ARARestoreObjectsFilter`. The current IDs, if present, map the archive IDs
 * one to one, so the rebuilt filter uses one count for both lists.
 */
struct AraRestoreObjectsFilter {
    uint8_t fields = 0;
    int32_t document_data = 0;
    std::vector<std::string> audio_source_archive_ids;
    AraOptionalIdList audio_source_current_ids;
    std::vector<std::string> audio_modification_archive_ids;
    AraOptionalIdList audio_modification_current_ids;

    static AraRestoreObjectsFilter from(
        const ARA::ARARestoreObjectsFilter* p);

    template <typename S>
    void serialize(S& s) {
        s.value1b(fields);
        s.value4b(document_data);
        const auto text = [](S& s, std::string& v) {
            s.text1b(v, ara_limits::max_string);
        };
        const auto list = [&](S& s, std::vector<std::string>& v) {
            s.container(v, ara_limits::max_ids, text);
        };
        list(s, audio_source_archive_ids);
        s.ext(audio_source_current_ids, bitsery::ext::InPlaceOptional{}, list);
        list(s, audio_modification_archive_ids);
        s.ext(audio_modification_current_ids, bitsery::ext::InPlaceOptional{},
              list);
    }
};

/**
 * The rebuilt `ARARestoreObjectsFilter` and the arrays it points to.
 */
struct AraRestoreObjectsFilterStorage {
    explicit AraRestoreObjectsFilterStorage(
        const AraRestoreObjectsFilter& filter);
    AraRestoreObjectsFilterStorage(const AraRestoreObjectsFilterStorage&) =
        delete;

    ARA::ARARestoreObjectsFilter filter;

   private:
    std::vector<ARA::ARAPersistentID> source_archive_ids_;
    std::vector<ARA::ARAPersistentID> source_current_ids_;
    std::vector<ARA::ARAPersistentID> modification_archive_ids_;
    std::vector<ARA::ARAPersistentID> modification_current_ids_;
};

/**
 * `ARAStoreObjectsFilter`.
 */
struct AraStoreObjectsFilter {
    uint8_t fields = 0;
    int32_t document_data = 0;
    std::vector<AraId> audio_sources;
    std::vector<AraId> audio_modifications;

    static AraStoreObjectsFilter from(const ARA::ARAStoreObjectsFilter* p);

    template <typename S>
    void serialize(S& s) {
        s.value1b(fields);
        s.value4b(document_data);
        s.container8b(audio_sources, ara_limits::max_ids);
        s.container8b(audio_modifications, ara_limits::max_ids);
    }
};

/**
 * `ARAViewSelection`.
 */
struct AraViewSelection {
    uint8_t fields = 0;
    std::vector<AraId> playback_regions;
    std::vector<AraId> region_sequences;
    std::optional<AraTimeRange> time_range;

    static AraViewSelection from(const ARA::ARAViewSelection* p);

    template <typename S>
    void serialize(S& s) {
        s.value1b(fields);
        s.container8b(playback_regions, ara_limits::max_ids);
        s.container8b(region_sequences, ara_limits::max_ids);
        s.ext(time_range, bitsery::ext::InPlaceOptional{});
    }
};

/**
 * `ARAProcessingAlgorithmProperties`.
 */
struct AraProcessingAlgorithmProperties {
    uint8_t fields = 0;
    AraOptionalString persistent_id;
    AraOptionalString name;

    static AraProcessingAlgorithmProperties from(
        const ARA::ARAProcessingAlgorithmProperties* p);
    ARA::ARAProcessingAlgorithmProperties to_ara() const noexcept;

    template <typename S>
    void serialize(S& s) {
        s.value1b(fields);
        bitsery::serialize_optional_text(s, persistent_id);
        bitsery::serialize_optional_text(s, name);
    }
};

/**
 * The data members of the plugin's `ARAFactory`. The function members are the
 * bridge's own on the native side.
 */
struct AraFactoryInfo {
    /**
     * The Wine side's id for the plugin's `ARAFactory`.
     */
    AraId factory = 0;
    uint8_t fields = 0;
    int32_t lowest_api_generation = 0;
    int32_t highest_api_generation = 0;
    AraOptionalString factory_id;
    AraOptionalString plugin_name;
    AraOptionalString manufacturer_name;
    AraOptionalString information_url;
    AraOptionalString version;
    AraOptionalString document_archive_id;
    std::vector<std::string> compatible_document_archive_ids;
    std::vector<int32_t> analyzeable_content_types;
    int32_t supported_playback_transformation_flags = 0;
    int32_t supports_storing_audio_file_chunks = 0;

    static AraFactoryInfo from(AraId factory, const ARA::ARAFactory* p);

    template <typename S>
    void serialize(S& s) {
        s.value8b(factory);
        s.value1b(fields);
        s.value4b(lowest_api_generation);
        s.value4b(highest_api_generation);
        bitsery::serialize_optional_text(s, factory_id);
        bitsery::serialize_optional_text(s, plugin_name);
        bitsery::serialize_optional_text(s, manufacturer_name);
        bitsery::serialize_optional_text(s, information_url);
        bitsery::serialize_optional_text(s, version);
        bitsery::serialize_optional_text(s, document_archive_id);
        s.container(compatible_document_archive_ids, ara_limits::max_ids,
                    [](S& s, std::string& v) {
                        s.text1b(v, ara_limits::max_string);
                    });
        s.container4b(analyzeable_content_types,
                      ara_limits::max_content_types);
        s.value4b(supported_playback_transformation_flags);
        s.value4b(supports_storing_audio_file_chunks);
    }
};

/**
 * The end offsets of `ARAFactory`'s members, for `AraFactoryInfo::fields`.
 */
const std::array<size_t, 18>& ara_factory_ends() noexcept;

/**
 * Which of the DAW's controller interfaces exist, and how many function slots
 * each has, for `ARADocumentControllerHostInstance`. 0 means the DAW doesn't
 * provide that interface.
 */
struct AraHostInterfaces {
    uint8_t audio_access = 0;
    uint8_t archiving = 0;
    uint8_t content_access = 0;
    uint8_t model_update = 0;
    uint8_t playback = 0;

    static AraHostInterfaces from(
        const ARA::ARADocumentControllerHostInstance* p) noexcept;

    template <typename S>
    void serialize(S& s) {
        s.value1b(audio_access);
        s.value1b(archiving);
        s.value1b(content_access);
        s.value1b(model_update);
        s.value1b(playback);
    }
};

/**
 * How many function slots each of the interfaces in the plugin's
 * `ARAPlugInExtensionInstance` has. 0 means the plugin returned null for it.
 */
struct AraExtensionInterfaces {
    uint8_t extension = 0;
    uint8_t playback_renderer = 0;
    uint8_t editor_renderer = 0;
    uint8_t editor_view = 0;

    static AraExtensionInterfaces from(
        const ARA::ARAPlugInExtensionInstance* p) noexcept;

    template <typename S>
    void serialize(S& s) {
        s.value1b(extension);
        s.value1b(playback_renderer);
        s.value1b(editor_renderer);
        s.value1b(editor_view);
    }
};

// Content events. ARA defines the layout of each event by its content type,
// and these are the types the API defines a struct for. Readers for other
// content types are reported as unavailable instead of guessing a layout.

struct AraNote {
    float frequency;
    int32_t pitch_number;
    float volume;
    double start_position;
    double attack_duration;
    double note_duration;
    double signal_duration;

    template <typename S>
    void serialize(S& s) {
        s.value4b(frequency);
        s.value4b(pitch_number);
        s.value4b(volume);
        s.value8b(start_position);
        s.value8b(attack_duration);
        s.value8b(note_duration);
        s.value8b(signal_duration);
    }
};

struct AraTempoEntry {
    double time_position;
    double quarter_position;

    template <typename S>
    void serialize(S& s) {
        s.value8b(time_position);
        s.value8b(quarter_position);
    }
};

struct AraBarSignature {
    int32_t numerator;
    int32_t denominator;
    double position;

    template <typename S>
    void serialize(S& s) {
        s.value4b(numerator);
        s.value4b(denominator);
        s.value8b(position);
    }
};

struct AraTuning {
    float concert_pitch_frequency;
    int32_t root;
    std::array<float, 12> tunings;
    AraOptionalString name;

    template <typename S>
    void serialize(S& s) {
        s.value4b(concert_pitch_frequency);
        s.value4b(root);
        s.container4b(tunings);
        bitsery::serialize_optional_text(s, name);
    }
};

struct AraKeySignature {
    int32_t root;
    std::array<uint8_t, 12> intervals;
    AraOptionalString name;
    double position;

    template <typename S>
    void serialize(S& s) {
        s.value4b(root);
        s.container1b(intervals);
        bitsery::serialize_optional_text(s, name);
        s.value8b(position);
    }
};

struct AraChord {
    int32_t root;
    int32_t bass;
    std::array<uint8_t, 12> intervals;
    AraOptionalString name;
    double position;

    template <typename S>
    void serialize(S& s) {
        s.value4b(root);
        s.value4b(bass);
        s.container1b(intervals);
        bitsery::serialize_optional_text(s, name);
        s.value8b(position);
    }
};

/**
 * A list of content events of one type, wrapped so bitsery can serialize it
 * as a variant alternative.
 */
template <typename T>
struct AraEventList {
    std::vector<T> events;

    template <typename S>
    void serialize(S& s) {
        s.container(events, ara_limits::max_events);
    }
};

/**
 * All events of a content reader. The bridge reads a reader's events in one go
 * when it's created: the API doesn't allow model changes while a reader
 * exists, and this saves a round trip per event.
 */
using AraContentEvents = std::variant<AraEventList<AraNote>,
                                      AraEventList<AraTempoEntry>,
                                      AraEventList<AraBarSignature>,
                                      AraEventList<AraTuning>,
                                      AraEventList<AraKeySignature>,
                                      AraEventList<AraChord>>;

/**
 * Whether the bridge can carry content of this type.
 */
bool ara_content_type_supported(ARA::ARAContentType type) noexcept;

/**
 * Read all `count` events of a content reader of type `type`, with
 * `get_event(index)` returning the event's data. Returns nothing for a content
 * type the bridge doesn't support or a null event.
 */
template <typename F>
std::optional<AraContentEvents> ara_read_content_events(ARA::ARAContentType type,
                                                        int32_t count,
                                                        F&& get_event);

/**
 * A content reader's events on the side that hands them out, together with
 * the ARA structs `getContentReaderDataForEvent()` returns pointers to. Those
 * pointers stay valid as long as this object.
 */
class AraContentEventCache {
   public:
    explicit AraContentEventCache(AraContentEvents events);
    AraContentEventCache(const AraContentEventCache&) = delete;
    AraContentEventCache& operator=(const AraContentEventCache&) = delete;

    int32_t count() const noexcept;
    /**
     * The event at `index`, or a null pointer if it's out of range.
     */
    const void* get(int32_t index) const noexcept;

   private:
    AraContentEvents events_;
    std::variant<std::vector<ARA::ARAContentNote>,
                 std::vector<ARA::ARAContentTempoEntry>,
                 std::vector<ARA::ARAContentBarSignature>,
                 std::vector<ARA::ARAContentTuning>,
                 std::vector<ARA::ARAContentKeySignature>,
                 std::vector<ARA::ARAContentChord>>
        converted_;
};

/**
 * Which object a content query is about.
 */
enum class AraContentTarget : uint8_t {
    musical_context,
    audio_source,
    audio_modification,
    playback_region,
};

/**
 * The response to creating a content reader: its events, or nothing if the
 * reader couldn't be created.
 */
struct AraContentReaderResponse {
    std::optional<AraContentEvents> events;

    template <typename S>
    void serialize(S& s) {
        s.ext(events, bitsery::ext::InPlaceOptional{},
              [](S& s, AraContentEvents& v) {
                  s.ext(v, bitsery::ext::InPlaceVariant{});
              });
    }
};

/**
 * Sent over the VST3 control socket the first time the DAW uses ARA. By then
 * the native side has created the ARA sockets, and the Wine side connects to
 * them before it replies. The reply says whether the Wine side can host ARA
 * plugins at all: the 32-bit hosts can't.
 */
struct SetUpAra {
    using Response = PrimitiveResponse<bool>;

    template <typename S>
    void serialize(S&) {}
};

// Messages from the DAW to the plugin, sent by the native side over the ARA
// control socket. Every message about a document controller carries `dc`, the
// controller's id.

/**
 * The messages from the DAW to the plugin. These are nested in a struct rather than a
 * namespace so the `serialize()` overloads for the request variants below are
 * found through argument-dependent lookup.
 */
struct AraControl {

/**
 * Create the plugin's `ARA::IMainFactory` object for class `cid`. The native
 * side mints `object`.
 */
struct CreateMainFactory {
    struct Response {
        std::optional<AraFactoryInfo> factory;

        template <typename S>
        void serialize(S& s) {
            s.ext(factory, bitsery::ext::InPlaceOptional{});
        }
    };

    AraId object;
    NativeUID cid;

    template <typename S>
    void serialize(S& s) {
        s.value8b(object);
        s.object(cid);
    }
};

/**
 * Release an `ARA::IMainFactory` object.
 */
struct DestroyMainFactory {
    using Response = Ack;

    AraId object;

    template <typename S>
    void serialize(S& s) {
        s.value8b(object);
    }
};

/**
 * `IPlugInEntryPoint::getFactory()` on VST3 object `instance_id`.
 */
struct GetEntryPointFactory {
    using Response = CreateMainFactory::Response;

    native_size_t instance_id;

    template <typename S>
    void serialize(S& s) {
        s.value8b(instance_id);
    }
};

/**
 * `ARAFactory::initializeARAWithConfiguration()`.
 */
struct InitializeAra {
    using Response = Ack;

    AraId factory;
    int32_t desired_api_generation;

    template <typename S>
    void serialize(S& s) {
        s.value8b(factory);
        s.value4b(desired_api_generation);
    }
};

/**
 * `ARAFactory::uninitializeARA()`.
 */
struct UninitializeAra {
    using Response = Ack;

    AraId factory;

    template <typename S>
    void serialize(S& s) {
        s.value8b(factory);
    }
};

/**
 * `ARAFactory::createDocumentControllerWithDocument()`. The native side mints
 * `dc`, which is also the host ref of all of the DAW's controllers.
 */
struct CreateDocumentController {
    struct Response {
        /**
         * The number of function slots in the plugin's
         * `ARADocumentControllerInterface`, or 0 if it returned no document
         * controller.
         */
        uint8_t functions;

        template <typename S>
        void serialize(S& s) {
            s.value1b(functions);
        }
    };

    AraId factory;
    AraId dc;
    AraHostInterfaces host;
    AraDocumentProperties properties;

    template <typename S>
    void serialize(S& s) {
        s.value8b(factory);
        s.value8b(dc);
        s.object(host);
        s.object(properties);
    }
};

/**
 * `IPlugInEntryPoint(2)::bindToDocumentController(WithRoles)()` on VST3
 * object `instance_id`. The native side mints `extension`, which is also the
 * ref of the playback renderer, editor renderer and editor view.
 */
struct Bind {
    struct Response {
        /**
         * Nothing if the plugin returned no extension instance.
         */
        std::optional<AraExtensionInterfaces> interfaces;

        template <typename S>
        void serialize(S& s) {
            s.ext(interfaces, bitsery::ext::InPlaceOptional{});
        }
    };

    native_size_t instance_id;
    AraId dc;
    AraId extension;
    bool with_roles;
    int32_t known_roles;
    int32_t assigned_roles;

    template <typename S>
    void serialize(S& s) {
        s.value8b(instance_id);
        s.value8b(dc);
        s.value8b(extension);
        s.value1b(with_roles);
        s.value4b(known_roles);
        s.value4b(assigned_roles);
    }
};

/**
 * A document controller call that takes no arguments besides the controller.
 */
struct DocumentCall {
    using Response = Ack;

    enum class Op : uint8_t {
        destroy,
        begin_editing,
        end_editing,
        notify_model_updates,
    };

    AraId dc;
    Op op;

    template <typename S>
    void serialize(S& s) {
        s.value8b(dc);
        s.value1b(op);
    }
};

/**
 * The deprecated archive calls: `beginRestoringDocumentFromArchive()`,
 * `endRestoringDocumentFromArchive()` and `storeDocumentToArchive()`.
 * `archive` is the native side's id for the DAW's archive reader or writer.
 */
struct LegacyArchiveCall {
    using Response = PrimitiveResponse<int32_t>;

    enum class Op : uint8_t {
        begin_restoring,
        end_restoring,
        store,
    };

    AraId dc;
    Op op;
    AraId archive;

    template <typename S>
    void serialize(S& s) {
        s.value8b(dc);
        s.value1b(op);
        s.value8b(archive);
    }
};

struct UpdateDocumentProperties {
    using Response = Ack;

    AraId dc;
    AraDocumentProperties properties;

    template <typename S>
    void serialize(S& s) {
        s.value8b(dc);
        s.object(properties);
    }
};

/**
 * Creating or updating the properties of a model object. `parent` is the
 * audio source for a new audio modification, the audio modification to clone
 * or to create a playback region for, and otherwise 0. For a create the
 * response is whether the plugin returned an object.
 */
struct CreateObject {
    using Response = PrimitiveResponse<bool>;

    enum class Kind : uint8_t {
        musical_context,
        region_sequence,
        audio_source,
        audio_modification,
        cloned_audio_modification,
        playback_region,
    };
    using Properties = std::variant<AraMusicalContextProperties,
                                    AraRegionSequenceProperties,
                                    AraAudioSourceProperties,
                                    AraAudioModificationProperties,
                                    AraPlaybackRegionProperties>;

    AraId dc;
    Kind kind;
    AraId object;
    AraId parent;
    Properties properties;

    template <typename S>
    void serialize(S& s) {
        s.value8b(dc);
        s.value1b(kind);
        s.value8b(object);
        s.value8b(parent);
        s.ext(properties, bitsery::ext::InPlaceVariant{});
    }
};

struct UpdateObjectProperties {
    using Response = Ack;

    AraId dc;
    AraId object;
    CreateObject::Properties properties;

    template <typename S>
    void serialize(S& s) {
        s.value8b(dc);
        s.value8b(object);
        s.ext(properties, bitsery::ext::InPlaceVariant{});
    }
};

/**
 * `updateMusicalContextContent()` and `updateAudioSourceContent()`.
 */
struct UpdateObjectContent {
    using Response = Ack;

    AraId dc;
    AraContentTarget target;
    AraId object;
    std::optional<AraTimeRange> range;
    int32_t flags;

    template <typename S>
    void serialize(S& s) {
        s.value8b(dc);
        s.value1b(target);
        s.value8b(object);
        s.ext(range, bitsery::ext::InPlaceOptional{});
        s.value4b(flags);
    }
};

/**
 * Model object calls with an object and a flag:
 * `enableAudioSourceSamplesAccess()` and the
 * `deactivate...ForUndoHistory()` calls.
 */
struct ObjectFlagCall {
    using Response = Ack;

    enum class Op : uint8_t {
        enable_audio_source_samples_access,
        deactivate_audio_source_for_undo_history,
        deactivate_audio_modification_for_undo_history,
    };

    AraId dc;
    Op op;
    AraId object;
    int32_t flag;

    template <typename S>
    void serialize(S& s) {
        s.value8b(dc);
        s.value1b(op);
        s.value8b(object);
        s.value4b(flag);
    }
};

/**
 * Destroying a model object.
 */
struct DestroyObject {
    using Response = Ack;

    AraId dc;
    CreateObject::Kind kind;
    AraId object;

    template <typename S>
    void serialize(S& s) {
        s.value8b(dc);
        s.value1b(kind);
        s.value8b(object);
    }
};

/**
 * The content queries that return an `ARABool` or an `ARAContentGrade`:
 * `is...ContentAvailable()`, `isAudioSourceContentAnalysisIncomplete()` and
 * `get...ContentGrade()`.
 */
struct ContentQuery {
    using Response = PrimitiveResponse<int32_t>;

    enum class Op : uint8_t {
        is_available,
        is_analysis_incomplete,
        get_grade,
    };

    AraId dc;
    Op op;
    AraContentTarget target;
    AraId object;
    int32_t content_type;

    template <typename S>
    void serialize(S& s) {
        s.value8b(dc);
        s.value1b(op);
        s.value1b(target);
        s.value8b(object);
        s.value4b(content_type);
    }
};

/**
 * `create...ContentReader()`. The Wine side reads all events and destroys the
 * plugin's reader again.
 */
struct CreateContentReader {
    using Response = AraContentReaderResponse;

    AraId dc;
    AraContentTarget target;
    AraId object;
    int32_t content_type;
    std::optional<AraTimeRange> range;

    template <typename S>
    void serialize(S& s) {
        s.value8b(dc);
        s.value1b(target);
        s.value8b(object);
        s.value4b(content_type);
        s.ext(range, bitsery::ext::InPlaceOptional{});
    }
};

struct RequestAudioSourceContentAnalysis {
    using Response = Ack;

    AraId dc;
    AraId audio_source;
    std::vector<int32_t> content_types;

    template <typename S>
    void serialize(S& s) {
        s.value8b(dc);
        s.value8b(audio_source);
        s.container4b(content_types, ara_limits::max_content_types);
    }
};

/**
 * `getPlaybackRegionHeadAndTailTime()`. The DAW may call this from its audio
 * threads, so the Wine side answers it without going through its GUI thread.
 */
struct GetPlaybackRegionHeadAndTailTime {
    struct Response {
        double head_time;
        double tail_time;

        template <typename S>
        void serialize(S& s) {
            s.value8b(head_time);
            s.value8b(tail_time);
        }
    };

    AraId dc;
    AraId playback_region;

    template <typename S>
    void serialize(S& s) {
        s.value8b(dc);
        s.value8b(playback_region);
    }
};

struct RestoreObjectsFromArchive {
    using Response = PrimitiveResponse<int32_t>;

    AraId dc;
    AraId archive_reader;
    std::optional<AraRestoreObjectsFilter> filter;

    template <typename S>
    void serialize(S& s) {
        s.value8b(dc);
        s.value8b(archive_reader);
        s.ext(filter, bitsery::ext::InPlaceOptional{});
    }
};

struct StoreObjectsToArchive {
    using Response = PrimitiveResponse<int32_t>;

    AraId dc;
    AraId archive_writer;
    std::optional<AraStoreObjectsFilter> filter;

    template <typename S>
    void serialize(S& s) {
        s.value8b(dc);
        s.value8b(archive_writer);
        s.ext(filter, bitsery::ext::InPlaceOptional{});
    }
};

/**
 * `getProcessingAlgorithmsCount()` and
 * `getProcessingAlgorithmForAudioSource()`.
 */
struct ProcessingAlgorithmQuery {
    using Response = PrimitiveResponse<int32_t>;

    AraId dc;
    /**
     * 0 for the count, otherwise the audio source.
     */
    AraId audio_source;

    template <typename S>
    void serialize(S& s) {
        s.value8b(dc);
        s.value8b(audio_source);
    }
};

struct GetProcessingAlgorithmProperties {
    struct Response {
        std::optional<AraProcessingAlgorithmProperties> properties;

        template <typename S>
        void serialize(S& s) {
            s.ext(properties, bitsery::ext::InPlaceOptional{});
        }
    };

    AraId dc;
    int32_t algorithm_index;

    template <typename S>
    void serialize(S& s) {
        s.value8b(dc);
        s.value4b(algorithm_index);
    }
};

struct RequestProcessingAlgorithmForAudioSource {
    using Response = Ack;

    AraId dc;
    AraId audio_source;
    int32_t algorithm_index;

    template <typename S>
    void serialize(S& s) {
        s.value8b(dc);
        s.value8b(audio_source);
        s.value4b(algorithm_index);
    }
};

struct IsLicensedForCapabilities {
    using Response = PrimitiveResponse<int32_t>;

    AraId dc;
    int32_t run_modal_activation_dialog_if_needed;
    std::vector<int32_t> content_types;
    int32_t transformation_flags;

    template <typename S>
    void serialize(S& s) {
        s.value8b(dc);
        s.value4b(run_modal_activation_dialog_if_needed);
        s.container4b(content_types, ara_limits::max_content_types);
        s.value4b(transformation_flags);
    }
};

struct StoreAudioSourceToAudioFileChunk {
    struct Response {
        int32_t result;
        AraOptionalString document_archive_id;
        int32_t open_automatically;

        template <typename S>
        void serialize(S& s) {
            s.value4b(result);
            bitsery::serialize_optional_text(s, document_archive_id);
            s.value4b(open_automatically);
        }
    };

    AraId dc;
    AraId archive_writer;
    AraId audio_source;

    template <typename S>
    void serialize(S& s) {
        s.value8b(dc);
        s.value8b(archive_writer);
        s.value8b(audio_source);
    }
};

struct IsAudioModificationPreservingAudioSourceSignal {
    using Response = PrimitiveResponse<int32_t>;

    AraId dc;
    AraId audio_modification;

    template <typename S>
    void serialize(S& s) {
        s.value8b(dc);
        s.value8b(audio_modification);
    }
};

/**
 * The playback renderer, editor renderer and plugin extension calls, which all
 * take a playback region or a region sequence.
 */
struct ExtensionCall {
    using Response = Ack;

    enum class Op : uint8_t {
        playback_renderer_add_playback_region,
        playback_renderer_remove_playback_region,
        editor_renderer_add_playback_region,
        editor_renderer_remove_playback_region,
        editor_renderer_add_region_sequence,
        editor_renderer_remove_region_sequence,
        extension_set_playback_region,
        extension_remove_playback_region,
    };

    AraId extension;
    Op op;
    AraId object;

    template <typename S>
    void serialize(S& s) {
        s.value8b(extension);
        s.value1b(op);
        s.value8b(object);
    }
};

struct EditorViewNotifySelection {
    using Response = Ack;

    AraId extension;
    std::optional<AraViewSelection> selection;

    template <typename S>
    void serialize(S& s) {
        s.value8b(extension);
        s.ext(selection, bitsery::ext::InPlaceOptional{});
    }
};

struct EditorViewNotifyHideRegionSequences {
    using Response = Ack;

    AraId extension;
    std::vector<AraId> region_sequences;

    template <typename S>
    void serialize(S& s) {
        s.value8b(extension);
        s.container8b(region_sequences, ara_limits::max_ids);
    }
};

};

/**
 * The messages the native side sends to the Wine side over the ARA control
 * socket.
 */
using AraControlRequest =
    std::variant<AraControl::CreateMainFactory,
                 AraControl::DestroyMainFactory,
                 AraControl::GetEntryPointFactory,
                 AraControl::InitializeAra,
                 AraControl::UninitializeAra,
                 AraControl::CreateDocumentController,
                 AraControl::Bind,
                 AraControl::DocumentCall,
                 AraControl::LegacyArchiveCall,
                 AraControl::UpdateDocumentProperties,
                 AraControl::CreateObject,
                 AraControl::UpdateObjectProperties,
                 AraControl::UpdateObjectContent,
                 AraControl::ObjectFlagCall,
                 AraControl::DestroyObject,
                 AraControl::ContentQuery,
                 AraControl::CreateContentReader,
                 AraControl::RequestAudioSourceContentAnalysis,
                 AraControl::GetPlaybackRegionHeadAndTailTime,
                 AraControl::RestoreObjectsFromArchive,
                 AraControl::StoreObjectsToArchive,
                 AraControl::ProcessingAlgorithmQuery,
                 AraControl::GetProcessingAlgorithmProperties,
                 AraControl::RequestProcessingAlgorithmForAudioSource,
                 AraControl::IsLicensedForCapabilities,
                 AraControl::StoreAudioSourceToAudioFileChunk,
                 AraControl::IsAudioModificationPreservingAudioSourceSignal,
                 AraControl::ExtensionCall,
                 AraControl::EditorViewNotifySelection,
                 AraControl::EditorViewNotifyHideRegionSequences>;

template <typename S>
void serialize(S& s, AraControlRequest& payload) {
    s.ext(payload, bitsery::ext::InPlaceVariant{});
}

// Messages from the plugin to the DAW, sent by the Wine side over the ARA
// callback socket. `dc` is the document controller whose DAW controllers the
// plugin called.

/**
 * The messages from the plugin to the DAW. These are nested in a struct rather than a
 * namespace so the `serialize()` overloads for the request variants below are
 * found through argument-dependent lookup.
 */
struct AraCallback {

/**
 * `createAudioReaderForSource()`.
 */
struct CreateAudioReader {
    struct Response {
        /**
         * 0 if the DAW returned no reader.
         */
        AraId reader;
        /**
         * The audio source's channel count, which is the number of buffers
         * `readAudioSamples()` fills.
         */
        int32_t channel_count;

        template <typename S>
        void serialize(S& s) {
            s.value8b(reader);
            s.value4b(channel_count);
        }
    };

    AraId dc;
    AraId audio_source;
    int32_t use_64_bit_samples;

    template <typename S>
    void serialize(S& s) {
        s.value8b(dc);
        s.value8b(audio_source);
        s.value4b(use_64_bit_samples);
    }
};

/**
 * `readAudioSamples()` for at most `ara_limits::reader_bytes` bytes over all
 * channels. The plugin may call this from any non-realtime thread.
 */
struct ReadAudioSamples {
    struct Response {
        int32_t result;
        /**
         * The samples, channel after channel, as floats or doubles depending
         * on how the reader was created. Empty if the read failed.
         */
        std::vector<uint8_t> samples;

        template <typename S>
        void serialize(S& s) {
            s.value4b(result);
            s.container1b(samples, ara_limits::reader_bytes);
        }
    };

    AraId dc;
    AraId reader;
    int64_t sample_position;
    int64_t samples_per_channel;

    template <typename S>
    void serialize(S& s) {
        s.value8b(dc);
        s.value8b(reader);
        s.value8b(sample_position);
        s.value8b(samples_per_channel);
    }
};

struct DestroyAudioReader {
    using Response = Ack;

    AraId dc;
    AraId reader;

    template <typename S>
    void serialize(S& s) {
        s.value8b(dc);
        s.value8b(reader);
    }
};

struct GetArchiveSize {
    using Response = PrimitiveResponse<uint64_t>;

    AraId dc;
    AraId archive_reader;

    template <typename S>
    void serialize(S& s) {
        s.value8b(dc);
        s.value8b(archive_reader);
    }
};

/**
 * `readBytesFromArchive()` for at most `ara_limits::archive_chunk` bytes.
 */
struct ReadBytesFromArchive {
    struct Response {
        int32_t result;
        std::vector<uint8_t> bytes;

        template <typename S>
        void serialize(S& s) {
            s.value4b(result);
            s.container1b(bytes, ara_limits::archive_chunk);
        }
    };

    AraId dc;
    AraId archive_reader;
    uint64_t position;
    uint64_t length;

    template <typename S>
    void serialize(S& s) {
        s.value8b(dc);
        s.value8b(archive_reader);
        s.value8b(position);
        s.value8b(length);
    }
};

/**
 * `writeBytesToArchive()` for at most `ara_limits::archive_chunk` bytes.
 */
struct WriteBytesToArchive {
    using Response = PrimitiveResponse<int32_t>;

    AraId dc;
    AraId archive_writer;
    uint64_t position;
    std::vector<uint8_t> bytes;

    template <typename S>
    void serialize(S& s) {
        s.value8b(dc);
        s.value8b(archive_writer);
        s.value8b(position);
        s.container1b(bytes, ara_limits::archive_chunk);
    }
};

/**
 * `notifyDocumentArchivingProgress()` and
 * `notifyDocumentUnarchivingProgress()`.
 */
struct NotifyArchivingProgress {
    using Response = Ack;

    AraId dc;
    bool unarchiving;
    float value;

    template <typename S>
    void serialize(S& s) {
        s.value8b(dc);
        s.value1b(unarchiving);
        s.value4b(value);
    }
};

struct GetDocumentArchiveId {
    struct Response {
        AraOptionalString archive_id;

        template <typename S>
        void serialize(S& s) {
            bitsery::serialize_optional_text(s, archive_id);
        }
    };

    AraId dc;
    AraId archive_reader;

    template <typename S>
    void serialize(S& s) {
        s.value8b(dc);
        s.value8b(archive_reader);
    }
};

/**
 * The DAW's content queries: `is...ContentAvailable()` and
 * `get...ContentGrade()` for musical contexts and audio sources.
 */
struct ContentQuery {
    using Response = PrimitiveResponse<int32_t>;

    AraId dc;
    bool get_grade;
    AraContentTarget target;
    AraId object;
    int32_t content_type;

    template <typename S>
    void serialize(S& s) {
        s.value8b(dc);
        s.value1b(get_grade);
        s.value1b(target);
        s.value8b(object);
        s.value4b(content_type);
    }
};

/**
 * The DAW's `create...ContentReader()`. The native side reads all events and
 * destroys the DAW's reader again.
 */
struct CreateContentReader {
    using Response = AraContentReaderResponse;

    AraId dc;
    AraContentTarget target;
    AraId object;
    int32_t content_type;
    std::optional<AraTimeRange> range;

    template <typename S>
    void serialize(S& s) {
        s.value8b(dc);
        s.value1b(target);
        s.value8b(object);
        s.value4b(content_type);
        s.ext(range, bitsery::ext::InPlaceOptional{});
    }
};

struct NotifyAudioSourceAnalysisProgress {
    using Response = Ack;

    AraId dc;
    AraId audio_source;
    int32_t state;
    float value;

    template <typename S>
    void serialize(S& s) {
        s.value8b(dc);
        s.value8b(audio_source);
        s.value4b(state);
        s.value4b(value);
    }
};

/**
 * `notify...ContentChanged()` for audio sources, audio modifications and
 * playback regions.
 */
struct NotifyContentChanged {
    using Response = Ack;

    AraId dc;
    AraContentTarget target;
    AraId object;
    std::optional<AraTimeRange> range;
    int32_t flags;

    template <typename S>
    void serialize(S& s) {
        s.value8b(dc);
        s.value1b(target);
        s.value8b(object);
        s.ext(range, bitsery::ext::InPlaceOptional{});
        s.value4b(flags);
    }
};

struct NotifyDocumentDataChanged {
    using Response = Ack;

    AraId dc;

    template <typename S>
    void serialize(S& s) {
        s.value8b(dc);
    }
};

/**
 * The playback controller's requests.
 */
struct PlaybackRequest {
    using Response = Ack;

    enum class Op : uint8_t {
        start,
        stop,
        set_position,
        set_cycle_range,
        enable_cycle,
    };

    AraId dc;
    Op op;
    double time;
    double duration;
    int32_t enable;

    template <typename S>
    void serialize(S& s) {
        s.value8b(dc);
        s.value1b(op);
        s.value8b(time);
        s.value8b(duration);
        s.value4b(enable);
    }
};

};

/**
 * The messages the Wine side sends to the native side over the ARA callback
 * socket.
 */
using AraCallbackRequest =
    std::variant<AraCallback::CreateAudioReader,
                 AraCallback::ReadAudioSamples,
                 AraCallback::DestroyAudioReader,
                 AraCallback::GetArchiveSize,
                 AraCallback::ReadBytesFromArchive,
                 AraCallback::WriteBytesToArchive,
                 AraCallback::NotifyArchivingProgress,
                 AraCallback::GetDocumentArchiveId,
                 AraCallback::ContentQuery,
                 AraCallback::CreateContentReader,
                 AraCallback::NotifyAudioSourceAnalysisProgress,
                 AraCallback::NotifyContentChanged,
                 AraCallback::NotifyDocumentDataChanged,
                 AraCallback::PlaybackRequest>;

template <typename S>
void serialize(S& s, AraCallbackRequest& payload) {
    s.ext(payload, bitsery::ext::InPlaceVariant{});
}

// Template definitions

template <typename Resolve>
ARA::ARARegionSequenceProperties AraRegionSequenceProperties::to_ara(
    ARA::ARAColor& color_storage,
    Resolve&& resolve) const {
    static constexpr std::array<size_t, 5> ends{
        VSTBRIDGE_ARA_END(ARARegionSequenceProperties, structSize),
        VSTBRIDGE_ARA_END(ARARegionSequenceProperties, name),
        VSTBRIDGE_ARA_END(ARARegionSequenceProperties, orderIndex),
        VSTBRIDGE_ARA_END(ARARegionSequenceProperties, musicalContextRef),
        VSTBRIDGE_ARA_END(ARARegionSequenceProperties, color)};

    ARA::ARARegionSequenceProperties p{};
    p.structSize = ara_size_for(fields, ends);
    p.name = ara_c_str(name);
    p.orderIndex = order_index;
    p.musicalContextRef =
        static_cast<ARA::ARAMusicalContextRef>(resolve(musical_context));
    if (color) {
        color_storage = color->to_ara();
        p.color = &color_storage;
    }

    return p;
}

template <typename Resolve>
ARA::ARAPlaybackRegionProperties AraPlaybackRegionProperties::to_ara(
    ARA::ARAColor& color_storage,
    Resolve&& resolve) const {
    static constexpr std::array<size_t, 10> ends{
        VSTBRIDGE_ARA_END(ARAPlaybackRegionProperties, structSize),
        VSTBRIDGE_ARA_END(ARAPlaybackRegionProperties, transformationFlags),
        VSTBRIDGE_ARA_END(ARAPlaybackRegionProperties,
                          startInModificationTime),
        VSTBRIDGE_ARA_END(ARAPlaybackRegionProperties,
                          durationInModificationTime),
        VSTBRIDGE_ARA_END(ARAPlaybackRegionProperties, startInPlaybackTime),
        VSTBRIDGE_ARA_END(ARAPlaybackRegionProperties, durationInPlaybackTime),
        VSTBRIDGE_ARA_END(ARAPlaybackRegionProperties, musicalContextRef),
        VSTBRIDGE_ARA_END(ARAPlaybackRegionProperties, regionSequenceRef),
        VSTBRIDGE_ARA_END(ARAPlaybackRegionProperties, name),
        VSTBRIDGE_ARA_END(ARAPlaybackRegionProperties, color)};

    ARA::ARAPlaybackRegionProperties p{};
    p.structSize = ara_size_for(fields, ends);
    p.transformationFlags = transformation_flags;
    p.startInModificationTime = start_in_modification_time;
    p.durationInModificationTime = duration_in_modification_time;
    p.startInPlaybackTime = start_in_playback_time;
    p.durationInPlaybackTime = duration_in_playback_time;
    p.musicalContextRef =
        static_cast<ARA::ARAMusicalContextRef>(resolve(musical_context));
    p.regionSequenceRef =
        static_cast<ARA::ARARegionSequenceRef>(resolve(region_sequence));
    p.name = ara_c_str(name);
    if (color) {
        color_storage = color->to_ara();
        p.color = &color_storage;
    }

    return p;
}

template <typename F>
std::optional<AraContentEvents> ara_read_content_events(ARA::ARAContentType type,
                                                        int32_t count,
                                                        F&& get_event) {
    if (count < 0 || static_cast<size_t>(count) > ara_limits::max_events) {
        return std::nullopt;
    }

    // Read every event of type `T` and convert it with `convert`
    const auto read_all = [&]<typename T, typename Event>(
                              auto&& convert) -> std::optional<AraContentEvents> {
        AraEventList<T> list;
        list.events.reserve(count);
        for (int32_t i = 0; i < count; i++) {
            const auto* event = static_cast<const Event*>(get_event(i));
            if (!event) {
                return std::nullopt;
            }
            list.events.push_back(convert(*event));
        }
        return AraContentEvents(std::move(list));
    };

    switch (type) {
        case ARA::kARAContentTypeNotes:
            return read_all.template operator()<AraNote, ARA::ARAContentNote>(
                [](const ARA::ARAContentNote& e) {
                    return AraNote{e.frequency,      e.pitchNumber,
                                   e.volume,         e.startPosition,
                                   e.attackDuration, e.noteDuration,
                                   e.signalDuration};
                });
        case ARA::kARAContentTypeTempoEntries:
            return read_all.template
            operator()<AraTempoEntry, ARA::ARAContentTempoEntry>(
                [](const ARA::ARAContentTempoEntry& e) {
                    return AraTempoEntry{e.timePosition, e.quarterPosition};
                });
        case ARA::kARAContentTypeBarSignatures:
            return read_all.template
            operator()<AraBarSignature, ARA::ARAContentBarSignature>(
                [](const ARA::ARAContentBarSignature& e) {
                    return AraBarSignature{e.numerator, e.denominator,
                                           e.position};
                });
        case ARA::kARAContentTypeStaticTuning:
            return read_all.template
            operator()<AraTuning, ARA::ARAContentTuning>(
                [](const ARA::ARAContentTuning& e) {
                    AraTuning tuning{e.concertPitchFrequency, e.root, {},
                                     ara_string(e.name)};
                    std::copy(std::begin(e.tunings), std::end(e.tunings),
                              tuning.tunings.begin());
                    return tuning;
                });
        case ARA::kARAContentTypeKeySignatures:
            return read_all.template
            operator()<AraKeySignature, ARA::ARAContentKeySignature>(
                [](const ARA::ARAContentKeySignature& e) {
                    AraKeySignature key{e.root, {}, ara_string(e.name),
                                        e.position};
                    std::copy(std::begin(e.intervals), std::end(e.intervals),
                              key.intervals.begin());
                    return key;
                });
        case ARA::kARAContentTypeSheetChords:
            return read_all.template operator()<AraChord, ARA::ARAContentChord>(
                [](const ARA::ARAContentChord& e) {
                    AraChord chord{e.root, e.bass, {}, ara_string(e.name),
                                   e.position};
                    std::copy(std::begin(e.intervals), std::end(e.intervals),
                              chord.intervals.begin());
                    return chord;
                });
        default:
            return std::nullopt;
    }
}
