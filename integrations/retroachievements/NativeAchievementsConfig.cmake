include("${CMAKE_CURRENT_LIST_DIR}/cmake/NativeAchievementsTargets.cmake")
# Only the host translation unit needs the header. Keep AOT units and PCH unchanged.
function(native_achievements_attach target source)
    target_link_libraries(${target} PRIVATE Native::NativeAchievements)
    set_property(SOURCE "${source}" APPEND PROPERTY INCLUDE_DIRECTORIES "${CMAKE_CURRENT_FUNCTION_LIST_DIR}")
endfunction()
