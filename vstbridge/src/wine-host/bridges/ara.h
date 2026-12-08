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

#include <memory>
#include <shared_mutex>
#include <unordered_map>
#include <unordered_set>

#include <ARAVST3.h>
#include <pluginterfaces/base/funknown.h>

#include "../../common/communication/ara.h"
#include "../utils.h"

// The Wine side of the ARA bridge. It calls the plugin's ARA functions for
// the DAW's requests, and gives the plugin the DAW's controllers as functions
// that send every call to the native side.
//
// The plugin gets every model object, audio reader and archive host ref as the
// object's id, which is also what the DAW knows the object by. The controller
// and content reader host refs never leave this process, so those are
// pointers to the objects below.

class Vst3Bridge;
class AraBridge;

/**
 * One of the plugin's document controllers, and the DAW's controllers the
 * plugin got with it. All of the plugin's controller host refs point to this
 * object.
 */
struct AraWineDocumentController {
    AraWineDocumentController(AraBridge& bridge,
                              AraId id,
                              const AraHostInterfaces& host) noexcept;

    AraBridge& bridge;
    const AraId id;

    /**
     * What the plugin returned from `createDocumentControllerWithDocument()`.
     */
    const ARA::ARADocumentControllerInstance* plugin = nullptr;

    ARA::ARADocumentControllerHostInstance host_instance{};

    /**
     * An audio reader the DAW created for the plugin.
     */
    struct AudioReader {
        int32_t channel_count;
        bool use_64_bit_samples;
    };

    /**
     * The plugin's refs for the model objects, by id.
     */
    std::unordered_map<AraId, void*> objects;
    std::unordered_map<AraId, AudioReader> audio_readers;
    /**
     * The DAW's content readers the plugin holds. The plugin's content reader
     * host ref is the pointer to the cache.
     */
    std::unordered_map<const AraContentEventCache*,
                       std::unique_ptr<AraContentEventCache>>
        content_readers;
    /**
     * `getDocumentArchiveID()` returns a pointer, so the strings are kept
     * until the document controller is destroyed. Pointers to the elements
     * stay valid.
     */
    std::unordered_set<std::string> archive_ids;

    /**
     * Guards the maps above. The plugin reads audio from any thread, and the
     * DAW may ask for a playback region's head and tail time from its audio
     * threads.
     */
    std::shared_mutex mutex;

    /**
     * The plugin's ref for an object, or a null pointer for id 0 or an id the
     * plugin has no object for.
     */
    void* object(AraId id);

    /**
     * Whether the plugin's document controller interface has a function, and
     * it's not null.
     */
    template <typename F>
    bool has(F ARA::ARADocumentControllerInterface::* member,
             size_t member_end) const noexcept {
        return plugin && plugin->documentControllerInterface &&
               plugin->documentControllerInterface->structSize >= member_end &&
               plugin->documentControllerInterface->*member;
    }

   private:
    ARA::ARAAudioAccessControllerInterface audio_access_{};
    ARA::ARAArchivingControllerInterface archiving_{};
    ARA::ARAContentAccessControllerInterface content_access_{};
    ARA::ARAModelUpdateControllerInterface model_update_{};
    ARA::ARAPlaybackControllerInterface playback_{};
};

/**
 * A plugin instance bound to a document controller.
 */
struct AraWineExtension {
    size_t instance_id;
    const ARA::ARAPlugInExtensionInstance* instance;
};

/**
 * The ARA side of a `Vst3Bridge`, set up when the native side asks for it.
 */
class AraBridge {
   public:
    /**
     * Connect to the ARA sockets the native side created in `base_dir`, and
     * start answering the DAW's requests.
     */
    AraBridge(Vst3Bridge& bridge,
              asio::io_context& io_context,
              const ghc::filesystem::path& base_dir);
    ~AraBridge() noexcept;

    AraBridge(const AraBridge&) = delete;
    AraBridge& operator=(const AraBridge&) = delete;

    template <typename T>
    typename T::Response send(const T& request) {
        return endpoint_.send(request);
    }

    /**
     * Forget the plugin extensions of a VST3 object that's being destroyed.
     */
    void forget_instance(size_t instance_id);

   private:
    /**
     * Answer a request from the DAW.
     */
    template <typename T>
    typename T::Response handle(T& request);

    /**
     * Run `fn(dc)` for a document controller from a request, or return
     * `fallback` if the native side sent an id that isn't one.
     */
    template <typename R, typename F>
    R with_dc(AraId id, R fallback, F&& fn);

    /**
     * The id for one of the plugin's factories, registering it the first
     * time.
     */
    std::optional<AraFactoryInfo> register_factory(
        const ARA::ARAFactory* factory);

    Vst3Bridge& bridge_;

    AraEndpoint<Win32Thread, AraCallbackRequest, AraControlRequest> endpoint_;
    Win32Thread receive_thread_;

    std::mutex mutex_;
    /**
     * The plugin's `ARA::IMainFactory` objects, by the native side's id.
     */
    std::unordered_map<AraId, Steinberg::IPtr<ARA::IMainFactory>>
        main_factories_;
    /**
     * The plugin's factories, by our own id.
     */
    std::unordered_map<AraId, const ARA::ARAFactory*> factories_;
    AraId next_factory_id_ = 1;
    std::unordered_map<AraId, std::unique_ptr<AraWineDocumentController>>
        dcs_;
    std::unordered_map<AraId, AraWineExtension> extensions_;
};
