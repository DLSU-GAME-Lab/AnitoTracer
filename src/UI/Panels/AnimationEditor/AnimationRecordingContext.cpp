#include "AnimationRecordingContext.hpp"

namespace Diligent::AnimationEditor {
    std::function<void(Transform*)>& RecordingContext::ChangeHandler() {
        static std::function<void(Transform*)> handler;
        return handler;
    }

    void RecordingContext::SetChangeHandler(std::function<void(Transform*)> handler) {
        ChangeHandler() = std::move(handler);
    }

    void RecordingContext::NotifyTransformChanged(Transform* transform) {
        if (ChangeHandler()) ChangeHandler()(transform);
    }
}
