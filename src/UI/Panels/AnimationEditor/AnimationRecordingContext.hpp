#pragma once

#include <functional>

class Transform;

namespace Diligent::AnimationEditor {
    class RecordingContext {
    public:
        static void SetChangeHandler(std::function<void(Transform*)> handler);
        static void NotifyTransformChanged(Transform* transform);

    private:
        static std::function<void(Transform*)>& ChangeHandler();
    };
}
