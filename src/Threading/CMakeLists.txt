#SETUP
set(CUR_TARGET_SUBLIBNAME threading)
set(CUR_TARGET_NAME anito_${CUR_TARGET_SUBLIBNAME})

set(${CUR_TARGET_NAME}_src
	AssetJobLoader.cpp
	AssetJobLoader.hpp
	AsyncAssetLoader.hpp
	EngineThreads.cpp
	EngineThreads.hpp
	QueueThread.hpp
	readme.md
	ThreadManager.cpp
	ThreadManager.hpp
	WorkerThread.cpp
	WorkerThread.hpp
)
add_library(${CUR_TARGET_NAME} STATIC ${${CUR_TARGET_NAME}_src})
add_library(anito::${CUR_TARGET_SUBLIBNAME} ALIAS ${CUR_TARGET_NAME})

# The second folder is for the event names and argument types only: linking anito::event would bring in the object system
target_include_directories(${CUR_TARGET_NAME}
	PUBLIC
	${CMAKE_CURRENT_SOURCE_DIR}
	${anito_SOURCE_DIR}/ObjectSystems/Event
)

#PUBLIC
target_link_libraries(${CUR_TARGET_NAME}
	PUBLIC
	gbe::event
	gbe::asset
)

#PRIVATE: EngineThreads answers window messages while the main thread waits
if(WIN32)
	target_link_libraries(${CUR_TARGET_NAME} PRIVATE user32)
endif()
