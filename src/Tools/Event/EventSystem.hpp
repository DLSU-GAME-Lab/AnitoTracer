#pragma once

#include <atomic>
#include <iostream>
#include <string>
#include <unordered_map>
#include <vector>
#include <memory>
#include <functional>
#include <mutex>

namespace gbe {
    // Base class for custom event payload data
    struct EventArgs {
        virtual ~EventArgs() = default;
    };

    // Forward declaration
    class EventHandler;

    // Singleton Event System
    class EventSystem {
    public:
        // Expose types globally so free functions can store their IDs
        using SubscriptionID = uint64_t;
        using EventCallback = std::function<void(const std::unique_ptr<EventArgs>&)>;

        // Global static dispatch method - callable from anywhere, on any thread.
        // On the main thread the subscribers have run when it returns. On any other thread the event is queued and they run
        // on the main thread, once per frame (ThreadManager installs the router that does this).
        static void DispatchTo(const std::string& eventName, std::unique_ptr<EventArgs> args) {
            const DispatchRouter router = router_.load();
            if (router && router(eventName, args)) return;
            Instance().DispatchInternal(eventName, std::move(args));
        }

        // Sees every event before it is dispatched. Returns true if it took the event (and its args) to deliver it another way.
        using DispatchRouter = bool (*)(const std::string& eventName, std::unique_ptr<EventArgs>& args);
        static void SetDispatchRouter(DispatchRouter router) { router_ = router; }

        static EventSystem& Instance() {
            static EventSystem* instance = new EventSystem();
            return *instance;
        }

        static void Shutdown() {
            EventSystem* instance = &Instance();
            delete instance;
        }

        // Publicly accessible so standalone functions can subscribe without the EventHandler base class
        SubscriptionID Subscribe(const std::string& eventName, EventCallback callback) {
            std::lock_guard<std::mutex> lock(mutex_);
            SubscriptionID id = ++nextID_;
            listeners_[eventName][id] = std::move(callback);
            return id;
        }

        // Publicly accessible so standalone functions can clean up after themselves
        void Unsubscribe(const std::string& eventName, SubscriptionID id) {
            std::lock_guard<std::mutex> lock(mutex_);
            auto it = listeners_.find(eventName); 
            if (it != listeners_.end()) {
                it->second.erase(id);
                if (it->second.empty()) {
                    listeners_.erase(it);
                }
            }
        }

        static SubscriptionID SubscribeTo(const std::string& eventName, EventCallback callback) {
            return Instance().Subscribe(eventName, std::move(callback));
        }

        static void UnsubscribeFrom(const std::string& eventName, SubscriptionID id) {
            Instance().Unsubscribe(eventName, id);
        }

        // Helper template to auto-cast EventArgs for standalone functions/lambdas
        template <typename TArgs, typename F>
        static SubscriptionID SubscribeTyped(const std::string& eventName, F&& callback) {
            return SubscribeTo(eventName, [cb = std::forward<F>(callback)](const std::unique_ptr<EventArgs>& args) {
                if (auto* castedArgs = dynamic_cast<const TArgs*>(args.get())) {
                    cb(castedArgs); // Pass the raw pointer directly to the user's function
                }
                });
        }

    private:
        EventSystem() = default;
        ~EventSystem() = default;
        EventSystem(const EventSystem&) = delete;
        EventSystem& operator=(const EventSystem&) = delete;

        void DispatchInternal(const std::string& eventName, std::unique_ptr<EventArgs> args) {
            std::vector<EventCallback> callbacksToInvoke;

            // Snapshot callbacks under lock to stay thread-safe and avoid re-entrancy deadlocks
            {
                std::lock_guard<std::mutex> lock(mutex_);
                auto it = listeners_.find(eventName);
                if (it != listeners_.end()) {
                    for (const auto& [id, callback] : it->second) {
                        callbacksToInvoke.push_back(callback);
                    }
                }
            }

            // Execute callbacks safely
            for (const auto& cb : callbacksToInvoke) {
                if (cb) {
                    cb(args);
                }
            }
        }

        inline static std::atomic<DispatchRouter> router_{ nullptr };

        std::mutex mutex_;
        SubscriptionID nextID_ = 0;
        std::unordered_map<std::string, std::unordered_map<SubscriptionID, EventCallback>> listeners_;
    };
}