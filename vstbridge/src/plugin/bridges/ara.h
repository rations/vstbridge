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
#include <mutex>
#include <shared_mutex>
#include <thread>
#include <unordered_map>
#include <unordered_set>

#include <ARAVST3.h>
#include <pluginterfaces/base/funknown.h>

#include "../../common/communication/ara.h"

// The native side of the ARA bridge. The DAW sees the plugin's ARA factory,
// document controllers and plugin extensions through the mirrors defined
// here, whose functions send every call to the Wine side. The DAW's own
// controllers answer the plugin's callbacks through `AraPluginBridge`.
//
// The document controller and plugin extension refs the DAW gets are pointers
// to these mirrors. Every model object ref the DAW gets is that object's id,
// which is also what the Wine side gave the plugin as the object's host ref.

class AraPluginBridge;

/**
 * Mint a new id. Ids are unique within this process, and never 0.
 */
AraId ara_new_id() noexcept;

/**
 * One of the plugin's `ARAFactory`s, as the DAW sees it. Its function
 * pointers are a factory slot's functions, see `ara.cpp`.
 */
struct AraNativeFactory {
    AraNativeFactory(AraPluginBridge& bridge, AraFactoryInfo info);

    AraPluginBridge& bridge;
    AraFactoryInfo info;
    ARA::ARAFactory factory{};

   private:
    std::vector<ARA::ARAPersistentID> compatible_ids_;
    std::vector<ARA::ARAContentType> content_types_;
};

/**
 * One of the plugin's document controllers. `instance` is what the DAW gets
 * back from `createDocumentControllerWithDocument()`, and its ref points back
 * to this object.
 */
struct AraNativeDocumentController {
    AraNativeDocumentController(AraPluginBridge& bridge,
                                AraNativeFactory& factory,
                                AraId id,
                                const ARA::ARADocumentControllerHostInstance&
                                    host_instance) noexcept;

    AraPluginBridge& bridge;
    AraNativeFactory& factory;
    const AraId id;

    /**
     * The DAW's controllers, which stay valid until this document controller
     * is destroyed.
     */
    ARA::ARADocumentControllerHostInstance host{};

    ARA::ARADocumentControllerInterface interface{};
    ARA::ARADocumentControllerInstance instance{};

    /**
     * An audio reader the DAW created for the plugin.
     */
    struct AudioReader {
        ARA::ARAAudioReaderHostRef host_ref;
        int32_t channel_count;
        bool use_64_bit_samples;
    };

    /**
     * The DAW's refs for the model objects, and for the archive readers and
     * writers of the calls in progress, by id.
     */
    std::unordered_map<AraId, void*> host_refs;
    /**
     * The channel count of every audio source, for its audio readers.
     */
    std::unordered_map<AraId, int32_t> channel_counts;
    std::unordered_map<AraId, AudioReader> audio_readers;
    /**
     * The plugin's content readers the DAW holds. The DAW's content reader ref
     * is the pointer to the cache.
     */
    std::unordered_map<const AraContentEventCache*,
                       std::unique_ptr<AraContentEventCache>>
        content_readers;
    /**
     * `getProcessingAlgorithmProperties()` returns pointers, so the results
     * are kept until the document controller is destroyed.
     */
    std::unordered_map<int32_t,
                       std::pair<AraProcessingAlgorithmProperties,
                                 ARA::ARAProcessingAlgorithmProperties>>
        processing_algorithms;
    /**
     * The document archive IDs `storeAudioSourceToAudioFileChunk()` returned.
     * Pointers to the elements stay valid.
     */
    std::unordered_set<std::string> archive_ids;

    /**
     * Guards the maps above. The plugin reads audio from any thread, the rest
     * happens on the DAW's model thread.
     */
    std::shared_mutex mutex;

    void add_host_ref(AraId id, void* host_ref);
    void remove_host_ref(AraId id);
    /**
     * The DAW's ref for an object, or a null pointer if there's none.
     */
    void* host_ref(AraId id);
};

/**
 * A plugin instance bound to a document controller. The playback renderer,
 * editor renderer, editor view and plugin extension refs the DAW gets all
 * point to this object.
 */
struct AraNativeExtension {
    AraNativeExtension(AraPluginBridge& bridge,
                       AraId id,
                       size_t instance_id,
                       const AraExtensionInterfaces& interfaces) noexcept;

