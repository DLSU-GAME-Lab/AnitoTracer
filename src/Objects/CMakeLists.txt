#SETUP
set(CUR_TARGET_SUBLIBNAME objects)
set(CUR_TARGET_NAME anito_${CUR_TARGET_SUBLIBNAME})

set(${CUR_TARGET_NAME}_src
	Components/ComponentBase.cpp
	Components/ComponentBase.hpp
	Components/Transform.cpp
	Components/Transform.hpp

	Components/Camera/Camera.cpp
	Components/Camera/Camera.hpp
	Components/Camera/EditorCamera.cpp
	Components/Camera/EditorCamera.hpp
	Components/Camera/GameCamera.cpp
	Components/Camera/GameCamera.hpp

	Components/MaterialOverrideComponent.cpp
	Components/MaterialOverrideComponent.hpp

	Components/ModelComponent.cpp
	Components/ModelComponent.hpp
	Components/SubMeshComponent.cpp
	Components/SubMeshComponent.hpp
	Components/ITeleportable.hpp

	Components/Lights/LightBase.cpp
	Components/Lights/LightBase.hpp
	Components/Lights/DirectionLight.cpp
	Components/Lights/DirectionLight.hpp
	Components/Lights/PointLight.cpp
	Components/Lights/PointLight.hpp
	Components/Lights/SpotLight.hpp
	Components/Lights/AreaLight.hpp

	Components/Physics/PhysicsBase.hpp
	Components/Physics/PhysicsBase.cpp
	Components/Physics/RigidBody.hpp
	Components/Physics/RigidBody.cpp
	Components/Physics/StaticBody.hpp
	Components/Physics/Collider.hpp
	Components/Physics/Collider.cpp

	Components/Audio/AudioSourceComponent.hpp
	Components/Audio/AudioSourceComponent.cpp
	Components/Audio/AudioListenerComponent.hpp
	Components/Audio/AudioListenerComponent.cpp
	Components/Audio/AudioZoneComponent.hpp
	Components/Audio/AudioZoneComponent.cpp
	Components/Audio/AudioReverbComponent.hpp
	Components/Audio/AudioReverbComponent.cpp

	Components/Particles/ParticleSystemComponent.hpp
	Components/Particles/ParticleSystemComponent.cpp
	Components/Particles/ParticleGather.hpp
	Components/Particles/ParticleGather.cpp

	Components/Animation/AnimationComponent.hpp
	Components/Animation/AnimationComponent.cpp

	HierarchyObject.hpp
	HierarchyObject.cpp

	HierarchyManager.hpp
	HierarchyManager.cpp

	HierarchyFeatures/PrefabFeature.hpp
	HierarchyFeatures/PrefabFeature.cpp
	HierarchyFeatures/PrefabRef.hpp
	HierarchyFeatures/PrefabRef.cpp

	ObjectFactory.hpp
	ObjectFactory.cpp
)
add_library(${CUR_TARGET_NAME} STATIC ${${CUR_TARGET_NAME}_src})
add_library(anito::${CUR_TARGET_SUBLIBNAME} ALIAS ${CUR_TARGET_NAME})
target_include_directories(${CUR_TARGET_NAME} PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})

#PUBLIC
target_link_libraries(${CUR_TARGET_NAME}
	PUBLIC
	glm::glm
	anito::serialization
	gbe::tools
	anito::asset
	anito::common
	anito::event
	anito::audio
)

#PRIVATE
target_link_libraries(${CUR_TARGET_NAME}
	PRIVATE
	anito::rendering
)

target_compile_definitions(${CUR_TARGET_NAME} PUBLIC ANITO_COMPONENT_INCLUDES="Components/ComponentIncludes.hpp")

if(BUILD_TESTING)
	add_executable(animation_component_tests
		Components/Animation/tests/AnimationComponentTests.cpp
		${CMAKE_SOURCE_DIR}/src/AudioImp.cpp
	)
	target_link_libraries(animation_component_tests
		PRIVATE
		anito::objects
		anito::rendering
		anito::physics
		anito::ui
		anito::scripting
		assimp::assimp
	)
	copy_assimp_dlls(animation_component_tests)
	add_test(NAME animation_component_tests COMMAND animation_component_tests)
endif()