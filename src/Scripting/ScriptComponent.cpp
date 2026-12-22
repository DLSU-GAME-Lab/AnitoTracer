#include "ScriptComponent.hpp"

#include "ScriptDescriptor.hpp"
#include "ScriptHostAPI.hpp"
#include "ScriptModule.hpp"
#include "ScriptRegistry.hpp"

#include "Components/Physics/PhysicsBase.hpp"
#include "Components/Transform.hpp"
#include "HierarchyObject.hpp"
#include "HierarchyFeatures/PrefabRef.hpp"
#include "ObjectRef.hpp"

#include <iostream>
#include <type_traits>

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <malloc.h>

namespace {

template <typename T>
class ScriptFieldHolder final : public ScriptFieldBase {
public:
    ScriptFieldHolder(gbe::ISerializable* owner, const std::string& id, const std::string& display, T initial)
        : m_value(std::move(initial)), m_serializer(owner, id, display, m_value) {}

    void* Data() override { return &m_value; }

private:
    T m_value;
    gbe::AutoSerializer<T> m_serializer;
};

// Prefix keeps script field ids from colliding with built-in ids such as m_guid.
std::string FieldId(const ScriptField& field) { return "script." + field.name; }

bool IsScriptFault(DWORD code) {
    return code == EXCEPTION_STACK_OVERFLOW || code == EXCEPTION_ACCESS_VIOLATION ||
           code == EXCEPTION_INT_DIVIDE_BY_ZERO || code == EXCEPTION_ILLEGAL_INSTRUCTION;
}

// Kept free of C++ objects so __try/__except is legal. Returns 0 on success, otherwise the fault code.
DWORD RunProtected(void (*fn)(void*), void* context) {
    __try {
        fn(context);
        return 0;
    } __except (IsScriptFault(GetExceptionCode()) ? EXCEPTION_EXECUTE_HANDLER : EXCEPTION_CONTINUE_SEARCH) {
        const DWORD code = GetExceptionCode();
        if (code == EXCEPTION_STACK_OVERFLOW) _resetstkoflw();
        return code;
    }
}

const char* FaultName(DWORD code) {
    switch (code) {
    case EXCEPTION_STACK_OVERFLOW: return "native stack overflow";
    case EXCEPTION_ACCESS_VIOLATION: return "access violation";
    case EXCEPTION_INT_DIVIDE_BY_ZERO: return "integer divide by zero";
    default: return "illegal instruction";
    }
}

// Runs script code so a native fault is reported and contained instead of taking down the editor.
template <typename F>
bool CallScript(const char* what, F&& call) {
    using Callable = std::remove_reference_t<F>;
    const DWORD fault = RunProtected([](void* p) { (*static_cast<Callable*>(p))(); }, &call);
    if (fault == 0) return true;
    std::cout << "[Script] Runtime error: " << FaultName(fault) << " in " << what
              << "; the script is disabled until it is recompiled or reloaded" << std::endl;
    return false;
}

} // namespace

template <typename F>
void ScriptComponent::Guarded(const char* what, F&& call) {
    if (!CallScript((m_scriptName + "." + what).c_str(), std::forward<F>(call))) m_faulted = true;
}

ScriptComponent::ScriptComponent(gbe::IInstanceManager<HierarchyObject>::Ref owner)
    : ComponentBase("ScriptComponent", owner) {}

ScriptComponent::~ScriptComponent() { ReleaseInstance(); }

void ScriptComponent::ReleaseInstance() {
    if (!m_instance) return;
    ScriptModule::GetInstance().Unregister(this);
    anito::ScriptBehaviour* instance = m_instance;
    const anito::ScriptEntry* entry = m_entry;
    CallScript("destroy", [&] { entry->destroy(instance); });
    m_instance = nullptr;
    m_entry = nullptr;
    m_faulted = false;
}

void ScriptComponent::EnsureInstance() {
    ScriptModule& module = ScriptModule::GetInstance();
    if (m_instance && m_instanceGeneration == module.Generation()) return;
    ReleaseInstance();
    m_instanceGeneration = module.Generation();

    // A module generation change invalidates every native pointer; recreate only when the parsed
    // descriptor and the loaded DLL agree on both component name and field layout.
    const ScriptDescriptor* descriptor = ScriptRegistry::GetInstance().Find(m_scriptName);
    if (!descriptor || descriptor->revision != m_boundRevision) return;
    const anito::ScriptEntry* entry = module.FindEntry(*descriptor);
    if (!entry || m_fields.size() != entry->fieldCount) return;

    m_fieldPtrs.clear();
    for (const auto& field : m_fields) m_fieldPtrs.push_back(field->Data());

    const anito::ScriptContext context{module.GetHostAPI(), GetOwner().GetID(), m_fieldPtrs.data()};
    m_instance = entry->create(context);
    m_entry = entry;
    // Only components holding native code need to be released before a reload.
    module.Register(this);
    Guarded("OnStart", [&] { m_instance->OnStart(); });
}

void ScriptComponent::OnUpdate(float deltaTime) {
    Refresh();
    EnsureInstance();
    if (!m_instance || m_faulted) return;

    ScriptHost::SetFrameDelta(deltaTime);

    std::vector<anito::ObjectId> hits;
    {
        std::lock_guard<std::mutex> lock(*m_hitMutex);
        hits.swap(m_pendingHits);
    }
    // The instance can be released by a handler (e.g. hot reload or destroy), so recheck each time.
    for (const anito::ObjectId other : hits) {
        if (!m_instance || m_faulted) return;
        Guarded("OnCollisionEnter", [&] { m_instance->OnCollisionEnter(anito::GameObject{other}); });
    }
    if (m_instance && !m_faulted) Guarded("OnUpdate", [&] { m_instance->OnUpdate(deltaTime); });
}