    AraPluginBridge& bridge;
    const AraId id;
    const size_t instance_id;

    ARA::ARAPlugInExtensionInstance instance{};

   private:
    ARA::ARAPlugInExtensionInterface extension_interface_{};
    ARA::ARAPlaybackRendererInterface playback_renderer_interface_{};
    ARA::ARAEditorRendererInterface editor_renderer_interface_{};
    ARA::ARAEditorViewInterface editor_view_interface_{};
};

/**
 * The plugin's `ARA::IMainFactory` object.
 */
class AraMainFactoryProxy : public ARA::IMainFactory {
   public:
    AraMainFactoryProxy(AraPluginBridge& bridge,
                        AraId object,
                        const ARA::ARAFactory* factory) noexcept;
    virtual ~AraMainFactoryProxy() noexcept;

    DECLARE_FUNKNOWN_METHODS

    const ARA::ARAFactory* PLUGIN_API getFactory() override;

   private:
    AraPluginBridge& bridge_;
    const AraId object_;
    const ARA::ARAFactory* factory_;
};

/**
 * The ARA side of a `Vst3PluginBridge`. It's created the first time the DAW
 * uses ARA with this plugin.
 */
class AraPluginBridge {
   public:
    /**
     * Create the ARA sockets in `base_dir`. They're connected by `connect()`,
     * after the Wine side has been asked to connect to them.
     */
    AraPluginBridge(asio::io_context& io_context,
                    const ghc::filesystem::path& base_dir,
                    Logger& generic_logger);
    ~AraPluginBridge() noexcept;

    AraPluginBridge(const AraPluginBridge&) = delete;
    AraPluginBridge& operator=(const AraPluginBridge&) = delete;

    /**
     * Accept the Wine side's connections and start answering its callbacks.
     */
    void connect();

    template <typename T>
    typename T::Response send(const T& request) {
        return endpoint_.send(request);
    }

    /**
     * The DAW's view of a factory the Wine side returned, or a null pointer if
     * there's none or the bridge can't offer it.
     */
    const ARA::ARAFactory* factory_for(
        const std::optional<AraFactoryInfo>& info);

    /**
     * `ARAFactory::createDocumentControllerWithDocument()`.
     */
    const ARA::ARADocumentControllerInstance* create_document_controller(
        AraNativeFactory& factory,
        const ARA::ARADocumentControllerHostInstance* host_instance,
        const ARA::ARADocumentProperties* properties);

    /**
     * `ARADocumentControllerInterface::destroyDocumentController()`.
     */
    void destroy_document_controller(AraNativeDocumentController& dc);

    /**
     * `IPlugInEntryPoint(2)::bindToDocumentController(WithRoles)()` for the
     * VST3 object `instance_id`.
     */
    const ARA::ARAPlugInExtensionInstance* bind(
        size_t instance_id,
        ARA::ARADocumentControllerRef document_controller_ref,
        bool with_roles,
        ARA::ARAPlugInInstanceRoleFlags known_roles,
        ARA::ARAPlugInInstanceRoleFlags assigned_roles);

    /**
     * Forget the plugin extensions of a VST3 object that's being destroyed.
     */
    void forget_instance(size_t instance_id);

    AraLogger logger_;

   private:
    /**
     * Answer a callback from the plugin.
     */
    template <typename T>
    typename T::Response handle(T& request);

    /**
     * Run `fn(dc)` for a document controller from a callback, or return
     * `fallback` if the Wine side sent an id that isn't one.
     */
    template <typename F, typename R>
    R with_dc(AraId id, R fallback, F&& fn);

    AraEndpoint<std::jthread, AraControlRequest, AraCallbackRequest> endpoint_;
    std::jthread receive_thread_;

    std::mutex factories_mutex_;
    /**
     * By the Wine side's factory id.
     */
    std::unordered_map<AraId, std::unique_ptr<AraNativeFactory>> factories_;

    std::shared_mutex dcs_mutex_;
    std::unordered_map<AraId, std::unique_ptr<AraNativeDocumentController>>
        dcs_;

    std::mutex extensions_mutex_;
    std::unordered_map<AraId, std::unique_ptr<AraNativeExtension>> extensions_;
};
