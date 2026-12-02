#SETUP
set(CUR_TARGET_SUBLIBNAME threading)
set(CUR_TARGET_NAME anito_${CUR_TARGET_SUBLIBNAME})

set(${CUR_TARGET_NAME}_src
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
)

if(BUILD_TESTING)
	add_executable(thread_manager_tests tests/ThreadManagerTests.cpp)
	target_link_libraries(thread_manager_tests PRIVATE ${CUR_TARGET_NAME})
	add_test(NAME thread_manager_tests COMMAND thread_manager_tests)
endif()