void ScriptComponent::OnFixedUpdate(float deltaTime) {
    EnsureInstance();
    if (!m_instance || m_faulted) return;
    ScriptHost::SetFixedDelta(deltaTime);
    Guarded("OnFixedUpdate", [&] { m_instance->OnFixedUpdate(deltaTime); });
}

void ScriptComponent::OnGUI_ReleaseEvent(float deltaTime) {
    if (m_instance && !m_faulted) Guarded("OnGUI", [&] { m_instance->OnGUI(deltaTime); });
}

void ScriptComponent::OnTrigger(const CollisionEnterTrigger& trigger) {
    HierarchyObject* other = PhysicsBase::FindOwnerByBody(trigger.other.get());
    if (!other) return;

    std::lock_guard<std::mutex> lock(*m_hitMutex);
    m_pendingHits.push_back(other->getId());
}

bool ScriptComponent::CallMethod(const char* method, const anito::Variant* args, uint32_t argc, anito::Variant* ret) {
    EnsureInstance();
    if (!m_instance || m_faulted) return false;
    bool handled = false;
    Guarded("Call", [&] { handled = m_instance->Call(method, args, argc, ret); });
    return handled;
}

void ScriptComponent::BindScript(const std::string& scriptName) {
    ReleaseInstance();
    m_scriptName = scriptName;
    m_fields.clear();
    m_deferredSerializedData.reset();
    m_boundRevision = 0;

    if (const ScriptDescriptor* descriptor = ScriptRegistry::GetInstance().Find(scriptName)) {
        CreateFields(*descriptor);
    }
}

void ScriptComponent::CreateFields(const ScriptDescriptor& descriptor) {
    // Keep host-owned values in descriptor order: generated constructors receive these exact addresses.
    for (const ScriptField& field : descriptor.fields) {
        const std::string id = FieldId(field);
        switch (field.type) {
        case ScriptFieldType::Float:
            m_fields.push_back(std::make_unique<ScriptFieldHolder<float>>(this, id, field.displayName, std::get<float>(field.defaultValue)));
            break;
        case ScriptFieldType::Int:
            m_fields.push_back(std::make_unique<ScriptFieldHolder<int>>(this, id, field.displayName, std::get<int>(field.defaultValue)));
            break;
        case ScriptFieldType::Bool:
            m_fields.push_back(std::make_unique<ScriptFieldHolder<bool>>(this, id, field.displayName, std::get<bool>(field.defaultValue)));
            break;
        case ScriptFieldType::String:
            m_fields.push_back(std::make_unique<ScriptFieldHolder<std::string>>(this, id, field.displayName, std::get<std::string>(field.defaultValue)));
            break;
        case ScriptFieldType::Vec3:
            m_fields.push_back(std::make_unique<ScriptFieldHolder<glm::vec3>>(this, id, field.displayName, std::get<glm::vec3>(field.defaultValue)));
            break;
        case ScriptFieldType::Prefab:
            m_fields.push_back(std::make_unique<ScriptFieldHolder<PrefabRef>>(this, id, field.displayName, PrefabRef{}));
            break;
        case ScriptFieldType::Transform:
            m_fields.push_back(std::make_unique<ScriptFieldHolder<gbe::ObjectRef<Transform>>>(this, id, field.displayName, gbe::ObjectRef<Transform>{}));
            break;
        }
    }
    m_boundRevision = descriptor.revision;
}

void ScriptComponent::Refresh() {
    const ScriptDescriptor* descriptor = ScriptRegistry::GetInstance().Find(m_scriptName);
    if (!descriptor || descriptor->revision == m_boundRevision) return;

    ReleaseInstance();
    // Rebuild the reflected property set for a new source revision, then deserialize the saved
    // values so compatible edits do not reset inspector-authored data.
    gbe::SerializedData saved = m_deferredSerializedData ? *m_deferredSerializedData : Serialize();
    m_fields.clear();
    CreateFields(*descriptor);
    ComponentBase::Deserialize(saved);
    m_deferredSerializedData.reset();
}

bool ScriptComponent::IsScriptMissing() const {
    return ScriptRegistry::GetInstance().Find(m_scriptName) == nullptr;
}

gbe::SerializedData ScriptComponent::Serialize() {
    gbe::SerializedData data = ComponentBase::Serialize();
    if (m_deferredSerializedData) {
        for (const auto& [key, value] : m_deferredSerializedData->serialized_variables) {
            if (key.rfind("script.", 0) == 0 && data.serialized_variables.find(key) == data.serialized_variables.end()) {
                data.serialized_variables.emplace(key, value);
            }
        }
    }
    return data;
}

void ScriptComponent::Deserialize(gbe::SerializedData& data) {
    // Register script fields before deserialization when their descriptor is available.
    const auto it = data.serialized_variables.find("m_scriptName");
    if (it != data.serialized_variables.end() && it->second != m_scriptName) {
        BindScript(it->second);
    }

    const ScriptDescriptor* descriptor = ScriptRegistry::GetInstance().Find(m_scriptName);
    if (descriptor && descriptor->revision != m_boundRevision) {
        BindScript(m_scriptName);
    } else if (!descriptor) {
        if (!m_fields.empty()) BindScript(m_scriptName);
        m_deferredSerializedData = data;
    } else {
        m_deferredSerializedData.reset();
    }

    ComponentBase::Deserialize(data);
}
